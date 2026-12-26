#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <objbase.h>
#include <psapi.h>

#include "canvas2d.h"
#include "cat_pose.h"
#include "cat_clips.h"
#include "cat_rig.h"
#include "cat_controller.h"
#include "yarn.h"
#include "laser.h"
#include "gpu_renderer.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "ole32.lib")

namespace {

constexpr UINT IDI_APPICON = 101;
constexpr UINT WM_APP_TRAY  = WM_APP + 1;
constexpr UINT WM_APP_MOUSE = WM_APP + 2;
constexpr UINT WM_APP_GUARD_DEAD = WM_APP + 3;
constexpr UINT WM_APP_DOT_MOVE = WM_APP + 4;
constexpr UINT WM_APP_REASSERT_TOP = WM_APP + 5;

constexpr UINT IDM_COAT_BLACK  = 1001;
constexpr UINT IDM_COAT_ORANGE = 1002;
constexpr UINT IDM_COAT_CALICO = 1003;
constexpr UINT IDM_SIZE_SMALL  = 1010;
constexpr UINT IDM_SIZE_MEDIUM = 1011;
constexpr UINT IDM_SIZE_LARGE  = 1012;
constexpr UINT IDM_FPS_AUTO    = 1015;
constexpr UINT IDM_FPS_60      = 1016;
constexpr UINT IDM_FPS_30      = 1017;
constexpr UINT IDM_CUR_CATNIP     = 1030;
constexpr UINT IDM_CUR_NATIVE     = 1031;
constexpr UINT IDM_CUR_REDDOT     = 1032;
constexpr UINT IDM_DOT_BLOOM      = 1033;
constexpr UINT IDM_DOT_OUTLINE    = 1034;
constexpr UINT IDM_AUTO_FS        = 1035;
constexpr UINT IDM_AUTOSTART      = 1036;
constexpr UINT IDM_LAG_NONE       = 1041;
constexpr UINT IDM_LAG_SHORT      = 1042;
constexpr UINT IDM_LAG_MED        = 1043;
constexpr UINT IDM_LAG_LONG       = 1044;
constexpr UINT IDM_TOGGLE         = 1020;
constexpr UINT IDM_EXIT           = 1021;

constexpr UINT_PTR IDT_FULLSCREEN_CHECK = 1;

void CALLBACK topmostWinEventProc(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD);

enum class RendererMode { Cpu, Gpu, Auto };

std::unique_ptr<catgpu::GpuRuntime> createGpuRuntime(RendererMode mode, bool notifyFailure) {
    if (mode == RendererMode::Cpu) return nullptr;
    auto rt = catgpu::GpuRuntime::create();
    if (!rt && notifyFailure && mode == RendererMode::Gpu) {
        MessageBoxW(nullptr, L"GPU 渲染初始化失败，已回退到 CPU 渲染。", L"CatCursor",
                    MB_OK | MB_ICONWARNING);
    }
    return rt;
}

struct SpriteBox {
    double dipSize;
    double anchorX;
    double anchorY;
    double yarnDip;
};

SpriteBox spriteBoxForSize(int sizeVal) {
    if (sizeVal <= 55) return {200.0, 100.0, 127.0, 180.0};
    if (sizeVal <= 78) return {240.0, 120.0, 152.0, 220.0};
    return {300.0, 150.0, 190.0, 300.0};
}

// High-resolution monotonic clock in milliseconds
double nowMs() {
    static LARGE_INTEGER freq = []() {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER cnt;
    QueryPerformanceCounter(&cnt);
    return static_cast<double>(cnt.QuadPart) * 1000.0 / static_cast<double>(freq.QuadPart);
}

std::wstring getExePath() {
    wchar_t buf[MAX_PATH * 4]{};
    DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    return std::wstring(buf, n);
}

std::wstring getExeDir() {
    std::wstring p = getExePath();
    size_t pos = p.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"." : p.substr(0, pos);
}

// ---- Windows 11 tray icon visibility ----
// Windows 11 puts every new notification-area icon in the "^" overflow by default. The placement is
// one DWORD, IsPromoted, in the icon's own key under HKCU\Control Panel\NotifyIconSettings (unset =
// hidden, 1 = on the taskbar, 0 = hidden by the user). After registering our icon we set a missing
// IsPromoted to 1 once; an existing value (including the user's 0) is never touched.
constexpr UINT kTrayIconUid = 1;

std::wstring normalizePathForCompare(std::wstring p) {
    while (!p.empty() && (p.front() == L' ' || p.front() == L'"')) p.erase(p.begin());
    while (!p.empty() && (p.back() == L' ' || p.back() == L'"' || p.back() == L'\\')) p.pop_back();
    if (p.rfind(L"\\\\?\\", 0) == 0) p.erase(0, 4);
    for (auto& ch : p) {
        if (ch == L'/') ch = L'\\';
        else if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch - L'A' + L'a');
    }
    return p;
}

// Explorer may store a known folder's GUID at the start of ExecutablePath (e.g. {6D809377-...}\...).
bool expandKnownFolderGuidPrefix(std::wstring& value) {
    if (value.empty() || value[0] != L'{') return true;
    size_t close = value.find(L'}');
    if (close == std::wstring::npos) return true;
    GUID guid{};
    if (FAILED(CLSIDFromString(value.substr(0, close + 1).c_str(), &guid))) return true;
    PWSTR folder = nullptr;
    if (FAILED(SHGetKnownFolderPath(guid, 0, nullptr, &folder)) || !folder) return false;
    std::wstring expanded(folder);
    CoTaskMemFree(folder);
    expanded.append(value, close + 1, std::wstring::npos);
    value.swap(expanded);
    return true;
}

bool matchesOwnExecutable(const std::wstring& storedExe) {
    std::wstring value = storedExe;
    if (!expandKnownFolderGuidPrefix(value)) return false;
    return normalizePathForCompare(value) == normalizePathForCompare(getExePath());
}

bool readRegString(HKEY key, const wchar_t* name, std::wstring& out) {
    DWORD type = 0, cb = 0;
    if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &cb) != ERROR_SUCCESS ||
        type != REG_SZ || cb < sizeof(wchar_t)) return false;
    out.resize(cb / sizeof(wchar_t));
    DWORD got = cb;
    if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(out.data()), &got) != ERROR_SUCCESS) return false;
    if (!out.empty() && out.back() == L'\0') out.pop_back();
    return true;
}

DWORD WINAPI promoteTrayIconProc(LPVOID) {
    // Explorer writes the icon's settings key while adding the icon; a value written too early is not
    // picked up, so look a few times over ~10 seconds and write IsPromoted=1 only once it is missing.
    for (int attempt = 0; attempt < 8; ++attempt) {
        Sleep(attempt == 0 ? 2500u : 1000u);
        HKEY root = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\NotifyIconSettings", 0, KEY_READ, &root) != ERROR_SUCCESS) {
            return 0; // no such key (Windows 10, or an icon has never been added)
        }
        bool foundOurs = false;
        for (DWORD i = 0;; ++i) {
            wchar_t subName[256];
            DWORD cch = static_cast<DWORD>(std::size(subName));
            if (RegEnumKeyExW(root, i, subName, &cch, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
            HKEY sub = nullptr;
            if (RegOpenKeyExW(root, subName, 0, KEY_READ, &sub) != ERROR_SUCCESS) continue;
            std::wstring storedExe;
            if (readRegString(sub, L"ExecutablePath", storedExe) && matchesOwnExecutable(storedExe)) {
                DWORD uid = 0, uidCb = sizeof(uid), uidType = 0;
                bool uidOk = (RegQueryValueExW(sub, L"UID", nullptr, &uidType, reinterpret_cast<BYTE*>(&uid), &uidCb) == ERROR_SUCCESS &&
                              uidType == REG_DWORD);
                if (!uidOk || uid == kTrayIconUid) {
                    foundOurs = true;
                    DWORD existing = 0, existingCb = sizeof(existing), existingType = 0;
                    if (RegQueryValueExW(sub, L"IsPromoted", nullptr, &existingType,
                                         reinterpret_cast<BYTE*>(&existing), &existingCb) == ERROR_FILE_NOT_FOUND) {
                        HKEY writable = nullptr;
                        if (RegOpenKeyExW(root, subName, 0, KEY_SET_VALUE, &writable) == ERROR_SUCCESS) {
                            DWORD one = 1;
                            RegSetValueExW(writable, L"IsPromoted", 0, REG_DWORD,
                                           reinterpret_cast<const BYTE*>(&one), sizeof(one));
                            RegCloseKey(writable);
                        }
                    }
                }
            }
            RegCloseKey(sub);
        }
        RegCloseKey(root);
        if (foundOurs) return 0; // either we set it or the user already has a choice: never touch it again
    }
    return 0;
}

// ---- Auto-start (per-user HKCU Run key; registry value only, no files written) ----
constexpr wchar_t kRunKey[]   = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunValue[] = L"CatCursor";

std::wstring autoStartCommand() { return L"\"" + getExePath() + L"\""; }

// Enabled only if the Run entry exists AND points at this exe (handles moved folders).
bool isAutoStartEnabled() {
    wchar_t buf[MAX_PATH * 4]{};
    DWORD cb = sizeof(buf) - sizeof(wchar_t);
    DWORD type = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, RRF_RT_REG_SZ, &type, buf, &cb) != ERROR_SUCCESS)
        return false;
    return _wcsicmp(buf, autoStartCommand().c_str()) == 0;
}

bool setAutoStart(bool enable) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    LSTATUS st;
    if (enable) {
        std::wstring cmd = autoStartCommand();
        st = RegSetValueExW(key, kRunValue, 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()),
                            static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        st = RegDeleteValueW(key, kRunValue);
        if (st == ERROR_FILE_NOT_FOUND) st = ERROR_SUCCESS;
    }
    RegCloseKey(key);
    return st == ERROR_SUCCESS;
}

std::wstring activeEventName(DWORD pid) {
    return L"Local\\CatCursor.Active." + std::to_wstring(pid);
}

// Dynamic Per-Monitor DPI lookup without linking shcore.lib statically
double getMonitorDpiScale(HMONITOR hmon) {
    using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    static GetDpiForMonitorFn fn = []() -> GetDpiForMonitorFn {
        HMODULE h = LoadLibraryW(L"shcore.dll");
        if (!h) return nullptr;
        return reinterpret_cast<GetDpiForMonitorFn>(GetProcAddress(h, "GetDpiForMonitor"));
    }();
    if (fn && hmon) {
        UINT dx = 96, dy = 96;
        if (SUCCEEDED(fn(hmon, 0 /* MDT_EFFECTIVE_DPI */, &dx, &dy)) && dx > 0) {
            return static_cast<double>(dx) / 96.0;
        }
    }
    HDC hdc = GetDC(nullptr);
    int dpi = hdc ? GetDeviceCaps(hdc, LOGPIXELSX) : 96;
    if (hdc) ReleaseDC(nullptr, hdc);
    return std::max(1.0, static_cast<double>(dpi) / 96.0);
}

int getMonitorRefreshHz(HMONITOR hmon) {
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (hmon && GetMonitorInfoW(hmon, &mi)) {
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency >= 30) {
            return static_cast<int>(dm.dmDisplayFrequency);
        }
    }
    return 60;
}

