// Settings surfaces and the home layout follow WingpinDashboard.swift.
ThemePalette dashboard_palette(bool dark) {
    ThemePalette p{};
    p.dark = dark;
    p.bgTop = p.bgBottom = Color::hex(dark ? 0x0B1120 : 0xF4F7FB);
    // Input fields and recessed wells sit cleanly inside elevated cards.
    p.glassFill = Color::hex(dark ? 0x0E1626 : 0xF8FAFC);
    p.glassFillHover = Color::hex(dark ? 0x1E293B : 0xF1F5F9);
    p.glassBorderTop = Color::hex(dark ? 0xFFFFFF : 0x0F172A, dark ? 0.16f : 0.10f);
    p.glassBorderBottom = Color::hex(dark ? 0xFFFFFF : 0x0F172A, dark ? 0.08f : 0.06f);
    p.cardFill = Color::hex(dark ? 0x151E32 : 0xFFFFFF);
    p.cardBorder = Color::hex(dark ? 0xFFFFFF : 0x0F172A, dark ? 0.10f : 0.08f);
    p.accentPrimary = Color::hex(dark ? 0x60A5FA : 0x2563EB);
    p.accentSecondary = Color::hex(dark ? 0x3B82F6 : 0x1D4ED8);
    p.accentGlow = Color::hex(dark ? 0x3B82F6 : 0x2563EB, dark ? 0.18f : 0.10f);
    p.textPrimary = Color::hex(dark ? 0xF8FAFC : 0x0F172A);
    p.textSecondary = Color::hex(dark ? 0xCBD5E1 : 0x475569);
    p.textMuted = Color::hex(dark ? 0x94A3B8 : 0x64748B);
    p.success = Color::hex(dark ? 0x34D399 : 0x059669);
    p.warning = Color::hex(dark ? 0xFBBF24 : 0xD97706);
    p.danger = Color::hex(dark ? 0xFB7185 : 0xE11D48);
    p.shadow = Color::hex(dark ? 0x000000 : 0x0F172A, dark ? 0.32f : 0.06f);
    return p;
}

int dashboard_tab_hit(Tab tab) {
    return 101 + static_cast<int>(tab);
}

const char* dashboard_title(Lang lang, Tab tab) {
    switch (tab) {
        case Tab::Models: return tr(lang, "任务模型", "Task Model");
        case Tab::Experience: return tr(lang, "操作体验", "Controls");
        case Tab::Clients: return tr(lang, "接入中心", "Connections");
        case Tab::History: return tr(lang, "任务记录", "Task History");
        case Tab::Permissions: return tr(lang, "共享权限", "Permissions");
        case Tab::Home: return tr(lang, "设置首页", "Settings Home");
    }
    return "";
}

template<class Stroke>
void dashboard_curve(Stroke stroke, Point start, Point first, Point second, Point end, int steps = 6) {
    Point prev = start;
    for (int i = 1; i <= steps; ++i) {
        const float t = static_cast<float>(i) / steps;
        const float u = 1 - t;
        Point next{u*u*u*start.x + 3*u*u*t*first.x + 3*u*t*t*second.x + t*t*t*end.x,
                   u*u*u*start.y + 3*u*u*t*first.y + 3*u*t*t*second.y + t*t*t*end.y};
        stroke(prev, next);
        prev = next;
    }
}

template<class Stroke>
void dashboard_oval(Stroke stroke, Point center, float rx, float ry, float start, float sweep,
                    int steps = 14) {
    auto point = [&](float angle) {
        return Point{center.x + rx * std::cos(angle), center.y + ry * std::sin(angle)};
    };
    Point prev = point(start);
    for (int i = 1; i <= steps; ++i) {
        Point next = point(start + sweep * i / steps);
        stroke(prev, next);
        prev = next;
    }
}

