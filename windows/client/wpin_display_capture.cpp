#include "wpin_display_capture.hpp"
#include "wpin_capture_image.hpp"
#include "wpin_uia.hpp"

#ifdef _WIN32
#include <dwmapi.h>
#include <shellscalingapi.h>
#include <wtsapi32.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <functional>
#include <mutex>
#include <tuple>

namespace wpin::client {
namespace {

constexpr size_t window_limit = 256;
constexpr size_t mask_limit = 2048;
constexpr int max_side = 16384;
constexpr uint64_t max_pixels = 35'389'440; // Allows 8K with bounded DIB and encoder allocations.

bool matches_object_name(HANDLE object, const wchar_t* expected) {
    wchar_t name[64]{};
    DWORD written = 0;
    return object && GetUserObjectInformationW(object, UOI_NAME, name, sizeof(name), &written) &&
           written && written <= sizeof(name) && _wcsicmp(name, expected) == 0;
}

struct Desktop {
    DWORD session = 0;
    LONGLONG connected_at = 0;
    bool operator==(const Desktop&) const = default;
};

const char* desktop_failure(Desktop& desktop) {
    if (!matches_object_name(GetProcessWindowStation(), L"WinSta0")) return "display_window_station_unavailable";
    if (!matches_object_name(GetThreadDesktop(GetCurrentThreadId()), L"Default"))
        return "display_thread_desktop_unavailable";
    const auto input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!input) return "display_input_desktop_unavailable";
    const bool default_input = matches_object_name(input, L"Default");
    CloseDesktop(input);
    if (!default_input) return "display_input_desktop_changed";
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &desktop.session) || !desktop.session)
        return "display_session_unavailable";
    LPWSTR data = nullptr;
    DWORD bytes = 0;
    if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, desktop.session, WTSSessionInfoEx, &data, &bytes))
        return "display_session_query_failed";
    const auto* info = reinterpret_cast<const WTSINFOEXW*>(data);
    const bool valid = info && bytes >= sizeof(*info) && info->Level == 1 &&
                       info->Data.WTSInfoExLevel1.SessionId == desktop.session;
    const bool active = valid && info->Data.WTSInfoExLevel1.SessionState == WTSActive &&
                        info->Data.WTSInfoExLevel1.SessionFlags == WTS_SESSIONSTATE_UNLOCK;
    if (active) desktop.connected_at = info->Data.WTSInfoExLevel1.ConnectTime.QuadPart;
    WTSFreeMemory(data);
    if (!valid) return "display_session_info_unavailable";
    return active ? nullptr : "display_session_inactive_or_locked";
}

bool physical_coordinates() {
    using GetContext = DPI_AWARENESS_CONTEXT(WINAPI*)();
    using GetAwareness = DPI_AWARENESS(WINAPI*)(DPI_AWARENESS_CONTEXT);
    static const auto user = GetModuleHandleW(L"user32.dll");
    const auto load = [](auto& fn, const char* name) {
        const auto proc = GetProcAddress(user, name);
        static_assert(sizeof(fn) == sizeof(proc));
        std::memcpy(&fn, &proc, sizeof(fn));
    };
    static const auto get_context = [&] { GetContext fn{}; load(fn, "GetThreadDpiAwarenessContext"); return fn; }();
    static const auto get_awareness = [&] { GetAwareness fn{}; load(fn, "GetAwarenessFromDpiAwarenessContext"); return fn; }();
    if (get_context && get_awareness) return get_awareness(get_context()) == DPI_AWARENESS_PER_MONITOR_AWARE;
    PROCESS_DPI_AWARENESS awareness{};
    return SUCCEEDED(GetProcessDpiAwareness(nullptr, &awareness)) && awareness == PROCESS_PER_MONITOR_DPI_AWARE;
}

struct Monitor {
    RECT bounds{};
    std::wstring device;
    std::wstring interface_id;
    UINT dpi_x = 0, dpi_y = 0;
    DWORD orientation = 0;

    bool operator==(const Monitor& other) const {
        return EqualRect(&bounds, &other.bounds) && device == other.device && interface_id == other.interface_id &&
               dpi_x == other.dpi_x && dpi_y == other.dpi_y && orientation == other.orientation;
    }
};

