constexpr float kPageInset = 18.0f;
constexpr int kHistoryDetailLinesPerPage = 10;

Rect dashboard_history_edit_rect(float) { return {42, 95, 206, 24}; }
Rect dashboard_model_edit_rect(float) { return {165, 238, 241, 23}; }
Rect dashboard_credential_edit_rect(bool realtime) { return {165, realtime ? 349.0f : 271.0f, 241, 23}; }

int dashboard_page_count(size_t count, int page_size) {
    return std::max(1, static_cast<int>((count + page_size - 1) / page_size));
}

std::vector<int> dashboard_history_matches(const AppState& s) {
    auto query = ecu::win::wide(s.history_search);
    const auto first = query.find_first_not_of(L" \r\n\t");
    if (first == std::wstring::npos) {
        query.clear();
    } else {
        query = query.substr(first, query.find_last_not_of(L" \r\n\t") - first + 1);
    }
    std::vector<int> matches;
    for (size_t i = 0; i < s.history.size(); ++i) {
        if (query.empty()) {
            matches.push_back(static_cast<int>(i));
            continue;
        }
        const auto record = ecu::win::wide(s.history[i]);
        if (FindNLSStringEx(LOCALE_NAME_INVARIANT, FIND_FROMSTART | NORM_IGNORECASE,
                            record.data(), static_cast<int>(record.size()),
                            query.data(), static_cast<int>(query.size()), nullptr, nullptr, nullptr, 0) >= 0)
            matches.push_back(static_cast<int>(i));
    }
    return matches;
}

void dashboard_page_card(CommandList& cl, const ThemePalette& p, Rect r) {
    cl.shadow(r, 14, 6.0f, p.shadow, 2.0f);
    cl.rect(r, 14, p.cardFill, 1, p.cardBorder);
}

Color dashboard_page_accent(const ThemePalette& p) {
    return p.dark ? Color::hex(0x93DFFF) : Color::hex(0x07549A);
}

void dashboard_icon(CommandList& cl, float x, float y, const char* glyph, Color color) {
    cl.text({x, y, 22, 22}, glyph, 15, color, 600, 1);
}

void dashboard_card_heading(CommandList& cl, const ThemePalette& p, Rect r, const char* glyph, const char* title) {
    dashboard_icon(cl, r.x + 11, r.y + 11, glyph, dashboard_page_accent(p));
    cl.text({r.x + 40, r.y + 8, r.w - 51, 28}, title, 15, p.textPrimary, 650);
}

void dashboard_state(CommandList& cl, Rect r, const char* label, Color color) {
    cl.circle(r.x + 4, r.y + r.h * 0.5f, 3.0f, color);
    cl.text({r.x + 13, r.y, r.w - 13, r.h}, label, 12, color, 550);
}

void dashboard_pager(AppState& s, CommandList& cl, const ThemePalette& p,
                     float right, float y, int page, int pages, int back_id, int next_id) {
    if (pages <= 1) return;
    const std::string count = std::to_string(page + 1) + " / " + std::to_string(pages);
    draw_pill(cl, s, p, {right - 126, y, 28, 26}, "‹", false, page > 0 ? back_id : 0);
    cl.text({right - 97, y, 68, 26}, count, 12, p.textSecondary, 550, 1);
    draw_pill(cl, s, p, {right - 28, y, 28, 26}, "›", false, page + 1 < pages ? next_id : 0);
}

void draw_dashboard_clients(AppState& s, CommandList& cl, const ThemePalette& p, float w) {
    const Lang L = s.lang;
    const float right = w - kPageInset;
    const float gap = 10;
    const float card_w = (right - kPageInset - gap) * 0.5f;
    cl.text({kPageInset, 87, w - 290, 30}, tr(L, "MCP 客户端", "MCP clients"), 15, p.textPrimary, 650);
    draw_pill(cl, s, p, {right - 239, 87, 110, 30}, tr(L, "复制诊断", "Copy diagnostics"), false, kCopyDiagnostics);
    draw_pill(cl, s, p, {right - 120, 87, 120, 30}, tr(L, "重新扫描", "Rescan"), false, 510);

    if (s.clients.empty()) {
        cl.text({kPageInset, 122, right - kPageInset, 245},
                tr(L, "尚未扫描客户端", "Clients have not been scanned"),
                15, p.textSecondary, 500, 1);
        return;
    }
    for (int i = 0; i < static_cast<int>(s.clients.size()) && i < 8; ++i) {
        const auto& client = s.clients[i];
        const Rect r{kPageInset + (i % 2) * (card_w + gap), 126.0f + (i / 2) * 63.0f, card_w, 55};
        dashboard_page_card(cl, p, r);
        const Rect icon{r.x + 10, r.y + 11, 32, 32};
        const Color accent = dashboard_page_accent(p);
        Color icon_surface = accent;
        icon_surface.a = 0.12f;
        cl.rect(icon, 9, icon_surface);
        cl.text(icon, ">_", 13, accent, 650, 1);
        cl.text({r.x + 51, r.y + 5, r.w - 145, 25}, client.display_name, 14, p.textPrimary, 650);

        const char* status = tr(L, "未检测到", "Not detected");
        Color tone = p.textMuted;
        if (client.conflict) {
            status = tr(L, "配置冲突", "Config conflict");
            tone = p.warning;
        } else if (client.attached) {
            status = tr(L, "已接入", "Attached");
            tone = p.success;
        } else if (client.detected) {
            status = tr(L, "可接入", "Available");
            tone = p.textSecondary;
        }
        dashboard_state(cl, {r.x + 51, r.y + 29, r.w - 146, 18}, status, tone);

        if (client.detected && !client.conflict) {
            draw_pill(cl, s, p, {r.x + r.w - 84, r.y + 13, 74, 29},
                      client.attached ? tr(L, "断开", "Detach") : tr(L, "接入", "Attach"),
                      false, 500 + i);
        }
    }
}

