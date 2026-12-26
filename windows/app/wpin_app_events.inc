constexpr UINT kVoiceEvent = WM_APP + 44;
constexpr int kHistoryLimit = 100;
constexpr int kEditHistory = 1, kEditModel = 2, kEditComposer = 3, kEditReply = 4;
constexpr int kEditTaskKey = 5, kEditLiveKey = 6;
constexpr int kCredentialInputLimit = 512;

std::string field_text(HWND edit) {
    if (!edit) return {};
    const int length = GetWindowTextLengthW(edit);
    std::wstring value(static_cast<size_t>(length) + 1, L'\0');
    value.resize(static_cast<size_t>(GetWindowTextW(edit, value.data(), length + 1)));
    return ecu::win::utf8(value);
}

void set_field(HWND edit, std::string_view value) {
    if (edit) SetWindowTextW(edit, ecu::win::wide(value).c_str());
}

float monitor_scale(HMONITOR monitor) {
    UINT x = 96, y = 96;
    GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &x, &y);
    return std::max(0.5f, x / 96.0f);
}

int px(float x, float scale) { return static_cast<int>(std::lround(x * scale)); }

void round_window(HWND hwnd, int w, int h, int radius) {
    HRGN region = CreateRoundRectRgn(0, 0, w + 1, h + 1, radius * 2, radius * 2);
    if (region && !SetWindowRgn(hwnd, region, TRUE)) DeleteObject(region);
}

bool init_surface(HWND hwnd, Surface& surface, float scale) {
    RECT r{};
    GetClientRect(hwnd, &r);
    surface.set_window_dpi_scale(scale);
    return surface.init(hwnd, r.right, r.bottom);
}

Point mouse_point(LPARAM lp, const Surface& surface) {
    return {GET_X_LPARAM(lp) / surface.dpi_scale(), GET_Y_LPARAM(lp) / surface.dpi_scale()};
}

int hit_at(const std::vector<HitBox>& boxes, Point pt) {
    for (auto it = boxes.rbegin(); it != boxes.rend(); ++it)
        if (it->r.contains(pt.x, pt.y)) return it->id;
    return 0;
}

void erase_history(AppState& s, int idx) {
    if (idx < 0 || idx >= static_cast<int>(s.history.size())) return;
    s.history.erase(s.history.begin() + idx);
    s.history_ids.erase(s.history_ids.begin() + idx);
    s.history_times.erase(s.history_times.begin() + idx);
    s.history_timings.erase(s.history_timings.begin() + idx);
    s.history_detail = -1;
    s.history_detail_page = 0;
    s.history_page = 0;
}

void update_daily(AppState& s) {
    s.history_daily.fill(0);
    const auto today = std::time(nullptr);
    std::tm local{};
    localtime_s(&local, &today);
    local.tm_hour = 0; local.tm_min = 0; local.tm_sec = 0; local.tm_isdst = -1;
    std::array<std::time_t, 8> start{};
    for (int i = 0; i < 8; ++i) {
        auto day = local;
        day.tm_mday += i - 6;
        start[i] = std::mktime(&day);
    }
    for (auto when : s.history_times) {
        for (int i = 0; i < 7; ++i) {
            if (when >= start[i] && when < start[i + 1]) ++s.history_daily[i];
        }
    }
}

fs::path prefs_file() { return ecu::win::app_dir() / L"wingpin-windows.json"; }

HistoryTiming read_history_timing(const ecu::json::Value& item) {
    const auto read_time = [&](const char* key) -> std::time_t {
        const auto* field = item.get(key);
        if (!field || !field->is_int() || field->as_int() <= 0) return 0;
        const auto time = static_cast<std::time_t>(field->as_int());
        std::tm local{};
        return localtime_s(&local, &time) == 0 ? time : 0;
    };
    HistoryTiming timing;
    timing.started_at = read_time("started_at");
    timing.ended_at = read_time("ended_at");
    const auto* elapsed = item.get("elapsed_ms");
    if (timing.started_at && timing.ended_at && elapsed && elapsed->is_int() && elapsed->as_int() >= 0)
        timing.elapsed_ms = elapsed->as_int();
    return timing;
}

void write_history_timing(ecu::json::Value& item, const HistoryTiming& timing) {
    if (timing.started_at) item["started_at"] = static_cast<int64_t>(timing.started_at);
    if (timing.ended_at) item["ended_at"] = static_cast<int64_t>(timing.ended_at);
    if (timing.elapsed_ms) item["elapsed_ms"] = *timing.elapsed_ms;
}

void save_preferences(const AppState& s) {
    ecu::json::Value data = ecu::json::Value::object();
    data["language"] = s.lang == Lang::Zh ? "zh" : "en";
    data["theme"] = static_cast<int>(s.theme);
    data["quality"] = s.quality_idx;
    data["low_latency_window"] = s.low_latency_window;
    data["provider"] = s.provider_idx;
    data["model"] = s.model_name;
    data["live_model"] = kLiveModels[s.live_model_idx].spec;
    data["max_refusals"] = s.max_refusals;
    data["pointer"] = s.show_pointer;
    data["trail"] = s.show_trail;
    data["sparkles"] = (s.spark_level != SparkLevel::Off);
    data["spark_level"] = (s.spark_level == SparkLevel::Full ? "full" : s.spark_level == SparkLevel::Subtle ? "subtle" : "off");
    data["edge_glow"] = s.edge_glow;
    data["record_pointer"] = s.record_pointer;
    for (size_t i = 0; i < s.shortcuts.size(); ++i) {
        const std::string property = kShortcuts[i].preference;
        data[property] = s.shortcuts[i].enabled;
        data[property + "_key"] = static_cast<int>(s.shortcuts[i].chord.key);
        data[property + "_modifiers"] = static_cast<int>(s.shortcuts[i].chord.modifiers);
    }
    auto log = ecu::json::Value::array();
    for (size_t i = 0; i < s.history.size(); ++i) {
        auto item = ecu::json::Value::object();
        item["id"] = s.history_ids[i];
        item["text"] = s.history[i];
        item["at"] = static_cast<int64_t>(s.history_times[i]);
        write_history_timing(item, s.history_timings[i]);
        log.as_array().push_back(std::move(item));
    }
    data["history"] = std::move(log);
    ecu::win::atomic_write(prefs_file(), ecu::json::dump(data));
}

void load_preferences(AppState& s) {
    auto raw = ecu::win::read_private(prefs_file(), 2 * 1024 * 1024, true);
    if (!raw) return;
    const auto data = ecu::json::parse(*raw);
    if (!data || !data->is_object()) return;
    const auto integer = [&](const char* key, int fallback, int min, int max) {
        const auto* value = data->get(key);
        return value && value->is_int() ? static_cast<int>(std::clamp<int64_t>(value->as_int(), min, max)) : fallback;
    };
    const auto flag = [&](const char* key, bool fallback) {
        const auto* value = data->get(key);
        return value && value->is_bool() ? value->as_bool() : fallback;
    };
    if (const auto* l = data->get("language"); l && l->as_string_or("") == "en") s.lang = Lang::En;
    s.theme = static_cast<ThemeMode>(integer("theme", 0, 0, 2));
    s.quality_idx = integer("quality", 0, 0, 3);
    s.low_latency_window = flag("low_latency_window", false);
    s.provider_idx = integer("provider", 0, 0, static_cast<int>(std::size(kProviders)) - 1);
    s.max_refusals = integer("max_refusals", 3, 1, 20);
    if (const auto* value = data->get("model"); value && value->is_string()) s.model_name = value->as_string();
    if (const auto* value = data->get("live_model"); value && value->is_string()) {
        for (size_t i = 0; i < std::size(kLiveModels); ++i) {
            if (value->as_string() == kLiveModels[i].spec) s.live_model_idx = static_cast<int>(i);
        }
    }
    s.show_pointer = flag("pointer", true);
    s.show_trail = flag("trail", true);
    s.show_sparkles = flag("sparkles", true);
    if (const auto* sl = data->get("spark_level"); sl && sl->is_string()) {
        const auto v = sl->as_string();
        if (v == "subtle") s.spark_level = SparkLevel::Subtle;
        else if (v == "off") s.spark_level = SparkLevel::Off;
        else s.spark_level = SparkLevel::Full;
    } else {
        s.spark_level = s.show_sparkles ? SparkLevel::Full : SparkLevel::Off;
    }
    s.show_sparkles = (s.spark_level != SparkLevel::Off);
    s.edge_glow = flag("edge_glow", true);
    s.record_pointer = flag("record_pointer", true);
    for (size_t i = 0; i < s.shortcuts.size(); ++i) {
        auto& shortcut = s.shortcuts[i];
        shortcut.enabled = flag(kShortcuts[i].preference, kShortcuts[i].enabled);
        const std::string property = kShortcuts[i].preference;
        const auto* key = data->get(property + "_key");
        const auto* modifiers = data->get(property + "_modifiers");
        if (key && key->is_int() && key->as_int() >= 0 && key->as_int() <= 255 &&
            modifiers && modifiers->is_int() && modifiers->as_int() >= 0 &&
            modifiers->as_int() <= kShortcutModifiers) {
            const ShortcutChord saved{static_cast<UINT>(modifiers->as_int()), static_cast<UINT>(key->as_int())};
            if (shortcut_allowed(saved)) shortcut.chord = saved;
        }
    }
    if (const auto* log = data->get("history"); log && log->is_array()) {
        for (const auto& item : log->as_array()) {
            const auto* id = item.get("id");
            const auto* text = item.get("text");
            const auto* at = item.get("at");
            if (!id || !id->is_string() || !text || !text->is_string() || !at || !at->is_int()) continue;
            s.history_ids.push_back(id->as_string());
            s.history.push_back(text->as_string());
            s.history_times.push_back(static_cast<std::time_t>(at->as_int()));
            s.history_timings.push_back(read_history_timing(item));
            if (s.history.size() == kHistoryLimit) break;
        }
    }
    update_daily(s);
}

void render_main(AppState&, bool force = false);
void render_popover(AppState&, bool force = false);
void render_reply(AppState&, bool force = false);
void handle_click(AppState&, int);

bool ime_composing(HWND edit) {
    constexpr LONG kCompositionString = 8;
    using Context = HANDLE(WINAPI*)(HWND);
    using Release = BOOL(WINAPI*)(HWND, HANDLE);
    using GetComposition = LONG(WINAPI*)(HANDLE, DWORD, LPVOID, DWORD);
    const HMODULE imm = GetModuleHandleW(L"imm32.dll");
    if (!imm) return false;
    const auto context = reinterpret_cast<Context>(GetProcAddress(imm, "ImmGetContext"));
    const auto release = reinterpret_cast<Release>(GetProcAddress(imm, "ImmReleaseContext"));
    const auto composition = reinterpret_cast<GetComposition>(GetProcAddress(imm, "ImmGetCompositionStringW"));
    if (!context || !release || !composition) return false;
    const auto input = context(edit);
    if (!input) return false;
    const bool composing = composition(input, kCompositionString, nullptr, 0) > 0;
    release(edit, input);
    return composing;
}

bool credential_edit(int id) { return id == kEditTaskKey || id == kEditLiveKey; }

void clear_credential_edit(HWND edit) {
    if (!edit) return;
    SetWindowTextW(edit, L"");
    SendMessageW(edit, EM_EMPTYUNDOBUFFER, 0, 0);
}

bool credential_environment(const char* key) {
    if (!*key) return false;
    const auto name = ecu::win::wide(key);
    return GetEnvironmentVariableW(name.c_str(), nullptr, 0) > 1;
}

void refresh_credentials(AppState& s) {
    const auto state = [](const char* key) {
        CredentialStatus result;
        if (*key) {
            result.stored = ecu::win::has_credential(key);
            result.available_in_environment = credential_environment(key) ||
                (!result.stored && std::string_view(key) == "GEMINI_API_KEY" &&
                 credential_environment("GOOGLE_API_KEY"));
        }
        return result;
    };
    for (size_t i = 0; i < s.task_keys.size(); ++i) s.task_keys[i] = state(kProviderEnv[i]);
    s.live_key = state(kLiveModels[s.live_model_idx].key);
}

void set_banner(AppState& s, std::string text, bool is_error = false) {
    s.status_banner = std::move(text);
    if (!s.status_banner.empty()) {
        s.status_banner_shown = s.status_banner;
        s.status_banner_error = is_error;
        s.status_banner_at = GetTickCount64();
    } else {
        s.status_banner_at = 0;
        if (!s.anim.enabled) {
            s.status_banner_shown.clear();
            s.anim.banner_t = 0.0f;
        }
    }
}

void sync_banner_timer(AppState& s) {
    if (!s.status_banner.empty() && s.status_banner != s.status_banner_shown) {
        s.status_banner_shown = s.status_banner;
        s.status_banner_at = GetTickCount64();
    } else if (s.status_banner.empty() && s.anim.banner_t <= 0.001f) {
        s.status_banner_shown.clear();
        s.status_banner_at = 0;
    }
}