struct MonitorOverlap {
    HMONITOR target;
    RECT bounds;
    unsigned matches = 0;
    bool overlap = false;
};

BOOL CALLBACK check_monitor(HMONITOR monitor, HDC, LPRECT bounds, LPARAM lp) {
    auto& check = *reinterpret_cast<MonitorOverlap*>(lp);
    if (monitor == check.target) {
        if (EqualRect(bounds, &check.bounds)) ++check.matches;
        return TRUE;
    }
    RECT intersection{};
    check.overlap |= IntersectRect(&intersection, bounds, &check.bounds) != FALSE;
    return TRUE;
}

bool monitor_info(HMONITOR handle, Monitor& result) {
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!handle || !physical_coordinates() || !GetMonitorInfoW(handle, &info)) return false;
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    const auto width = info.rcMonitor.right - info.rcMonitor.left;
    const auto height = info.rcMonitor.bottom - info.rcMonitor.top;
    if (width < 16 || height < 16 || width > max_side || height > max_side ||
        static_cast<uint64_t>(width) * height > max_pixels ||
        !EnumDisplaySettingsExW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode, 0) ||
        mode.dmPosition.x != info.rcMonitor.left || mode.dmPosition.y != info.rcMonitor.top ||
        mode.dmPelsWidth != static_cast<DWORD>(width) || mode.dmPelsHeight != static_cast<DWORD>(height))
        return false;
    MonitorOverlap overlap{handle, info.rcMonitor};
    if (!EnumDisplayMonitors(nullptr, nullptr, check_monitor, reinterpret_cast<LPARAM>(&overlap)) ||
        overlap.matches != 1 || overlap.overlap) return false;
    result.bounds = info.rcMonitor;
    result.device = info.szDevice;
    result.orientation = mode.dmDisplayOrientation;
    if (FAILED(GetDpiForMonitor(handle, MDT_EFFECTIVE_DPI, &result.dpi_x, &result.dpi_y)) ||
        !result.dpi_x || !result.dpi_y) return false;
    for (DWORD index = 0; index < 32; ++index) {
        DISPLAY_DEVICEW display{};
        display.cb = sizeof(display);
        if (!EnumDisplayDevicesW(info.szDevice, index, &display, EDD_GET_DEVICE_INTERFACE_NAME)) break;
        if (!(display.StateFlags & DISPLAY_DEVICE_ACTIVE) || !display.DeviceID[0]) continue;
        if (!result.interface_id.empty() && result.interface_id != display.DeviceID) return false;
        result.interface_id = display.DeviceID;
    }
    // Some remote single-display sessions don't expose a monitor device interface.
    return !result.interface_id.empty() || GetSystemMetrics(SM_CMONITORS) == 1;
}

struct Window {
    DisplayWindowIdentity identity;
    DWORD thread;
    bool owned;
    RECT extent;
};

enum class WindowChange { none, members, identity, geometry };

WindowChange window_change(const std::vector<Window>& first, const std::vector<Window>& second) {
    if (first.size() != second.size()) return WindowChange::members;
    if (first.size() > window_limit) return WindowChange::members;
    std::array<const Window*, window_limit> ordered_first, ordered_second;
    const auto by_handle = [](const Window* a, const Window* b) {
        return std::less<HWND>{}(a->identity.hwnd, b->identity.hwnd);
    };
    for (size_t i = 0; i < first.size(); ++i) {
        ordered_first[i] = &first[i];
        ordered_second[i] = &second[i];
    }
    std::sort(ordered_first.begin(), ordered_first.begin() + first.size(), by_handle);
    std::sort(ordered_second.begin(), ordered_second.begin() + second.size(), by_handle);
    WindowChange change = WindowChange::none;
    for (size_t i = 0; i < first.size(); ++i) {
        const auto& a = *ordered_first[i];
        const auto& b = *ordered_second[i];
        if (a.identity.hwnd != b.identity.hwnd || (i && a.identity.hwnd == ordered_first[i - 1]->identity.hwnd))
            return WindowChange::members;
        if (a.identity.pid != b.identity.pid || a.thread != b.thread || a.owned != b.owned) {
            change = WindowChange::identity;
        } else if (change == WindowChange::none &&
                   (!EqualRect(&a.identity.bounds, &b.identity.bounds) || !EqualRect(&a.extent, &b.extent))) {
            change = WindowChange::geometry;
        }
    }
    return change;
}

