#pragma once

// Optional GPU renderer for the cat/yarn/dot sprites (branch: gpu_cpu).
//
//   Direct3D 11 -> Direct2D 1.1 (vector fill/stroke/clip) -> DirectComposition
//   (per-pixel-alpha, click-through, always-on-top swap-chain windows).
//
// The CPU Canvas2D rasterizer stays the default and is also used for previews, the self-test and
// whenever GPU initialization fails. Only the flat, already-transformed polygons produced by
// Canvas2D are handed to this backend; path building and animation remain shared code.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "canvas2d.h"

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <d2d1_1.h>
#include <d2d1helper.h>
#include <dcomp.h>

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <memory>
#include <utility>
#include <vector>

#ifdef _MSC_VER
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dcomp.lib")
#endif

namespace catgpu {

template <class T>
class ComPtr {
public:
    ComPtr() = default;
    ~ComPtr() { reset(); }
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;
    ComPtr(ComPtr&& other) noexcept : p_(other.p_) { other.p_ = nullptr; }
    ComPtr& operator=(ComPtr&& other) noexcept {
        if (this != &other) { reset(); p_ = other.p_; other.p_ = nullptr; }
        return *this;
    }
    T* get() const { return p_; }
    T** put() { reset(); return &p_; }
    T* operator->() const { return p_; }
    explicit operator bool() const { return p_ != nullptr; }
    void reset() {
        if (p_) { p_->Release(); p_ = nullptr; }
    }
private:
    T* p_ = nullptr;
};

struct GpuRuntime {
    ComPtr<ID3D11Device> d3d;
    ComPtr<ID3D11DeviceContext> d3dContext;
    ComPtr<IDXGIFactory2> factory;
    ComPtr<ID2D1Factory1> d2dFactory;
    ComPtr<ID2D1Device> d2dDevice;
    ComPtr<IDCompositionDevice> dcomp;
    DXGI_ADAPTER_DESC adapter{};

    // Creates a hardware D3D11 device + D2D device + DirectComposition device. Returns nullptr
    // when no usable hardware GPU is available (the caller then falls back to the CPU path).
    static std::unique_ptr<GpuRuntime> create() {
        auto rt = std::make_unique<GpuRuntime>();
        D3D_FEATURE_LEVEL levels[] = {
            D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0
        };
        D3D_FEATURE_LEVEL level{};
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                     D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
                                     static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
                                     rt->d3d.put(), &level, rt->d3dContext.put())) || !rt->d3d) {
            return nullptr;
        }
        ComPtr<IDXGIDevice> dxgiDevice;
        if (FAILED(rt->d3d->QueryInterface(__uuidof(IDXGIDevice), (void**)dxgiDevice.put())) || !dxgiDevice) {
            return nullptr;
        }
        ComPtr<IDXGIAdapter> adapter;
        if (FAILED(dxgiDevice->GetAdapter(adapter.put())) || !adapter) return nullptr;
        adapter->GetDesc(&rt->adapter);
        if (FAILED(adapter->GetParent(__uuidof(IDXGIFactory2), (void**)rt->factory.put())) || !rt->factory) {
            return nullptr;
        }
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1),
                                     nullptr, (void**)rt->d2dFactory.put())) || !rt->d2dFactory) {
            return nullptr;
        }
        if (FAILED(rt->d2dFactory->CreateDevice(dxgiDevice.get(), rt->d2dDevice.put())) || !rt->d2dDevice) {
            return nullptr;
        }
        if (FAILED(DCompositionCreateDevice(dxgiDevice.get(), __uuidof(IDCompositionDevice),
                                            (void**)rt->dcomp.put())) || !rt->dcomp) {
            return nullptr;
        }
        return rt;
    }
};

// One transparent, click-through, topmost composition window backed by a D3D11/D2D swap chain.
// Implements cat::GpuCanvasApi so Canvas2D can hand it fill/stroke/clip/clear work.
class GpuSprite : public cat::GpuCanvasApi {
public:
    GpuSprite() = default;
    ~GpuSprite() override { destroy(); }
    GpuSprite(const GpuSprite&) = delete;
    GpuSprite& operator=(const GpuSprite&) = delete;

