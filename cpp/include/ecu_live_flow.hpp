#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace ecu::live {

// Serialized by the controller mutex. Only a ready, authorized session can
// enter here. No JPEG waits in a queue; PCM is bounded by both samples and age.
class MediaFlow {
public:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    using Duration = Clock::duration;
    static constexpr auto max_age = std::chrono::milliseconds(400);
    static constexpr size_t max_bytes = 24'000 * 2 * 400 / 1000;
    static constexpr auto timeout = std::chrono::seconds(8);

    // A normal microphone write can be followed immediately by a picture.
    // Under pressure reserve the connection for audio and sample a future frame.
    bool begin_image(Time now, Duration interval) {
        if (image_ || !pending_.empty() || now < next_image_ ||
            (audio_ && now - *audio_ >= std::chrono::milliseconds(80))) return false;
        image_ = now;
        next_image_ = now + interval;
        return true;
    }

    // True means write the caller's bytes immediately. During a short stall
    // coalesce contiguous 24 kHz PCM before Base64, not multiple JSON messages.
    bool begin_audio(Time now, const uint8_t* pcm, size_t size) {
        if (!audio_ && !image_) {
            audio_ = now;
            return true;
        }
        if (size > max_bytes) { discard(); return false; }
        if (!pending_.empty() && (now - oldest_ >= max_age || size > max_bytes - pending_.size()))
            discard();
        if (pending_.empty()) oldest_ = now;
        pending_.insert(pending_.end(), pcm, pcm + size);
        return false;
    }

    // A completion is valid only for its own connection generation. Never
    // catch up on old speech after a long write or across a privacy barrier.
    std::vector<uint8_t> complete(bool image, Time now, bool can_send) {
        auto& write = image ? image_ : audio_;
        if (!write) return {};
        const auto elapsed = now - *write;
        write.reset();
        if (image && elapsed >= std::chrono::milliseconds(250)) {
            next_image_ = std::max(next_image_, now + std::min(elapsed * 2, Duration(std::chrono::seconds(5))));
        }
        if (!can_send || elapsed >= max_age || now - oldest_ >= max_age) discard();
        if (audio_ || image_ || pending_.empty()) return {};
        std::vector<uint8_t> merged;
        merged.swap(pending_);
        audio_ = now;
        return merged;
    }

    void discard() {
        pending_.clear();
        oldest_ = {};
    }
    size_t buffered() const { return pending_.size(); }
    bool expired(Time now) const {
        const auto due = deadline();
        return due && now >= *due;
    }
    std::optional<Time> deadline() const {
        if (!image_ && !audio_) return std::nullopt;
        auto since = std::min(image_.value_or(Time::max()), audio_.value_or(Time::max()));
        return since + timeout;
    }

private:
    std::optional<Time> image_, audio_;
    Time next_image_{}, oldest_{};
    std::vector<uint8_t> pending_;
};

}  // namespace ecu::live
