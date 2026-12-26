#pragma once

#include "../gfx/wpin_pointer_art.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>

namespace wpin::app {

/// Frameless, click-through, topmost virtual pointer overlay powered by WPinGfx.
/// Displays Wingpin's rounded colorful cursor, smooth Bezier flight & AzureTrail ribbon,
/// exact macOS ClickSpark effects (Full & Subtle), and optional model question bubble
/// without stealing focus or intercepting clicks.
class PointerOverlay {
public:
    PointerOverlay() = default;
    ~PointerOverlay();
    PointerOverlay(const PointerOverlay&) = delete;
    PointerOverlay& operator=(const PointerOverlay&) = delete;

    bool init(HINSTANCE inst);
    void destroy();

    void set_options(bool visible, bool trail, wpin::gfx::SparkLevel spark_level, bool record_pointer);
    void push_position(float screen_x, float screen_y, bool clicking);
    void preview_spark(float screen_x, float screen_y, wpin::gfx::SparkLevel level);
    void set_state(wpin::gfx::PointerState state);
    void set_question(const std::string& text);
    void clear_immediately();
    void tick(float dt_s);

    bool is_visible() const { return visible_ && art_.active(); }
    // Non-null only while showing purely decorative cursor art (never a question bubble).
    HWND decorative_hwnd() const { return (visible_ && question_.empty()) ? hwnd_ : nullptr; }
    std::function<void(HWND)> on_decorative_changed;

private:
    void apply_capture_affinity();
    void notify_decorative();
    void render();

    HWND hwnd_ = nullptr;
    wpin::gfx::Surface surf_;
    wpin::gfx::PointerArt art_;
    bool visible_ = true;
    bool show_trail_ = true;
    wpin::gfx::SparkLevel spark_level_ = wpin::gfx::SparkLevel::Full;
    bool record_pointer_ = true;
    bool dirty_ = false;
    bool need_topmost_ = false;
    int last_ox_ = 0;
    int last_oy_ = 0;
    int win_w_ = 320;
    int win_h_ = 220;
    bool has_pos_ = false;
    std::string question_;
};

/// Exact macOS ControlEdge reproduction (ControlEdge.swift):
/// Four thin, topmost, click-through layered edge strips (top/bottom/left/right)
/// rendering the 8-color animated conic gradient (10.4s cycle) through a 10-layer
/// feathered rounded-rect border mask. Excluded from capture and Display-GDI masks.
class EdgeGlowOverlay {
public:
    EdgeGlowOverlay() = default;
    ~EdgeGlowOverlay();
    EdgeGlowOverlay(const EdgeGlowOverlay&) = delete;
    EdgeGlowOverlay& operator=(const EdgeGlowOverlay&) = delete;

    bool init(HINSTANCE inst);
    void destroy();

    void show_on_rect(const RECT& bounds);
    void hide();
    void tick(float dt_s);

    bool visible() const { return visible_; }
    std::vector<HWND> decorative_hwnds() const;

private:
    struct Strip {
        HWND hwnd = nullptr;
        HDC mem_dc = nullptr;
        HBITMAP dib = nullptr;
        uint8_t* bits = nullptr;
        int x = 0, y = 0, w = 0, h = 0;
        // Precomputed per-pixel (angle_norm 0..1, feather_alpha 0..1) inside the 46px border band.
        std::vector<float> angle_u;
        std::vector<float> alpha;
        std::vector<uint32_t> active_idx;
    };

    void rebuild_geometry(const RECT& bounds);
    void render_phase();
    void free_strip(Strip& s);

    HINSTANCE inst_ = nullptr;
    std::array<Strip, 4> strips_{};
    RECT bounds_{};
    bool visible_ = false;
    bool has_bounds_ = false;
    float elapsed_s_ = 0.0f;
    float render_accum_s_ = 0.0f;
};

}  // namespace wpin::app

#endif