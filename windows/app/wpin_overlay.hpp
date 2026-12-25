#pragma once

#include "../gfx/wpin_pointer_art.hpp"

#include <functional>
#include <string>

#ifdef _WIN32
#include <windows.h>

namespace wpin::app {

/// Frameless, click-through, topmost virtual pointer overlay powered by WPinGfx.
/// Displays Wingpin's rounded colorful cursor, comet trail, click sparkles,
/// and optional model question bubble without stealing focus or intercepting clicks.
class PointerOverlay {
public:
    PointerOverlay() = default;
    ~PointerOverlay();
    PointerOverlay(const PointerOverlay&) = delete;
    PointerOverlay& operator=(const PointerOverlay&) = delete;

    bool init(HINSTANCE inst);
    void destroy();

    void set_options(bool visible, bool trail, bool sparkles, bool record_pointer);
    void push_position(float screen_x, float screen_y, bool clicking);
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
    bool show_sparkles_ = true;
    bool record_pointer_ = true;
    bool dirty_ = false;
    int last_ox_ = 0;
    int last_oy_ = 0;
    bool has_pos_ = false;
    std::string question_;
    static constexpr int win_w_ = wpin::gfx::PointerArt::viewport_width;
    static constexpr int win_h_ = wpin::gfx::PointerArt::viewport_height;
};

}  // namespace wpin::app

#endif
