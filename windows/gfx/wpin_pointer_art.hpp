#pragma once

#include "wpingfx.hpp"

#include <algorithm>
#include <cmath>
#include <deque>
#include <vector>

namespace wpin::gfx {

/// Decorative pointer art shared by the desktop overlay and window movie compositor.
/// Matches macOS Wingpin AzureArt (ClickSparkView Full/Subtle, MotionTrail, Flight, AzurePointer).
/// Coordinates belong to the caller. This class holds no target window or private UI.
class PointerArt {
public:
    static constexpr int viewport_width = 320;
    static constexpr int viewport_height = 220;
    static constexpr float viewport_anchor = 0.45f;
    static constexpr float spark_extent = 116.0f;
    static constexpr float full_spark_duration = 0.46f;
    static constexpr float subtle_spark_duration = 0.32f;
    static constexpr float trail_duration = 0.275f;
    static constexpr float trail_lifetime = 0.327f;
    static constexpr size_t spark_limit = 6;
    static constexpr size_t trail_limit = 48;

    bool active() const { return active_; }
    bool animated() const {
        return flying_ || state_ == PointerState::Clicking || !trail_.empty() || !click_sparks_.empty() ||
               !sparks_.empty();
    }
    Point tip() const { return tip_; }

    void clear() {
        active_ = false;
        flying_ = false;
        if (state_ == PointerState::Clicking) state_ = PointerState::Working;
        pulse_ = age_left_ = 0.0f;
        clock_ = 0.0f;
        trail_.clear();
        click_sparks_.clear();
        sparks_.clear();
    }

    void set_state(PointerState state) {
        state_ = state;
        if (state_ == PointerState::Stopped) clear();
        else if (state_ == PointerState::Paused) age_left_ = 10.0f;
    }

    void set_spark_level(SparkLevel level) {
        spark_level_ = level;
        if (level == SparkLevel::Off) {
            click_sparks_.clear();
            sparks_.clear();
        }
    }

    // Backwards-compatible overload (used by WindowMovieRecorder).
    void push(Point tip, bool clicking, bool trail, bool sparkles) {
        push_impl(tip, clicking, trail, sparkles ? SparkLevel::Full : SparkLevel::Off, false);
    }

    // Live desktop overlay overload with smooth macOS Bezier flight & dual click styles.
    void push_live(Point tip, bool clicking, bool trail, SparkLevel level) {
        push_impl(tip, clicking, trail, level, true);
    }

    void preview_spark(Point center, SparkLevel level, bool simulated = false) {
        if (level == SparkLevel::Off) return;
        if (!active_) {
            tip_ = center;
            active_ = true;
            state_ = PointerState::Working;
        }
        age_left_ = std::max(age_left_, 3.0f);
        spawn_spark(center, level, simulated);
    }

    void advance(float seconds) {
        if (!active_ || seconds <= 0.0f) return;
        seconds = std::min(seconds, 0.10f);
        clock_ += seconds;
        age_left_ -= seconds;
        if (age_left_ <= 0.0f) {
            clear();
            return;
        }

        if (flying_) {
            const float prev_t = flight_elapsed_;
            flight_elapsed_ += seconds;
            const float end_t = std::min(flight_elapsed_, flight_duration_);
            // Sub-sample along the Bezier flight so the AzureTrail ribbon stays silky smooth even under 16-32ms timer jitter.
            const float dt_sub = 1.0f / 120.0f;
            for (float s = prev_t + dt_sub; s < end_t; s += dt_sub) {
                if (trail_on_flight_) record_trail_sample(sample_bezier(s / flight_duration_), clock_ - (end_t - s));
            }
            tip_ = sample_bezier(end_t / flight_duration_);
            if (trail_on_flight_) record_trail_sample(tip_, clock_);
            if (flight_elapsed_ >= flight_duration_) {
                tip_ = flight_end_;
                flying_ = false;
            }
        }

        if (state_ == PointerState::Clicking) {
            pulse_ += seconds * (1.0f / 0.28f);
            if (pulse_ >= 1.0f) {
                state_ = PointerState::Working;
                pulse_ = 0.0f;
            }
        }

        while (trail_.size() > 2 && clock_ - trail_[1].time > trail_duration) {
            trail_.pop_front();
        }
        if (!trail_.empty() && clock_ - trail_.back().time >= trail_lifetime) {
            trail_.clear();
        }

        std::erase_if(click_sparks_, [this](const ClickSparkItem& item) {
            const float max_dur = item.level == SparkLevel::Subtle ? subtle_spark_duration : full_spark_duration;
            return (clock_ - item.start_time) >= max_dur;
        });

        for (auto& sparkle : sparks_) {
            sparkle.alpha -= seconds * 2.2f;
            sparkle.size += seconds * 4.0f;
        }
        std::erase_if(sparks_, [](const Sparkle& sparkle) { return sparkle.alpha <= 0.02f; });
    }