void dashboard_language_tile(AppState& s, CommandList& cl, const ThemePalette& p, Rect r) {
    dashboard_page_card(cl, p, r);
    dashboard_card_heading(cl, p, r, "◎", tr(s.lang, "界面语言", "Language"));
    draw_pill(cl, s, p, {r.x + 13, r.y + 51, 64, 29}, "中文", s.lang == Lang::Zh,
              s.lang == Lang::Zh ? 0 : 901);
    draw_pill(cl, s, p, {r.x + 84, r.y + 51, 76, 29}, "English", s.lang == Lang::En,
              s.lang == Lang::En ? 0 : 901);
}

void dashboard_switch_tile(AppState& s, CommandList& cl, const ThemePalette& p, Rect r, const char* glyph,
                           const char* title, bool on, int id) {
    dashboard_page_card(cl, p, r);
    dashboard_card_heading(cl, p, r, glyph, title);
    draw_toggle(cl, s, p, {r.x + 13, r.y + 47, r.w - 26, 35},
                on ? tr(s.lang, "已开启", "On") : tr(s.lang, "已关闭", "Off"), on, id);
}

void draw_dashboard_experience(AppState& s, CommandList& cl, const ThemePalette& p,
                               const SessionSnapshot& snap, float w) {
    const Lang L = s.lang;
    const float content_w = w - 2 * kPageInset;
    const float tile_w = (content_w - 20) / 3;
    const float x0 = kPageInset;
    const float x1 = x0 + tile_w + 10;
    const float x2 = x1 + tile_w + 10;
    constexpr float segment_w = 102;
    constexpr float tabs_w = 4 * segment_w + 6;
    const float tabs_x = (w - tabs_w) * 0.5f;
    dashboard_page_card(cl, p, {tabs_x, 87, tabs_w, 34});
    const char* labels[] = {tr(L, "常用", "General"), tr(L, "高级设置", "Advanced"),
                            tr(L, "录制", "Recording"), tr(L, "快捷键", "Shortcuts")};
    for (int i = 0; i < 4; ++i) {
        draw_pill(cl, s, p, {tabs_x + 3 + i * segment_w, 90, segment_w, 28}, labels[i],
                  s.experience_deck == i, 430 + i);
    }

    if (s.experience_deck == 3) {
        const float card_w = (content_w - 10) * 0.5f;
        const char* icons[] = {"▣", "⌨", "■", "◉"};
        for (size_t i = 0; i < kShortcuts.size(); ++i) {
            const auto& spec = kShortcuts[i];
            const auto& shortcut = s.shortcuts[i];
            const bool editing = s.shortcut_edit == static_cast<int>(i);
            const Rect card{x0 + static_cast<float>(i % 2) * (card_w + 10),
                            135 + static_cast<float>(i / 2) * 107, card_w, 97};
            dashboard_page_card(cl, p, card);
            dashboard_card_heading(cl, p, card, icons[i], tr(L, spec.label_zh, spec.label_en));
            const std::string chord = editing ? tr(L, "按下组合键 · Esc 取消", "Press a shortcut · Esc cancels")
                                              : shortcut_chord_name(shortcut.chord);
            cl.text({card.x + 16, card.y + 35, card.w - 32, 22}, chord, 13, p.textPrimary, 600);
            const bool failed = shortcut.error != ERROR_SUCCESS;
            const char* state = shortcut.error == ERROR_HOTKEY_ALREADY_REGISTERED
                ? tr(L, "已被占用", "In use")
                : shortcut.error == ERROR_INVALID_PARAMETER
                    ? tr(L, "组合键不可用", "Invalid shortcut")
                    : failed ? tr(L, "无法注册", "Unavailable")
                    : shortcut.registered_id ? tr(L, "已启用", "Enabled") : tr(L, "未启用", "Off");
            cl.text({card.x + 16, card.y + 62, card.w - 163, 22}, state, 12,
                    failed ? p.warning : p.textSecondary, 500);
            draw_pill(cl, s, p, {card.x + card.w - 141, card.y + 59, 62, 29},
                      editing ? tr(L, "取消", "Cancel") : tr(L, "更改", "Change"), editing,
                      kShortcutEditBase + static_cast<int>(i));
            draw_pill(cl, s, p, {card.x + card.w - 73, card.y + 59, 58, 29},
                      shortcut.enabled ? tr(L, "关闭", "Turn off") : tr(L, "启用", "Enable"),
                      shortcut.enabled && shortcut.registered_id, kShortcutToggleBase + static_cast<int>(i));
        }
        cl.text({x0 + 2, 353, content_w - 4, 26},
                tr(L, "连按两次 Esc 也可急停。按住说话仅填入本地草稿。",
                      "Esc twice also stops control. Hold to talk fills the local draft."),
                12, p.textSecondary, 500);
        return;
    }

    if (s.experience_deck == 1) {
        dashboard_switch_tile(s, cl, p, {x0, 135, tile_w, 94}, "≋", tr(L, "滑动尾迹", "Pointer trail"), s.show_trail, 411);
        const Rect sparks{x1, 135, tile_w * 2 + 10, 94};
        dashboard_page_card(cl, p, sparks);
        dashboard_card_heading(cl, p, sparks, "✧", tr(L, "点击特效", "Click effects"));
        const char* spark_labels[] = {
            tr(L, "光环与碎光", "Ring & sparks"),
            tr(L, "轻量", "Subtle"),
            tr(L, "关闭", "Off"),
        };
        const float sw = (sparks.w - 38) / 3;
        for (int i = 0; i < 3; ++i) {
            draw_pill(cl, s, p, {sparks.x + 13 + i * (sw + 6), 184, sw, 32},
                      spark_labels[i], static_cast<int>(s.spark_level) == i, 415 + i);
        }

        const Rect modes{x0, 241, content_w, 66};
        dashboard_page_card(cl, p, modes);
        dashboard_icon(cl, modes.x + 11, modes.y + 22, "▤", dashboard_page_accent(p));
        cl.text({modes.x + 40, modes.y + (s.display_scope ? 10.0f : 16.0f), 90, 34},
                tr(L, "操作模式", "Mode"), 14, p.textPrimary, 650);
        if (s.display_scope) {
            cl.text({modes.x + 40, modes.y + 39, 100, 18},
                    tr(L, "整屏固定前台", "Display uses Drive"), 11, p.warning, 500);
        }
        const char* mode_values[] = {"dry-run", "auto", "background", "drive", "guide"};
        const char* mode_labels[] = {tr(L, "模拟", "Dry run"), tr(L, "自动", "Auto"),
                                     tr(L, "后台", "Background"), tr(L, "前台", "Foreground"),
                                     tr(L, "引导", "Guide")};
        const float mode_w = (modes.w - 164) / 5;
        for (int i = 0; i < 5; ++i) {
            draw_pill(cl, s, p, {modes.x + 126 + i * (mode_w + 6), modes.y + 17, mode_w, 32},
                      mode_labels[i], s.display_scope ? i == 3 : s.mode == mode_values[i],
                      s.display_scope ? 0 : 210 + i);
        }

        const Rect edge{x0, 319, 174, 59};
        dashboard_page_card(cl, p, edge);
        draw_toggle(cl, s, p, {edge.x + 11, edge.y + 14, edge.w - 22, 31},
                    tr(L, "渐变屏幕边缘", "Gradient edge"), s.edge_glow, 414);

        const Rect retry{x0 + 184, 319, 146, 59};
        dashboard_page_card(cl, p, retry);
        cl.text({retry.x + 12, retry.y + 5, retry.w - 24, 20},
                tr(L, "连续失败上限", "Failure limit"), 12, p.textPrimary, 650);
        draw_pill(cl, s, p, {retry.x + 12, retry.y + 28, 34, 24}, "−", false, 321);
        cl.text({retry.x + 50, retry.y + 28, 46, 24}, std::to_string(s.max_refusals), 13.5f, p.textPrimary, 650, 1);
        draw_pill(cl, s, p, {retry.x + 100, retry.y + 28, 34, 24}, "+", false, 322);

        const Rect latency{x0 + 340, 319, content_w - 340, 59};
        dashboard_page_card(cl, p, latency);
        draw_toggle(cl, s, p, {latency.x + 11, latency.y + 3, latency.w - 22, 30},
                    tr(L, "低延迟单窗口", "Low-latency window"), s.low_latency_window, kToggleLowLatencyWindow);
        cl.text({latency.x + 11, latency.y + 34, latency.w - 22, 19},
                tr(L, "下次单窗生效 · Esc×2 急停",
                      "Next window share · Esc×2 stops"),
                11, p.textSecondary, 500);
        return;
    }

    if (s.experience_deck == 2) {
        const Rect movie{x0, 135, content_w, 122};
        const bool can_start = snap.connected && s.active_target && IsWindow(s.active_target);
        dashboard_page_card(cl, p, movie);
        dashboard_card_heading(cl, p, movie, "●", tr(L, "单窗口录制", "Window recording"));
        cl.text({x0 + 16, 174, content_w - 176, 26},
                s.record_app_audio ? tr(L, "MP4 · 窗口画面与应用进程树音频", "MP4 · Window video and app process-tree audio")
                                   : tr(L, "MP4 · 仅录制共享窗口画面", "MP4 · Shared window video"),
                14, p.textSecondary, 550);
        const char* status = s.recording ? tr(L, "录制中", "Recording")
                             : can_start ? tr(L, "可开始录制", "Ready to record")
                                         : tr(L, "请先连接共享窗口", "Connect a shared window first");
        dashboard_state(cl, {x0 + 16, 207, content_w - 176, 27}, status,
                        s.recording ? p.danger : (can_start ? dashboard_page_accent(p) : p.textMuted));
        draw_pill(cl, s, p, {x0 + content_w - 150, 203, 134, 34},
                  s.recording ? tr(L, "停止录制", "Stop recording")
                  : can_start ? tr(L, "开始录制", "Start recording")
                              : tr(L, "去选择窗口", "Choose window"),
                  s.recording || can_start, 420, s.recording);
        dashboard_switch_tile(s, cl, p, {x0, 269, tile_w, 103}, "◎",
                              tr(L, "录屏显示指针", "Record pointer"), s.record_pointer, 413);
        const bool app_audio_available = WindowMovieRecorder::is_per_app_audio_supported();
        if (app_audio_available) {
            dashboard_switch_tile(s, cl, p, {x1, 269, tile_w, 103}, "≋",
                                  tr(L, "应用音频", "App audio"), s.record_app_audio, s.recording ? 0 : 421);
        }
        if (!s.last_recording_path.empty()) {
            const Rect output = app_audio_available ? Rect{x2, 269, tile_w, 103}
                                                  : Rect{x1, 269, content_w - (x1 - x0), 103};
            dashboard_page_card(cl, p, output);
            dashboard_card_heading(cl, p, output, "▣", tr(L, "最近录制", "Latest recording"));
            cl.text({output.x + 14, output.y + 42, output.w - 28, 49}, s.last_recording_path,
                    12, p.textSecondary, 450, 0, true);
        }
        return;
    }

    dashboard_language_tile(s, cl, p, {x0, 135, tile_w, 94});
    dashboard_switch_tile(s, cl, p, {x1, 135, tile_w, 94}, "↖", tr(L, "显示指针", "Show pointer"), s.show_pointer, 410);
    dashboard_switch_tile(s, cl, p, {x2, 135, tile_w, 94}, "◎", tr(L, "录屏显示指针", "Record pointer"), s.record_pointer, 413);

    const float left_w = tile_w * 2 + 10;
    const Rect quality{x0, 241, left_w, 103};
    dashboard_page_card(cl, p, quality);
    dashboard_card_heading(cl, p, quality, "▣", tr(L, "传输画质", "Capture quality"));
    const float quality_w = (left_w - 48) / 4;
    for (int i = 0; i < 4; ++i) {
        draw_pill(cl, s, p, {x0 + 15 + i * (quality_w + 6), 292, quality_w, 31},
                  i == 3 ? tr(L, "原画", "Native") : quality_label(i), s.quality_idx == i, 400 + i);
    }
    dashboard_switch_tile(s, cl, p, {x2, 241, tile_w, 103}, "✓", tr(L, "操作前确认", "Confirm actions"), s.confirmations, 320);
}