WNDPROC edit_base_proc = nullptr;
LRESULT CALLBACK edit_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    const auto id = GetDlgCtrlID(hwnd);
    if (credential_edit(id)) {
        if (msg == WM_COPY || msg == WM_CUT || msg == WM_UNDO || msg == EM_UNDO) return 0;
        if (msg == WM_KEYDOWN && wp == VK_RETURN) {
            if (!(lp & (1L << 30)) && g_app) handle_click(*g_app, id == kEditTaskKey ? kSaveTaskCredential : kSaveLiveCredential);
            return 0;
        }
        if (msg == WM_CHAR && wp == VK_RETURN) return 0;
    }
    if (msg == WM_KEYDOWN && wp == 'A' && (GetKeyState(VK_CONTROL) & 0x8000)) {
        SendMessageW(hwnd, EM_SETSEL, 0, -1);
        return 0;
    }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE && !ime_composing(hwnd) && g_app) {
        if (id == kEditComposer || id == kEditReply) {
            handle_click(*g_app, id == kEditReply ? 921 : 913);
            return 0;
        }
        if (id == kEditHistory && !g_app->history_search.empty()) {
            handle_click(*g_app, 605);
            return 0;
        }
    }
    if (msg == WM_KEYDOWN && wp == VK_TAB && g_app &&
        (id == kEditModel || id == kEditTaskKey || id == kEditLiveKey)) {
        const std::array<HWND, 3> order{g_app->model_edit, g_app->task_key_edit, g_app->live_key_edit};
        const bool back = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        int cur = -1;
        for (int i = 0; i < 3; ++i) if (order[i] == hwnd) cur = i;
        if (cur >= 0) {
            for (int step = 1; step <= 3; ++step) {
                const int next = (cur + (back ? 3 - step : step)) % 3;
                if (order[next] && IsWindowVisible(order[next])) {
                    SetFocus(order[next]);
                    SendMessageW(order[next], EM_SETSEL, 0, -1);
                    break;
                }
            }
        }
        return 0;
    }
    if (msg == WM_CHAR && wp == VK_TAB &&
        (id == kEditModel || id == kEditTaskKey || id == kEditLiveKey)) return 0;
    if (msg == WM_KEYDOWN && id == kEditModel && wp == VK_RETURN && !ime_composing(hwnd)) {
        if (!(lp & (1L << 30)) && g_app) handle_click(*g_app, kSaveModelName);
        return 0;
    }
    if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS) {
        const LRESULT ret = CallWindowProcW(edit_base_proc, hwnd, msg, wp, lp);
        if (g_app) {
            if (id == kEditComposer) render_popover(*g_app);
            else if (id == kEditModel || id == kEditTaskKey || id == kEditLiveKey || id == kEditHistory)
                render_main(*g_app);
        }
        return ret;
    }
    if (msg == WM_CHAR && id == kEditModel && wp == VK_RETURN) return 0;
    if (msg == WM_KEYDOWN && (id == kEditComposer || id == kEditReply) && wp == VK_RETURN &&
        !(GetKeyState(VK_SHIFT) & 0x8000) && !ime_composing(hwnd)) {
        if (!(lp & (1L << 30)) && g_app) handle_click(*g_app, id == kEditReply ? 922 : 917);
        return 0;
    }
    if (msg == WM_CHAR && (id == kEditComposer || id == kEditReply) && wp == VK_RETURN &&
        !(GetKeyState(VK_SHIFT) & 0x8000)) return 0;
    return CallWindowProcW(edit_base_proc, hwnd, msg, wp, lp);
}

HWND make_edit(HWND parent, int id, bool multiline = false) {
    const auto inst = GetModuleHandleW(nullptr);
    const bool secret = credential_edit(id);
    const DWORD options = multiline ? ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN
                                    : ES_AUTOHSCROLL | (secret ? ES_PASSWORD : 0);
    HWND edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_TABSTOP | options,
                                0, 0, 1, 1, parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                inst, nullptr);
    if (edit) {
        SendMessageW(edit, EM_SETLIMITTEXT, secret ? kCredentialInputLimit : id == kEditModel ? 128 : 4096, 0);
        const auto prior = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(edit, GWLP_WNDPROC,
                                                                      reinterpret_cast<LONG_PTR>(edit_proc)));
        if (!edit_base_proc) edit_base_proc = prior;
    }
    return edit;
}

void move_edit(HWND edit, float scale, Rect r, bool show, HFONT font, const wchar_t* hint) {
    if (!edit) return;
    if (!show) {
        if (IsWindowVisible(edit)) ShowWindow(edit, SW_HIDE);
        return;
    }
    const int x = px(r.x, scale), y = px(r.y, scale), w = px(r.w, scale), h = px(r.h, scale);
    RECT old{};
    GetWindowRect(edit, &old);
    MapWindowPoints(nullptr, GetParent(edit), reinterpret_cast<POINT*>(&old), 2);
    const bool moved = (x != old.left || y != old.top || w != old.right - old.left || h != old.bottom - old.top);
    if (moved || !IsWindowVisible(edit)) {
        SetWindowPos(edit, HWND_TOP, x, y, w, h, SWP_NOACTIVATE);
    }
    if (!IsWindowVisible(edit)) {
        SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        SendMessageW(edit, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(hint));
        ShowWindow(edit, SW_SHOWNA);
        InvalidateRect(edit, nullptr, TRUE);
    } else if (moved) {
        InvalidateRect(edit, nullptr, TRUE);
    }
}

HFONT ui_font(float scale) {
    return CreateFontW(-px(14, scale), 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                       preferred_ui_font().c_str());
}

