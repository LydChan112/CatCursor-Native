#pragma once

#include "canvas2d.h"
#include <windows.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <utility>
#include <vector>

namespace cat {

enum class CursorStyle : int {
    CatnipWand   = 0, // 绿色逗猫棒（支持随鼠标移动 2D 弹性弯曲晃动）
    SystemNative = 1, // 保留系统原指针
    RedDot       = 2, // 红色激光笔圆点（小圆点 + 泛光，可被小猫遮挡；热点位于正中心）
    Arrow        = 3  // 鼠标箭头指针（与红点同尺寸，绘制在同一个叠加窗口里；热点位于箭头尖端）
};

// Pure Win32 + software AA pointer cursors:
//   CatnipWand -> green wire cat teaser wand with 2D elastic spring-bend cache
//   RedDot     -> small flat red dot + soft bloom, drawn into a click-through overlay window
//                 (the system cursor is a transparent template) so the cat window can occlude it
//   Arrow      -> classic mouse arrow, same overall size as the red dot, same overlay window
// Zero GDI+, zero VRAM, zero registry writes, zero per-frame bitmap re-rasterization once cached.
// Click hotspot stays pixel-locked at the upper-left fluffy tip across all bend states!
class LaserCursor {
public:
    static constexpr std::array<DWORD, 14> CURSOR_IDS = {
        32512, 32513, 32514, 32515, 32516,
        32642, 32643, 32644, 32645, 32646,
        32648, 32649, 32650, 32651
    };

    // Quantized 2D bend grid: qx in [-4..+4] (9 levels), qy in [-2..+2] (5 levels) -> 45 states max (~400 KB)
    static constexpr int QX_HALF = 4;
    static constexpr int QY_HALF = 2;
    static constexpr int QX_CNT  = QX_HALF * 2 + 1;
    static constexpr int QY_CNT  = QY_HALF * 2 + 1;

    // Fixed anchor inside the 32x32 logical cursor canvas leaving generous sway room on all sides
    static constexpr double ANCHOR_X = 10.5;
    static constexpr double ANCHOR_Y = 6.0;
    // Fixed click hotspot at the leading upper-left edge of the fluffy pom (relative to canvas origin)
    static constexpr double HOT_X = ANCHOR_X - 1.4; // 9.1
    static constexpr double HOT_Y = ANCHOR_Y - 1.3; // 4.7

    // Red laser-dot geometry inside the 32x32 DIP overlay/cursor canvas.
    // The hotspot sits exactly at the dot centre so the click lands where the dot is drawn.
    static constexpr double DOT_CX = 16.0;
    static constexpr double DOT_CY = 16.0;
    static constexpr double DOT_HOT_X = DOT_CX;
    static constexpr double DOT_HOT_Y = DOT_CY;

    // Flat red dot + optional bloom/outline, no gloss (all radii in DIP, centred on DOT_CX/DOT_CY).
    static constexpr double DOT_BODY_R    = 2.70;  // solid red body
    static constexpr double DOT_OUTLINE_R = 3.50;  // optional warm off-white sticker outline
    static constexpr double DOT_BLOOM_R   = 14.0;  // bloom fades out at this radius
    static constexpr double DOT_BOX_DIP   = 32.0;  // logical overlay box (hides all bloom tips)

    // SPI_SETCURSORS reloads the user's cursor scheme cleanly without touching registry.
    static bool restore() {
        return SystemParametersInfoW(SPI_SETCURSORS, 0, nullptr, 0) != FALSE;
    }

