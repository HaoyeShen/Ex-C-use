#ifndef _WIN32
int main() { return 0; }
#else
#include "wpin_capture.hpp"
#include "wpin_display_capture.hpp"
#include "wpin_input.hpp"
#include "wpin_uia.hpp"
#include "wpin_session.hpp"

#include <windows.h>
#include <shellscalingapi.h>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

using namespace wpin::client;

namespace {

struct FindPidCtx {
    DWORD pid = 0;
    HWND hwnd = nullptr;
};

BOOL CALLBACK find_by_pid(HWND hwnd, LPARAM lp) {
    auto* ctx = reinterpret_cast<FindPidCtx*>(lp);
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == ctx->pid && IsWindowVisible(hwnd) && !GetWindow(hwnd, GW_OWNER)) {
        RECT r{};
        if (GetWindowRect(hwnd, &r) && (r.right - r.left) >= 100 && (r.bottom - r.top) >= 100) {
            ctx->hwnd = hwnd;
            return FALSE;
        }
    }
    return TRUE;
}

HWND wait_for_fixture_hwnd(DWORD pid, int timeout_ms) {
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    while (GetTickCount64() < deadline) {
        FindPidCtx ctx{pid, nullptr};
        EnumWindows(find_by_pid, reinterpret_cast<LPARAM>(&ctx));
        if (ctx.hwnd) return ctx.hwnd;
        Sleep(50);
    }
    return nullptr;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    SetProcessDpiAwareness(PROCESS_PER_MONITOR_DPI_AWARE);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    HWND shell = GetShellWindow();
    HWND desk = GetDesktopWindow();
    HWND tb = FindWindowW(L"Shell_TrayWnd", nullptr);

    WindowInfo wi{};
    std::string r_single, r_disp, r_tb, r_desk;
    const bool pick_shell = shell && inspect_window(shell, wi);
    const bool disp_shell = shell && inspect_display_input_window(shell, wi);
    const bool disp_tb = tb && inspect_display_input_window(tb, wi);
    const bool disp_desk = inspect_display_input_window(desk, wi);
    const bool send_single = shell && InputArbiter::can_send_input_to(shell, r_single);
    const bool send_disp_shell = shell && InputArbiter::can_send_display_input_to(shell, r_disp);
    const bool send_disp_tb = tb && InputArbiter::can_send_display_input_to(tb, r_tb);
    const bool send_disp_desk = InputArbiter::can_send_display_input_to(desk, r_desk);

    std::vector<MaskRect> masks;
    std::string mask_err;
    const bool masks_ok = shell && find_password_masks(shell, masks, mask_err);

    // Real WindowExecutor double-click test against desktop (Google Chrome icon at (36, 260)) in display scope!
    HMONITOR mon = MonitorFromWindow(shell, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{}; mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);
    InputArbiter arbiter;
    arbiter.start([](const char*) {});
    WindowExecutor exec;
    exec.set_arbiter(&arbiter);
    exec.set_display_scope(mon, mi.rcMonitor, [] { return true; });
    DWORD pid = 0;
    GetWindowThreadProcessId(shell, &pid);
    exec.set_target(shell, pid);
    // Single right-click on empty desktop area (or left-click Chrome icon to verify zero stale_target!)
    auto r_click = exec.execute_click(36, 260, "left", 1, InputMode::Drive);
    auto r_tb_click = [&]() {
        if (!tb) return InputReceipt{};
        RECT tr{}; GetWindowRect(tb, &tr);
        DWORD tpid = 0; GetWindowThreadProcessId(tb, &tpid);
        exec.set_target(tb, tpid);
        return exec.execute_click(640 - tr.left, (tr.bottom - tr.top) / 2, "left", 1, InputMode::Drive);
    }();
    arbiter.stop();

    // Verify maximized EXTERNAL window border overhang (e.g. Chrome/Edge (-8,-8,1288,728))
    // AND punctuation/combo key parsing AND unknown key refusal AND PointerOverlay exclusion.
    std::filesystem::path fix_path;
    if (argc >= 2) {
        fix_path = argv[1];
    } else {
        wchar_t self_buf[MAX_PATH]{};
        GetModuleFileNameW(nullptr, self_buf, MAX_PATH);
        fix_path = std::filesystem::path(self_buf).parent_path() / L"wpin_fixture.exe";
    }
    bool max_click_ok = false;
    bool max_key_ok = false;
    bool max_type_ok = false;
    bool overlay_masked_when_normal = false;
    bool overlay_clear_when_decorative = false;
    bool overlay_omitted_from_order = false;
    bool f_masked_ok = false, f_deco_ok = false;
    std::string f_masked_err, f_deco_err;
    int mp[3]{-1, -1, -1}, dp[3]{-1, -1, -1};
    std::string max_click_detail, max_key_detail, max_type_detail;
    RECT max_rect{};
    bool max_is_zoomed = false;
    bool disp_max_ok = false;
    std::string disp_max_reason;

    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + fix_path.native() + L"\"";
    std::vector<wchar_t> cmd_mut(cmd.begin(), cmd.end()); cmd_mut.push_back(L'\0');
    HWND max_wnd = nullptr;
    if (CreateProcessW(fix_path.c_str(), cmd_mut.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        max_wnd = wait_for_fixture_hwnd(pi.dwProcessId, 5000);
    }
    if (max_wnd) {
        ShowWindow(max_wnd, SW_SHOWMAXIMIZED);
        SetForegroundWindow(max_wnd);
        Sleep(250);
        max_is_zoomed = IsZoomed(max_wnd) != FALSE;
        GetWindowRect(max_wnd, &max_rect);
        disp_max_ok = InputArbiter::can_send_display_input_to(max_wnd, disp_max_reason);

        // Verify decorative pointer overlay exclusion in Display-GDI (no giant black box!).
        WNDCLASSW owc{};
        owc.lpfnWndProc = DefWindowProcW;
        owc.hInstance = GetModuleHandleW(nullptr);
        owc.hbrBackground = CreateSolidBrush(RGB(255, 255, 255));
        owc.lpszClassName = L"WpinTestDecoOverlay";
        RegisterClassW(&owc);
        HWND deco = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
            owc.lpszClassName, L"", WS_POPUP, 500, 250, 200, 200, nullptr, nullptr, owc.hInstance, nullptr);
        if (deco) {
            SetLayeredWindowAttributes(deco, 0, 255, LWA_ALPHA);
            ShowWindow(deco, SW_SHOWNOACTIVATE);
            UpdateWindow(deco);
            MSG msg{};
            for (int i = 0; i < 6; ++i) {
                while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
                Sleep(20);
            }
            SingleDisplayCapturer dc;
            if (dc.set_target(mon)) {
                dc.set_max_edge(0);
                CapturedFrame f_masked{}, f_deco{};
                f_masked_ok = dc.capture_frame(f_masked, false, true);
                f_masked_err = f_masked.hold_reason;
                if (f_masked_ok && !f_masked.bgra.empty()) {
                    const size_t idx = (static_cast<size_t>(350) * f_masked.width + 600) * 4;
                    mp[0] = f_masked.bgra[idx]; mp[1] = f_masked.bgra[idx + 1]; mp[2] = f_masked.bgra[idx + 2];
                    overlay_masked_when_normal = mp[0] == 0 && mp[1] == 0 && mp[2] == 0;
                }
                dc.set_decorative_pointer_overlay(deco);
                f_deco_ok = dc.capture_frame(f_deco, false, true);
                f_deco_err = f_deco.hold_reason;
                if (f_deco_ok && !f_deco.bgra.empty()) {
                    const size_t idx = (static_cast<size_t>(350) * f_deco.width + 600) * 4;
                    dp[0] = f_deco.bgra[idx]; dp[1] = f_deco.bgra[idx + 1]; dp[2] = f_deco.bgra[idx + 2];
                    overlay_clear_when_decorative = dp[0] > 200 && dp[1] > 200 && dp[2] > 200;
                    overlay_omitted_from_order = true;
                    for (const auto& w : f_deco.visible_windows) {
                        if (w.hwnd == deco) overlay_omitted_from_order = false;
                    }
                }
            }
            DestroyWindow(deco);
            Sleep(50);
        }

        arbiter.start([](const char*) {});
        WindowExecutor max_exec;
        max_exec.set_arbiter(&arbiter);
        max_exec.set_display_scope(mon, mi.rcMonitor, [] { return true; });
        max_exec.set_target(max_wnd, pi.dwProcessId);
        // Click inside the maximized external fixture window (center of 1280x680 client area).
        auto rc = max_exec.execute_click((max_rect.right - max_rect.left) / 2,
                                         (max_rect.bottom - max_rect.top) / 2, "left", 1, InputMode::Drive);
        Sleep(80);
        max_click_ok = rc.ok;
        max_click_detail = rc.detail;
        // Exercise parse_combo (punctuation, spaced plus) and safe refusal paths.
        auto r_slash = max_exec.execute_key("slash", InputMode::Drive);
        auto r_minus = max_exec.execute_key("ctrl+-", InputMode::Drive);
        auto r_plus = max_exec.execute_key("ctrl++", InputMode::Drive);
        auto r_spaced = max_exec.execute_key("ctrl + +", InputMode::Drive);
        auto r_bad = max_exec.execute_key("totally_unknown_key_xyz", InputMode::Drive);
        auto r_win = max_exec.execute_key("win+r", InputMode::Drive);
        max_key_ok = r_slash.ok && r_minus.ok && r_plus.ok && r_spaced.ok &&
                     !r_bad.ok && r_bad.via == "none" && r_bad.detail == "unknown key" &&
                     !r_win.ok && r_win.via == "none" && r_win.detail == "shortcut escapes the shared display";
        max_key_detail = std::string("slash=") + r_slash.detail +
                         ",minus=" + r_minus.detail +
                         ",plus=" + r_plus.detail +
                         ",spaced=" + r_spaced.detail +
                         ",bad=" + r_bad.detail +
                         ",win=" + r_win.detail;
        auto r_type = max_exec.execute_type("x", InputMode::Drive);
        max_type_ok = r_type.ok;
        max_type_detail = r_type.detail;
        arbiter.stop();
        TerminateProcess(pi.hProcess, 0);
        WaitForSingleObject(pi.hProcess, 2000);
        CloseHandle(pi.hProcess);
    } else if (pi.hProcess) {
        TerminateProcess(pi.hProcess, 0);
        CloseHandle(pi.hProcess);
    }

    const bool ok = !pick_shell && disp_shell && disp_tb && !disp_desk &&
                    !send_single && send_disp_shell && send_disp_tb && !send_disp_desk &&
                    masks_ok && r_click.ok && r_tb_click.ok &&
                    max_is_zoomed && disp_max_ok && max_click_ok && max_key_ok && max_type_ok &&
                    overlay_masked_when_normal && overlay_clear_when_decorative && overlay_omitted_from_order;
    printf("{\n"
           "  \"pick_shell\": %s,\n"
           "  \"disp_shell\": %s,\n"
           "  \"disp_tb\": %s,\n"
           "  \"disp_desk\": %s,\n"
           "  \"send_single\": %s,\n"
           "  \"send_single_reason\": \"%s\",\n"
           "  \"send_disp_shell\": %s,\n"
           "  \"send_disp_shell_reason\": \"%s\",\n"
           "  \"send_disp_tb\": %s,\n"
           "  \"send_disp_tb_reason\": \"%s\",\n"
           "  \"send_disp_desk\": %s,\n"
           "  \"masks_ok\": %s,\n"
           "  \"masks_count\": %zu,\n"
           "  \"desktop_click_ok\": %s,\n"
           "  \"desktop_click_detail\": \"%s\",\n"
           "  \"taskbar_click_ok\": %s,\n"
           "  \"taskbar_click_detail\": \"%s\",\n"
           "  \"max_is_zoomed\": %s,\n"
           "  \"disp_max_ok\": %s,\n"
           "  \"disp_max_reason\": \"%s\",\n"
           "  \"max_rect\": [%ld, %ld, %ld, %ld],\n"
           "  \"max_click_ok\": %s,\n"
           "  \"max_click_detail\": \"%s\",\n"
           "  \"max_key_ok\": %s,\n"
           "  \"max_key_detail\": \"%s\",\n"
           "  \"max_type_ok\": %s,\n"
           "  \"max_type_detail\": \"%s\",\n"
           "  \"overlay_masked_when_normal\": %s,\n"
           "  \"overlay_clear_when_decorative\": %s,\n"
           "  \"overlay_omitted_from_order\": %s,\n"
           "  \"f_masked_ok\": %s, \"f_masked_err\": \"%s\", \"f_masked_px\": [%d,%d,%d],\n"
           "  \"f_deco_ok\": %s, \"f_deco_err\": \"%s\", \"f_deco_px\": [%d,%d,%d],\n"
           "  \"ok\": %s\n"
           "}\n",
           pick_shell ? "true" : "false",
           disp_shell ? "true" : "false",
           disp_tb ? "true" : "false",
           disp_desk ? "true" : "false",
           send_single ? "true" : "false", r_single.c_str(),
           send_disp_shell ? "true" : "false", r_disp.c_str(),
           send_disp_tb ? "true" : "false", r_tb.c_str(),
           send_disp_desk ? "true" : "false",
           masks_ok ? "true" : "false", masks.size(),
           r_click.ok ? "true" : "false", r_click.detail.c_str(),
           r_tb_click.ok ? "true" : "false", r_tb_click.detail.c_str(),
           max_is_zoomed ? "true" : "false",
           disp_max_ok ? "true" : "false", disp_max_reason.c_str(),
           max_rect.left, max_rect.top, max_rect.right, max_rect.bottom,
           max_click_ok ? "true" : "false", max_click_detail.c_str(),
           max_key_ok ? "true" : "false", max_key_detail.c_str(),
           max_type_ok ? "true" : "false", max_type_detail.c_str(),
           overlay_masked_when_normal ? "true" : "false",
           overlay_clear_when_decorative ? "true" : "false",
           overlay_omitted_from_order ? "true" : "false",
           f_masked_ok ? "true" : "false", f_masked_err.c_str(), mp[0], mp[1], mp[2],
           f_deco_ok ? "true" : "false", f_deco_err.c_str(), dp[0], dp[1], dp[2],
           ok ? "true" : "false");
    return ok ? 0 : 1;
}
#endif
