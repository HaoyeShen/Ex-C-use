#ifndef _WIN32
int main() { return 0; }
#else
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static std::string utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

// Cross-process control text MUST use WM_GETTEXT/WM_GETTEXTLENGTH (GetWindowTextW
// never sends WM_GETTEXT across processes and always returns "" for EDIT!).
static int edit_len(HWND h) {
    if (!h) return -1;
    DWORD_PTR res = 0;
    SendMessageTimeoutW(h, WM_GETTEXTLENGTH, 0, 0, SMTO_ABORTIFHUNG, 500, &res);
    return (int)res;
}

static std::wstring edit_text(HWND h) {
    if (!h) return {};
    int len = edit_len(h);
    if (len <= 0) return {};
    std::wstring buf((size_t)len + 1, L'\0');
    DWORD_PTR copied = 0;
    SendMessageTimeoutW(h, WM_GETTEXT, (WPARAM)buf.size(), (LPARAM)buf.data(), SMTO_ABORTIFHUNG, 500, &copied);
    buf.resize((size_t)std::min<DWORD_PTR>(copied, (DWORD_PTR)len));
    return buf;
}

static void click_client(HWND hwnd, int cx, int cy) {
    POINT pt{cx, cy};
    ClientToScreen(hwnd, &pt);
    int sw = GetSystemMetrics(SM_CXVIRTUALSCREEN), sh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    int sx = GetSystemMetrics(SM_XVIRTUALSCREEN), sy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    if (sw <= 1) sw = GetSystemMetrics(SM_CXSCREEN);
    if (sh <= 1) sh = GetSystemMetrics(SM_CYSCREEN);
    SetCursorPos(pt.x, pt.y);
    Sleep(70);
    INPUT in[2]{};
    in[0].type = INPUT_MOUSE;
    in[0].mi.dx = (LONG)((pt.x - sx) * 65535.0 / std::max(1, sw - 1));
    in[0].mi.dy = (LONG)((pt.y - sy) * 65535.0 / std::max(1, sh - 1));
    in[0].mi.dwFlags = MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK | MOUSEEVENTF_MOVE | MOUSEEVENTF_LEFTDOWN;
    in[1].type = INPUT_MOUSE;
    in[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    SendInput(1, &in[0], sizeof(INPUT));
    Sleep(45);
    SendInput(1, &in[1], sizeof(INPUT));
    Sleep(240);
}

static void send_text(const std::wstring& s) {
    for (wchar_t ch : s) {
        INPUT in[2]{};
        in[0].type = INPUT_KEYBOARD;
        in[0].ki.wScan = ch;
        in[0].ki.dwFlags = KEYEVENTF_UNICODE;
        in[1].type = INPUT_KEYBOARD;
        in[1].ki.wScan = ch;
        in[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
        SendInput(2, in, sizeof(INPUT));
        Sleep(20);
    }
    Sleep(180);
}

static void send_vk(WORD vk, bool ctrl = false) {
    std::vector<INPUT> seq;
    auto push = [&](WORD k, bool up) {
        INPUT i{};
        i.type = INPUT_KEYBOARD;
        i.ki.wVk = k;
        i.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
        seq.push_back(i);
    };
    if (ctrl) push(VK_CONTROL, false);
    push(vk, false);
    push(vk, true);
    if (ctrl) push(VK_CONTROL, true);
    SendInput((UINT)seq.size(), seq.data(), sizeof(INPUT));
    Sleep(200);
}

static HWND wait_class(const wchar_t* cls, int ms = 6000, bool need_visible = true) {
    for (int t = 0; t < ms; t += 100) {
        HWND h = FindWindowW(cls, nullptr);
        if (h && (!need_visible || IsWindowVisible(h))) return h;
        Sleep(100);
    }
    return nullptr;
}

static HWND focused_of(HWND hwnd) {
    GUITHREADINFO g{};
    g.cbSize = sizeof(g);
    DWORD tid = GetWindowThreadProcessId(hwnd, nullptr);
    return GetGUIThreadInfo(tid, &g) ? g.hwndFocus : nullptr;
}

static std::string read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

static std::string j_esc(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '\\' || c == '"') { out += '\\'; out += c; }
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if ((unsigned char)c >= 0x20) out += c;
    }
    return out;
}