void dashboard_brand(CommandList& cl, const ThemePalette& p, float center) {
    constexpr float scale = 0.92f;
    const float emblem = 29.0f * scale;
    const float logo_x = center - (29.0f + 4.0f + 72.8f) * scale * 0.5f;
    const float logo_y = (52.0f - emblem) * 0.5f;
    const float unit = emblem / 63.0f;
    auto art_point = [&](Point point) {
        return Point{logo_x + (point.x - 18.5f) * unit, logo_y + (point.y - 18.5f) * unit};
    };
    for (bool reflected : {false, true}) {
        auto tail = [&](Point a, Point b) {
            if (reflected) { std::swap(a.x, a.y); std::swap(b.x, b.y); }
            cl.line(art_point(a), art_point(b), 0.85f, Color::hex(p.dark ? 0x69D7FF : 0x2582E6));
        };
        dashboard_curve(tail, {22, 43.7f}, {22.7f, 56.6f}, {30.9f, 67.3f}, {44.1f, 73.5f});
        dashboard_curve(tail, {22, 43.7f}, {18.6f, 62.3f}, {31.7f, 76}, {44.1f, 73.5f});
    }
    const auto tip = art_point({29, 28.9f});
    const float wing_scale = unit * 44.9f / 21.5f;
    cl.wingpin_pointer(tip.x, tip.y, wing_scale * 28.0f / 32.0f, PointerState::Listening,
                       Color::hex(p.dark ? 0x53E4FF : 0x188EF9), Color::hex(0x134ABF));

    const float x = logo_x + 33.0f * scale;
    const float y = (52.0f - 20.5f * scale) * 0.5f;
    const Color ink = Color::hex(p.dark ? 0xFFFFFF : 0x112F53);
    const Color dot = Color::hex(p.dark ? 0x5CE3FF : 0x0570FC);
    auto letter = [&](Point a, Point b) {
        cl.line({x + a.x * scale, y + a.y * scale}, {x + b.x * scale, y + b.y * scale},
                2.05f * scale, ink);
    };
    letter({1.5f, 2.6f}, {4.65f, 14.1f});
    dashboard_curve(letter, {4.65f, 14.1f}, {5, 15.5f}, {6.3f, 15.45f}, {6.7f, 14.1f}, 3);
    letter({6.7f, 14.1f}, {9.85f, 4.05f});
    letter({9.85f, 4.05f}, {13, 14.1f});
    dashboard_curve(letter, {13, 14.1f}, {13.45f, 15.45f}, {14.7f, 15.5f}, {15.1f, 14.1f}, 3);
    letter({15.1f, 14.1f}, {18.25f, 2.6f});
    for (float stem : {21.5f, 59.25f}) {
        letter({stem, 6.7f}, {stem, 15});
        cl.circle(x + stem * scale, y + 2.92f * scale, 1.47f * scale, dot);
    }
    for (float stem : {25.7f, 63.5f}) {
        letter({stem, 6.7f}, {stem, 15});
        dashboard_curve(letter, {stem, 10.2f}, {stem + 0.1f, 5.7f},
                        {stem + 7.35f, 5}, {stem + 7.35f, 10});
        letter({stem + 7.35f, 10}, {stem + 7.35f, 15});
    }
    for (float left : {36.3f, 48.2f}) {
        dashboard_oval(letter, {left + 4.125f, 10.875f}, 4.125f, 4.275f, 0, 6.2831853f);
    }
    letter({44.55f, 6.75f}, {44.55f, 15.25f});
    dashboard_curve(letter, {44.55f, 15.25f}, {44.55f, 19.2f}, {40.55f, 20.85f}, {37.05f, 18.5f});
    letter({48.2f, 6.75f}, {48.2f, 19.05f});
}

void dashboard_toolbar(CommandList& cl, AppState& s, const ThemePalette& p, Rect r, int hit) {
    const bool hover = r.contains(s.hover.x, s.hover.y);
    const float ht = s.anim.hover_value(hit, hover);
    const float po = s.anim.press_offset(hit);
    if (po != 0.0f) r.y += po;
    cl.shadow(r, r.h * 0.5f, 4.0f + ht * 3.0f, p.shadow, 1.5f + ht * 0.5f);
    cl.rect(r, r.h * 0.5f, wpin::app::color_lerp(p.cardFill, p.glassFillHover, ht), 1.0f + ht * 0.25f,
            wpin::app::color_lerp(p.cardBorder, p.accentPrimary, ht));
    add_hit(s, r, hit);
}