    // Renders the green wire cat teaser wand with 2D bend (bx, by) in [-1, +1] x [-1, +1].
    // bx < 0 bends left, bx > 0 bends right; by < 0 bends up, by > 0 bends down.
    // The fluffy top-left tip stays anchored at (ox + ANCHOR_X*s, oy + ANCHOR_Y*s) so clicking never drifts.
    static void drawCatnipWand(Canvas2D& c, double ox, double oy, double unitScale,
                               double bx = 0.0, double by = 0.0) {
        bx = std::clamp(bx, -1.0, 1.0);
        by = std::clamp(by, -1.0, 1.0);

        c.save();
        c.translate(ox, oy);
        c.scale(unitScale, unitScale);

        constexpr double p0x = ANCHOR_X;
        constexpr double p0y = ANCHOR_Y;

        // Smooth constant-arc-length cantilever beam from fixed fluffy tip P0 to handle.
        // Because the handle continues at the exact ending tangent angle theta(1),
        // a kink or sharp elbow is mathematically impossible in ANY direction!
        //
        // Neutral rest: straighter sleek diagonal (~64 deg down-right) with a subtle gentle bow.
        // Moving left  (bx < 0): arches smoothly LEFT  '(' with tip/belly curving leftward.
        // Moving right (bx > 0): arches smoothly RIGHT ')' with tip/belly curving rightward.
        // Moving up    (by < 0): tilts/bows smoothly upward; moving down (by > 0): bows downward.
        constexpr double wireLen   = 9.6;
        constexpr double handleLen = 4.35;
        constexpr int    NSEG      = 24;

        // Base angle (radians, 0=+X right, PI/2=+Y down)
        const double baseTheta = 64.0 * DEG;
        // Total smooth curvature along the wire (positive = curves clockwise/leftward-belly '(',
        // negative = curves counter-clockwise/rightward-belly ')').
        // Wait: in screen coords (+X right, +Y down):
        //   increasing theta rotates from +X toward +Y toward -X (clockwise = bends LEFT/DOWN).
        //   decreasing theta rotates from +Y toward +X (counter-clockwise = bends RIGHT/UP).
        // Start angle shifts opposite to curvature so the tip aims smoothly into the bend,
        // and the wire sweeps one clean, monotonic C-arc into the trailing handle!
        const double sway = std::clamp(bx * 0.85 - by * 0.35, -1.1, 1.1);
        const double tilt = std::clamp(by * 0.28 + bx * 0.12, -0.45, 0.45);

        // When moving LEFT  (bx=-1 => sway=-0.85): starts steeply down-left (thetaStart larger),
        // curves smoothly counter-clockwise -> belly bulges LEFT '(' cleanly!
        // When moving RIGHT (bx=+1 => sway=+0.85): starts flatter right (thetaStart smaller),
        // curves smoothly clockwise -> belly bulges RIGHT ')' cleanly!
        const double thetaStart = baseTheta - sway * 0.56 + tilt * 0.35;
        const double totalBend  = 0.14 + sway * 0.88 + tilt * 0.25; // subtle +8 deg rest bow, smooth +/-50 deg flex

        double ptsX[NSEG + 1], ptsY[NSEG + 1];
        ptsX[0] = p0x;
        ptsY[0] = p0y;
        const double ds = wireLen / NSEG;
        double curTheta = thetaStart;
        for (int i = 0; i < NSEG; ++i) {
            double uMid = (static_cast<double>(i) + 0.5) / NSEG;
            // Smooth cantilever curvature profile (concentrated gracefully in the flexible wire section)
            double th = thetaStart + totalBend * std::pow(uMid, 1.15);
            ptsX[i + 1] = ptsX[i] + std::cos(th) * ds;
            ptsY[i + 1] = ptsY[i] + std::sin(th) * ds;
            curTheta = th;
        }

        // Rigid cylindrical handle continues along the exact ending wire angle (100% seamless!)
        const double endTheta = thetaStart + totalBend;
        const double ux = std::cos(endTheta);
        const double uy = std::sin(endTheta);
        const double nx = -uy, ny = ux;
        const double h0x = ptsX[NSEG], h0y = ptsY[NSEG];
        const double h1x = h0x + ux * handleLen;
        const double h1y = h0y + uy * handleLen;
        (void)curTheta;

        auto traceIdxRange = [&](int i0, int i1) {
            c.beginPath();
            for (int i = i0; i <= i1; ++i) {
                if (i == i0) c.moveTo(ptsX[i], ptsY[i]);
                else c.lineTo(ptsX[i], ptsY[i]);
            }
        };

        auto traceSleeve = [&]() { traceIdxRange(3, 8); };
        auto traceWire   = [&]() { traceIdxRange(7, NSEG); };
        auto traceHandle = [&]() {
            c.beginPath();
            c.moveTo(h0x, h0y);
            c.lineTo(h1x, h1y);
        };

        // Prominent scalloped plush pom silhouette anchored at (p0x, p0y)
        struct Puff { double dx, dy, r; };
        static constexpr std::array<Puff, 8> puffs = {{
            { 0.00,  0.00, 1.48},
            {-1.12, -1.02, 0.72}, // leading upper-left fluff tip (hotspot!)
            {-0.18, -1.32, 0.74},
            { 0.88, -0.96, 0.72},
            { 1.18,  0.02, 0.66},
            {-1.25,  0.08, 0.72},
            {-0.76,  0.98, 0.68},
            { 0.35,  0.96, 0.62},
        }};

        auto fillFluff = [&](double expand) {
            c.beginPath();
            for (const auto& pf : puffs) {
                double r = pf.r + expand;
                c.moveTo(p0x + pf.dx + r, p0y + pf.dy);
                c.arc(p0x + pf.dx, p0y + pf.dy, r, 0.0, TAU);
            }
            c.fill();
        };

        // 1. Soft subtle drop shadow
        c.save();
        c.translate(0.45, 0.65);
        c.setFillStyle(RGBA{0, 0, 0, 36});
        c.setStrokeStyle(RGBA{0, 0, 0, 36});
        fillFluff(0.95);
        c.setLineWidth(2.65); traceSleeve(); c.stroke();
        c.setLineWidth(1.90); traceWire();   c.stroke();
        c.setLineWidth(3.55); traceHandle(); c.stroke();
        c.restore();

        // 2. Warm off-white sticker outline (#F6F6F3 — matches CatRig & YarnBall!)
        const RGBA sticker = RGBA::fromHex(0xF6F6F3);
        c.setFillStyle(sticker);
        c.setStrokeStyle(sticker);
        fillFluff(0.88);
        c.setLineWidth(2.55); traceSleeve(); c.stroke();
        c.setLineWidth(1.80); traceWire();   c.stroke();
        c.setLineWidth(3.40); traceHandle(); c.stroke();

        // 3. Slender flexible green steel wire
        c.setStrokeStyle(RGBA::fromHex(0x1AA245));
        c.setLineWidth(0.72);
        traceWire();
        c.stroke();

        // 4. Short upper green sleeve
        c.setStrokeStyle(RGBA::fromHex(0x169A40));
        c.setLineWidth(1.38);
        traceSleeve();
        c.stroke();

        c.setStrokeStyle(RGBA::fromHex(0x47CE6D, 185));
        c.setLineWidth(0.36);
        c.beginPath();
        for (int i = 3; i <= 8; ++i) {
            double x = ptsX[i] + 0.22, y = ptsY[i] - 0.18;
            if (i == 3) c.moveTo(x, y);
            else c.lineTo(x, y);
        }
        c.stroke();

        // 5. Plush pale-green fluffy pom tip
        c.setFillStyle(RGBA::fromHex(0x6CC744));
        fillFluff(0.0);

        c.setFillStyle(RGBA::fromHex(0xA4E660));
        c.beginPath();
        for (const auto& pf : puffs) {
            double r = pf.r * 0.86;
            double px = p0x + pf.dx - 0.16;
            double py = p0y + pf.dy - 0.18;
            c.moveTo(px + r, py);
            c.arc(px, py, r, 0.0, TAU);
        }
        c.fill();

        c.setFillStyle(RGBA::fromHex(0xD8FA9E));
        c.beginPath();
        c.arc(p0x - 0.52, p0y - 0.58, 0.72, 0.0, TAU);
        c.moveTo(p0x + 0.45 + 0.42, p0y - 0.52);
        c.arc(p0x + 0.45, p0y - 0.52, 0.42, 0.0, TAU);
        c.fill();

        c.setStrokeStyle(RGBA::fromHex(0x4EA634, 190));
        c.setLineWidth(0.34);
        c.beginPath();
        c.moveTo(p0x + 0.35, p0y + 0.95); c.lineTo(p0x + 0.85, p0y + 0.55);
        c.moveTo(p0x - 0.45, p0y + 0.55); c.lineTo(p0x - 0.15, p0y + 0.15);
        c.moveTo(p0x + 0.20, p0y - 0.15); c.lineTo(p0x + 0.65, p0y - 0.45);
        c.stroke();

        // 6. Ribbed green cylindrical handle
        c.setStrokeStyle(RGBA::fromHex(0x189E43));
        c.setLineWidth(2.15);
        traceHandle();
        c.stroke();

        c.setStrokeStyle(RGBA::fromHex(0x0E6F2D, 195));
        c.setLineWidth(0.46);
        c.beginPath();
        c.moveTo(h0x - nx * 0.72 + ux * 0.12, h0y - ny * 0.72 + uy * 0.12);
        c.lineTo(h1x - nx * 0.72 - ux * 0.12, h1y - ny * 0.72 - uy * 0.12);
        c.stroke();

        c.setStrokeStyle(RGBA::fromHex(0x4AD16F, 195));
        c.setLineWidth(0.42);
        c.beginPath();
        c.moveTo(h0x + nx * 0.46 + ux * 0.18, h0y + ny * 0.46 + uy * 0.18);
        c.lineTo(h1x + nx * 0.46 - ux * 0.18, h1y + ny * 0.46 - uy * 0.18);
        c.stroke();

        c.setStrokeStyle(RGBA::fromHex(0x0C6228, 210));
        c.setLineWidth(0.32);
        static constexpr double ribTs[6] = {0.07, 0.18, 0.29, 0.73, 0.84, 0.95};
        c.beginPath();
        for (double rt : ribTs) {
            double rx = h0x + ux * (handleLen * rt);
            double ry = h0y + uy * (handleLen * rt);
            c.moveTo(rx - nx * 0.88, ry - ny * 0.88);
            c.lineTo(rx + nx * 0.88, ry + ny * 0.88);
        }
        c.stroke();

        c.restore();
    }

