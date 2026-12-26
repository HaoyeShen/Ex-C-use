#include "wpin_input.hpp"
#include "wpin_capture.hpp"

#ifdef _WIN32

#include <algorithm>
#include <cctype>
#include <mutex>
#include <sstream>
#include <thread>

namespace wpin::client {
namespace {

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string lower_ascii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim_ascii(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return std::string(s);
}

WORD map_vk(const std::string& name) {
    const std::string k = lower_ascii(trim_ascii(name));
    if (k.size() == 1) {
        const unsigned char c = static_cast<unsigned char>(k[0]);
        if (c >= 'a' && c <= 'z') return static_cast<WORD>('A' + (c - 'a'));
        if (c >= '0' && c <= '9') return static_cast<WORD>(c);
        switch (c) {
            case '-': return VK_OEM_MINUS;
            case '=': case '+': return VK_OEM_PLUS;
            case '[': return VK_OEM_4;
            case ']': return VK_OEM_6;
            case ';': return VK_OEM_1;
            case '\'': return VK_OEM_7;
            case '\\': return VK_OEM_5;
            case ',': return VK_OEM_COMMA;
            case '.': return VK_OEM_PERIOD;
            case '/': return VK_OEM_2;
            case '`': return VK_OEM_3;
        }
    }
    if (k == "return" || k == "enter" || k == "ret") return VK_RETURN;
    if (k == "escape" || k == "esc") return VK_ESCAPE;
    if (k == "tab") return VK_TAB;
    if (k == "space" || k == "spacebar") return VK_SPACE;
    if (k == "delete" || k == "backspace" || k == "bs" || k == "bksp") return VK_BACK;
    if (k == "forwarddelete" || k == "del") return VK_DELETE;
    if (k == "insert" || k == "ins") return VK_INSERT;
    if (k == "up" || k == "arrowup") return VK_UP;
    if (k == "down" || k == "arrowdown") return VK_DOWN;
    if (k == "left" || k == "arrowleft") return VK_LEFT;
    if (k == "right" || k == "arrowright") return VK_RIGHT;
    if (k == "home") return VK_HOME;
    if (k == "end") return VK_END;
    if (k == "pageup" || k == "pgup" || k == "page_up" || k == "prior") return VK_PRIOR;
    if (k == "pagedown" || k == "pgdn" || k == "page_down" || k == "next") return VK_NEXT;
    if (k == "capslock" || k == "caps") return VK_CAPITAL;
    if (k == "numlock") return VK_NUMLOCK;
    if (k == "scrolllock") return VK_SCROLL;
    if (k == "pause" || k == "break") return VK_PAUSE;
    if (k == "printscreen" || k == "prtsc" || k == "snapshot") return VK_SNAPSHOT;
    if (k == "help") return VK_HELP;
    if (k == "volumeup") return VK_VOLUME_UP;
    if (k == "volumedown") return VK_VOLUME_DOWN;
    if (k == "mute") return VK_VOLUME_MUTE;
    if (k == "shift" || k == "lshift" || k == "leftshift") return VK_SHIFT;
    if (k == "rightshift" || k == "rshift") return VK_RSHIFT;
    if (k == "ctrl" || k == "control" || k == "lctrl" || k == "ctl") return VK_CONTROL;
    if (k == "rightcontrol" || k == "rctrl" || k == "rightctrl") return VK_RCONTROL;
    if (k == "alt" || k == "option" || k == "opt" || k == "lalt") return VK_MENU;
    if (k == "rightoption" || k == "ralt" || k == "rightalt") return VK_RMENU;
    if (k == "cmd" || k == "win" || k == "lwin" || k == "meta" || k == "super" || k == "command") return VK_LWIN;
    if (k == "rightcmd" || k == "rwin" || k == "rcmd" || k == "rightcommand") return VK_RWIN;
    if (k == "minus") return VK_OEM_MINUS;
    if (k == "equal" || k == "equals" || k == "plus") return VK_OEM_PLUS;
    if (k == "comma") return VK_OEM_COMMA;
    if (k == "period") return VK_OEM_PERIOD;
    if (k == "slash") return VK_OEM_2;
    if (k == "backslash") return VK_OEM_5;
    if (k == "semicolon") return VK_OEM_1;
    if (k == "quote") return VK_OEM_7;
    if (k == "backtick" || k == "grave") return VK_OEM_3;
    if (k.size() >= 2 && k[0] == 'f') {
        const int num = std::atoi(k.c_str() + 1);
        if (num >= 1 && num <= 24) return static_cast<WORD>(VK_F1 + (num - 1));
    }
    return 0;
}

std::vector<WORD> parse_combo(const std::string& combo) {
    std::vector<WORD> vks;
    std::string_view rest = combo;
    while (!rest.empty() && std::isspace(static_cast<unsigned char>(rest.front()))) rest.remove_prefix(1);
    while (!rest.empty() && std::isspace(static_cast<unsigned char>(rest.back()))) rest.remove_suffix(1);
    if (rest.empty()) return {};
    if (rest == "+") return {VK_OEM_PLUS};
    while (true) {
        while (!rest.empty() && std::isspace(static_cast<unsigned char>(rest.front()))) rest.remove_prefix(1);
        const bool final_plus = !vks.empty() && rest == "+";
        const size_t pos = final_plus ? std::string_view::npos : rest.find('+');
        const WORD key = map_vk(trim_ascii(rest.substr(0, pos)));
        if (!key) return {};
        vks.push_back(key);
        if (pos == std::string_view::npos) break;
        rest.remove_prefix(pos + 1);
    }
    return vks;
}

DWORD window_pid(HWND hwnd) {
    DWORD pid = 0;
    if (hwnd) GetWindowThreadProcessId(hwnd, &pid);
    return pid;
}

bool within_target(HWND hwnd, HWND target, DWORD pid) {
    return hwnd && GetAncestor(hwnd, GA_ROOT) == target && window_pid(hwnd) == pid;
}

bool target_point(const RECT& bounds, int x, int y, POINT& pt) {
    if (x < 0 || y < 0 || x >= static_cast<int64_t>(bounds.right) - bounds.left ||
        y >= static_cast<int64_t>(bounds.bottom) - bounds.top) return false;
    pt = {bounds.left + x, bounds.top + y};
    return true;
}

bool contains_rect(const RECT& outer, const RECT& inner) {
    return inner.left >= outer.left && inner.top >= outer.top &&
           inner.right <= outer.right && inner.bottom <= outer.bottom &&
           inner.right > inner.left && inner.bottom > inner.top;
}

// Maximized Windows frames (Chrome, Edge, Explorer, VS Code) extend past the
// monitor bounds by the invisible resize border (~8 px at 96 DPI, larger on high DPI).
// Allow that border overhang only for IsZoomed windows owned by the shared monitor.
bool within_display_bounds(HWND root, const RECT& rect, const RECT& display_bounds, HMONITOR display_scope) {
    if (rect.right <= rect.left || rect.bottom <= rect.top) return false;
    RECT overlap{};
    if (!IntersectRect(&overlap, &rect, &display_bounds)) return false;
    if (contains_rect(display_bounds, rect)) return true;
    if (!root) return false;
    const bool covers_monitor = rect.left <= display_bounds.left && rect.top <= display_bounds.top &&
                                rect.right >= display_bounds.right && rect.bottom >= display_bounds.bottom;
    if (!IsZoomed(root) && !covers_monitor) return false;
    if (display_scope && MonitorFromWindow(root, MONITOR_DEFAULTTONULL) != display_scope) return false;
    const int pad = std::max(16, GetSystemMetrics(SM_CXSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER) + 12);
    return rect.left >= display_bounds.left - pad && rect.top >= display_bounds.top - pad &&
           rect.right <= display_bounds.right + pad && rect.bottom <= display_bounds.bottom + pad;
}

INPUT mouse_move(POINT pt) {
    const int left = GetSystemMetrics(SM_XVIRTUALSCREEN), top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int width = std::max(1, GetSystemMetrics(SM_CXVIRTUALSCREEN) - 1);
    const int height = std::max(1, GetSystemMetrics(SM_CYVIRTUALSCREEN) - 1);
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dx = static_cast<LONG>((static_cast<int64_t>(pt.x) - left) * 65535 / width);
    input.mi.dy = static_cast<LONG>((static_cast<int64_t>(pt.y) - top) * 65535 / height);
    input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    input.mi.dwExtraInfo = InputArbiter::kInjectedSignature;
    return input;
}

INPUT key_input(WORD vk, bool release) {
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = vk;
    input.ki.dwFlags = release ? KEYEVENTF_KEYUP : 0;
    input.ki.dwExtraInfo = InputArbiter::kInjectedSignature;
    return input;
}

InputReceipt send_failed(UINT sent) {
    return {false, false, sent ? "send_input" : "none", sent ? "send_input_partial" : "send_input_failed"};
}

}  // namespace

struct InputArbiter::Impl {
    std::mutex mu;
    std::function<void(const char*)> on_stop;
    std::atomic_bool armed{false};
    std::atomic_bool quit{false};
    std::atomic_bool reset_mouse{false};
    std::string reason;
    std::thread thread;
    std::atomic<DWORD> thread_id{0};
    HHOOK kb_hook = nullptr;
    HHOOK ms_hook = nullptr;
    ULONGLONG last_esc_ms = 0;
    POINT last_mouse{0, 0};
    bool has_mouse = false;
    InputArbiter* owner = nullptr;

