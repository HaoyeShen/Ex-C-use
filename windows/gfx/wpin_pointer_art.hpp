#pragma once

#include "wpingfx.hpp"

#include <algorithm>
#include <cmath>
#include <deque>

namespace wpin::gfx {

/// Decorative pointer art shared by the desktop overlay and window movie compositor.
/// Coordinates belong to the caller. This class holds no target window or private UI.
class PointerArt {
public:
    static constexpr int viewport_width = 320;
    static constexpr int viewport_height = 220;
    static constexpr float viewport_anchor = 0.45f;

    bool active() const { return active_; }
    bool animated() const { return state_ == PointerState::Clicking || trail_.size() >= 2 || !sparks_.empty(); }
    Point tip() const { return tip_; }

    void clear() {
        active_ = false;
        if (state_ == PointerState::Clicking) state_ = PointerState::Working;
        pulse_ = age_left_ = 0;
        trail_.clear();
        sparks_.clear();
    }

    void set_state(PointerState state) {
        state_ = state;
        if (state_ == PointerState::Stopped) clear();
        else if (state_ == PointerState::Paused) age_left_ = 10.0f;
    }

    void push(Point tip, bool clicking, bool trail, bool sparkles) {
        tip_ = tip;
        active_ = true;
        age_left_ = state_ == PointerState::Paused ? 10.0f : 30.0f;
        if (clicking) {
            state_ = PointerState::Clicking;
            pulse_ = 0.0f;
            if (sparkles) {
                constexpr size_t burst_size = 6, max_sparks = 18 * burst_size;
                if (sparks_.size() + burst_size > max_sparks)
                    sparks_.erase(sparks_.begin(), sparks_.begin() + (sparks_.size() + burst_size - max_sparks));
                for (size_t i = 0; i < burst_size; ++i) {
                    const float angle = static_cast<float>(i) * 1.0472f;
                    sparks_.push_back({tip.x + std::cos(angle) * 14.0f, tip.y + std::sin(angle) * 14.0f,
                                       5.0f, 1.0f, i % 2 == 0 ? Color::hex(0x4FC3FF) : Color::hex(0xC084FC)});
                }
            }
        }
        if (trail) {
            trail_.push_back({tip.x, tip.y, 0.0f, 7.0f});
            if (trail_.size() > 18) trail_.pop_front();
        }
    }

    void advance(float seconds) {
        if (!active_ || seconds <= 0.0f) return;
        age_left_ -= seconds;
        if (age_left_ <= 0.0f) {
            clear();
            return;
        }
        pulse_ += seconds * 2.4f;
        if (state_ == PointerState::Clicking && pulse_ >= 1.0f) {
            state_ = PointerState::Working;
            pulse_ = 0.0f;
        }
        for (auto& sample : trail_) sample.age += seconds * 2.6f;
        while (!trail_.empty() && trail_.front().age >= 1.0f) trail_.pop_front();
        for (auto& sparkle : sparks_) {
            sparkle.alpha -= seconds * 2.2f;
            sparkle.size += seconds * 4.0f;
        }
        std::erase_if(sparks_, [](const Sparkle& sparkle) { return sparkle.alpha <= 0.02f; });
    }

    void append(CommandList& commands, Point origin, bool trail, bool sparkles) const {
        if (!active_) return;
        if (trail && trail_.size() >= 2) {
            std::vector<TrailSample> local;
            local.reserve(trail_.size());
            for (const auto& sample : trail_)
                local.push_back({sample.x - origin.x, sample.y - origin.y, sample.age, sample.width});
            commands.comet_trail(local, Color::hex(0x36D7FF, 0.85f), Color::hex(0xA86BFF, 0.0f));
        }
        if (sparkles && !sparks_.empty()) {
            auto local = sparks_;
            for (auto& sparkle : local) {
                sparkle.x -= origin.x;
                sparkle.y -= origin.y;
            }
            commands.sparkles(local);
        }
        commands.wingpin_pointer(tip_.x - origin.x, tip_.y - origin.y, 1.18f, state_,
                                 Color::hex(0x36D7FF), Color::hex(0x9D5CFF), pulse_);
    }

private:
    bool active_ = false;
    Point tip_{};
    PointerState state_ = PointerState::Idle;
    float pulse_ = 0.0f, age_left_ = 0.0f;
    std::deque<TrailSample> trail_;
    std::vector<Sparkle> sparks_;
};

}  // namespace wpin::gfx
