#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace wpin::gfx {

struct Color {
    float r = 0.0f, g = 0.0f, b = 0.0f, a = 1.0f;
    bool operator==(const Color&) const = default;

    static constexpr Color rgba(float r, float g, float b, float a = 1.0f) { return {r, g, b, a}; }
    static constexpr Color hex(uint32_t rgb, float a = 1.0f) {
        return {((rgb >> 16) & 0xFF) / 255.0f, ((rgb >> 8) & 0xFF) / 255.0f, (rgb & 0xFF) / 255.0f, a};
    }
};

struct Rect {
    float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
    bool operator==(const Rect&) const = default;
    bool contains(float px, float py) const {
        return px >= x && py >= y && px <= x + w && py <= y + h;
    }
    Rect inset(float dx, float dy) const {
        return {x + dx, y + dy, w - dx * 2.0f, h - dy * 2.0f};
    }
};

struct Point {
    float x = 0.0f, y = 0.0f;
    bool operator==(const Point&) const = default;
};

struct TrailSample {
    float x = 0.0f, y = 0.0f;
    float age = 0.0f;   // 0 (head) .. 1 (tail)
    float width = 4.0f;
    bool operator==(const TrailSample&) const = default;
};

struct Sparkle {
    float x = 0.0f, y = 0.0f;
    float size = 3.0f;
    float alpha = 1.0f;
    Color color{};
    bool operator==(const Sparkle&) const = default;
};

enum class ThemeMode { System, Light, Dark };
enum class SparkLevel : uint8_t { Full = 0, Subtle = 1, Off = 2 };
enum class PointerState { Idle, Working, Thinking, Listening, Waiting, Paused, Done, Error, Clicking, Stopped };
enum class BackendKind { D3D11Hardware, D3D11Warp, CpuSdf };

struct ThemePalette {
    bool dark = false;
    Color bgTop{};
    Color bgBottom{};
    Color glassFill{};
    Color glassFillHover{};
    Color glassBorderTop{};
    Color glassBorderBottom{};
    Color cardFill{};
    Color cardBorder{};
    Color accentPrimary{};
    Color accentSecondary{};
    Color accentGlow{};
    Color textPrimary{};
    Color textSecondary{};
    Color textMuted{};
    Color success{};
    Color warning{};
    Color danger{};
    Color shadow{};

    static ThemePalette for_mode(bool dark);
};

struct FrameStats {
    BackendKind backend = BackendKind::CpuSdf;
    double cmd_build_us = 0.0;
    double render_us = 0.0;
    double present_us = 0.0;
    double frame_total_us = 0.0;
    uint32_t command_count = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    double background_us = 0.0;
    double geometry_us = 0.0;
    double text_us = 0.0;
    double pointer_us = 0.0;
    double wait_us = 0.0;
    double upload_us = 0.0;
    double present_call_us = 0.0;
    bool wait_timed_out = false;
    bool reused = false;
    const char* backend_name() const {
        switch (backend) {
            case BackendKind::D3D11Hardware: return "D3D11-HW";
            case BackendKind::D3D11Warp: return "D3D11-WARP";
            case BackendKind::CpuSdf: return "CPU-SDF";
        }
        return "UNKNOWN";
    }
};

/// Declarative, backend-independent graphics command list for WPinGfx.
/// Every UI panel, liquid glass card, custom Wingpin pointer, comet trail,
/// sparkle particle, live preview texture, and text run goes through this API.
class CommandList {
public:
    void clear(Color color);
    void push_clip(Rect rect);
    void pop_clip();

