#ifndef _WIN32
int main() { return 0; }
#else
#include <windows.h>
#include <shellapi.h>

#include <chrono>
#include <cstdio>
#include <string>

namespace {

constexpr int kBtnStep1 = 101;
constexpr int kBtnStep2 = 102;
constexpr int kBtnStep3 = 103;
constexpr int kBtnReset = 104;
constexpr int kEditNote = 201;
constexpr int kEditSecret = 202;
constexpr int kTimerAnim = 1;

HWND g_status = nullptr;
HWND g_secret = nullptr;
int g_stage = 0;
int g_tick = 0;
bool g_show_secret = false;
std::wstring g_state_file;
std::wstring g_cmd_file;
std::string g_last_cmd;
double g_last_click_s = 0.0;

double now_s() {
    using clock = std::chrono::steady_clock;
    return std::chrono::duration<double>(clock::now().time_since_epoch()).count();
}

void write_state(HWND hwnd) {
    if (g_state_file.empty()) return;
    RECT wr{};
    GetWindowRect(hwnd, &wr);
    wchar_t buf[512]{};
    swprintf(buf, std::size(buf),
             L"{\"pid\":%lu,\"hwnd\":%llu,\"stage\":%d,\"done\":%s,\"secret\":%s,\"last_click_s\":%.6f,"
             L"\"x\":%ld,\"y\":%ld,\"w\":%ld,\"h\":%ld}\n",
             GetCurrentProcessId(), static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(hwnd)),
             g_stage, (g_stage == 3 ? L"true" : L"false"), (g_show_secret ? L"true" : L"false"),
             g_last_click_s, wr.left, wr.top, wr.right - wr.left, wr.bottom - wr.top);
    FILE* f = _wfopen(g_state_file.c_str(), L"wb");
    if (f) {
        const int n = WideCharToMultiByte(CP_UTF8, 0, buf, -1, nullptr, 0, nullptr, nullptr);
        if (n > 1) {
            std::string u(static_cast<size_t>(n - 1), '\0');
            WideCharToMultiByte(CP_UTF8, 0, buf, -1, u.data(), n - 1, nullptr, nullptr);
            fwrite(u.data(), 1, u.size(), f);
        }
        fclose(f);
    }
}

void update_label() {
    if (!g_status) return;
    wchar_t text[128]{};
    if (g_stage == 3) swprintf(text, std::size(text), L"DONE 3/3");
    else swprintf(text, std::size(text), L"READY %d/3", g_stage);
    SetWindowTextW(g_status, text);
}

