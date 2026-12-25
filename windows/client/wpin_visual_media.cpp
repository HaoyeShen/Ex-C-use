#include "wpin_visual_media.hpp"

#ifdef _WIN32

#include "wpin_h264.hpp"
#include "wpin_rtc.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <exception>
#include <mutex>
#include <thread>
#include <utility>

namespace wpin::client {
namespace {

using Clock = std::chrono::steady_clock;
constexpr auto kStartupTimeout = std::chrono::seconds(2);
constexpr auto kPollInterval = std::chrono::milliseconds(3);
constexpr auto kMetadataAge = std::chrono::seconds(1);
constexpr size_t kInFlightLimit = 8;
constexpr int kMarkerHeight = 16;
constexpr int kMarkerBits = 64;
constexpr int kMinMarkerWidth = 4 * kMarkerBits;
constexpr int kMaxDimension = 4096;
constexpr size_t kMaxPixels = 4096 * 2304;
constexpr auto kColorBytes = size_t{4};

struct Canvas {
    int width;
    int height;
    int marker_y;
};

int even(int size) { return (size + 1) & ~1; }

Canvas canvas_for(const CapturedFrame& frame) {
    const int top = even(frame.height);
    return {std::max(kMinMarkerWidth, even(frame.width)), top + kMarkerHeight, top};
}

bool acceptable_frame(const CapturedFrame& frame) {
    if (frame.privacy_held || !std::isfinite(frame.captured_s) || frame.captured_s < 0 ||
        frame.captured_s > 100'000'000'000.0 ||
        frame.width < 16 || frame.height < 16 || frame.width > kMaxDimension ||
        frame.height > kMaxDimension - kMarkerHeight || frame.password_masks.size() > 4096 ||
        (frame.password_masked && frame.password_masks.empty())) return false;
    const auto canvas = canvas_for(frame);
    if (static_cast<size_t>(canvas.width) * canvas.height > kMaxPixels ||
        frame.bgra.size() != static_cast<size_t>(frame.width) * frame.height * kColorBytes) return false;
    return std::all_of(frame.password_masks.begin(), frame.password_masks.end(), [](const MaskRect& mask) {
        return mask.w > 0 && mask.h > 0;
    });
}

uint32_t rtp_stamp(int64_t timestamp_us) {
    // 90 kHz wraps naturally at the width of the RTP timestamp field.
    return static_cast<uint32_t>((timestamp_us / 100) * 9 + (timestamp_us % 100) * 9 / 100);
}

uint32_t marker_check(std::string_view epoch, int64_t timestamp_us, const CapturedFrame& frame) {
    // This is only a decoded-pixel consistency check. Identity and metadata
    // are supplied by the local epoch and the trusted in-flight record.
    uint32_t hash = 2166136261u;
    const auto byte = [&hash](uint8_t value) { hash = (hash ^ value) * 16777619u; };
    for (char ch : epoch) byte(static_cast<uint8_t>(ch));
    for (uint64_t value : {static_cast<uint64_t>(timestamp_us), static_cast<uint64_t>(frame.seq),
                           static_cast<uint64_t>(frame.width), static_cast<uint64_t>(frame.height)}) {
        for (unsigned bits = 0; bits < 64; bits += 8) byte(static_cast<uint8_t>(value >> bits));
    }
    return hash;
}

void black_masks(CapturedFrame& frame) {
    for (const auto& mask : frame.password_masks) {
        const int x0 = std::clamp(mask.x, 0, frame.width);
        const int y0 = std::clamp(mask.y, 0, frame.height);
        const int x1 = static_cast<int>(std::clamp<int64_t>(static_cast<int64_t>(mask.x) + mask.w, 0, frame.width));
        const int y1 = static_cast<int>(std::clamp<int64_t>(static_cast<int64_t>(mask.y) + mask.h, 0, frame.height));
        for (int y = y0; y < y1; ++y) {
            auto* row = frame.bgra.data() + (static_cast<size_t>(y) * frame.width + x0) * kColorBytes;
            for (int x = x0; x < x1; ++x, row += kColorBytes) {
                row[0] = row[1] = row[2] = 0;
                row[3] = 255;
            }
        }
    }
}

std::vector<uint8_t> make_canvas(const CapturedFrame& frame, Canvas canvas, uint64_t marker) {
    const size_t pitch = static_cast<size_t>(canvas.width) * kColorBytes;
    const size_t content_pitch = static_cast<size_t>(frame.width) * kColorBytes;
    std::vector<uint8_t> pixels(pitch * canvas.height, 0);
    for (int y = 0; y < frame.height; ++y) {
        std::memcpy(pixels.data() + y * pitch, frame.bgra.data() + y * content_pitch, content_pitch);
    }
    for (int bit = 0; bit < kMarkerBits; ++bit) {
        const uint8_t v = (marker >> (kMarkerBits - 1 - bit)) & 1 ? 255 : 0;
        const int left = bit * canvas.width / kMarkerBits;
        const int right = (bit + 1) * canvas.width / kMarkerBits;
        for (int y = canvas.marker_y; y < canvas.height; ++y) {
            auto* pixel = pixels.data() + y * pitch + static_cast<size_t>(left) * kColorBytes;
            for (int x = left; x < right; ++x, pixel += kColorBytes) {
                pixel[0] = pixel[1] = pixel[2] = v;
                pixel[3] = 255;
            }
        }
    }
    return pixels;
}

bool restore_pixels(const H264DecodedFrame& decoded, CapturedFrame& frame, Canvas canvas, uint64_t expected) {
    const size_t pitch = static_cast<size_t>(canvas.width) * kColorBytes;
    if (decoded.width != canvas.width || decoded.height != canvas.height ||
        decoded.bgra.size() != pitch * canvas.height) return false;
    uint64_t marker = 0;
    for (int bit = 0; bit < kMarkerBits; ++bit) {
        const int left = bit * canvas.width / kMarkerBits;
        const int right = (bit + 1) * canvas.width / kMarkerBits;
        const int x = (left + right) / 2;
        int sum = 0;
        for (int y = canvas.marker_y + 4; y < canvas.marker_y + 12; ++y) {
            const auto* p = decoded.bgra.data() + y * pitch + static_cast<size_t>(x) * kColorBytes;
            sum += p[0] + p[1] + p[2];
        }
        const int average = sum / 24;
        if (average > 64 && average < 192) return false;
        marker = (marker << 1) | static_cast<uint64_t>(average >= 192);
    }
    if (marker != expected) return false;

    const size_t content_pitch = static_cast<size_t>(frame.width) * kColorBytes;
    frame.bgra.resize(content_pitch * frame.height);
    for (int y = 0; y < frame.height; ++y) {
        std::memcpy(frame.bgra.data() + y * content_pitch, decoded.bgra.data() + y * pitch, content_pitch);
    }
    black_masks(frame);
    return true;
}

struct TrackedFrame {
    CapturedFrame frame;
    int64_t time_us;
    uint64_t marker;
    Clock::time_point deadline;
    bool sent = false;
    bool received = false;
};

class Stream {
public:
    explicit Stream(std::string_view epoch) : epoch_(epoch) {}

