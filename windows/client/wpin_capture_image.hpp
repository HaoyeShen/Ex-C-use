#pragma once

#include "wpin_capture.hpp"

#ifdef _WIN32
#include <algorithm>
#include <chrono>
#include <cstring>

namespace wpin::client::capture_detail {

using Clock = std::chrono::steady_clock;

inline double elapsed_ms(Clock::time_point start, Clock::time_point end = Clock::now()) {
    return std::chrono::duration<double, std::milli>(end - start).count();
}

inline double seconds(Clock::time_point time) {
    return std::chrono::duration<double>(time.time_since_epoch()).count();
}

class ImageHistory {
public:
    void clear() {
        previous_.clear();
        jpeg_.clear();
    }

    void prepare(CapturedFrame& frame, const uint8_t* pixels, bool encode_jpeg, float quality) {
        const auto bytes = static_cast<size_t>(frame.width) * frame.height * 4;
        const bool same_size = width_ == frame.width && height_ == frame.height && previous_.size() == bytes;
        identical_ = encode_jpeg && same_size && !jpeg_.empty() &&
                     std::memcmp(previous_.data(), pixels, bytes) == 0;
        if (identical_) {
            frame.changed = false;
            std::ranges::fill(frame.changed_rect, 0);
        } else {
            frame.changed = compute_changed_rect(same_size ? previous_.data() : nullptr, pixels,
                                                 frame.width, frame.height, frame.changed_rect);
        }
        if (!encode_jpeg) {
            jpeg_.clear();
            return;
        }
        frame.timing.jpeg_reused = identical_ && quality == quality_;
        if (!frame.timing.jpeg_reused) {
            const auto started = Clock::now();
            jpeg_ = encode_bgra_jpeg(pixels, frame.width, frame.height, quality);
            frame.timing.jpeg_ms = elapsed_ms(started);
            quality_ = quality;
        }
        frame.jpeg = jpeg_;
    }

    void store(CapturedFrame& frame, std::vector<uint8_t>& pixels, bool keep_bgra) {
        if (!identical_) previous_.swap(pixels);
        finish(frame, keep_bgra);
    }

    void store(CapturedFrame& frame, const uint8_t* pixels, bool keep_bgra) {
        if (!identical_) previous_.assign(pixels, pixels + static_cast<size_t>(frame.width) * frame.height * 4);
        finish(frame, keep_bgra);
    }

private:
    void finish(CapturedFrame& frame, bool keep_bgra) {
        width_ = frame.width;
        height_ = frame.height;
        if (keep_bgra) frame.bgra = previous_;
    }

    std::vector<uint8_t> previous_;
    std::vector<uint8_t> jpeg_;
    int width_ = 0, height_ = 0;
    float quality_ = 0;
    bool identical_ = false;
};

}  // namespace wpin::client::capture_detail
#endif
