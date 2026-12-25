#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellscalingapi.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "../client/wpin_capture.hpp"
#include "../client/wpin_password_guard.hpp"
#include "../client/wpin_uia.hpp"

namespace fs = std::filesystem;
using namespace wpin::client;

namespace {

HWND read_hwnd(const fs::path& state) {
    std::ifstream f(state, std::ios::binary);
    if (!f) return nullptr;
    std::string s((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    auto pos = s.find("\"hwnd\":");
    if (pos == std::string::npos) return nullptr;
    return reinterpret_cast<HWND>(static_cast<uintptr_t>(std::strtoull(s.c_str() + pos + 7, nullptr, 10)));
}

bool read_bool(const fs::path& state, const char* key) {
    std::ifstream f(state, std::ios::binary);
    if (!f) return false;
    std::string s((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return s.find(std::string("\"") + key + "\":true") != std::string::npos;
}

void write_cmd(const fs::path& p, const std::string& cmd) {
    FILE* f = _wfopen(p.c_str(), L"wb");
    if (f) { std::string l = cmd + "\n"; fwrite(l.data(), 1, l.size(), f); fclose(f); }
}

bool center_is_black(const CapturedFrame& fr, const MaskRect& m) {
    if (fr.bgra.empty() || fr.win_w <= 0 || fr.win_h <= 0) return false;
    const int cx = std::clamp((m.x + m.w / 2) * fr.width / fr.win_w, 0, fr.width - 1);
    const int cy = std::clamp((m.y + m.h / 2) * fr.height / fr.win_h, 0, fr.height - 1);
    const uint8_t* p = fr.bgra.data() + (static_cast<size_t>(cy) * fr.width + cx) * 4;
    return p[0] == 0 && p[1] == 0 && p[2] == 0;
}

bool capture_ref_pw_full(HWND hwnd, int w, int h, std::vector<uint8_t>& out) {
    HDC sdc = GetDC(nullptr), mdc = CreateCompatibleDC(sdc); ReleaseDC(nullptr, sdc);
    BITMAPINFO bmi{}; bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w; bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1; bmi.bmiHeader.biBitCount = 32; bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bm = CreateDIBSection(mdc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(mdc, bm);
    out.resize(static_cast<size_t>(w) * h * 4);
    std::memset(bits, 0, out.size());
    BOOL ok = PrintWindow(hwnd, mdc, 2) && GdiFlush();
    if (ok) std::memcpy(out.data(), bits, out.size());
    SelectObject(mdc, old); DeleteObject(bm); DeleteDC(mdc);
    return ok != FALSE;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    SetProcessDpiAwareness(PROCESS_PER_MONITOR_DPI_AWARE);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    fs::path fixture = argc >= 2 ? argv[1] : L"wpin_fixture.exe";
    fs::path dir = fs::path(L"C:\\WingpinExpB\\sec-run");
    std::error_code ec;
    fs::create_directories(dir, ec);
    fs::path state = dir / L"state.json", cmd = dir / L"cmd.txt";
    fs::remove(state, ec); fs::remove(cmd, ec);

    std::wstring cmdline = L"\"" + fixture.native() + L"\" --state \"" + state.native() + L"\" --cmd \"" + cmd.native() + L"\"";
    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(fixture.c_str(), cmdline.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return 2;
    CloseHandle(pi.hThread);
    HWND hwnd = nullptr;
    for (int i = 0; i < 100 && !hwnd; ++i) { Sleep(30); hwnd = read_hwnd(state); if (hwnd && !IsWindowVisible(hwnd)) hwnd = nullptr; }
    if (!hwnd) { TerminateProcess(pi.hProcess, 1); CloseHandle(pi.hProcess); return 2; }
    SetWindowPos(hwnd, HWND_TOPMOST, 40, 40, 480, 320, SWP_SHOWWINDOW);
    UpdateWindow(hwnd); Sleep(150);

    SingleWindowCapturer cap;
    cap.set_target(hwnd, false);
    cap.set_max_edge(1280);
    cap.set_mask_provider(find_password_masks);

    // Warm baseline (Frame 1 full, Frame 2..4 fast hybrid)
    CapturedFrame f;
    bool ok_warm = cap.capture_frame(f, false, true) && cap.capture_frame(f, false, true) && cap.capture_frame(f, false, true);
    bool hit_before = uia_guard::is_verified_pure_win32_window(hwnd);

    // Non-client pixel exactness vs fresh PW_RENDERFULLCONTENT
    RECT wr{}, cr{}; POINT c0{0, 0};
    GetWindowRect(hwnd, &wr); GetClientRect(hwnd, &cr); ClientToScreen(hwnd, &c0);
    int w = wr.right - wr.left, h = wr.bottom - wr.top;
    int ox = c0.x - wr.left, oy = c0.y - wr.top, cw = cr.right - cr.left, ch = cr.bottom - cr.top;
    std::vector<uint8_t> ref;
    bool ref_ok = capture_ref_pw_full(hwnd, w, h, ref);
    int nc_diff = 0;
    if (ref_ok && f.bgra.size() == ref.size()) {
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                if (x >= ox && x < ox + cw && y >= oy && y < oy + ch) continue;
                size_t i = (static_cast<size_t>(y) * w + x) * 4;
                int d = std::abs(int(f.bgra[i]) - int(ref[i])) + std::abs(int(f.bgra[i+1]) - int(ref[i+1])) +
                        std::abs(int(f.bgra[i+2]) - int(ref[i+2]));
                if (d > 2) nc_diff++;
            }
        }
    } else nc_diff = -1;

    // 1. Dynamic secret_on -> MUST mask on very first capture!
    write_cmd(cmd, "secret_on:1");
    for (int i = 0; i < 60 && !read_bool(state, "secret"); ++i) Sleep(20);
    Sleep(50);
    CapturedFrame f_sec;
    bool sec_cap_ok = cap.capture_frame(f_sec, false, true);
    bool sec_masked = sec_cap_ok && f_sec.password_masked && !f_sec.password_masks.empty() &&
                      center_is_black(f_sec, f_sec.password_masks.front());
    // Also verify second frame (fast path hit WITH active password mask!)
    CapturedFrame f_sec2;
    bool sec2_masked = cap.capture_frame(f_sec2, false, true) && f_sec2.password_masked &&
                       !f_sec2.password_masks.empty() && center_is_black(f_sec2, f_sec2.password_masks.front());

    // 2. Dynamic secret_off -> MUST clear mask!
    write_cmd(cmd, "secret_off:2");
    for (int i = 0; i < 60 && read_bool(state, "secret"); ++i) Sleep(20);
    Sleep(50);
    CapturedFrame f_clr;
    bool sec_cleared = cap.capture_frame(f_clr, false, true) && !f_clr.password_masked && f_clr.password_masks.empty();

    // 3. EM_SETPASSWORDCHAR('*') on existing normal Edit (no WinEvent fires!) -> MUST mask immediately!
    HWND edit1 = GetDlgItem(hwnd, 201);
    SendMessageW(edit1, EM_SETPASSWORDCHAR, static_cast<WPARAM>('*'), 0);
    CapturedFrame f_em;
    bool em_masked = cap.capture_frame(f_em, false, true) && f_em.password_masked &&
                     !f_em.password_masks.empty() && center_is_black(f_em, f_em.password_masks.front());
    SendMessageW(edit1, EM_SETPASSWORDCHAR, 0, 0);
    CapturedFrame f_em_clr;
    bool em_cleared = cap.capture_frame(f_em_clr, false, true) && !f_em_clr.password_masked;

    // 4. Title change invalidates chrome cache cleanly!
    SetWindowTextW(hwnd, L"Wingpin Renamed Title");
    CapturedFrame f_title;
    bool title_ok = cap.capture_frame(f_title, false, true);
    GetWindowRect(hwnd, &wr);
    bool title_ref_ok = capture_ref_pw_full(hwnd, w, h, ref);
    int title_nc_diff = 0;
    if (title_ref_ok && f_title.bgra.size() == ref.size()) {
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                if (x >= ox && x < ox + cw && y >= oy && y < oy + ch) continue;
                size_t i = (static_cast<size_t>(y) * w + x) * 4;
                int d = std::abs(int(f_title.bgra[i]) - int(ref[i])) + std::abs(int(f_title.bgra[i+1]) - int(ref[i+1])) +
                        std::abs(int(f_title.bgra[i+2]) - int(ref[i+2]));
                if (d > 2) title_nc_diff++;
            }
    } else title_nc_diff = -1;

    // 5. Window move refreshes mapping & chrome cleanly!
    write_cmd(cmd, "move:3");
    Sleep(120);
    CapturedFrame f_move;
    bool move_ok = cap.capture_frame(f_move, false, true) && f_move.win_x != wr.left;

    // 6. Verify forbidden provider descriptions are strictly rejected!
    bool desc_reject_ok = !uia_guard::is_builtin_uia_provider_desc("") &&
                          !uia_guard::is_builtin_uia_provider_desc("Chrome (unmanaged:chrome.dll)") &&
                          !uia_guard::is_builtin_uia_provider_desc("WPF (managed:UIAutomationProvider.dll)") &&
                          !uia_guard::is_builtin_uia_provider_desc("Foo (unmanaged:uiautomationcore.dll) (managed:x.dll)") &&
                          !uia_guard::is_builtin_uia_provider_desc("Foo (unmanaged:uiautomationcore.dll) (unmanaged:other.dll)") &&
                          uia_guard::is_builtin_uia_provider_desc(
                              "[pid:1,hwnd:0x2 Main:Nested [pid:3,hwnd:0x2 Annotation(parent link):Microsoft: Annotation Proxy (unmanaged:uiautomationcore.dll); Main:Microsoft: MSAA Proxy (unmanaged:uiautomationcore.dll)]; Nonclient:Microsoft: Non-Client Proxy (unmanaged:uiautomationcore.dll); Hwnd(parent link):Microsoft: HWND Proxy (unmanaged:uiautomationcore.dll)]");

    TerminateProcess(pi.hProcess, 0); WaitForSingleObject(pi.hProcess, 2000); CloseHandle(pi.hProcess);

    bool all_ok = ok_warm && hit_before && nc_diff == 0 && sec_masked && sec2_masked &&
                  sec_cleared && em_masked && em_cleared && title_ok && title_nc_diff == 0 &&
                  move_ok && desc_reject_ok;
    std::printf("{\"ok\":%s,\"warm\":%s,\"pure_win32\":%s,\"nc_diff\":%d,\"sec_masked\":%s,\"sec2_masked\":%s,"
                "\"sec_cleared\":%s,\"em_masked\":%s,\"em_cleared\":%s,\"title_ok\":%s,\"title_nc_diff\":%d,"
                "\"move_ok\":%s,\"desc_reject_ok\":%s}\n",
                all_ok ? "true" : "false", ok_warm ? "true" : "false", hit_before ? "true" : "false", nc_diff,
                sec_masked ? "true" : "false", sec2_masked ? "true" : "false", sec_cleared ? "true" : "false",
                em_masked ? "true" : "false", em_cleared ? "true" : "false", title_ok ? "true" : "false",
                title_nc_diff, move_ok ? "true" : "false", desc_reject_ok ? "true" : "false");
    return all_ok ? 0 : 1;
}