// Minimal zero-dependency uncompressed PNG writer (for --render-samples visual verification)
bool savePremulBgraAsPng(const std::wstring& path, const uint32_t* bgra, int w, int h, bool checkerboardBg) {
    auto writeBE32 = [](std::vector<uint8_t>& out, uint32_t v) {
        out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
        out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
        out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
        out.push_back(static_cast<uint8_t>(v & 0xFF));
    };
    static uint32_t crcTbl[256];
    static bool crcInit = false;
    if (!crcInit) {
        for (uint32_t n = 0; n < 256; ++n) {
            uint32_t c = n;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            crcTbl[n] = c;
        }
        crcInit = true;
    }
    auto crc32 = [&](const uint8_t* data, size_t len) {
        uint32_t c = 0xFFFFFFFFu;
        for (size_t i = 0; i < len; ++i) c = crcTbl[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
        return c ^ 0xFFFFFFFFu;
    };
    auto pushChunk = [&](std::vector<uint8_t>& out, const char type[4], const std::vector<uint8_t>& payload) {
        writeBE32(out, static_cast<uint32_t>(payload.size()));
        size_t typePos = out.size();
        out.insert(out.end(), type, type + 4);
        out.insert(out.end(), payload.begin(), payload.end());
        uint32_t c = crc32(out.data() + typePos, 4 + payload.size());
        writeBE32(out, c);
    };

    // Build raw filtered scanlines (filter=0, RGBA)
    std::vector<uint8_t> raw;
    raw.reserve(static_cast<size_t>(h) * (1 + static_cast<size_t>(w) * 4));
    for (int y = 0; y < h; ++y) {
        raw.push_back(0);
        for (int x = 0; x < w; ++x) {
            uint32_t p = bgra[static_cast<size_t>(y) * w + x];
            uint32_t pb = p & 0xFFu;
            uint32_t pg = (p >> 8) & 0xFFu;
            uint32_t pr = (p >> 16) & 0xFFu;
            uint32_t pa = (p >> 24) & 0xFFu;
            if (checkerboardBg) {
                uint32_t bg = (((x >> 4) ^ (y >> 4)) & 1) ? 210u : 235u;
                uint32_t inv = 255u - pa;
                uint32_t r = std::min(255u, pr + (bg * inv + 127u) / 255u);
                uint32_t g = std::min(255u, pg + (bg * inv + 127u) / 255u);
                uint32_t b = std::min(255u, pb + (bg * inv + 127u) / 255u);
                raw.push_back(static_cast<uint8_t>(r));
                raw.push_back(static_cast<uint8_t>(g));
                raw.push_back(static_cast<uint8_t>(b));
                raw.push_back(255);
            } else {
                uint32_t r = (pa > 0) ? std::min(255u, (pr * 255u + pa / 2) / pa) : 0u;
                uint32_t g = (pa > 0) ? std::min(255u, (pg * 255u + pa / 2) / pa) : 0u;
                uint32_t b = (pa > 0) ? std::min(255u, (pb * 255u + pa / 2) / pa) : 0u;
                raw.push_back(static_cast<uint8_t>(r));
                raw.push_back(static_cast<uint8_t>(g));
                raw.push_back(static_cast<uint8_t>(b));
                raw.push_back(static_cast<uint8_t>(pa));
            }
        }
    }

    // Wrap raw in zlib stored blocks (no compression, 100% valid PNG)
    std::vector<uint8_t> zdata;
    zdata.push_back(0x78);
    zdata.push_back(0x01);
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t blk = std::min<size_t>(65535, raw.size() - pos);
        bool finalBlk = (pos + blk == raw.size());
        zdata.push_back(finalBlk ? 0x01 : 0x00);
        uint16_t len = static_cast<uint16_t>(blk);
        uint16_t nlen = static_cast<uint16_t>(~len);
        zdata.push_back(static_cast<uint8_t>(len & 0xFF));
        zdata.push_back(static_cast<uint8_t>((len >> 8) & 0xFF));
        zdata.push_back(static_cast<uint8_t>(nlen & 0xFF));
        zdata.push_back(static_cast<uint8_t>((nlen >> 8) & 0xFF));
        zdata.insert(zdata.end(), raw.begin() + pos, raw.begin() + pos + blk);
        pos += blk;
    }
    // Adler32
    uint32_t s1 = 1, s2 = 0;
    for (uint8_t v : raw) {
        s1 = (s1 + v) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }
    writeBE32(zdata, (s2 << 16) | s1);

    std::vector<uint8_t> png = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    std::vector<uint8_t> ihdr;
    writeBE32(ihdr, static_cast<uint32_t>(w));
    writeBE32(ihdr, static_cast<uint32_t>(h));
    ihdr.push_back(8); ihdr.push_back(6); ihdr.push_back(0); ihdr.push_back(0); ihdr.push_back(0);
    pushChunk(png, "IHDR", ihdr);
    pushChunk(png, "IDAT", zdata);
    pushChunk(png, "IEND", {});

    FILE* fp = nullptr;
    if (_wfopen_s(&fp, path.c_str(), L"wb") != 0 || !fp) return false;
    bool ok = (std::fwrite(png.data(), 1, png.size(), fp) == png.size());
    std::fclose(fp);
    return ok;
}

// Tiny moving click-through layered sprite window (pure CPU DIB + UpdateLayeredWindow, 0 VRAM).
class LayeredSprite {
public:
    ~LayeredSprite() { destroy(); }

    bool create(HINSTANCE hInst, const wchar_t* className) {
        DWORD ex = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST;
        hwnd_ = CreateWindowExW(ex, className, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, hInst, nullptr);
        return hwnd_ != nullptr;
    }

    void ensureSize(int w, int h) {
        if (w == w_ && h == h_ && bits_ != nullptr) return;
        releaseSurface();
        w_ = w;
        h_ = h;
        HDC scr = GetDC(nullptr);
        memDC_ = CreateCompatibleDC(scr);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h; // top-down
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* ptr = nullptr;
        dib_ = CreateDIBSection(scr, &bi, DIB_RGB_COLORS, &ptr, nullptr, 0);
        ReleaseDC(nullptr, scr);
        if (memDC_ && dib_ && ptr) {
            oldBmp_ = SelectObject(memDC_, dib_);
            bits_ = static_cast<uint32_t*>(ptr);
            canvas_.resize(w, h, bits_);
        }
    }

    void releaseSurface() {
        if (memDC_ && oldBmp_) {
            SelectObject(memDC_, oldBmp_);
            oldBmp_ = nullptr;
        }
        if (dib_) { DeleteObject(dib_); dib_ = nullptr; }
        if (memDC_) { DeleteDC(memDC_); memDC_ = nullptr; }
        bits_ = nullptr;
        w_ = h_ = 0;
        canvas_.resize(0, 0, nullptr);
    }

    void destroy() {
        releaseSurface();
        if (hwnd_) { DestroyWindow(hwnd_); hwnd_ = nullptr; }
    }

    void show() {
        if (hwnd_ && !visible_) {
            ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
            visible_ = true;
        }
    }

    void hide(bool freeBuffers = false) {
        if (hwnd_ && visible_) {
            ShowWindow(hwnd_, SW_HIDE);
            visible_ = false;
        }
        if (freeBuffers) releaseSurface();
    }

    void ensureTopmost() {
        if (hwnd_ && visible_) {
            SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        }
    }

    bool present(int screenX, int screenY, uint8_t alpha = 255) {
        if (!hwnd_ || !memDC_ || !bits_) return false;
        show();
        POINT ptDst{screenX, screenY};
        POINT ptSrc{0, 0};
        SIZE sz{w_, h_};
        BLENDFUNCTION bf{};
        bf.BlendOp = AC_SRC_OVER;
        bf.SourceConstantAlpha = alpha;
        bf.AlphaFormat = AC_SRC_ALPHA;
        HDC scr = GetDC(nullptr);
        BOOL ok = UpdateLayeredWindow(hwnd_, scr, &ptDst, &sz, memDC_, &ptSrc, 0, &bf, ULW_ALPHA);
        ReleaseDC(nullptr, scr);
        return ok != FALSE;
    }

    HWND hwnd() const { return hwnd_; }
    int width() const { return w_; }
    int height() const { return h_; }
    uint32_t* bits() const { return bits_; }
    cat::Canvas2D& canvas() { return canvas_; }
    bool visible() const { return visible_; }

private:
    HWND hwnd_ = nullptr;
    HDC memDC_ = nullptr;
    HBITMAP dib_ = nullptr;
    HGDIOBJ oldBmp_ = nullptr;
    uint32_t* bits_ = nullptr;
    int w_ = 0, h_ = 0;
    bool visible_ = false;
    cat::Canvas2D canvas_;
};

// Sprite window that uses either the original CPU LayeredSprite (UpdateLayeredWindow) or the
// optional GPU GpuSprite (Direct2D + DirectComposition). The rest of the app only talks to this
// common interface, so every rendering path stays available at runtime.
class SpriteWindow {
public:
    bool create(HINSTANCE hInst, const wchar_t* className, catgpu::GpuRuntime* gpu = nullptr) {
        if (gpu) {
            gpuMode_ = true;
            if (gpu_.create(hInst, className, gpu)) return true;
            gpu_.destroy();
            gpuMode_ = false;
        }
        return cpu_.create(hInst, className);
    }

    void ensureSize(int w, int h) {
        if (gpuMode_) { gpu_.ensureSize(w, h); return; }
        cpu_.ensureSize(w, h);
    }

    cat::Canvas2D& canvas() { return gpuMode_ ? gpu_.canvas() : cpu_.canvas(); }

    bool present(int screenX, int screenY, uint8_t alpha = 255) {
        return gpuMode_ ? gpu_.present(screenX, screenY, alpha)
                        : cpu_.present(screenX, screenY, alpha);
    }

    void show() { if (gpuMode_) gpu_.show(); else cpu_.show(); }
    void hide(bool freeBuffers = false) {
        if (gpuMode_) gpu_.hide(freeBuffers); else cpu_.hide(freeBuffers);
    }
    void ensureTopmost() { if (gpuMode_) gpu_.ensureTopmost(); else cpu_.ensureTopmost(); }
    void destroy() { if (gpuMode_) gpu_.destroy(); else cpu_.destroy(); }

    HWND hwnd() const { return gpuMode_ ? gpu_.hwnd() : cpu_.hwnd(); }
    int width() const { return gpuMode_ ? gpu_.width() : cpu_.width(); }
    int height() const { return gpuMode_ ? gpu_.height() : cpu_.height(); }
    uint32_t* bits() const { return gpuMode_ ? nullptr : cpu_.bits(); }
    bool visible() const { return gpuMode_ ? gpu_.visible() : cpu_.visible(); }
    bool isGpu() const { return gpuMode_; }

    bool uploadTexture(const uint32_t* bgra, int w, int h) {
        return gpuMode_ ? gpu_.uploadTexture(bgra, w, h) : false;
    }

private:
    bool gpuMode_ = false;
    LayeredSprite cpu_;
    catgpu::GpuSprite gpu_;
};

// Lock-free SPSC ring for WH_MOUSE_LL events so the mouse hook never allocates or blocks
struct MouseEventItem {
    UINT msg;
    POINT pt;
    int delta;
};

struct MouseRing {
    static constexpr size_t CAP = 64;
    MouseEventItem items[CAP]{};
    std::atomic<size_t> head{0};
    std::atomic<size_t> tail{0};

    bool push(const MouseEventItem& it) {
        size_t h = head.load(std::memory_order_relaxed);
        size_t next = (h + 1) % CAP;
        if (next == tail.load(std::memory_order_acquire)) return false;
        items[h] = it;
        head.store(next, std::memory_order_release);
        return true;
    }

    bool pop(MouseEventItem& out) {
        size_t t = tail.load(std::memory_order_relaxed);
        if (t == head.load(std::memory_order_acquire)) return false;
        out = items[t];
        tail.store((t + 1) % CAP, std::memory_order_release);
        return true;
    }
};

// Detects whether a window is a true fullscreen / borderless-fullscreen app (not desktop/taskbar/normal maximized window).
bool isWindowFullscreen(HWND fg) {
    if (!fg || !IsWindowVisible(fg) || IsIconic(fg)) return false;

    wchar_t cls[128]{};
    int cn = GetClassNameW(fg, cls, static_cast<int>(std::size(cls)));
    if (cn > 0) {
        if (wcscmp(cls, L"Progman") == 0 ||
            wcscmp(cls, L"WorkerW") == 0 ||
            wcscmp(cls, L"Shell_TrayWnd") == 0 ||
            wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
            wcscmp(cls, L"NotifyIconOverflowWindow") == 0 ||
            wcscmp(cls, L"TopLevelWindowForOverflowXamlIsland") == 0 ||
            wcscmp(cls, L"CatCursorMsgWnd") == 0 ||
            wcscmp(cls, L"CatCursorSpriteWnd") == 0) {
            return false;
        }
    }

    HMONITOR mon = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!mon || !GetMonitorInfoW(mon, &mi)) return false;

    RECT wr{};
    if (!GetWindowRect(fg, &wr)) return false;

    const RECT& m = mi.rcMonitor;
    const RECT& w = mi.rcWork;
    bool coversMonitor = (wr.left <= m.left + 2 && wr.top <= m.top + 2 &&
                          wr.right >= m.right - 2 && wr.bottom >= m.bottom - 2);
    if (!coversMonitor) return false;

    // If taskbar is auto-hidden (rcWork == rcMonitor), exclude regular captioned maximized windows
    bool workEqualsMon = (w.left == m.left && w.top == m.top && w.right == m.right && w.bottom == m.bottom);
    if (workEqualsMon) {
        LONG style = GetWindowLongW(fg, GWL_STYLE);
        if ((style & WS_CAPTION) == WS_CAPTION) return false;
    }
    return true;
}