    // Draws the small flat red dot centred on (ox + DOT_CX*s, oy + DOT_CY*s). `bloom` adds the
    // soft radial glow; `outline` adds the warm off-white sticker ring. Works on premultiplied
    // BGRA pixels already in the canvas (source-over), so the same routine serves both the
    // transparent overlay window and the preview/self-test images.
    // `s` is pixels per DIP; a DOT_BOX_DIP x DOT_BOX_DIP logical box must fit in the canvas.
    static void drawRedDot(Canvas2D& c, double ox, double oy, double unitScale,
                           bool bloom = true, bool outline = false) {
        if (!c.pixels() || unitScale <= 0.0) return;
        const int W = c.width(), H = c.height();
        const double s = unitScale;
        const int x0 = std::max(0, static_cast<int>(std::floor(ox)));
        const int y0 = std::max(0, static_cast<int>(std::floor(oy)));
        const int x1 = std::min(W, static_cast<int>(std::ceil(ox + DOT_BOX_DIP * s)));
        const int y1 = std::min(H, static_cast<int>(std::ceil(oy + DOT_BOX_DIP * s)));
        const double cx = ox + DOT_CX * s;
        const double cy = oy + DOT_CY * s;

        auto div255 = [](uint32_t x) -> uint32_t { return (x + 128 + ((x + 128) >> 8)) >> 8; };
        auto blend = [&](uint32_t& d, uint8_t r, uint8_t g, uint8_t b, double alpha) {
            if (alpha <= 0.0) return;
            uint32_t sa = static_cast<uint32_t>(std::clamp(alpha, 0.0, 1.0) * 255.0 + 0.5);
            if (sa == 0) return;
            uint32_t sr = div255(r * sa), sg = div255(g * sa), sb = div255(b * sa);
            if (sa >= 255) {
                d = (255u << 24) | (sr << 16) | (sg << 8) | sb;
                return;
            }
            uint32_t inv = 255u - sa;
            uint32_t da = sa + div255(((d >> 24) & 0xFFu) * inv);
            uint32_t dr = sr + div255(((d >> 16) & 0xFFu) * inv);
            uint32_t dg = sg + div255(((d >> 8) & 0xFFu) * inv);
            uint32_t db = sb + div255((d & 0xFFu) * inv);
            d = (std::min(255u, da) << 24) | (std::min(255u, dr) << 16) |
                (std::min(255u, dg) << 8) | std::min(255u, db);
        };
        auto disc = [&](double ccx, double ccy, double rr, uint8_t r, uint8_t g, uint8_t b, double a) {
            const double rad = rr * s;
            const int bx0 = std::max(x0, static_cast<int>(std::floor(ccx - rad - 1.0)));
            const int by0 = std::max(y0, static_cast<int>(std::floor(ccy - rad - 1.0)));
            const int bx1 = std::min(x1, static_cast<int>(std::ceil(ccx + rad + 1.0)));
            const int by1 = std::min(y1, static_cast<int>(std::ceil(ccy + rad + 1.0)));
            for (int y = by0; y < by1; ++y) {
                for (int x = bx0; x < bx1; ++x) {
                    double dx = (x + 0.5) - ccx, dy = (y + 0.5) - ccy;
                    double cov = std::clamp(rad - std::sqrt(dx * dx + dy * dy) + 0.5, 0.0, 1.0);
                    if (cov > 0.0) blend(c.pixels()[static_cast<size_t>(y) * W + x], r, g, b, a * cov);
                }
            }
        };
        auto discD = [&](double dx, double dy, double rr, uint8_t r, uint8_t g, uint8_t b, double a) {
            disc(cx + dx * s, cy + dy * s, rr, r, g, b, a);
        };

        // Bloom: a wide + tight radial falloff blended per pixel (smooth, no banding).
        if (bloom) {
            for (int y = y0; y < y1; ++y) {
                for (int x = x0; x < x1; ++x) {
                    double dx = ((x + 0.5) - cx) / s, dy = ((y + 0.5) - cy) / s;
                    double r = std::sqrt(dx * dx + dy * dy);
                    if (r >= DOT_BLOOM_R) continue;
                    double t = r / DOT_BLOOM_R;
                    double wide = 0.52 * std::pow(1.0 - t, 2.3);
                    double tight = (r < 6.5) ? 0.38 * std::pow(1.0 - r / 6.5, 2.8) : 0.0;
                    double a = 1.0 - (1.0 - wide) * (1.0 - tight);
                    if (a > 0.002) blend(c.pixels()[static_cast<size_t>(y) * W + x], 255, 44, 34, a);
                }
            }
        }

        // Optional warm off-white sticker outline behind the red body.
        if (outline) discD(0.0, 0.0, DOT_OUTLINE_R, 0xF6, 0xF6, 0xF3, 1.0);

        // Flat, matte red dot: solid body only (no gloss/specular).
        discD(0.0, 0.0, DOT_BODY_R, 0xE8, 0x26, 0x2A, 1.0);
    }

