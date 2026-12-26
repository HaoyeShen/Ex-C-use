#pragma once

#include "wpin_capture.hpp"
#include "wpin_input.hpp"
#include "wpin_uia.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>

namespace wpin::client {

struct SessionConfig {
    int port = 0;                     // 0 = ephemeral
    std::string owner_token;          // >= 32 bytes random hex
    std::string mode = "background";  // dry-run | auto | background | drive | guide
    std::string provider;             // optional default provider spec
    int max_edge = 1280;              // 0=native, 1280=720p, 1920=1080p, 3840=4K
    float jpeg_quality = 0.72f;
    bool confirmations = true;
    int max_refusals = 3;
    bool drive_allowed = true;
    bool low_latency_window = false;  // Single-window sharing only, read at start.
};

struct LiveOptions {
    std::string provider;
    std::wstring microphone;
    bool speak = true;
};

struct SessionSnapshot {
    bool connected = false;
    bool paused = false;
    bool privacy_held = false;
    std::string hold_reason;
    std::string status;
    std::string target_app;
    uint32_t last_seq = 0;
    int width = 0, height = 0;
    double last_capture_ms = 0.0;
    double last_action_ms = 0.0;
    std::string capture_backend;
    bool live_allowed = false;
    bool live_connecting = false;
    bool live_active = false;
    std::string live_note;
    std::string live_transcript;
    uint64_t live_reply_audio_frames = 0;
    bool visual_enabled = false;
    bool visual_ready = false;
    std::string visual_note;
    uint64_t visual_verified_frames = 0;
    std::vector<uint8_t> last_preview_bgra;
    bool low_latency_window = false;
};

/// Manages the local Wingpin `ecu-hub` child process and authenticated WebSocket
/// session binding a single authorized HWND, SingleWindowCapturer, UIA inspector,
/// WindowExecutor, and InputArbiter.
class ClientSession {
public:
    ClientSession();
    ~ClientSession();
    ClientSession(const ClientSession&) = delete;
    ClientSession& operator=(const ClientSession&) = delete;

    bool start(HWND target, const SessionConfig& cfg, std::string& error_out);
    bool start_display(HMONITOR monitor, const SessionConfig& cfg, std::string& error_out);
    void stop();
    bool is_connected() const;

    void set_mode(const std::string& mode);
    void set_quality(int max_edge, float jpeg_quality);
    void set_decorative_pointer_overlay(HWND hwnd);
    void set_decorative_overlays(const std::vector<HWND>& hwnds);
    void set_confirmations(bool enabled);
    void set_max_refusals(int n);
    bool send_task(const std::string& text, const std::string& provider_override = "");
    bool send_reply(const std::string& reply_to, const std::string& text);
    bool start_live(const LiveOptions& options, std::string& error);
    void stop_live();
    bool set_realtime_visual(bool enabled, std::string& error);
    bool start_visual_task(std::string text, std::string provider, std::string& error);
    bool visual_step_for_test(const std::string& line, std::string& error);
    static bool realtime_visual_available();
    void approve_confirm(const std::string& confirm_id, bool allow);
    void emergency_stop(const char* reason = "user_stop");

    SessionSnapshot snapshot(bool include_preview = true) const;
    int hub_port() const;

    std::function<void(float screen_x, float screen_y, bool clicking)> on_pointer;
    std::function<void(const std::string& confirm_id, const std::string& summary)> on_confirm_request;
    std::function<void(const std::string& task_id, const std::string& state, const std::string& text)> on_task_update;
    std::function<void(const std::string& question_id, const std::string& question)> on_model_question;
    std::function<void(const char* reason)> on_emergency_stop;
    std::function<void(const std::string&)> on_error;

private:
    bool start_scope(HWND target, HMONITOR monitor, const SessionConfig& cfg, std::string& error_out);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace wpin::client

#endif