    void reset() {
        encoder_.reset();
        decoder_.reset();
        tracked_.clear();
        width_ = height_ = 0;
        last_qpc_ = -1;
    }

    bool resize_needed(const CapturedFrame& frame) const {
        return width_ != frame.width || height_ != frame.height;
    }

    template<class Send>
    bool submit(CapturedFrame frame, RtcLoopback& rtc, Send send, std::string& error) {
        trim();
        const int64_t qpc_us = static_cast<int64_t>(std::llround(frame.captured_s * 1'000'000.0));
        if (qpc_us <= last_qpc_) return true;
        const Canvas canvas = canvas_for(frame);
        if (resize_needed(frame)) {
            reset();
            width_ = frame.width;
            height_ = frame.height;
            const int bitrate = std::clamp(canvas.width * canvas.height * 4, 500'000, 12'000'000);
            if (!encoder_.open(canvas.width, canvas.height, 30, bitrate, error) ||
                !decoder_.open(canvas.width, canvas.height, error)) return false;
        }
        if (tracked_.size() >= kInFlightLimit) return true;

        const uint64_t marker = (static_cast<uint64_t>(frame.seq) << 32) | marker_check(epoch_, qpc_us, frame);
        // The source capture is already masked. Apply the attached masks again
        // before entering the codec, then repeat after the lossy reconstruction.
        black_masks(frame);
        auto pixels = make_canvas(frame, canvas, marker);
        std::vector<uint8_t>().swap(frame.bgra);
        std::vector<uint8_t>().swap(frame.jpeg);
        const bool first = last_qpc_ < 0;
        last_qpc_ = qpc_us;
        tracked_.push_back({std::move(frame), qpc_us, marker, Clock::now() + kMetadataAge});
        std::vector<H264AccessUnit> packets;
        if (!encoder_.encode(pixels, qpc_us, first, packets, error)) return false;

        for (const auto& packet : packets) {
            const auto meta = find_qpc(packet.timestamp_us);
            if (meta == tracked_.end()) continue;
            const auto sent = send(packet, rtp_stamp(meta->time_us));
            if (!sent) return true; // A privacy hold or epoch change cancelled this input.
            if (!*sent) {
                error = rtc.failure();
                if (error.empty()) error = "WebRTC could not send the encoded window frame";
                return false;
            }
            meta->sent = true;
        }
        return true;
    }

    bool receive(RtcLoopback& rtc, std::optional<CapturedFrame>& latest, std::string& error) {
        trim();
        for (size_t i = 0; i < kInFlightLimit * 2; ++i) {
            auto packet = rtc.receive_h264();
            if (!packet) break;
            auto meta = std::find_if(tracked_.begin(), tracked_.end(), [&](const TrackedFrame& tracked) {
                return tracked.sent && !tracked.received && rtp_stamp(tracked.time_us) == packet->timestamp_90k;
            });
            if (meta == tracked_.end()) continue;
            meta->received = true;

            std::vector<H264DecodedFrame> decoded;
            if (!decoder_.decode(packet->annex_b, meta->time_us, decoded, error)) return false;
            for (const auto& image : decoded) {
                const auto original = find_qpc(image.timestamp_us);
                if (original == tracked_.end() || !original->received) continue;
                auto frame = std::move(original->frame);
                const auto marker = original->marker;
                tracked_.erase(original);
                if (!restore_pixels(image, frame, canvas_for(frame), marker)) {
                    error = "Decoded WebRTC frame did not match the capture stamp";
                    return false;
                }
                latest = std::move(frame);
            }
        }
        return true;
    }

private:
    void trim() {
        const auto now = Clock::now();
        while (!tracked_.empty() && tracked_.front().deadline <= now) tracked_.pop_front();
    }

    std::deque<TrackedFrame>::iterator find_qpc(int64_t timestamp_us) {
        return std::find_if(tracked_.begin(), tracked_.end(), [&](const TrackedFrame& frame) {
            return frame.time_us == timestamp_us;
        });
    }

    std::string_view epoch_;
    H264Encoder encoder_;
    H264Decoder decoder_;
    std::deque<TrackedFrame> tracked_;
    int width_ = 0, height_ = 0;
    int64_t last_qpc_ = -1;
};

}  // namespace

struct VisualMedia::Impl {
    Impl(std::function<void()> control, std::function<void()> frame) :
        notify_control(std::move(control)), notify_frame(std::move(frame)) {}