    // Tight virtual-screen bounding box around pointer + trail + overlapping click sparks.
    bool bounding_box(float& left, float& top, float& right, float& bottom, bool trail, SparkLevel level,
                      float extra_right = 0.0f, float extra_bottom = 0.0f) const {
        if (!active_) return false;
        left = tip_.x - 36.0f;
        top = tip_.y - 36.0f;
        right = tip_.x + std::max(60.0f, extra_right);
        bottom = tip_.y + std::max(60.0f, extra_bottom);
        if (trail && trail_.size() >= 2) {
            for (const auto& s : trail_) {
                left = std::min(left, s.x - 24.0f);
                top = std::min(top, s.y - 24.0f);
                right = std::max(right, s.x + 24.0f);
                bottom = std::max(bottom, s.y + 24.0f);
            }
        }
        if (level != SparkLevel::Off) {
            const float pad = level == SparkLevel::Subtle ? 64.0f : spark_extent;
            for (const auto& s : click_sparks_) {
                left = std::min(left, s.x - pad);
                top = std::min(top, s.y - pad);
                right = std::max(right, s.x + pad);
                bottom = std::max(bottom, s.y + pad);
            }
        }
        return true;
    }

    void append(CommandList& commands, Point origin, bool trail, bool sparkles) const {
        append_ex(commands, origin, trail, sparkles ? spark_level_ : SparkLevel::Off);
    }

    void append_ex(CommandList& commands, Point origin, bool trail, SparkLevel level) const {
        if (!active_) return;
        if (trail && trail_.size() >= 2) {
            const float head_age = std::max(0.0f, clock_ - trail_.back().time);
            if (head_age < trail_lifetime) {
                const float fade = std::clamp((trail_lifetime - head_age) / 0.082f, 0.0f, 1.0f);
                const float opacity = fade * fade * (3.0f - 2.0f * fade);
                const float shrink = 1.0f - std::clamp((head_age - 0.145f) / 0.135f, 0.0f, 1.0f);
                float room = 122.0f * shrink * (2.0f - shrink);
                const float tail_time = clock_ - trail_duration;
                std::vector<TrailSample> local;
                local.reserve(trail_.size());
                const auto& head = trail_.back();
                local.push_back({head.x - origin.x, head.y - origin.y, 1.0f - opacity, 7.0f});
                auto newer = head;
                for (size_t idx = trail_.size() - 1; idx > 0; --idx) {
                    const auto& older = trail_[idx - 1];
                    if (newer.time <= tail_time || room <= 0.01f) break;
                    const float dx = older.x - newer.x;
                    const float dy = older.y - newer.y;
                    const float dist = std::hypot(dx, dy);
                    const float dur = std::max(0.0001f, newer.time - older.time);
                    const float u = std::min({1.0f, room / std::max(0.0001f, dist), (newer.time - tail_time) / dur});
                    const float px = newer.x + dx * u;
                    const float py = newer.y + dy * u;
                    const float frac = static_cast<float>(local.size()) / std::max<float>(1.0f, static_cast<float>(trail_.size()));
                    local.push_back({px - origin.x, py - origin.y, std::clamp(frac, 0.0f, 1.0f), 7.0f});
                    if (u < 1.0f) break;
                    room -= dist;
                    newer = older;
                }
                if (local.size() >= 2) {
                    // Normalize age linearly along arc length from 0 (head) to 1 (tail) and encode fade via alpha.
                    float total_len = 0.0f;
                    std::vector<float> cum(local.size(), 0.0f);
                    for (size_t i = 1; i < local.size(); ++i) {
                        total_len += std::hypot(local[i].x - local[i - 1].x, local[i].y - local[i - 1].y);
                        cum[i] = total_len;
                    }
                    const float inv_len = total_len > 0.1f ? 1.0f / total_len : 1.0f;
                    for (size_t i = 0; i < local.size(); ++i) {
                        local[i].age = std::clamp(cum[i] * inv_len, 0.0f, 1.0f);
                        local[i].width = 1.0f;
                    }
                    commands.comet_trail(local, Color::hex(0x50EEFF, opacity), Color::hex(0x008DFF, 0.0f));
                }
            }
        }
        if (level != SparkLevel::Off) {
            for (const auto& s : click_sparks_) {
                const float age = clock_ - s.start_time;
                const float max_dur = s.level == SparkLevel::Subtle ? subtle_spark_duration : full_spark_duration;
                if (age >= 0.0f && age < max_dur) {
                    commands.click_spark(s.x - origin.x, s.y - origin.y, age, s.id, level, s.simulated);
                }
            }
        }
        commands.wingpin_pointer(tip_.x - origin.x, tip_.y - origin.y, 1.18f, state_,
                                 Color::hex(0x5AE6FE), Color::hex(0x2977F2), pulse_);
    }

private:
    struct TrailNode {
        float x = 0.0f;
        float y = 0.0f;
        float time = 0.0f;
    };