void draw_dashboard_chrome(AppState& s, CommandList& cl, const ThemePalette& p,
                           const SessionSnapshot& snap, float w, float h) {
    cl.settings_background({0, 0, w, h}, p.dark);
    if (s.tab != Tab::Home) {
        const bool task_detail = s.tab == Tab::History && s.history_detail >= 0 &&
            s.history_detail < static_cast<int>(s.history.size());
        const int back_hit = task_detail ? 604 : dashboard_tab_hit(Tab::Home);
        const char* title = task_detail ? tr(s.lang, "任务详情", "Task Details") : dashboard_title(s.lang, s.tab);
        dashboard_toolbar(cl, s, p, {16, 37, 32, 32}, back_hit);
        cl.line({34, 48}, {29, 53}, 1.7f, p.accentPrimary);
        cl.line({29, 53}, {34, 58}, 1.7f, p.accentPrimary);
        cl.text({58, 36, w - 180, 34}, title, 20, p.textPrimary, 700);
        if (s.tab == Tab::Models) {
            const bool active = snap.connected;
            draw_pill(cl, s, p, {w - 110, 38, 92, 30},
                      active ? tr(s.lang, "管理共享", "Sharing") : tr(s.lang, "去连接", "Connect"),
                      !active, dashboard_tab_hit(Tab::Permissions));
        }
        return;
    }

    // Visible floating console entry button on the left of the Home header.
    const Rect console_btn_hit{16, 12, 84, 28};
    const float console_ht = s.anim.hover_value(905, console_btn_hit.contains(s.hover.x, s.hover.y));
    const Rect console_btn{16, 12 + s.anim.press_offset(905), 84, 28};
    cl.shadow(console_btn, 14, 4.0f + console_ht * 3.0f, p.shadow, 1.5f + console_ht * 0.5f);
    cl.rect(console_btn, 14, wpin::app::color_lerp(p.cardFill, p.glassFillHover, console_ht), 1.0f,
            wpin::app::color_lerp(p.cardBorder, p.accentPrimary, s.popover_open ? 1.0f : console_ht));
    cl.text({console_btn.x + 8, console_btn.y, 20, console_btn.h}, ">_", 12, p.accentPrimary, 700, 1);
    cl.text({console_btn.x + 28, console_btn.y, console_btn.w - 34, console_btn.h},
            tr(s.lang, "控制台", "Console"), 12, p.textPrimary, 600, 0);
    add_hit(s, console_btn_hit, 905);

    if (s.status_banner.empty()) {
        dashboard_brand(cl, p, w * 0.5f);
        add_hit(s, {w * 0.5f - 49, 8, 98, 36}, 905);
    }

    const Color ink = p.textPrimary;
    const bool held = snap.privacy_held || snap.paused;
    const char* status = snap.privacy_held ? tr(s.lang, "隐私暂停", "Privacy Hold")
                       : snap.paused ? tr(s.lang, "已暂停", "Paused")
                       : s.recording ? tr(s.lang, "录制中", "Recording")
                       : snap.connected ? tr(s.lang, "已连接", "Connected")
                       : tr(s.lang, "待连接", "Ready");
    const Color status_color = held ? p.warning : s.recording ? p.danger
                                    : snap.connected ? p.success : ink;
    const Color status_dot = held ? Color::hex(p.dark ? 0xFFC46E : 0xC45D08)
                          : snap.connected || s.recording ? status_color
                          : Color::hex(p.dark ? 0xC4D9EF : 0x637C96);
    const float status_w = s.lang == Lang::Zh ? (snap.privacy_held ? 74.0f : 63.0f) : 90.0f;
    const float status_x = w - 16 - status_w;
    const Rect status_rect{status_x, 13.5f, status_w, 25};
    const int status_hit = snap.connected && !held ? 905 : dashboard_tab_hit(Tab::Permissions);
    const float status_ht = s.anim.hover_value(status_hit, status_rect.contains(s.hover.x, s.hover.y));
    cl.shadow(status_rect, 12.5f, 3.0f + status_ht * 2.5f, p.shadow, 1.0f);
    cl.rect(status_rect, 12.5f, p.cardFill, 1.0f,
            wpin::app::color_lerp(p.cardBorder, p.accentPrimary, status_ht));
    if (s.anim.enabled && ((snap.connected && !held) || s.recording)) {
        const float pulse = 0.5f + 0.5f * std::sin(s.anim.pulse_phase);
        cl.circle(status_x + 11, 26, 3.5f + pulse * 3.8f,
                  Color::rgba(status_dot.r, status_dot.g, status_dot.b, 0.28f * (1.0f - pulse * 0.65f)));
    }
    cl.circle(status_x + 11, 26, 3, status_dot);
    cl.text({status_x + 19, 13.5f, status_w - 25, 25}, status, 12, status_color, 550);
    add_hit(s, status_rect, status_hit);

    const float power = status_x - 22;
    const float globe = power - 36;
    const float theme = globe - 36;
    dashboard_toolbar(cl, s, p, {power - 14, 12, 28, 28}, 904);
    dashboard_toolbar(cl, s, p, {globe - 14, 12, 28, 28}, 901);
    dashboard_toolbar(cl, s, p, {theme - 14, 12, 28, 28}, 902);
    auto icon = [&](Point a, Point b) { cl.line(a, b, 1.15f, ink); };
    dashboard_oval(icon, {power, 26}, 5.4f, 5.4f, -0.90f, 4.94f);
    icon({power, 18.6f}, {power, 25.3f});
    cl.circle(globe, 26, 6.2f, Color::hex(0, 0), 1.15f, ink);
    dashboard_oval(icon, {globe, 26}, 2.6f, 6.0f, 0, 6.2831853f);
    icon({globe - 6.0f, 26}, {globe + 6.0f, 26});
    if (p.dark) {
        cl.circle(theme, 26, 3.2f, Color::hex(0, 0), 1.15f, ink);
        for (int i = 0; i < 8; ++i) {
            const float x = std::cos(i * 0.7853982f);
            const float y = std::sin(i * 0.7853982f);
            icon({theme + x * 5, 26 + y * 5}, {theme + x * 6.7f, 26 + y * 6.7f});
        }
    } else {
        dashboard_oval(icon, {theme, 26}, 5.8f, 5.8f, -1.85f, -4.18f);
        dashboard_oval(icon, {theme + 2.7f, 24.0f}, 5.0f, 5.1f, 2.65f, -2.24f);
    }
}