void reset_font(HFONT& font, HWND first, HWND second, float scale) {
    const HFONT old = font;
    font = ui_font(scale);
    if (first) SendMessageW(first, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    if (second) SendMessageW(second, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    if (old) DeleteObject(old);
}

LRESULT paint_edit(AppState& s, HDC dc, HWND edit) {
    const auto p = dashboard_palette(s.dark_effective);
    const bool direct_card = edit && (edit == s.composer_edit || edit == s.reply_edit);
    const auto fill = native_color(direct_card ? p.cardFill : p.glassFill);
    SetTextColor(dc, native_color(p.textPrimary));
    SetBkColor(dc, fill);
    if (direct_card) {
        static HBRUSH card_brush = nullptr;
        static COLORREF card_bg = CLR_INVALID;
        if (!card_brush || card_bg != fill) {
            if (card_brush) DeleteObject(card_brush);
            card_brush = CreateSolidBrush(fill);
            card_bg = fill;
        }
        return reinterpret_cast<LRESULT>(card_brush);
    }
    if (!s.edit_brush || s.edit_background != fill) {
        if (s.edit_brush) DeleteObject(s.edit_brush);
        s.edit_brush = CreateSolidBrush(fill);
        s.edit_background = fill;
    }
    return reinterpret_cast<LRESULT>(s.edit_brush);
}

void ensure_main_edits(AppState& s) {
    if (s.history_edit || !s.main_hwnd) return;
    const float scale = s.main_surf.dpi_scale();
    s.history_edit = make_edit(s.main_hwnd, kEditHistory);
    s.model_edit = make_edit(s.main_hwnd, kEditModel);
    s.task_key_edit = make_edit(s.main_hwnd, kEditTaskKey);
    s.live_key_edit = make_edit(s.main_hwnd, kEditLiveKey);
    reset_font(s.main_font, s.history_edit, s.model_edit, scale);
    for (HWND edit : {s.task_key_edit, s.live_key_edit})
        if (edit) SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(s.main_font), TRUE);
    set_field(s.model_edit, s.model_name);
}

void render_main(AppState& s, bool force) {
    if (!s.main_ready || IsIconic(s.main_hwnd) || (!force && !IsWindowVisible(s.main_hwnd))) return;
    sync_banner_timer(s);
    const float scale = s.main_surf.dpi_scale();
    CommandList cl;
    build_main_ui(s, cl, kWinW, kWinH);
    s.main_surf.render_panel(std::move(cl), &s.last_stats, force);
    const bool confirm = !s.pending_confirm_id.empty();
    move_edit(s.history_edit, scale, dashboard_history_edit_rect(kWinW),
              !confirm && s.tab == Tab::History && s.history_detail < 0, s.main_font,
              s.lang == Lang::Zh ? L"搜索任务" : L"Search tasks");
    const bool model_page = !confirm && s.tab == Tab::Models && !s.active_display;
    if (!model_page) {
        for (HWND edit : {s.task_key_edit, s.live_key_edit}) {
            if (edit && GetWindowTextLengthW(edit) > 0) clear_credential_edit(edit);
        }
    }
    move_edit(s.model_edit, scale, dashboard_model_edit_rect(kWinW), model_page,
              s.main_font, s.lang == Lang::Zh ? L"使用提供方默认模型" : L"Provider default");
    const auto* key_hint = s.lang == Lang::Zh ? L"输入新密钥" : L"Enter a new key";
    move_edit(s.task_key_edit, scale, dashboard_credential_edit_rect(false),
              model_page && kProviderEnv[s.provider_idx][0], s.main_font, key_hint);
    move_edit(s.live_key_edit, scale, dashboard_credential_edit_rect(true), model_page, s.main_font, key_hint);
}

void render_popover(AppState& s, bool force) {
    if (!s.popover_hwnd || !s.popover_open) return;
    const auto snap = s.session.snapshot(false);
    const float scale = s.popover_surf.dpi_scale();
    const int target_h = popover_height(s, snap);
    if (!s.anim.enabled || s.anim.popover_h <= 1.0f) s.anim.popover_h = static_cast<float>(target_h);
    const int h = static_cast<int>(std::lround(s.anim.popover_h));
    if (s.popover_surf.height() != static_cast<uint32_t>(px(h, scale))) {
        RECT bounds{};
        GetWindowRect(s.popover_hwnd, &bounds);
        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        int y = bounds.top;
        if (GetMonitorInfoW(MonitorFromWindow(s.popover_hwnd, MONITOR_DEFAULTTONEAREST), &monitor)) {
            y = std::clamp(y, static_cast<int>(monitor.rcWork.top),
                           std::max<int>(monitor.rcWork.top, monitor.rcWork.bottom - px(h, scale)));
        }
        SetWindowPos(s.popover_hwnd, nullptr, bounds.left, y, px(kPopoverW, scale), px(h, scale),
                     SWP_NOZORDER | SWP_NOACTIVATE);
        round_window(s.popover_hwnd, px(kPopoverW, scale), px(h, scale), px(23, scale));
    }
    move_edit(s.composer_edit, scale, kComposerRect,
              !snap.paused && !snap.live_active && !snap.live_connecting,
              s.popover_font, snap.visual_enabled ? (s.lang == Lang::Zh ? L"输入视觉任务…" : L"Enter a visual task…")
                                                 : (s.lang == Lang::Zh ? L"输入任务…" : L"Enter a task…"));
    CommandList cl;
    build_popover(s, cl, snap, static_cast<float>(h));
    s.popover_surf.render_panel(std::move(cl), nullptr, force);
}

void render_reply(AppState& s, bool force) {
    if (!s.reply_hwnd || !IsWindowVisible(s.reply_hwnd)) return;
    move_edit(s.reply_edit, s.reply_surf.dpi_scale(), kReplyEditRect, GetFocus() == s.reply_edit,
              s.reply_font, s.lang == Lang::Zh ? L"输入回复…" : L"Enter a reply…");
    CommandList cl;
    build_reply(s, cl);
    s.reply_surf.render_panel(std::move(cl), nullptr, force);
}

void refresh_tray_tooltip(const AppState& s) {
    const auto snap = s.session.snapshot(false);
    std::wstring text = L"Wingpin · ";
    if (snap.privacy_held) text += s.lang == Lang::Zh ? L"隐私暂停" : L"Privacy hold";
    else if (snap.paused) text += s.lang == Lang::Zh ? L"已停止" : L"Stopped";
    else if (snap.connected) text += s.lang == Lang::Zh ? L"正在共享" : L"Sharing";
    else text += s.lang == Lang::Zh ? L"未共享" : L"Not sharing";
    const std::wstring_view recording = !s.recording ? L"" : s.lang == Lang::Zh ? L" · 录制中" : L" · Recording";

    NOTIFYICONDATAW icon{};
    icon.cbSize = sizeof(icon);
    icon.hWnd = s.main_hwnd;
    icon.uID = kTrayID;
    icon.uFlags = NIF_TIP;
    if (snap.connected && !snap.target_app.empty()) {
        const auto app = ecu::win::wide(snap.target_app);
        const auto available = std::size(icon.szTip) - 1 - text.size() - recording.size() - 2;
        const auto length = std::min(available, app.size());
        if (length) {
            text += L": ";
            text.append(app, 0, length);
            if (text.back() >= 0xD800 && text.back() <= 0xDBFF) text.pop_back();
        }
    }
    text += recording;
    static std::wstring shown;
    if (text == shown) return;
    text.copy(icon.szTip, text.size());
    if (Shell_NotifyIconW(NIM_MODIFY, &icon)) shown = std::move(text);
}

void render_panels(AppState& s) {
    render_main(s);
    render_popover(s);
    render_reply(s);
    refresh_tray_tooltip(s);
}

void refresh_clients(AppState& s) {
    s.clients = discover_clients(ecu::win::utf8((ecu::win::executable_dir() / L"ecu-mcp.exe").native()));
}

void refresh_windows(AppState& s) {
    const auto prior = s.selected_win >= 0 && s.selected_win < static_cast<int>(s.windows.size())
        ? std::optional(s.windows[s.selected_win]) : std::nullopt;
    s.windows = enumerate_windows();
    s.selected_win = -1;
    s.window_page = 0;
    if (!prior) return;
    for (size_t i = 0; i < s.windows.size(); ++i) {
        if (s.windows[i].hwnd == prior->hwnd && s.windows[i].pid == prior->pid) {
            s.selected_win = static_cast<int>(i);
            s.window_page = s.selected_win / kWindowsPerPage;
            break;
        }
    }
}

void clear_shortcut_talk(AppState& s) {
    if (!s.shortcut_talk_active) return;
    KillTimer(s.main_hwnd, kTalkReleaseTimer);
    s.shortcut_talk_active = false;
    s.shortcut_talk_started = 0;
}

void stop_voice(AppState& s) {
    clear_shortcut_talk(s);
    s.voice.stop();
    s.voice_listening = false;
}

DWORD unregister_shortcut(HWND hwnd, int id) {
    SetLastError(ERROR_SUCCESS);
    if (UnregisterHotKey(hwnd, id)) return ERROR_SUCCESS;
    const DWORD error = GetLastError();
    if (error == ERROR_HOTKEY_NOT_REGISTERED) return ERROR_SUCCESS;
    return error ? error : ERROR_GEN_FAILURE;
}

DWORD register_shortcut(HWND hwnd, int id, ShortcutChord chord) {
    SetLastError(ERROR_SUCCESS);
    if (RegisterHotKey(hwnd, id, chord.modifiers | MOD_NOREPEAT, chord.key)) return ERROR_SUCCESS;
    const DWORD error = GetLastError();
    return error ? error : ERROR_GEN_FAILURE;
}

void sync_shortcut(AppState& s, size_t index) {
    auto& shortcut = s.shortcuts[index];
    if (shortcut.cleanup_id) {
        shortcut.error = unregister_shortcut(s.main_hwnd, shortcut.cleanup_id);
        if (shortcut.error) return;
        shortcut.cleanup_id = 0;
    }
    if (shortcut.enabled == (shortcut.registered_id != 0)) {
        shortcut.error = ERROR_SUCCESS;
    } else if (shortcut.enabled) {
        const int id = kGlobalShortcutBase + static_cast<int>(index);
        shortcut.error = register_shortcut(s.main_hwnd, id, shortcut.chord);
        if (!shortcut.error) shortcut.registered_id = id;
    } else {
        shortcut.error = unregister_shortcut(s.main_hwnd, shortcut.registered_id);
        if (!shortcut.error) shortcut.registered_id = 0;
    }
}

bool replace_shortcut(AppState& s, size_t index, ShortcutChord candidate) {
    auto& shortcut = s.shortcuts[index];
    if (!shortcut_allowed(candidate)) {
        shortcut.error = ERROR_INVALID_PARAMETER;
        return false;
    }
    for (size_t other = 0; other < s.shortcuts.size(); ++other) {
        if (other != index && s.shortcuts[other].chord == candidate) {
            shortcut.error = ERROR_HOTKEY_ALREADY_REGISTERED;
            return false;
        }
    }
    if (candidate == shortcut.chord) {
        sync_shortcut(s, index);
        return !shortcut.error;
    }
    if (shortcut.cleanup_id) {
        shortcut.error = unregister_shortcut(s.main_hwnd, shortcut.cleanup_id);
        if (shortcut.error) return false;
        shortcut.cleanup_id = 0;
    }

    if (!shortcut.enabled && shortcut.registered_id) {
        sync_shortcut(s, index);
        if (shortcut.error) return false;
    }

    const int first_id = kGlobalShortcutBase + static_cast<int>(index);
    const int next_id = shortcut.registered_id == first_id ? first_id + static_cast<int>(kShortcuts.size()) : first_id;
    shortcut.error = register_shortcut(s.main_hwnd, next_id, candidate);
    if (shortcut.error) return false;

    const int to_release = shortcut.enabled ? shortcut.registered_id : next_id;
    if (to_release) shortcut.error = unregister_shortcut(s.main_hwnd, to_release);
    if (shortcut.error) {
        if (!shortcut.enabled || unregister_shortcut(s.main_hwnd, next_id)) shortcut.cleanup_id = next_id;
        return false;
    }

    shortcut.chord = candidate;
    shortcut.registered_id = shortcut.enabled ? next_id : 0;
    return true;
}

constexpr std::array<UINT, 8> kRecordingModifiers{
    VK_LCONTROL, VK_RCONTROL, VK_LMENU, VK_RMENU, VK_LSHIFT, VK_RSHIFT, VK_LWIN, VK_RWIN};
constexpr std::array<UINT, 4> kModifierMasks{MOD_CONTROL, MOD_ALT, MOD_SHIFT, MOD_WIN};

void cancel_shortcut_edit(AppState& s) {
    if (s.shortcut_edit < 0) return;
    s.shortcut_edit = -1;
    s.shortcut_edit_modifiers.fill(false);
    RAWINPUTDEVICE keyboard{1, 6, RIDEV_REMOVE, nullptr};
    RegisterRawInputDevices(&keyboard, 1, sizeof(keyboard));
}

bool shortcut_edit_focused(const AppState& s) {
    return s.shortcut_edit >= 0 && s.tab == Tab::Experience && s.experience_deck == 3 &&
           s.pending_confirm_id.empty() && GetForegroundWindow() == s.main_hwnd && GetFocus() == s.main_hwnd;
}

void toggle_shortcut_edit(AppState& s, size_t index) {
    const bool cancel = s.shortcut_edit == static_cast<int>(index);
    cancel_shortcut_edit(s);
    if (cancel || GetForegroundWindow() != s.main_hwnd) return;

    SetFocus(s.main_hwnd);
    if (GetFocus() != s.main_hwnd) return;
    // Raw Input remains foreground-only and is registered only during explicit
    // editing. It can see a chord even if another app owns its legacy hotkey.
    RAWINPUTDEVICE keyboard{1, 6, RIDEV_NOLEGACY, s.main_hwnd};
    if (!RegisterRawInputDevices(&keyboard, 1, sizeof(keyboard))) {
        const DWORD error = GetLastError();
        s.shortcuts[index].error = error ? error : ERROR_GEN_FAILURE;
        return;
    }
    if (s.shortcut_talk_active) stop_voice(s);
    s.shortcut_edit = static_cast<int>(index);
    for (size_t i = 0; i < kRecordingModifiers.size(); ++i) {
        s.shortcut_edit_modifiers[i] = (GetKeyState(static_cast<int>(kRecordingModifiers[i])) & 0x8000) != 0;
    }
}


void accept_shortcut_key(AppState& s, ShortcutChord chord) {
    const size_t index = static_cast<size_t>(s.shortcut_edit);
    s.last_recorded_chord = chord;
    s.last_recorded_at = static_cast<DWORD>(GetMessageTime());
    cancel_shortcut_edit(s);
    if (chord.key != VK_ESCAPE || chord.modifiers) {
        if (replace_shortcut(s, index, chord)) save_preferences(s);
    }
    render_main(s);
}

void read_shortcut_input(AppState& s, HRAWINPUT handle) {
    if (!shortcut_edit_focused(s)) return;
    RAWINPUT input{};
    UINT size = sizeof(input);
    if (GetRawInputData(handle, RID_INPUT, &input, &size, sizeof(input.header)) == static_cast<UINT>(-1) ||
        input.header.dwType != RIM_TYPEKEYBOARD) return;
    const auto& key = input.data.keyboard;
    UINT code = key.VKey;
    if (!code || code == 255) return;
    if (code == VK_SHIFT) code = MapVirtualKeyW(key.MakeCode, MAPVK_VSC_TO_VK_EX);
    if (code == VK_CONTROL) code = key.Flags & RI_KEY_E0 ? VK_RCONTROL : VK_LCONTROL;
    if (code == VK_MENU) code = key.Flags & RI_KEY_E0 ? VK_RMENU : VK_LMENU;
    const auto modifier = std::find(kRecordingModifiers.begin(), kRecordingModifiers.end(), code);
    if (modifier != kRecordingModifiers.end()) {
        const auto index = static_cast<size_t>(modifier - kRecordingModifiers.begin());
        s.shortcut_edit_modifiers[index] = !(key.Flags & RI_KEY_BREAK);
        return;
    }
    if (key.Flags & RI_KEY_BREAK) return;
    UINT modifiers = 0;
    for (size_t i = 0; i < kModifierMasks.size(); ++i) {
        if (s.shortcut_edit_modifiers[i * 2] || s.shortcut_edit_modifiers[i * 2 + 1]) modifiers |= kModifierMasks[i];
    }
    accept_shortcut_key(s, {modifiers, code});
}

void stop_visual(AppState& s) {
    if (s.session.snapshot(false).visual_enabled) {
        std::string error;
        if (!s.session.set_realtime_visual(false, error)) s.visual_local_note = std::move(error);
    }
}

void stop_realtime_modes(AppState& s) {
    s.session.stop_live();
    stop_visual(s);
}

void hide_reply(AppState& s) {
    s.pending_question_id.clear();
    s.pending_question_text.clear();
    s.pointer_overlay.set_question("");
    if (s.reply_hwnd) ShowWindow(s.reply_hwnd, SW_HIDE);
    set_field(s.reply_edit, "");
}

uint64_t share_serial = 0;

bool inspect_display(HMONITOR monitor, DisplayChoice& choice) {
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!monitor || !GetMonitorInfoW(monitor, &info)) return false;
    choice = {monitor, info.rcMonitor, info.szDevice, (info.dwFlags & MONITORINFOF_PRIMARY) != 0};
    return !choice.device.empty() && !IsRectEmpty(&choice.bounds);
}

bool same_display(const DisplayChoice& first, const DisplayChoice& second) {
    return first.handle == second.handle && first.device == second.device && EqualRect(&first.bounds, &second.bounds);
}

BOOL CALLBACK gather_display(HMONITOR monitor, HDC, LPRECT, LPARAM opaque) {
    auto& displays = *reinterpret_cast<std::vector<DisplayChoice>*>(opaque);
    DisplayChoice current;
    if (inspect_display(monitor, current)) displays.push_back(std::move(current));
    return TRUE;
}

void refresh_displays(AppState& s) {
    const auto* selected = selected_display(s);
    const auto prior = selected ? std::optional(*selected) : std::nullopt;
    s.displays.clear();
    s.selected_display = -1;
    EnumDisplayMonitors(nullptr, nullptr, gather_display, reinterpret_cast<LPARAM>(&s.displays));
    std::sort(s.displays.begin(), s.displays.end(), [](const DisplayChoice& a, const DisplayChoice& b) {
        if (a.primary != b.primary) return a.primary;
        if (a.bounds.top != b.bounds.top) return a.bounds.top < b.bounds.top;
        if (a.bounds.left != b.bounds.left) return a.bounds.left < b.bounds.left;
        return a.device < b.device;
    });
    if (!prior) return;
    for (size_t i = 0; i < s.displays.size(); ++i) {
        if (same_display(*prior, s.displays[i])) {
            s.selected_display = static_cast<int>(i);
            break;
        }
    }
}

bool active_scope_valid(const AppState& s) {
    if (s.active_display) {
        DisplayChoice current;
        return inspect_display(s.active_display, current) && same_display(s.confirmed_display, current);
    }
    return s.active_target && IsWindow(s.active_target);
}

void end_share(AppState& s) {
    ++share_serial;
    if (s.recording) s.movie.stop();
    s.session.stop();
    s.recording = false;
    s.active_target = nullptr;
    s.active_display = nullptr;
    s.confirmed_display = {};
    s.record_app_audio = false;
    stop_voice(s);
    hide_reply(s);
    s.pending_confirm_id.clear();
    s.current_task.clear();
    s.current_state.clear();
    s.latest_answer.clear();
    s.live_local_note.clear();
    s.visual_local_note.clear();
    s.pointer_overlay.clear_immediately();
    s.edge_glow_overlay.hide();
    std::lock_guard lock(s.events_mutex);
    std::erase_if(s.events, [](const UiEvent& event) { return event.type != EventType::Movie; });
}

bool confirm_local(AppState& s, const char* zh, const char* en) {
    const auto owner = s.popover_open && GetForegroundWindow() == s.popover_hwnd ? s.popover_hwnd : s.main_hwnd;
    return MessageBoxW(owner, ecu::win::wide(tr(s.lang, zh, en)).c_str(), L"Wingpin",
                       MB_OKCANCEL | MB_ICONWARNING | MB_DEFBUTTON2) == IDOK;
}

#include "wpin_model_catalog_ui.inc"

bool store_edited_credential(HWND edit, const char* key) {
    struct SecretBuffer {
        std::array<wchar_t, kCredentialInputLimit + 1> wide{};
        std::string utf8;
        ~SecretBuffer() {
            SecureZeroMemory(wide.data(), sizeof(wide));
            if (!utf8.empty()) SecureZeroMemory(utf8.data(), utf8.size());
        }
    } secret;
    const int length = GetWindowTextW(edit, secret.wide.data(), static_cast<int>(secret.wide.size()));
    if (length < 1) return false;
    try {
        secret.utf8 = ecu::win::utf8(std::wstring_view(secret.wide.data(), static_cast<size_t>(length)));
        return ecu::win::store_credential(key, secret.utf8);
    } catch (...) {
        return false;
    }
}

void change_credential(AppState& s, bool realtime, bool remove) {
    if (s.tab != Tab::Models) return;
    if (s.active_display) {
        set_banner(s, tr(s.lang, "整屏共享期间不能修改密钥，请先停止共享。", "Stop display sharing before changing keys."), true);
        return;
    }
    const auto* key = realtime ? kLiveModels[s.live_model_idx].key : kProviderEnv[s.provider_idx];
    if (!*key) return;
    const auto edit = realtime ? s.live_key_edit : s.task_key_edit;
    close_model_catalog(s);
    bool ok = false;
    if (remove) {
        const auto status = realtime ? s.live_key : s.task_keys[s.provider_idx];
        if (!status.stored ||
            !confirm_local(s, "删除此服务商已保存的密钥？", "Delete the key saved for this provider?")) return;
        const auto* current = realtime ? kLiveModels[s.live_model_idx].key : kProviderEnv[s.provider_idx];
        if (s.tab != Tab::Models || s.active_display || std::string_view(current) != key) return;
        ok = ecu::win::remove_credential(key);
    } else {
        ok = store_edited_credential(edit, key);
    }
    clear_credential_edit(edit);
    refresh_credentials(s);
    if (ok) s.status_banner = remove ? tr(s.lang, "已删除保存的密钥。", "Saved key deleted.")
                                    : tr(s.lang, "已保存到 Windows 凭据管理器。", "Saved to Windows Credential Manager.");
    else s.status_banner = remove ? tr(s.lang, "无法删除已保存的密钥。", "Could not delete the saved key.")
                                  : tr(s.lang, "无法保存密钥，请输入有效的新密钥。", "Could not save the key. Enter a valid new key.");
}