    struct ClickSparkItem {
        uint32_t id = 0;
        float x = 0.0f;
        float y = 0.0f;
        float start_time = 0.0f;
        SparkLevel level = SparkLevel::Full;
        bool simulated = false;
    };

    static float ease_in_out_cubic(float u) {
        u = std::clamp(u, 0.0f, 1.0f);
        return u < 0.5f ? 4.0f * u * u * u : 1.0f - std::pow(-2.0f * u + 2.0f, 3.0f) * 0.5f;
    }

    Point sample_bezier(float u) const {
        const float e = ease_in_out_cubic(u);
        const float inv = 1.0f - e;
        return {
            inv * inv * flight_start_.x + 2.0f * inv * e * flight_ctrl_.x + e * e * flight_end_.x,
            inv * inv * flight_start_.y + 2.0f * inv * e * flight_ctrl_.y + e * e * flight_end_.y,
        };
    }

    void record_trail_sample(Point pt, float t) {
        if (!trail_.empty()) {
            const auto& last = trail_.back();
            if (t < last.time || t - last.time > trail_lifetime) {
                trail_.clear();
            } else if (std::hypot(pt.x - last.x, pt.y - last.y) < 0.28f) {
                return;
            } else if (trail_.size() > 1 && t - last.time < 0.002f) {
                trail_.pop_back();
            }
        }
        trail_.push_back({pt.x, pt.y, t});
        if (trail_.size() > trail_limit) trail_.pop_front();
    }

    void spawn_spark(Point pt, SparkLevel level, bool simulated = false) {
        if (level == SparkLevel::Off) return;
        if (click_sparks_.size() >= spark_limit) click_sparks_.erase(click_sparks_.begin());
        click_sparks_.push_back({++spark_serial_, pt.x, pt.y, clock_, level, simulated});
    }

    void push_impl(Point target, bool clicking, bool trail, SparkLevel level, bool animate_flight) {
        const bool was_active = active_;
        const Point prev = tip_;
        const float dist = was_active ? std::hypot(target.x - prev.x, target.y - prev.y) : 0.0f;
        active_ = true;
        spark_level_ = level;
        age_left_ = state_ == PointerState::Paused ? 10.0f : 30.0f;

        if (animate_flight && was_active && dist >= 10.0f) {
            flight_start_ = prev;
            flight_end_ = target;
            // Arc gently upward like macOS ecu_arc_control.
            const float lift = std::clamp(dist * 0.14f, 12.0f, 68.0f);
            flight_ctrl_ = {(prev.x + target.x) * 0.5f, (prev.y + target.y) * 0.5f - lift};
            flight_duration_ = std::clamp(0.11f + dist * 0.00018f, 0.11f, 0.24f);
            flight_elapsed_ = 0.0f;
            trail_on_flight_ = trail;
            flying_ = true;
            if (trail) record_trail_sample(prev, clock_);
        } else {
            flying_ = false;
            tip_ = target;
            if (trail) record_trail_sample(target, clock_);
        }

        if (clicking) {
            state_ = PointerState::Clicking;
            pulse_ = 0.0f;
            if (level != SparkLevel::Off) {
                spawn_spark(target, level, false);
            }
        }
    }

    bool active_ = false;
    bool flying_ = false;
    bool trail_on_flight_ = true;
    Point tip_{};
    Point flight_start_{};
    Point flight_ctrl_{};
    Point flight_end_{};
    float flight_duration_ = 0.16f;
    float flight_elapsed_ = 0.0f;
    PointerState state_ = PointerState::Idle;
    SparkLevel spark_level_ = SparkLevel::Full;
    float pulse_ = 0.0f, age_left_ = 0.0f, clock_ = 0.0f;
    uint32_t spark_serial_ = 0;
    std::deque<TrailNode> trail_;
    std::vector<ClickSparkItem> click_sparks_;
    std::vector<Sparkle> sparks_;
};

}  // namespace wpin::gfx