enum class WindowCheck { before_pixels, after_pixels, after_masks };

const char* window_change_reason(WindowChange change, WindowCheck check) {
    switch (change) {
    case WindowChange::members:
        if (check == WindowCheck::before_pixels) return "display_pre_capture_window_members_changed";
        if (check == WindowCheck::after_pixels) return "display_post_capture_window_members_changed";
        return "display_post_mask_window_members_changed";
    case WindowChange::identity:
        if (check == WindowCheck::before_pixels) return "display_pre_capture_window_identity_changed";
        if (check == WindowCheck::after_pixels) return "display_post_capture_window_identity_changed";
        return "display_post_mask_window_identity_changed";
    case WindowChange::geometry:
        if (check == WindowCheck::before_pixels) return "display_pre_capture_window_geometry_changed";
        if (check == WindowCheck::after_pixels) return "display_post_capture_window_geometry_changed";
        return "display_post_mask_window_geometry_changed";
    case WindowChange::none:
        return nullptr;
    }
    return "display_window_validation_failed";
}

using WindowOrder = std::vector<const Window*>;

bool same_window_order(const WindowOrder& first, const WindowOrder& second) {
    const auto handle = [](const Window* window) { return window->identity.hwnd; };
    return std::ranges::equal(first, second, {}, handle, handle);
}

// EnumWindows supplies the privacy set. Read the input order separately and bound the walk in case
// windows move or disappear while following the Z-order links.
bool collect_z_order(const std::vector<Window>& windows, WindowOrder& order) {
    order.clear();
    if (windows.empty()) return true;
    if (windows.size() > window_limit) return false;
    order.reserve(windows.size());
    std::array<bool, window_limit> seen{};
    const auto handle = [](const Window& window) { return window.identity.hwnd; };
    constexpr size_t walk_limit = 4 * window_limit;
    size_t walked = 0;
    for (HWND hwnd = GetTopWindow(nullptr); hwnd && walked < walk_limit;
         hwnd = GetWindow(hwnd, GW_HWNDNEXT), ++walked) {
        const auto window = std::ranges::find(windows, hwnd, handle);
        if (window == windows.end()) continue;
        auto& visited = seen[window - windows.begin()];
        if (visited) break;
        visited = true;
        order.push_back(&*window);
        if (order.size() == windows.size()) return true;
    }
    order.clear();
    return false;
}

struct WindowScan {
    const RECT& display;
    std::vector<Window>& windows;
    DWORD own_pid;
    const std::vector<HWND>& decorative_overlays;
};

RECT bounded_mask(const RECT& display, const RECT& base, MaskRect relative, int padding) {
    const auto left = int64_t(base.left) + relative.x, top = int64_t(base.top) + relative.y;
    const auto x = [&](int64_t value) { return static_cast<LONG>(std::clamp<int64_t>(value, display.left, display.right)); };
    const auto y = [&](int64_t value) { return static_cast<LONG>(std::clamp<int64_t>(value, display.top, display.bottom)); };
    return {x(left - padding), y(top - padding), x(left + relative.w + padding), y(top + relative.h + padding)};
}

BOOL CALLBACK collect_window(HWND hwnd, LPARAM lp) {
    auto& scan = *reinterpret_cast<WindowScan*>(lp);
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;
    DWORD pid = 0;
    const DWORD thread = GetWindowThreadProcessId(hwnd, &pid);
    RECT bounds{};
    if (!thread || !pid || !GetWindowRect(hwnd, &bounds)) return FALSE;
    if (bounds.left >= bounds.right || bounds.top >= bounds.bottom) return TRUE;
    const bool owned = pid == scan.own_pid;
    if (owned && !scan.decorative_overlays.empty() &&
        std::find(scan.decorative_overlays.begin(), scan.decorative_overlays.end(), hwnd) != scan.decorative_overlays.end()) {
        const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        constexpr LONG_PTR kRequired = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
        if ((ex & kRequired) == kRequired) return TRUE;
    }
    constexpr int own_padding = 16;
    RECT extent = owned ? bounded_mask(scan.display, bounds,
        {0, 0, bounds.right - bounds.left, bounds.bottom - bounds.top}, own_padding) : bounds;
    RECT intersection{};
    if (!IntersectRect(&intersection, &extent, &scan.display)) return TRUE;
    DWORD cloaked = 0;
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked)))) return FALSE;
    if (cloaked) return TRUE;
    if (scan.windows.size() >= window_limit) return FALSE;
    scan.windows.push_back({{hwnd, pid, bounds}, thread, owned, extent});
    return TRUE;
}