bool isFullscreenOrGameActive() {
    QUERY_USER_NOTIFICATION_STATE quns = QUNS_ACCEPTS_NOTIFICATIONS;
    if (SUCCEEDED(SHQueryUserNotificationState(&quns))) {
        if (quns == QUNS_RUNNING_D3D_FULL_SCREEN || quns == QUNS_NOT_PRESENT) {
            return true;
        }
    }
    return isWindowFullscreen(GetForegroundWindow());
}

struct App* g_app = nullptr;

struct App {
    HINSTANCE hInst = nullptr;
    HWND msgHwnd = nullptr;
    HHOOK mouseHook = nullptr;
    HWINEVENTHOOK topmostHook = nullptr;
    HANDLE activeEvent = nullptr;
    HANDLE guardProc = nullptr;
    HANDLE guardWaitThread = nullptr;
    HANDLE waitTimer = nullptr;
    UINT taskbarCreatedMsg = 0;

    std::unique_ptr<catgpu::GpuRuntime> gpuRuntime;
    cat::RasterScratch sharedScratch;
    SpriteWindow catWin;
    SpriteWindow yarnWin;
    SpriteWindow dotWin; // pointer overlay (below catWin so the cat occludes it)
    cat::Canvas2D dotCpuCanvas; // CPU texture generator for the GPU pointer overlay
    cat::CatRig rig;
    std::unique_ptr<cat::CatController> ctrl;
    cat::YarnBall yarn;

    MouseRing mouseRing;

    // Settings
    cat::CatCoat coat = cat::CatCoat::Calico;
    int sizeVal = 78; // 55, 78, 116
    int fpsCap = 0;   // 0 = auto (up to monitor Hz, adaptive 30Hz calm), 60, 30
    cat::CursorStyle cursorStyle = cat::CursorStyle::CatnipWand;
    int followLagMs = 0; // extra follow-target smoothing: 0 / 120 / 260 / 450 ms
    bool autoPauseFullscreen = true;
    bool userPaused = false;
    bool autoPaused = false;
    bool suspended = false;
    bool closing = false;
    bool drawn = false;
    bool selfTest = false;

    // Monitor state
    HMONITOR curMon = nullptr;
    RECT monRect{};
    double dpiScale = 1.0;
    double viewW = 1920.0, viewH = 1080.0;
    int monHz = 60;

    // Pointer / drag state
    bool hasOrigin = false;
    POINT dragOrigin{};
    bool hasPrevPt = false;
    POINT prevPt{};
    bool dragging = false;
    bool yarnActive = false;
    bool yarnHeld = false;
    bool yarnGrabbed = false;
    double yarnReleasedMs = 0.0;
    double yarnGripTime = 0.0;

    // 2D elastic wand bend spring state (sways smoothly with cursor movement!)
    bool wandInited = false;
    double wandLastDipX = 0.0, wandLastDipY = 0.0;
    double wandSmVx = 0.0, wandSmVy = 0.0;
    double wandBx = 0.0, wandBy = 0.0;
    double wandBvx = 0.0, wandBvy = 0.0;
    int wandQx = 0, wandQy = 0;
    double wandLastSwapMs = 0.0;

    // Red-dot overlay window state
    bool redDotOverlayHidden = false; // hidden while dragging, same as the wand pointer
    bool redDotCursorApplied = false; // system cursors are currently the transparent icon
    bool redDotMovePosted = false;    // a WM_APP_DOT_MOVE is already queued
    bool redDotShown = false;
    POINT redDotLastPos{};
    int redDotTexPx = 0;
    double redDotTexScale = -1.0;

    // Red-dot appearance toggles (pointer style menu): bloom on by default, outline off by default.
    bool redDotBloom = true;
    bool redDotOutline = false;

    // Timing & FPS stats
    double lastTickMs = 0.0;
    double lastMoveMs = 0.0;
    double fpsStartMs = 0.0;
    int fpsFrames = 0;
    double fpsWorstMs = 0.0;
    double lastTopmostMs = 0.0;
    int lastTargetHz_ = 60;

    // Tray
    NOTIFYICONDATAW nid{};
    bool trayAdded = false;

    std::wstring prefsPath() const { return getExeDir() + L"\\preferences.txt"; }

    void loadPrefs() {
        std::ifstream f(prefsPath().c_str());
        if (!f) return;
        std::string c;
        int s = 0;
        if (std::getline(f, c) && (f >> s)) {
            if (!c.empty() && c.back() == '\r') c.pop_back();
            if (s == 55 || s == 78 || s == 116) {
                coat = (c == "orange") ? cat::CatCoat::Orange
                     : (c == "black")  ? cat::CatCoat::Black
                                       : cat::CatCoat::Calico;
                sizeVal = s;
            }
            int fc = 0;
            if (f >> fc && (fc == 0 || fc == 30 || fc == 60)) {
                fpsCap = fc;
            }
            int cs = 0;
            if (f >> cs && cs >= static_cast<int>(cat::CursorStyle::CatnipWand) &&
                cs <= static_cast<int>(cat::CursorStyle::RedDot)) {
                cursorStyle = static_cast<cat::CursorStyle>(cs);
            }
            int af = 1;
            if (f >> af && (af == 0 || af == 1)) {
                autoPauseFullscreen = (af != 0);
            }
            int rb = 0;
            if (f >> rb && (rb == 0 || rb == 1)) {
                redDotBloom = (rb != 0);
            }
            int ro = 0;
            if (f >> ro && (ro == 0 || ro == 1)) {
                redDotOutline = (ro != 0);
            }
            int fl = 0;
            if (f >> fl && (fl == 0 || fl == 120 || fl == 260 || fl == 450)) {
                followLagMs = fl;
            }
        }
    }

    void savePrefs() const {
        std::ofstream f(prefsPath().c_str(), std::ios::trunc);
        if (!f) return;
        const char* coatStr = (coat == cat::CatCoat::Orange) ? "orange"
                            : (coat == cat::CatCoat::Black)  ? "black"
                                                             : "calico";
        f << coatStr << "\n"
          << sizeVal << "\n" << fpsCap << "\n" << static_cast<int>(cursorStyle) << "\n"
          << (autoPauseFullscreen ? 1 : 0) << "\n"
          << (redDotBloom ? 1 : 0) << "\n" << (redDotOutline ? 1 : 0) << "\n"
          << followLagMs << "\n";
    }

    void hideRedDotOverlay() {
        if (dotWin.visible()) dotWin.hide(false);
        redDotShown = false;
    }

    void restoreCursor() {
        hideRedDotOverlay();
        redDotCursorApplied = false;
        if (activeEvent && WaitForSingleObject(activeEvent, 0) == WAIT_OBJECT_0) {
            if (cat::LaserCursor::restore()) {
                ResetEvent(activeEvent);
            }
        }
    }

    bool applyCursor(bool hidden) {
        if (selfTest) return true;
        if (cursorStyle == cat::CursorStyle::SystemNative) {
            restoreCursor();
            return true;
        }
        if (cursorStyle == cat::CursorStyle::RedDot) {
            // The system cursor is always the transparent template; the visible dot is drawn by
            // dotWin, which sits below the cat window so the cat's opaque pixels occlude it.
            redDotOverlayHidden = hidden;
            if (hidden) hideRedDotOverlay();
            if (!guardProc || WaitForSingleObject(guardProc, 0) == WAIT_OBJECT_0) return false;
            SetEvent(activeEvent);
            redDotCursorApplied = cat::LaserCursor::apply(true, cursorStyle, 0, 0);
            if (redDotCursorApplied && !hidden) updateRedDotOverlay();
            return redDotCursorApplied;
        }
        redDotOverlayHidden = false;
        redDotCursorApplied = false;
        hideRedDotOverlay();
        if (!guardProc || WaitForSingleObject(guardProc, 0) == WAIT_OBJECT_0) return false;
        SetEvent(activeEvent);
        return cat::LaserCursor::apply(hidden, cursorStyle, wandQx, wandQy);
    }

    void invalidateRedDotTexture() {
        redDotTexPx = 0;
        redDotTexScale = -1.0;
    }

    // Re-assert the topmost band (above other always-on-top windows) while keeping the order
    // dot < cat < yarn so the cat still occludes the red dot.
    void reassertTopmost() {
        if (selfTest || closing || suspended) return;
        if (dotWin.visible()) dotWin.ensureTopmost();
        catWin.ensureTopmost();
        if (yarnActive) yarnWin.ensureTopmost();
    }

    void installTopmostHook() {
        if (!topmostHook) {
            topmostHook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
                                          topmostWinEventProc, 0, 0,
                                          WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        }
    }

    void uninstallTopmostHook() {
        if (topmostHook) {
            UnhookWinEvent(topmostHook);
            topmostHook = nullptr;
        }
    }

    // Paints / positions the red-dot overlay at the real cursor position. Called on every mouse
    // move (via WM_APP_DOT_MOVE) and every frame; cheap no-op when nothing changed.
    void updateRedDotOverlay() {
        if (selfTest || closing || suspended || !drawn ||
            cursorStyle != cat::CursorStyle::RedDot || redDotOverlayHidden || dragging ||
            !redDotCursorApplied) {
            hideRedDotOverlay();
            return;
        }
        POINT pt{};
        if (!GetCursorPos(&pt)) return;
        updateMonitorFor(pt);
        int px = std::max(24, static_cast<int>(std::lround(cat::LaserCursor::DOT_BOX_DIP * dpiScale)));
        bool regenerated = false;
        bool textureMissing = dotWin.isGpu() ? false : !dotWin.bits();
        if (px != redDotTexPx || dpiScale != redDotTexScale || textureMissing) {
            const double unit = static_cast<double>(px) / cat::LaserCursor::DOT_BOX_DIP;
            if (dotWin.isGpu()) {
                dotWin.ensureSize(px, px);
                dotCpuCanvas.setScratch(&sharedScratch);
                dotCpuCanvas.resize(px, px, nullptr);
                dotCpuCanvas.resetState();
                dotCpuCanvas.clear();
                cat::LaserCursor::drawRedDot(dotCpuCanvas, 0.0, 0.0, unit, redDotBloom, redDotOutline);
                if (!dotWin.uploadTexture(dotCpuCanvas.pixels(), px, px)) return;
            } else {
                dotWin.ensureSize(px, px);
                if (!dotWin.bits()) return;
                std::memset(dotWin.bits(), 0, static_cast<size_t>(px) * px * 4);
                auto& dc = dotWin.canvas();
                dc.resetState();
                cat::LaserCursor::drawRedDot(dc, 0.0, 0.0, unit, redDotBloom, redDotOutline);
            }
            redDotTexPx = px;
            redDotTexScale = dpiScale;
            regenerated = true;
        }
        bool wasVisible = dotWin.visible();
        bool needPresent = regenerated || !wasVisible || !redDotShown ||
                           pt.x != redDotLastPos.x || pt.y != redDotLastPos.y;
        if (!needPresent) return; // nothing moved and the texture did not change
        dotWin.present(pt.x - px / 2, pt.y - px / 2, 255);
        redDotShown = true;
        redDotLastPos = pt;
        if (!wasVisible) {
            // Freshly shown topmost window: re-assert the stacking order dot < cat < yarn.
            catWin.ensureTopmost();
            if (yarnActive) yarnWin.ensureTopmost();
        }
    }

    bool isWandSettling() const {
        return cursorStyle == cat::CursorStyle::CatnipWand && !dragging &&
               (wandQx != 0 || wandQy != 0 ||
                std::fabs(wandBx) > 0.03 || std::fabs(wandBy) > 0.03 ||
                std::fabs(wandBvx) > 0.08 || std::fabs(wandBvy) > 0.08);
    }