std::string provider_spec(const AppState& s) {
    std::string spec = kProviders[s.provider_idx];
    if (!s.model_name.empty()) spec += ":" + s.model_name;
    return spec;
}

void show_permissions(AppState& s) {
    close_model_catalog(s);
    if (s.tab == Tab::Models) {
        clear_credential_edit(s.task_key_edit);
        clear_credential_edit(s.live_key_edit);
        for (HWND edit : {s.task_key_edit, s.live_key_edit}) if (edit) ShowWindow(edit, SW_HIDE);
    }
    s.tab = Tab::Permissions;
    ShowWindow(s.main_hwnd, SW_RESTORE);
    SetForegroundWindow(s.main_hwnd);
}

SessionConfig share_config(const AppState& s, bool display) {
    SessionConfig cfg;
    cfg.mode = display ? "drive" : s.mode;
    cfg.drive_allowed = display || s.mode == "auto" || s.mode == "drive";
    cfg.max_edge = quality_max_edge(s.quality_idx);
    cfg.jpeg_quality = s.jpeg_quality;
    cfg.low_latency_window = !display && s.low_latency_window;
    cfg.confirmations = s.confirmations;
    cfg.max_refusals = s.max_refusals;
    cfg.provider = provider_spec(s);
    return cfg;
}

void begin_share(AppState& s) {
    if (s.share_confirming) return;
    const auto serial = share_serial;
    if (s.display_scope) {
        show_permissions(s);
        refresh_displays(s);
        const auto* chosen = selected_display(s);
        if (!chosen) {
            s.status_banner = tr(s.lang, "请先选择一个显示器。", "Select one display first.");
            return;
        }
        const DisplayChoice display = *chosen;
        const auto label = display_label(s.lang, display, static_cast<size_t>(s.selected_display));
        const auto cfg = share_config(s, true);
        const std::string recipient = kProviders[s.provider_idx];
        const std::string message = s.lang == Lang::Zh
            ? "共享「" + label + "」的整个画面？Wingpin 可看见该显示器上的桌面、通知和多个窗口。执行任务时，画面可能发送给任务模型服务商「" + recipient +
                "」。Wingpin 可移动真实鼠标、向该屏幕内的多个窗口发送键盘输入。连按两次 Esc 可急停。"
            : "Share all of “" + label + "”? Wingpin can see the desktop, notifications and multiple windows on this display. When you run a task, frames may be sent to the task model provider, " + recipient +
                ". Wingpin can move the real pointer and type in multiple windows on this display. Press Esc twice to stop.";
        s.share_confirming = true;
        const bool confirmed = confirm_local(s, message.c_str(), message.c_str());
        s.share_confirming = false;
        if (!confirmed || !s.display_scope || share_serial != serial || s.tab != Tab::Permissions ||
            cfg.provider != provider_spec(s)) return;
        DisplayChoice current;
        const auto* still_selected = selected_display(s);
        if (!still_selected || !same_display(display, *still_selected) ||
            !inspect_display(display.handle, current) || !same_display(display, current)) {
            refresh_displays(s);
            s.status_banner = tr(s.lang, "显示器已变化，请重新选择并确认。", "The display changed. Select it again to confirm.");
            return;
        }
        end_share(s);
        if (s.session.start_display(display.handle, cfg, s.status_banner)) {
            s.active_display = display.handle;
            s.confirmed_display = display;
            s.status_banner.clear();
        }
        return;
    }

    if (s.selected_win < 0 || s.selected_win >= static_cast<int>(s.windows.size())) {
        refresh_windows(s);
        set_banner(s, s.windows.empty() ? tr(s.lang, "未找到可共享窗口，请先打开目标应用。", "No shareable window found. Open the target app first.")
                                        : tr(s.lang, "请先在左侧选择一个窗口。", "Select a window on the left first."));
        show_permissions(s);
        return;
    }
    const auto selected = s.windows[s.selected_win];
    const HWND target = reinterpret_cast<HWND>(static_cast<uintptr_t>(selected.hwnd));
    WindowInfo current{};
    if (!inspect_window(target, current) || current.pid != selected.pid) {
        refresh_windows(s);
        s.status_banner = tr(s.lang, "共享窗口已失效，请重新选择。", "Select the shared window again.");
        return;
    }
    const auto cfg = share_config(s, false);
    if (cfg.drive_allowed) {
        s.share_confirming = true;
        const bool confirmed = confirm_local(s, "允许在本次共享的窗口内移动真实鼠标和发送键盘输入？连按两次 Esc 可急停。",
                                                "Allow mouse and keyboard input in this shared window? Press Esc twice to stop.");
        s.share_confirming = false;
        if (!confirmed || share_serial != serial || s.display_scope || s.mode != cfg.mode ||
            cfg.low_latency_window != s.low_latency_window ||
            s.selected_win < 0 || s.selected_win >= static_cast<int>(s.windows.size()) ||
            s.windows[s.selected_win].hwnd != selected.hwnd || !inspect_window(target, current) ||
            current.pid != selected.pid) return;
    }
    end_share(s);
    if (s.session.start(target, cfg, s.status_banner)) {
        s.active_target = target;
        s.status_banner.clear();
    }
}

void queue_event(AppState& s, UiEvent event) {
    bool notify = false;
    {
        std::lock_guard lock(s.events_mutex);
        notify = s.events.empty();
        if (event.type == EventType::Task)
            event.observed = {std::time(nullptr), std::chrono::steady_clock::now()};
        if (event.type == EventType::Pointer && !event.click && !s.events.empty() &&
            s.events.back().type == EventType::Pointer && !s.events.back().click) {
            s.events.back() = std::move(event);
        } else s.events.push_back(std::move(event));
    }
    if (notify) PostMessageW(s.main_hwnd, kSessionEvent, 0, 0);
}

void sync_decorative_overlays(AppState& s) {
    std::vector<HWND> list = s.edge_glow_overlay.decorative_hwnds();
    if (HWND ptr = s.pointer_overlay.decorative_hwnd()) list.push_back(ptr);
    s.session.set_decorative_overlays(list);
}

void install_callbacks(AppState& s) {
    s.session.on_pointer = [&s](float x, float y, bool click) {
        queue_event(s, {EventType::Pointer, {}, {}, {}, x, y, click});
    };
    s.session.on_confirm_request = [&s](const std::string& id, const std::string& text) {
        queue_event(s, {EventType::Confirm, id, {}, text});
    };
    s.session.on_task_update = [&s](const std::string& id, const std::string& state, const std::string& text) {
        queue_event(s, {EventType::Task, id, state, text});
    };
    s.session.on_model_question = [&s](const std::string& id, const std::string& text) {
        queue_event(s, {EventType::Question, id, {}, text});
    };
    s.session.on_emergency_stop = [&s](const char*) {
        queue_event(s, {EventType::Stopped, {}, {}, {}});
    };
    s.session.on_error = [&s](const std::string& text) {
        queue_event(s, {EventType::Error, {}, {}, text});
    };
    s.pointer_overlay.on_decorative_changed = [&s](HWND) {
        sync_decorative_overlays(s);
    };
    s.pointer_overlay.set_options(s.show_pointer, s.show_trail, s.spark_level, s.record_pointer);
    sync_decorative_overlays(s);
}

bool copy_text(HWND owner, std::string_view text) {
    const auto value = ecu::win::wide(text);
    if (value.empty() || !OpenClipboard(owner)) return false;
    bool copied = false;
    if (HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (value.size() + 1) * sizeof(wchar_t))) {
        if (auto* buffer = static_cast<wchar_t*>(GlobalLock(mem))) {
            std::copy(value.c_str(), value.c_str() + value.size() + 1, buffer);
            GlobalUnlock(mem);
            if (EmptyClipboard()) copied = SetClipboardData(CF_UNICODETEXT, mem) != nullptr;
        }
        if (!copied) GlobalFree(mem);
    }
    CloseClipboard();
    return copied;
}

DWORD diagnostics_windows_build() {
    using GetVersion = LONG(WINAPI*)(OSVERSIONINFOW*);
    const auto module = GetModuleHandleW(L"ntdll.dll");
    const auto read_version = module ? reinterpret_cast<GetVersion>(GetProcAddress(module, "RtlGetVersion")) : nullptr;
    OSVERSIONINFOW version{};
    version.dwOSVersionInfoSize = sizeof(version);
    return read_version && read_version(&version) == 0 ? version.dwBuildNumber : 0;
}

const char* diagnostics_capture_backend(std::string_view name) {
    if (name == "WGC") return "WGC";
    if (name == "PrintWindow") return "PrintWindow";
    if (name == "PrintWindow-Legacy") return "PrintWindow-Legacy";
    if (name == "Display-GDI") return "Display-GDI";
    return nullptr;
}

std::string diagnostics_text(const AppState& s, const SessionSnapshot& session, DWORD build, bool valid_scope) {
    const auto lang = s.lang;
    const auto unknown = tr(lang, "未知", "Unknown");
    const auto none = tr(lang, "无", "None");
    std::string out;
    const auto add = [&](const char* zh, const char* en, std::string_view value) {
        out += tr(lang, zh, en);
        out += ": ";
        out += value;
        out += "\r\n";
    };
    add("Wingpin 版本", "Wingpin version", kWingpinVersion);
    add("Windows 内部版本", "Windows build", build ? std::to_string(build) : unknown);
    add("图形后端", "Graphics backend", s.last_stats.command_count ? s.last_stats.backend_name() : unknown);
    const char* connection = !session.connected ? tr(lang, "未连接", "Disconnected")
        : session.privacy_held ? tr(lang, "隐私暂停", "Privacy hold")
        : session.paused ? tr(lang, "已暂停", "Paused") : tr(lang, "已连接", "Connected");
    add("连接状态", "Connection", connection);
    const auto scope = !session.connected ? none : !valid_scope ? unknown
        : s.active_display ? tr(lang, "单个显示器", "One display")
        : s.active_target ? tr(lang, "单窗口", "One window") : unknown;
    add("共享范围", "Sharing scope", scope);
    const auto capture = session.connected && session.last_seq && valid_scope
        ? diagnostics_capture_backend(session.capture_backend) : nullptr;
    add("采集后端", "Capture backend", capture ? capture : unknown);

    const auto key_state = [&](const CredentialStatus& key) {
        return key.available_in_environment || key.stored ? tr(lang, "可用", "Available") : tr(lang, "缺失", "Missing");
    };
    if (s.provider_idx >= 0 && s.provider_idx < static_cast<int>(std::size(kProviderNames))) {
        add("任务服务商", "Task provider", kProviderNames[s.provider_idx]);
        if (kProviderEnv[s.provider_idx][0]) add("任务密钥", "Task key", key_state(s.task_keys[s.provider_idx]));
    }
    if (s.live_model_idx >= 0 && s.live_model_idx < static_cast<int>(std::size(kLiveModels))) {
        add("实时服务商", "Live provider", kLiveModels[s.live_model_idx].name);
        add("实时密钥", "Live key", key_state(s.live_key));
    }
    return out;
}

void copy_diagnostics(AppState& s) {
    if (s.tab != Tab::Clients) return;
    refresh_credentials(s);
    const auto snapshot = s.session.snapshot(false);
    const bool copied = copy_text(s.main_hwnd, diagnostics_text(s, snapshot, diagnostics_windows_build(), active_scope_valid(s)));
    s.status_banner = copied ? tr(s.lang, "已复制诊断信息。", "Diagnostics copied.")
                             : tr(s.lang, "无法写入剪贴板。", "Clipboard unavailable.");
}