    bool create(HINSTANCE hInst, const wchar_t* className, GpuRuntime* rt) {
        if (!rt || !rt->d2dDevice || !rt->dcomp) return false;
        rt_ = rt;
        if (FAILED(rt_->d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, dc_.put())) || !dc_) {
            destroy();
            return false;
        }
        dc_->SetUnitMode(D2D1_UNIT_MODE_PIXELS);
        dc_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        dc_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
        if (FAILED(dc_->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f), brush_.put())) || !brush_) {
            destroy();
            return false;
        }
        D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(
            D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
            D2D1_LINE_JOIN_ROUND, 10.0f, D2D1_DASH_STYLE_SOLID, 0.0f);
        if (FAILED(rt_->d2dFactory->CreateStrokeStyle(sp, nullptr, 0, strokeStyle_.put())) || !strokeStyle_) {
            destroy();
            return false;
        }

        // WS_EX_TRANSPARENT only gives cross-process click-through on a layered window; without
        // WS_EX_LAYERED the WM_NCHITTEST HTTRANSPARENT answer only defers to windows of the same
        // thread, which made the GPU overlay swallow every click. Setting LWA_ALPHA=255 is required
        // for the layered style; the DirectComposition visual still supplies per-pixel alpha.
        DWORD ex = WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED | WS_EX_TRANSPARENT |
                   WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST;
        hwnd_ = CreateWindowExW(ex, className, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, hInst, nullptr);
        if (!hwnd_) { destroy(); return false; }
        SetLayeredWindowAttributes(hwnd_, 0, 255, LWA_ALPHA);
        if (FAILED(rt_->dcomp->CreateTargetForHwnd(hwnd_, TRUE, dcompTarget_.put())) || !dcompTarget_) {
            destroy();
            return false;
        }
        if (FAILED(rt_->dcomp->CreateVisual(dcompVisual_.put())) || !dcompVisual_) {
            destroy();
            return false;
        }
        if (FAILED(rt_->dcomp->CreateEffectGroup(effectGroup_.put())) || !effectGroup_) {
            destroy();
            return false;
        }
        effectGroup_->SetOpacity(1.0f);
        dcompVisual_->SetEffect(effectGroup_.get());
        if (FAILED(dcompTarget_->SetRoot(dcompVisual_.get()))) { destroy(); return false; }
        if (FAILED(rt_->dcomp->Commit())) { destroy(); return false; }

        canvas_.setGpuBackend(this, 0, 0);
        return true;
    }

    // Recreates the composition swap chain at w x h pixels (the old one is released).
    bool ensureSize(int w, int h) {
        if (!rt_ || !dcompVisual_ || w <= 0 || h <= 0) return false;
        if (w == w_ && h == h_ && swapChain_) return true;
        if (inFrame_) endFrame();
        targetBitmap_.reset();
        swapChain_.reset();
        w_ = w;
        h_ = h;
        if (FAILED(dcompVisual_->SetContent(nullptr))) { w_ = h_ = 0; return false; }

        DXGI_SWAP_CHAIN_DESC1 sd{};
        sd.Width = static_cast<UINT>(w);
        sd.Height = static_cast<UINT>(h);
        sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = 2;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        sd.SampleDesc.Count = 1;
        sd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        if (FAILED(rt_->factory->CreateSwapChainForComposition(rt_->d3d.get(), &sd, nullptr, swapChain_.put())) ||
            !swapChain_) {
            w_ = h_ = 0;
            rt_->dcomp->Commit();
            return false;
        }
        if (FAILED(dcompVisual_->SetContent(swapChain_.get()))) {
            swapChain_.reset();
            w_ = h_ = 0;
            return false;
        }
        if (effectGroup_) effectGroup_->SetOpacity(1.0f);
        lastAlpha_ = 255;
        SetWindowPos(hwnd_, nullptr, 0, 0, w, h,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        rt_->dcomp->Commit();
        canvas_.setGpuSize(w, h);
        hasTexture_ = false;
        textureBitmap_.reset();
        return true;
    }

    cat::Canvas2D& canvas() { return canvas_; }
    const cat::Canvas2D& canvas() const { return canvas_; }

    // Uploads a premultiplied BGRA overlay texture (red dot / arrow). It is drawn on the next
    // present() without going through Canvas2D.
    bool uploadTexture(const uint32_t* bgra, int w, int h) {
        if (!dc_ || !bgra || w <= 0 || h <= 0) return false;
        ComPtr<ID2D1Bitmap1> bmp;
        D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            96.0f, 96.0f);
        if (FAILED(dc_->CreateBitmap(D2D1::SizeU(static_cast<UINT32>(w), static_cast<UINT32>(h)),
                                     bgra, static_cast<UINT32>(w) * 4u, &props, bmp.put())) || !bmp) {
            return false;
        }
        textureBitmap_ = std::move(bmp);
        hasTexture_ = true;
        return true;
    }

    bool present(int x, int y, uint8_t alpha = 255) {
        if (!rt_ || !hwnd_ || !swapChain_) return false;
        if (inFrame_) {
            if (!endFrame()) return false;
        } else if (hasTexture_ && textureBitmap_) {
            if (!beginFrame()) return false;
            dc_->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
            dc_->DrawBitmap(textureBitmap_.get(), D2D1::RectF(0.0f, 0.0f, static_cast<float>(w_), static_cast<float>(h_)),
                            1.0f, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
            if (!endFrame()) return false;
        }
        SetWindowPos(hwnd_, nullptr, x, y, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        if (!visible_) {
            ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
            visible_ = true;
        }
        if (effectGroup_ && alpha != lastAlpha_) {
            effectGroup_->SetOpacity(alpha / 255.0f);
            lastAlpha_ = alpha;
            if (rt_->dcomp) rt_->dcomp->Commit();
        }
        if (FAILED(swapChain_->Present(0, 0))) return false;
        return true;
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
        if (freeBuffers && swapChain_) {
            if (inFrame_) endFrame();
            targetBitmap_.reset();
            swapChain_.reset();
            textureBitmap_.reset();
            hasTexture_ = false;
            w_ = h_ = 0;
            if (dcompVisual_) {
                dcompVisual_->SetContent(nullptr);
                if (rt_ && rt_->dcomp) rt_->dcomp->Commit();
            }
            canvas_.setGpuSize(0, 0);
        }
    }

    void ensureTopmost() {
        if (hwnd_ && visible_) {
            SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        }
    }

    void destroy() {
        if (inFrame_) {
            popAllLayers();
            if (dc_) dc_->EndDraw();
            inFrame_ = false;
        }
        popAllLayers();
        if (dc_) dc_->SetTarget(nullptr);
        targetBitmap_.reset();
        textureBitmap_.reset();
        saveDepths_.clear();
        if (dcompVisual_) { dcompVisual_->SetContent(nullptr); }
        if (dcompTarget_ && dcompVisual_) dcompTarget_->SetRoot(nullptr);
        effectGroup_.reset();
        dcompVisual_.reset();
        dcompTarget_.reset();
        swapChain_.reset();
        brush_.reset();
        strokeStyle_.reset();
        dc_.reset();
        hasTexture_ = false;
        w_ = h_ = 0;
        visible_ = false;
        if (hwnd_) { DestroyWindow(hwnd_); hwnd_ = nullptr; }
        if (rt_ && rt_->dcomp) rt_->dcomp->Commit();
        rt_ = nullptr;
    }

    HWND hwnd() const { return hwnd_; }
    int width() const { return w_; }
    int height() const { return h_; }
    bool visible() const { return visible_; }

    // ---- cat::GpuCanvasApi ----
    void gpuReset() override {
        if (inFrame_) popAllLayers();
        saveDepths_.clear();
    }

    void gpuSave() override { saveDepths_.push_back(layers_.size()); }

    void gpuRestore() override {
        if (saveDepths_.empty()) return;
        size_t target = saveDepths_.back();
        saveDepths_.pop_back();
        while (layers_.size() > target) popLayer();
    }

    void gpuClear() override {
        if (!beginFrame()) return;
        popAllLayers();
        saveDepths_.clear();
        dc_->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
    }

    void gpuFill(const cat::GpuPoly* polys, int count, cat::RGBA color, double globalAlpha) override {
        if (!inFrame_ && !beginFrame()) return;
        ComPtr<ID2D1PathGeometry> geom;
        if (!buildGeometry(polys, count, true, 3, geom)) return;
        setBrush(color, globalAlpha);
        dc_->FillGeometry(geom.get(), brush_.get());
    }

    void gpuStroke(const cat::GpuPoly* polys, int count, cat::RGBA color, double globalAlpha,
                   double lineWidth) override {
        if (!inFrame_ && !beginFrame()) return;
        setBrush(color, globalAlpha);
        for (int i = 0; i < count; ++i) {
            const cat::GpuPoly& p = polys[i];
            if (p.count == 1) {
                dc_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(p.xy[0], p.xy[1]),
                                               static_cast<float>(lineWidth * 0.5),
                                               static_cast<float>(lineWidth * 0.5)),
                                 brush_.get());
            }
        }
        ComPtr<ID2D1PathGeometry> geom;
        if (!buildGeometry(polys, count, false, 2, geom)) return;
        dc_->DrawGeometry(geom.get(), brush_.get(), static_cast<float>(lineWidth), strokeStyle_.get());
    }

    void gpuClip(const cat::GpuPoly* polys, int count) override {
        if (!inFrame_ && !beginFrame()) return;
        ComPtr<ID2D1PathGeometry> geom;
        if (!buildGeometry(polys, count, true, 3, geom)) return;
        ComPtr<ID2D1Layer> layer;
        if (FAILED(dc_->CreateLayer(layer.put())) || !layer) return;
        D2D1_LAYER_PARAMETERS1 lp{};
        lp.contentBounds = D2D1::InfiniteRect();
        lp.geometricMask = geom.get();
        lp.maskAntialiasMode = D2D1_ANTIALIAS_MODE_PER_PRIMITIVE;
        lp.maskTransform = D2D1::Matrix3x2F::Identity();
        lp.opacity = 1.0f;
        lp.opacityBrush = nullptr;
        lp.layerOptions = D2D1_LAYER_OPTIONS1_NONE;
        dc_->PushLayer(lp, layer.get());
        layers_.push_back(Layer{std::move(layer), std::move(geom)});
    }

    int gpuWidth() const override { return w_; }
    int gpuHeight() const override { return h_; }

