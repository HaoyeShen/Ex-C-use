#include "wpin_overlay.hpp"

#ifdef _WIN32

#include <algorithm>
#include <cmath>

namespace wpin::app {
namespace {

constexpr DWORD kWdaExcludeFromCapture = 0x00000011;
constexpr DWORD kWdaMonitor = 0x00000001;
constexpr DWORD kWdaNone = 0x00000000;
constexpr float kPi = 3.14159265358979323846f;
constexpr int kEdgeBand = 46;

using PFN_SetAffinity = BOOL(WINAPI*)(HWND, DWORD);

PFN_SetAffinity resolve_set_affinity() {
    static PFN_SetAffinity fn = reinterpret_cast<PFN_SetAffinity>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetWindowDisplayAffinity"));
    return fn;
}

LRESULT CALLBACK ov_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int bucket_up(int value, int step = 64) {
    return ((std::max(step, value) + step - 1) / step) * step;
}

float sd_rounded_box(float px, float py, float cx, float cy, float hx, float hy, float r) {
    const float qx = std::fabs(px - cx) - hx + r;
    const float qy = std::fabs(py - cy) - hy + r;
    const float ox = std::max(qx, 0.0f);
    const float oy = std::max(qy, 0.0f);
    return std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - r;
}

// Exact macOS ControlEdge.swift palette (8 colors, 10.4s conic cycle).
struct RgbF { float r, g, b; };
constexpr RgbF kEdgePalette[8] = {
    {0x50 / 255.0f, 0xEF / 255.0f, 0xFB / 255.0f},
    {0x18 / 255.0f, 0x8E / 255.0f, 0xFF / 255.0f},
    {0x6D / 255.0f, 0x77 / 255.0f, 0xFF / 255.0f},
    {0xBB / 255.0f, 0x92 / 255.0f, 0xFF / 255.0f},
    {0x45 / 255.0f, 0xBF / 255.0f, 0xFF / 255.0f},
    {0x65 / 255.0f, 0xFA / 255.0f, 0xED / 255.0f},
    {0x40 / 255.0f, 0x9C / 255.0f, 0xFF / 255.0f},
    {0x65 / 255.0f, 0x6E / 255.0f, 0xFF / 255.0f},
};

RgbF sample_edge_color(float u) {
    u = u - std::floor(u);
    const float pos = u * 8.0f;
    const int i0 = static_cast<int>(std::floor(pos)) & 7;
    const int i1 = (i0 + 1) & 7;
    const float t = pos - std::floor(pos);
    return {
        kEdgePalette[i0].r + (kEdgePalette[i1].r - kEdgePalette[i0].r) * t,
        kEdgePalette[i0].g + (kEdgePalette[i1].g - kEdgePalette[i0].g) * t,
        kEdgePalette[i0].b + (kEdgePalette[i1].b - kEdgePalette[i0].b) * t,
    };
}

}  // namespace

PointerOverlay::~PointerOverlay() { destroy(); }

bool PointerOverlay::init(HINSTANCE inst) {
    if (hwnd_) return true;
    WNDCLASSW wc{};
    wc.lpfnWndProc = ov_proc;
    wc.hInstance = inst;
    wc.lpszClassName = L"WingpinPointerOverlay";
    RegisterClassW(&wc);

    hwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                            wc.lpszClassName, L"", WS_POPUP, 0, 0, win_w_, win_h_, nullptr, nullptr, inst, nullptr);
    if (!hwnd_) return false;
    surf_.init(hwnd_, static_cast<uint32_t>(win_w_), static_cast<uint32_t>(win_h_), true, false, true);
    apply_capture_affinity();
    notify_decorative();
    return true;
}