bool collect(const RECT& display, std::vector<Window>& windows, const std::vector<HWND>& decorative_overlays) {
    windows.clear();
    windows.reserve(window_limit);
    WindowScan scan{display, windows, GetCurrentProcessId(), decorative_overlays};
    return EnumWindows(collect_window, reinterpret_cast<LPARAM>(&scan)) != FALSE;
}

bool gather_masks(const RECT& display, const std::vector<Window>& windows, std::vector<RECT>& out) {
    out.clear();
    std::vector<MaskRect> local;
    std::string detail;
    for (const auto& window : windows) {
        if (window.owned) {
            out.push_back(window.extent);
        } else {
            if (!find_password_masks(window.identity.hwnd, local, detail)) return false;
            for (auto mask : local) {
                if (mask.w <= 0 || mask.h <= 0) return false;
                const auto clipped = bounded_mask(display, window.identity.bounds, mask, 4);
                if (!IsRectEmpty(&clipped)) out.push_back(clipped);
            }
        }
        if (out.size() > mask_limit) return false;
    }
    const auto key = [](const RECT& r) { return std::tie(r.left, r.top, r.right, r.bottom); };
    std::sort(out.begin(), out.end(), [&](const RECT& a, const RECT& b) { return key(a) < key(b); });
    return true;
}

struct Bitmap {
    HBITMAP handle = nullptr;
    uint8_t* pixels = nullptr;
    size_t bytes = 0;

    void clear() {
        if (pixels) SecureZeroMemory(pixels, bytes);
        if (handle) DeleteObject(handle);
        handle = nullptr;
        pixels = nullptr;
        bytes = 0;
    }
    ~Bitmap() { clear(); }

    bool copy(const RECT& display, double& captured_s) {
        const int width = display.right - display.left, height = display.bottom - display.top;
        const HDC source = GetDC(nullptr);
        if (!source) return false;
        const HDC dest = CreateCompatibleDC(source);
        if (dest && !handle) {
            BITMAPINFO format{};
            format.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            format.bmiHeader.biWidth = width;
            format.bmiHeader.biHeight = -height;
            format.bmiHeader.biPlanes = 1;
            format.bmiHeader.biBitCount = 32;
            format.bmiHeader.biCompression = BI_RGB;
            void* bits = nullptr;
            handle = CreateDIBSection(dest, &format, DIB_RGB_COLORS, &bits, nullptr, 0);
            if (handle) {
                pixels = static_cast<uint8_t*>(bits);
                bytes = static_cast<size_t>(width) * height * 4;
            }
        }
        const HGDIOBJ old = dest && pixels ? SelectObject(dest, handle) : nullptr;
        const bool selected = old && old != HGDI_ERROR;
        bool copied = false;
        if (selected) {
            captured_s = capture_detail::seconds(capture_detail::Clock::now());
            copied = BitBlt(dest, 0, 0, width, height, source, display.left, display.top,
                            SRCCOPY | CAPTUREBLT | NOMIRRORBITMAP) && GdiFlush();
        }
        if (selected) SelectObject(dest, old);
        if (dest) DeleteDC(dest);
        ReleaseDC(nullptr, source);
        return copied;
    }
};

void mask_pixels(uint8_t* pixels, int width, const RECT& mask) {
    for (LONG y = mask.top; y < mask.bottom; ++y) {
        auto* row = pixels + (static_cast<size_t>(y) * width + mask.left) * 4;
        const auto bytes = static_cast<size_t>(mask.right - mask.left) * 4;
        std::memset(row, 0, bytes);
        for (size_t i = 3; i < bytes; i += 4) row[i] = 255;
    }
}

