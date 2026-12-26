#include "wpin_capture.hpp"
#include "wpin_capture_apartment.hpp"
#include "wpin_capture_image.hpp"
#include "wpin_password_guard.hpp"
#include "wpin_wgc.hpp"

#ifdef _WIN32

#include <dwmapi.h>
#include <shcore.h>
#include <shellscalingapi.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <tuple>
#include <chrono>
#include <cmath>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace wpin::client {
namespace {

constexpr uint32_t kWatermarkMagic = 0x57505331u; // "WPS1"

double steady_s() {
    using clock = std::chrono::steady_clock;
    return std::chrono::duration<double>(clock::now().time_since_epoch()).count();
}

std::string narrow_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

bool is_elevated_pid(DWORD pid) {
    HANDLE cur_tok = nullptr;
    HANDLE tgt_tok = nullptr;
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return false;
    bool higher = false;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &cur_tok) &&
        OpenProcessToken(proc, TOKEN_QUERY, &tgt_tok)) {
        auto read_il = [](HANDLE tok) -> DWORD {
            DWORD len = 0;
            GetTokenInformation(tok, TokenIntegrityLevel, nullptr, 0, &len);
            if (!len) return SECURITY_MANDATORY_MEDIUM_RID;
            std::vector<uint8_t> buf(len);
            if (!GetTokenInformation(tok, TokenIntegrityLevel, buf.data(), len, &len)) {
                return SECURITY_MANDATORY_MEDIUM_RID;
            }
            auto* til = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(buf.data());
            return *GetSidSubAuthority(til->Label.Sid,
                                       static_cast<DWORD>(*GetSidSubAuthorityCount(til->Label.Sid) - 1));
        };
        higher = read_il(tgt_tok) > read_il(cur_tok);
    }
    if (cur_tok) CloseHandle(cur_tok);
    if (tgt_tok) CloseHandle(tgt_tok);
    CloseHandle(proc);
    return higher;
}

double window_dpi_scale(HWND hwnd) {
    // Dynamic lookup for GetDpiForWindow (Win10 1607+), fallback to GetDpiForMonitor (Win8.1+).
    using PFN_GetDpiForWindow = UINT(WINAPI*)(HWND);
    static PFN_GetDpiForWindow get_dpi_win = reinterpret_cast<PFN_GetDpiForWindow>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
    if (get_dpi_win && hwnd) {
        const UINT d = get_dpi_win(hwnd);
        if (d > 0) return static_cast<double>(d) / 96.0;
    }
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    UINT dx = 96, dy = 96;
    if (mon && SUCCEEDED(GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dx, &dy)) && dx > 0) {
        return static_cast<double>(dx) / 96.0;
    }
    HDC hdc = GetDC(nullptr);
    const int logx = hdc ? GetDeviceCaps(hdc, LOGPIXELSX) : 96;
    if (hdc) ReleaseDC(nullptr, hdc);
    return std::max(1.0, logx / 96.0);
}

IWICImagingFactory* wic_factory() {
    thread_local ComPtr<IWICImagingFactory> factory;
    if (!factory) {
        if (!capture_detail::capture_worker_in_mta) CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.GetAddressOf()));
    }
    return factory.Get();
}

struct WindowScale {
    void nearest(const uint8_t* src, int sw, int sh, uint8_t* dst, int dw, int dh) {
        // Cache the exact sample positions used by the existing nearest-neighbor scaler.
        if (source_width != sw || columns.size() != static_cast<size_t>(dw)) {
            const float sx = static_cast<float>(sw) / static_cast<float>(dw);
            columns.resize(dw);
            for (int x = 0; x < dw; ++x) columns[x] = std::clamp(static_cast<int>(x * sx), 0, sw - 1) * 4;
            source_width = sw;
        }
        const float sy = static_cast<float>(sh) / static_cast<float>(dh);
        for (int y = 0; y < dh; ++y) {
            const int iy = std::clamp(static_cast<int>(y * sy), 0, sh - 1);
            const uint8_t* srow = src + static_cast<size_t>(iy) * sw * 4;
            uint8_t* drow = dst + static_cast<size_t>(y) * dw * 4;
            for (int x = 0; x < dw; ++x) {
                const uint8_t* sp = srow + columns[x];
                uint8_t* dp = drow + x * 4;
                dp[0] = sp[0];
                dp[1] = sp[1];
                dp[2] = sp[2];
                dp[3] = 255;
            }
        }
    }

    int source_width = 0;
    std::vector<int> columns;
};

struct ChromeKey {
    HWND hwnd = nullptr;
    DWORD pid = 0;
    int w = 0, h = 0, cw = 0, ch = 0, ox = 0, oy = 0;
    LONG_PTR style = 0;
    LONG_PTR exstyle = 0;
    UINT dpi = 0;
    uint64_t title_hash = 0;
    bool foreground = false;