void draw_credential_row(AppState& s, CommandList& cl, const ThemePalette& p,
                         CredentialStatus status, bool supported, bool realtime) {
    const auto L = s.lang;
    const auto edit = dashboard_credential_edit_rect(realtime);
    const char* state = status.stored && status.available_in_environment ? tr(L, "环境优先", "Environment wins")
        : status.stored ? tr(L, "已保存", "Saved")
        : status.available_in_environment ? tr(L, "由环境提供", "From environment")
        : supported ? tr(L, "尚未设置", "No key set") : tr(L, "无需密钥", "No key needed");
    cl.text({30, edit.y - 7, 116, 19}, tr(L, "API 密钥", "API key"), 12.5f, p.textPrimary, 650);
    cl.text({30, edit.y + 11, 122, 16}, state, 11.5f,
            status.stored || status.available_in_environment ? p.success : p.textSecondary, 500);
    if (!supported) return;
    const HWND edit_hwnd = realtime ? s.live_key_edit : s.task_key_edit;
    const bool focused = edit_hwnd && GetFocus() == edit_hwnd;
    cl.rect(edit.inset(-5, -4), 8, p.glassFill, focused ? 1.5f : 1.0f,
            focused ? p.accentPrimary : p.glassBorderTop);
    draw_pill(cl, s, p, {420, edit.y - 2, 94, 28},
              status.stored ? tr(L, "更换", "Replace") : tr(L, "保存", "Save"),
              false, realtime ? kSaveLiveCredential : kSaveTaskCredential);
    draw_pill(cl, s, p, {522, edit.y - 2, 85, 28}, tr(L, "删除", "Delete"),
              false, status.stored ? (realtime ? kDeleteLiveCredential : kDeleteTaskCredential) : 0,
              status.stored);
}

