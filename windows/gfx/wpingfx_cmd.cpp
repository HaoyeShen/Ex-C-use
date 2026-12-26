#include "wpingfx.hpp"

#include <tuple>

#include <algorithm>
#include <chrono>
#include <cmath>

namespace wpin::gfx {

ThemePalette ThemePalette::for_mode(bool dark) {
    ThemePalette p{};
    p.dark = dark;
    if (dark) {
        p.bgTop = Color::hex(0x0B1020, 1.0f);
        p.bgBottom = Color::hex(0x131B33, 1.0f);
        p.glassFill = Color::rgba(0.10f, 0.14f, 0.26f, 0.78f);
        p.glassFillHover = Color::rgba(0.15f, 0.20f, 0.36f, 0.86f);
        p.glassBorderTop = Color::rgba(0.75f, 0.88f, 1.00f, 0.34f);
        p.glassBorderBottom = Color::rgba(0.32f, 0.56f, 1.00f, 0.14f);
        p.cardFill = Color::rgba(0.12f, 0.16f, 0.29f, 0.84f);
        p.cardBorder = Color::rgba(0.65f, 0.80f, 1.00f, 0.16f);
        p.accentPrimary = Color::hex(0x4FC3FF, 1.0f);
        p.accentSecondary = Color::hex(0xA86BFF, 1.0f);
        p.accentGlow = Color::hex(0x36D7FF, 0.35f);
        p.textPrimary = Color::rgba(0.95f, 0.97f, 1.00f, 1.0f);
        p.textSecondary = Color::rgba(0.74f, 0.81f, 0.93f, 1.0f);
        p.textMuted = Color::rgba(0.52f, 0.60f, 0.74f, 1.0f);
        p.success = Color::hex(0x34D399, 1.0f);
        p.warning = Color::hex(0xFBBF24, 1.0f);
        p.danger = Color::hex(0xF87171, 1.0f);
        p.shadow = Color::rgba(0.0f, 0.0f, 0.0f, 0.46f);
    } else {
        p.bgTop = Color::hex(0xEFF5FF, 1.0f);
        p.bgBottom = Color::hex(0xE6ECFF, 1.0f);
        p.glassFill = Color::rgba(1.00f, 1.00f, 1.00f, 0.74f);
        p.glassFillHover = Color::rgba(1.00f, 1.00f, 1.00f, 0.88f);
        p.glassBorderTop = Color::rgba(1.00f, 1.00f, 1.00f, 0.90f);
        p.glassBorderBottom = Color::rgba(0.32f, 0.56f, 1.00f, 0.24f);
        p.cardFill = Color::rgba(1.00f, 1.00f, 1.00f, 0.82f);
        p.cardBorder = Color::rgba(0.16f, 0.28f, 0.52f, 0.12f);
        p.accentPrimary = Color::hex(0x0088FF, 1.0f);
        p.accentSecondary = Color::hex(0x7C4DFF, 1.0f);
        p.accentGlow = Color::hex(0x00B4FF, 0.24f);
        p.textPrimary = Color::hex(0x0F1C36, 1.0f);
        p.textSecondary = Color::hex(0x3B4D70, 1.0f);
        p.textMuted = Color::hex(0x6D7E9D, 1.0f);
        p.success = Color::hex(0x059669, 1.0f);
        p.warning = Color::hex(0xD97706, 1.0f);
        p.danger = Color::hex(0xDC2626, 1.0f);
        p.shadow = Color::rgba(0.08f, 0.16f, 0.36f, 0.16f);
    }
    return p;
}

void CommandList::reset() { cmds_.clear(); }

void CommandList::transform_from(size_t start, float dx, float dy, float alpha_mul) {
    if (start >= cmds_.size() || (dx == 0.0f && dy == 0.0f && alpha_mul == 1.0f)) return;
    const float am = std::clamp(alpha_mul, 0.0f, 1.0f);
    for (size_t i = start; i < cmds_.size(); ++i) {
        Cmd& c = cmds_[i];
        c.r.x += dx;
        c.r.y += dy;
        c.a.x += dx;
        c.a.y += dy;
        c.b.x += dx;
        c.b.y += dy;
        for (auto& t : c.trail) {
            t.x += dx;
            t.y += dy;
        }
        for (auto& sp : c.sparks) {
            sp.x += dx;
            sp.y += dy;
            sp.alpha *= am;
        }
        if (am != 1.0f) {
            c.c0.a *= am;
            c.c1.a *= am;
            c.c2.a *= am;
        }
    }
}

void CommandList::clear(Color color) {
    Cmd c;
    c.kind = Kind::Clear;
    c.c0 = color;
    cmds_.push_back(std::move(c));
}

void CommandList::push_clip(Rect rect) {
    Cmd c;
    c.kind = Kind::PushClip;
    c.r = rect;
    cmds_.push_back(std::move(c));
}

void CommandList::pop_clip() {
    Cmd c;
    c.kind = Kind::PopClip;
    cmds_.push_back(std::move(c));
}

void CommandList::rect(Rect r, float radius, Color fill, float border_w, Color border) {
    Cmd c;
    c.kind = Kind::Rect;
    c.r = r;
    c.p0 = radius;
    c.p1 = border_w;
    c.c0 = fill;
    c.c1 = border;
    cmds_.push_back(std::move(c));
}

void CommandList::shadow(Rect r, float radius, float blur, Color color, float offset_y) {
    Cmd c;
    c.kind = Kind::Shadow;
    c.r = r;
    c.p0 = radius;
    c.p1 = blur;
    c.p2 = offset_y;
    c.c0 = color;
    cmds_.push_back(std::move(c));
}

void CommandList::gradient_rect(Rect r, float radius, Color top_left, Color bottom_right, float border_w, Color border) {
    Cmd c;
    c.kind = Kind::GradientRect;
    c.r = r;
    c.p0 = radius;
    c.p1 = border_w;
    c.c0 = top_left;
    c.c1 = bottom_right;
    c.c2 = border;
    cmds_.push_back(std::move(c));
}

void CommandList::settings_background(Rect r, bool dark) {
    Cmd c;
    c.kind = Kind::SettingsBackground;
    c.r = r;
    c.flag = dark;
    cmds_.push_back(std::move(c));
}

void CommandList::liquid_glass(Rect r, float radius, Color tint, Color rim_top, Color rim_bottom, float specular,
                               float elevation) {
    Cmd c;
    c.kind = Kind::LiquidGlass;
    c.r = r;
    c.p0 = radius;
    c.p1 = specular;
    c.p2 = elevation;
    c.c0 = tint;
    c.c1 = rim_top;
    c.c2 = rim_bottom;
    cmds_.push_back(std::move(c));
}

void CommandList::circle(float cx, float cy, float radius, Color fill, float stroke_w, Color stroke) {
    Cmd c;
    c.kind = Kind::Circle;
    c.r = {cx - radius, cy - radius, radius * 2.0f, radius * 2.0f};
    c.p0 = radius;
    c.p1 = stroke_w;
    c.c0 = fill;
    c.c1 = stroke;
    cmds_.push_back(std::move(c));
}

void CommandList::ring_progress(float cx, float cy, float radius, float thickness, float fraction, Color track,
                                Color fill) {
    Cmd c;
    c.kind = Kind::RingProgress;
    c.r = {cx - radius - thickness, cy - radius - thickness, (radius + thickness) * 2.0f, (radius + thickness) * 2.0f};
    c.p0 = radius;
    c.p1 = thickness;
    c.p2 = std::clamp(fraction, 0.0f, 1.0f);
    c.c0 = track;
    c.c1 = fill;
    cmds_.push_back(std::move(c));
}

void CommandList::line(Point a, Point b, float thickness, Color color) {
    Cmd c;
    c.kind = Kind::Line;
    c.a = a;
    c.b = b;
    c.p0 = thickness;
    c.c0 = color;
    cmds_.push_back(std::move(c));
}

void CommandList::comet_trail(const std::vector<TrailSample>& samples, Color head_color, Color tail_color) {
    if (samples.size() < 2) return;
    Cmd c;
    c.kind = Kind::CometTrail;
    c.trail = samples;
    c.c0 = head_color;
    c.c1 = tail_color;
    cmds_.push_back(std::move(c));
}

void CommandList::sparkles(const std::vector<Sparkle>& items) {
    if (items.empty()) return;
    Cmd c;
    c.kind = Kind::Sparkles;
    c.sparks = items;
    cmds_.push_back(std::move(c));
}

void CommandList::click_spark(float cx, float cy, float age_s, uint32_t seed_id, SparkLevel level, bool simulated) {
    if (level == SparkLevel::Off || age_s < 0.0f) return;
    Cmd c;
    c.kind = Kind::ClickSpark;
    c.a = {cx, cy};
    c.p0 = age_s;
    c.i0 = static_cast<int>(level);
    c.i1 = static_cast<int>(seed_id);
    c.flag = simulated;
    cmds_.push_back(std::move(c));
}

void CommandList::wingpin_pointer(float tip_x, float tip_y, float scale, PointerState state, Color primary,
                                  Color secondary, float pulse_phase, std::string_view label) {
    Cmd c;
    c.kind = Kind::Pointer;
    c.a = {tip_x, tip_y};
    c.p0 = std::max(0.5f, scale);
    c.p1 = pulse_phase;
    c.i0 = static_cast<int>(state);
    c.c0 = primary;
    c.c1 = secondary;
    c.text.assign(label);
    cmds_.push_back(std::move(c));
}

bool CommandList::same_content(const CommandList& other) const {
    if (cmds_.size() != other.cmds_.size()) return false;
    const auto fields = [](const Cmd& c) {
        return std::tie(c.kind, c.r, c.a, c.b, c.p0, c.p1, c.p2, c.p3, c.c0, c.c1, c.c2,
                        c.i0, c.i1, c.flag, c.text, c.trail, c.sparks);
    };
    for (size_t i = 0; i < cmds_.size(); ++i) {
        const Cmd& a = cmds_[i];
        const Cmd& b = other.cmds_[i];
        if (fields(a) != fields(b)) return false;
        // Image keys identify source frames, while the pixels determine the rendered result.
        if (a.kind != Kind::Image && a.key != b.key) return false;
        if (a.pixels != b.pixels && (!a.pixels || !b.pixels || *a.pixels != *b.pixels)) return false;
    }
    return true;
}

void CommandList::bgra_image(Rect dst, const uint8_t* bgra, int img_w, int img_h, float radius, uint64_t cache_key) {
    if (!bgra || img_w <= 0 || img_h <= 0) return;
    Cmd c;
    c.kind = Kind::Image;
    c.r = dst;
    c.i0 = img_w;
    c.i1 = img_h;
    c.p0 = radius;
    c.key = cache_key;
    const size_t n = static_cast<size_t>(img_w) * static_cast<size_t>(img_h) * 4;
    c.pixels = std::make_shared<std::vector<uint8_t>>(bgra, bgra + n);
    cmds_.push_back(std::move(c));
}

void CommandList::text(Rect box, std::string_view utf8, float font_size, Color color, int weight, int align, bool wrap,
                       bool ellipsis) {
    if (utf8.empty()) return;
    Cmd c;
    c.kind = Kind::Text;
    c.r = box;
    c.p0 = font_size;
    c.c0 = color;
    c.i0 = weight;
    c.i1 = align;
    c.flag = wrap;
    c.key = ellipsis ? 1 : 0;
    c.text.assign(utf8);
    cmds_.push_back(std::move(c));
}

}  // namespace wpin::gfx