static bool has_pref(const std::string& json, const char* pat) {
    return json.find(pat) != std::string::npos;
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 3) return 2;
    fs::path exe = argv[1];
    fs::path out = argv[2];
    fs::create_directories(out);

    // Back up real user prefs (%APPDATA%\Ex C-use\wingpin-windows.json) cleanly and restore at exit.
    wchar_t appdata[MAX_PATH]{};
    GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH);
    fs::path prefs = fs::path(appdata) / L"Ex C-use" / L"wingpin-windows.json";
    wchar_t local_app[MAX_PATH]{};
    GetEnvironmentVariableW(L"LOCALAPPDATA", local_app, MAX_PATH);
    std::error_code rm_ec;
    fs::remove(fs::path(local_app) / L"Wingpin" / L"wingpin-windows.json", rm_ec);
    fs::remove(fs::path(local_app) / L"Wingpin", rm_ec);
    bool had_prefs = fs::exists(prefs);
    std::string orig_prefs = had_prefs ? read_file(prefs) : std::string{};

    if (HWND old = FindWindowW(L"WingpinDashboard", nullptr)) {
        PostMessageW(old, WM_CLOSE, 0, 0);
        Sleep(800);
    }
    // Start cleanly with default Zh/Light prefs so coordinates are deterministic.
    fs::create_directories(prefs.parent_path());
    {
        std::ofstream(prefs, std::ios::binary) << "{\"language\":\"zh\",\"theme\":1,\"provider\":0,\"model\":\"\",\"quality\":0,\"low_latency_window\":false,\"max_refusals\":3}";
    }

    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + exe.wstring() + L"\"";
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr,
                        exe.parent_path().c_str(), &si, &pi)) {
        if (had_prefs) std::ofstream(prefs, std::ios::binary) << orig_prefs;
        return 3;
    }

    std::string report = "{\n";
    auto add_bool = [&](const char* k, bool v) { report += std::string("  \"") + k + "\": " + (v ? "true" : "false") + ",\n"; };
    auto add_int = [&](const char* k, long long v) { report += std::string("  \"") + k + "\": " + std::to_string(v) + ",\n"; };
    auto add_str = [&](const char* k, const std::string& v) { report += std::string("  \"") + k + "\": \"" + j_esc(v) + "\",\n"; };

    HWND main_h = wait_class(L"WingpinDashboard", 8000, true);
    add_bool("main_found", main_h != nullptr);
    bool all_ok = main_h != nullptr;
    if (main_h) {
        SetForegroundWindow(main_h);
        Sleep(500);
        RECT mr{}; GetWindowRect(main_h, &mr);
        add_int("main_w", mr.right - mr.left);
        add_int("main_h", mr.bottom - mr.top);
        add_bool("main_clipchildren", (GetWindowLongW(main_h, GWL_STYLE) & WS_CLIPCHILDREN) != 0);

        // 1. Popover via visible 控制台 button (x=58, y=26)
        click_client(main_h, 58, 26);
        Sleep(400);
        HWND pop_h = wait_class(L"WingpinCommandBox", 3000, true);
        add_bool("popover_opened_from_home_btn", pop_h != nullptr);
        bool pop_ok = false;
        if (pop_h) {
            RECT pr{}; GetWindowRect(pop_h, &pr);
            add_bool("popover_beside_main", pr.left >= mr.right - 2 || pr.right <= mr.left + 2 || pr.top >= mr.bottom - 2);
            HWND comp = GetDlgItem(pop_h, 3);
            bool vis = comp && IsWindowVisible(comp);
            bool foc = comp && (focused_of(pop_h) == comp);
            add_bool("popover_composer_visible_on_open", vis);
            add_bool("popover_composer_autofocused", foc);
            // Type immediately without clicking composer!
            send_text(L"hello-task");
            std::string ctxt = utf8(edit_text(comp));
            add_str("popover_composer_text", ctxt);
            // Ctrl+A + Backspace
            send_vk('A', true);
            send_vk(VK_BACK);
            bool cleared = edit_len(comp) == 0;
            add_bool("popover_ctrl_a_cleared", cleared);
            // Expand details via status badge (x=196, y=28)
            int hb = pr.bottom - pr.top;
            click_client(pop_h, 196, 28);
            Sleep(300);
            GetWindowRect(pop_h, &pr);
            bool expanded = (pr.bottom - pr.top) > hb + 100;
            add_bool("popover_expanded", expanded);
            // Open live model dropdown? Click 语音答复 toggle (x=268, y=306) & verify visual change via WM? No, skip live.
            // Close with Escape from composer
            click_client(pop_h, 140, 80);
            send_vk(VK_ESCAPE);
            Sleep(250);
            bool esc_closed = !IsWindowVisible(pop_h);
            add_bool("popover_esc_closed", esc_closed);
            pop_ok = vis && foc && (ctxt == "hello-task") && cleared && expanded && esc_closed;
        }

        // 2. Test Home Theme & Language toggles persistence!
        SetForegroundWindow(main_h);
        Sleep(250);
        // On Zh (status_w=63): status_x=561, power=539, globe=503, theme=467
        click_client(main_h, 467, 26); // Light -> Dark
        Sleep(200);
        std::string p_dark = read_file(prefs);
        bool theme_toggled = has_pref(p_dark, "\"theme\": 2") || has_pref(p_dark, "\"theme\":2");
        add_bool("home_theme_btn_ok", theme_toggled);
        click_client(main_h, 467, 26); // Dark -> Light
        Sleep(200);

        click_client(main_h, 503, 26); // Zh -> En
        Sleep(250);
        std::string p_en = read_file(prefs);
        bool lang_toggled = has_pref(p_en, "\"language\": \"en\"") || has_pref(p_en, "\"language\":\"en\"");
        add_bool("home_lang_btn_ok", lang_toggled);
        // In En (status_w=90): status_x=534, power=512, globe=476, theme=440
        click_client(main_h, 476, 26); // En -> Zh
        Sleep(250);

        // 3. Test 任务模型 page (all 3 edits, toast non-overlap, Tab cycling, provider switch, Save, Catalog!)
        click_client(main_h, 550, 210);
        Sleep(400);
        HWND model_e = GetDlgItem(main_h, 2);
        HWND task_k = GetDlgItem(main_h, 5);
        HWND live_k = GetDlgItem(main_h, 6);
        bool m_vis = model_e && IsWindowVisible(model_e);
        bool tk_vis = task_k && IsWindowVisible(task_k);
        bool lk_vis = live_k && IsWindowVisible(live_k);
        add_bool("models_model_edit_visible", m_vis);
        add_bool("models_task_key_visible", tk_vis);
        add_bool("models_live_key_visible", lk_vis);

        // Switch provider to DeepSeek (4th card: x=540, y=141)
        click_client(main_h, 540, 141);
        Sleep(250);
        std::string p_prov = read_file(prefs);
        bool prov_ok = has_pref(p_prov, "\"provider\": 3") || has_pref(p_prov, "\"provider\":3");
        add_bool("models_provider_btn_ok", prov_ok);

        // Click padding edge of 模型名称 (x=162, y=249) and type "deepseek-chat" + Enter!
        click_client(main_h, 162, 249);
        bool m_foc = focused_of(main_h) == model_e;
        add_bool("model_edit_padding_focused", m_foc);
        send_text(L"deepseek-chat");
        std::string mtxt = utf8(edit_text(model_e));
        add_str("model_edit_text", mtxt);
        send_vk(VK_RETURN); // Save! Shows header toast!
        Sleep(300);
        std::string p_mod = read_file(prefs);
        bool model_saved = has_pref(p_mod, "deepseek-chat");
        add_bool("model_enter_saved_ok", model_saved);

        // IMMEDIATELY click Live API Key edit (x=250, y=360) WHILE header toast is active!
        click_client(main_h, 250, 360);
        bool lk_foc = focused_of(main_h) == live_k;
        add_bool("live_key_focused_with_toast", lk_foc);
        send_text(L"sk-synthetic-99");
        int lk_len = edit_len(live_k);
        add_int("live_key_len_with_toast", lk_len);

        // Test Tab wraps Live Key -> Model Name -> Task Key!
        send_vk(VK_TAB);
        Sleep(120);
        HWND foc1 = focused_of(main_h);
        send_vk(VK_TAB);
        Sleep(120);
        HWND foc2 = focused_of(main_h);
        bool tab_ok = (foc1 == model_e) && (foc2 == task_k);
        add_bool("tab_cycles_model_task_live_ok", tab_ok);
        send_text(L"sk-task-1234");
        int tk_len = edit_len(task_k);
        add_int("task_key_len", tk_len);
        // Clear both synthetic keys immediately without saving.
        SendMessageW(task_k, WM_SETTEXT, 0, (LPARAM)L"");
        SendMessageW(live_k, WM_SETTEXT, 0, (LPARAM)L"");

        // Click Gemini Live ▾ dropdown (x=220, y=330) -> verify popup menu appears and closes cleanly on Esc!
        click_client(main_h, 220, 330);
        Sleep(250);
        HWND menu_h = FindWindowW(L"#32768", nullptr);
        bool menu_ok = menu_h != nullptr;
        add_bool("live_model_menu_opened", menu_ok);
        send_vk(VK_ESCAPE);
        Sleep(200);

        // Click 目录… button (x=564, y=249) -> confirm native catalog opens & closes!
        click_client(main_h, 564, 249);
        HWND cat_h = wait_class(L"WingpinModelCatalog", 3000, true);
        add_bool("model_catalog_opened", cat_h != nullptr);
        if (cat_h) { PostMessageW(cat_h, WM_CLOSE, 0, 0); Sleep(250); }

        // Back < (32, 53)
        SetForegroundWindow(main_h);
        Sleep(200);
        click_client(main_h, 32, 53);
        Sleep(250);

        // 4. Test 操作体验 buttons persistence! (x=506, y=332)
        click_client(main_h, 506, 332);
        Sleep(300);
        // 画质 1080p (tile_w=194.67, left_w=399.33, quality_w=87.83, i=1 -> x=18+15+93.83+44=171, y=307)
        click_client(main_h, 171, 307);
        Sleep(200);
        std::string p_q = read_file(prefs);
        bool q_ok = has_pref(p_q, "\"quality\": 1") || has_pref(p_q, "\"quality\":1");
        add_bool("experience_quality_btn_ok", q_ok);

        // 高级设置 tab (tabs_x=113, i=1 -> x=268, y=104)
        click_client(main_h, 268, 104);
        Sleep(250);
        // 点击特效: 轻量 (x=422, y=200) -> 关闭 (x=549, y=200) -> 光环与碎光 (x=296, y=200)
        click_client(main_h, 422, 200);
        Sleep(180);
        std::string p_sp_sub = read_file(prefs);
        bool spark_subtle_ok = has_pref(p_sp_sub, "\"spark_level\": \"subtle\"") || has_pref(p_sp_sub, "\"spark_level\":\"subtle\"");
        click_client(main_h, 549, 200);
        Sleep(180);
        std::string p_sp_off = read_file(prefs);
        bool spark_off_ok = has_pref(p_sp_off, "\"spark_level\": \"off\"") || has_pref(p_sp_off, "\"spark_level\":\"off\"");
        click_client(main_h, 296, 200);
        Sleep(180);
        // 渐变屏幕边缘 toggle (x=105, y=348)
        click_client(main_h, 105, 348);
        Sleep(180);
        // 失败上限 + (retry.x=202, + center x=319, y=359)
        click_client(main_h, 319, 359);
        Sleep(200);
        // 低延迟单窗口 toggle (x=490, y=337)
        click_client(main_h, 490, 337);
        Sleep(200);
        std::string p_adv = read_file(prefs);
        bool edge_ok = has_pref(p_adv, "\"edge_glow\": false") || has_pref(p_adv, "\"edge_glow\":false");
        bool spark_full_ok = has_pref(p_adv, "\"spark_level\": \"full\"") || has_pref(p_adv, "\"spark_level\":\"full\"");
        bool refusals_ok = has_pref(p_adv, "\"max_refusals\": 4") || has_pref(p_adv, "\"max_refusals\":4");
        bool lowlat_ok = has_pref(p_adv, "\"low_latency_window\": true") || has_pref(p_adv, "\"low_latency_window\":true");
        add_bool("experience_spark_subtle_ok", spark_subtle_ok);
        add_bool("experience_spark_off_ok", spark_off_ok);
        add_bool("experience_spark_full_ok", spark_full_ok);
        add_bool("experience_edge_glow_toggle_ok", edge_ok);
        add_bool("experience_refusals_plus_ok", refusals_ok);
        add_bool("experience_low_latency_toggle_ok", lowlat_ok);
        // Back <
        click_client(main_h, 32, 53);
        Sleep(250);

        // 5. Test 任务记录 search edit (x=188, y=332)
        click_client(main_h, 188, 332);
        Sleep(300);
        HWND hist_e = GetDlgItem(main_h, 1);
        bool h_vis = hist_e && IsWindowVisible(hist_e);
        click_client(main_h, 120, 107);
        send_text(L"demo");
        std::string htxt = utf8(edit_text(hist_e));
        send_vk(VK_ESCAPE);
        Sleep(200);
        bool h_clr = edit_len(hist_e) == 0;
        add_bool("history_edit_visible", h_vis);
        add_str("history_edit_text", htxt);
        add_bool("history_esc_cleared", h_clr);
        click_client(main_h, 32, 53);
        Sleep(200);

        // Clean exit.
        PostMessageW(main_h, WM_CLOSE, 0, 0);
        if (WaitForSingleObject(pi.hProcess, 4000) == WAIT_TIMEOUT) TerminateProcess(pi.hProcess, 0);

        all_ok = pop_ok && theme_toggled && lang_toggled && m_vis && tk_vis && lk_vis &&
                 prov_ok && m_foc && (mtxt == "deepseek-chat") && model_saved &&
                 lk_foc && (lk_len == 15) && tab_ok && (tk_len == 12) && menu_ok &&
                 cat_h && q_ok && spark_subtle_ok && spark_off_ok && spark_full_ok && edge_ok &&
                 refusals_ok && lowlat_ok && h_vis && (htxt == "demo") && h_clr;
    } else {
        TerminateProcess(pi.hProcess, 1);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    // Also park cursor cleanly in bottom-right safe spot before exiting so benchmarks don't hover title bars.
    SetCursorPos(1200, 680);
    // Restore original user preferences exactly.
    if (had_prefs) std::ofstream(prefs, std::ios::binary) << orig_prefs;
    else fs::remove(prefs);

    report += std::string("  \"ok\": ") + (all_ok ? "true" : "false") + "\n}\n";
    std::ofstream(out / L"audit.json") << report;
    printf("%s", report.c_str());
    return all_ok ? 0 : 1;
}
#endif