    bool operator==(const ChromeKey&) const = default;
};

uint64_t hash_window_title(HWND hwnd) {
    wchar_t buf[512]{};
    const int n = GetWindowTextW(hwnd, buf, static_cast<int>(std::size(buf)));
    uint64_t h = 1469598103934665603ULL;
    for (int i = 0; i < n; ++i) {
        h ^= static_cast<uint64_t>(buf[i]);
        h *= 1099511628211ULL;
    }
    return h;
}

bool query_chrome_key(HWND hwnd, const RECT& wr, int w, int h, ChromeKey& key, bool& cursor_in_nc) {
    cursor_in_nc = false;
    key = {};
    if (!uia_guard::is_verified_pure_win32_window(hwnd)) return false;
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    if ((style & WS_CAPTION) != WS_CAPTION) return false;
    RECT cr{};
    POINT c0{0, 0};
    if (!GetClientRect(hwnd, &cr) || !ClientToScreen(hwnd, &c0)) return false;
    const int cw = cr.right - cr.left;
    const int ch = cr.bottom - cr.top;
    const int ox = c0.x - wr.left;
    const int oy = c0.y - wr.top;
    if (cw < 16 || ch < 16 || ox < 0 || oy < 0 || ox + cw > w || oy + ch > h) return false;
    if (ox == 0 && oy == 0 && cw == w && ch == h) return false;
    POINT cur{};
    if (GetCursorPos(&cur) && PtInRect(&wr, cur)) {
        const bool in_client = (cur.x >= c0.x && cur.x < c0.x + cw && cur.y >= c0.y && cur.y < c0.y + ch);
        if (!in_client) cursor_in_nc = true;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    UINT dx = 96, dy = 96;
    if (HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST)) {
        GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dx, &dy);
    }
    key.hwnd = hwnd;
    key.pid = pid;
    key.w = w;
    key.h = h;
    key.cw = cw;
    key.ch = ch;
    key.ox = ox;
    key.oy = oy;
    key.style = style;
    key.exstyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    key.dpi = dx;
    key.title_hash = hash_window_title(hwnd);
    key.foreground = (GetForegroundWindow() == hwnd);
    return true;
}

struct PrintWindowBitmap {
    ~PrintWindowBitmap() { reset(); }

    void reset() {
        if (pixels) SecureZeroMemory(pixels, static_cast<size_t>(width) * height * 4);
        if (bitmap) DeleteObject(bitmap);
        bitmap = nullptr;
        pixels = nullptr;
        width = height = 0;
        if (client_pixels) SecureZeroMemory(client_pixels, static_cast<size_t>(client_w) * client_h * 4);
        if (client_bitmap) DeleteObject(client_bitmap);
        client_bitmap = nullptr;
        client_pixels = nullptr;
        client_w = client_h = 0;
        if (!chrome_base.empty()) SecureZeroMemory(chrome_base.data(), chrome_base.size());
        chrome_base.clear();
        chrome_valid = false;
        chrome_key = {};
    }

    bool ensure_dib(HDC memory, int w, int h, HBITMAP& out_bm, uint8_t*& out_bits, int& out_w, int& out_h) {
        if (out_bits && w == out_w && h == out_h) return true;
        if (out_bits) SecureZeroMemory(out_bits, static_cast<size_t>(out_w) * out_h * 4);
        if (out_bm) DeleteObject(out_bm);
        out_bm = nullptr;
        out_bits = nullptr;
        out_w = out_h = 0;
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        out_bm = CreateDIBSection(memory, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!out_bm || !bits) {
            if (out_bm) DeleteObject(out_bm);
            out_bm = nullptr;
            return false;
        }
        out_bits = static_cast<uint8_t*>(bits);
        out_w = w;
        out_h = h;
        return true;
    }

    void save_chrome_ring(const uint8_t* full, const ChromeKey& key) {
        const size_t bytes = static_cast<size_t>(key.w) * key.h * 4;
        chrome_base.assign(full, full + bytes);
        // Zero out the entire client rectangle so zero stale client/password pixels ever persist.
        const size_t crow_bytes = static_cast<size_t>(key.cw) * 4;
        for (int y = key.oy; y < key.oy + key.ch; ++y) {
            std::memset(chrome_base.data() + (static_cast<size_t>(y) * key.w + key.ox) * 4, 0, crow_bytes);
        }
        chrome_key = key;
        chrome_valid = true;
    }