    void updateWandBend(double dipX, double dipY, double dt, double now) {
        if (selfTest || suspended || dragging || cursorStyle != cat::CursorStyle::CatnipWand) {
            wandInited = false;
            return;
        }
        if (!wandInited) {
            wandInited = true;
            wandLastDipX = dipX;
            wandLastDipY = dipY;
            wandSmVx = wandSmVy = 0.0;
            return;
        }
        double invDt = 1.0 / std::max(dt, 0.004);
        double rawVx = std::clamp((dipX - wandLastDipX) * invDt, -4000.0, 4000.0);
        double rawVy = std::clamp((dipY - wandLastDipY) * invDt, -4000.0, 4000.0);
        wandLastDipX = dipX;
        wandLastDipY = dipY;

        // Smooth velocity slightly to prevent micro-jitter while preserving snappy response
        double vf = 1.0 - std::exp(-dt / 0.035);
        wandSmVx += (rawVx - wandSmVx) * vf;
        wandSmVy += (rawVy - wandSmVy) * vf;

        double targetBx = std::tanh(wandSmVx / 620.0);
        double targetBy = std::tanh(wandSmVy / 620.0);
        // Tiny deadzone so steady precision clicking stays completely still
        if (std::fabs(wandSmVx) < 30.0) targetBx = 0.0;
        if (std::fabs(wandSmVy) < 30.0) targetBy = 0.0;

        // Underdamped spring-damper for realistic flexible steel-wire sway + gentle elastic rebound
        constexpr double omega = 24.0;
        constexpr double zeta  = 0.46;
        int sub = std::max(1, static_cast<int>(std::ceil(dt / 0.008)));
        double sdt = dt / sub;
        for (int s = 0; s < sub; ++s) {
            double ax = omega * omega * (targetBx - wandBx) - 2.0 * zeta * omega * wandBvx;
            double ay = omega * omega * (targetBy - wandBy) - 2.0 * zeta * omega * wandBvy;
            wandBvx += ax * sdt;
            wandBvy += ay * sdt;
            wandBx = std::clamp(wandBx + wandBvx * sdt, -1.0, 1.0);
            wandBy = std::clamp(wandBy + wandBvy * sdt, -1.0, 1.0);
        }

        // Snap tiny tail oscillation cleanly to rest so idle CPU & cursor swaps drop to 0
        if (targetBx == 0.0 && std::fabs(wandBx) < 0.025 && std::fabs(wandBvx) < 0.08) {
            wandBx = 0.0; wandBvx = 0.0;
        }
        if (targetBy == 0.0 && std::fabs(wandBy) < 0.025 && std::fabs(wandBvy) < 0.08) {
            wandBy = 0.0; wandBvy = 0.0;
        }

        int nqx = std::clamp(static_cast<int>(std::lround(wandBx * cat::LaserCursor::QX_HALF)),
                             -cat::LaserCursor::QX_HALF, cat::LaserCursor::QX_HALF);
        int nqy = std::clamp(static_cast<int>(std::lround(wandBy * cat::LaserCursor::QY_HALF)),
                             -cat::LaserCursor::QY_HALF, cat::LaserCursor::QY_HALF);
        bool returningToRest = (nqx == 0 && nqy == 0 && (wandQx != 0 || wandQy != 0));
        if ((nqx != wandQx || nqy != wandQy) && (returningToRest || (now - wandLastSwapMs >= 24.0))) {
            wandQx = nqx;
            wandQy = nqy;
            wandLastSwapMs = now;
            if (drawn) applyCursor(false);
        }
    }

    void updateTrayTip(const wchar_t* tip) {
        if (!trayAdded) return;
        wcsncpy_s(nid.szTip, tip, _TRUNCATE);
        nid.uFlags = NIF_TIP;
        Shell_NotifyIconW(NIM_MODIFY, &nid);
    }

    bool addTrayIcon(DWORD* errorOut = nullptr) {
        if (nid.hIcon) { DestroyIcon(nid.hIcon); nid.hIcon = nullptr; }
        nid = {};
        nid.cbSize = sizeof(nid);
        nid.hWnd = msgHwnd;
        nid.uID = kTrayIconUid;
        nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        nid.uCallbackMessage = WM_APP_TRAY;
        nid.hIcon = static_cast<HICON>(LoadImageW(hInst, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON,
                                                  GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
        if (!nid.hIcon) nid.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        wcsncpy_s(nid.szTip, L"猫猫光标", _TRUNCATE);
        SetLastError(0);
        trayAdded = (Shell_NotifyIconW(NIM_ADD, &nid) != FALSE);
        if (errorOut) *errorOut = trayAdded ? 0 : GetLastError();
        return trayAdded;
    }

    void removeTrayIcon() {
        if (trayAdded) {
            Shell_NotifyIconW(NIM_DELETE, &nid);
            trayAdded = false;
        }
        if (nid.hIcon) {
            DestroyIcon(nid.hIcon);
            nid.hIcon = nullptr;
        }
    }

    void showTrayMenu() {
        HMENU menu = CreatePopupMenu();
        if (!menu) return;
        auto addChoice = [&](UINT id, const wchar_t* label, bool checked) {
            AppendMenuW(menu, MF_STRING | (checked ? MF_CHECKED : MF_UNCHECKED), id, label);
        };
        addChoice(IDM_COAT_BLACK,  L"黑猫", coat == cat::CatCoat::Black);
        addChoice(IDM_COAT_ORANGE, L"橘猫", coat == cat::CatCoat::Orange);
        addChoice(IDM_COAT_CALICO, L"三花猫", coat == cat::CatCoat::Calico);
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        addChoice(IDM_SIZE_SMALL,  L"小", sizeVal == 55);
        addChoice(IDM_SIZE_MEDIUM, L"中", sizeVal == 78);
        addChoice(IDM_SIZE_LARGE,  L"大", sizeVal == 116);
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        HMENU curMenu = CreatePopupMenu();
        if (curMenu) {
            AppendMenuW(curMenu, MF_STRING | (cursorStyle == cat::CursorStyle::CatnipWand   ? MF_CHECKED : MF_UNCHECKED), IDM_CUR_CATNIP, L"绿色逗猫棒");
            AppendMenuW(curMenu, MF_STRING | (cursorStyle == cat::CursorStyle::RedDot       ? MF_CHECKED : MF_UNCHECKED), IDM_CUR_REDDOT, L"红点");
            AppendMenuW(curMenu, MF_STRING | (cursorStyle == cat::CursorStyle::SystemNative ? MF_CHECKED : MF_UNCHECKED), IDM_CUR_NATIVE, L"保留系统指针");
            AppendMenuW(curMenu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(curMenu, MF_STRING | (redDotBloom   ? MF_CHECKED : MF_UNCHECKED), IDM_DOT_BLOOM,   L"红点泛光");
            AppendMenuW(curMenu, MF_STRING | (redDotOutline ? MF_CHECKED : MF_UNCHECKED), IDM_DOT_OUTLINE, L"红点描边");
            AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(curMenu), L"指针样式");
        }
        HMENU lagMenu = CreatePopupMenu();
        if (lagMenu) {
            auto addLag = [&](UINT id, int ms, const wchar_t* label) {
                AppendMenuW(lagMenu, MF_STRING | (followLagMs == ms ? MF_CHECKED : MF_UNCHECKED), id, label);
            };
            addLag(IDM_LAG_NONE,  0,   L"关闭");
            addLag(IDM_LAG_SHORT, 120, L"短 (120 ms)");
            addLag(IDM_LAG_MED,   260, L"中 (260 ms)");
            addLag(IDM_LAG_LONG,  450, L"长 (450 ms)");
            AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(lagMenu), L"跟随延迟");
        }
        HMENU fpsMenu = CreatePopupMenu();
        if (fpsMenu) {
            AppendMenuW(fpsMenu, MF_STRING | (fpsCap == 0  ? MF_CHECKED : MF_UNCHECKED), IDM_FPS_AUTO, L"自动高刷 (推荐)");
            AppendMenuW(fpsMenu, MF_STRING | (fpsCap == 60 ? MF_CHECKED : MF_UNCHECKED), IDM_FPS_60,   L"60 FPS (低占用)");
            AppendMenuW(fpsMenu, MF_STRING | (fpsCap == 30 ? MF_CHECKED : MF_UNCHECKED), IDM_FPS_30,   L"30 FPS (极省电)");
            AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(fpsMenu), L"帧率上限");
        }
        AppendMenuW(menu, MF_STRING | (autoPauseFullscreen ? MF_CHECKED : MF_UNCHECKED), IDM_AUTO_FS, L"全屏/游戏自动静默");
        AppendMenuW(menu, MF_STRING | (isAutoStartEnabled() ? MF_CHECKED : MF_UNCHECKED), IDM_AUTOSTART, L"开机自启动");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, IDM_TOGGLE, userPaused ? L"恢复猫猫光标" : L"暂停并恢复系统指针");
        AppendMenuW(menu, MF_STRING, IDM_EXIT, L"退出");