    // Classic mouse arrow with its tip (hotspot) at (ox + DOT_CX*s, oy + DOT_CY*s).
    // Overall height including the outline is `heightDip`; the default equals the red dot's
    // solid diameter (DOT_BODY_R * 2), so the two pointer styles are the same size.
    static void drawMouseArrow(Canvas2D& c, double ox, double oy, double unitScale,
                               double heightDip = DOT_BODY_R * 2.0) {
        if (!c.pixels() || unitScale <= 0.0 || heightDip <= 0.0) return;
        const double outline = std::max(0.30, heightDip * 0.10);
        const double H = std::max(0.2, heightDip - outline); // fill height; stroke brings it to heightDip

        // Classic arrow outline (normalised: x 0..0.595, y 0..1 relative to the tip).
        static constexpr double px[7] = {0.0, 0.0, 0.19, 0.33, 0.48, 0.33, 0.595};
        static constexpr double py[7] = {0.0, 0.815, 0.63, 1.0, 0.926, 0.556, 0.556};

        const double tipX = ox + DOT_CX * unitScale;
        const double tipY = oy + DOT_CY * unitScale;
        auto buildPath = [&]() {
            c.beginPath();
            for (int i = 0; i < 7; ++i) {
                double x = px[i] * H, y = py[i] * H;
                if (i == 0) c.moveTo(x, y);
                else c.lineTo(x, y);
            }
            c.closePath();
        };

        c.save();
        c.translate(tipX, tipY);
        c.scale(unitScale, unitScale);

        // Warm off-white fill with a dark outline so it reads on both light and dark desktops.
        c.setFillStyle(RGBA::fromHex(0xF6F6F3));
        buildPath();
        c.fill();

        c.setStrokeStyle(RGBA::fromHex(0x161616));
        c.setLineWidth(outline);
        buildPath();
        c.stroke();

        c.restore();
    }