    template<class CheckWindow>
    bool capture(HWND hwnd, const RECT& wr, int w, int h, bool prefer_legacy, const CheckWindow& check_window,
                 std::string& backend, double& captured_s) {
        const HDC screen = GetDC(nullptr);
        if (!screen) return false;
        const HDC memory = CreateCompatibleDC(screen);
        ReleaseDC(nullptr, screen);
        if (!memory) return false;

        if (!ensure_dib(memory, w, h, bitmap, pixels, width, height)) {
            DeleteDC(memory);
            return false;
        }

        // Ordinary mode fast path for verified pure-Win32 DWM-framed windows:
        // keep exact non-client DWM frame from PW_RENDERFULLCONTENT (refreshed on any
        // geometry/title/foreground/style/DPI/non-client-hover change) and repaint only
        // the live client area with PW_CLIENTONLY (0 pixel diff, 0 occlusion leak).
        ChromeKey key{};
        bool cursor_in_nc = false;
        const bool key_ok = !prefer_legacy && query_chrome_key(hwnd, wr, w, h, key, cursor_in_nc);
        const bool can_reuse_chrome = key_ok && !cursor_in_nc && chrome_valid && chrome_key == key &&
                                      chrome_base.size() == static_cast<size_t>(w) * h * 4;
        if (can_reuse_chrome && ensure_dib(memory, key.cw, key.ch, client_bitmap, client_pixels, client_w, client_h)) {
            const HGDIOBJ old = SelectObject(memory, client_bitmap);
            if (old && old != HGDI_ERROR) {
                const size_t cbytes = static_cast<size_t>(key.cw) * key.ch * 4;
                std::memset(client_pixels, 0, cbytes);
                constexpr UINT client_only = 0x00000001;
                captured_s = steady_s();
                const bool painted = PrintWindow(hwnd, memory, client_only) != FALSE;
                const bool flushed = GdiFlush() != FALSE;
                SelectObject(memory, old);
                if (painted && flushed) {
                    const size_t row_bytes = static_cast<size_t>(w) * 4;
                    const size_t crow_bytes = static_cast<size_t>(key.cw) * 4;
                    // Copy exact non-client border ring from chrome_base (top, bottom, left, right strips).
                    if (key.oy > 0) std::memcpy(pixels, chrome_base.data(), static_cast<size_t>(key.oy) * row_bytes);
                    const int bot_y = key.oy + key.ch;
                    if (bot_y < h) {
                        std::memcpy(pixels + static_cast<size_t>(bot_y) * row_bytes,
                                    chrome_base.data() + static_cast<size_t>(bot_y) * row_bytes,
                                    static_cast<size_t>(h - bot_y) * row_bytes);
                    }
                    const int right_x = key.ox + key.cw;
                    const size_t right_bytes = static_cast<size_t>(w - right_x) * 4;
                    for (int y = 0; y < key.ch; ++y) {
                        const size_t dst_off = static_cast<size_t>(key.oy + y) * row_bytes;
                        if (key.ox > 0) std::memcpy(pixels + dst_off, chrome_base.data() + dst_off, static_cast<size_t>(key.ox) * 4);
                        std::memcpy(pixels + dst_off + static_cast<size_t>(key.ox) * 4,
                                    client_pixels + static_cast<size_t>(y) * crow_bytes, crow_bytes);
                        if (right_bytes > 0) {
                            std::memcpy(pixels + dst_off + static_cast<size_t>(right_x) * 4,
                                        chrome_base.data() + dst_off + static_cast<size_t>(right_x) * 4, right_bytes);
                        }
                    }
                    backend = "PrintWindow";
                    DeleteDC(memory);
                    return true;
                }
            }
        }

        const HGDIOBJ old = SelectObject(memory, bitmap);
        bool ok = false;
        if (old && old != HGDI_ERROR) {
            // A target may render only part of the DIB. Never read pixels left by a previous capture.
            const auto bytes = static_cast<size_t>(w) * h * 4;
            std::memset(pixels, 0, bytes);
            constexpr UINT render_full_content = 0x00000002;
            const auto print = [&](UINT flags) {
                backend = flags == render_full_content ? "PrintWindow" : "PrintWindow-Legacy";
                captured_s = steady_s();
                const bool painted = PrintWindow(hwnd, memory, flags) != FALSE;
                const bool flushed = GdiFlush() != FALSE;
                return painted && flushed;
            };
            ok = print(prefer_legacy ? 0 : render_full_content);
            if (!ok && (!prefer_legacy || check_window())) {
                std::memset(pixels, 0, bytes);
                ok = print(prefer_legacy ? render_full_content : 0);
            }
            if (ok && key_ok && !cursor_in_nc && backend == "PrintWindow") {
                save_chrome_ring(pixels, key);
            } else if (!key_ok || cursor_in_nc) {
                chrome_valid = false;
            }
            SelectObject(memory, old);
        }
        DeleteDC(memory);
        return ok;
    }