struct DisplayScale {
    void nearest(const uint8_t* source, int width, int height, std::vector<uint8_t>& pixels, int dw, int dh) {
        pixels.resize(static_cast<size_t>(dw) * dh * 4);
        if (source_width != width || columns.size() != static_cast<size_t>(dw)) {
            columns.resize(dw);
            for (int x = 0; x < dw; ++x) columns[x] = x * width / dw * 4;
            source_width = width;
        }
        for (int y = 0; y < dh; ++y) {
            const auto* row = source + static_cast<size_t>(y * height / dh) * width * 4;
            auto* dest = pixels.data() + static_cast<size_t>(y) * dw * 4;
            for (int x = 0; x < dw; ++x) {
                const auto* pixel = row + columns[x];
                std::memcpy(dest + x * 4, pixel, 3);
                dest[x * 4 + 3] = 255;
            }
        }
    }

    int source_width = 0;
    std::vector<int> columns;
};

}  // namespace

struct SingleDisplayCapturer::Impl {
    HMONITOR target = nullptr;
    Monitor bound;
    Desktop desktop;
    Bitmap bitmap;
    capture_detail::ImageHistory history;
    DisplayScale scale;
    std::vector<uint8_t> scaled_bgra;
    std::vector<Window> initial, before_pixels, observed;
    WindowOrder before_order, observed_order;
    std::vector<RECT> masks, observed_masks;
    uint32_t sequence = 0;
    int max_edge = 1280;
    float jpeg_quality = 0.72f;
    std::mutex overlay_mu;
    std::vector<HWND> decorative_overlays;
};

SingleDisplayCapturer::SingleDisplayCapturer() : impl_(std::make_unique<Impl>()) {}
SingleDisplayCapturer::~SingleDisplayCapturer() = default;

bool SingleDisplayCapturer::set_target(HMONITOR monitor) {
    release_capture_resources();
    impl_->target = nullptr;
    Monitor current;
    Desktop desktop;
    if (desktop_failure(desktop) || !monitor_info(monitor, current)) return false;
    impl_->target = monitor;
    impl_->bound = std::move(current);
    impl_->desktop = desktop;
    return true;
}

bool SingleDisplayCapturer::target_bounds(RECT& out) const {
    return !target_failure(out);
}

const char* SingleDisplayCapturer::target_failure(RECT& out) const {
    out = {};
    if (!impl_->target) return "display_target_not_bound";
    Desktop desktop;
    if (const auto* reason = desktop_failure(desktop)) return reason;
    Monitor current;
    if (desktop != impl_->desktop) {
        impl_->target = nullptr;
        return "display_session_changed";
    }
    if (!monitor_info(impl_->target, current) || current != impl_->bound) {
        impl_->target = nullptr;
        return "display_monitor_geometry_or_identity_changed";
    }
    out = current.bounds;
    return nullptr;
}

bool SingleDisplayCapturer::authorized_desktop_is_active() const {
    return !authorized_desktop_failure();
}

const char* SingleDisplayCapturer::authorized_desktop_failure() const {
    Desktop desktop;
    if (const auto* reason = desktop_failure(desktop)) return reason;
    return desktop == impl_->desktop ? nullptr : "display_session_changed";
}

void SingleDisplayCapturer::set_max_edge(int pixels) {
    const int edge = std::max(0, pixels);
    if (impl_->max_edge != edge) impl_->history.clear();
    impl_->max_edge = edge;
}

void SingleDisplayCapturer::set_jpeg_quality(float quality) {
    if (std::isfinite(quality)) impl_->jpeg_quality = std::clamp(quality, 0.30f, 0.95f);
}

void SingleDisplayCapturer::set_decorative_pointer_overlay(HWND hwnd) {
    std::lock_guard lock(impl_->overlay_mu);
    impl_->decorative_overlays.clear();
    if (hwnd) impl_->decorative_overlays.push_back(hwnd);
}