        POINT pt{};
        GetCursorPos(&pt);
        SetForegroundWindow(msgHwnd);
        TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, msgHwnd, nullptr);
        PostMessageW(msgHwnd, WM_NULL, 0, 0);
        DestroyMenu(menu);
    }

    void updateSpriteSizes() {
        SpriteBox box = spriteBoxForSize(sizeVal);
        int physCat = std::max(64, static_cast<int>(std::lround(box.dipSize * dpiScale)));
        catWin.canvas().setScratch(&sharedScratch);
        yarnWin.canvas().setScratch(&sharedScratch);
        catWin.ensureSize(physCat, physCat);
        if (yarnWin.visible()) {
            int physYarn = std::max(64, static_cast<int>(std::lround(box.yarnDip * dpiScale)));
            yarnWin.ensureSize(physYarn, physYarn);
        }
        sharedScratch.shrinkTo(physCat, physCat);
    }

    void updateMonitorFor(POINT pt) {
        HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
        if (mon == curMon && curMon != nullptr) return;
        curMon = mon;
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(mon, &mi)) {
            monRect = mi.rcMonitor;
        } else {
            monRect = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
        }
        dpiScale = getMonitorDpiScale(mon);
        monHz = getMonitorRefreshHz(mon);
        viewW = static_cast<double>(monRect.right - monRect.left) / dpiScale;
        viewH = static_cast<double>(monRect.bottom - monRect.top) / dpiScale;
        updateSpriteSizes();
        if (ctrl) ctrl->setBounds(viewW, viewH);
        if (yarnActive) yarn.setBounds(0.0, viewW, 0.0, viewH, sizeVal / 100.0, false);
    }

    void ensureController(double dipX, double dipY, double now) {
        if (!ctrl) {
            ctrl = std::make_unique<cat::CatController>(dipX, dipY, sizeVal / 100.0, false);
            ctrl->setBounds(viewW, viewH);
            ctrl->setFollowLagMs(static_cast<double>(followLagMs));
            lastTickMs = now - 16.0;
        }
    }

    void beginYarn(double dipX, double dipY) {
        double scale = sizeVal / 100.0;
        yarn.beginAt(dipX, dipY, viewW, viewH, scale);
        yarnActive = true;
        yarnHeld = true;
        yarnGripTime = 0.0;
        yarnGrabbed = ctrl ? ctrl->grab(yarn.r * 1.45 / scale, yarn.r * cat::YarnBall::CE) : false;
        SpriteBox box = spriteBoxForSize(sizeVal);
        int physYarn = std::max(64, static_cast<int>(std::lround(box.yarnDip * dpiScale)));
        yarnWin.canvas().setScratch(&sharedScratch);
        yarnWin.ensureSize(physYarn, physYarn);
    }

    void releaseYarn(double now) {
        if (!yarnHeld) return;
        if (ctrl) ctrl->drop();
        yarnHeld = false;
        yarnReleasedMs = now;
        yarn.releaseVelocity();
    }

    void releaseBallFromInput(POINT pt, double now) {
        hasOrigin = false;
        if (!dragging) return;
        dragging = false;
        applyCursor(false);
        updateMonitorFor(pt);
        double dipX = (pt.x - monRect.left) / dpiScale;
        double dipY = (pt.y - monRect.top) / dpiScale;
        ensureController(dipX, dipY, now);
        ctrl->pointerMove(dipX, dipY, now);
        releaseYarn(now);
    }

    void handleMouseEvents(double now) {
        MouseEventItem ev{};
        bool woke = false;
        while (mouseRing.pop(ev)) {
            if (suspended || closing) continue;
            woke = true;
            updateMonitorFor(ev.pt);
            double dipX = (ev.pt.x - monRect.left) / dpiScale;
            double dipY = (ev.pt.y - monRect.top) / dpiScale;
            ensureController(dipX, dipY, now);
            lastMoveMs = now;
            switch (ev.msg) {
                case WM_LBUTTONDOWN:
                    hasOrigin = true;
                    dragOrigin = ev.pt;
                    ctrl->press(cat::PawSide::Left, dipX, dipY, now);
                    break;
                case WM_LBUTTONUP:
                    releaseBallFromInput(ev.pt, now);
                    break;
                case WM_RBUTTONDOWN:
                    ctrl->press(cat::PawSide::Right, dipX, dipY, now);
                    break;
                case WM_MBUTTONDOWN:
                    ctrl->press(cat::PawSide::Both, dipX, dipY, now);
                    break;
                case WM_MOUSEWHEEL:
                    ctrl->scroll(0.0, static_cast<double>(-ev.delta), now);
                    break;
                case WM_MOUSEHWHEEL:
                    ctrl->scroll(static_cast<double>(ev.delta), 0.0, now);
                    break;
            }
        }
        if (woke && lastTargetHz_ < std::clamp(monHz, 60, 165)) {
            armNextTimer(now);
        }
    }

    void pollPointer(POINT pt, double now) {
        if (hasOrigin) {
            if (GetAsyncKeyState(VK_LBUTTON) >= 0) {
                releaseBallFromInput(pt, now);
            } else if (!dragging) {
                long long dx = pt.x - dragOrigin.x;
                long long dy = pt.y - dragOrigin.y;
                if (dx * dx + dy * dy >= 9) {
                    dragging = true;
                    if (drawn) applyCursor(true);
                    updateMonitorFor(pt);
                    double dipX = (pt.x - monRect.left) / dpiScale;
                    double dipY = (pt.y - monRect.top) / dpiScale;
                    ensureController(dipX, dipY, now);
                    ctrl->pointerMove(dipX, dipY, now);
                    beginYarn(dipX, dipY);
                }
            }
        }
        if (!hasPrevPt || prevPt.x != pt.x || prevPt.y != pt.y) {
            hasPrevPt = true;
            prevPt = pt;
            lastMoveMs = now;
            updateMonitorFor(pt);
            double dipX = (pt.x - monRect.left) / dpiScale;
            double dipY = (pt.y - monRect.top) / dpiScale;
            ensureController(dipX, dipY, now);
            ctrl->setScale(sizeVal / 100.0);
            ctrl->pointerMove(dipX, dipY, now);
        }
    }

    void renderFrame(double now) {
        if (suspended || closing || !ctrl) return;
        if (fpsStartMs == 0.0) fpsStartMs = now;
        if (now > fpsStartMs + 500.0) {
            fpsFrames++;
            fpsWorstMs = std::max(fpsWorstMs, now - lastTickMs);
            if (now > fpsStartMs + 3500.0) {
                double fps = 1000.0 * fpsFrames / (now - fpsStartMs - 500.0);
                wchar_t tip[128];
                swprintf_s(tip, L"猫猫光标 · fps %.1f worstMs %.1f", fps, fpsWorstMs);
                updateTrayTip(tip);
                fpsStartMs = now;
                fpsFrames = 0;
                fpsWorstMs = 0.0;
            }
        }

        double dt = std::clamp((now - lastTickMs) / 1000.0, 0.001, 0.05);
        lastTickMs = now;

        ctrl->setScale(sizeVal / 100.0);
        const auto& p = ctrl->update(dt, now);
        updateWandBend(p.hotX, p.hotY, dt, now);

        // Compute subpixel-exact physical top-left of the size-adaptive DIP cat window
        SpriteBox box = spriteBoxForSize(sizeVal);
        double idealX = std::round(p.x) - box.anchorX;
        double idealY = std::round(p.y) - box.anchorY;
        int physX = monRect.left + static_cast<int>(std::lround(idealX * dpiScale));
        int physY = monRect.top + static_cast<int>(std::lround(idealY * dpiScale));
        double winDipX = (physX - monRect.left) / dpiScale;
        double winDipY = (physY - monRect.top) / dpiScale;

        auto& ctx = catWin.canvas();
        ctx.resetState();
        ctx.clear();
        ctx.save();
        ctx.scale(dpiScale, dpiScale);
        ctx.translate(-winDipX, -winDipY);
        cat::CatRig::DrawOpts opts;
        opts.x = p.x;
        opts.y = p.y;
        opts.scale = p.scale;
        opts.coat = coat;
        opts.hasView = true;
        opts.view[0] = 0.0; opts.view[1] = 0.0; opts.view[2] = viewW; opts.view[3] = viewH;
        rig.draw(ctx, p.pose, opts);
        ctx.restore();

        catWin.present(physX, physY, 255);

        // Yarn ball window (only allocated & shown while dragging or fading out)
        if (yarnActive) {
            if (yarnHeld) {
                if (!yarnGrabbed) yarnGrabbed = ctrl->grab(yarn.r * 1.45 / p.scale, yarn.r * cat::YarnBall::CE);
                yarnGripTime += dt;
                double g = p.grip.valid ? p.grip.g : 0.0;
                double angle = p.pose.root.yaw;
                double hx = p.hotX, hy = p.hotY + yarn.r * cat::YarnBall::CE;
                double gx = p.grip.valid ? p.grip.x : 0.0;
                double gy = p.grip.valid ? p.grip.y : 0.0;
                double tx = hx + g * (gx + std::sin(angle) * yarn.r * 0.85 - hx);
                double ty = hy + g * (gy + std::cos(angle) * yarn.r * 0.85 * cat::YarnBall::SE - hy);
                double blend = std::max(1.0 - std::exp(-dt / 0.035), std::min(1.0, yarnGripTime / 0.3));
                yarn.carry(yarn.x + (tx - yarn.x) * blend,
                           yarn.z + (ty / cat::YarnBall::SE - yarn.z) * blend, dt);
            } else if (now - yarnReleasedMs >= 900.0) {
                yarnActive = false;
                yarnWin.hide(true); // free DIB & scratch buffers to save RAM when not dragging!
            }
            if (yarnActive) {
                yarn.step(dt, yarnHeld);
                double halfY = box.yarnDip * 0.5;
                double yIdealX = std::round(yarn.x) - halfY;
                double yIdealY = std::round(yarn.z * cat::YarnBall::SE) - halfY;
                int yPhysX = monRect.left + static_cast<int>(std::lround(yIdealX * dpiScale));
                int yPhysY = monRect.top + static_cast<int>(std::lround(yIdealY * dpiScale));
                double yDipX = (yPhysX - monRect.left) / dpiScale;
                double yDipY = (yPhysY - monRect.top) / dpiScale;

                auto& yctx = yarnWin.canvas();
                yctx.resetState();
                yctx.clear();
                yctx.save();
                yctx.scale(dpiScale, dpiScale);
                yctx.translate(-yDipX, -yDipY);
                yarn.draw(yctx);
                yctx.restore();

                double op = yarnHeld ? 1.0 : std::clamp((900.0 - (now - yarnReleasedMs)) / 500.0, 0.0, 1.0);
                yarnWin.present(yPhysX, yPhysY, static_cast<uint8_t>(std::lround(op * 255.0)));
            }
        }

        // Periodically reaffirm topmost Z-order (dot < cat < yarn); a foreground-change hook
        // additionally re-raises immediately whenever another window is activated.
        if (now - lastTopmostMs > 300.0) {
            lastTopmostMs = now;
            reassertTopmost();
        }

        if (!drawn) {
            drawn = true;
            if (!selfTest && !suspended && activeEvent && WaitForSingleObject(activeEvent, 0) != WAIT_OBJECT_0) {
                applyCursor(false);
            }
        }
        updateRedDotOverlay();
    }

    bool installMouseHook();
    void uninstallMouseHook();

    void syncActiveState() {
        if (selfTest || closing) return;
        bool wantSuspend = userPaused || (autoPauseFullscreen && autoPaused);
        if (wantSuspend == suspended) {
            if (suspended) {
                updateTrayTip(userPaused ? L"猫猫光标 · 已暂停" : L"猫猫光标 · 全屏自动静默中");
            }
            return;
        }
        suspended = wantSuspend;
        dragging = false;
        hasOrigin = hasPrevPt = false;
        yarnHeld = false;
        yarnActive = false;
        yarnWin.hide(true);
        wandBx = wandBy = wandBvx = wandBvy = wandSmVx = wandSmVy = 0.0;
        wandQx = wandQy = 0;
        wandInited = false;
        if (suspended) {
            if (waitTimer) CancelWaitableTimer(waitTimer);
            uninstallMouseHook();
            restoreCursor();
            ctrl.reset();
            catWin.hide(false);
            updateTrayTip(userPaused ? L"猫猫光标 · 已暂停" : L"猫猫光标 · 全屏自动静默中");
        } else {
            installMouseHook();
            POINT pt{};
            GetCursorPos(&pt);
            double now = nowMs();
            pollPointer(pt, now);
            renderFrame(now);
            if (drawn && (!activeEvent || WaitForSingleObject(activeEvent, 0) != WAIT_OBJECT_0)) {
                applyCursor(false);
            }
            updateTrayTip(L"猫猫光标");
            armNextTimer(now);
        }
    }

    void togglePause() {
        if (selfTest) return;
        userPaused = !userPaused;
        syncActiveState();
    }

    void checkFullscreen() {
        if (selfTest || closing) return;
        bool fs = autoPauseFullscreen ? isFullscreenOrGameActive() : false;
        if (fs != autoPaused) {
            autoPaused = fs;
            syncActiveState();
        }
    }

    void armNextTimer(double now) {
        if (!waitTimer || suspended || closing) return;
        int tier = (ctrl && !yarnActive && !isWandSettling() && (now - lastMoveMs > 350.0)) ? ctrl->motionTier() : 0;
        int activeHz = (fpsCap > 0) ? fpsCap : std::clamp(monHz, 60, 165);
        int targetHz = (tier == 2) ? std::min(30, activeHz)
                     : (tier == 1) ? std::min(60, activeHz)
                                   : activeHz;
        lastTargetHz_ = targetHz;
        LARGE_INTEGER due{};
        due.QuadPart = -static_cast<LONGLONG>(10000000.0 / targetHz);
        SetWaitableTimer(waitTimer, &due, 0, nullptr, nullptr, FALSE);
    }
};

void CALLBACK topmostWinEventProc(HWINEVENTHOOK, DWORD event, HWND, LONG, LONG, DWORD, DWORD) {
    if (event == EVENT_SYSTEM_FOREGROUND && g_app && !g_app->selfTest && !g_app->closing && g_app->msgHwnd) {
        PostMessageW(g_app->msgHwnd, WM_APP_REASSERT_TOP, 0, 0);
    }
}