    HBITMAP bitmap = nullptr;
    uint8_t* pixels = nullptr;
    int width = 0, height = 0;
    HBITMAP client_bitmap = nullptr;
    uint8_t* client_pixels = nullptr;
    int client_w = 0, client_h = 0;
    std::vector<uint8_t> chrome_base;
    ChromeKey chrome_key{};
    bool chrome_valid = false;
};

bool decode_jpeg_to_bgra(const std::vector<uint8_t>& jpeg, std::vector<uint8_t>& bgra, int& w, int& h) {
    auto* f = wic_factory();
    if (!f || jpeg.empty()) return false;
    ComPtr<IWICStream> stream;
    if (FAILED(f->CreateStream(stream.GetAddressOf())) ||
        FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(jpeg.data()), static_cast<DWORD>(jpeg.size())))) {
        return false;
    }
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(f->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, dec.GetAddressOf())) ||
        FAILED(dec->GetFrame(0, frame.GetAddressOf())) ||
        FAILED(f->CreateFormatConverter(conv.GetAddressOf())) ||
        FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                WICBitmapPaletteTypeCustom))) {
        return false;
    }
    UINT uw = 0, uh = 0;
    if (FAILED(conv->GetSize(&uw, &uh)) || uw == 0 || uh == 0) return false;
    w = static_cast<int>(uw);
    h = static_cast<int>(uh);
    bgra.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    return SUCCEEDED(conv->CopyPixels(nullptr, static_cast<UINT>(w * 4), static_cast<UINT>(bgra.size()), bgra.data()));
}

bool check_window_cloaked(HWND hwnd) {
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked)))) {
        return cloaked != 0;
    }
    return false;
}

BOOL CALLBACK enum_proc(HWND hwnd, LPARAM lparam) {
    auto* list = reinterpret_cast<std::vector<WindowInfo>*>(lparam);
    WindowInfo info;
    if (inspect_window(hwnd, info)) {
        list->push_back(std::move(info));
    }
    return TRUE;
}

}  // namespace

namespace {

bool fill_window_info(HWND hwnd, bool allow_tool_and_small, WindowInfo& out) {
    if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd) || IsIconic(hwnd)) return false;
    if (allow_tool_and_small && hwnd == GetDesktopWindow()) return false;
    if (check_window_cloaked(hwnd)) return false;
    if (!allow_tool_and_small) {
        const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        if (ex & WS_EX_TOOLWINDOW) return false;
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0 || pid == GetCurrentProcessId()) return false;

    RECT r{};
    if (!GetWindowRect(hwnd, &r)) return false;
    const int w = r.right - r.left;
    const int h = r.bottom - r.top;
    const int min_dim = allow_tool_and_small ? 1 : 40;
    if (w < min_dim || h < min_dim || w > 16384 || h > 16384) return false;

    wchar_t title_buf[512]{};
    GetWindowTextW(hwnd, title_buf, static_cast<int>(std::size(title_buf)));
    std::wstring title(title_buf);

    std::wstring exe_path;
    std::wstring app_name;
    if (HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t path_buf[MAX_PATH * 2]{};
        DWORD sz = static_cast<DWORD>(std::size(path_buf));
        if (QueryFullProcessImageNameW(proc, 0, path_buf, &sz)) {
            exe_path.assign(path_buf, sz);
            const size_t slash = exe_path.find_last_of(L"\\/");
            app_name = slash == std::wstring::npos ? exe_path : exe_path.substr(slash + 1);
            if (app_name.size() > 4 && app_name.substr(app_name.size() - 4) == L".exe") {
                app_name.resize(app_name.size() - 4);
            }
        }
        CloseHandle(proc);
    }

    out.hwnd = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hwnd));
    out.pid = pid;
    out.app_name = narrow_utf8(app_name.empty() ? L"App" : app_name);
    out.title = narrow_utf8(title);
    out.exe_path = narrow_utf8(exe_path);
    out.x = r.left;
    out.y = r.top;
    out.w = w;
    out.h = h;
    out.elevated = is_elevated_pid(pid);
    return true;
}

}  // namespace

bool inspect_window(HWND hwnd, WindowInfo& out) {
    return fill_window_info(hwnd, false, out);
}

bool inspect_display_input_window(HWND hwnd, WindowInfo& out) {
    return fill_window_info(hwnd, true, out);
}

std::vector<WindowInfo> enumerate_windows() {
    std::vector<WindowInfo> list;
    EnumWindows(enum_proc, reinterpret_cast<LPARAM>(&list));
    return list;
}