void draw_dashboard_models(AppState& s, CommandList& cl, const ThemePalette& p, const SessionSnapshot& snap, float w) {
    const Lang L = s.lang;
    const float content_w = w - 2 * kPageInset;
    const float right = w - kPageInset;
    const int current = std::clamp(s.provider_idx, 0, 7);
    cl.text({kPageInset, 84, right - kPageInset - 220, 28}, tr(L, "任务规划 · 提供方", "Task planning · Provider"),
            15, p.textPrimary, 650);
    if (snap.connected) {
        cl.text({210, 84, 290, 28}, tr(L, "模型改动将在重新连接后生效", "Model changes apply on reconnect"),
                11.5f, p.warning, 500, 1);
    }
    draw_pill(cl, s, p, {right - 106, 84, 106, 28}, tr(L, "接入中心", "MCP clients"), false,
              101 + static_cast<int>(Tab::Clients));

    const float card_w = (content_w - 30) / 4;
    for (int i = 0; i < 8; ++i) {
        const Rect r{kPageInset + (i % 4) * (card_w + 10), 116.0f + (i / 4) * 55.0f, card_w, 50};
        const bool selected = current == i;
        const bool hov = r.contains(s.hover.x, s.hover.y);
        const auto accent = dashboard_page_accent(p);
        const auto& key = s.task_keys[i];
        const bool configured = key.stored || key.available_in_environment;
        cl.shadow(r, 12, 4.0f, p.shadow, 1.5f);
        cl.rect(r, 12, selected ? (p.dark ? Color::hex(0x1B2B4A) : Color::hex(0xEFF6FF))
                                : (hov ? p.glassFillHover : p.cardFill),
                selected ? 1.5f : 1.0f, selected ? accent : p.cardBorder);
        cl.text({r.x + 12, r.y + 4, r.w - (selected ? 38 : 20), 22}, kProviderNames[i], 13.5f, p.textPrimary, 650);
        if (selected) {
            cl.circle(r.x + r.w - 17, r.y + 15, 7.5f, accent);
            cl.text({r.x + r.w - 25, r.y + 7, 16, 16}, "✓", 9.5f, Color::hex(0xFFFFFF), 700, 1);
        }
        const char* state = configured ? tr(L, "密钥已配置", "Key configured")
            : kProviderEnv[i][0] ? tr(L, "待配置密钥", "Key needed")
            : i == 5 ? tr(L, "本地服务", "Local service") : tr(L, "客户端登录", "CLI sign-in");
        cl.text({r.x + 12, r.y + 26, r.w - 20, 18}, state, 11.5f,
                configured ? p.success : p.textMuted, 500);
        add_hit(s, r, 300 + i);
    }

    const Rect settings{kPageInset, 229, content_w, 78};
    dashboard_page_card(cl, p, settings);
    cl.text({settings.x + 12, 234, 126, 30}, tr(L, "模型名称", "Model name"), 13.5f, p.textPrimary, 650);
    const auto edit = dashboard_model_edit_rect(w);
    const bool model_focused = s.model_edit && GetFocus() == s.model_edit;
    cl.rect(edit.inset(-5, -3), 8, p.glassFill, model_focused ? 1.5f : 1.0f,
            model_focused ? p.accentPrimary : p.glassBorderTop);
    draw_pill(cl, s, p, {420, 235, 94, 28}, tr(L, "保存", "Save"), false, kSaveModelName);
    draw_pill(cl, s, p, {522, 235, 85, 28}, tr(L, "目录…", "Catalog…"), false, kOpenModelCatalog);
    draw_credential_row(s, cl, p, s.task_keys[current], kProviderEnv[current][0] != '\0', false);

    const Rect live{kPageInset, 313, content_w, 72};
    dashboard_page_card(cl, p, live);
    cl.text({live.x + 14, 316, 104, 29}, tr(L, "实时协作模型", "Live model"), 14, p.textPrimary, 650);
    const bool live_busy = snap.live_active || snap.live_connecting;
    const std::string choice = std::string(kLiveModels[s.live_model_idx].name) + " ▾";
    draw_pill(cl, s, p, {live.x + 119, 317, 166, 27}, choice.c_str(), false, live_busy ? 0 : kChooseLiveModel);
    const std::string mic = s.live_mic_label.empty() ? tr(L, "选择麦克风 ▾", "Choose microphone ▾")
                                                   : s.live_mic_label + " ▾";
    draw_pill(cl, s, p, {live.x + 296, 317, live.w - 310, 27}, mic.c_str(), false, live_busy ? 0 : kChooseLiveMic);
    draw_credential_row(s, cl, p, s.live_key, true, true);
}

