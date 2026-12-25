#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace wpin::client {

enum class RtcEndpoint { Sender, Receiver };

struct RtcH264Frame {
    std::vector<uint8_t> annex_b;
    uint32_t timestamp_90k = 0;
};

// A WebRTC peer pair confined to IPv4 loopback. Video travels from Sender to
// Receiver. The ordered, reliable DataChannel carries text in both directions.
// The caller supplies one H.264 Annex B access unit per call and owns encoding,
// decoding, privacy policy, and the application-level frame/session protocol.
class RtcLoopback {
public:
    explicit RtcLoopback(std::function<void()> notify_control = {}, std::function<void()> notify_video = {});
    ~RtcLoopback();
    RtcLoopback(const RtcLoopback&) = delete;
    RtcLoopback& operator=(const RtcLoopback&) = delete;

    bool start(std::chrono::milliseconds timeout, std::string& error);
    void stop();
    bool is_open() const;
    std::string failure() const;

    // The 90 kHz RTP timestamp is returned unchanged, including after wrap.
    // The receiver normalizes the Annex B delimiters to four bytes.
    bool send_h264(std::span<const uint8_t> annex_b, uint32_t timestamp_90k);
    std::optional<RtcH264Frame> receive_h264();

    bool send_control(RtcEndpoint sender, std::string_view message);
    std::optional<std::string> receive_control(RtcEndpoint receiver);

private:
    struct Impl;
    std::shared_ptr<Impl> current() const;

    mutable std::mutex lifecycle_;
    const std::function<void()> notify_control_;
    const std::function<void()> notify_video_;
    std::shared_ptr<Impl> impl_;
};

}  // namespace wpin::client