private:
    struct Layer {
        ComPtr<ID2D1Layer> layer;
        ComPtr<ID2D1PathGeometry> geometry;
    };

    bool beginFrame() {
        if (!dc_ || !swapChain_) return false;
        if (inFrame_) return true;
        ComPtr<IDXGISurface> surface;
        if (FAILED(swapChain_->GetBuffer(0, __uuidof(IDXGISurface), (void**)surface.put())) || !surface) {
            return false;
        }
        D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            96.0f, 96.0f);
        if (FAILED(dc_->CreateBitmapFromDxgiSurface(surface.get(), &props, targetBitmap_.put())) ||
            !targetBitmap_) {
            return false;
        }
        dc_->SetTarget(targetBitmap_.get());
        dc_->SetTransform(D2D1::Matrix3x2F::Identity());
        dc_->BeginDraw();
        inFrame_ = true;
        return true;
    }

    bool endFrame() {
        if (!inFrame_) return true;
        popAllLayers();
        saveDepths_.clear();
        HRESULT hr = dc_->EndDraw();
        dc_->SetTarget(nullptr);
        targetBitmap_.reset();
        inFrame_ = false;
        return SUCCEEDED(hr);
    }

    void popLayer() {
        if (layers_.empty()) return;
        if (inFrame_ && dc_) dc_->PopLayer();
        layers_.pop_back();
    }

    void popAllLayers() {
        while (!layers_.empty()) popLayer();
    }

    void setBrush(cat::RGBA c, double globalAlpha) {
        float a = static_cast<float>((static_cast<double>(c.a) / 255.0) * globalAlpha);
        brush_->SetColor(D2D1::ColorF(c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, std::clamp(a, 0.0f, 1.0f)));
    }

    // Builds a D2D path geometry from flat polygons. Subpaths with fewer than minPoints are
    // skipped (matches the CPU fill/clip rules); `forceClosed` closes all figures (fill/clip
    // always close implicitly in the CPU rasterizer).
    bool buildGeometry(const cat::GpuPoly* polys, int count, bool forceClosed, int minPoints,
                       ComPtr<ID2D1PathGeometry>& out) {
        if (!polys || count <= 0) return false;
        ComPtr<ID2D1PathGeometry> geom;
        if (FAILED(rt_->d2dFactory->CreatePathGeometry(geom.put())) || !geom) return false;
        ComPtr<ID2D1GeometrySink> sink;
        if (FAILED(geom->Open(sink.put())) || !sink) return false;
        sink->SetFillMode(D2D1_FILL_MODE_WINDING);
        bool any = false;
        for (int i = 0; i < count; ++i) {
            const cat::GpuPoly& p = polys[i];
            if (p.count < minPoints || !p.xy) continue;
            sink->BeginFigure(D2D1::Point2F(p.xy[0], p.xy[1]), D2D1_FIGURE_BEGIN_FILLED);
            for (int k = 1; k < p.count; ++k) {
                sink->AddLine(D2D1::Point2F(p.xy[k * 2], p.xy[k * 2 + 1]));
            }
            sink->EndFigure((forceClosed || p.closed) ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN);
            any = true;
        }
        if (FAILED(sink->Close())) return false;
        if (!any) return false;
        out = std::move(geom);
        return true;
    }

    GpuRuntime* rt_ = nullptr;
    HWND hwnd_ = nullptr;
    bool visible_ = false;
    int w_ = 0, h_ = 0;
    ComPtr<ID2D1DeviceContext> dc_;
    ComPtr<ID2D1SolidColorBrush> brush_;
    ComPtr<ID2D1StrokeStyle> strokeStyle_;
    ComPtr<IDXGISwapChain1> swapChain_;
    ComPtr<IDCompositionTarget> dcompTarget_;
    ComPtr<IDCompositionVisual> dcompVisual_;
    ComPtr<IDCompositionEffectGroup> effectGroup_;
    ComPtr<ID2D1Bitmap1> targetBitmap_;
    ComPtr<ID2D1Bitmap1> textureBitmap_;
    bool inFrame_ = false;
    bool hasTexture_ = false;
    uint8_t lastAlpha_ = 255;
    std::vector<Layer> layers_;
    std::vector<size_t> saveDepths_;
    cat::Canvas2D canvas_;
};

} // namespace catgpu