    void rect(Rect r, float radius, Color fill, float border_w = 0.0f, Color border = Color::rgba(0, 0, 0, 0));
    void shadow(Rect r, float radius, float blur, Color color, float offset_y = 4.0f);
    void gradient_rect(Rect r, float radius, Color top_left, Color bottom_right, float border_w = 0.0f,
                       Color border = Color::rgba(0, 0, 0, 0));
    void settings_background(Rect r, bool dark);
    void liquid_glass(Rect r, float radius, Color tint, Color rim_top, Color rim_bottom, float specular = 0.35f,
                      float elevation = 1.0f);
    void circle(float cx, float cy, float radius, Color fill, float stroke_w = 0.0f,
                Color stroke = Color::rgba(0, 0, 0, 0));
    void ring_progress(float cx, float cy, float radius, float thickness, float fraction, Color track, Color fill);
    void line(Point a, Point b, float thickness, Color color);
    void comet_trail(const std::vector<TrailSample>& samples, Color head_color, Color tail_color);
    void sparkles(const std::vector<Sparkle>& items);
    void click_spark(float cx, float cy, float age_s, uint32_t seed_id, SparkLevel level, bool simulated = false);
    void wingpin_pointer(float tip_x, float tip_y, float scale, PointerState state, Color primary, Color secondary,
                         float pulse_phase = 0.0f, std::string_view label = {});
    void bgra_image(Rect dst, const uint8_t* bgra, int img_w, int img_h, float radius = 0.0f, uint64_t cache_key = 0);
    void text(Rect box, std::string_view utf8, float font_size, Color color, int weight = 400,
              int align = 0 /*0=left,1=center,2=right*/, bool wrap = false, bool ellipsis = true);

    size_t size() const { return cmds_.size(); }
    void reset();
    void transform_from(size_t start, float dx, float dy, float alpha_mul = 1.0f);
    bool same_content(const CommandList& other) const;

    enum class Kind : uint8_t {
        Clear,
        PushClip,
        PopClip,
        Rect,
        Shadow,
        GradientRect,
        LiquidGlass,
        Circle,
        RingProgress,
        Line,
        CometTrail,
        Sparkles,
        ClickSpark,
        Pointer,
        Image,
        Text,
        SettingsBackground,
    };

    struct Cmd {
        Kind kind = Kind::Rect;
        Rect r{};
        Point a{}, b{};
        float p0 = 0, p1 = 0, p2 = 0, p3 = 0;
        Color c0{}, c1{}, c2{};
        int i0 = 0, i1 = 0;
        uint64_t key = 0;
        bool flag = false;
        std::string text;
        std::vector<TrailSample> trail;
        std::vector<Sparkle> sparks;
        std::shared_ptr<const std::vector<uint8_t>> pixels;
    };

    const std::vector<Cmd>& commands() const { return cmds_; }

private:
    std::vector<Cmd> cmds_;
};

/// Text measurement helper backed by DirectWrite (or metric estimator if unavailable).
struct TextMetrics {
    float width = 0.0f;
    float height = 0.0f;
};

#ifdef _WIN32
/// Low-latency WPinGfx GPU/WARP/CPU-SDF rendering device & surface.
class Surface {
public:
    Surface();
    ~Surface();
    Surface(const Surface&) = delete;
    Surface& operator=(const Surface&) = delete;

    /// Initializes swapchain for an HWND (regular or transparent layered overlay).
    bool init(HWND hwnd, uint32_t width, uint32_t height, bool transparent_overlay = false,
              bool force_warp = false, bool force_cpu = false);
    bool resize(uint32_t width, uint32_t height);
    /// Renders the command list and presents (waitable flip-model or layered UpdateLayeredWindow).
    bool render(const CommandList& list, FrameStats* stats_out = nullptr, const RECT* dirty = nullptr);
    /// Opaque panels reuse their last submitted frame if every command is unchanged.
    /// Repaints pass force=true to refresh the output even when the scene matches.
    bool render_panel(CommandList list, FrameStats* stats_out = nullptr, bool force = false);
    /// Exports last rendered frame as BGRA32 (top-down) for headless self-test / benchmarking.
    bool copy_last_frame_bgra(std::vector<uint8_t>& out, uint32_t& width, uint32_t& height) const;
    /// Measures UTF-8 text using DirectWrite cache.
    TextMetrics measure_text(std::string_view utf8, float font_size, int weight = 400, float max_width = 0.0f);

    BackendKind backend() const;
    uint32_t width() const;
    uint32_t height() const;
    bool supports_vsync_waitable() const;
    void set_window_dpi_scale(float scale);
    float dpi_scale() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

/// Global helper to query preferred Windows system UI font (Microsoft YaHei UI / Segoe UI).
std::wstring preferred_ui_font();
bool is_system_dark_mode();
#endif

}  // namespace wpin::gfx