void apply_cmd(HWND hwnd, const std::string& cmd) {
    const auto sep = cmd.find(':');
    const std::string verb = sep == std::string::npos ? cmd : cmd.substr(0, sep);
    if (verb == "reset") {
        g_stage = 0;
        update_label();
        InvalidateRect(hwnd, nullptr, TRUE);
    } else if (verb == "secret_on") {
        g_show_secret = true;
        if (!g_secret) {
            g_secret = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"SyntheticSecret123",
                                       WS_CHILD | WS_VISIBLE | ES_PASSWORD | ES_AUTOHSCROLL,
                                       26, 210, 320, 32, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kEditSecret)),
                                       GetModuleHandleW(nullptr), nullptr);
        } else {
            ShowWindow(g_secret, SW_SHOW);
        }
    } else if (verb == "secret_off") {
        g_show_secret = false;
        if (g_secret) ShowWindow(g_secret, SW_HIDE);
    } else if (verb == "move") {
        RECT r{};
        GetWindowRect(hwnd, &r);
        SetWindowPos(hwnd, nullptr, r.left + 80, r.top + 40, r.right - r.left, r.bottom - r.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
    } else if (verb == "quit") {
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
        return;
    }
    write_state(hwnd);
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            g_status = CreateWindowW(L"STATIC", L"READY 0/3", WS_CHILD | WS_VISIBLE | SS_CENTER,
                                     26, 18, 420, 32, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
            CreateWindowW(L"BUTTON", L"Step 1", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                          26, 66, 124, 42, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kBtnStep1)),
                          GetModuleHandleW(nullptr), nullptr);
            CreateWindowW(L"BUTTON", L"Step 2", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                          168, 66, 124, 42, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kBtnStep2)),
                          GetModuleHandleW(nullptr), nullptr);
            CreateWindowW(L"BUTTON", L"Step 3", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                          310, 66, 124, 42, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kBtnStep3)),
                          GetModuleHandleW(nullptr), nullptr);
            CreateWindowW(L"BUTTON", L"Reset", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                          310, 126, 124, 34, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kBtnReset)),
                          GetModuleHandleW(nullptr), nullptr);
            CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                            26, 126, 266, 34, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kEditNote)),
                            GetModuleHandleW(nullptr), nullptr);
            SetTimer(hwnd, kTimerAnim, 33, nullptr);
            write_state(hwnd);
            return 0;
        }
        case WM_COMMAND: {
            const int id = LOWORD(wp);
            if (id == kBtnStep1) {
                g_stage = 1;
                g_last_click_s = now_s();
            } else if (id == kBtnStep2 && g_stage >= 1) {
                g_stage = 2;
                g_last_click_s = now_s();
            } else if (id == kBtnStep3 && g_stage >= 2) {
                g_stage = 3;
                g_last_click_s = now_s();
            } else if (id == kBtnReset) {
                g_stage = 0;
                g_last_click_s = now_s();
            }
            update_label();
            InvalidateRect(hwnd, nullptr, FALSE);
            write_state(hwnd);
            return 0;
        }
        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
            g_last_click_s = now_s();
            write_state(hwnd);
            return 0;
        case WM_TIMER: {
            ++g_tick;
            RECT bar{26, 174, 434, 198};
            InvalidateRect(hwnd, &bar, FALSE);
            if (!g_cmd_file.empty()) {
                FILE* f = _wfopen(g_cmd_file.c_str(), L"rb");
                if (f) {
                    char buf[256]{};
                    const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
                    fclose(f);
                    std::string s(buf, n);
                    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ')) s.pop_back();
                    if (!s.empty() && s != g_last_cmd) {
                        g_last_cmd = s;
                        apply_cmd(hwnd, s);
                    }
                }
            }
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT cr{};
            GetClientRect(hwnd, &cr);
            HBRUSH bg = CreateSolidBrush(g_stage == 3 ? RGB(22, 101, 52) : g_stage == 2 ? RGB(30, 64, 175)
                                        : g_stage == 1 ? RGB(109, 40, 217) : RGB(15, 23, 42));
            FillRect(hdc, &cr, bg);
            DeleteObject(bg);

            // Moving animation bar for FPS / frame-freshness verification.
            RECT track{26, 174, 434, 198};
            HBRUSH trk = CreateSolidBrush(RGB(30, 41, 59));
            FillRect(hdc, &track, trk);
            DeleteObject(trk);
            const int x = 28 + ((g_tick * 7) % 372);
            RECT dot{x, 176, x + 32, 196};
            HBRUSH accent = CreateSolidBrush(g_stage == 3 ? RGB(74, 222, 128) : RGB(56, 189, 248));
            FillRect(hdc, &dot, accent);
            DeleteObject(accent);

            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR cmdline, int) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i + 1 < argc; ++i) {
        if (wcscmp(argv[i], L"--state") == 0) g_state_file = argv[i + 1];
        if (wcscmp(argv[i], L"--cmd") == 0) g_cmd_file = argv[i + 1];
    }
    if (argv) LocalFree(argv);
    (void)cmdline;

    WNDCLASSW wc{};
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = inst;
    wc.lpszClassName = L"WingpinIsolatedFixture";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassW(&wc);

    HWND hwnd = CreateWindowExW(WS_EX_APPWINDOW, wc.lpszClassName, L"Wingpin Test Fixture",
                                WS_OVERLAPPEDWINDOW & ~WS_MAXIMIZEBOX, 140, 120, 480, 320,
                                nullptr, nullptr, inst, nullptr);
    if (!hwnd) return 1;
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
#endif