UINT dashboard_window_dpi(HWND hwnd) {
    using GetWindowDpi = UINT(WINAPI*)(HWND);
    static const auto get_window_dpi = reinterpret_cast<GetWindowDpi>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
    if (get_window_dpi) return get_window_dpi(hwnd);
    const HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONULL);
    UINT x = 0, y = 0;
    return monitor && SUCCEEDED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &x, &y)) ? x : 0;
}

void draw_dashboard_permissions(AppState& s, CommandList& cl, const ThemePalette& p, const SessionSnapshot& snap, float w) {
    const Lang L = s.lang;
    const float content_w = w - 2 * kPageInset;
    const float list_w = (content_w - 10) * 0.47f;
    const Rect scope{kPageInset, 87, list_w, 282};
    const Rect preview{scope.x + scope.w + 10, 87, content_w - scope.w - 10, 181};
    const Rect connection{preview.x, 278, preview.w, 91};
    const WindowInfo* selected = nullptr;
    if (s.selected_win >= 0 && s.selected_win < static_cast<int>(s.windows.size())) {
        selected = &s.windows[s.selected_win];
    }
    const HWND target = selected ? reinterpret_cast<HWND>(static_cast<uintptr_t>(selected->hwnd)) : nullptr;
    const auto* display = selected_display(s);
    const bool target_available = s.display_scope ? display != nullptr : target && IsWindow(target);
    const int pages = dashboard_page_count(s.windows.size(), kWindowsPerPage);
    const int page = std::clamp(s.window_page, 0, pages - 1);

    dashboard_page_card(cl, p, scope);
    draw_pill(cl, s, p, {scope.x + 10, scope.y + 10, 87, 26},
              tr(L, "单窗口", "Window"), !s.display_scope, kWindowScope);
    draw_pill(cl, s, p, {scope.x + 100, scope.y + 10, 87, 26},
              tr(L, "整个屏幕", "Full display"), s.display_scope, kDisplayScope);
    draw_pill(cl, s, p, {scope.x + scope.w - 81, scope.y + 10, 69, 26}, tr(L, "刷新", "Refresh"), false, 201);

    if (s.display_scope) {
        const auto label = display ? display_label(L, *display, static_cast<size_t>(s.selected_display))
                                   : std::string(tr(L, "选择显示器 ▾", "Choose a display ▾"));
        draw_pill(cl, s, p, {scope.x + 13, scope.y + 49, scope.w - 26, 34}, label.c_str(), false,
                  s.displays.empty() ? 0 : kChooseDisplay);
        cl.text({scope.x + 16, scope.y + 98, scope.w - 32, 22},
                tr(L, "单个显示器 · 前台输入", "One display · Foreground input"), 14, p.textPrimary, 650);
        cl.text({scope.x + 16, scope.y + 126, scope.w - 32, 57},
                tr(L, "共享这个显示器的完整画面，允许在其中的多个窗口操作。",
                      "Share everything visible on this display and allow input in multiple windows."),
                13, p.textSecondary, 500, 0, true);
        cl.text({scope.x + 16, scope.y + 199, scope.w - 32, 48},
                tr(L, "窗口录制及实时视觉需要单窗口共享。",
                      "Window recording and realtime visual control require window sharing."),
                12, p.textSecondary, 500, 0, true);
    } else {
        if (s.windows.empty()) {
            cl.text({scope.x + 16, scope.y + 82, scope.w - 32, 84},
                    tr(L, "打开要共享的应用后刷新窗口列表。", "Open the app you want to share, then refresh."),
                    13, p.textSecondary, 500, 1, true);
        }
        for (int row = 0; row < kWindowsPerPage; ++row) {
            const int i = page * kWindowsPerPage + row;
            if (i >= static_cast<int>(s.windows.size())) break;
            const auto& window = s.windows[i];
            const Rect r{scope.x + 11, scope.y + 43 + row * 47.0f, scope.w - 22, 41};
            const bool is_selected = i == s.selected_win;
            const bool hover = r.contains(s.hover.x, s.hover.y);
            const Color accent = dashboard_page_accent(p);
            cl.rect(r, 10, hover ? p.glassFillHover : p.glassFill, 1, is_selected ? accent : p.cardBorder);
            cl.circle(r.x + 14, r.y + 20, 5, is_selected ? accent : p.glassFill, 1, is_selected ? accent : p.textMuted);
            cl.text({r.x + 26, r.y + 2, r.w - 36, 20}, window.app_name, 13, p.textPrimary, 650);
            cl.text({r.x + 26, r.y + 20, r.w - 36, 17},
                    window.title.empty() ? tr(L, "未命名窗口", "Untitled window") : window.title,
                    11.5f, p.textSecondary, 450);
            add_hit(s, r, 230 + row);
        }
        dashboard_pager(s, cl, p, scope.x + scope.w - 11, scope.y + 245, page, pages, 220, 221);
    }

    dashboard_page_card(cl, p, preview);
    dashboard_card_heading(cl, p, preview, "▣", tr(L, "共享画面", "Shared view"));
    const Rect image{preview.x + 12, preview.y + 42, preview.w - 24, 96};
    cl.rect(image, 10, p.glassFill, 1, p.cardBorder);
    if (snap.connected && !snap.paused && !snap.privacy_held && snap.width > 0 && snap.height > 0 &&
        snap.last_preview_bgra.size() / 4 / static_cast<size_t>(snap.height) >= static_cast<size_t>(snap.width)) {
        const float scale = std::min(image.w / snap.width, image.h / snap.height);
        const float image_w = snap.width * scale;
        const float image_h = snap.height * scale;
        cl.bgra_image({image.x + (image.w - image_w) * 0.5f, image.y + (image.h - image_h) * 0.5f,
                       image_w, image_h}, snap.last_preview_bgra.data(), snap.width, snap.height, 6, snap.last_seq);
    } else {
        cl.text(image, snap.privacy_held ? tr(L, "隐私保护已暂停画面", "Preview held for privacy")
                     : snap.connected ? tr(L, "等待画面", "Waiting for frames")
                                      : tr(L, "连接窗口后显示预览", "Preview appears after connecting"),
                12, p.textSecondary, 500, 1);
    }

    if (s.display_scope) {
        const auto label = display ? display_label(L, *display, static_cast<size_t>(s.selected_display))
                                   : std::string(tr(L, "未选择显示器", "No display selected"));
        cl.text({preview.x + 14, preview.y + 143, preview.w - 28, 26}, label, 12, p.textSecondary, 550);
    } else if (target_available) {
        const UINT dpi = dashboard_window_dpi(target);
        std::string dimensions = std::to_string(selected->w) + " × " + std::to_string(selected->h) + " px";
        if (dpi) dimensions += "  ·  " + std::to_string(dpi) + " DPI (" + std::to_string((dpi * 100 + 48) / 96) + "%)";
        if (snap.connected && !snap.paused && !snap.privacy_held && snap.last_seq &&
            snap.low_latency_window && snap.capture_backend == "PrintWindow-Legacy")
            dimensions += tr(L, "  ·  低延迟", "  ·  Low latency");
        cl.text({preview.x + 14, preview.y + 143, preview.w - 28, 26}, dimensions, 12, p.textSecondary, 550);
    } else {
        cl.text({preview.x + 14, preview.y + 143, preview.w - 28, 26}, (s.selected_win >= 0) ? tr(L, "当前未共享此窗口", "Window not shared") :
                                      tr(L, "等待选择窗口", "No window selected"),
                12, p.textMuted, 500);
    }

    dashboard_page_card(cl, p, connection);
    const char* status = tr(L, "未连接", "Disconnected");
    Color tone = p.textSecondary;
    if (snap.privacy_held) {
        status = tr(L, "隐私暂停", "Privacy hold");
        tone = p.warning;
    } else if (snap.paused) {
        status = tr(L, "操作已暂停", "Control paused");
        tone = p.warning;
    } else if (snap.connected) {
        status = tr(L, "已连接", "Connected");
        tone = p.success;
    }
    dashboard_state(cl, {connection.x + 14, connection.y + 8, connection.w - 28, 24}, status, tone);
    if (!snap.capture_backend.empty() && snap.connected) {
        cl.text({connection.x + 125, connection.y + 8, connection.w - 139, 24},
                snap.capture_backend, 11.5f, p.textSecondary, 450, 2);
    }
    draw_pill(cl, s, p, {connection.x + 13, connection.y + 42, 134, 34},
              share_selected(s) ? tr(L, "断开连接", "Disconnect")
              : s.display_scope ? tr(L, "共享显示器", "Share display") : tr(L, "连接共享窗口", "Connect window"),
              target_available || share_selected(s), 202);
    draw_pill(cl, s, p, {connection.x + 155, connection.y + 42, connection.w - 168, 34},
              tr(L, "急停 · Esc × 2", "Stop · Esc × 2"), false, snap.connected ? 203 : 0, snap.connected);
}