void dashboard_tile(CommandList& cl, AppState& s, const ThemePalette& p, Rect r, int hit = 0) {
    const bool hover = hit && r.contains(s.hover.x, s.hover.y);
    const float ht = hit ? s.anim.hover_value(hit, hover) : 0.0f;
    const Rect lifted{r.x, r.y - ht * 1.5f + (hit ? s.anim.press_offset(hit) * 0.8f : 0.0f), r.w, r.h};
    cl.shadow(lifted, 16, 6.0f + ht * 5.0f, p.shadow, 2.0f + ht * 1.5f);
    const Color hover_fill = p.dark ? Color::hex(0x1A2540) : Color::hex(0xFFFFFF);
    const auto fill = wpin::app::color_lerp(p.cardFill, hover_fill, ht);
    cl.rect(lifted, 16, fill, 1.0f + ht * 0.4f, wpin::app::color_lerp(p.cardBorder, p.accentPrimary, ht));
    if (hit) add_hit(s, r, hit);
}

void dashboard_chip(CommandList& cl, const ThemePalette& p, Rect r, const char* value, Color text_color) {
    cl.rect(r, 8, p.accentGlow);
    cl.text(r, value, 13, text_color, 600, 1);
}

void dashboard_window_icon(CommandList& cl, float x, float y, float size, Color ink, float stroke) {
    const float h = size * 0.75f;
    cl.rect({x, y, size, h}, size * 0.13f, Color::hex(0, 0), stroke, ink);
    const float divider = y + size * 0.24f;
    cl.line({x + 0.5f, divider}, {x + size - 0.5f, divider}, stroke, ink);
    cl.circle(x + size * 0.15f, y + size * 0.12f, stroke * 0.52f, ink);
    cl.circle(x + size * 0.27f, y + size * 0.12f, stroke * 0.52f, ink);
}