    // Lazily cached hardware cursor bank so repeated bend states cost ZERO re-rasterization
    static bool apply(bool hidden, CursorStyle style = CursorStyle::CatnipWand, int qx = 0, int qy = 0) {
        if (style == CursorStyle::SystemNative) {
            return restore();
        }
        int size = std::max(32, GetSystemMetrics(SM_CXCURSOR));
        if (size != cache().size) {
            cleanupCache();
            cache().size = size;
        }

        HICON tmpl = nullptr;
        if (hidden) {
            // One invisible template per shape family so the cached hotspot always matches the style.
            HICON& slot = (style == CursorStyle::RedDot) ? cache().hiddenDotTmpl : cache().hiddenTmpl;
            if (!slot) slot = createTemplate(size, true, 0.0, 0.0, style);
            tmpl = slot;
        } else if (style == CursorStyle::RedDot) {
            // Static shape: no bend states needed, one cached icon serves all cursor IDs.
            if (!cache().redDotTmpl) {
                cache().redDotTmpl = createTemplate(size, false, 0.0, 0.0, CursorStyle::RedDot);
            }
            tmpl = cache().redDotTmpl;
        } else {
            qx = std::clamp(qx, -QX_HALF, QX_HALF);
            qy = std::clamp(qy, -QY_HALF, QY_HALF);
            int idx = (qy + QY_HALF) * QX_CNT + (qx + QX_HALF);
            if (!cache().bendTmpl[idx]) {
                double bx = static_cast<double>(qx) / QX_HALF;
                double by = static_cast<double>(qy) / QY_HALF;
                cache().bendTmpl[idx] = createTemplate(size, false, bx, by, style);
            }
            tmpl = cache().bendTmpl[idx];
        }
        if (!tmpl) return false;

        bool ok = true;
        for (DWORD id : CURSOR_IDS) {
            HICON copy = CopyIcon(tmpl);
            if (!copy || !SetSystemCursor(static_cast<HCURSOR>(copy), id)) {
                if (copy) DestroyIcon(copy);
                ok = false;
                break;
            }
        }
        return ok;
    }