struct DashboardHistoryText {
    std::string_view status;
    std::string_view detail;
};
DashboardHistoryText dashboard_history_text(std::string_view record) {
    const auto split = record.find('\n');
    if (split == std::string_view::npos) return {{}, record};
    return {record.substr(0, split), record.substr(split + 1)};
}

bool dashboard_history_can_delete(std::string_view record) {
    return history_finished(dashboard_history_text(record).status);
}

const char* dashboard_history_status(Lang l, std::string_view state) {
    if (state == "done" || state == "completed") return tr(l, "已完成", "Completed");
    if (state == "failed" || state == "error") return tr(l, "未完成", "Failed");
    if (state == "stopped" || state == "cancelled") return tr(l, "已停止", "Stopped");
    if (state == "queued") return tr(l, "排队中", "Queued");
    if (history_running(state)) return tr(l, "执行中", "Running");
    return tr(l, "任务", "Task");
}

Color dashboard_history_tone(const ThemePalette& p, std::string_view state) {
    if (state == "failed" || state == "error") return p.danger;
    if (state == "stopped" || state == "cancelled") return p.textMuted;
    if (state == "done" || state == "completed") return p.success;
    return dashboard_page_accent(p);
}

std::string dashboard_history_timestamp(std::time_t time, const char* format) {
    std::tm local{};
    if (time <= 0 || localtime_s(&local, &time) != 0) return {};
    char label[32]{};
    std::strftime(label, sizeof(label), format, &local);
    return label;
}