bool compute_changed_rect(const uint8_t* prev_bgra, const uint8_t* next_bgra, int w, int h, int out_rect[4]) {
    if (!prev_bgra || !next_bgra || w <= 0 || h <= 0) {
        out_rect[0] = 0;
        out_rect[1] = 0;
        out_rect[2] = w;
        out_rect[3] = h;
        return true;
    }
    int min_x = w, min_y = h, max_x = -1, max_y = -1;
    // Stride-2 coarse scan for ultra-low CPU overhead (< 0.1ms on 720p).
    for (int y = 0; y < h; y += 2) {
        const uint8_t* pr = prev_bgra + static_cast<size_t>(y) * w * 4;
        const uint8_t* nr = next_bgra + static_cast<size_t>(y) * w * 4;
        for (int x = 0; x < w; x += 2) {
            const uint8_t* a = pr + x * 4;
            const uint8_t* b = nr + x * 4;
            const int diff = std::abs(int(a[0]) - int(b[0])) + std::abs(int(a[1]) - int(b[1])) +
                             std::abs(int(a[2]) - int(b[2]));
            if (diff > 18) {
                if (x < min_x) min_x = x;
                if (y < min_y) min_y = y;
                if (x > max_x) max_x = x;
                if (y > max_y) max_y = y;
            }
        }
    }
    if (max_x < min_x || max_y < min_y) {
        out_rect[0] = out_rect[1] = out_rect[2] = out_rect[3] = 0;
        return false;
    }
    out_rect[0] = std::max(0, min_x - 2);
    out_rect[1] = std::max(0, min_y - 2);
    out_rect[2] = std::min(w - out_rect[0], max_x - min_x + 5);
    out_rect[3] = std::min(h - out_rect[1], max_y - min_y + 5);
    return true;
}

std::vector<uint8_t> encode_bgra_jpeg(const uint8_t* bgra, int w, int h, float quality) {
    auto* f = wic_factory();
    if (!f || !bgra || w <= 0 || h <= 0) return {};
    ComPtr<IStream> mem;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, mem.GetAddressOf()))) return {};
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> props;
    if (FAILED(f->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, enc.GetAddressOf())) ||
        FAILED(enc->Initialize(mem.Get(), WICBitmapEncoderNoCache)) ||
        FAILED(enc->CreateNewFrame(frame.GetAddressOf(), props.GetAddressOf()))) {
        return {};
    }
    if (props) {
        PROPBAG2 opt{};
        opt.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
        VARIANT var{};
        VariantInit(&var);
        var.vt = VT_R4;
        var.fltVal = std::clamp(quality, 0.30f, 0.95f);
        props->Write(1, &opt, &var);
    }
    if (FAILED(frame->Initialize(props.Get())) || FAILED(frame->SetSize(static_cast<UINT>(w), static_cast<UINT>(h)))) {
        return {};
    }
    WICPixelFormatGUID fmt = GUID_WICPixelFormat24bppBGR;
    if (FAILED(frame->SetPixelFormat(&fmt)) || !IsEqualGUID(fmt, GUID_WICPixelFormat24bppBGR)) return {};
    thread_local std::vector<uint8_t> bgr;
    bgr.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 3);
    for (int i = 0, total = w * h; i < total; ++i) {
        bgr[i * 3 + 0] = bgra[i * 4 + 0];
        bgr[i * 3 + 1] = bgra[i * 4 + 1];
        bgr[i * 3 + 2] = bgra[i * 4 + 2];
    }
    if (FAILED(frame->WritePixels(static_cast<UINT>(h), static_cast<UINT>(w * 3), static_cast<UINT>(bgr.size()),
                                  bgr.data())) ||
        FAILED(frame->Commit()) || FAILED(enc->Commit())) {
        return {};
    }
    STATSTG st{};
    HGLOBAL storage = nullptr;
    if (FAILED(mem->Stat(&st, STATFLAG_NONAME)) || st.cbSize.QuadPart == 0 ||
        FAILED(GetHGlobalFromStream(mem.Get(), &storage)) || !storage ||
        st.cbSize.QuadPart > GlobalSize(storage)) return {};
    const auto* bytes = static_cast<const uint8_t*>(GlobalLock(storage));
    if (!bytes) return {};
    struct Unlock { HGLOBAL handle; ~Unlock() { GlobalUnlock(handle); } } unlock{storage};
    return {bytes, bytes + static_cast<size_t>(st.cbSize.QuadPart)};
}