void PointerOverlay::destroy() {
    if (hwnd_) {
        if (on_decorative_changed) on_decorative_changed(nullptr);
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    has_pos_ = false;
    dirty_ = false;
    need_topmost_ = false;
    art_.clear();
}

void PointerOverlay::notify_decorative() {
    if (on_decorative_changed) on_decorative_changed(decorative_hwnd());
}

void PointerOverlay::apply_capture_affinity() {
    if (!hwnd_) return;
    if (auto fn = resolve_set_affinity()) {
        // Mirror macOS recordPointer: exclude private overlays when disabled (and never expose question UI!).
        const bool allow_record = record_pointer_ && question_.empty();
        if (allow_record) {
            fn(hwnd_, kWdaNone);
        } else if (!fn(hwnd_, kWdaExcludeFromCapture)) {
            fn(hwnd_, kWdaMonitor);
        }
    }
}

void PointerOverlay::set_options(bool visible, bool trail, wpin::gfx::SparkLevel spark_level, bool record_pointer) {
    visible_ = visible;
    show_trail_ = trail;
    spark_level_ = spark_level;
    record_pointer_ = record_pointer;
    art_.set_spark_level(spark_level);
    apply_capture_affinity();
    notify_decorative();
    if (!visible_ && hwnd_) ShowWindow(hwnd_, SW_HIDE);
    else dirty_ = true;
}

void PointerOverlay::set_state(wpin::gfx::PointerState state) {
    art_.set_state(state);
    if (state == wpin::gfx::PointerState::Stopped) clear_immediately();
    else dirty_ = true;
}

void PointerOverlay::set_question(const std::string& text) {
    if (question_ == text) return;
    if (!text.empty() && on_decorative_changed) on_decorative_changed(nullptr);
    question_ = text;
    apply_capture_affinity(); // Hide from screen recording whenever showing a model question!
    if (text.empty()) notify_decorative();
    dirty_ = true;
    if (art_.active()) render();
}

void PointerOverlay::push_position(float screen_x, float screen_y, bool clicking) {
    if (!visible_ || !hwnd_) return;
    art_.push_live({screen_x, screen_y}, clicking, show_trail_, spark_level_);
    dirty_ = true;
    need_topmost_ = true; // Re-assert HWND_TOPMOST over newly activated windows.
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    render();
}

void PointerOverlay::preview_spark(float screen_x, float screen_y, wpin::gfx::SparkLevel level) {
    if (!hwnd_ || level == wpin::gfx::SparkLevel::Off) return;
    visible_ = true;
    spark_level_ = level;
    art_.preview_spark({screen_x, screen_y}, level, false);
    dirty_ = true;
    need_topmost_ = true;
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    render();
}

void PointerOverlay::clear_immediately() {
    art_.clear();
    question_.clear();
    has_pos_ = false;
    dirty_ = false;
    need_topmost_ = false;
    apply_capture_affinity();
    notify_decorative();
    if (hwnd_) ShowWindow(hwnd_, SW_HIDE);
}

void PointerOverlay::tick(float dt_s) {
    if (!art_.active() || !hwnd_) return;
    const bool was_animated = art_.animated();
    art_.advance(dt_s);
    if (!art_.active()) {
        clear_immediately();
        return;
    }
    if (dirty_ || was_animated || art_.animated()) render();
}

void PointerOverlay::render() {
    if (!hwnd_ || !visible_ || !art_.active()) return;
    dirty_ = false;
    const float extra_r = question_.empty() ? 60.0f : 244.0f;
    const float extra_b = question_.empty() ? 60.0f : 68.0f;
    float bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;
    if (!art_.bounding_box(bx0, by0, bx1, by1, show_trail_, spark_level_, extra_r, extra_b)) return;

    const int ox = static_cast<int>(std::floor(bx0));
    const int oy = static_cast<int>(std::floor(by0));
    const int need_w = std::clamp(static_cast<int>(std::ceil(bx1 - bx0)), 160, 1280);
    const int need_h = std::clamp(static_cast<int>(std::ceil(by1 - by0)), 160, 960);
    const int target_w = bucket_up(need_w, 64);
    const int target_h = bucket_up(need_h, 64);
    // Grow immediately; shrink only when clearly oversized to avoid realloc thrashing during flights.
    const bool resize_needed = (target_w > win_w_ || target_h > win_h_ ||
                                target_w + 192 < win_w_ || target_h + 192 < win_h_);
    if (resize_needed) {
        win_w_ = target_w;
        win_h_ = target_h;
        surf_.resize(static_cast<uint32_t>(win_w_), static_cast<uint32_t>(win_h_));
        has_pos_ = false;
    }
    if (!has_pos_ || need_topmost_ || ox != last_ox_ || oy != last_oy_) {
        last_ox_ = ox;
        last_oy_ = oy;
        has_pos_ = true;
        need_topmost_ = false;
        SetWindowPos(hwnd_, HWND_TOPMOST, ox, oy, win_w_, win_h_, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }

    wpin::gfx::CommandList cl;
    cl.clear(wpin::gfx::Color::rgba(0, 0, 0, 0));
    art_.append_ex(cl, {static_cast<float>(ox), static_cast<float>(oy)}, show_trail_, spark_level_);
    if (!question_.empty()) {
        const auto tip = art_.tip();
        const float lx = tip.x - ox;
        const float ly = tip.y - oy;
        const wpin::gfx::Rect pill{lx + 24.0f, ly + 8.0f, 210.0f, 44.0f};
        cl.liquid_glass(pill, 12.0f, wpin::gfx::Color::rgba(0.08f, 0.12f, 0.24f, 0.90f),
                        wpin::gfx::Color::hex(0x4FC3FF, 0.7f), wpin::gfx::Color::rgba(1, 1, 1, 0.15f));
        cl.text({pill.x + 10, pill.y + 4, pill.w - 20, pill.h - 8}, question_, 11.5f,
                wpin::gfx::Color::rgba(0.95f, 0.98f, 1.0f, 1.0f), 500, 0, true);
    }
    surf_.render(cl, nullptr);
}

// ============================================================================
// EdgeGlowOverlay — exact macOS ControlEdge.swift reproduction
// ============================================================================

EdgeGlowOverlay::~EdgeGlowOverlay() { destroy(); }

void EdgeGlowOverlay::free_strip(Strip& s) {
    if (s.mem_dc) { DeleteDC(s.mem_dc); s.mem_dc = nullptr; }
    if (s.dib) { DeleteObject(s.dib); s.dib = nullptr; }
    s.bits = nullptr;
    s.angle_u.clear();
    s.alpha.clear();
    s.active_idx.clear();
}

bool EdgeGlowOverlay::init(HINSTANCE inst) {
    if (strips_[0].hwnd) return true;
    inst_ = inst;
    WNDCLASSW wc{};
    wc.lpfnWndProc = ov_proc;
    wc.hInstance = inst;
    wc.lpszClassName = L"WingpinEdgeGlowOverlay";
    RegisterClassW(&wc);

    auto set_aff = resolve_set_affinity();
    for (auto& s : strips_) {
        s.hwnd = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
            wc.lpszClassName, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, inst, nullptr);
        if (!s.hwnd) {
            destroy();
            return false;
        }
        // Always exclude private control-edge chrome from capture/recordings (matches macOS OverlayPanel).
        if (set_aff) {
            if (!set_aff(s.hwnd, kWdaExcludeFromCapture)) set_aff(s.hwnd, kWdaMonitor);
        }
    }
    return true;
}

void EdgeGlowOverlay::destroy() {
    for (auto& s : strips_) {
        free_strip(s);
        if (s.hwnd) {
            DestroyWindow(s.hwnd);
            s.hwnd = nullptr;
        }
    }
    visible_ = false;
    has_bounds_ = false;
}

std::vector<HWND> EdgeGlowOverlay::decorative_hwnds() const {
    std::vector<HWND> out;
    out.reserve(4);
    for (const auto& s : strips_) {
        if (s.hwnd) out.push_back(s.hwnd);
    }
    return out;
}

void EdgeGlowOverlay::rebuild_geometry(const RECT& bounds) {
    bounds_ = bounds;
    has_bounds_ = true;
    const int full_w = std::max(1, static_cast<int>(bounds.right - bounds.left));
    const int full_h = std::max(1, static_cast<int>(bounds.bottom - bounds.top));
    const int band = std::min({kEdgeBand, full_w / 2, full_h / 2});
    const int side_h = std::max(0, full_h - band * 2);

    const RECT rects[4] = {
        {bounds.left, bounds.top, bounds.right, bounds.top + band},                    // Top
        {bounds.left, bounds.bottom - band, bounds.right, bounds.bottom},              // Bottom
        {bounds.left, bounds.top + band, bounds.left + band, bounds.top + band + side_h},   // Left
        {bounds.right - band, bounds.top + band, bounds.right, bounds.top + band + side_h}, // Right
    };

    // Exact macOS ControlEdge.swift 10 feathered stroke layers.
    static constexpr float kWidths[10] = {46, 38, 31, 25, 20, 15, 11, 8, 5.5f, 3};
    static constexpr float kStrength[10] = {0.016f, 0.018f, 0.025f, 0.032f, 0.047f, 0.07f, 0.10f, 0.15f, 0.35f, 0.95f};
    const float cx = full_w * 0.5f;
    const float cy = full_h * 0.5f;
    const float hx = std::max(1.0f, full_w * 0.5f - 1.5f);
    const float hy = std::max(1.0f, full_h * 0.5f - 1.5f);

    for (size_t i = 0; i < 4; ++i) {
        Strip& s = strips_[i];
        free_strip(s);
        s.x = rects[i].left;
        s.y = rects[i].top;
        s.w = std::max(0, static_cast<int>(rects[i].right - rects[i].left));
        s.h = std::max(0, static_cast<int>(rects[i].bottom - rects[i].top));
        if (s.w == 0 || s.h == 0) continue;

        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = s.w;
        bi.bmiHeader.biHeight = -s.h; // top-down
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        HDC screen = GetDC(nullptr);
        s.mem_dc = CreateCompatibleDC(screen);
        void* raw = nullptr;
        s.dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &raw, nullptr, 0);
        if (screen) ReleaseDC(nullptr, screen);
        if (!s.mem_dc || !s.dib || !raw) {
            free_strip(s);
            continue;
        }
        SelectObject(s.mem_dc, s.dib);
        s.bits = static_cast<uint8_t*>(raw);
        std::fill_n(s.bits, static_cast<size_t>(s.w) * static_cast<size_t>(s.h) * 4, 0);

        const size_t total = static_cast<size_t>(s.w) * static_cast<size_t>(s.h);
        s.angle_u.reserve(total / 2);
        s.alpha.reserve(total / 2);
        s.active_idx.reserve(total / 2);
        for (int py = 0; py < s.h; ++py) {
            const float wy = static_cast<float>(s.y - bounds.top + py) + 0.5f;
            for (int px = 0; px < s.w; ++px) {
                const float wx = static_cast<float>(s.x - bounds.left + px) + 0.5f;
                const float sd = std::fabs(sd_rounded_box(wx, wy, cx, cy, hx, hy, 15.0f));
                if (sd > 24.5f) continue;
                float rem = 1.0f;
                for (int layer = 0; layer < 10; ++layer) {
                    const float half_w = kWidths[layer] * 0.5f;
                    if (sd <= half_w + 0.8f) {
                        const float cov = std::clamp(half_w + 0.5f - sd, 0.0f, 1.0f);
                        rem *= (1.0f - kStrength[layer] * cov);
                    }
                }
                const float a = std::clamp(1.0f - rem, 0.0f, 1.0f);
                if (a <= 0.004f) continue;
                float ang = std::atan2(wy - cy, wx - cx);
                if (ang < 0.0f) ang += 2.0f * kPi;
                s.active_idx.push_back(static_cast<uint32_t>(py * s.w + px));
                s.angle_u.push_back(ang / (2.0f * kPi));
                s.alpha.push_back(a);
            }
        }
    }
}