    std::mutex lifecycle;
    mutable std::mutex state;
    struct Wake {
        std::condition_variable changed;
        std::atomic_bool video_arrived{false};
    };
    std::shared_ptr<Wake> wake = std::make_shared<Wake>();
    std::thread thread;
    uint64_t generation = 0;
    uint64_t privacy_generation = 0;
    bool stopping = false;
    std::string epoch;
    std::string fault;
    std::shared_ptr<RtcLoopback> active_rtc;
    std::optional<CapturedFrame> pending, output;
    const std::function<void()> notify_control;
    const std::function<void()> notify_frame;

    bool current(uint64_t expected) const {
        return !stopping && generation == expected && !epoch.empty();
    }

    void clear_frames() {
        pending.reset();
        output.reset();
        ++privacy_generation;
    }

    void report(uint64_t expected, std::string error) {
        std::lock_guard lock(state);
        if (!current(expected)) return;
        fault = std::move(error);
        epoch.clear();
        active_rtc.reset();
        clear_frames();
    }

    void process(uint64_t expected, const std::string& session_epoch) {
        const auto rtc = std::make_shared<RtcLoopback>(notify_control, [wake = wake] {
            // Keep the media source callback independent of encoder state. The
            // timed wait remains a fallback when arrival races with entering it.
            wake->video_arrived.store(true);
            wake->changed.notify_one();
        });
        std::string error;
        if (!rtc->start(kStartupTimeout, error)) {
            report(expected, error.empty() ? "WebRTC startup failed" : std::move(error));
            return;
        }
        {
            std::lock_guard lock(state);
            if (!current(expected)) return;
            active_rtc = rtc;
        }

        Stream stream(session_epoch);
        uint64_t last_privacy = 0;
        for (;;) {
            std::optional<CapturedFrame> frame;
            uint64_t privacy = 0;
            {
                std::unique_lock lock(state);
                wake->changed.wait_for(lock, kPollInterval, [&] {
                    return !current(expected) || pending || privacy_generation != last_privacy || wake->video_arrived.load();
                });
                if (!current(expected)) break;
                wake->video_arrived.store(false);
                privacy = privacy_generation;
                frame = std::exchange(pending, std::nullopt);
                if (frame && stream.resize_needed(*frame)) output.reset();
            }
            if (privacy != last_privacy || (frame && stream.resize_needed(*frame))) {
                stream.reset();
                last_privacy = privacy;
            }
            if (!rtc->is_open()) {
                error = rtc->failure();
                report(expected, error.empty() ? "WebRTC media channels closed" : std::move(error));
                break;
            }

            const auto send = [&](const H264AccessUnit& packet, uint32_t timestamp) -> std::optional<bool> {
                std::lock_guard lock(state);
                if (!current(expected) || privacy_generation != privacy) return std::nullopt;
                return rtc->send_h264(packet.annex_b, timestamp);
            };
            std::optional<CapturedFrame> received;
            if (!stream.receive(*rtc, received, error)) {
                report(expected, error.empty() ? "WebRTC media processing failed" : std::move(error));
                break;
            }
            if (received) {
                bool published = false;
                {
                    std::lock_guard lock(state);
                    if (current(expected) && privacy_generation == privacy) {
                        output = std::move(received);
                        published = true;
                    }
                }
                if (published && notify_frame) notify_frame();
            }
            if (frame && !stream.submit(std::move(*frame), *rtc, send, error)) {
                report(expected, error.empty() ? "WebRTC media processing failed" : std::move(error));
                break;
            }
        }
        rtc->stop();
    }