bool crop_jpeg_roi_wic(const std::vector<uint8_t>& jpeg, const int rect[4], int full_w, int full_h,
                       std::vector<uint8_t>& out_jpeg, int out_rect[4], float quality) {
    if (jpeg.empty() || !rect || rect[2] <= 0 || rect[3] <= 0 || full_w <= 0 || full_h <= 0) return false;
    const int margin = 16;
    const int x0 = std::clamp(rect[0] - margin, 0, full_w);
    const int y0 = std::clamp(rect[1] - margin, 0, full_h);
    const int x1 = std::clamp(rect[0] + rect[2] + margin, 0, full_w);
    const int y1 = std::clamp(rect[1] + rect[3] + margin, 0, full_h);
    const int cw = x1 - x0;
    const int ch = y1 - y0;
    if (cw <= 0 || ch <= 0) return false;
    if (double(cw) * double(ch) / (double(full_w) * double(full_h)) >= 0.50) return false;

    std::vector<uint8_t> full;
    int iw = 0, ih = 0;
    if (!decode_jpeg_to_bgra(jpeg, full, iw, ih)) return false;
    const double sx = double(iw) / double(full_w);
    const double sy = double(ih) / double(full_h);
    const int px0 = std::clamp(int(std::floor(x0 * sx)), 0, iw - 1);
    const int py0 = std::clamp(int(std::floor(y0 * sy)), 0, ih - 1);
    const int pw = std::clamp(int(std::ceil(cw * sx)), 1, iw - px0);
    const int ph = std::clamp(int(std::ceil(ch * sy)), 1, ih - py0);

    std::vector<uint8_t> crop(static_cast<size_t>(pw) * static_cast<size_t>(ph) * 4);
    for (int y = 0; y < ph; ++y) {
        std::memcpy(crop.data() + static_cast<size_t>(y) * pw * 4,
                    full.data() + (static_cast<size_t>(py0 + y) * iw + px0) * 4, static_cast<size_t>(pw) * 4);
    }
    out_jpeg = encode_bgra_jpeg(crop.data(), pw, ph, quality);
    if (out_jpeg.empty()) return false;
    out_rect[0] = x0;
    out_rect[1] = y0;
    out_rect[2] = cw;
    out_rect[3] = ch;
    return true;
}

struct SingleWindowCapturer::Impl {
    HWND target = nullptr;
    DWORD target_pid = 0;
    bool low_latency_window = false;
    int max_edge = 1280;
    float jpeg_quality = 0.72f;
    uint32_t seq = 0;
    capture_detail::ImageHistory history;
    PrintWindowBitmap print_window;
    WindowScale scale;
    std::vector<uint8_t> raw_bgra;
    std::vector<uint8_t> scaled_bgra;
    std::vector<MaskRect> masks;
    std::vector<MaskRect> observed_masks;
    std::function<bool(HWND, std::vector<MaskRect>&, std::string&)> mask_provider;
    std::string backend = "PrintWindow";
    WgcWindowCapture wgc;
};

SingleWindowCapturer::SingleWindowCapturer() : impl_(std::make_unique<Impl>()) {}
SingleWindowCapturer::~SingleWindowCapturer() = default;

bool SingleWindowCapturer::is_wgc_available() { return WgcWindowCapture::is_supported(); }

void SingleWindowCapturer::release_capture_resources() {
    impl_->wgc.reset();
    impl_->print_window.reset();
    impl_->history.clear();
}

void SingleWindowCapturer::set_target(HWND hwnd, bool low_latency_window) {
    if (impl_->target != hwnd || impl_->low_latency_window != low_latency_window) release_capture_resources();
    impl_->target = hwnd;
    impl_->low_latency_window = low_latency_window;
    impl_->target_pid = 0;
    if (hwnd) GetWindowThreadProcessId(hwnd, &impl_->target_pid);
    impl_->history.clear();
}

void SingleWindowCapturer::set_max_edge(int px) { impl_->max_edge = px < 0 ? 0 : px; }
void SingleWindowCapturer::set_jpeg_quality(float q) { impl_->jpeg_quality = std::clamp(q, 0.30f, 0.95f); }
void SingleWindowCapturer::set_mask_provider(std::function<bool(HWND, std::vector<MaskRect>&, std::string&)> fn) {
    impl_->mask_provider = std::move(fn);
}
const char* SingleWindowCapturer::active_backend() const { return impl_->backend.c_str(); }

void SingleWindowCapturer::stamp_seq_watermark(std::vector<uint8_t>& bgra, int w, int h, uint32_t seq) {
    if (w < 64 || h < 2 || bgra.size() < static_cast<size_t>(w) * static_cast<size_t>(h) * 4) return;
    // Stamp 64-bit [magic:32][seq:32] into top row as 64 crisp 1px-tall high-contrast blocks.
    const uint64_t bits = (static_cast<uint64_t>(kWatermarkMagic) << 32) | static_cast<uint64_t>(seq);
    for (int i = 0; i < 64; ++i) {
        const bool on = ((bits >> (63 - i)) & 1ULL) != 0;
        const uint8_t v = on ? 250 : 5;
        uint8_t* p = bgra.data() + static_cast<size_t>(i) * 4;
        p[0] = v;
        p[1] = v;
        p[2] = v;
        p[3] = 255;
    }
}