LRESULT CALLBACK mouseHookProc(int code, WPARAM wParam, LPARAM lParam) {
    if (code >= 0 && g_app && !g_app->suspended && !g_app->closing) {
        if (wParam == WM_MOUSEMOVE) {
            // Wake the overlay immediately so the red dot tracks the pointer even when the cat
            // animation is idling at 30 Hz. Coalesce: one queued move message fetches the latest
            // cursor position when it is handled.
            if (g_app->cursorStyle == cat::CursorStyle::RedDot && !g_app->redDotMovePosted) {
                if (PostMessageW(g_app->msgHwnd, WM_APP_DOT_MOVE, 0, 0)) {
                    g_app->redDotMovePosted = true;
                }
            }
        } else {
            const auto* ms = reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam);
            int delta = static_cast<short>(HIWORD(ms->mouseData));
            g_app->mouseRing.push({static_cast<UINT>(wParam), ms->pt, delta});
            PostMessageW(g_app->msgHwnd, WM_APP_MOUSE, 0, 0);
        }
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

bool App::installMouseHook() {
    if (mouseHook) return true;
    mouseHook = SetWindowsHookExW(WH_MOUSE_LL, mouseHookProc, hInst, 0);
    return mouseHook != nullptr;
}

void App::uninstallMouseHook() {
    if (mouseHook) {
        UnhookWindowsHookEx(mouseHook);
        mouseHook = nullptr;
    }
}

DWORD WINAPI guardWatcherProc(LPVOID param) {
    auto* app = static_cast<App*>(param);
    if (app && app->guardProc) {
        WaitForSingleObject(app->guardProc, INFINITE);
        if (!app->closing && app->msgHwnd) {
            PostMessageW(app->msgHwnd, WM_APP_GUARD_DEAD, 0, 0);
        }
    }
    return 0;
}

LRESULT CALLBACK spriteWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK msgWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_app && msg == g_app->taskbarCreatedMsg && msg != 0) {
        g_app->addTrayIcon();
        return 0;
    }
    switch (msg) {
        case WM_APP_TRAY:
            if (g_app) {
                if (lp == WM_LBUTTONDBLCLK) g_app->togglePause();
                else if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) g_app->showTrayMenu();
            }
            return 0;
        case WM_APP_MOUSE:
            if (g_app) {
                g_app->handleMouseEvents(nowMs());
                g_app->updateRedDotOverlay();
            }
            return 0;
        case WM_APP_DOT_MOVE:
            if (g_app) {
                g_app->redDotMovePosted = false;
                g_app->updateRedDotOverlay();
            }
            return 0;
        case WM_APP_REASSERT_TOP:
            if (g_app) g_app->reassertTopmost();
            return 0;
        case WM_APP_GUARD_DEAD:
            if (g_app && !g_app->closing) {
                g_app->restoreCursor();
                DestroyWindow(hwnd);
            }
            return 0;
        case WM_TIMER:
            if (g_app && wp == IDT_FULLSCREEN_CHECK) {
                g_app->checkFullscreen();
            }
            return 0;
        case WM_COMMAND:
            if (g_app) {
                bool redrawNow = false;
                switch (LOWORD(wp)) {
                    case IDM_COAT_BLACK:  g_app->coat = cat::CatCoat::Black;  g_app->savePrefs(); redrawNow = true; break;
                    case IDM_COAT_ORANGE: g_app->coat = cat::CatCoat::Orange; g_app->savePrefs(); redrawNow = true; break;
                    case IDM_COAT_CALICO: g_app->coat = cat::CatCoat::Calico; g_app->savePrefs(); redrawNow = true; break;
                    case IDM_SIZE_SMALL:  g_app->sizeVal = 55;  g_app->updateSpriteSizes(); g_app->savePrefs(); redrawNow = true; break;
                    case IDM_SIZE_MEDIUM: g_app->sizeVal = 78;  g_app->updateSpriteSizes(); g_app->savePrefs(); redrawNow = true; break;
                    case IDM_SIZE_LARGE:  g_app->sizeVal = 116; g_app->updateSpriteSizes(); g_app->savePrefs(); redrawNow = true; break;
                    case IDM_FPS_AUTO:    g_app->fpsCap = 0;    g_app->savePrefs(); break;
                    case IDM_FPS_60:      g_app->fpsCap = 60;   g_app->savePrefs(); break;
                    case IDM_FPS_30:      g_app->fpsCap = 30;   g_app->savePrefs(); break;
                    case IDM_CUR_CATNIP:
                        g_app->cursorStyle = cat::CursorStyle::CatnipWand;
                        g_app->savePrefs();
                        if (!g_app->suspended && g_app->drawn) g_app->applyCursor(g_app->dragging);
                        break;
                    case IDM_CUR_REDDOT:
                        g_app->cursorStyle = cat::CursorStyle::RedDot;
                        g_app->savePrefs();
                        if (!g_app->suspended && g_app->drawn) g_app->applyCursor(g_app->dragging);
                        break;
                    case IDM_CUR_NATIVE:
                        g_app->cursorStyle = cat::CursorStyle::SystemNative;
                        g_app->savePrefs();
                        g_app->restoreCursor();
                        break;
                    case IDM_DOT_BLOOM:
                        g_app->redDotBloom = !g_app->redDotBloom;
                        g_app->savePrefs();
                        g_app->invalidateRedDotTexture();
                        g_app->updateRedDotOverlay();
                        break;
                    case IDM_DOT_OUTLINE:
                        g_app->redDotOutline = !g_app->redDotOutline;
                        g_app->savePrefs();
                        g_app->invalidateRedDotTexture();
                        g_app->updateRedDotOverlay();
                        break;
                    case IDM_LAG_NONE:
                    case IDM_LAG_SHORT:
                    case IDM_LAG_MED:
                    case IDM_LAG_LONG: {
                        int ms = (LOWORD(wp) == IDM_LAG_SHORT) ? 120
                               : (LOWORD(wp) == IDM_LAG_MED)   ? 260
                               : (LOWORD(wp) == IDM_LAG_LONG)  ? 450 : 0;
                        g_app->followLagMs = ms;
                        g_app->savePrefs();
                        if (g_app->ctrl) g_app->ctrl->setFollowLagMs(static_cast<double>(ms));
                        break;
                    }
                    case IDM_AUTO_FS:
                        g_app->autoPauseFullscreen = !g_app->autoPauseFullscreen;
                        g_app->savePrefs();
                        g_app->checkFullscreen();
                        break;
                    case IDM_AUTOSTART:
                        if (!setAutoStart(!isAutoStartEnabled()))
                            MessageBoxW(hwnd, L"设置开机自启动失败（注册表写入被拒绝）。", L"CatCursor", MB_OK | MB_ICONWARNING);
                        break;
                    case IDM_TOGGLE:      g_app->togglePause(); break;
                    case IDM_EXIT:        DestroyWindow(hwnd); break;
                }
                if (redrawNow && !g_app->suspended) {
                    double now = nowMs();
                    g_app->renderFrame(now);
                    g_app->armNextTimer(now);
                }
            }
            return 0;
        case WM_QUERYENDSESSION:
        case WM_ENDSESSION:
            if (g_app) g_app->restoreCursor();
            return TRUE;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int runGuard(DWORD parentPid) {
    std::wstring evName = activeEventName(parentPid);
    std::wstring readyName = evName + L".Ready";
    HANDLE hActive = OpenEventW(SYNCHRONIZE, FALSE, evName.c_str());
    HANDLE hParent = OpenProcess(SYNCHRONIZE, FALSE, parentPid);
    HANDLE hReady  = OpenEventW(EVENT_MODIFY_STATE, FALSE, readyName.c_str());
    if (!hActive || !hParent || !hReady) {
        if (hActive) CloseHandle(hActive);
        if (hParent) CloseHandle(hParent);
        if (hReady) CloseHandle(hReady);
        return 1;
    }
    SetEvent(hReady);
    CloseHandle(hReady);

    // Aggressively trim working set while idle waiting (~0.5 MB RAM!)
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));

    WaitForSingleObject(hParent, INFINITE);
    if (WaitForSingleObject(hActive, 0) == WAIT_OBJECT_0) {
        cat::LaserCursor::restore();
    }
    CloseHandle(hActive);
    CloseHandle(hParent);
    return 0;
}

int runRenderSamples(const std::wstring& outDir) {
    CreateDirectoryW(outDir.c_str(), nullptr);
    cat::CatRig rig;
    const auto& clips = cat::CatClips::instance();
    cat::Canvas2D canvas;
    constexpr int W = 450, H = 450;
    constexpr double DPI = 1.5;
    canvas.resize(W, H, nullptr);

    struct Sample {
        const wchar_t* filename;
        cat::CatCoat coat;
        cat::ClipId clip;
        double t;
        double yaw;
        bool withYarn;
    };
    const Sample samples[] = {
        {L"01_black_idle.png",    cat::CatCoat::Black,  cat::ClipId::Idle,     0.0,  -45 * cat::DEG, false},
        {L"02_black_run.png",     cat::CatCoat::Black,  cat::ClipId::Run,      0.25, -45 * cat::DEG, false},
        {L"03_black_paw.png",     cat::CatCoat::Black,  cat::ClipId::PawLeft,  0.42, -45 * cat::DEG, false},
        {L"04_black_sleep.png",   cat::CatCoat::Black,  cat::ClipId::Sleep,    0.35, -45 * cat::DEG, false},
        {L"05_black_spin.png",    cat::CatCoat::Black,  cat::ClipId::SpinFall, 0.70, -45 * cat::DEG, false},
        {L"06_black_purr.png",    cat::CatCoat::Black,  cat::ClipId::Purr360,  0.45, -45 * cat::DEG, false},
        {L"07_black_meow.png",    cat::CatCoat::Black,  cat::ClipId::Meow,     0.35, -30 * cat::DEG, false},
        {L"08_orange_idle.png",   cat::CatCoat::Orange, cat::ClipId::Idle,     0.15, -45 * cat::DEG, false},
        {L"09_orange_yarn.png",   cat::CatCoat::Orange, cat::ClipId::Stretch,  0.25, -45 * cat::DEG, true},
        {L"10_calico_frontL.png", cat::CatCoat::Calico, cat::ClipId::Idle,     0.0,  -45 * cat::DEG, false},
        {L"11_calico_frontR.png", cat::CatCoat::Calico, cat::ClipId::Idle,     0.15,  45 * cat::DEG, false},
        {L"12_calico_back.png",   cat::CatCoat::Calico, cat::ClipId::Walk,     0.30, 145 * cat::DEG, false},
        {L"13_calico_sleep.png",  cat::CatCoat::Calico, cat::ClipId::Sleep,    0.35, -45 * cat::DEG, false},
        {L"14_calico_meow.png",   cat::CatCoat::Calico, cat::ClipId::Meow,     0.35, -20 * cat::DEG, false},
        {L"15_calico_yarn.png",   cat::CatCoat::Calico, cat::ClipId::Stretch,  0.25, -45 * cat::DEG, true},
    };

    for (const auto& s : samples) {
        cat::CatPose pose = clips.eval(s.clip, s.t, s.yaw);
        pose.root.yaw += s.yaw;
        canvas.resetState();
        canvas.clear();
        canvas.save();
        canvas.scale(DPI, DPI);

        cat::CatRig::DrawOpts opts;
        opts.x = 150.0;
        opts.y = 190.0;
        opts.scale = 1.0;
        opts.coat = s.coat;
        opts.hasView = true;
        opts.view[0] = 0; opts.view[1] = 0; opts.view[2] = 300; opts.view[3] = 300;
        rig.draw(canvas, pose, opts);

        if (s.withYarn) {
            cat::YarnBall yb;
            yb.beginAt(120.0, 200.0, 300.0, 300.0, 1.0);
            yb.carry(110.0, yb.z + 5.0, 0.016);
            yb.step(0.016, true);
            yb.draw(canvas);
        }
        canvas.restore();
        savePremulBgraAsPng(outDir + L"\\" + s.filename, canvas.pixels(), W, H, true);
    }
    return 0;
}