    void work() {
        for (;;) {
            uint64_t expected = 0;
            std::string session_epoch;
            {
                std::unique_lock lock(state);
                wake->changed.wait(lock, [&] { return stopping || !epoch.empty(); });
                if (stopping) return;
                expected = generation;
                session_epoch = epoch;
            }
            try {
                process(expected, session_epoch);
            } catch (const std::exception& exception) {
                report(expected, exception.what());
            }
        }
    }

    bool send(RtcEndpoint endpoint, const std::string& message) {
        std::lock_guard lock(state);
        return active_rtc && active_rtc->send_control(endpoint, message);
    }

    std::optional<std::string> poll(RtcEndpoint endpoint) {
        std::lock_guard lock(state);
        return active_rtc ? active_rtc->receive_control(endpoint) : std::nullopt;
    }
};

VisualMedia::VisualMedia(std::function<void()> notify_control, std::function<void()> notify_frame) :
    impl_(std::make_unique<Impl>(std::move(notify_control), std::move(notify_frame))) {}
VisualMedia::~VisualMedia() { stop(); }

void VisualMedia::start(std::string epoch) {
    std::lock_guard lifecycle(impl_->lifecycle);
    {
        std::lock_guard lock(impl_->state);
        if (epoch.empty() || epoch.size() > 256) {
            impl_->fault = "Invalid WebRTC media epoch";
            return;
        }
        if (impl_->epoch == epoch) return;
        impl_->epoch = std::move(epoch);
        ++impl_->generation;
        impl_->fault.clear();
        impl_->active_rtc.reset();
        impl_->clear_frames();
    }
    if (!impl_->thread.joinable()) {
        try {
            impl_->thread = std::thread([state = impl_.get()] { state->work(); });
        } catch (const std::exception& exception) {
            std::lock_guard lock(impl_->state);
            impl_->fault = exception.what();
            impl_->epoch.clear();
            return;
        }
    }
    impl_->wake->changed.notify_one();
}

void VisualMedia::stop() {
    std::lock_guard lifecycle(impl_->lifecycle);
    {
        std::lock_guard lock(impl_->state);
        impl_->stopping = true;
        ++impl_->generation;
        impl_->epoch.clear();
        impl_->active_rtc.reset();
        impl_->clear_frames();
    }
    impl_->wake->changed.notify_one();
    if (impl_->thread.joinable()) impl_->thread.join();
    std::lock_guard lock(impl_->state);
    impl_->stopping = false;
}

bool VisualMedia::ready() const {
    std::lock_guard lock(impl_->state);
    return impl_->active_rtc && impl_->active_rtc->is_open();
}

std::string VisualMedia::take_error() {
    std::lock_guard lock(impl_->state);
    return std::exchange(impl_->fault, {});
}

void VisualMedia::submit(CapturedFrame frame) {
    std::lock_guard lock(impl_->state);
    if (impl_->epoch.empty()) return;
    if (frame.privacy_held) {
        impl_->clear_frames();
    } else if (!acceptable_frame(frame)) {
        impl_->fault = "Captured window geometry or privacy masks cannot be encoded";
        impl_->clear_frames();
    } else {
        impl_->pending = std::move(frame);
    }
    impl_->wake->changed.notify_one();
}

std::optional<CapturedFrame> VisualMedia::poll_frame() {
    std::lock_guard lock(impl_->state);
    return std::exchange(impl_->output, std::nullopt);
}

bool VisualMedia::send_from_sender(std::string message) { return impl_->send(RtcEndpoint::Sender, message); }
bool VisualMedia::send_from_receiver(std::string message) { return impl_->send(RtcEndpoint::Receiver, message); }
std::optional<std::string> VisualMedia::poll_at_sender() { return impl_->poll(RtcEndpoint::Sender); }
std::optional<std::string> VisualMedia::poll_at_receiver() { return impl_->poll(RtcEndpoint::Receiver); }

}  // namespace wpin::client

#endif