std::string dashboard_history_time(const AppState& s, int index) {
    if (index < 0 || index >= static_cast<int>(s.history_times.size())) return {};
    return dashboard_history_timestamp(s.history_times[index], "%m-%d %H:%M");
}

std::string dashboard_history_duration(Lang lang, int64_t elapsed_ms) {
    if (elapsed_ms < 1000) return tr(lang, "不足 1 秒", "Less than 1 sec");
    const auto hours = elapsed_ms / (1000 * 60 * 60);
    const auto minutes = (elapsed_ms / (1000 * 60)) % 60;
    const auto seconds = (elapsed_ms / 1000) % 60;
    std::string value;
    if (hours) value += std::to_string(hours) + tr(lang, " 小时 ", " hr ");
    if (hours || minutes) value += std::to_string(minutes) + tr(lang, " 分 ", " min ");
    return value + std::to_string(seconds) + tr(lang, " 秒", " sec");
}

bool draw_history_timing(CommandList& cl, const ThemePalette& p, Lang lang,
                         const HistoryTiming& timing, float width) {
    const float column = width / 3;
    const auto draw_value = [&](int slot, const char* label, std::string value) {
        if (value.empty()) return;
        const float x = kPageInset + 4 + slot * column;
        cl.text({x, 120, column - 12, 15}, label, 11, p.textSecondary, 500);
        cl.text({x, 138, column - 12, 17}, value, 12.5f, p.textPrimary, 550);
    };
    constexpr auto full_date = "%Y-%m-%d %H:%M:%S";
    draw_value(0, tr(lang, "观测到开始", "Observed start"), dashboard_history_timestamp(timing.started_at, full_date));
    draw_value(1, tr(lang, "观测到结束", "Observed end"), dashboard_history_timestamp(timing.ended_at, full_date));
    if (timing.elapsed_ms)
        draw_value(2, tr(lang, "持续时间", "Duration"), dashboard_history_duration(lang, *timing.elapsed_ms));
    return timing.started_at || timing.ended_at;
}

std::vector<std::string> dashboard_history_detail_lines(std::string_view detail, float width) {
    const std::wstring text = ecu::win::wide(std::string(detail));
    std::vector<std::string> lines;
    for (size_t start = 0; start < text.size();) {
        size_t end = start;
        size_t break_at = start;
        float advance = 0;
        while (end < text.size() && text[end] != L'\n') {
            const wchar_t letter = text[end];
            const bool surrogate_pair = letter >= 0xD800 && letter <= 0xDBFF &&
                                        end + 1 < text.size() && text[end + 1] >= 0xDC00 && text[end + 1] <= 0xDFFF;
            float glyph_width = 7.2f;
            if (letter == L'\r') glyph_width = 0;
            else if (letter == L'\t') glyph_width = 28;
            else if (letter >= 0x100 || letter == L'W' || letter == L'M') glyph_width = 13.0f;
            if (end > start && advance + glyph_width > width) {
                if (break_at > start) end = break_at;
                break;
            }
            advance += glyph_width;
            end += surrogate_pair ? 2 : 1;
            if (letter == L' ' || letter == L'\t') break_at = end;
        }
        size_t line_end = end;
        if (line_end > start && text[line_end - 1] == L'\r') --line_end;
        lines.push_back(ecu::win::utf8(text.substr(start, line_end - start)));
        start = end < text.size() && text[end] == L'\n' ? end + 1 : end;
    }
    return lines;
}