bool SingleWindowCapturer::read_seq_watermark(const uint8_t* bgra, int w, int h, uint32_t& seq_out) {
    if (!bgra || w < 64 || h < 2) return false;
    uint64_t bits = 0;
    for (int i = 0; i < 64; ++i) {
        const uint8_t* p = bgra + static_cast<size_t>(i) * 4;
        const int lum = (int(p[0]) + int(p[1]) + int(p[2])) / 3;
        bits = (bits << 1) | (lum >= 128 ? 1ULL : 0ULL);
    }
    if (static_cast<uint32_t>(bits >> 32) != kWatermarkMagic) return false;
    seq_out = static_cast<uint32_t>(bits & 0xFFFFFFFFULL);
    return true;
}

bool SingleWindowCapturer::capture_frame(CapturedFrame& out, bool encode_jpeg, bool keep_bgra) {
    out = {};
    const auto preflight_started = capture_detail::Clock::now();
    HWND hwnd = impl_->target;
    DWORD current_pid = 0;
    if (hwnd) GetWindowThreadProcessId(hwnd, &current_pid);
    if (!hwnd || !current_pid || current_pid != impl_->target_pid || !IsWindowVisible(hwnd) || IsIconic(hwnd)) {
        out.privacy_held = true;
        out.hold_reason = "window_closed";
        release_capture_resources();
        return false;
    }

    RECT wr{};
    if (!GetWindowRect(hwnd, &wr)) {
        out.privacy_held = true;
        out.hold_reason = "window_rect_failed";
        release_capture_resources();
        return false;
    }
    const auto check_window = [&] {
        DWORD pid = 0;
        RECT bounds{};
        return GetWindowThreadProcessId(hwnd, &pid) && pid == impl_->target_pid && IsWindowVisible(hwnd) &&
               !IsIconic(hwnd) && GetWindowRect(hwnd, &bounds) && EqualRect(&wr, &bounds);
    };
    const auto inspect_masks = [&](std::vector<MaskRect>& regions) {
        if (!impl_->mask_provider) return check_window();
        std::string detail;
        if (!impl_->mask_provider(hwnd, regions, detail)) {
            out.hold_reason = detail.empty() ? "privacy_check_failed" : detail;
            return false;
        }
        return check_window();
    };
    const auto privacy_hold = [&] {
        impl_->raw_bgra.clear();
        release_capture_resources();
        out.privacy_held = true;
        if (out.hold_reason.empty()) out.hold_reason = "window_or_password_geometry_changed";
        return false;
    };
    auto& masks = impl_->masks;
    masks.clear();
    if (!inspect_masks(masks)) return privacy_hold();

    const int w = wr.right - wr.left;
    const int h = wr.bottom - wr.top;
    if (w < 16 || h < 16 || w > 16384 || h > 16384) {
        out.privacy_held = true;
        out.hold_reason = "invalid_window_size";
        release_capture_resources();
        return false;
    }

    const size_t raw_bytes = static_cast<size_t>(w) * static_cast<size_t>(h) * 4;
    const auto pixels_started = capture_detail::Clock::now();
    double captured_s = 0.0;
    // Prefer PrintWindow first by default; allow explicit WGC-first benchmarking via
    // WPIN_CAPTURE_BACKEND=wgc so we can compare real Windows 10/11 latency A/B.
    wchar_t backend_env[32]{};
    const DWORD backend_len = GetEnvironmentVariableW(L"WPIN_CAPTURE_BACKEND", backend_env,
                                                      static_cast<DWORD>(std::size(backend_env)));
    const bool prefer_wgc = backend_len > 0 && backend_len < std::size(backend_env) &&
                            _wcsicmp(backend_env, L"wgc") == 0;
    bool using_wgc = false;
    uint8_t* raw = nullptr;
    if (prefer_wgc && impl_->wgc.read(hwnd, wr, impl_->raw_bgra, captured_s)) {
        if (impl_->raw_bgra.size() != raw_bytes) return privacy_hold();
        using_wgc = true;
        raw = impl_->raw_bgra.data();
        impl_->backend = "WGC";
    } else if (impl_->print_window.capture(hwnd, wr, w, h, impl_->low_latency_window, check_window,
                                           impl_->backend, captured_s)) {
        raw = impl_->print_window.pixels;
    } else if (!prefer_wgc && impl_->wgc.read(hwnd, wr, impl_->raw_bgra, captured_s)) {
        if (impl_->raw_bgra.size() != raw_bytes) return privacy_hold();
        using_wgc = true;
        raw = impl_->raw_bgra.data();
        impl_->backend = "WGC";
    } else {
        out.hold_reason = "window_capture_failed";
        return privacy_hold();
    }

    const auto pixels_finished = capture_detail::Clock::now();
    if (!check_window()) return privacy_hold();
    if (impl_->mask_provider) {
        // Pixel capture and accessibility enumeration are separate operations.
        // Never release a frame if the selected window or its mask set changed.
        auto& after = impl_->observed_masks;
        after.clear();
        const auto tuple = [](const MaskRect& r) { return std::tie(r.x, r.y, r.w, r.h); };
        const auto order = [&](const MaskRect& a, const MaskRect& b) { return tuple(a) < tuple(b); };
        if (!inspect_masks(after) || masks.size() != after.size()) return privacy_hold();
        std::sort(masks.begin(), masks.end(), order);
        std::sort(after.begin(), after.end(), order);
        if (!std::equal(masks.begin(), masks.end(), after.begin(), [&](const MaskRect& a, const MaskRect& b) {
                return tuple(a) == tuple(b);
            })) return privacy_hold();
    }
    out.timing.privacy_ms = capture_detail::elapsed_ms(preflight_started, pixels_started) +
                            capture_detail::elapsed_ms(pixels_finished);
    out.timing.capture_ms = capture_detail::elapsed_ms(pixels_started, pixels_finished);

    // Apply solid black privacy masks over all detected password fields (+4px safety margin).
    for (auto& m : masks) {
        const int x0 = std::clamp<int64_t>(int64_t(m.x) - 4, 0, w);
        const int y0 = std::clamp<int64_t>(int64_t(m.y) - 4, 0, h);
        const int x1 = std::clamp<int64_t>(int64_t(m.x) + m.w + 4, 0, w);
        const int y1 = std::clamp<int64_t>(int64_t(m.y) + m.h + 4, 0, h);
        m = {x0, y0, x1 - x0, y1 - y0};
        if (m.w <= 0 || m.h <= 0) continue;
        for (int y = y0; y < y1; ++y) {
            std::memset(raw + (static_cast<size_t>(y) * w + x0) * 4, 0, static_cast<size_t>(m.w) * 4);
        }
    }

    // Optional downscale honoring user quality selection (720p / 1080p / 4K / Native).
    int out_w = w, out_h = h;
    if (impl_->max_edge > 0 && std::max(w, h) > impl_->max_edge) {
        const double factor = static_cast<double>(impl_->max_edge) / static_cast<double>(std::max(w, h));
        out_w = std::max(16, static_cast<int>(std::floor(w * factor / 2.0) * 2.0));
        out_h = std::max(16, static_cast<int>(std::floor(h * factor / 2.0) * 2.0));
    }
    auto* movable = using_wgc ? &impl_->raw_bgra : nullptr;
    const uint8_t* final_ptr = raw;
    if (out_w != w || out_h != h) {
        impl_->scaled_bgra.resize(static_cast<size_t>(out_w) * static_cast<size_t>(out_h) * 4);
        impl_->scale.nearest(raw, w, h, impl_->scaled_bgra.data(), out_w, out_h);
        movable = &impl_->scaled_bgra;
        final_ptr = impl_->scaled_bgra.data();
    } else {
        for (size_t i = 3; i < raw_bytes; i += 4) raw[i] = 255;
    }

    out.seq = ++impl_->seq;
    out.width = out_w;
    out.height = out_h;
    out.win_x = wr.left;
    out.win_y = wr.top;
    out.win_w = w;
    out.win_h = h;
    out.dpi_scale = window_dpi_scale(hwnd);
    out.captured_s = captured_s;
    for (const auto& m : masks) {
        if (m.w <= 0 || m.h <= 0) continue;
        const int left = m.x * out_w / w, top = m.y * out_h / h;
        const int right = ((m.x + m.w) * out_w + w - 1) / w;
        const int bottom = ((m.y + m.h) * out_h + h - 1) / h;
        out.password_masks.push_back({left, top, right - left, bottom - top});
    }
    out.password_masked = !out.password_masks.empty();
    out.capture_backend = impl_->backend;

    impl_->history.prepare(out, final_ptr, encode_jpeg, impl_->jpeg_quality);
    if (movable) impl_->history.store(out, *movable, keep_bgra);
    else impl_->history.store(out, final_ptr, keep_bgra);
    return true;
}

}  // namespace wpin::client

#endif