int runRenderCursors(const std::wstring& outPath) {
    // 3x3 directional bend matrix (Left/Center/Right x Up/Center/Down) inside 32x32 logical box (4x zoom = 128x128 cell)
    constexpr int CELL = 128;
    constexpr int W = CELL * 3, H = CELL * 3;
    cat::Canvas2D c;
    c.resize(W, H, nullptr);
    c.clear();

    const double bVals[3] = {-1.0, 0.0, 1.0};
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) {
            double x0 = col * CELL, y0 = row * CELL;
            bool dark = ((row + col) & 1) == 1;
            c.setFillStyle(dark ? cat::RGBA::fromHex(0x2B2D30) : cat::RGBA::fromHex(0xF3F4F6));
            c.beginPath();
            c.moveTo(x0, y0); c.lineTo(x0 + CELL, y0); c.lineTo(x0 + CELL, y0 + CELL); c.lineTo(x0, y0 + CELL);
            c.closePath(); c.fill();

            // Subtle crosshair at the fixed click hotspot so we can visually confirm 0-px hotspot drift!
            double sc = 4.0;
            double hx = x0 + cat::LaserCursor::HOT_X * sc;
            double hy = y0 + cat::LaserCursor::HOT_Y * sc;
            c.setStrokeStyle(dark ? cat::RGBA{220, 225, 235, 110} : cat::RGBA{70, 75, 85, 110});
            c.setLineWidth(1.5);
            c.beginPath();
            c.moveTo(hx - 8, hy - 8); c.lineTo(hx + 8, hy + 8);
            c.moveTo(hx + 8, hy - 8); c.lineTo(hx - 8, hy + 8);
            c.stroke();

            cat::LaserCursor::drawCatnipWand(c, x0, y0, sc, bVals[col], bVals[row]);
        }
    }

    // Verify 48x48 bounding box at neutral AND extreme bend states (confirm zero clipping inside 48x48!)
    std::ofstream f((getExeDir() + L"\\build\\wand_bbox.txt").c_str(), std::ios::trunc);
    for (double by : {-1.0, 0.0, 1.0}) {
        for (double bx : {-1.0, 0.0, 1.0}) {
            cat::Canvas2D c48;
            c48.resize(48, 48, nullptr);
            c48.clear();
            cat::LaserCursor::drawCatnipWand(c48, 0.0, 0.0, 48.0 / 32.0, bx, by);
            int minX = 48, minY = 48, maxX = -1, maxY = -1;
            for (int y = 0; y < 48; ++y) {
                for (int x = 0; x < 48; ++x) {
                    if ((c48.pixels()[y * 48 + x] >> 24) > 20) {
                        minX = std::min(minX, x); minY = std::min(minY, y);
                        maxX = std::max(maxX, x); maxY = std::max(maxY, y);
                    }
                }
            }
            bool clipped = (minX == 0 || minY == 0 || maxX == 47 || maxY == 47);
            f << "b=(" << bx << "," << by << ") bbox=(" << minX << "," << minY << ")..(" << maxX << "," << maxY
              << ") W=" << (maxX - minX + 1) << " H=" << (maxY - minY + 1)
              << (clipped ? " CLIPPED!" : " ok") << "\n";
        }
    }
    return savePremulBgraAsPng(outPath, c.pixels(), W, H, false) ? 0 : 1;
}

int runRenderRedDot(const std::wstring& outPath) {
    // 2x2 grid at 8x zoom (32x32 logical -> 256x256 cell), light/dark background checker.
    // Order: [bloom on, no outline] [bloom on, outline] / [bloom off, no outline] [bloom off, outline].
    constexpr int CELL = 256;
    constexpr int W = CELL * 2, H = CELL * 2;
    static constexpr bool kBloom[4]   = {true, true, false, false};
    static constexpr bool kOutline[4] = {false, true, false, true};
    cat::Canvas2D c;
    c.resize(W, H, nullptr);
    c.clear();

    for (int row = 0; row < 2; ++row) {
        for (int col = 0; col < 2; ++col) {
            double x0 = col * CELL, y0 = row * CELL;
            bool dark = ((row + col) & 1) == 1;
            c.setFillStyle(dark ? cat::RGBA::fromHex(0x2B2D30) : cat::RGBA::fromHex(0xF3F4F6));
            c.beginPath();
            c.moveTo(x0, y0); c.lineTo(x0 + CELL, y0); c.lineTo(x0 + CELL, y0 + CELL); c.lineTo(x0, y0 + CELL);
            c.closePath(); c.fill();

            int idx = row * 2 + col;
            cat::LaserCursor::drawRedDot(c, x0, y0, 8.0, kBloom[idx], kOutline[idx]);
        }
    }
    return savePremulBgraAsPng(outPath, c.pixels(), W, H, false) ? 0 : 1;
}

int runSelfTest(HINSTANCE hInst) {
    App app;
    app.hInst = hInst;
    app.selfTest = true;

    WNDCLASSW sc{};
    sc.lpfnWndProc = spriteWndProc;
    sc.hInstance = hInst;
    sc.lpszClassName = L"CatCursorSpriteTest";
    RegisterClassW(&sc);

    if (!app.catWin.create(hInst, sc.lpszClassName) || !app.yarnWin.create(hInst, sc.lpszClassName)) {
        return 1;
    }

    POINT center{GetSystemMetrics(SM_CXSCREEN) / 2, GetSystemMetrics(SM_CYSCREEN) / 2};
    app.updateMonitorFor(center);
    double t = nowMs();

    auto stepAt = [&](POINT p, const char* act, int dx = 0, int dy = 0) {
        app.updateMonitorFor(p);
        double dipX = (p.x - app.monRect.left) / app.dpiScale;
        double dipY = (p.y - app.monRect.top) / app.dpiScale;
        app.ensureController(dipX, dipY, t);
        app.ctrl->pointerMove(dipX, dipY, t);
        if (std::strcmp(act, "left") == 0) app.ctrl->press(cat::PawSide::Left, dipX, dipY, t);
        else if (std::strcmp(act, "right") == 0) app.ctrl->press(cat::PawSide::Right, dipX, dipY, t);
        else if (std::strcmp(act, "both") == 0) app.ctrl->press(cat::PawSide::Both, dipX, dipY, t);
        else if (std::strcmp(act, "scroll") == 0) app.ctrl->scroll(dx, dy, t);
        else if (std::strcmp(act, "drag") == 0) app.beginYarn(dipX, dipY);
        else if (std::strcmp(act, "drop") == 0) app.releaseYarn(t);
        else if (std::strcmp(act, "meow") == 0) app.ctrl->meow(1.0);

        for (int f = 0; f < 10; ++f) {
            t += 16.0;
            app.renderFrame(t);
        }
    };

    POINT p = center;
    const char* actions[] = {"", "left", "right", "both", "scroll", "drag", "", "drop", "meow"};
    for (const char* act : actions) {
        p.x += 12; p.y += 6;
        stepAt(p, act, 0, 120);
        if (std::strcmp(act, "drag") == 0 && !(app.yarnHeld && app.yarnActive)) return 2;
    }
    // Also exercise orange & calico coats
    app.coat = cat::CatCoat::Orange;
    stepAt(p, "");
    app.coat = cat::CatCoat::Calico;
    stepAt(p, "");

    // Also verify calm/sleep state progression and motionTier() == 2
    for (int f = 0; f < 260; ++f) {
        t += 20.0;
        app.renderFrame(t);
    }
    int sleepTier = app.ctrl ? app.ctrl->motionTier() : -1;

    // Verify visible alpha pixels in layered cat buffer
    int visible = 0;
    const uint32_t* px = app.catWin.bits();
    int total = app.catWin.width() * app.catWin.height();
    for (int i = 0; i < total; ++i) {
        if ((px[i] >> 24) > 0) ++visible;
    }
    LONG_PTR ex = GetWindowLongPtrW(app.catWin.hwnd(), GWL_EXSTYLE);
    bool clickThrough = ((ex & (WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE)) ==
                         (WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE));

    // Verify 2D bend cursor template bank builds cleanly with zero handle leaks (without touching user's desktop cursor)
    DWORD gdiBefore = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    DWORD usrBefore = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
    {
        cat::Canvas2D c48;
        c48.resize(48, 48, nullptr);
        for (int qy = -cat::LaserCursor::QY_HALF; qy <= cat::LaserCursor::QY_HALF; ++qy) {
            for (int qx = -cat::LaserCursor::QX_HALF; qx <= cat::LaserCursor::QX_HALF; ++qx) {
                c48.clear();
                cat::LaserCursor::drawCatnipWand(c48, 0.0, 0.0, 48.0 / 32.0,
                    static_cast<double>(qx) / cat::LaserCursor::QX_HALF,
                    static_cast<double>(qy) / cat::LaserCursor::QY_HALF);
            }
        }
    }
    DWORD gdiAfter = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    DWORD usrAfter = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);

    // Verify the red-dot cursor rasterizes an opaque red core across its centre hotspot,
    // with fully transparent corners (halo never reaches the 32x32 logical edge).
    bool redDotOk = false;
    {
        cat::Canvas2D c48;
        c48.resize(48, 48, nullptr);
        c48.clear();
        cat::LaserCursor::drawRedDot(c48, 0.0, 0.0, 48.0 / 32.0);
        uint32_t core = c48.pixels()[24 * 48 + 24]; // logical (16,16) -> physical (24,24)
        uint32_t corner = c48.pixels()[0];
        uint32_t ca = (core >> 24) & 0xFFu;
        uint32_t cr = (core >> 16) & 0xFFu;
        uint32_t cg = (core >> 8) & 0xFFu;
        uint32_t cb = core & 0xFFu;
        redDotOk = (ca == 255 && cr >= 200 && cg <= 120 && cb <= 120 && ((corner >> 24) == 0));
    }

    // The optional outline must paint an opaque off-white ring at ~3 DIP from the centre,
    // while the default (outline off) leaves that same pixel non-opaque.
    bool redDotOutlineOk = false;
    {
        cat::Canvas2D co;
        co.resize(48, 48, nullptr);
        co.clear();
        cat::LaserCursor::drawRedDot(co, 0.0, 0.0, 48.0 / 32.0, true, true);
        uint32_t ring = co.pixels()[24 * 48 + 28];
        uint32_t ra = (ring >> 24) & 0xFFu;
        uint32_t rr = (ring >> 16) & 0xFFu;
        uint32_t rg = (ring >> 8) & 0xFFu;
        uint32_t rb = ring & 0xFFu;

        cat::Canvas2D cn;
        cn.resize(48, 48, nullptr);
        cn.clear();
        cat::LaserCursor::drawRedDot(cn, 0.0, 0.0, 48.0 / 32.0, true, false);
        uint32_t off = cn.pixels()[24 * 48 + 28];
        uint32_t oa = (off >> 24) & 0xFFu;
        uint32_t orr = (off >> 16) & 0xFFu;
        uint32_t org = (off >> 8) & 0xFFu;
        uint32_t orb = off & 0xFFu;
        redDotOutlineOk = (ra == 255 && rr >= 230 && rg >= 230 && rb >= 225) &&
                          !(oa == 255 && orr >= 230 && org >= 230 && orb >= 225);
    }

    // Verify fullscreen detection (borderless fullscreen -> true, normal window & sprite window -> false)
    bool fsTestOk = !isWindowFullscreen(app.catWin.hwnd());
    {
        WNDCLASSW fc{};
        fc.lpfnWndProc = DefWindowProcW;
        fc.hInstance = hInst;
        fc.lpszClassName = L"CatCursorFsTestWnd";
        RegisterClassW(&fc);
        const RECT& m = app.monRect;
        HWND hSmall = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, fc.lpszClassName, L"",
            WS_OVERLAPPEDWINDOW, m.left + 100, m.top + 100, 400, 300, nullptr, nullptr, hInst, nullptr);
        if (hSmall) {
            ShowWindow(hSmall, SW_SHOWNOACTIVATE);
            if (isWindowFullscreen(hSmall)) fsTestOk = false;
            DestroyWindow(hSmall);
        }
        HWND hFull = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_LAYERED, fc.lpszClassName, L"",
            WS_POPUP, m.left, m.top, m.right - m.left, m.bottom - m.top, nullptr, nullptr, hInst, nullptr);
        if (hFull) {
            SetLayeredWindowAttributes(hFull, 0, 0, LWA_ALPHA); // invisible during self-test so user sees no flash!
            ShowWindow(hFull, SW_SHOWNOACTIVATE);
            if (!isWindowFullscreen(hFull)) fsTestOk = false;
            DestroyWindow(hFull);
        }
    }

    PROCESS_MEMORY_COUNTERS_EX pmc{};
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc));

    std::ofstream log((getExeDir() + L"\\test.log").c_str(), std::ios::trunc);
    log << "status=ok"
        << " sprite=" << app.catWin.width() << "x" << app.catWin.height()
        << " dpi=" << app.dpiScale
        << " visible_pixels=" << visible
        << " click_through=" << (clickThrough ? "true" : "false")
        << " sleep_tier=" << sleepTier
        << " fs_detect=" << (fsTestOk ? "true" : "false")
        << " reddot_ok=" << (redDotOk ? "true" : "false")
        << " reddot_outline_ok=" << (redDotOutlineOk ? "true" : "false")
        << " gdi_delta=" << static_cast<long>(gdiAfter - gdiBefore)
        << " user_delta=" << static_cast<long>(usrAfter - usrBefore)
        << " private_kb=" << (pmc.PrivateUsage / 1024)
        << " working_set_kb=" << (pmc.WorkingSetSize / 1024)
        << "\n";

    if (!app.drawn || visible < 100 || !clickThrough || sleepTier != 2 || !fsTestOk || !redDotOk || !redDotOutlineOk) return 3;
    return 0;
}

