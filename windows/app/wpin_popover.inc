struct PopoverMessage {
    std::string_view text;
    bool live = false;
    bool notice = false;
};

PopoverMessage popover_message(const AppState& s, const SessionSnapshot& snap) {
    if (!s.live_local_note.empty()) return {s.live_local_note, true, true};
    if (!s.visual_local_note.empty()) return {s.visual_local_note, false, true};
    if (!snap.live_note.empty()) return {snap.live_note, true, true};
    if (!snap.visual_note.empty() && !snap.visual_ready) return {snap.visual_note, false, true};
    if (!snap.live_transcript.empty()) return {snap.live_transcript, true, false};
    if (s.answer_dismissed) return {};
    return {s.latest_answer, false, false};
}

int popover_height(const AppState& s, const SessionSnapshot& snap) {
    if (!s.popover_details) return kPopoverShort;
    int height = 337;
    if (!popover_message(s, snap).text.empty()) height += 70;
    if (!s.current_task.empty()) height += 56;
    if (!s.history.empty()) height += 98;
    return std::min(kPopoverTall, height);
}

COLORREF native_color(Color c) {
    return RGB(std::lround(c.r * 255), std::lround(c.g * 255), std::lround(c.b * 255));
}

bool has_text(std::string_view text) {
    return text.find_first_not_of(" \t\r\n") != std::string_view::npos;
}

void panel_button(CommandList& cl, AppState& s, std::vector<HitBox>& hits, Point hover, const ThemePalette& p,
                  Rect r, std::string_view label, int id, bool selected = false) {
    const bool enabled = id > 0;
    const bool hov = enabled && r.contains(hover.x, hover.y);
    const float ht = enabled ? s.anim.pop_hover_value(id, hov) : 0.0f;
    const float po = enabled ? s.anim.pop_press_offset(id) : 0.0f;
    const Rect draw_r{r.x, r.y + po, r.w, r.h};
    const float rad = std::min(10.0f, r.h * 0.5f);
    if (selected) {
        Color top = wpin::app::color_lerp(Color::hex(p.dark ? 0x3B82F6 : 0x2563EB), Color::hex(0x60A5FA), ht * 0.30f);
        Color bot = wpin::app::color_lerp(Color::hex(p.dark ? 0x2563EB : 0x1D4ED8), Color::hex(0x2563EB), ht * 0.30f);
        if (!enabled) { top.a *= 0.45f; bot.a *= 0.45f; }
        else if (ht > 0.01f) cl.shadow(draw_r, rad, 3.0f + ht * 2.0f, Color::rgba(top.r, top.g, top.b, 0.22f * ht), 1.5f);
        cl.gradient_rect(draw_r, rad, top, bot);
        cl.text(draw_r.inset(4, 0), label, 12, Color::rgba(1, 1, 1, enabled ? 0.98f : 0.72f), 600, 1);
    } else {
        const Color base_fill = p.dark ? Color::hex(0x1E293B) : Color::hex(0xF1F5F9);
        const Color hov_fill = p.dark ? Color::hex(0x283548) : Color::hex(0xE2E8F0);
        Color fill = wpin::app::color_lerp(base_fill, hov_fill, ht);
        Color border = wpin::app::color_lerp(p.cardBorder, p.accentPrimary, ht);
        Color ink = p.dark ? Color::hex(0xE2E8F0) : Color::hex(0x334155);
        if (!enabled) {
            fill = Color::rgba(fill.r, fill.g, fill.b, 0.48f);
            border.a *= 0.50f;
            ink.a *= 0.42f;
        }
        cl.rect(draw_r, rad, fill, 1, border);
        cl.text(draw_r.inset(4, 0), label, 12, ink, 550, 1);
    }
    if (enabled) hits.push_back({r, id});
}

void toolbar_glyph(CommandList& cl, float x, float y, int id, Color ink) {
    if (id == 911) {
        cl.circle(x, y, 5.5f, Color::rgba(0, 0, 0, 0), 1.2f, ink);
        cl.line({x, y}, {x, y - 3}, 1.2f, ink);
        cl.line({x, y}, {x + 3, y + 1}, 1.2f, ink);
    } else if (id == 912) {
        cl.circle(x, y, 5.2f, Color::rgba(0, 0, 0, 0), 1.3f, ink);
        cl.circle(x, y, 2.0f, ink);
        for (int i = 0; i < 8; ++i) {
            const float angle = 0.7853982f * i;
            const float dx = std::cos(angle), dy = std::sin(angle);
            cl.line({x + dx * 5.1f, y + dy * 5.1f}, {x + dx * 7, y + dy * 7}, 1.4f, ink);
        }
    } else {
        cl.line({x - 4, y - 4}, {x + 4, y + 4}, 1.4f, ink);
        cl.line({x - 4, y + 4}, {x + 4, y - 4}, 1.4f, ink);
    }
}