void EdgeGlowOverlay::show_on_rect(const RECT& bounds) {
    if (!strips_[0].hwnd) return;
    const bool geometry_changed = !has_bounds_ || !EqualRect(&bounds_, &bounds);
    if (geometry_changed) rebuild_geometry(bounds);
    if (!visible_ || geometry_changed) {
        visible_ = true;
        render_accum_s_ = 0.0f;
        render_phase();
        for (const auto& s : strips_) {
            if (s.hwnd && s.w > 0 && s.h > 0) {
                SetWindowPos(s.hwnd, HWND_TOPMOST, s.x, s.y, s.w, s.h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
            }
        }
    }
}

void EdgeGlowOverlay::hide() {
    if (!visible_) return;
    visible_ = false;
    for (const auto& s : strips_) {
        if (s.hwnd) ShowWindow(s.hwnd, SW_HIDE);
    }
}

void EdgeGlowOverlay::tick(float dt_s) {
    if (!visible_ || !strips_[0].hwnd) return;
    elapsed_s_ = std::fmod(elapsed_s_ + std::clamp(dt_s, 0.0f, 0.1f), 10.4f);
    render_accum_s_ += dt_s;
    if (render_accum_s_ < 0.032f) return; // ~30 fps smooth conic gradient animation
    render_accum_s_ = 0.0f;
    render_phase();
}

void EdgeGlowOverlay::render_phase() {
    const float phase = elapsed_s_ / 10.4f;
    POINT src{0, 0};
    BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    for (auto& s : strips_) {
        if (!s.hwnd || !s.mem_dc || !s.bits || s.w <= 0 || s.h <= 0) continue;
        const size_t n = s.active_idx.size();
        for (size_t k = 0; k < n; ++k) {
            const float a = s.alpha[k];
            const RgbF c = sample_edge_color(s.angle_u[k] - phase);
            uint8_t* px = s.bits + static_cast<size_t>(s.active_idx[k]) * 4;
            px[0] = static_cast<uint8_t>(std::clamp(c.b * a * 255.0f, 0.0f, 255.0f));
            px[1] = static_cast<uint8_t>(std::clamp(c.g * a * 255.0f, 0.0f, 255.0f));
            px[2] = static_cast<uint8_t>(std::clamp(c.r * a * 255.0f, 0.0f, 255.0f));
            px[3] = static_cast<uint8_t>(std::clamp(a * 255.0f, 0.0f, 255.0f));
        }
        POINT dst{s.x, s.y};
        SIZE sz{s.w, s.h};
        UpdateLayeredWindow(s.hwnd, nullptr, &dst, &sz, s.mem_dc, &src, 0, &bf, ULW_ALPHA);
    }
}

}  // namespace wpin::app

#endif