LRESULT CALLBACK panel_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
void open_panel(AppState& s, bool reply) {
    HWND& panel = reply ? s.reply_hwnd : s.popover_hwnd;
    auto& surface = reply ? s.reply_surf : s.popover_surf;
    auto& edit = reply ? s.reply_edit : s.composer_edit;
    auto& font = reply ? s.reply_font : s.popover_font;
    const auto inst = GetModuleHandleW(nullptr);
    const int width = reply ? kReplyW : kPopoverW;
    const int height = reply ? kReplyH : popover_height(s, s.session.snapshot(false));
    POINT anchor{};
    GetCursorPos(&anchor);
    if (reply && (s.pointer_tip.x || s.pointer_tip.y))
        anchor = {static_cast<LONG>(s.pointer_tip.x), static_cast<LONG>(s.pointer_tip.y)};
    const HMONITOR monitor = MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(monitor, &mi)) return;
    const float scale = monitor_scale(monitor);
    const int w = px(width, scale), h = px(height, scale), gap = px(10, scale);
    const auto area = mi.rcWork;
    int x = anchor.x + px(24, scale), y = anchor.y + px(16, scale);
    if (!reply && s.main_hwnd && IsWindowVisible(s.main_hwnd) && GetForegroundWindow() == s.main_hwnd) {
        RECT mr{};
        if (GetWindowRect(s.main_hwnd, &mr)) {
            if (mr.right + px(12, scale) + w <= area.right) {
                x = mr.right + px(12, scale);
                y = mr.top;
            } else if (mr.left - px(12, scale) - w >= area.left) {
                x = mr.left - px(12, scale) - w;
                y = mr.top;
            } else {
                x = mr.right - w;
                y = mr.bottom + px(8, scale);
            }
        }
    } else {
        if (x + w > area.right - gap) x = anchor.x - w - px(24, scale);
        if (y + h > area.bottom - gap) y = anchor.y - h - px(16, scale);
    }
    x = std::clamp(x, static_cast<int>(area.left), std::max<int>(area.left, area.right - w));
    y = std::clamp(y, static_cast<int>(area.top), std::max<int>(area.top, area.bottom - h));
    if (!panel) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = panel_proc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = reply ? L"WingpinPointerReply" : L"WingpinCommandBox";
        RegisterClassW(&wc);
        panel = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, wc.lpszClassName,
                                reply ? L"Wingpin reply" : L"Wingpin", WS_POPUP | WS_CLIPCHILDREN,
                                x, y, w, h, nullptr, nullptr, inst, nullptr);
        if (!panel) return;
        init_surface(panel, surface, scale);
        protect_window(panel);
        // Single-line EDIT supports native EM_SETCUEBANNER placeholders and Ctrl+A.
        edit = make_edit(panel, reply ? kEditReply : kEditComposer, false);
        reset_font(font, edit, nullptr, scale);
        if (!reply) set_field(edit, s.task_draft);
    } else {
        surface.set_window_dpi_scale(scale);
        reset_font(font, edit, nullptr, scale);
    }
    SetWindowPos(panel, HWND_TOPMOST, x, y, w, h, reply ? SWP_NOACTIVATE : 0);
    round_window(panel, w, h, px(reply ? 19 : 23, scale));
    if (!reply) {
        s.popover_open = true;
        s.anim.trigger_popover_open(static_cast<float>(popover_height(s, s.session.snapshot(false))));
    }
    ShowWindow(panel, reply ? SW_SHOWNOACTIVATE : SW_SHOW);
    if (reply) render_reply(s);
    else {
        render_popover(s);
        SetForegroundWindow(panel);
        if (edit && IsWindowVisible(edit)) SetFocus(edit);
    }
}



bool record_task_timing(HistoryTiming& timing, std::string_view state, const TaskObservation& observation) {
    if (observation.wall <= 0) return false;
    if (history_running(state) && !timing.started_at && !timing.ended_at) {
        timing.started_at = observation.wall;
        timing.start_tick = observation.tick;
        return true;
    }
    if (history_finished(state) && !timing.ended_at) {
        timing.ended_at = observation.wall;
        if (timing.start_tick && observation.tick >= *timing.start_tick) {
            timing.elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                observation.tick - *timing.start_tick).count();
        }
        timing.start_tick.reset();
        return true;
    }
    return false;
}

void apply_task(AppState& s, const UiEvent& event) {
    const std::string key = std::to_string(share_serial) + "@" + event.id;
    auto it = std::find(s.history_ids.begin(), s.history_ids.end(), key);
    const auto record = event.state + "\n" + event.text.substr(0, 8192);
    size_t index = 0;
    if (it == s.history_ids.end()) {
        s.history_ids.insert(s.history_ids.begin(), key);
        s.history.insert(s.history.begin(), record);
        s.history_times.insert(s.history_times.begin(), event.observed.wall);
        s.history_timings.emplace(s.history_timings.begin());
        if (s.history_detail >= 0) ++s.history_detail;
        if (s.history.size() > kHistoryLimit) erase_history(s, kHistoryLimit);
    } else {
        index = static_cast<size_t>(it - s.history_ids.begin());
        s.history[index] = record;
    }
    const bool timing_changed = record_task_timing(s.history_timings[index], event.state, event.observed);
    if (event.state == "active") hide_reply(s);
    s.current_state = event.state;
    s.current_task = event.text.substr(0, event.text.find('\n'));
    const auto newline = event.text.find('\n');
    if (event.state != "active" && newline != std::string::npos) {
        s.latest_answer = event.text.substr(newline + 1);
        s.answer_dismissed = false;
    }
    PointerState pointer = PointerState::Thinking;
    if (event.state == "done") pointer = PointerState::Done;
    if (event.state == "failed") pointer = PointerState::Error;
    if (event.state == "paused" || event.state == "stopped") pointer = PointerState::Paused;
    s.pointer_overlay.set_state(pointer);
    update_daily(s);
    if (!history_running(event.state) || timing_changed) save_preferences(s);
}

void apply_events(AppState& s) {
    std::deque<UiEvent> events;
    {
        std::lock_guard lock(s.events_mutex);
        events.swap(s.events);
    }
    bool redraw = false;
    for (const auto& event : events) {
        if (event.type == EventType::Pointer) {
            const auto snap = s.session.snapshot(false);
            if (!snap.connected || snap.paused || snap.privacy_held) continue;
            s.pointer_tip = {event.x, event.y};
            s.pointer_overlay.push_position(event.x, event.y, event.click);
            if (s.recording) s.movie.update_pointer(event.x, event.y, event.click);
        } else if (event.type == EventType::Confirm) {
            close_model_catalog(s);
            s.pending_confirm_id = event.id;
            s.pending_confirm_text = event.text;
            ShowWindow(s.main_hwnd, SW_RESTORE);
            SetForegroundWindow(s.main_hwnd);
            redraw = true;
        } else if (event.type == EventType::Task) {
            apply_task(s, event);
            redraw = true;
        } else if (event.type == EventType::Question) {
            s.pending_question_id = event.id;
            s.pending_question_text = event.text;
            s.pointer_overlay.set_state(PointerState::Waiting);
            if (s.show_pointer && s.pending_confirm_id.empty()) open_panel(s, true);
            redraw = true;
        } else if (event.type == EventType::Stopped) {
            s.pending_confirm_id.clear();
            s.pointer_overlay.clear_immediately();
            s.edge_glow_overlay.hide();
            stop_voice(s);
            stop_realtime_modes(s);
            hide_reply(s);
            if (s.recording) { s.movie.stop(); s.recording = false; }
            s.status_banner = tr(s.lang, "已急停，再次共享才能恢复。", "Stopped. Start a new share to resume.");
            redraw = true;
        } else if (event.type == EventType::Movie) {
            if (event.id == std::to_string(s.recording_id)) s.recording = false;
            s.last_recording_path = event.text;
            redraw = true;
        } else if (event.type == EventType::Error) {
            s.status_banner = event.text;
            redraw = true;
        }
    }
    if (redraw) render_panels(s);
}

void change_mode(AppState& s, int index) {
    const char* const modes[]{"dry-run", "auto", "background", "drive", "guide"};
    const std::string choice = modes[index];
    if (choice == s.mode || s.display_scope) return;
    const bool reopen = s.active_target && s.session.is_connected();
    if (reopen) end_share(s);
    s.mode = choice;
    if (reopen) { ++share_serial; begin_share(s); }
}

void submit_composer(AppState& s) {
    const auto text = field_text(s.composer_edit);
    if (!has_text(text)) return;
    const auto snap = s.session.snapshot(false);
    if (snap.live_active || snap.live_connecting) return;
    if (!snap.connected || snap.paused || snap.privacy_held || !active_scope_valid(s)) {
        s.status_banner = tr(s.lang, "请先共享一个可用窗口或显示器。", "Share an available window or display first.");
        show_permissions(s);
        return;
    }
    if (!s.pending_confirm_id.empty()) return;
    if (!s.pending_question_id.empty()) {
        open_panel(s, true);
        return;
    }
    bool submitted = false;
    if (snap.visual_enabled) {
        s.visual_local_note.clear();
        submitted = s.session.start_visual_task(text, provider_spec(s), s.visual_local_note);
    } else {
        submitted = s.session.send_task(text, provider_spec(s));
    }
    if (submitted) {
        s.task_draft.clear();
        set_field(s.composer_edit, "");
        s.current_state = "active";
        s.current_task = text;
        s.answer_dismissed = false;
    }
}

void submit_reply(AppState& s) {
    const auto text = field_text(s.reply_edit);
    const auto snap = s.session.snapshot(false);
    if (!snap.connected || snap.paused || snap.privacy_held || !s.pending_confirm_id.empty() ||
        s.pending_question_id.empty() || !has_text(text)) return;
    if (s.session.send_reply(s.pending_question_id, text)) hide_reply(s);
}

bool voice_allowed(AppState& s) {
    const auto snap = s.session.snapshot(false);
    return !snap.paused && !snap.privacy_held && !snap.live_active && !snap.live_connecting &&
           s.pending_confirm_id.empty();
}

void show_voice_error(AppState& s, const std::string& error) {
    if (error.empty()) return;
    MessageBoxW(s.popover_hwnd ? s.popover_hwnd : s.main_hwnd, ecu::win::wide(error).c_str(),
                L"Wingpin", MB_OK | MB_ICONINFORMATION);
}

bool start_voice(AppState& s) {
    if (!voice_allowed(s) || s.voice.active()) return false;
    std::string error;
    const LANGID locale = s.lang == Lang::Zh ? 2052 : 1033;
    s.voice_listening = s.voice.start(s.main_hwnd, kVoiceEvent, error, locale);
    if (!s.voice_listening) show_voice_error(s, error);
    return s.voice_listening;
}

void finish_voice(AppState& s) {
    clear_shortcut_talk(s);
    if (!voice_allowed(s)) {
        stop_voice(s);
        return;
    }
    auto result = s.voice.finish();
    s.voice_listening = false;
    if (!result.text.empty()) {
        s.task_draft += s.task_draft.empty() ? result.text : " " + result.text;
        set_field(s.composer_edit, s.task_draft);
        if (s.composer_edit && s.popover_open) {
            ShowWindow(s.composer_edit, SW_SHOW);
            SetFocus(s.composer_edit);
        }
    }
    show_voice_error(s, result.error);
}

void toggle_voice(AppState& s) {
    if (s.voice.active()) finish_voice(s);
    else start_voice(s);
}

bool talk_shortcut_down(const AppState& s) {
    // No keyboard hook is installed. Query only the saved talk chord while
    // handling its own hotkey or waiting for its release.
    const auto down = [](int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; };
    const auto chord = s.shortcuts[static_cast<size_t>(Shortcut::Talk)].chord;
    return down(static_cast<int>(chord.key)) &&
           (!(chord.modifiers & MOD_CONTROL) || down(VK_CONTROL)) &&
           (!(chord.modifiers & MOD_ALT) || down(VK_MENU)) &&
           (!(chord.modifiers & MOD_SHIFT) || down(VK_SHIFT));
}

void start_shortcut_talk(AppState& s) {
    if (!talk_shortcut_down(s) || !voice_allowed(s) || s.voice.active()) return;
    if (!s.popover_open) open_panel(s, false);
    if (!s.popover_open || !talk_shortcut_down(s)) return;
    if (!SetTimer(s.main_hwnd, kTalkReleaseTimer, 20, nullptr)) return;
    s.shortcut_talk_active = true;
    s.shortcut_talk_started = GetTickCount64();
    if (!start_voice(s)) clear_shortcut_talk(s);
    render_popover(s);
}

void check_shortcut_talk(AppState& s) {
    if (!s.shortcut_talk_active) return;
    if (!s.voice.active() || !s.popover_open || !voice_allowed(s)) {
        stop_voice(s);
        render_popover(s);
    } else if (!talk_shortcut_down(s) ||
               GetTickCount64() - s.shortcut_talk_started >= 1000ULL * ecu::speech::max_seconds) {
        finish_voice(s);
        render_popover(s);
    }
}

size_t realtime_menu(AppState& s, HWND owner, const std::vector<std::wstring>& items) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return items.size();
    for (size_t i = 0; i < items.size(); ++i)
        AppendMenuW(menu, MF_STRING, static_cast<UINT_PTR>(i + 1), items[i].c_str());
    POINT cursor{};
    GetCursorPos(&cursor);
    HWND host = owner ? owner : s.main_hwnd;
    SetForegroundWindow(host);
    const UINT choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, cursor.x, cursor.y, 0,
                                       host, nullptr);
    PostMessageW(host, WM_NULL, 0, 0);
    DestroyMenu(menu);
    return choice ? choice - 1 : items.size();
}

void choose_display(AppState& s) {
    refresh_displays(s);
    if (s.displays.empty()) return;
    const auto choices = s.displays;
    const auto serial = share_serial;
    std::vector<std::wstring> labels;
    for (size_t i = 0; i < choices.size(); ++i) labels.push_back(ecu::win::wide(display_label(s.lang, choices[i], i)));
    const auto picked = realtime_menu(s, s.main_hwnd, labels);
    if (picked >= choices.size() || !s.display_scope || share_serial != serial) return;
    DisplayChoice current;
    const auto& choice = choices[picked];
    if (!inspect_display(choice.handle, current) || !same_display(choice, current)) return;
    if (const auto* prior = selected_display(s); prior && same_display(*prior, choice)) return;
    if (share_selected(s)) end_share(s);
    refresh_displays(s);
    for (size_t i = 0; i < s.displays.size(); ++i) {
        if (same_display(s.displays[i], choice)) {
            s.selected_display = static_cast<int>(i);
            break;
        }
    }
}