constexpr Rect kComposerRect{62, 69, 244, 22};

void build_popover(AppState& s, CommandList& cl, const SessionSnapshot& snap, float h) {
    auto& hits = s.popover_hits;
    hits.clear();
    const auto p = dashboard_palette(s.dark_effective);
    const auto L = s.lang;
    cl.settings_background({0, 0, kPopoverW, h}, p.dark);
    cl.rect({0.5f, 0.5f, kPopoverW - 1.0f, h - 1}, 23, Color::rgba(0, 0, 0, 0), 1, p.cardBorder);
    cl.wingpin_pointer(17, 19, 0.58f, PointerState::Idle, Color::hex(0x5AE6FE), Color::hex(0x2977F2));
    cl.text({43, 12, 105, 34}, "Wingpin", 20, p.textPrimary, 700);

    const bool live_busy = snap.live_active || snap.live_connecting;
    const char* label = snap.paused ? tr(L, "已停止", "Stopped")
        : !snap.connected ? tr(L, "待机", "Standby")
        : snap.live_active ? tr(L, "实时", "Live")
        : snap.live_connecting ? tr(L, "连接中", "Starting")
        : s.voice_listening ? tr(L, "聆听中", "Listening")
        : !s.pending_question_id.empty() ? tr(L, "等待回复", "Waiting")
        : s.current_state == "active" ? tr(L, "执行中", "Working") : tr(L, "就绪", "Ready");
    const Color dot = snap.paused ? p.warning : snap.connected ? p.success : p.textMuted;
    cl.rect({149, 15, 95, 27}, 13, p.cardFill, 1, p.cardBorder);
    if (s.anim.enabled && snap.connected && !snap.paused) {
        const float pulse = 0.5f + 0.5f * std::sin(s.anim.pulse_phase);
        cl.circle(161, 28.5f, 3.8f + pulse * 3.8f, Color::rgba(dot.r, dot.g, dot.b, 0.28f * (1.0f - pulse * 0.65f)));
    }
    cl.circle(161, 28.5f, 3.3f, dot);
    cl.text({172, 15, 55, 27}, label, 12, p.textPrimary, 650);
    const float v = s.popover_details ? -1.0f : 1.0f;
    cl.line({225, 28 - v * 2}, {229, 28 + v * 2}, 1.3f, p.textSecondary);
    cl.line({229, 28 + v * 2}, {233, 28 - v * 2}, 1.3f, p.textSecondary);
    hits.push_back({{149, 15, 95, 27}, 910});
    for (int i = 0; i < 3; ++i) {
        const Rect r{250.0f + 32 * i, 15, 28, 28};
        panel_button(cl, s, hits, s.popover_hover, p, r, "", 911 + i);
        toolbar_glyph(cl, r.x + 14, r.y + 14, 911 + i, p.accentPrimary);
    }

    const Rect composer_card{14, 56, 332, 49};
    const bool comp_focused = s.composer_edit && GetFocus() == s.composer_edit;
    cl.shadow(composer_card, 16, 6.0f, p.shadow, 2.0f);
    cl.rect(composer_card, 16, p.cardFill, comp_focused ? 1.5f : 1.0f,
            comp_focused ? p.accentPrimary : p.cardBorder);
    if (snap.paused) {
        panel_button(cl, s, hits, s.popover_hover, p, {21, 64, 318, 32},
                     tr(L, "允许新操作", "Allow new actions"), 915);
    } else if (live_busy) {
        cl.text({25, 62, 202, 36}, snap.live_active ? tr(L, "实时麦克风已开启", "Live microphone on")
                                                   : tr(L, "正在连接实时模型", "Connecting to live model"),
                13, p.textPrimary, 600);
        panel_button(cl, s, hits, s.popover_hover, p, {228, 65, 105, 30}, tr(L, "停止实时", "Stop Live"), kToggleLive);
    } else {
        const Rect voice{22, 65, 31, 31};
        panel_button(cl, s, hits, s.popover_hover, p, voice, "", 916, s.voice_listening);
        const Color wave = s.voice_listening ? Color::hex(0xFFFFFF) : p.accentPrimary;
        for (int i = 0; i < 5; ++i) {
            const float x = 30.5f + i * 3.5f, bar = 2.0f + (2 - std::abs(2 - i)) * 1.7f;
            cl.line({x, 80.5f - bar}, {x, 80.5f + bar}, 1.65f, wave);
        }
        if (!s.composer_edit || !IsWindowVisible(s.composer_edit)) {
            const auto* placeholder = snap.visual_enabled ? tr(L, "输入视觉任务…", "Enter a visual task…")
                                                        : tr(L, "输入任务…", "Enter a task…");
            const std::string_view value = s.task_draft.empty() ? std::string_view(placeholder) : std::string_view(s.task_draft);
            cl.text(kComposerRect, value, 14, s.task_draft.empty() ? p.textMuted : p.textPrimary, 500);
        }
        panel_button(cl, s, hits, s.popover_hover, p, {313, 68, 26, 26}, "↑",
                     has_text(s.task_draft) ? 917 : 0, has_text(s.task_draft));
    }

    if (!s.popover_details) return;
    cl.shadow({14, 116, 332, 92}, 14, 6.0f, p.shadow, 2.0f);
    cl.rect({14, 116, 332, 92}, 14, p.cardFill, 1, p.cardBorder);
    const char* values[] = {"dry-run", "auto", "background", "drive", "guide"};
    const char* zh[] = {"模拟", "自动", "后台", "前台", "引导"};
    const char* en[] = {"Test", "Auto", "Back", "Drive", "Guide"};
    for (int i = 0; i < 5; ++i) {
        panel_button(cl, s, hits, s.popover_hover, p, {22.0f + i * 64, 124, 60, 28},
                     tr(L, zh[i], en[i]), s.display_scope ? 0 : 210 + i,
                     s.display_scope ? i == 3 : s.mode == values[i]);
    }
    if (s.display_scope) {
        cl.text({26, 153, 200, 12}, tr(L, "整屏共享固定前台模式", "Display uses Drive mode"),
                9.5f, p.warning, 500, 0);
    }
    cl.text({26, s.display_scope ? 166.0f : 160.0f, 188, s.display_scope ? 28.0f : 34.0f},
            snap.connected ? snap.target_app : tr(L, "选择共享范围 ›", "Choose sharing scope ›"),
            12.5f, p.accentPrimary, 650);
    hits.push_back({{21, 157, 196, 37}, 106});
    panel_button(cl, s, hits, s.popover_hover, p, {228, 162, 104, 28},
                 tr(L, "紧急停止", "Stop (Esc×2)"), snap.connected ? 203 : 0);

    cl.shadow({14, 216, 332, 111}, 14, 6.0f, p.shadow, 2.0f);
    cl.rect({14, 216, 332, 111}, 14, p.cardFill, 1, p.cardBorder);
    const auto& live_model = kLiveModels[s.live_model_idx];
    const auto* live_status = snap.live_active ? tr(L, "已连接", "Connected")
                            : snap.live_connecting ? tr(L, "正在连接", "Connecting")
                            : snap.connected && !snap.live_allowed ? tr(L, "会话不支持", "Unavailable in this session")
                            : s.active_display ? tr(L, "仅限单窗口", "Window sharing only")
                                               : tr(L, "已关闭", "Off");
    const std::string live_detail = std::string(live_model.name) + " · " + live_status;
    cl.text({26, 219, 230, 19}, tr(L, "实时协作", "Live collaboration"), 13, p.textPrimary, 650);
    cl.text({26, 238, 225, 15}, live_detail, 11.5f, snap.live_active ? p.success : p.textSecondary, 500);
    panel_button(cl, s, hits, s.popover_hover, p, {252, 224, 82, 25},
                 live_busy ? tr(L, "停止", "Stop") : tr(L, "开启", "Start"),
                 kToggleLive, live_busy);
    cl.text({26, 255, 230, 19}, tr(L, "实时视觉控制", "Realtime visual control"), 13, p.textPrimary, 650);
    std::string visual_status = snap.visual_enabled ? (snap.visual_ready ? tr(L, "后台就绪", "Ready in background")
                                          : tr(L, "等待新画面", "Waiting for a fresh frame"))
                               : s.active_display ? tr(L, "仅限单窗口", "Window sharing only")
                               : s.mode != "background" ? tr(L, "仅限后台模式", "Background mode only")
                               : tr(L, "已关闭", "Off");
    if (snap.visual_ready && snap.visual_verified_frames)
        visual_status += tr(L, " · 已验证 ", " · Verified frames ") + std::to_string(snap.visual_verified_frames);
    cl.text({26, 274, 225, 15}, visual_status, 11.5f, snap.visual_ready ? p.success : p.textSecondary, 500);
    panel_button(cl, s, hits, s.popover_hover, p, {252, 259, 82, 25},
                 snap.visual_enabled ? tr(L, "关闭", "Turn off") : tr(L, "开启", "Enable"),
                 kToggleVisual, snap.visual_enabled);
    const auto mic_label = s.live_mic_label.empty() ? std::string(tr(L, "选择麦克风 ▾", "Choose microphone ▾"))
                                                  : s.live_mic_label + " ▾";
    panel_button(cl, s, hits, s.popover_hover, p, {25, 294, 170, 25}, mic_label, live_busy ? 0 : kChooseLiveMic);
    panel_button(cl, s, hits, s.popover_hover, p, {202, 294, 132, 25},
                 s.live_playback ? tr(L, "语音答复：开", "Voice playback on")
                                 : tr(L, "语音答复：关", "Voice playback off"),
                 live_busy ? 0 : kToggleLivePlayback, s.live_playback);

    float y = 337;
    if (const auto message = popover_message(s, snap); !message.text.empty()) {
        cl.rect({14, y, 332, 62}, 17, p.cardFill, 1, p.cardBorder);
        const char* title = message.notice ? tr(L, "状态提示", "Status")
                          : message.live ? tr(L, "实时答复", "Live reply") : tr(L, "答复", "Answer");
        cl.text({26, y + 5, 234, 20}, title, 12, message.notice ? p.warning : p.accentPrimary, 650);
        cl.text({26, y + 24, 302, 32}, message.text, 12, p.textPrimary, 500, 0, true);
        if (!message.notice)
            panel_button(cl, s, hits, s.popover_hover, p, {244, y + 5, 58, 22}, tr(L, "复制", "Copy"), 918);
        panel_button(cl, s, hits, s.popover_hover, p, {308, y + 5, 26, 22}, "×", kDismissAnswer);
        y += 70;
    }
    if (!s.current_task.empty()) {
        cl.rect({14, y, 332, 49}, 17, p.cardFill, 1, p.cardBorder);
        cl.text({26, y + 3, 306, 20}, tr(L, "当前任务", "Current task"), 12, p.accentPrimary, 650);
        cl.text({26, y + 23, 300, 20}, s.current_task, 12, p.textPrimary, 500);
        y += 56;
    }
    if (!s.history.empty()) {
        cl.rect({14, y, 332, 84}, 17, p.cardFill, 1, p.cardBorder);
        cl.text({26, y + 4, 250, 20}, tr(L, "最近记录", "Recent tasks"), 12, p.accentPrimary, 650);
        for (size_t i = 0; i < std::min<size_t>(3, s.history.size()); ++i) {
            const std::string_view row = s.history[i];
            const auto newline = row.find('\n');
            cl.text({26, y + 24 + 17 * static_cast<float>(i), 307, 17},
                    newline == std::string_view::npos ? row : row.substr(newline + 1),
                    11.5f, p.textPrimary, 500);
        }
        hits.push_back({{14, y, 332, 84}, 911});
    }
}

