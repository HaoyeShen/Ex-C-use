#pragma once

#include "../gfx/wpingfx.hpp"

#include <algorithm>
#include <cmath>
#include <unordered_map>

#ifdef _WIN32
#include <windows.h>
#endif

namespace wpin::app {

inline float anim_clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }

inline float ease_out_cubic(float t) {
    t = anim_clamp01(t);
    const float u = 1.0f - t;
    return 1.0f - u * u * u;
}

inline float ease_out_quint(float t) {
    t = anim_clamp01(t);
    const float u = 1.0f - t;
    return 1.0f - u * u * u * u * u;
}

inline float anim_lerp(float a, float b, float t) { return a + (b - a) * t; }

inline float anim_damp(float cur, float target, float speed, float dt_s) {
    const float k = 1.0f - std::exp(-speed * std::max(0.0f, dt_s));
    const float next = cur + (target - cur) * k;
    return std::fabs(next - target) < 0.002f ? target : next;
}

inline wpin::gfx::Color color_lerp(wpin::gfx::Color a, wpin::gfx::Color b, float t) {
    t = anim_clamp01(t);
    return {
        a.r + (b.r - a.r) * t,
        a.g + (b.g - a.g) * t,
        a.b + (b.b - a.b) * t,
        a.a + (b.a - a.a) * t,
    };
}

inline bool system_animations_enabled() {
#ifdef _WIN32
    BOOL enabled = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0)) {
        return enabled != FALSE;
    }
#endif
    return true;
}

/// Per-surface, allocation-minimal 60fps UI animation controller.
/// Separates main dashboard vs popover hover/press state, respects SPI_GETCLIENTAREAANIMATION,
/// and stays completely idle (0% redraw) once every active transition converges.
struct UiAnim {
    bool enabled = true;
    int last_tab = 0;
    int last_detail = -1;
    float page_t = 1.0f;           // 0 -> 1 ease-out transition
    float page_dir = 1.0f;         // +1 enter forward, -1 back
    float home_bars_t = 1.0f;      // 0 -> 1 staggered sparkline rise on Home
    float popover_h = 0.0f;        // smoothly damped popover height (dip)
    float popover_open_t = 1.0f;   // 0 -> 1 entrance fade
    float banner_t = 0.0f;         // 0 -> 1 toast slide-in/out
    float pulse_phase = 0.0f;      // continuous subtle glow while connected
    int pressed_main_id = 0;
    float press_main_t = 0.0f;
    int pressed_pop_id = 0;
    float press_pop_t = 0.0f;
    int pulse_div = 0;
    bool initialized = false;

    std::unordered_map<int, float> main_hover_t;
    std::unordered_map<int, bool> main_hover_seen;
    std::unordered_map<int, float> pop_hover_t;
    std::unordered_map<int, bool> pop_hover_seen;
    std::unordered_map<int, float> toggle_t;

    void sync_system_pref() {
        enabled = system_animations_enabled();
    }

    void trigger_tab(int tab_id, int detail_id) {
        if (!initialized) {
            initialized = true;
            last_tab = tab_id;
            last_detail = detail_id;
            page_t = enabled ? 0.0f : 1.0f;
            home_bars_t = enabled ? 0.0f : 1.0f;
            page_dir = 1.0f;
            return;
        }
        if (tab_id == last_tab && detail_id == last_detail) return;
        const bool going_home = (tab_id == 0 && last_tab != 0) || (tab_id == last_tab && detail_id < last_detail);
        page_dir = going_home ? -1.0f : 1.0f;
        if (tab_id == 0 && last_tab != 0) home_bars_t = enabled ? 0.0f : 1.0f;
        main_hover_seen.clear();
        last_tab = tab_id;
        last_detail = detail_id;
        page_t = enabled ? 0.0f : 1.0f;
    }

    void trigger_main_press(int hit_id) {
        if (!enabled || hit_id <= 0) return;
        pressed_main_id = hit_id;
        press_main_t = 1.0f;
    }

    void trigger_pop_press(int hit_id) {
        if (!enabled || hit_id <= 0) return;
        pressed_pop_id = hit_id;
        press_pop_t = 1.0f;
    }

    void trigger_popover_open(float initial_h) {
        popover_open_t = enabled ? 0.0f : 1.0f;
        popover_h = initial_h; // Always reset to current target on reopen to prevent snap-back.
        pop_hover_seen.clear();
    }

    void clear_main_hover() { main_hover_seen.clear(); }
    void clear_pop_hover() { pop_hover_seen.clear(); }

    static float sample_hover(std::unordered_map<int, float>& vals,
                              std::unordered_map<int, bool>& seen,
                              bool enabled_flag, int id, bool hovered) {
        if (!enabled_flag || id <= 0) return hovered ? 1.0f : 0.0f;
        seen[id] = hovered;
        auto it = vals.find(id);
        if (it == vals.end()) {
            const float v = hovered ? 0.25f : 0.0f;
            vals.emplace(id, v);
            return v;
        }
        return it->second;
    }

    float hover_value(int id, bool hovered) {
        return sample_hover(main_hover_t, main_hover_seen, enabled, id, hovered);
    }