void draw_dashboard_history(AppState& s, CommandList& cl, const ThemePalette& p, float w) {
    const Lang L = s.lang;
    const float right = w - kPageInset;
    const float content_w = right - kPageInset;
    if (s.history_detail >= 0 && s.history_detail < static_cast<int>(s.history.size())) {
        const auto record = dashboard_history_text(s.history[s.history_detail]);
        dashboard_state(cl, {kPageInset + 4, 87, 190, 30},
                        dashboard_history_status(L, record.status), dashboard_history_tone(p, record.status));
        const bool has_timing = draw_history_timing(cl, p, L, s.history_timings[s.history_detail], content_w);
        if (!has_timing) {
            const auto recorded = dashboard_history_time(s, s.history_detail);
            if (!recorded.empty()) {
                cl.text({kPageInset + 201, 87, 220, 30}, tr(L, "记录于 ", "Recorded ") + recorded,
                        12, p.textSecondary, 500);
            }
        }
        const bool finished = dashboard_history_can_delete(s.history[s.history_detail]);
        draw_pill(cl, s, p, {right - 124, 87, 124, 30}, tr(L, "删除记录", "Delete record"),
                  false, finished ? 606 : 0, finished);
        const float detail_top = has_timing ? 162.0f : 127.0f;
        const float line_height = has_timing ? 17.5f : 20.0f;
        const Rect detail{kPageInset, detail_top, content_w, 346 - detail_top};
        dashboard_page_card(cl, p, detail);
        const auto lines = dashboard_history_detail_lines(record.detail, detail.w - 32);
        const int pages = dashboard_page_count(lines.size(), kHistoryDetailLinesPerPage);
        const int page = std::clamp(s.history_detail_page, 0, pages - 1);
        for (int i = 0; i < kHistoryDetailLinesPerPage; ++i) {
            const int line = page * kHistoryDetailLinesPerPage + i;
            if (line >= static_cast<int>(lines.size())) break;
            cl.text({detail.x + 16, detail.y + 5 + i * line_height, detail.w - 32, line_height}, lines[line],
                    14, p.textPrimary, 500, 0, false, false);
        }
        dashboard_pager(s, cl, p, right, 352, page, pages, 607, 608);
        return;
    }

    const auto matches = dashboard_history_matches(s);
    const Rect search{kPageInset, 90, 256, 34};
    const bool hist_focused = s.history_edit && GetFocus() == s.history_edit;
    cl.rect(search, 9, p.glassFill, hist_focused ? 1.5f : 1.0f,
            hist_focused ? p.accentPrimary : p.glassBorderTop);
    const Color accent = dashboard_page_accent(p);
    cl.circle(31, 105, 4.25f, Color::rgba(0, 0, 0, 0), 1.3f, accent);
    cl.line({34.5f, 108.5f}, {37.0f, 111.0f}, 1.3f, accent);
    if (!s.history_search.empty()) {
        const Rect clear{249, 92, 23, 30};
        cl.text(clear, "×", 15, accent, 600, 1);
        add_hit(s, clear, 605);
    }
    cl.text({282, 91, 88, 32},
            std::to_string(matches.size()) + tr(L, " 项", matches.size() == 1 ? " task" : " tasks"),
            12.5f, accent, 600);
    const bool finished = std::any_of(matches.begin(), matches.end(), [&](int index) {
        return dashboard_history_can_delete(s.history[index]);
    });
    draw_pill(cl, s, p, {right - 156, 91, 156, 31},
              s.history_search.empty() ? tr(L, "清除已结束记录", "Clear finished")
                                       : tr(L, "清除匹配的已结束记录", "Clear finished matches"),
              false, finished ? 601 : 0, finished);

    if (matches.empty()) {
        dashboard_icon(cl, w * 0.5f - 11, 208, "◷", accent);
        cl.text({kPageInset, 235, content_w, 35},
                s.history_search.empty() ? tr(L, "还没有任务", "No tasks yet") : tr(L, "未找到相关任务", "No matching tasks"),
                15, p.textSecondary, 550, 1);
        return;
    }

    const int pages = dashboard_page_count(matches.size(), kHistoryPerPage);
    const int page = std::clamp(s.history_page, 0, pages - 1);
    const float card_w = (content_w - 10) * 0.5f;
    for (int slot = 0; slot < kHistoryPerPage; ++slot) {
        const int index = page * kHistoryPerPage + slot;
        if (index >= static_cast<int>(matches.size())) break;
        const auto record = dashboard_history_text(s.history[matches[index]]);
        const Rect r{kPageInset + (slot % 2) * (card_w + 10), 135.0f + (slot / 2) * 73, card_w, 64};
        cl.rect(r, 13, r.contains(s.hover.x, s.hover.y) ? p.glassFillHover : p.cardFill, 1, p.cardBorder);
        dashboard_state(cl, {r.x + 13, r.y + 6, r.w - 105, 20},
                        dashboard_history_status(L, record.status), dashboard_history_tone(p, record.status));
        cl.text({r.x + r.w - 112, r.y + 6, 99, 20}, dashboard_history_time(s, matches[index]),
                11.5f, p.textSecondary, 450, 2);
        cl.text({r.x + 13, r.y + 25, r.w - 42, 29}, record.detail.substr(0, record.detail.find('\n')),
                14, p.textPrimary, 600);
        cl.text({r.x + r.w - 29, r.y + 21, 18, 27}, "›", 16, accent, 600, 1);
        add_hit(s, r, 610 + slot);
    }
    dashboard_pager(s, cl, p, right, 352, page, pages, 602, 603);
}

void draw_dashboard_page(AppState& s, CommandList& cl, const ThemePalette& p,
                         const SessionSnapshot& snap, float w, float h) {
    cl.push_clip({0, 84, w, std::max(0.0f, h - 84)});
    switch (s.tab) {
    case Tab::Clients: draw_dashboard_clients(s, cl, p, w); break;
    case Tab::Experience: draw_dashboard_experience(s, cl, p, snap, w); break;
    case Tab::Models: draw_dashboard_models(s, cl, p, snap, w); break;
    case Tab::Permissions: draw_dashboard_permissions(s, cl, p, snap, w); break;
    case Tab::History: draw_dashboard_history(s, cl, p, w); break;
    case Tab::Home: break;
    }
    cl.pop_clip();
}