void SingleDisplayCapturer::set_decorative_overlays(const std::vector<HWND>& hwnds) {
    std::lock_guard lock(impl_->overlay_mu);
    impl_->decorative_overlays.clear();
    impl_->decorative_overlays.reserve(hwnds.size());
    for (HWND h : hwnds) {
        if (h) impl_->decorative_overlays.push_back(h);
    }
}

void SingleDisplayCapturer::release_capture_resources() {
    impl_->bitmap.clear();
    impl_->history.clear();
}

bool is_transient_display_race(const char* reason) {
    if (!reason) return false;
    return std::strcmp(reason, "display_pre_capture_window_members_changed") == 0 ||
           std::strcmp(reason, "display_pre_capture_window_identity_changed") == 0 ||
           std::strcmp(reason, "display_pre_capture_window_geometry_changed") == 0 ||
           std::strcmp(reason, "display_post_capture_window_members_changed") == 0 ||
           std::strcmp(reason, "display_post_capture_window_identity_changed") == 0 ||
           std::strcmp(reason, "display_post_capture_window_geometry_changed") == 0 ||
           std::strcmp(reason, "display_post_mask_window_members_changed") == 0 ||
           std::strcmp(reason, "display_post_mask_window_identity_changed") == 0 ||
           std::strcmp(reason, "display_post_mask_window_geometry_changed") == 0 ||
           std::strcmp(reason, "display_window_masks_changed") == 0;
}