void draw_dashboard(AppState& s, CommandList& cl, const ThemePalette& p,
                    const SessionSnapshot& snap, float w, float h) {
    constexpr int share_hit = 202;
    constexpr int stop_hit = 203;
    const Lang lang = s.lang;
    const Rect scope{14, 52, 248, h - 180};
    const Rect connections{272, 52, w - 286, (scope.h - 10) * 0.5f};
    const float middle = connections.y + connections.h + 10;
    const Rect permissions{272, middle, 181, connections.h};
    const Rect model{463, middle, w - 477, connections.h};
    const Rect history{14, h - 118, 348, 104};
    const Rect controls{372, history.y, w - 386, history.h};
    const auto heading = [&](Rect r, Tab tab) {
        cl.text({r.x + 16, r.y + 11, r.w - 32, 26}, dashboard_title(lang, tab), 18, p.textPrimary, 600);
    };

    const bool selected = s.selected_win >= 0 && s.selected_win < static_cast<int>(s.windows.size());
    const WindowInfo* window = selected ? &s.windows[s.selected_win] : nullptr;
    const auto* screen = selected_display(s);
    const bool scope_selected = s.display_scope ? screen != nullptr : selected;
    const bool preview = share_selected(s) && snap.connected && !snap.paused && !snap.privacy_held && snap.width > 0 && snap.height > 0 &&
        snap.last_preview_bgra.size() / 4 / static_cast<size_t>(snap.height) >= static_cast<size_t>(snap.width);
    const std::string target = s.display_scope
        ? (screen ? display_label(lang, *screen, static_cast<size_t>(s.selected_display))
                  : tr(lang, "未选择显示器", "No display selected"))
        : snap.connected && !snap.target_app.empty() ? snap.target_app
        : window && !window->app_name.empty() ? window->app_name
        : window ? tr(lang, "所选窗口", "Selected window")
        : tr(lang, "未选择应用", "No app selected");

    dashboard_tile(cl, s, p, scope);
    const Rect scope_main{scope.x, scope.y, scope.w, scope.h - 57};
    add_hit(s, scope_main, dashboard_tab_hit(Tab::Permissions));
    cl.text({scope.x + 16, scope.y + 10, 149, 26}, tr(lang, "共享范围", "Sharing Scope"), 18, p.textPrimary, 600);
    const char* mode = s.display_scope ? tr(lang, "整屏", "Display")
                     : s.mode == "dry-run" ? tr(lang, "模拟", "Dry run")
                     : s.mode == "auto" ? tr(lang, "自动", "Auto")
                     : s.mode == "drive" ? tr(lang, "前台", "Drive")
                     : s.mode == "guide" ? tr(lang, "引导", "Guide")
                     : tr(lang, "后台", "Background");
    const float chip_w = lang == Lang::Zh ? 45 : (!s.display_scope && s.mode == "background" ? 86 : 62);
    dashboard_chip(cl, p, {scope.x + scope.w - 16 - chip_w, scope.y + 12, chip_w, 24}, mode, p.accentPrimary);

    const Rect image{scope.x + 16, scope.y + 44, scope.w - 32, scope.h - 108};
    if (preview) {
        cl.rect(image, 11, Color::hex(0, 0.40f), 1, Color::hex(0xFFFFFF, 0.30f));
        const float scale = std::min(image.w / snap.width, image.h / snap.height);
        const float width = snap.width * scale;
        const float height = snap.height * scale;
        cl.bgra_image({image.x + (image.w - width) * 0.5f, image.y + (image.h - height) * 0.5f, width, height},
                      snap.last_preview_bgra.data(), snap.width, snap.height, 8, snap.last_seq);
        const float label_w = std::min(image.w - 12, s.main_surf.measure_text(target, 12.5f, 600).width + 32);
        const Rect label{image.x + 6, image.y + image.h - 29, label_w, 23};
        cl.rect(label, 11.5f, Color::hex(0, 0.67f));
        dashboard_window_icon(cl, label.x + 8, label.y + 7, 12, Color::hex(0xFFFFFF), 1);
        cl.text({label.x + 25, label.y, label.w - 31, label.h}, target, 12.5f, Color::hex(0xFFFFFF), 600);
    } else {
        dashboard_window_icon(cl, image.x + 1, image.y + (image.h - 16.5f) * 0.5f, 22, p.accentPrimary, 1.7f);
        const char* hold = tr(lang, "隐私暂停", "Privacy Hold");
        cl.text({image.x + 32, image.y, image.w - 32, image.h}, snap.privacy_held ? hold : target,
                lang == Lang::Zh ? 24.0f : 22.0f, p.textPrimary, 700);
    }

    const bool can_stop = snap.connected && !snap.paused && !snap.privacy_held;
    const bool manage_scope = snap.connected && !can_stop;
    const int action = can_stop ? stop_hit : manage_scope ? dashboard_tab_hit(Tab::Permissions) : share_hit;
    const char* action_label = can_stop ? tr(lang, "暂停操控", "Pause control")
                             : manage_scope ? tr(lang, "管理共享范围", "Manage sharing")
                             : share_selected(s) ? tr(lang, "结束共享", "End sharing")
                             : s.display_scope ? (scope_selected ? tr(lang, "共享显示器", "Share display")
                                                                : tr(lang, "选择显示器", "Choose a display"))
                             : selected ? tr(lang, "连接共享窗口", "Connect window")
                                        : tr(lang, "选择共享应用", "Choose an app");
    const Rect primary_hit{scope.x + 16, scope.y + scope.h - 52, scope.w - 32, 36};
    const float p_ht = s.anim.hover_value(action, primary_hit.contains(s.hover.x, s.hover.y));
    const Rect primary{primary_hit.x, primary_hit.y + s.anim.press_offset(action), primary_hit.w, primary_hit.h};
    cl.shadow(primary, 10, 6.0f + p_ht * 3.0f, Color::hex(0x2563EB, (p.dark ? 0.28f : 0.20f) + p_ht * 0.12f), 2.5f);
    cl.gradient_rect(primary, 10,
                     wpin::app::color_lerp(Color::hex(0x2563EB), Color::hex(0x3B82F6), p_ht),
                     wpin::app::color_lerp(Color::hex(0x1D4ED8), Color::hex(0x2563EB), p_ht));
    constexpr auto white = Color::hex(0xFFFFFF);
    const float action_w = s.main_surf.measure_text(action_label, 14, 600).width;
    const float icon_x = primary.x + (primary.w - action_w - 20) * 0.5f;
    if (can_stop) {
        cl.rect({icon_x + 2, primary.y + 12, 3, 12}, 0.5f, white);
        cl.rect({icon_x + 8, primary.y + 12, 3, 12}, 0.5f, white);
    } else {
        dashboard_window_icon(cl, icon_x, primary.y + 12, 14, white, 1.2f);
    }
    cl.text({icon_x + 20, primary.y, primary.x + primary.w - icon_x - 26, primary.h},
            action_label, 14, white, 600);
    add_hit(s, primary, action);

    dashboard_tile(cl, s, p, connections, dashboard_tab_hit(Tab::Clients));
    heading(connections, Tab::Clients);
    size_t attached = 0;
    const ClientStatus* first = nullptr;
    bool detected = false;
    for (const auto& client : s.clients) {
        detected |= client.detected;
        if (!client.attached || client.conflict) continue;
        ++attached;
        if (!first) first = &client;
    }
    const std::string count = lang == Lang::Zh ? "已接入 " + std::to_string(attached) + " 个"
                                              : std::to_string(attached) + " attached";
    cl.text({connections.x + connections.w - 130, connections.y + 11, 114, 26},
            count, 14, p.textSecondary, 500, 2);
    const std::string summary = first
        ? first->display_name + (attached > 1 ? "  +" + std::to_string(attached - 1) : "")
        : detected ? tr(lang, "接入客户端", "Connect a client") : tr(lang, "查找客户端", "Find a client");
    const float summary_w = std::min(connections.w - 117, s.main_surf.measure_text(summary, 15, 500).width + 3);
    const float summary_x = connections.x + connections.w - 16 - summary_w;
    const float chip_y = connections.y + connections.h - 38;
    dashboard_chip(cl, p, {connections.x + 16, chip_y, 47, 24}, "MCP", p.textPrimary);
    const float dash_end = summary_x - (first ? 23 : 9);
    const Color dash = Color::rgba(p.accentPrimary.r, p.accentPrimary.g, p.accentPrimary.b, 0.42f);
    for (float x = connections.x + 72; x + 3 <= dash_end; x += 6) {
        cl.line({x, chip_y + 12}, {x + 3, chip_y + 12}, 1.2f, dash);
    }
    if (first) cl.circle(summary_x - 13, chip_y + 12, 4, p.success);
    cl.text({summary_x, chip_y, summary_w, 24}, summary, 15, p.textPrimary, 500);

    dashboard_tile(cl, s, p, permissions, dashboard_tab_hit(Tab::Permissions));
    cl.text({permissions.x + 16, permissions.y + 11, permissions.w - 66, 26},
            dashboard_title(lang, Tab::Permissions), 18, p.textPrimary, 600);
    const bool capture_allowed = preview;
    const bool input_allowed = can_stop && (s.active_display ||
        (window && !window->elevated && s.mode != "dry-run" && s.mode != "guide"));
    const int active = (capture_allowed ? 1 : 0) + (input_allowed ? 1 : 0);
    cl.text({permissions.x + permissions.w - 44, permissions.y + 11, 28, 26},
            std::to_string(active) + "/2", 14, active == 2 ? p.success : p.warning, 600, 2);
    const auto grant = [&](float x, float y, const char* label, bool enabled) {
        const Color color = enabled ? p.success : p.warning;
        cl.circle(x + 5.5f, y + 8, 5, enabled ? color : Color::hex(0, 0), 1, color);
        if (enabled) {
            const Color check = Color::hex(p.dark ? 0x132E4A : 0xFFFFFF);
            cl.line({x + 3, y + 8}, {x + 4.7f, y + 9.7f}, 1, check);
            cl.line({x + 4.7f, y + 9.7f}, {x + 8, y + 6.4f}, 1, check);
        } else {
            cl.line({x + 5.5f, y + 5.1f}, {x + 5.5f, y + 8}, 1, color);
            cl.circle(x + 5.5f, y + 10.1f, 0.65f, color);
        }
        cl.text({x + 15, y, 93, 16}, label, 12, p.textSecondary, 500);
    };
    const float grant_y = permissions.y + permissions.h - 31;
    grant(permissions.x + 16, lang == Lang::Zh ? grant_y : grant_y - 17,
          tr(lang, "输入控制", "Input control"), input_allowed);
    grant(permissions.x + (lang == Lang::Zh ? 90 : 16), grant_y,
          tr(lang, "窗口捕获", "Capture"), capture_allowed);

    dashboard_tile(cl, s, p, model, dashboard_tab_hit(Tab::Models));
    heading(model, Tab::Models);
    const float model_y = model.y + model.h - 55;
    const auto provider_count = static_cast<int>(sizeof(kProviders) / sizeof(kProviders[0]));
    const bool local_provider = s.provider_idx >= 0 && s.provider_idx < provider_count;
    const char* provider = local_provider ? kProviderNames[s.provider_idx] : "MCP";
    const std::string model_label = !local_provider ? std::string(tr(lang, "由客户端选择", "Client managed"))
        : !s.model_name.empty() ? s.model_name
                                : std::string(tr(lang, "默认模型", "Default model"));
    cl.text({model.x + 16, model_y, model.w - 32, 19}, provider, 13, p.textSecondary, 500);
    cl.text({model.x + 16, model_y + 20, model.w - 32, 21}, model_label, 15, p.textPrimary, 600, 0, false, true);

    dashboard_tile(cl, s, p, history, dashboard_tab_hit(Tab::History));
    cl.text({history.x + 16, history.y + 25, 177, 26}, dashboard_title(lang, Tab::History), 18, p.textPrimary, 600);
    const std::string today = lang == Lang::Zh ? "今日 " + std::to_string(s.history_daily[6]) + " 次"
                                               : "Today: " + std::to_string(s.history_daily[6]);
    cl.text({history.x + 16, history.y + 54, 177, 24}, today, 14, p.textSecondary);
    const int peak = std::max(1, *std::max_element(s.history_daily.begin(), s.history_daily.end()));
    for (size_t i = 0; i < s.history_daily.size(); ++i) {
        const int day = s.history_daily[i];
        const float raw_h = day > 0 ? 6.0f + (34.0f * day) / peak : 3.0f;
        const float stagger = s.anim.enabled
            ? wpin::app::ease_out_quint((s.anim.home_bars_t - static_cast<float>(i) * 0.055f) / 0.62f)
            : 1.0f;
        const float bar_h = std::max(2.0f, raw_h * stagger);
        const Color fill = day == 0 ? p.cardBorder : i == 6 ? p.accentPrimary
            : Color::rgba(p.accentPrimary.r, p.accentPrimary.g, p.accentPrimary.b, 0.32f);
        cl.rect({history.x + history.w - 122 + 16.0f * i, history.y + 72 - bar_h, 10, bar_h},
                std::min(3.8f, bar_h * 0.5f), fill);
    }

    dashboard_tile(cl, s, p, controls, dashboard_tab_hit(Tab::Experience));
    cl.text({controls.x + 16, controls.y + 25, 144, 26}, dashboard_title(lang, Tab::Experience), 18, p.textPrimary, 600);
    cl.text({controls.x + 16, controls.y + 54, 144, 24}, tr(lang, "快速停止", "Quick stop"), 14, p.textSecondary);
    dashboard_chip(cl, p, {controls.x + controls.w - 80, controls.y + 40, 64, 24}, "Esc × 2", p.textPrimary);
}