    static LRESULT CALLBACK kb_proc(int code, WPARAM wp, LPARAM lp) {
        auto* active = g_active;
        if (code == HC_ACTION && active) {
            auto* k = reinterpret_cast<KBDLLHOOKSTRUCT*>(lp);
            if (k && k->dwExtraInfo != kInjectedSignature && (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN)) {
                if (k->vkCode == VK_ESCAPE) {
                    const ULONGLONG now = GetTickCount64();
                    if (active->last_esc_ms && (now - active->last_esc_ms) <= 450) {
                        active->trigger("double_esc");
                    }
                    active->last_esc_ms = now;
                } else if (active->armed.load()) {
                    active->trigger("user_keyboard_takeover");
                }
            }
        }
        return CallNextHookEx(nullptr, code, wp, lp);
    }

    static LRESULT CALLBACK ms_proc(int code, WPARAM wp, LPARAM lp) {
        auto* active = g_active;
        if (code == HC_ACTION && active && active->armed.load()) {
            auto* m = reinterpret_cast<MSLLHOOKSTRUCT*>(lp);
            if (m && m->dwExtraInfo != kInjectedSignature) {
                if (wp == WM_LBUTTONDOWN || wp == WM_RBUTTONDOWN || wp == WM_MOUSEWHEEL) {
                    active->trigger("user_mouse_takeover");
                } else if (wp == WM_MOUSEMOVE) {
                    if (active->reset_mouse.exchange(false)) active->has_mouse = false;
                    if (active->has_mouse) {
                        const int dx = std::abs(m->pt.x - active->last_mouse.x);
                        const int dy = std::abs(m->pt.y - active->last_mouse.y);
                        if (dx + dy > 18) active->trigger("user_mouse_takeover");
                    }
                    active->last_mouse = m->pt;
                    active->has_mouse = true;
                }
            }
        }
        return CallNextHookEx(nullptr, code, wp, lp);
    }