    float pop_hover_value(int id, bool hovered) {
        return sample_hover(pop_hover_t, pop_hover_seen, enabled, id, hovered);
    }

    float toggle_value(int id, bool on) {
        const float target = on ? 1.0f : 0.0f;
        if (!enabled || id <= 0) return target;
        auto it = toggle_t.find(id);
        if (it == toggle_t.end()) {
            toggle_t.emplace(id, target);
            return target;
        }
        return it->second;
    }

    float press_offset(int id) const {
        if (!enabled || pressed_main_id != id || press_main_t <= 0.01f) return 0.0f;
        return 1.25f * press_main_t;
    }

    float pop_press_offset(int id) const {
        if (!enabled || pressed_pop_id != id || press_pop_t <= 0.01f) return 0.0f;
        return 1.25f * press_pop_t;
    }

    static bool tick_hover_map(std::unordered_map<int, float>& vals,
                               std::unordered_map<int, bool>& seen, float dt_s) {
        bool dirty = false;
        for (auto it = vals.begin(); it != vals.end(); ) {
            const auto sit = seen.find(it->first);
            const float target = (sit != seen.end() && sit->second) ? 1.0f : 0.0f;
            if (it->second != target) {
                it->second = anim_damp(it->second, target, 18.0f, dt_s);
                dirty = true;
            }
            if (it->second == 0.0f && target == 0.0f) {
                if (sit != seen.end()) seen.erase(sit);
                it = vals.erase(it);
            } else {
                ++it;
            }
        }
        return dirty;
    }

    /// Advances active animations. Sets main_dirty / popover_dirty per window.
    bool tick(float dt_s, bool banner_visible, bool popover_open, float popover_target_h,
              bool pulse_main_visible, bool pulse_pop_visible,
              bool& main_dirty, bool& popover_dirty) {
        main_dirty = false;
        popover_dirty = false;
        if (!enabled) {
            page_t = 1.0f;
            home_bars_t = 1.0f;
            const float bt = banner_visible ? 1.0f : 0.0f;
            if (banner_t != bt) { banner_t = bt; main_dirty = true; }
            popover_open_t = 1.0f;
            if (popover_open && popover_h != popover_target_h) {
                popover_h = popover_target_h;
                popover_dirty = true;
            }
            press_main_t = press_pop_t = 0.0f;
            pressed_main_id = pressed_pop_id = 0;
            return main_dirty || popover_dirty;
        }

        if (page_t < 1.0f) {
            page_t = std::min(1.0f, page_t + dt_s / 0.17f);
            main_dirty = true;
        }
        if (home_bars_t < 1.0f) {
            home_bars_t = std::min(1.0f, home_bars_t + dt_s / 0.34f);
            main_dirty = true;
        }
        const float banner_target = banner_visible ? 1.0f : 0.0f;
        if (banner_t != banner_target) {
            banner_t = anim_damp(banner_t, banner_target, 16.0f, dt_s);
            main_dirty = true;
        }
        if (press_main_t > 0.0f) {
            press_main_t = std::max(0.0f, press_main_t - dt_s / 0.13f);
            if (press_main_t <= 0.0f) pressed_main_id = 0;
            main_dirty = true;
        }
        if (press_pop_t > 0.0f) {
            press_pop_t = std::max(0.0f, press_pop_t - dt_s / 0.13f);
            if (press_pop_t <= 0.0f) pressed_pop_id = 0;
            if (popover_open) popover_dirty = true;
        }

        if (tick_hover_map(main_hover_t, main_hover_seen, dt_s)) main_dirty = true;
        if (tick_hover_map(pop_hover_t, pop_hover_seen, dt_s) && popover_open) popover_dirty = true;

        if (popover_open) {
            if (popover_open_t < 1.0f) {
                popover_open_t = std::min(1.0f, popover_open_t + dt_s / 0.15f);
                popover_dirty = true;
            }
            if (popover_h <= 1.0f) {
                popover_h = popover_target_h;
            } else if (std::fabs(popover_h - popover_target_h) > 0.5f) {
                popover_h = anim_damp(popover_h, popover_target_h, 21.0f, dt_s);
                if (std::fabs(popover_h - popover_target_h) <= 1.0f) popover_h = popover_target_h;
                popover_dirty = true;
            }
        }

        if (pulse_main_visible || pulse_pop_visible) {
            pulse_phase = std::fmod(pulse_phase + dt_s * 2.4f, 6.2831853f);
            if ((++pulse_div & 1) == 0) {
                if (pulse_main_visible) main_dirty = true;
                if (pulse_pop_visible && popover_open) popover_dirty = true;
            }
        }
        return main_dirty || popover_dirty;
    }

    template<class Lookup>
    bool tick_toggles(float dt_s, Lookup is_on) {
        bool dirty = false;
        if (!enabled) return false;
        for (auto& [id, val] : toggle_t) {
            const float target = is_on(id) ? 1.0f : 0.0f;
            if (val != target) {
                val = anim_damp(val, target, 17.0f, dt_s);
                dirty = true;
            }
        }
        return dirty;
    }
};

}  // namespace wpin::app