constexpr int kReplyW = 310;
constexpr int kReplyH = 150;
constexpr Rect kReplyEditRect{20, 97, 204, 33};

void build_reply(AppState& s, CommandList& cl) {
    const auto p = dashboard_palette(s.dark_effective);
    s.reply_hits.clear();
    cl.settings_background({0, 0, kReplyW, kReplyH}, p.dark);
    cl.rect({0.5f, 0.5f, kReplyW - 1.0f, kReplyH - 1.0f}, 19,
            Color::rgba(0, 0, 0, 0), 1, p.cardBorder);
    cl.text({16, 9, 238, 24}, tr(s.lang, "Wingpin 提问", "Wingpin asks"), 14, p.accentPrimary, 700);
    panel_button(cl, s, s.reply_hits, s.reply_hover, p, {271, 9, 26, 25}, "×", 921);
    cl.text({16, 35, 277, 49}, s.pending_question_text, 13, p.textPrimary, 500, 0, true);
    cl.rect({14, 91, 281, 45}, 14, p.cardFill, 1, p.cardBorder);
    if (!s.reply_edit || !IsWindowVisible(s.reply_edit))
        cl.text(kReplyEditRect, tr(s.lang, "输入回复…", "Enter a reply…"), 13, p.textMuted, 500);
    panel_button(cl, s, s.reply_hits, s.reply_hover, p, {230, 99, 59, 28}, tr(s.lang, "发送", "Send"), 922);
}