bool select_live_microphone(AppState& s, HWND owner) {
    const auto snap = s.session.snapshot(false);
    if (snap.live_active || snap.live_connecting) return false;
    const auto devices = LiveAudio::microphones();
    if (devices.empty()) {
        s.live_local_note = tr(s.lang, "没有可用的麦克风。请连接实体麦克风并允许访问。",
                                "No microphone is available. Connect a physical microphone and allow access.");
        if (owner == s.main_hwnd) s.status_banner = s.live_local_note;
        return false;
    }
    std::vector<std::wstring> labels;
    labels.reserve(devices.size());
    for (const auto& d : devices) labels.push_back(d.label);
    const auto picked = realtime_menu(s, owner, labels);
    if (picked >= devices.size()) return false;
    s.live_microphone = devices[picked].endpoint_id;
    s.live_mic_label = ecu::win::utf8(devices[picked].label);
    s.live_local_note.clear();
    return true;
}

bool realtime_available(const AppState& s, const SessionSnapshot& snap) {
    return s.active_target && snap.connected && !snap.paused && !snap.privacy_held && snap.last_seq &&
           IsWindow(s.active_target) && s.pending_confirm_id.empty() && s.pending_question_id.empty() &&
           s.current_state != "active";
}

fs::path recordings_directory() { return ecu::win::app_dir() / L"Recordings"; }

bool have_recordings() {
    std::error_code ec;
    fs::directory_iterator item(recordings_directory(), ec), end;
    for (; !ec && item != end; item.increment(ec)) {
        std::error_code file_error;
        if (item->path().extension() == L".mp4" && item->is_regular_file(file_error)) return true;
    }
    return false;
}

bool can_start_recording(const AppState& s, const SessionSnapshot& snap) {
    return s.active_target && IsWindow(s.active_target) && snap.connected && !snap.paused &&
           !snap.privacy_held && s.pending_confirm_id.empty();
}

void toggle_live_mode(AppState& s) {
    auto snap = s.session.snapshot(false);
    s.live_local_note.clear();
    s.visual_local_note.clear();
    if (snap.live_active || snap.live_connecting) {
        s.session.stop_live();
        return;
    }
    if (!realtime_available(s, snap)) {
        s.live_local_note = tr(s.lang, "请先共享可用窗口，并结束当前任务。",
                                "Share an available window and finish the current task first.");
        return;
    }
    if (!snap.live_allowed || snap.visual_enabled) {
        s.live_local_note = snap.visual_enabled ? tr(s.lang, "请先关闭实时视觉控制。", "Turn off realtime visual control first.")
                                              : tr(s.lang, "当前会话不支持实时协作。", "Live collaboration is unavailable in this session.");
        return;
    }
    const auto target = s.active_target;
    const auto serial = share_serial;
    if (s.live_microphone.empty() && !select_live_microphone(s, s.popover_hwnd)) return;
    const auto& model = kLiveModels[s.live_model_idx];
    const LiveOptions options{model.spec, s.live_microphone, s.live_playback};
    const auto message = s.lang == Lang::Zh
        ? std::string("启动 ") + model.name + " 后，将向该服务商实时发送已做隐私遮罩的共享窗口画面和麦克风「" +
              s.live_mic_label + "」的声音。" + (options.speak ? "本机将播放模型的语音答复。" : "本机仅显示文字答复。")
        : std::string("Start ") + model.name + "? The provider will receive masked frames from the shared window and audio from “" +
              s.live_mic_label + "”. " + (options.speak ? "Model replies will play on this computer." : "Replies will appear as text.");
    if (!confirm_local(s, message.c_str(), message.c_str())) return;
    snap = s.session.snapshot(false);
    if (target != s.active_target || serial != share_serial || !realtime_available(s, snap) ||
        options.microphone != s.live_microphone || options.speak != s.live_playback ||
        options.provider != kLiveModels[s.live_model_idx].spec || !snap.live_allowed || snap.visual_enabled ||
        snap.live_connecting || snap.live_active) return;
    stop_voice(s);
    s.session.start_live(options, s.live_local_note);
}

void toggle_visual_mode(AppState& s) {
    const auto snap = s.session.snapshot(false);
    s.live_local_note.clear();
    s.visual_local_note.clear();
    if (snap.visual_enabled) {
        s.session.set_realtime_visual(false, s.visual_local_note);
        return;
    }
    if (!realtime_available(s, snap) || s.mode != "background" || snap.live_active || snap.live_connecting) {
        s.visual_local_note = tr(s.lang, "请在后台共享可用窗口，结束当前任务并关闭实时协作。",
                                  "Share a window in Background mode, finish the current task, and turn off Live collaboration.");
        return;
    }
    const auto target = s.active_target;
    const auto serial = share_serial;
    const auto provider = provider_spec(s);
    const auto message = s.lang == Lang::Zh
        ? "开启实时视觉控制后，提交视觉任务将把经过隐私遮罩的共享窗口画面发送给 " + provider +
              "。操作仅在本次共享窗口后台执行。"
        : "Enable realtime visual control? When you submit a visual task, masked frames from the shared window will be sent to " +
              provider + ". Input stays in the shared window and runs in the background.";
    if (!confirm_local(s, message.c_str(), message.c_str())) return;
    const auto after = s.session.snapshot(false);
    if (target != s.active_target || serial != share_serial || provider != provider_spec(s) ||
        !realtime_available(s, after) || s.mode != "background" || after.live_active || after.live_connecting) return;
    s.session.set_realtime_visual(true, s.visual_local_note);
}

void handle_click(AppState& s, int id) {
    const bool edits_shortcut = id >= kShortcutEditBase && id < kShortcutEditBase + static_cast<int>(kShortcuts.size());
    if (!edits_shortcut) cancel_shortcut_edit(s);
    if (!s.pending_confirm_id.empty() && id != 801 && id != 802 && id != 203 && id != 904 && id != 913 &&
        id != kToggleLive && id != kToggleVisual && !(id == 420 && s.recording)) return;
    if (id >= 101 && id <= 106) {
        const auto next = static_cast<Tab>(id - 101);
        if (next != Tab::Models) close_model_catalog(s);
        if (s.tab == Tab::Models && next != Tab::Models) {
            clear_credential_edit(s.task_key_edit);
            clear_credential_edit(s.live_key_edit);
        }
        s.tab = next;
        if (next == Tab::Models) refresh_credentials(s);
        s.status_banner.clear();
        if (s.tab == Tab::Permissions) {
            if (s.display_scope) refresh_displays(s);
            else refresh_windows(s);
        }
        if (s.tab == Tab::History) { s.history_detail = -1; s.history_detail_page = 0; }
        if (GetForegroundWindow() == s.popover_hwnd) {
            ShowWindow(s.main_hwnd, SW_RESTORE);
            SetForegroundWindow(s.main_hwnd);
        }
    } else if (id == 901) {
        close_model_catalog(s);
        s.lang = s.lang == Lang::Zh ? Lang::En : Lang::Zh;
        for (HWND edit : {s.model_edit, s.task_key_edit, s.live_key_edit, s.history_edit, s.composer_edit, s.reply_edit})
            if (edit) ShowWindow(edit, SW_HIDE);
        save_preferences(s);
    } else if (id == 902) {
        s.theme = s.dark_effective ? ThemeMode::Light : ThemeMode::Dark;
        save_preferences(s);
    } else if (id == 904) PostMessageW(s.main_hwnd, WM_CLOSE, 0, 0);
    else if (id == 905) open_panel(s, false);
    else if (id == 906) set_banner(s, "");
    else if (id == 201) {
        if (s.display_scope) refresh_displays(s);
        else refresh_windows(s);
    } else if (id == kWindowScope || id == kDisplayScope) {
        const bool display = id == kDisplayScope;
        if (display != s.display_scope) {
            end_share(s);
            s.display_scope = display;
            if (display) refresh_displays(s);
            else refresh_windows(s);
        }
    } else if (id == kChooseDisplay) {
        if (s.display_scope) choose_display(s);
    } else if (id == 202 || id == 915) {
        if (!s.share_confirming) {
            if (id == 202 && share_selected(s)) end_share(s);
            else { ++share_serial; begin_share(s); }
        }
    } else if (id == 203) {
        if (share_selected(s) || s.session.is_connected()) s.session.emergency_stop("ui_button");
        stop_voice(s);
    } else if (id >= 210 && id <= 214) change_mode(s, id - 210);
    else if (id == 220) s.window_page = std::max(0, s.window_page - 1);
    else if (id == 221) {
        if ((s.window_page + 1) * kWindowsPerPage < static_cast<int>(s.windows.size())) ++s.window_page;
    } else if (id >= 230 && id < 230 + kWindowsPerPage) {
        const int row = s.window_page * kWindowsPerPage + id - 230;
        if (row < static_cast<int>(s.windows.size()) && s.selected_win != row) {
            if (s.active_target) end_share(s);
            s.selected_win = row;
        }
    } else if (id >= 300 && id < 308) {
        if (s.provider_idx != id - 300) {
            close_model_catalog(s);
            stop_visual(s);
            clear_credential_edit(s.task_key_edit);
            s.provider_idx = id - 300;
            s.model_name.clear();
            set_field(s.model_edit, "");
            save_preferences(s);
        }
    } else if (id == kChooseLiveModel) {
        const auto snap = s.session.snapshot(false);
        if (!snap.live_active && !snap.live_connecting) {
            std::vector<std::wstring> labels;
            for (const auto& model : kLiveModels) labels.push_back(ecu::win::wide(model.name));
            const auto picked = realtime_menu(s, s.main_hwnd, labels);
            if (picked < std::size(kLiveModels)) {
                clear_credential_edit(s.live_key_edit);
                s.live_model_idx = static_cast<int>(picked);
                refresh_credentials(s);
                s.live_local_note.clear();
                save_preferences(s);
            }
        }
    } else if (id >= kSaveTaskCredential && id <= kDeleteLiveCredential) {
        change_credential(s, id >= kSaveLiveCredential, id == kDeleteTaskCredential || id == kDeleteLiveCredential);
    } else if (id == kSaveModelName) {
        stop_visual(s);
        s.model_name = field_text(s.model_edit);
        const auto first = s.model_name.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) s.model_name.clear();
        else s.model_name = s.model_name.substr(first, s.model_name.find_last_not_of(" \t\r\n") - first + 1);
        set_field(s.model_edit, s.model_name);
        save_preferences(s);
        set_banner(s, s.model_name.empty() ? tr(s.lang, "已恢复提供方默认模型。", "Reset to provider default model.")
                                           : tr(s.lang, "已保存模型名称。", "Model name saved."));
    } else if (id == kOpenModelCatalog) {
        open_model_catalog(s);
    } else if (id == 320) {
        if (!s.confirmations || confirm_local(s, "关闭普通风险确认？强制安全拦截仍有效。",
                                              "Turn off routine risk prompts? Mandatory safety blocks stay active.")) {
            s.confirmations = !s.confirmations;
            if (share_selected(s)) end_share(s);
        }
    } else if (id == 321 || id == 322) {
        s.max_refusals = std::clamp(s.max_refusals + (id == 322 ? 1 : -1), 1, 20);
        if (s.session.is_connected()) s.session.set_max_refusals(s.max_refusals);
        save_preferences(s);
    } else if (id >= 400 && id <= 403) {
        s.quality_idx = id - 400;
        s.session.set_quality(quality_max_edge(s.quality_idx), s.jpeg_quality);
        save_preferences(s);
    } else if (id == kToggleLowLatencyWindow) {
        s.low_latency_window = !s.low_latency_window;
        save_preferences(s);
    } else if (id >= 410 && id <= 417) {
        if (id == 410) s.show_pointer = !s.show_pointer;
        else if (id == 411) s.show_trail = !s.show_trail;
        else if (id == 412) {
            s.spark_level = (s.spark_level == SparkLevel::Off) ? SparkLevel::Full
                          : (s.spark_level == SparkLevel::Full) ? SparkLevel::Subtle : SparkLevel::Off;
            s.show_sparkles = (s.spark_level != SparkLevel::Off);
        } else if (id == 413) s.record_pointer = !s.record_pointer;
        else if (id == 414) {
            s.edge_glow = !s.edge_glow;
            if (!s.edge_glow) s.edge_glow_overlay.hide();
        } else {
            s.spark_level = (id == 415) ? SparkLevel::Full : (id == 416) ? SparkLevel::Subtle : SparkLevel::Off;
            s.show_sparkles = (s.spark_level != SparkLevel::Off);
            if (s.spark_level != SparkLevel::Off) {
                RECT wr{};
                if (GetWindowRect(s.main_hwnd, &wr)) {
                    s.pointer_overlay.preview_spark(static_cast<float>(wr.right + 120),
                                                    static_cast<float>((wr.top + wr.bottom) * 0.5f),
                                                    s.spark_level);
                }
            }
        }
        s.pointer_overlay.on_decorative_changed = [&s](HWND) {
            sync_decorative_overlays(s);
        };
        s.pointer_overlay.set_options(s.show_pointer, s.show_trail, s.spark_level, s.record_pointer);
        sync_decorative_overlays(s);
        if (!s.show_pointer && s.reply_hwnd) ShowWindow(s.reply_hwnd, SW_HIDE);
        save_preferences(s);
    } else if (id == 420) {
        const auto snap = s.session.snapshot(false);
        if (s.recording) { s.movie.stop(); s.recording = false; }
        else if (can_start_recording(s, snap)) {
            const HWND target = s.active_target;
            const auto serial = share_serial;
            DWORD pid = 0;
            if (!GetWindowThreadProcessId(target, &pid) || !pid) return;
            const bool record_app_audio = s.record_app_audio && WindowMovieRecorder::is_per_app_audio_supported() &&
                confirm_local(s, "录制此窗口所属应用及其子进程的声音？选择取消将继续仅录画面。",
                                 "Record audio from this app and its child processes? Cancel keeps video only.");
            DWORD current_pid = 0;
            if (target != s.active_target || serial != share_serial || !can_start_recording(s, s.session.snapshot(false)) ||
                !GetWindowThreadProcessId(target, &current_pid) || current_pid != pid || s.recording) return;
            const auto out = ecu::win::utf8(recordings_directory().native());
            const auto id = std::to_string(++s.recording_id);
            s.recording = s.movie.start(target, out, s.record_pointer, find_password_masks,
                [&s, id](const MovieEvent& ev) {
                    if (ev.kind == MovieEventKind::Saved) queue_event(s, {EventType::Movie, id, {}, ev.path});
                    if (ev.kind == MovieEventKind::Failed) queue_event(s, {EventType::Movie, id, {}, ev.error});
                }, record_app_audio);
            if (!s.recording) set_banner(s, tr(s.lang, "录制启动失败。", "Recording could not start."), true);
        } else {
            set_banner(s, tr(s.lang, "请先在「共享权限」连接一个窗口。", "Connect a shared window in Permissions first."));
            show_permissions(s);
        }
    } else if (id == 421 && !s.recording && WindowMovieRecorder::is_per_app_audio_supported()) {
        s.record_app_audio = !s.record_app_audio;
    } else if (id >= 430 && id <= 433) s.experience_deck = id - 430;
    else if (edits_shortcut) {
        SetForegroundWindow(s.main_hwnd);
        toggle_shortcut_edit(s, static_cast<size_t>(id - kShortcutEditBase));
    }
    else if (id >= kShortcutToggleBase && id < kShortcutToggleBase + static_cast<int>(kShortcuts.size())) {
        const size_t index = static_cast<size_t>(id - kShortcutToggleBase);
        auto& shortcut = s.shortcuts[index];
        shortcut.enabled = !shortcut.enabled;
        if (index == static_cast<size_t>(Shortcut::Talk) && !shortcut.enabled && s.shortcut_talk_active) stop_voice(s);
        sync_shortcut(s, index);
        save_preferences(s);
    }
    else if (id >= 500 && id < 508 && id - 500 < static_cast<int>(s.clients.size())) {
        const auto& client = s.clients[id - 500];
        const auto exe = ecu::win::utf8((ecu::win::executable_dir() / L"ecu-mcp.exe").native());
        std::string message;
        if (!set_client_attached(client.id, exe, !client.attached, message)) s.status_banner = message;
        refresh_clients(s);
    } else if (id == 510) refresh_clients(s);
    else if (id == kCopyDiagnostics) copy_diagnostics(s);
    else if (id == 601 || id == 606) {
        if (s.tab != Tab::History) return;
        const auto matches = id == 606 ? std::vector<int>{s.history_detail} : dashboard_history_matches(s);
        std::vector<std::pair<std::string, std::string>> selection;
        for (const auto index : matches) {
            if (index >= 0 && index < static_cast<int>(s.history.size()) &&
                index < static_cast<int>(s.history_ids.size()) && !s.history_ids[index].empty() &&
                dashboard_history_can_delete(s.history[index])) {
                selection.emplace_back(s.history_ids[index], s.history[index]);
            }
        }
        if (selection.empty()) return;
        const auto count = std::to_string(selection.size());
        const std::string prompt_zh = "删除这 " + count + " 条已结束任务的记录？";
        const std::string prompt_en = "Delete " + count + (selection.size() == 1 ? " finished task record?" : " finished task records?");
        if (!confirm_local(s, prompt_zh.c_str(), prompt_en.c_str()) || s.tab != Tab::History) return;
        bool changed = false;
        for (const auto& [task, record] : selection) {
            const auto current = std::find(s.history_ids.begin(), s.history_ids.end(), task);
            if (current == s.history_ids.end()) continue;
            const auto index = static_cast<int>(current - s.history_ids.begin());
            if (index >= static_cast<int>(s.history.size()) || s.history[index] != record ||
                !dashboard_history_can_delete(s.history[index])) continue;
            erase_history(s, index);
            changed = true;
        }
        if (changed) {
            update_daily(s);
            save_preferences(s);
        }
    } else if (id == 602) s.history_page = std::max(0, s.history_page - 1);
    else if (id == 603) ++s.history_page;
    else if (id == 604) { s.history_detail = -1; s.history_detail_page = 0; }
    else if (id == 605) set_field(s.history_edit, "");
    else if (id == 607) s.history_detail_page = std::max(0, s.history_detail_page - 1);
    else if (id == 608) ++s.history_detail_page;
    else if (id >= 610 && id < 610 + kHistoryPerPage) {
        const auto matches = dashboard_history_matches(s);
        const int i = s.history_page * kHistoryPerPage + id - 610;
        if (i < static_cast<int>(matches.size())) { s.history_detail = matches[i]; s.history_detail_page = 0; }
    } else if (id == 801 || id == 802) {
        if (!s.pending_confirm_id.empty()) {
            s.session.approve_confirm(s.pending_confirm_id, id == 801);
            s.pending_confirm_id.clear();
        }
    } else if (id == 910) s.popover_details = !s.popover_details;
    else if (id == 911 || id == 912) {
        s.tab = id == 911 ? Tab::History : Tab::Home;
        s.history_detail = -1;
        ShowWindow(s.main_hwnd, SW_RESTORE);
        SetForegroundWindow(s.main_hwnd);
    } else if (id == 913) {
        stop_voice(s);
        stop_realtime_modes(s);
        s.popover_open = false;
        if (s.popover_hwnd) ShowWindow(s.popover_hwnd, SW_HIDE);
    } else if (id == 916) toggle_voice(s);
    else if (id == 917) submit_composer(s);
    else if (id == 918) {
        const auto snap = s.session.snapshot(false);
        const auto message = popover_message(s, snap);
        if (!message.notice) copy_text(s.popover_hwnd, message.text);
    } else if (id == kDismissAnswer) {
        s.live_local_note.clear();
        s.visual_local_note.clear();
        s.answer_dismissed = true;
    }
    else if (id == 921) hide_reply(s);
    else if (id == 922) submit_reply(s);
    else if (id == kToggleLive) toggle_live_mode(s);
    else if (id == kToggleVisual) toggle_visual_mode(s);
    else if (id == kChooseLiveMic) {
        const auto owner = s.popover_open && GetForegroundWindow() == s.popover_hwnd ? s.popover_hwnd : s.main_hwnd;
        select_live_microphone(s, owner);
    } else if (id == kToggleLivePlayback) {
        const auto snap = s.session.snapshot(false);
        if (snap.live_active || snap.live_connecting)
            s.live_local_note = tr(s.lang, "停止实时协作后可更改语音答复设置。", "Stop Live collaboration to change voice playback.");
        else { s.live_playback = !s.live_playback; s.live_local_note.clear(); }
    }
    render_panels(s);
}