    void trigger(const char* why) {
        std::function<void(const char*)> cb;
        {
            std::lock_guard lock(mu);
            if (owner && owner->stopped_.exchange(true)) return;
            reason = why ? why : "stopped";
            cb = on_stop;
        }
        if (cb) cb(why);
    }

    // A low-level hook is dispatched on the thread that installed it.
    static inline thread_local Impl* g_active = nullptr;
};

InputArbiter::InputArbiter() : impl_(std::make_unique<Impl>()) { impl_->owner = this; }
InputArbiter::~InputArbiter() { stop(); }

void InputArbiter::start(std::function<void(const char*)> on_stop) {
    stop();
    {
        std::lock_guard lock(impl_->mu);
        impl_->on_stop = std::move(on_stop);
        impl_->reason.clear();
    }
    stopped_.store(false);
    impl_->quit.store(false);
    impl_->has_mouse = false;
    impl_->last_esc_ms = 0;
    impl_->thread = std::thread([this] {
        MSG msg{};
        PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
        impl_->thread_id.store(GetCurrentThreadId());
        Impl::g_active = impl_.get();
        impl_->kb_hook = SetWindowsHookExW(WH_KEYBOARD_LL, Impl::kb_proc, GetModuleHandleW(nullptr), 0);
        impl_->ms_hook = SetWindowsHookExW(WH_MOUSE_LL, Impl::ms_proc, GetModuleHandleW(nullptr), 0);
        while (!impl_->quit.load() && GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (impl_->kb_hook) UnhookWindowsHookEx(impl_->kb_hook);
        if (impl_->ms_hook) UnhookWindowsHookEx(impl_->ms_hook);
        impl_->kb_hook = nullptr;
        impl_->ms_hook = nullptr;
        Impl::g_active = nullptr;
    });
}

void InputArbiter::stop() {
    request_stop();
    impl_->armed.store(false);
    impl_->quit.store(true);
    if (const auto tid = impl_->thread_id.load()) PostThreadMessageW(tid, WM_QUIT, 0, 0);
    if (impl_->thread.joinable()) impl_->thread.join();
    impl_->thread_id.store(0);
}

void InputArbiter::arm_takeover_detection(bool armed) {
    impl_->reset_mouse.store(true);
    impl_->armed.store(armed);
}

void InputArbiter::reset_stop() {
    std::lock_guard lock(impl_->mu);
    impl_->reason.clear();
    stopped_.store(false);
}

std::string InputArbiter::stop_reason() const {
    std::lock_guard lock(impl_->mu);
    return impl_->reason;
}

bool InputArbiter::can_send_input_to(HWND target, std::string& reason_out) {
    WindowInfo info;
    if (!inspect_window(target, info)) {
        reason_out = "stale_target: window unavailable";
        return false;
    }
    if (info.elevated) {
        reason_out = "uipi_blocked: target process is elevated";
        return false;
    }
    reason_out.clear();
    return true;
}

bool InputArbiter::can_send_display_input_to(HWND target, std::string& reason_out) {
    WindowInfo info;
    if (!inspect_display_input_window(target, info)) {
        reason_out = "stale_target: window unavailable";
        return false;
    }
    if (info.elevated) {
        reason_out = "uipi_blocked: target process is elevated";
        return false;
    }
    reason_out.clear();
    return true;
}

void WindowExecutor::set_target(HWND hwnd, DWORD expected_pid) {
    release_all_held();
    target_ = hwnd;
    target_pid_ = expected_pid ? expected_pid : window_pid(hwnd);
}

void WindowExecutor::set_arbiter(InputArbiter* arbiter) { arbiter_ = arbiter; }

void WindowExecutor::set_display_scope(HMONITOR monitor, const RECT& bounds,
                                       std::function<bool()> authorized_desktop) {
    display_scope_ = monitor;
    display_bounds_ = bounds;
    authorized_desktop_ = std::move(authorized_desktop);
}

bool WindowExecutor::current_target() const {
    if (!target_pid_ || window_pid(target_) != target_pid_) return false;
    if (!display_scope_) return true;
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    RECT window{};
    return authorized_desktop_ && authorized_desktop_() &&
           GetMonitorInfoW(display_scope_, &monitor) && EqualRect(&monitor.rcMonitor, &display_bounds_) &&
           IsWindowVisible(target_) && !IsIconic(target_) && GetWindowRect(target_, &window) &&
           within_display_bounds(target_, window, display_bounds_, display_scope_);
}

bool WindowExecutor::prepare_drive(bool activate, std::string& reason) const {
    const bool allowed = display_scope_
        ? InputArbiter::can_send_display_input_to(target_, reason)
        : InputArbiter::can_send_input_to(target_, reason);
    if (!current_target() || !allowed) {
        if (reason.empty()) reason = "stale_target";
        return false;
    }
    if (activate && !display_scope_ && GetForegroundWindow() != target_ && !(arbiter_ && arbiter_->is_stopped()))
        SetForegroundWindow(target_);
    return true;
}

InputReceipt WindowExecutor::check_drive(bool keyboard, const POINT* hit) const {
    if (!current_target()) return {false, false, "none", "stale_target"};
    const bool display_pointer = display_scope_ && hit && !keyboard;
    if (!display_pointer && GetForegroundWindow() != target_)
        return {false, false, "none", "target_not_foreground"};

    GUITHREADINFO gui{};
    gui.cbSize = sizeof(gui);
    if (!GetGUIThreadInfo(0, &gui) || (!display_pointer && gui.hwndActive != target_))
        return {false, false, "none", "target_not_active"};
    if (keyboard && !within_target(gui.hwndFocus, target_, target_pid_))
        return {false, false, "none", "target_has_no_keyboard_focus"};
    if (keyboard && display_scope_) {
        RECT focus{};
        if (!GetWindowRect(gui.hwndFocus, &focus) ||
            !within_display_bounds(target_, focus, display_bounds_, display_scope_))
            return {false, false, "none", "focus_outside_shared_display"};
    }
    if (hit && display_scope_ && !PtInRect(&display_bounds_, *hit))
        return {false, false, "none", "point_outside_shared_display"};
    if (hit && (!within_target(WindowFromPoint(*hit), target_, target_pid_) ||
                (gui.hwndCapture && !within_target(gui.hwndCapture, target_, target_pid_)))) {
        return {false, false, "none", "point_outside_target"};
    }

    if (arbiter_ && arbiter_->is_stopped()) return {false, true, "none", "stopped"};
    if ((!display_pointer && GetForegroundWindow() != target_) || !current_target())
        return {false, false, "none", "target_changed"};
    return {true, false, "none", {}};
}

InputReceipt WindowExecutor::execute_click(int x, int y, const std::string& button, int count, InputMode mode) {
    if (arbiter_ && arbiter_->is_stopped()) return {false, true, "none", "stopped"};
    if (mode == InputMode::DryRun || mode == InputMode::Guide) return {true, false, "dry_run", "simulated click"};
    RECT bounds{};
    if (!current_target() || !GetWindowRect(target_, &bounds)) return {false, false, "none", "stale_target"};
    POINT point{};
    if (!target_point(bounds, x, y, point)) return {false, false, "none", "point_outside_target"};
    count = std::clamp(count, 1, 3);

    if (mode == InputMode::Background || mode == InputMode::Auto) {
        POINT client_pt = point;
        if (!ScreenToClient(target_, &client_pt)) return {false, false, "none", "stale_target"};
        HWND dest = ChildWindowFromPointEx(target_, client_pt, CWP_SKIPINVISIBLE | CWP_SKIPDISABLED);
        if (!dest) dest = target_;
        POINT local = point;
        if (!within_target(dest, target_, target_pid_) || !ScreenToClient(dest, &local))
            return {false, false, "none", "stale_target"};
        const LPARAM lp = MAKELPARAM(local.x, local.y);
        UINT down = WM_LBUTTONDOWN, up = WM_LBUTTONUP;
        WPARAM key = MK_LBUTTON;
        if (button == "right") { down = WM_RBUTTONDOWN; up = WM_RBUTTONUP; key = MK_RBUTTON; }
        else if (button == "middle") { down = WM_MBUTTONDOWN; up = WM_MBUTTONUP; key = MK_MBUTTON; }

        for (int i = 0; i < count; ++i) {
            if (arbiter_ && arbiter_->is_stopped()) return {false, true, "post_message", "click interrupted"};
            if (!within_target(dest, target_, target_pid_) || !PostMessageW(dest, WM_MOUSEMOVE, 0, lp) ||
                !PostMessageW(dest, down, key, lp) || !PostMessageW(dest, up, 0, lp)) {
                return {false, false, "post_message", "post_message_failed"};
            }
        }
        if (on_pointer_feedback) on_pointer_feedback(static_cast<float>(point.x), static_cast<float>(point.y), true);
        return {true, false, "post_message", "bg click posted"};
    }

    std::string reason;
    if (!prepare_drive(true, reason)) return {false, false, "none", reason};
    INPUT in[3]{};
    in[0] = mouse_move(point);
    in[1].type = in[2].type = INPUT_MOUSE;
    in[1].mi.dwFlags = button == "right" ? MOUSEEVENTF_RIGHTDOWN
                      : button == "middle" ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_LEFTDOWN;
    in[2].mi.dwFlags = button == "right" ? MOUSEEVENTF_RIGHTUP
                      : button == "middle" ? MOUSEEVENTF_MIDDLEUP : MOUSEEVENTF_LEFTUP;
    in[1].mi.dwExtraInfo = in[2].mi.dwExtraInfo = InputArbiter::kInjectedSignature;
    for (int i = 0; i < count; ++i) {
        const auto ready = check_drive(false, &point);
        if (!ready.ok) return ready;
        const UINT sent = SendInput(static_cast<UINT>(std::size(in)), in, sizeof(INPUT));
        if (sent != std::size(in)) {
            if (sent == 2) SendInput(1, &in[2], sizeof(INPUT));
            return send_failed(sent);
        }
    }
    if (on_pointer_feedback) on_pointer_feedback(static_cast<float>(point.x), static_cast<float>(point.y), true);
    return {true, false, "send_input", "drive click sent"};
}

InputReceipt WindowExecutor::execute_move(int x, int y, InputMode mode) {
    if (arbiter_ && arbiter_->is_stopped()) return {false, true, "none", "stopped"};
    if (mode == InputMode::DryRun || mode == InputMode::Guide) return {true, false, "dry_run", "simulated move"};
    RECT bounds{};
    if (!current_target() || !GetWindowRect(target_, &bounds)) return {false, false, "none", "stale_target"};
    POINT point{};
    if (!target_point(bounds, x, y, point)) return {false, false, "none", "point_outside_target"};
    const bool background = mode == InputMode::Background || mode == InputMode::Auto;
    if (background) {
        POINT local = point;
        if (!ScreenToClient(target_, &local) || !current_target() ||
            !PostMessageW(target_, WM_MOUSEMOVE, 0, MAKELPARAM(local.x, local.y))) {
            return {false, false, "post_message", "post_message_failed"};
        }
    } else {
        std::string reason;
        if (!prepare_drive(false, reason)) return {false, false, "none", reason};
        INPUT input = mouse_move(point);
        const auto ready = check_drive(false, &point);
        if (!ready.ok) return ready;
        if (const UINT sent = SendInput(1, &input, sizeof(INPUT)); sent != 1) return send_failed(sent);
    }
    if (on_pointer_feedback) on_pointer_feedback(static_cast<float>(point.x), static_cast<float>(point.y), false);
    return {true, false, background ? "post_message" : "send_input", background ? "bg move" : "drive move"};
}

InputReceipt WindowExecutor::execute_drag(int x1, int y1, int x2, int y2, InputMode mode, int drag_hz) {
    if (arbiter_ && arbiter_->is_stopped()) return {false, true, "none", "stopped"};
    if (mode == InputMode::DryRun || mode == InputMode::Guide) return {true, false, "dry_run", "simulated drag"};
    RECT bounds{};
    if (!current_target() || !GetWindowRect(target_, &bounds)) return {false, false, "none", "stale_target"};
    POINT start{}, end{};
    if (!target_point(bounds, x1, y1, start) || !target_point(bounds, x2, y2, end))
        return {false, false, "none", "point_outside_target"};
    if (mode == InputMode::Drive) {
        std::string reason;
        if (!prepare_drive(true, reason)) return {false, false, "none", reason};
        const auto ready = check_drive(false, &start);
        if (!ready.ok) return ready;

        INPUT down[2]{};
        down[0] = mouse_move(start);
        down[1].type = INPUT_MOUSE;
        down[1].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
        down[1].mi.dwExtraInfo = InputArbiter::kInjectedSignature;
        if (const UINT sent = SendInput(2, down, sizeof(INPUT)); sent != 2) return send_failed(sent);

        InputReceipt result{true, false, "send_input", "drive drag"};
        const int steps = std::clamp(drag_hz / 6, 4, 24);
        for (int i = 1; i <= steps; ++i) {
            const POINT next{
                start.x + static_cast<LONG>((static_cast<int64_t>(end.x) - start.x) * i / steps),
                start.y + static_cast<LONG>((static_cast<int64_t>(end.y) - start.y) * i / steps)
            };
            result = check_drive(false, &next);
            RECT observed{};
            if (!result.ok) break;
            if (!GetWindowRect(target_, &observed) || !EqualRect(&bounds, &observed)) {
                result = {false, false, "send_input", "stale_target: drag window moved"};
                break;
            }
            auto move = mouse_move(next);
            if (SendInput(1, &move, sizeof(INPUT)) != 1) {
                result = {false, false, "send_input", "drag move could not be sent"};
                break;
            }
            if (on_pointer_feedback) on_pointer_feedback(static_cast<float>(next.x), static_cast<float>(next.y), true);
            Sleep(static_cast<DWORD>(std::max(1, 1000 / std::clamp(drag_hz, 24, 240))));
        }
        INPUT up{};
        up.type = INPUT_MOUSE;
        up.mi.dwFlags = MOUSEEVENTF_LEFTUP;
        up.mi.dwExtraInfo = InputArbiter::kInjectedSignature;
        if (SendInput(1, &up, sizeof(INPUT)) != 1) return {false, result.interrupted, "send_input", "drag release failed"};
        if (result.ok) return {true, false, "send_input", "drive drag"};
        return result;
    }
    if (!ScreenToClient(target_, &start) || !current_target() ||
        !PostMessageW(target_, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(start.x, start.y))) {
        return {false, false, "post_message", "post_message_failed"};
    }

    const int steps = std::clamp(drag_hz / 6, 4, 24);
    POINT last = start;
    InputReceipt result{true, false, "post_message", "bg drag"};
    for (int i = 1; i <= steps; ++i) {
        if (arbiter_ && arbiter_->is_stopped()) {
            result = {false, true, "post_message", "drag interrupted"};
            break;
        }
        POINT pt{bounds.left + x1 + static_cast<LONG>(static_cast<int64_t>(x2 - x1) * i / steps),
                 bounds.top + y1 + static_cast<LONG>(static_cast<int64_t>(y2 - y1) * i / steps)};
        const POINT screen = pt;
        if (!current_target() || !ScreenToClient(target_, &pt) ||
            !PostMessageW(target_, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(pt.x, pt.y))) {
            result = {false, false, "post_message", "post_message_failed"};
            break;
        }
        last = pt;
        if (on_pointer_feedback) on_pointer_feedback(static_cast<float>(screen.x), static_cast<float>(screen.y), true);
        Sleep(static_cast<DWORD>(std::max(1, 1000 / std::clamp(drag_hz, 24, 240))));
    }
    if (current_target() && !PostMessageW(target_, WM_LBUTTONUP, 0, MAKELPARAM(last.x, last.y)) && result.ok)
        return {false, false, "post_message", "post_message_failed"};
    return result;
}

InputReceipt WindowExecutor::execute_scroll(int x, int y, int dx, int dy, InputMode mode) {
    if (arbiter_ && arbiter_->is_stopped()) return {false, true, "none", "stopped"};
    if (mode == InputMode::DryRun || mode == InputMode::Guide) return {true, false, "dry_run", "simulated scroll"};
    RECT bounds{};
    if (!current_target() || !GetWindowRect(target_, &bounds)) return {false, false, "none", "stale_target"};
    POINT point{};
    if (!target_point(bounds, x, y, point)) return {false, false, "none", "point_outside_target"};
    if (mode == InputMode::Drive) {
        const auto ready = check_drive(false, &point);
        if (!ready.ok) return ready;
    }
    const auto delta = [](int64_t value) { return std::clamp<int64_t>(value * WHEEL_DELTA, -32768, 32767); };
    const LPARAM pos = MAKELPARAM(point.x, point.y);
    if ((dy && !PostMessageW(target_, WM_MOUSEWHEEL, MAKEWPARAM(0, delta(dy)), pos)) ||
        (dx && !PostMessageW(target_, WM_MOUSEHWHEEL, MAKEWPARAM(0, delta(-static_cast<int64_t>(dx))), pos))) {
        return {false, false, "post_message", "post_message_failed"};
    }
    if (on_pointer_feedback) on_pointer_feedback(static_cast<float>(point.x), static_cast<float>(point.y), false);
    return {true, false, "post_message", "scroll posted"};
}

InputReceipt WindowExecutor::execute_type(const std::string& utf8, InputMode mode) {
    if (arbiter_ && arbiter_->is_stopped()) return {false, true, "none", "stopped"};
    if (mode == InputMode::DryRun || mode == InputMode::Guide) return {true, false, "dry_run", "simulated type"};
    if (!current_target()) return {false, false, "none", "stale_target"};
    const auto text = utf8_to_wide(utf8);
    if (mode == InputMode::Background || mode == InputMode::Auto) {
        for (wchar_t ch : text) {
            if (arbiter_ && arbiter_->is_stopped()) return {false, true, "post_message", "type interrupted"};
            if (!current_target() || !PostMessageW(target_, WM_CHAR, static_cast<WPARAM>(ch), 1))
                return {false, false, "post_message", "post_message_failed"};
        }
        return {true, false, "post_message", "bg type posted"};
    }

    std::string reason;
    if (!prepare_drive(true, reason)) return {false, false, "none", reason};
    for (size_t i = 0; i < text.size();) {
        INPUT inputs[4]{};
        UINT count = 0;
        const auto append = [&](wchar_t ch) {
            auto& down = inputs[count++];
            auto& up = inputs[count++];
            down.type = up.type = INPUT_KEYBOARD;
            down.ki.wScan = up.ki.wScan = ch;
            down.ki.dwFlags = KEYEVENTF_UNICODE;
            up.ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
            down.ki.dwExtraInfo = up.ki.dwExtraInfo = InputArbiter::kInjectedSignature;
        };
        const wchar_t ch = text[i++];
        append(ch);
        if (ch >= 0xD800 && ch <= 0xDBFF && i < text.size()) append(text[i++]);

        const auto ready = check_drive(true);
        if (!ready.ok) return ready;
        const UINT sent = SendInput(count, inputs, sizeof(INPUT));
        if (sent != count) {
            if (sent % 2) SendInput(1, &inputs[sent], sizeof(INPUT));
            return send_failed(sent);
        }
    }
    return {true, false, "send_input", "drive type sent"};
}

bool WindowExecutor::release_keys(HeldKeys& held) {
    if (held.mode != InputMode::Drive) {
        if (window_pid(held.target) != held.pid) {
            held.keys.clear();
            return true;
        }
        for (size_t i = held.keys.size(); i > 0; --i) {
            if (window_pid(held.target) != held.pid) {
                held.keys.clear();
                return true;
            }
            if (PostMessageW(held.target, WM_KEYUP, held.keys[i - 1], 0xC0000001u))
                held.keys.erase(held.keys.begin() + (i - 1));
        }
        return held.keys.empty();
    }

    // Restore physical key state with key-up events only, even after focus or consent changes.
    std::vector<INPUT> up;
    up.reserve(held.keys.size());
    for (auto it = held.keys.rbegin(); it != held.keys.rend(); ++it) up.push_back(key_input(*it, true));
    if (!up.empty()) {
        const UINT sent = SendInput(static_cast<UINT>(up.size()), up.data(), sizeof(INPUT));
        held.keys.resize(held.keys.size() - sent);
    }
    return held.keys.empty();
}

InputReceipt WindowExecutor::execute_key(const std::string& combo, InputMode mode, bool hold, bool release) {
    if (mode == InputMode::DryRun || mode == InputMode::Guide) {
        if (arbiter_ && arbiter_->is_stopped() && !release) return {false, true, "none", "stopped"};
        return {true, false, "dry_run", "simulated key"};
    }
    if (hold && release) return {false, false, "none", "invalid_key_operation"};
    if (!release && arbiter_ && arbiter_->is_stopped()) return {false, true, "none", "stopped"};
    std::string reason;
    if (mode == InputMode::Drive && !release && !prepare_drive(true, reason)) return {false, false, "none", reason};

    std::lock_guard lock(keys_mutex_);
    const auto normalized = lower_ascii(combo);
    auto existing = std::find_if(held_.begin(), held_.end(),
                                 [&](const HeldKeys& keys) { return lower_ascii(keys.combo) == normalized; });
    if (release) {
        if (existing == held_.end()) return {true, false, "none", "key_not_held"};
        const char* via = existing->mode == InputMode::Drive ? "send_input" : "post_message";
        if (!release_keys(*existing)) return {false, false, via, "key_release_failed"};
        held_.erase(existing);
        return {true, false, via, "key released"};
    }
    if (arbiter_ && arbiter_->is_stopped()) return {false, true, "none", "stopped"};
    if (!current_target()) return {false, false, "none", "stale_target"};
    if (hold && existing != held_.end()) return {true, false, "none", "key_already_held"};

    const auto keys = parse_combo(combo);
    if (keys.empty()) return {false, false, "none", "unknown key"};
    if (display_scope_) {
        const auto using_key = [&](WORD vk) {
            if ((GetAsyncKeyState(vk) & 0x8000) != 0 ||
                std::find(keys.begin(), keys.end(), vk) != keys.end()) return true;
            return std::any_of(held_.begin(), held_.end(), [&](const HeldKeys& held) {
                return std::find(held.keys.begin(), held.keys.end(), vk) != held.keys.end();
            });
        };
        const bool alt = using_key(VK_MENU) || using_key(VK_LMENU) || using_key(VK_RMENU);
        const bool control = using_key(VK_CONTROL) || using_key(VK_LCONTROL) || using_key(VK_RCONTROL);
        if (using_key(VK_LWIN) || using_key(VK_RWIN) ||
            (alt && (using_key(VK_TAB) || using_key(VK_ESCAPE))) ||
            (control && (using_key(VK_ESCAPE) || (alt && using_key(VK_DELETE))))) {
            return {false, false, "none", "shortcut escapes the shared display"};
        }
    }
    HeldKeys pressed{combo, mode, target_, target_pid_, {}};
    pressed.keys.reserve(keys.size());
    if (mode == InputMode::Drive) {
        std::vector<INPUT> inputs;
        inputs.reserve(hold ? keys.size() : keys.size() * 2);
        for (WORD vk : keys) inputs.push_back(key_input(vk, false));
        if (!hold) {
            for (auto it = keys.rbegin(); it != keys.rend(); ++it) inputs.push_back(key_input(*it, true));
        }

        const auto ready = check_drive(true);
        if (!ready.ok) return ready;
        const UINT sent = SendInput(static_cast<UINT>(inputs.size()), inputs.data(), sizeof(INPUT));
        if (sent != inputs.size()) {
            const size_t pressed_count = std::min<size_t>(sent, keys.size());
            const size_t released_count = sent - pressed_count;
            pressed.keys.assign(keys.begin(), keys.begin() + (pressed_count - released_count));
            if (!release_keys(pressed)) held_.push_back(std::move(pressed));
            return send_failed(sent);
        }
        if (hold) {
            pressed.keys = keys;
            held_.push_back(std::move(pressed));
        }
        return {true, false, "send_input", "drive key sent"};
    }

    for (WORD vk : keys) {
        const bool stopped = arbiter_ && arbiter_->is_stopped();
        if (stopped || !current_target() || !PostMessageW(target_, WM_KEYDOWN, vk, 1)) {
            if (!release_keys(pressed)) held_.push_back(std::move(pressed));
            return {false, stopped, "post_message", stopped ? "stopped" : "post_message_failed"};
        }
        pressed.keys.push_back(vk);
    }
    if (hold) {
        held_.push_back(std::move(pressed));
    } else if (!release_keys(pressed)) {
        held_.push_back(std::move(pressed));
        return {false, false, "post_message", "key_release_failed"};
    }
    return {true, false, "post_message", "bg key posted"};
}

void WindowExecutor::release_all_held() {
    std::lock_guard lock(keys_mutex_);
    std::erase_if(held_, [](HeldKeys& held) { return release_keys(held); });
}

std::vector<std::string> WindowExecutor::held_keys() const {
    std::lock_guard lock(keys_mutex_);
    std::vector<std::string> result;
    result.reserve(held_.size());
    for (const auto& hold : held_) result.push_back(hold.combo);
    return result;
}

}  // namespace wpin::client

#endif
