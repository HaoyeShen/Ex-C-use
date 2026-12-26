#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>

namespace wpin::client {

enum class InputMode { DryRun, Auto, Background, Drive, Guide };

struct InputReceipt {
    bool ok = false;
    bool interrupted = false;
    std::string via;    // "none" | "uia" | "post_message" | "send_input" | "dry_run"
    std::string detail;
};

/// Tracks global emergency stop (double-Esc within 450ms) and physical human takeover.
/// Injected events tagged with our magic dwExtraInfo are ignored so the agent never stops itself.
class InputArbiter {
public:
    // Keep within 32 bits: Win10/RDP low-level mouse hooks truncate dwExtraInfo to DWORD.
    static constexpr ULONG_PTR kInjectedSignature = 0x57504543UL; // "WPEC"

    InputArbiter();
    ~InputArbiter();
    InputArbiter(const InputArbiter&) = delete;
    InputArbiter& operator=(const InputArbiter&) = delete;

    void start(std::function<void(const char* reason)> on_stop);
    void stop();

    void arm_takeover_detection(bool armed);
    /// Inhibits new input immediately without invoking the stop callback.
    void request_stop() noexcept { stopped_.store(true); }
    bool is_stopped() const { return stopped_.load(); }
    void reset_stop();
    std::string stop_reason() const;

    /// Checks UIPI integrity compatibility between current process and target HWND.
    static bool can_send_input_to(HWND target, std::string& reason_out);
    /// Display-scope variant that also allows desktop/taskbar/tool windows (Progman,
    /// WorkerW, Shell_TrayWnd) while preserving visibility, cloak, self, and UIPI checks.
    static bool can_send_display_input_to(HWND target, std::string& reason_out);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::atomic_bool stopped_{false};
};

/// Executes single-window background (`PostMessage` / UIA) or foreground (`SendInput`) input.
class WindowExecutor {
public:
    void set_target(HWND hwnd, DWORD expected_pid = 0);
    void set_arbiter(InputArbiter* arbiter);
    void set_display_scope(HMONITOR monitor, const RECT& bounds = {},
                           std::function<bool()> authorized_desktop = {});

    InputReceipt execute_click(int x, int y, const std::string& button, int count, InputMode mode);
    InputReceipt execute_move(int x, int y, InputMode mode);
    InputReceipt execute_drag(int x1, int y1, int x2, int y2, InputMode mode, int drag_hz = 60);
    InputReceipt execute_scroll(int x, int y, int dx, int dy, InputMode mode);
    InputReceipt execute_type(const std::string& utf8, InputMode mode);
    InputReceipt execute_key(const std::string& combo, InputMode mode, bool hold = false, bool release = false);
    void release_all_held();
    std::vector<std::string> held_keys() const;

    /// Optional callback notifying the virtual pointer overlay of cursor movement / clicks.
    std::function<void(float screen_x, float screen_y, bool clicking)> on_pointer_feedback;

private:
    struct HeldKeys {
        std::string combo;
        InputMode mode;
        HWND target;
        DWORD pid;
        std::vector<WORD> keys;
    };

    bool current_target() const;
    bool prepare_drive(bool activate, std::string& reason) const;
    InputReceipt check_drive(bool keyboard, const POINT* hit = nullptr) const;
    static bool release_keys(HeldKeys& held);

    HWND target_ = nullptr;
    DWORD target_pid_ = 0;
    HMONITOR display_scope_ = nullptr;
    RECT display_bounds_{};
    std::function<bool()> authorized_desktop_;
    InputArbiter* arbiter_ = nullptr;
    mutable std::mutex keys_mutex_;
    std::vector<HeldKeys> held_;
};

}  // namespace wpin::client

#endif