bool SingleDisplayCapturer::capture_frame(CapturedFrame& out, bool encode_jpeg, bool keep_bgra) {
    out = {};
    const auto preflight_started = capture_detail::Clock::now();
    const auto hold = [&](const char* reason) {
        out = {};
        out.privacy_held = true;
        out.hold_reason = reason;
        release_capture_resources();
        return false;
    };
    RECT display{};
    if (const auto* reason = target_failure(display)) return hold(reason);
    auto& initial = impl_->initial;
    auto& before_pixels = impl_->before_pixels;
    auto& observed = impl_->observed;
    auto& before_order = impl_->before_order;
    auto& observed_order = impl_->observed_order;
    auto& masks = impl_->masks;
    auto& observed_masks = impl_->observed_masks;

    // Retry strictly transient window/mask churn (e.g. Chrome launching or updating
    // tabs/tooltips) without weakening any pre/post privacy or Z-order verification.
    bool input_order_confirmed = false;
    double captured_s = 0.0;
    std::chrono::steady_clock::time_point pixels_started{};
    std::chrono::steady_clock::time_point pixels_finished{};
    const char* race_reason = nullptr;
    for (int attempt = 0; attempt < 3; ++attempt) {
        race_reason = nullptr;
        std::vector<HWND> overlays;
        {
            std::lock_guard lock(impl_->overlay_mu);
            overlays = impl_->decorative_overlays;
        }
        if (!collect(display, initial, overlays)) return hold("display_window_enumeration_failed");
        if (!gather_masks(display, initial, masks)) return hold("display_window_privacy_check_failed");
        RECT checked{};
        if (const auto* reason = target_failure(checked)) return hold(reason);
        if (!EqualRect(&display, &checked)) return hold("display_monitor_geometry_changed");
        if (!collect(display, before_pixels, overlays)) return hold("display_pre_capture_window_enumeration_failed");
        if (const auto* reason = window_change_reason(window_change(initial, before_pixels), WindowCheck::before_pixels)) {
            race_reason = reason;
        } else {
            input_order_confirmed = collect_z_order(before_pixels, before_order);
            pixels_started = capture_detail::Clock::now();
            captured_s = 0.0;
            if (!impl_->bitmap.copy(display, captured_s)) return hold("display_capture_failed");
            pixels_finished = capture_detail::Clock::now();
            if (!collect(display, observed, overlays)) return hold("display_post_capture_window_enumeration_failed");
            if (const auto* reason = window_change_reason(window_change(initial, observed), WindowCheck::after_pixels)) {
                race_reason = reason;
            } else {
                input_order_confirmed = input_order_confirmed && collect_z_order(observed, observed_order) &&
                                        same_window_order(before_order, observed_order);
                if (const auto* reason = target_failure(checked)) return hold(reason);
                if (!EqualRect(&display, &checked)) return hold("display_monitor_geometry_changed");
                if (!gather_masks(display, observed, observed_masks)) return hold("display_post_capture_window_privacy_check_failed");
                if (!collect(display, observed, overlays)) return hold("display_post_mask_window_enumeration_failed");
                if (const auto* reason = window_change_reason(window_change(initial, observed), WindowCheck::after_masks)) {
                    race_reason = reason;
                } else if (!std::ranges::equal(masks, observed_masks, [](const auto& a, const auto& b) { return EqualRect(&a, &b); })) {
                    race_reason = "display_window_masks_changed";
                } else {
                    input_order_confirmed = input_order_confirmed && collect_z_order(observed, observed_order) &&
                                            same_window_order(before_order, observed_order);
                    if (const auto* reason = target_failure(checked)) return hold(reason);
                    if (!EqualRect(&display, &checked)) return hold("display_monitor_geometry_changed");
                    break;
                }
            }
        }
        if (race_reason && is_transient_display_race(race_reason) && attempt < 2) {
            Sleep(12);
            continue;
        }
        return hold(race_reason ? race_reason : "display_window_validation_failed");
    }
    RECT checked{};
    out.timing.privacy_ms = capture_detail::elapsed_ms(preflight_started, pixels_started) +
                            capture_detail::elapsed_ms(pixels_finished);
    out.timing.capture_ms = capture_detail::elapsed_ms(pixels_started, pixels_finished);

    const int width = display.right - display.left, height = display.bottom - display.top;
    out.win_x = display.left;
    out.win_y = display.top;
    out.win_w = out.width = width;
    out.win_h = out.height = height;
    if (impl_->max_edge > 0 && std::max(width, height) > impl_->max_edge) {
        const double factor = static_cast<double>(impl_->max_edge) / std::max(width, height);
        out.width = std::max(16, static_cast<int>(width * factor / 2) * 2);
        out.height = std::max(16, static_cast<int>(height * factor / 2) * 2);
    }
    for (auto mask : masks) {
        OffsetRect(&mask, -display.left, -display.top);
        mask_pixels(impl_->bitmap.pixels, width, mask);
        const auto left = mask.left * out.width / width, top = mask.top * out.height / height;
        const auto right = (mask.right * out.width + width - 1) / width;
        const auto bottom = (mask.bottom * out.height + height - 1) / height;
        out.password_masks.push_back({static_cast<int>(left), static_cast<int>(top),
                                      static_cast<int>(right - left), static_cast<int>(bottom - top)});
    }
    uint8_t* final_pixels = impl_->bitmap.pixels;
    const bool scaled = out.width != width || out.height != height;
    if (scaled) {
        impl_->scale.nearest(final_pixels, width, height, impl_->scaled_bgra, out.width, out.height);
        final_pixels = impl_->scaled_bgra.data();
        for (const auto& mask : out.password_masks)
            mask_pixels(final_pixels, out.width, {mask.x, mask.y, mask.x + mask.w, mask.y + mask.h});
    } else {
        for (size_t i = 3; i < impl_->bitmap.bytes; i += 4) final_pixels[i] = 255;
    }
    if (input_order_confirmed) {
        for (const auto* window : observed_order) if (!window->owned) out.visible_windows.push_back(window->identity);
    }
    out.password_masked = !out.password_masks.empty();
    out.dpi_scale = impl_->bound.dpi_x / 96.0;
    out.captured_s = captured_s;
    out.capture_backend = "Display-GDI";
    impl_->history.prepare(out, final_pixels, encode_jpeg, impl_->jpeg_quality);
    if (encode_jpeg && out.jpeg.empty()) return hold("display_jpeg_failed");
    const auto verify_started = capture_detail::Clock::now();
    if (const auto* reason = target_failure(checked)) return hold(reason);
    if (!EqualRect(&display, &checked)) return hold("display_monitor_geometry_changed");
    out.timing.privacy_ms += capture_detail::elapsed_ms(verify_started);
    out.seq = ++impl_->sequence;
    if (scaled) impl_->history.store(out, impl_->scaled_bgra, keep_bgra);
    else impl_->history.store(out, final_pixels, keep_bgra);
    return true;
}

}  // namespace wpin::client
#endif