LRESULT CALLBACK panel_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (!g_app) return DefWindowProcW(hwnd, msg, wp, lp);
    auto& s = *g_app;
    if (hwnd != s.reply_hwnd && hwnd != s.popover_hwnd) return DefWindowProcW(hwnd, msg, wp, lp);
    const bool reply = hwnd == s.reply_hwnd;
    auto& surface = reply ? s.reply_surf : s.popover_surf;
    auto& hover = reply ? s.reply_hover : s.popover_hover;
    auto& boxes = reply ? s.reply_hits : s.popover_hits;
    HWND edit = reply ? s.reply_edit : s.composer_edit;
    const Rect field = reply ? kReplyEditRect : kComposerRect;
    const auto draw = [&](bool force = false) {
        if (reply) render_reply(s, force);
        else render_popover(s, force);
    };
    switch (msg) {
        case WM_ERASEBKGND: return 1;
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLOREDIT: return paint_edit(s, reinterpret_cast<HDC>(wp), reinterpret_cast<HWND>(lp));
        case WM_COMMAND:
            if (HIWORD(wp) == EN_CHANGE && !reply) {
                s.task_draft = field_text(edit);
                render_popover(s);
            }
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT && hit_at(boxes, hover) > 0) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
            break;
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) {
                handle_click(s, reply ? 921 : 913);
                return 0;
            }
            break;
        case WM_SIZE:
            if (LOWORD(lp) && HIWORD(lp)) surface.resize(LOWORD(lp), HIWORD(lp));
            return 0;
        case WM_DPICHANGED: {
            const float scale = HIWORD(wp) / 96.0f;
            const auto* bounds = reinterpret_cast<const RECT*>(lp);
            const int w = px(reply ? kReplyW : kPopoverW, scale);
            const int h = px(reply ? kReplyH : popover_height(s, s.session.snapshot(false)), scale);
            surface.set_window_dpi_scale(scale);
            SetWindowPos(hwnd, nullptr, bounds->left, bounds->top, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
            round_window(hwnd, w, h, px(reply ? 19 : 23, scale));
            reset_font(reply ? s.reply_font : s.popover_font, edit, nullptr, scale);
            draw();
            return 0;
        }
        case WM_MOUSEMOVE: {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);
            const auto pt = mouse_point(lp, surface);
            const bool changed = hit_at(boxes, hover) != hit_at(boxes, pt);
            hover = pt;
            if (changed) draw();
            return 0;
        }
        case WM_MOUSELEAVE: {
            hover = {-1, -1};
            if (!reply) s.anim.clear_pop_hover();
            draw();
            return 0;
        }
        case WM_LBUTTONDOWN: {
            const auto pt = mouse_point(lp, surface);
            if (const int id = hit_at(boxes, pt)) {
                if (!reply) s.anim.trigger_pop_press(id);
                handle_click(s, id);
            } else if (field.inset(-6, -6).contains(pt.x, pt.y)) {
                const auto snap = s.session.snapshot(false);
                if (reply || (!snap.paused && !snap.live_active && !snap.live_connecting)) {
                    move_edit(edit, surface.dpi_scale(), field, true, reply ? s.reply_font : s.popover_font, L"");
                    SetFocus(edit);
                    draw();
                }
            }
            return 0;
        }
        case WM_NCHITTEST: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(hwnd, &pt);
            const auto scale = surface.dpi_scale();
            if (!reply && pt.y < px(48, scale) &&
                !hit_at(boxes, {pt.x / scale, pt.y / scale})) return HTCAPTION;
            return HTCLIENT;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            draw(true);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_CLOSE: handle_click(s, reply ? 921 : 913); return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void init_main_window(AppState& s) {
    s.anim.sync_system_pref();
    const float scale = monitor_scale(MonitorFromWindow(s.main_hwnd, MONITOR_DEFAULTTONEAREST));
    const int w = px(kWinW, scale), h = px(kWinH, scale);
    SetWindowPos(s.main_hwnd, nullptr, 0, 0, w, h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    round_window(s.main_hwnd, w, h, px(19, scale));
    s.main_ready = init_surface(s.main_hwnd, s.main_surf, scale);
    protect_window(s.main_hwnd);
    share_serial = static_cast<uint64_t>(std::chrono::system_clock::now().time_since_epoch().count());
}

LRESULT CALLBACK main_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (!g_app) return DefWindowProcW(hwnd, msg, wp, lp);
    auto& s = *g_app;
    switch (msg) {
        case WM_NCHITTEST: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(hwnd, &pt);
            const float scale = s.main_surf.dpi_scale();
            const Point dip{pt.x / scale, pt.y / scale};
            if (dip.y < 48 && !hit_at(s.hits, dip) && s.pending_confirm_id.empty()) return HTCAPTION;
            return HTCLIENT;
        }
        case WM_MOUSEMOVE: {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);
            const auto pt = mouse_point(lp, s.main_surf);
            const bool changed = hit_at(s.hits, s.hover) != hit_at(s.hits, pt);
            s.hover = pt;
            if (changed) render_main(s);
            return 0;
        }
        case WM_MOUSELEAVE: {
            s.hover = {-1, -1};
            s.anim.clear_main_hover();
            render_main(s);
            return 0;
        }
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT && hit_at(s.hits, s.hover) > 0) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
            break;
        case WM_ERASEBKGND: return 1;
        case WM_LBUTTONDOWN: {
            const auto pt = mouse_point(lp, s.main_surf);
            if (const int id = hit_at(s.hits, pt)) {
                s.anim.trigger_main_press(id);
                handle_click(s, id);
            } else if (s.pending_confirm_id.empty()) {
                auto focus_if_in = [&](HWND edit, Rect box) {
                    if (edit && IsWindowVisible(edit) && box.contains(pt.x, pt.y)) {
                        SetFocus(edit);
                        SendMessageW(edit, EM_SETSEL, -1, -1);
                        return true;
                    }
                    return false;
                };
                if (!focus_if_in(s.model_edit, dashboard_model_edit_rect(kWinW).inset(-5, -3)) &&
                    !focus_if_in(s.task_key_edit, dashboard_credential_edit_rect(false).inset(-5, -4)) &&
                    !focus_if_in(s.live_key_edit, dashboard_credential_edit_rect(true).inset(-5, -4))) {
                    focus_if_in(s.history_edit, dashboard_history_edit_rect(kWinW).inset(-5, -4));
                }
            }
            return 0;
        }
        case WM_SIZE:
            if (s.main_ready && LOWORD(lp) && HIWORD(lp)) s.main_surf.resize(LOWORD(lp), HIWORD(lp));
            return 0;
        case WM_DISPLAYCHANGE:
            if (s.active_display) end_share(s);
            if (s.display_scope) {
                refresh_displays(s);
                render_panels(s);
            }
            return 0;
        case WM_DPICHANGED: {
            if (!s.main_ready) return 0;
            const float scale = HIWORD(wp) / 96.0f;
            const auto* bounds = reinterpret_cast<const RECT*>(lp);
            const int w = px(kWinW, scale), h = px(kWinH, scale);
            s.main_surf.set_window_dpi_scale(scale);
            SetWindowPos(hwnd, nullptr, bounds->left, bounds->top, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
            round_window(hwnd, w, h, px(19, scale));
            reset_font(s.main_font, s.history_edit, s.model_edit, scale);
            for (HWND edit : {s.task_key_edit, s.live_key_edit})
                if (edit) SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(s.main_font), TRUE);
            render_main(s);
            return 0;
        }
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORSTATIC: return paint_edit(s, reinterpret_cast<HDC>(wp), reinterpret_cast<HWND>(lp));
        case WM_COMMAND:
            if (HIWORD(wp) == EN_CHANGE) {
                if (LOWORD(wp) == kEditHistory) {
                    s.history_search = field_text(s.history_edit);
                    s.history_page = 0;
                    render_main(s);
                } else if (LOWORD(wp) == kEditModel) {
                    const auto model = field_text(s.model_edit);
                    if (model != s.model_name) {
                        stop_visual(s);
                        s.model_name = model;
                    }
                }
            } else if (HIWORD(wp) == EN_KILLFOCUS && LOWORD(wp) == kEditModel) save_preferences(s);
            return 0;
        case kSessionEvent: apply_events(s); return 0;
        case kStartupDeferred: {
            if (!s.deferred_init_done) {
                s.deferred_init_done = true;
                const auto inst = GetModuleHandleW(nullptr);
                NOTIFYICONDATAW nid{};
                nid.cbSize = sizeof(nid);
                nid.hWnd = s.main_hwnd;
                nid.uID = kTrayID;
                nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
                nid.uCallbackMessage = kTrayMsg;
                HICON icon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_WINGPIN));
                nid.hIcon = icon ? icon : LoadIconW(nullptr, IDI_APPLICATION);
                wcscpy_s(nid.szTip, L"Wingpin");
                Shell_NotifyIconW(NIM_ADD, &nid);
                s.sp_tray_ms = startup_now_ms() - s.startup_t0_ms;
                ensure_main_edits(s);
                for (size_t i = 0; i < kShortcuts.size(); ++i) sync_shortcut(s, i);
                refresh_credentials(s);
                s.pointer_overlay.init(inst);
                s.edge_glow_overlay.init(inst);
                install_callbacks(s);
                render_main(s);
                s.sp_deferred_ms = startup_now_ms() - s.startup_t0_ms;
                write_startup_profile(s);
            }
            return 0;
        }
        case kStartupLoaded: {
            std::vector<ClientStatus> clients;
            std::vector<WindowInfo> windows;
            {
                std::lock_guard lock(s.startup_mu);
                clients.swap(s.pending_clients);
                windows.swap(s.pending_windows);
            }
            if (!clients.empty()) s.clients = std::move(clients);
            if (!windows.empty() && s.selected_win < 0 && !s.active_target) s.windows = std::move(windows);
            render_main(s);
            s.sp_loaded_ms = startup_now_ms() - s.startup_t0_ms;
            write_startup_profile(s);
            return 0;
        }
        case WM_INPUT:
            if (GET_RAWINPUT_CODE_WPARAM(wp) == RIM_INPUT) read_shortcut_input(s, reinterpret_cast<HRAWINPUT>(lp));
            return DefWindowProcW(hwnd, msg, wp, lp);
        case WM_ACTIVATE:
            if (LOWORD(wp) != WA_INACTIVE) break;
            [[fallthrough]];
        case WM_KILLFOCUS:
            if (s.shortcut_edit >= 0) {
                cancel_shortcut_edit(s);
                render_main(s);
            }
            break;
        case WM_HOTKEY: {
            if (wp < kGlobalShortcutBase || wp >= kGlobalShortcutBase + 2 * kShortcuts.size()) return 0;
            const size_t index = (wp - kGlobalShortcutBase) % kShortcuts.size();
            const auto& shortcut = s.shortcuts[index];
            const ShortcutChord chord{static_cast<UINT>(LOWORD(lp)) &
                (MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN), HIWORD(lp)};
            if (!shortcut.enabled || shortcut.registered_id != static_cast<int>(wp) || shortcut.chord != chord) return 0;
            if (shortcut_edit_focused(s)) return 0;
            if (s.last_recorded_chord == chord &&
                static_cast<DWORD>(GetMessageTime()) - s.last_recorded_at <= 100) return 0;
            switch (static_cast<Shortcut>(index)) {
                case Shortcut::Settings:
                    ShowWindow(hwnd, SW_RESTORE);
                    SetForegroundWindow(hwnd);
                    handle_click(s, 101);
                    break;
                case Shortcut::Panel: handle_click(s, 905); break;
                case Shortcut::Stop: handle_click(s, 203); break;
                case Shortcut::Talk: start_shortcut_talk(s); break;
            }
            return 0;
        }
        case kVoiceEvent: {
            if (const auto update = s.voice.poll(wp, lp); update && !update->error.empty()) {
                stop_voice(s);
                show_voice_error(s, update->error);
            }
            render_popover(s);
            return 0;
        }
        case WM_TIMER: {
            if (wp == kTalkReleaseTimer) {
                check_shortcut_talk(s);
                return 0;
            }
            poll_model_catalog(s);
            static ULONGLONG last_tick = 0;
            const auto now = GetTickCount64();
            const float dt_s = last_tick ? std::clamp(static_cast<float>(now - last_tick) / 1000.0f, 0.004f, 0.050f) : 0.016f;
            last_tick = now;
            s.pointer_overlay.tick(dt_s);
            s.edge_glow_overlay.tick(dt_s);
            static ULONGLONG last = 0;
            if (!s.status_banner.empty() && s.status_banner_at &&
                now - s.status_banner_at >= (s.status_banner_error ? 10000ULL : 5000ULL)) {
                set_banner(s, "");
            }
            bool anim_main_dirty = false;
            bool anim_pop_dirty = false;
            const auto anim_snap = s.session.snapshot(false);
            const bool active_dot = (anim_snap.connected && !anim_snap.paused && !anim_snap.privacy_held) || s.recording;
            const bool pulse_main_visible = active_dot && s.tab == Tab::Home && IsWindowVisible(s.main_hwnd) && !IsIconic(s.main_hwnd);
            const bool pulse_pop_visible = active_dot && s.popover_open;
            const float pop_target_h = s.popover_open ? static_cast<float>(popover_height(s, anim_snap)) : 0.0f;
            s.anim.tick(dt_s, !s.status_banner.empty(), s.popover_open, pop_target_h,
                        pulse_main_visible, pulse_pop_visible, anim_main_dirty, anim_pop_dirty);
            if (s.status_banner.empty() && s.anim.banner_t <= 0.001f && !s.status_banner_shown.empty()) {
                s.status_banner_shown.clear();
                anim_main_dirty = true;
            }
            if (s.anim.tick_toggles(dt_s, [&](int id) {
                    if (id == 320) return s.confirmations;
                    if (id == 410) return s.show_pointer;
                    if (id == 411) return s.show_trail;
                    if (id == 413) return s.record_pointer;
                    if (id == 414) return s.edge_glow;
                    if (id == 421) return s.record_app_audio;
                    if (id == kToggleLowLatencyWindow) return s.low_latency_window;
                    return false;
                })) {
                anim_main_dirty = true;
            }
            if (anim_main_dirty) render_main(s);
            if (anim_pop_dirty) render_popover(s);
            if (now - last >= 120) {
                last = now;
                if (share_selected(s)) {
                    const bool available = active_scope_valid(s);
                    const auto snap = s.session.snapshot(false);
                    if (!snap.connected && (snap.live_active || snap.live_connecting || snap.visual_enabled))
                        stop_realtime_modes(s);
                    if (snap.paused || snap.privacy_held || !available) {
                        stop_voice(s);
                        if (snap.live_active || snap.live_connecting || snap.visual_enabled) stop_realtime_modes(s);
                        hide_reply(s);
                        s.pointer_overlay.clear_immediately();
                        s.edge_glow_overlay.hide();
                        if (s.recording) { s.movie.stop(); s.recording = false; }
                        if (!available) end_share(s);
                    } else if (s.edge_glow && snap.connected && !snap.paused) {
                        RECT edge_rect{};
                        bool have_rect = false;
                        if (s.active_display) {
                            DisplayChoice current;
                            if (inspect_display(s.active_display, current)) {
                                edge_rect = current.bounds;
                                have_rect = true;
                            }
                        } else if (s.active_target && IsWindow(s.active_target)) {
                            HMONITOR mon = MonitorFromWindow(s.active_target, MONITOR_DEFAULTTONEAREST);
                            DisplayChoice current;
                            if (inspect_display(mon, current)) {
                                edge_rect = current.bounds;
                                have_rect = true;
                            }
                        }
                        if (have_rect) s.edge_glow_overlay.show_on_rect(edge_rect);
                        else s.edge_glow_overlay.hide();
                    } else {
                        s.edge_glow_overlay.hide();
                    }
                    render_panels(s);
                } else {
                    s.edge_glow_overlay.hide();
                    refresh_tray_tooltip(s);
                }
            }
            return 0;
        }
        case kTrayMsg: {
            if (lp == WM_LBUTTONUP) handle_click(s, s.popover_open ? 913 : 905);
            else if (lp == WM_RBUTTONUP) {
                const auto en = s.lang == Lang::En;
                const auto snap = s.session.snapshot(false);
                const bool recording_command = s.recording || can_start_recording(s, snap);
                const bool was_recording = s.recording;
                const auto recording_id = s.recording_id;
                const auto target = s.active_target;
                const auto serial = share_serial;
                HMENU menu = CreatePopupMenu();
                if (!menu) return 0;
                AppendMenuW(menu, MF_STRING | (recording_command ? MF_ENABLED : MF_GRAYED), 4,
                            s.recording ? (en ? L"Stop recording" : L"停止录制")
                                        : (en ? L"Record shared window…" : L"录制共享窗口…"));
                AppendMenuW(menu, MF_STRING | (have_recordings() ? MF_ENABLED : MF_GRAYED), 5,
                            en ? L"Open recordings folder" : L"打开录制目录");
                AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                AppendMenuW(menu, MF_STRING, 6, en ? L"Getting started…" : L"新手帮助…");
                AppendMenuW(menu, MF_STRING, 7, en ? L"Sharing permissions…" : L"共享权限…");
                AppendMenuW(menu, MF_STRING, 1, en ? L"Settings…" : L"设置…");
                AppendMenuW(menu, MF_STRING, 2, en ? L"Emergency stop (Esc twice)" : L"紧急停止 (Esc×2)");
                AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                AppendMenuW(menu, MF_STRING, 3, en ? L"Quit" : L"退出");
                POINT pt{};
                GetCursorPos(&pt);
                SetForegroundWindow(hwnd);
                const UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, pt.x, pt.y, 0, hwnd, nullptr);
                DestroyMenu(menu);
                PostMessageW(hwnd, WM_NULL, 0, 0);
                if (cmd == 1 || cmd == 7) {
                    ShowWindow(hwnd, SW_RESTORE);
                    SetForegroundWindow(hwnd);
                    handle_click(s, cmd == 1 ? 101 : 106);
                }
                else if (cmd == 2) handle_click(s, 203);
                else if (cmd == 3) PostMessageW(hwnd, WM_CLOSE, 0, 0);
                else if (cmd == 4) {
                    if (was_recording != s.recording) return 0;
                    if (was_recording ? recording_id != s.recording_id
                                      : target != s.active_target || serial != share_serial) return 0;
                    handle_click(s, 420);
                }
                else if (cmd == 5 && have_recordings())
                    ShellExecuteW(hwnd, L"open", recordings_directory().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                else if (cmd == 6) {
                    const wchar_t* help = en
                        ? L"Choose one window under Sharing permissions and start sharing.\n\n"
                          L"Left-click the tray icon to type a task or use the microphone. "
                          L"Right-click to record the shared window. Press Esc twice to stop control."
                        : L"在「共享权限」选择一个窗口并开始共享。\n\n"
                          L"左键单击托盘图标可输入任务或使用麦克风。右键可以录制当前共享窗口。连按两次 Esc 可急停。";
                    MessageBoxW(hwnd, help, en ? L"Getting started with Wingpin" : L"Wingpin 新手帮助",
                                MB_OK | MB_ICONINFORMATION);
                }
            }
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            const bool force_paint = !s.skip_first_paint;
            s.skip_first_paint = false;
            render_main(s, force_paint);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_DESTROY: {
            s.startup_stop.store(true);
            if (s.startup_worker.joinable()) s.startup_worker.join();
            KillTimer(hwnd, kAnimTimer);
            shutdown_model_catalog(s);
            cancel_shortcut_edit(s);
            for (const auto& shortcut : s.shortcuts) {
                if (shortcut.registered_id) unregister_shortcut(hwnd, shortcut.registered_id);
                if (shortcut.cleanup_id) unregister_shortcut(hwnd, shortcut.cleanup_id);
            }
            save_preferences(s);
            end_share(s);
            if (s.reply_hwnd) DestroyWindow(s.reply_hwnd);
            if (s.popover_hwnd) DestroyWindow(s.popover_hwnd);
            for (HFONT font : {s.main_font, s.popover_font, s.reply_font}) if (font) DeleteObject(font);
            if (s.edit_brush) DeleteObject(s.edit_brush);
            NOTIFYICONDATAW nid{};
            nid.cbSize = sizeof(nid);
            nid.hWnd = hwnd;
            nid.uID = kTrayID;
            Shell_NotifyIconW(NIM_DELETE, &nid);
            s.pointer_overlay.destroy();
            s.edge_glow_overlay.destroy();
            PostQuitMessage(0);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
