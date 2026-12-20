#pragma once

#include "ecu_json.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace ecu::live {

struct LiveCallbacks {
    std::function<void(const std::string& type, const ecu::json::Value& data)> emit;
    std::function<bool(const std::vector<std::string>& lines, std::string& detail_out)> act_lines;
    std::function<void(const std::string& op, const std::string& text, std::string& reply_out)> task_op;
    std::function<bool()> privacy_held;
    std::function<std::string()> latest_jpeg_b64;
};

/// Native C++20/ObjC++ Live collaboration session controller.
/// Supports `fake:*`, `gemini-live:*` (BidiGenerateContent WebSocket),
/// and `openai-realtime:*` / `qwen-realtime:*` WebSockets over NSURLSessionWebSocketTask.
class LiveController {
public:
    explicit LiveController(LiveCallbacks cb);
    ~LiveController();

    LiveController(const LiveController&) = delete;
    LiveController& operator=(const LiveController&) = delete;

    /// Starts or switches a Live session; emits `live.state` asynchronously or synchronously.
    void start(const std::string& provider_spec, bool speak);

    /// Stops any active Live session and emits `live.state` with `on: false`.
    void stop(bool notify = true, const std::string& error_reason = "");

    /// Feeds incoming binary media frame (0x01 JPEG or 0x04 Live PCM16 audio) to an active session.
    void push_media(uint8_t kind, const uint8_t* payload, size_t len);

    bool is_active() const { return active_.load(); }
    std::string active_provider() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    LiveCallbacks cb_;
    std::atomic<bool> active_{false};
    mutable std::mutex mu_;
    std::string provider_;
    bool speak_ = false;
    uint64_t generation_ = 0;

    void handle_remote_text(uint64_t gen, const std::string& json_text);
};

}  // namespace ecu::live