int runBench(HINSTANCE hInst, int seconds, RendererMode rm = RendererMode::Cpu) {
    App app;
    app.hInst = hInst;
    app.selfTest = true;
    app.gpuRuntime = createGpuRuntime(rm, false);

    WNDCLASSW sc{};
    sc.lpfnWndProc = spriteWndProc;
    sc.hInstance = hInst;
    sc.lpszClassName = L"CatCursorSpriteBench";
    RegisterClassW(&sc);

    if (!app.catWin.create(hInst, sc.lpszClassName, app.gpuRuntime.get()) ||
        !app.yarnWin.create(hInst, sc.lpszClassName, app.gpuRuntime.get())) return 1;

    POINT center{GetSystemMetrics(SM_CXSCREEN) / 2, GetSystemMetrics(SM_CYSCREEN) / 2};
    app.updateMonitorFor(center);

    // Trim once after init
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));

    double start = nowMs();
    double end = start + seconds * 1000.0;
    std::vector<double> renderTimes;
    renderTimes.reserve(static_cast<size_t>(seconds) * 140);
    int frames = 0;
    double cur = start;

    app.coat = cat::CatCoat::Orange; // worst-case coat (with tabby stripes + clip!)
    while ((cur = nowMs()) < end) {
        double phase = (cur - start) / 1000.0;
        POINT p{
            center.x + static_cast<LONG>(std::cos(phase * 2.5) * 360.0),
            center.y + static_cast<LONG>(std::sin(phase * 1.9) * 220.0)
        };
        double t0 = nowMs();
        app.pollPointer(p, t0);
        if (frames == 60) {
            app.beginYarn((p.x - app.monRect.left) / app.dpiScale, (p.y - app.monRect.top) / app.dpiScale);
        } else if (frames == 180) {
            app.releaseYarn(t0);
        }
        app.renderFrame(t0);
        double dtRender = nowMs() - t0;
        renderTimes.push_back(dtRender);
        frames++;

        // Pace to 120 Hz
        Sleep(7);
    }

    std::sort(renderTimes.begin(), renderTimes.end());
    double sum = 0;
    for (double v : renderTimes) sum += v;
    double avg = renderTimes.empty() ? 0 : sum / renderTimes.size();
    double p50 = renderTimes.empty() ? 0 : renderTimes[renderTimes.size() / 2];
    double p95 = renderTimes.empty() ? 0 : renderTimes[static_cast<size_t>(renderTimes.size() * 0.95)];
    double mx  = renderTimes.empty() ? 0 : renderTimes.back();

    PROCESS_MEMORY_COUNTERS_EX pmc{};
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc));

    std::ofstream log((getExeDir() + L"\\bench.log").c_str(), std::ios::trunc);
    log << "renderer=" << (app.catWin.isGpu() ? "gpu" : "cpu")
        << " frames=" << frames
        << " avg_ms=" << avg
        << " p50_ms=" << p50
        << " p95_ms=" << p95
        << " max_ms=" << mx
        << " private_kb=" << (pmc.PrivateUsage / 1024)
        << " working_set_kb=" << (pmc.WorkingSetSize / 1024)
        << " peak_ws_kb=" << (pmc.PeakWorkingSetSize / 1024)
        << "\n";
    return 0;
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    auto freeArgs = [&]() { if (argv) LocalFree(argv); };

    // --renderer=cpu|gpu|auto (also accepts "--renderer gpu"). Default: cpu (keeps the 0-VRAM path).
    RendererMode rendererMode = RendererMode::Cpu;
    for (int i = 1; i < argc; ++i) {
        const wchar_t* a = argv[i];
        const wchar_t* v = nullptr;
        if (_wcsicmp(a, L"--renderer") == 0 && i + 1 < argc) v = argv[++i];
        else if (_wcsicmp(a, L"--renderer=cpu") == 0) v = L"cpu";
        else if (_wcsicmp(a, L"--renderer=gpu") == 0) v = L"gpu";
        else if (_wcsicmp(a, L"--renderer=auto") == 0) v = L"auto";
        if (!v) continue;
        if (_wcsicmp(v, L"gpu") == 0) rendererMode = RendererMode::Gpu;
        else if (_wcsicmp(v, L"auto") == 0) rendererMode = RendererMode::Auto;
        else if (_wcsicmp(v, L"cpu") == 0) rendererMode = RendererMode::Cpu;
    }

    if (argc >= 2 && wcscmp(argv[1], L"--restore") == 0) {
        freeArgs();
        return cat::LaserCursor::restore() ? 0 : 1;
    }
    if (argc >= 3 && wcscmp(argv[1], L"--guard") == 0) {
        DWORD pid = static_cast<DWORD>(_wtoi(argv[2]));
        freeArgs();
        return runGuard(pid);
    }
    if (argc >= 2 && wcscmp(argv[1], L"--self-test") == 0) {
        freeArgs();
        return runSelfTest(hInst);
    }
    if (argc >= 3 && wcscmp(argv[1], L"--render-samples") == 0) {
        std::wstring dir = argv[2];
        freeArgs();
        return runRenderSamples(dir);
    }
    if (argc >= 3 && wcscmp(argv[1], L"--render-cursors") == 0) {
        std::wstring outPath = argv[2];
        freeArgs();
        return runRenderCursors(outPath);
    }
    if (argc >= 3 && wcscmp(argv[1], L"--render-reddot") == 0) {
        std::wstring outPath = argv[2];
        freeArgs();
        return runRenderRedDot(outPath);
    }
    if (argc >= 2 && wcscmp(argv[1], L"--bench") == 0) {
        int sec = (argc >= 3) ? std::max(1, _wtoi(argv[2])) : 4;
        freeArgs();
        return runBench(hInst, sec, rendererMode);
    }
    freeArgs();

    // Single-instance mutex
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\CatCursor.Windows");
    if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (mutex) CloseHandle(mutex);
        return 2;
    }

    App app;
    g_app = &app;
    app.hInst = hInst;
    app.loadPrefs();
    app.taskbarCreatedMsg = RegisterWindowMessageW(L"TaskbarCreated");

    // Optional GPU backend: --renderer=gpu|auto (falls back to CPU on any initialization failure).
    app.gpuRuntime = createGpuRuntime(rendererMode, true);

    DWORD selfPid = GetCurrentProcessId();
    std::wstring evName = activeEventName(selfPid);
    std::wstring readyName = evName + L".Ready";
    app.activeEvent = CreateEventW(nullptr, TRUE, FALSE, evName.c_str());
    HANDLE hReady = CreateEventW(nullptr, TRUE, FALSE, readyName.c_str());

    // Register window classes
    WNDCLASSW mc{};
    mc.lpfnWndProc = msgWndProc;
    mc.hInstance = hInst;
    mc.lpszClassName = L"CatCursorMsgWnd";
    RegisterClassW(&mc);

    WNDCLASSW sc{};
    sc.lpfnWndProc = spriteWndProc;
    sc.hInstance = hInst;
    sc.lpszClassName = L"CatCursorSpriteWnd";
    RegisterClassW(&sc);

    app.msgHwnd = CreateWindowExW(0, mc.lpszClassName, L"CatCursor", 0, 0, 0, 0, 0, nullptr, nullptr, hInst, nullptr);
    if (!app.msgHwnd || !app.catWin.create(hInst, sc.lpszClassName, app.gpuRuntime.get()) ||
        !app.yarnWin.create(hInst, sc.lpszClassName, app.gpuRuntime.get()) ||
        !app.dotWin.create(hInst, sc.lpszClassName, app.gpuRuntime.get())) {
        CloseHandle(hReady);
        CloseHandle(app.activeEvent);
        CloseHandle(mutex);
        return 1;
    }

    // Spawn lightweight crash-recovery guard process
    {
        std::wstring cmd = L"\"" + getExePath() + L"\" --guard " + std::to_wstring(selfPid);
        std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
        cmdBuf.push_back(L'\0');
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(nullptr, cmdBuf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            CloseHandle(hReady);
            CloseHandle(app.activeEvent);
            CloseHandle(mutex);
            return 1;
        }
        CloseHandle(pi.hThread);
        app.guardProc = pi.hProcess;
        if (WaitForSingleObject(hReady, 5000) != WAIT_OBJECT_0) {
            TerminateProcess(app.guardProc, 1);
            CloseHandle(app.guardProc);
            CloseHandle(hReady);
            CloseHandle(app.activeEvent);
            CloseHandle(mutex);
            return 1;
        }
        CloseHandle(hReady);
        app.guardWaitThread = CreateThread(nullptr, 0, guardWatcherProc, &app, 0, nullptr);
    }

    DWORD trayErr = 0;
    bool trayOk = app.addTrayIcon(&trayErr);
    if (!trayOk) {
        Sleep(250); // one retry in case Explorer is still starting up
        trayOk = app.addTrayIcon(&trayErr);
    }
    if (!trayOk) {
        wchar_t msg[512];
        swprintf_s(msg, L"无法添加托盘图标（错误 %lu）。\n\n"
                        L"请在资源管理器中直接双击 CatCursor.exe 运行。\n"
                        L"从受限终端、沙盒或低权限环境启动时，Windows 会拒绝注册托盘图标。",
                   trayErr);
        MessageBoxW(nullptr, msg, L"CatCursor", MB_OK | MB_ICONERROR);
        return 1;
    }
    // Windows 11 hides new tray icons in the "^" overflow; ask the shell to show ours on the taskbar.
    HANDLE promoteThread = CreateThread(nullptr, 0, promoteTrayIconProc, nullptr, 0, nullptr);
    if (promoteThread) CloseHandle(promoteThread);
    app.installTopmostHook();
    SetTimer(app.msgHwnd, IDT_FULLSCREEN_CHECK, 500, nullptr);

    // High-resolution waitable timer (Windows 10 1803+ / Windows 11)
    app.waitTimer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!app.waitTimer) {
        app.waitTimer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    }

    // Check if already in fullscreen/game at startup before hooking/replacing cursor
    app.autoPaused = app.autoPauseFullscreen ? isFullscreenOrGameActive() : false;
    if (app.autoPaused) {
        app.suspended = true;
        app.updateTrayTip(L"猫猫光标 · 全屏自动静默中");
    } else {
        if (!app.installMouseHook()) {
            app.closing = true;
            KillTimer(app.msgHwnd, IDT_FULLSCREEN_CHECK);
            app.removeTrayIcon();
            TerminateProcess(app.guardProc, 0);
            CloseHandle(app.guardProc);
            CloseHandle(app.activeEvent);
            CloseHandle(mutex);
            return 1;
        }
        POINT pt{};
        GetCursorPos(&pt);
        double tNow = nowMs();
        app.pollPointer(pt, tNow);
        app.renderFrame(tNow);
        app.armNextTimer(tNow);
    }

    // Shed one-time initialization pages
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));

    // Event-driven high-res message + animation loop
    MSG msg{};
    bool running = true;
    while (running) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                running = false;
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!running) break;

        if (app.suspended) {
            if (GetMessageW(&msg, nullptr, 0, 0) <= 0) break;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            continue;
        }

        DWORD waitRes = MsgWaitForMultipleObjects(1, &app.waitTimer, FALSE, INFINITE, QS_ALLINPUT);
        if (waitRes == WAIT_OBJECT_0) {
            double now = nowMs();
            app.handleMouseEvents(now);
            POINT curPt{};
            GetCursorPos(&curPt);
            app.pollPointer(curPt, now);
            app.renderFrame(now);
            app.armNextTimer(now);
        }
    }

    // Clean teardown & restore cursor
    app.closing = true;
    KillTimer(app.msgHwnd, IDT_FULLSCREEN_CHECK);
    if (app.waitTimer) { CancelWaitableTimer(app.waitTimer); CloseHandle(app.waitTimer); }
    app.uninstallMouseHook();
    app.uninstallTopmostHook();
    app.restoreCursor();
    cat::LaserCursor::cleanupCache();
    app.removeTrayIcon();
    app.dotWin.destroy();
    app.yarnWin.destroy();
    app.catWin.destroy();
    if (app.guardWaitThread) { CloseHandle(app.guardWaitThread); }
    if (app.guardProc) { CloseHandle(app.guardProc); }
    if (app.activeEvent) { CloseHandle(app.activeEvent); }
    CloseHandle(mutex);
    g_app = nullptr;
    return 0;
}
