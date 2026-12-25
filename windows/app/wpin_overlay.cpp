#include "wpin_overlay.hpp"

#ifdef _WIN32

namespace wpin::app {
namespace {

constexpr DWORD kWdaExcludeFromCapture = 0x00000011;
constexpr DWORD kWdaMonitor = 0x00000001;
constexpr DWORD kWdaNone = 0x00000000;

using PFN_SetAffinity = BOOL(WINAPI*)(HWND, DWORD);

LRESULT CALLBACK ov_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    return DefWindowProcW(hwnd, msg, wp, lp);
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
    art_.clear();
}

void PointerOverlay::notify_decorative() {
    if (on_decorative_changed) on_decorative_changed(decorative_hwnd());
}

void PointerOverlay::apply_capture_affinity() {
    if (!hwnd_) return;
    static PFN_SetAffinity fn = reinterpret_cast<PFN_SetAffinity>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetWindowDisplayAffinity"));
    if (fn) {
        // Mirror macOS recordPointer: exclude private overlays when disabled (and never expose question UI!).
        const bool allow_record = record_pointer_ && question_.empty();
        if (allow_record) {
            fn(hwnd_, kWdaNone);
        } else if (!fn(hwnd_, kWdaExcludeFromCapture)) {
            fn(hwnd_, kWdaMonitor);
        }
    }
}

void PointerOverlay::set_options(bool visible, bool trail, bool sparkles, bool record_pointer) {
    visible_ = visible;
    show_trail_ = trail;
    show_sparkles_ = sparkles;
    record_pointer_ = record_pointer;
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
    art_.push({screen_x, screen_y}, clicking, show_trail_, show_sparkles_);
    dirty_ = true;
    has_pos_ = false; // Re-assert HWND_TOPMOST over newly activated windows.
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    render();
}

void PointerOverlay::clear_immediately() {
    art_.clear();
    question_.clear();
    has_pos_ = false;
    dirty_ = false;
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
    const auto tip = art_.tip();
    const int ox = static_cast<int>(tip.x - win_w_ * wpin::gfx::PointerArt::viewport_anchor);
    const int oy = static_cast<int>(tip.y - win_h_ * wpin::gfx::PointerArt::viewport_anchor);
    if (!has_pos_ || ox != last_ox_ || oy != last_oy_) {
        last_ox_ = ox;
        last_oy_ = oy;
        has_pos_ = true;
        SetWindowPos(hwnd_, HWND_TOPMOST, ox, oy, win_w_, win_h_, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }

    wpin::gfx::CommandList cl;
    cl.clear(wpin::gfx::Color::rgba(0, 0, 0, 0));
    art_.append(cl, {static_cast<float>(ox), static_cast<float>(oy)}, show_trail_, show_sparkles_);
    const float lx = tip.x - ox;
    const float ly = tip.y - oy;
    if (!question_.empty()) {
        const wpin::gfx::Rect pill{lx + 24.0f, ly + 8.0f, 210.0f, 44.0f};
        cl.liquid_glass(pill, 12.0f, wpin::gfx::Color::rgba(0.08f, 0.12f, 0.24f, 0.90f),
                        wpin::gfx::Color::hex(0x4FC3FF, 0.7f), wpin::gfx::Color::rgba(1, 1, 1, 0.15f));
        cl.text({pill.x + 10, pill.y + 4, pill.w - 20, pill.h - 8}, question_, 11.5f,
                wpin::gfx::Color::rgba(0.95f, 0.98f, 1.0f, 1.0f), 500, 0, true);
    }
    surf_.render(cl, nullptr);
}

}  // namespace wpin::app

#endif