    static void cleanupCache() {
        auto& ca = cache();
        if (ca.hiddenTmpl) { DestroyIcon(ca.hiddenTmpl); ca.hiddenTmpl = nullptr; }
        if (ca.hiddenDotTmpl) { DestroyIcon(ca.hiddenDotTmpl); ca.hiddenDotTmpl = nullptr; }
        if (ca.redDotTmpl) { DestroyIcon(ca.redDotTmpl); ca.redDotTmpl = nullptr; }
        for (auto& h : ca.bendTmpl) {
            if (h) { DestroyIcon(h); h = nullptr; }
        }
        ca.size = 0;
    }

private:
    struct CursorBank {
        int size = 0;
        HICON hiddenTmpl = nullptr;
        HICON hiddenDotTmpl = nullptr;
        HICON redDotTmpl = nullptr;
        std::array<HICON, QX_CNT * QY_CNT> bendTmpl{};
    };

    static CursorBank& cache() {
        static CursorBank bank;
        return bank;
    }

    static HICON createTemplate(int size, bool hidden, double bx, double by,
                                CursorStyle style = CursorStyle::CatnipWand) {
        double unitScale = static_cast<double>(size) / 32.0;

        BITMAPV5HEADER bi{};
        bi.bV5Size = sizeof(BITMAPV5HEADER);
        bi.bV5Width = size;
        bi.bV5Height = -size;
        bi.bV5Planes = 1;
        bi.bV5BitCount = 32;
        bi.bV5Compression = BI_BITFIELDS;
        bi.bV5RedMask   = 0x00FF0000;
        bi.bV5GreenMask = 0x0000FF00;
        bi.bV5BlueMask  = 0x000000FF;
        bi.bV5AlphaMask = 0xFF000000;

        void* bits = nullptr;
        HDC hdc = GetDC(nullptr);
        HBITMAP hColor = CreateDIBSection(hdc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
        ReleaseDC(nullptr, hdc);
        if (!hColor || !bits) {
            if (hColor) DeleteObject(hColor);
            return nullptr;
        }

        std::memset(bits, 0, static_cast<size_t>(size) * size * 4);
        if (!hidden) {
            Canvas2D canvas;
            canvas.resize(size, size, static_cast<uint32_t*>(bits));
            if (style == CursorStyle::RedDot) {
                drawRedDot(canvas, 0.0, 0.0, unitScale);
            } else {
                drawCatnipWand(canvas, 0.0, 0.0, unitScale, bx, by);
            }

            // Convert premultiplied BGRA to straight BGRA expected by Windows cursor alpha channel
            auto* px = static_cast<uint32_t*>(bits);
            for (int i = 0; i < size * size; ++i) {
                uint32_t p = px[i];
                uint32_t a = (p >> 24) & 0xFFu;
                if (a > 0 && a < 255) {
                    uint32_t r = std::min(255u, (((p >> 16) & 0xFFu) * 255u + a / 2) / a);
                    uint32_t g = std::min(255u, (((p >> 8) & 0xFFu) * 255u + a / 2) / a);
                    uint32_t b = std::min(255u, ((p & 0xFFu) * 255u + a / 2) / a);
                    px[i] = (a << 24) | (r << 16) | (g << 8) | b;
                }
            }
        }

        int maskStride = ((size + 15) / 16) * 2;
        std::vector<uint8_t> maskBits(static_cast<size_t>(maskStride) * size, hidden ? 0xFF : 0x00);
        HBITMAP hMask = CreateBitmap(size, size, 1, 1, maskBits.data());
        if (!hMask) {
            DeleteObject(hColor);
            return nullptr;
        }

        const bool isDot = (style == CursorStyle::RedDot);
        DWORD hotX = static_cast<DWORD>(std::clamp(
            static_cast<int>(std::lround((isDot ? DOT_HOT_X : HOT_X) * unitScale)), 0, size - 1));
        DWORD hotY = static_cast<DWORD>(std::clamp(
            static_cast<int>(std::lround((isDot ? DOT_HOT_Y : HOT_Y) * unitScale)), 0, size - 1));
        ICONINFO info{};
        info.fIcon = FALSE;
        info.xHotspot = hotX;
        info.yHotspot = hotY;
        info.hbmMask = hMask;
        info.hbmColor = hColor;

        HICON tmpl = CreateIconIndirect(&info);
        DeleteObject(hMask);
        DeleteObject(hColor);
        return tmpl;
    }
};

} // namespace cat
