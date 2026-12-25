#pragma once

#ifdef _WIN32

#include "wpin_capture.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace wpin::client {

// Asynchronous local H.264 and WebRTC bridge. Start and submit do not wait for
// codecs or transport. Stop invalidates pending data before joining the worker.
class VisualMedia {
public:
    explicit VisualMedia(std::function<void()> notify_control = {}, std::function<void()> notify_frame = {});
    ~VisualMedia();
    VisualMedia(const VisualMedia&) = delete;
    VisualMedia& operator=(const VisualMedia&) = delete;

    void start(std::string epoch);
    void stop();
    bool ready() const;
    std::string take_error();
    void submit(CapturedFrame frame);
    std::optional<CapturedFrame> poll_frame();

    bool send_from_sender(std::string message);
    bool send_from_receiver(std::string message);
    std::optional<std::string> poll_at_sender();
    std::optional<std::string> poll_at_receiver();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace wpin::client

#endif
