#ifndef _WIN32
int main() { return 0; }
#else
#include "../client/wpin_capture.hpp"
#include "../client/wpin_connect_win.hpp"
#include "../client/wpin_input.hpp"
#include "../client/wpin_movie.hpp"
#include "../client/wpin_session.hpp"
#include "../client/wpin_uia.hpp"
#include "../client/wpin_password_guard.hpp"
#include "../gfx/wpingfx.hpp"

#include "ecu_json.hpp"
#include "ecu_win.hpp"

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <objbase.h>
#include <shellapi.h>
#include <shellscalingapi.h>
#include <wincrypt.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <future>
#include <iomanip>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace wpin::client;

namespace {

bool is_server_2012_r2() {
    using GetVersion = LONG(WINAPI*)(OSVERSIONINFOW*);
    const auto module = GetModuleHandleW(L"ntdll.dll");
    const auto get_version = module ? reinterpret_cast<GetVersion>(GetProcAddress(module, "RtlGetVersion")) : nullptr;
    OSVERSIONINFOEXW version{};
    version.dwOSVersionInfoSize = sizeof(version);
    return get_version && get_version(reinterpret_cast<OSVERSIONINFOW*>(&version)) == 0 &&
           version.dwMajorVersion == 6 && version.dwMinorVersion == 3 &&
           (version.wProductType == VER_NT_SERVER || version.wProductType == VER_NT_DOMAIN_CONTROLLER);
}

bool is_legacy_low_latency_capture(const SessionSnapshot& frame) {
    return frame.low_latency_window && frame.capture_backend == "PrintWindow-Legacy";
}

double now_s() {
    using clock = std::chrono::steady_clock;
    return std::chrono::duration<double>(clock::now().time_since_epoch()).count();
}

double percentile(std::vector<double> v, double p) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    const size_t i = std::min(v.size() - 1, static_cast<size_t>(std::ceil((p / 100.0) * v.size())) - 1);
    return v[i];
}

void write_cmd(const fs::path& p, const std::string& cmd) {
    ecu::win::atomic_write(p, cmd + "\n");
}

std::optional<ecu::json::Value> read_state(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return std::nullopt;
    std::ostringstream oss;
    oss << f.rdbuf();
    return ecu::json::parse(oss.str());
}

bool wait_for(int timeout_ms, const std::function<bool()>& pred) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < end) {
        if (pred()) return true;
        Sleep(25);
    }
    return pred();
}

struct ScreenFixture {
    ecu::win::Handle process;
    HWND window = nullptr;
    DWORD pid = 0;
    fs::path state, commands;

    ~ScreenFixture() {
        if (!process) return;
        DWORD current_pid = 0;
        if (window && GetWindowThreadProcessId(window, &current_pid) && current_pid == pid)
            PostMessageW(window, WM_CLOSE, 0, 0);
        if (WaitForSingleObject(process.h, 2000) == WAIT_TIMEOUT) {
            TerminateProcess(process.h, 1);
            WaitForSingleObject(process.h, 2000);
        }
    }

    bool launch(const fs::path& directory, const wchar_t* name) {
        state = directory / (std::wstring(name) + L"-state.json");
        commands = directory / (std::wstring(name) + L"-commands.txt");
        const auto exe = ecu::win::executable_dir() / L"wpin_fixture.exe";
        auto command = L"\"" + exe.native() + L"\" --state \"" + state.native() +
                       L"\" --cmd \"" + commands.native() + L"\"";
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION info{};
        if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, 0,
                            nullptr, nullptr, &startup, &info)) return false;
        process.h = info.hProcess;
        CloseHandle(info.hThread);
        pid = info.dwProcessId;
        return wait_for(5000, [&] {
            const auto contents = read_state(state);
            const auto* handle = contents ? contents->get("hwnd") : nullptr;
            if (!handle || !handle->is_int()) return false;
            const auto candidate = reinterpret_cast<HWND>(static_cast<uintptr_t>(handle->as_int()));
            DWORD owner = 0;
            if (GetWindowThreadProcessId(candidate, &owner) == 0 || owner != pid ||
                GetAncestor(candidate, GA_ROOT) != candidate || !IsWindowVisible(candidate)) return false;
            window = candidate;
            return true;
        });
    }

    int64_t stage() const {
        const auto contents = read_state(state);
        const auto* field = contents ? contents->get("stage") : nullptr;
        return field && field->is_int() ? field->as_int() : -1;
    }

    std::optional<POINT> control_point(int id) const {
        const auto child = GetDlgItem(window, id);
        RECT r{};
        if (!child || !IsWindowVisible(child) || !GetWindowRect(child, &r)) return {};
        const POINT point{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
        if (WindowFromPoint(point) != child) return {};
        return point;
    }
};

bool arrange_screen_fixtures(const ScreenFixture& a, const ScreenFixture& b, const MONITORINFO& display) {
    RECT one{}, two{};
    if (!GetWindowRect(a.window, &one) || !GetWindowRect(b.window, &two)) return false;
    const auto& work = display.rcWork;
    constexpr LONG gap = 16;
    const LONG aw = one.right - one.left, bw = two.right - two.left;
    const LONG ah = one.bottom - one.top, bh = two.bottom - two.top;
    const LONG w = work.right - work.left, h = work.bottom - work.top;
    const bool side_by_side = aw + bw + 3 * gap <= w && std::max(ah, bh) + 2 * gap <= h;
    if (!side_by_side && (std::max(aw, bw) + 2 * gap > w || ah + bh + 3 * gap > h)) return false;
    constexpr auto flags = SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE;
    if (!SetWindowPos(a.window, nullptr, work.left + gap, work.top + gap, 0, 0, flags) ||
        !SetWindowPos(b.window, nullptr, work.left + gap + (side_by_side ? aw + gap : 0),
                      work.top + gap + (side_by_side ? 0 : ah + gap), 0, 0, flags) ||
        !GetWindowRect(a.window, &one) || !GetWindowRect(b.window, &two)) return false;
    RECT intersection{};
    const auto inside = [&](const RECT& rect) {
        return IntersectRect(&intersection, &display.rcMonitor, &rect) && EqualRect(&intersection, &rect);
    };
    return inside(one) && inside(two) && !IntersectRect(&intersection, &one, &two);
}

std::optional<POINT> screen_frame_point(const RECT& display, const SessionSnapshot& frame, POINT at) {
    if (!PtInRect(&display, at) || frame.width < 1 || frame.height < 1) return {};
    return POINT{
        static_cast<LONG>(int64_t(at.x - display.left) * frame.width / (display.right - display.left)),
        static_cast<LONG>(int64_t(at.y - display.top) * frame.height / (display.bottom - display.top))};
}

std::optional<ecu::json::Value> screen_request(int port, const ecu::json::Value& request, double* received_at = nullptr,
                                             int timeout_ms = 10000, HANDLE stop = nullptr) {
    const auto pipe = ecu::win::connect_pipe(ecu::win::pipe_name(port));
    if (pipe == static_cast<ecu::Control>(-1)) return {};
    std::string carry, reply;
    const bool received = ecu::win::write_pipe(pipe, ecu::json::dump(request) + "\n", stop) &&
                          ecu::win::read_line(pipe, carry, reply, timeout_ms, stop);
    if (received && received_at) *received_at = now_s();
    ecu::win::close_pipe(pipe);
    return received ? ecu::json::parse(reply) : std::nullopt;
}

std::optional<int64_t> observe_screen_sequence(int port, const SessionSnapshot& frame, int64_t minimum_sequence,
                                               HANDLE stop, std::string& detail) {
    auto request = ecu::json::Value::object();
    request["op"] = "observe";
    request["if_seq"] = minimum_sequence - 1;
    request["wait_ms"] = 100;
    const auto reply = screen_request(port, request, nullptr, 400, stop);
    const auto* value = reply ? reply->get("value") : nullptr;
    if (!value) {
        const auto* error = reply ? reply->get("error") : nullptr;
        detail = error ? error->as_string_or("hub_observe_error") : "hub_observe_no_reply";
        return {};
    }
    const auto* sequence = value->get("seq");
    const auto* frame_width = value->get("width");
    const auto* frame_height = value->get("height");
    if (!frame_width || frame_width->as_int() != frame.width || !frame_height || frame_height->as_int() != frame.height) {
        detail = "hub_frame_size_mismatch";
        return {};
    }
    if (!sequence || !sequence->is_int() || sequence->as_int() < minimum_sequence || sequence->as_int() > UINT32_MAX) {
        detail = "hub_frame_not_yet_current";
        return std::nullopt;
    }
    detail.clear();
    return sequence->as_int();
}

std::string screen_click_line(POINT frame_point) {
    return "click " + std::to_string(frame_point.x) + " " + std::to_string(frame_point.y);
}

std::optional<ecu::json::Value> screen_click(int port, POINT frame_point, std::optional<int64_t> sequence = {}) {
    auto request = ecu::json::Value::object();
    request["op"] = "step";
    request["after_ms"] = 0;
    if (sequence) request["expected_seq"] = *sequence;
    request["lines"] = ecu::json::Value::Array{screen_click_line(frame_point)};
    return screen_request(port, request);
}

bool screen_click_executed(const ecu::json::Value& outcome) {
    const auto* value = outcome.get("value");
    const auto* executed = value ? value->get("executed") : nullptr;
    return executed && executed->as_bool();
}

bool screen_click_refused(const ecu::json::Value& outcome) {
    const auto* value = outcome.get("value");
    const auto* executed = value ? value->get("executed") : nullptr;
    const auto* error = outcome.get("error");
    return (executed && executed->is_bool() && !executed->as_bool()) || (error && error->is_string());
}

std::string screen_click_detail(const std::optional<ecu::json::Value>& outcome) {
    if (!outcome) return "no_step_reply";
    if (const auto* error = outcome->get("error"); error && error->is_string()) return error->as_string();
    const auto* value = outcome->get("value");
    const auto* results = value ? value->get("results") : nullptr;
    if (!results || !results->is_array() || results->as_array().empty()) return "no_step_details";
    return results->as_array().front().as_string_or("no_step_details");
}

bool screen_click_rejected_before_input(const ecu::json::Value& outcome, POINT point) {
    if (const auto* error = outcome.get("error"); error && error->is_string())
        return error->as_string().starts_with("stale_frame");
    const auto* value = outcome.get("value");
    const auto* executed = value ? value->get("executed") : nullptr;
    const auto* results = value ? value->get("results") : nullptr;
    return executed && executed->is_bool() && !executed->as_bool() && results && results->is_array() &&
           results->as_array().size() == 1 &&
           results->as_array().front().as_string_or("") ==
               screen_click_line(point) + " (stale_target: no verified display window order)";
}

bool black_screen_patch(const SessionSnapshot& frame, POINT center) {
    constexpr LONG radius = 3;
    if (center.x < radius || center.y < radius || center.x + radius >= frame.width ||
        center.y + radius >= frame.height ||
        frame.last_preview_bgra.size() != static_cast<size_t>(frame.width) * frame.height * 4) return false;
    for (LONG y = center.y - radius; y <= center.y + radius; ++y) {
        for (LONG x = center.x - radius; x <= center.x + radius; ++x) {
            const auto* pixel = &frame.last_preview_bgra[(static_cast<size_t>(y) * frame.width + x) * 4];
            if (pixel[0] || pixel[1] || pixel[2]) return false;
        }
    }
    return true;
}

int screen_benchmark(const fs::path& out, bool low_latency_window) {
    auto report = ecu::json::Value::object();
    if (low_latency_window) report["low_latency_window_ignored_for_display"] = false;
    const auto finish = [&](int code, const char* phase) {
        report["ok"] = code == 0;
        report["exit_code"] = code;
        report["phase"] = phase;
        const auto json = ecu::json::dump(report) + "\n";
        if (!ecu::win::atomic_write(out / L"screen_report.json", json)) return 2;
        printf("%s", json.c_str());
        return code;
    };

    SetProcessDpiAwareness(PROCESS_PER_MONITOR_DPI_AWARE);
    const auto monitor = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO display{};
    display.cbSize = sizeof(display);
    if (!monitor || !GetMonitorInfoW(monitor, &display)) return finish(2, "monitor");
    const auto work = out / (L"screen-fixtures-" + std::to_wstring(GetCurrentProcessId()) +
                             L"-" + std::to_wstring(GetTickCount64()));
    std::error_code ec;
    if (!fs::create_directory(work, ec)) return finish(2, "fixture_directory");
    ScreenFixture a, b;
    if (!a.launch(work, L"a") || !b.launch(work, L"b") || a.pid == b.pid ||
        !arrange_screen_fixtures(a, b, display)) return finish(2, "fixture_layout");
    report["two_windows_inside_display"] = true;
    constexpr int step_one = 101;
    constexpr int step_two = 102;
    constexpr int password_edit = 202;
    if (!a.control_point(step_one) || !b.control_point(step_one) || a.stage() != 0 || b.stage() != 0)
        return finish(2, "fixture_not_ready");

    const auto& first = GetForegroundWindow() == a.window ? a : b;
    const auto& second = first.window == a.window ? b : a;
    SetForegroundWindow(first.window);
    ClientSession session;
    std::string stop_reason;
    session.on_emergency_stop = [&](const std::string& why) {
        if (stop_reason.empty()) stop_reason = why;
    };
    SessionConfig config;
    config.mode = "drive";
    config.drive_allowed = true;
    config.max_edge = 1280;
    config.low_latency_window = low_latency_window;
    std::string error;
    if (!session.start_display(monitor, config, error)) {
        report["detail"] = error;
        return finish(1, "start_display");
    }
    if (!wait_for(8000, [&] {
        const auto s = session.snapshot(false);
        return s.connected && s.last_seq && s.capture_backend == "Display-GDI" && !s.privacy_held;
    })) {
        const auto s = session.snapshot(false);
        report["capture_backend"] = s.capture_backend;
        report["hold_reason"] = s.hold_reason;
        return finish(1, "first_frame");
    }
    const auto first_frame = session.snapshot(false);
    report["capture_backend"] = first_frame.capture_backend;
    report["frame_width"] = first_frame.width;
    report["frame_height"] = first_frame.height;
    if (low_latency_window) {
        report["low_latency_window_ignored_for_display"] = !first_frame.low_latency_window;
        if (first_frame.low_latency_window) return finish(1, "display_inherited_low_latency_window");
    }

    const auto at = [&](const ScreenFixture& fixture, int id, const SessionSnapshot& frame) {
        const auto point = fixture.control_point(id);
        return point ? screen_frame_point(display.rcMonitor, frame, *point) : std::nullopt;
    };
    int64_t last_click_sequence = 0;
    const auto send_fixture_click = [&](const ScreenFixture& fixture, const char* detail) {
        constexpr ULONGLONG observe_limit_ms = 7500;
        const auto started = GetTickCount64();
        ecu::win::Handle deadline(CreateWaitableTimerW(nullptr, TRUE, nullptr));
        LARGE_INTEGER due{};
        due.QuadPart = -static_cast<LONGLONG>(observe_limit_ms) * 10000;
        if (!deadline || !SetWaitableTimer(deadline.h, &due, 0, nullptr, nullptr, FALSE)) {
            report[detail] = "hub_observe_timer_failed";
            return false;
        }
        int64_t minimum_sequence = last_click_sequence + 1;
        std::string last_observe = "hub_observe_not_started";
        std::string last_privacy_reason;
        const auto observation_report = [&] {
            report[std::string(detail) + "_last_observe"] = last_observe;
            if (!last_privacy_reason.empty()) report[std::string(detail) + "_last_privacy_reason"] = last_privacy_reason;
            report[std::string(detail) + "_observe_wait_ms"] = static_cast<int64_t>(GetTickCount64() - started);
        };
        // connect_pipe can spend up to 1.8 seconds on a busy local pipe.
        // Leave that budget at the deadline, and cancel pending read/write with the timer.
        while (GetTickCount64() - started < observe_limit_ms - 1800) {
            const auto frame = session.snapshot(false);
            if (frame.paused || !frame.connected) {
                report[detail] = frame.paused ? "client_paused_before_click" : "client_disconnected_before_click";
                if (!stop_reason.empty()) report[std::string(detail) + "_stop_reason"] = stop_reason;
                if (!frame.hold_reason.empty()) report[std::string(detail) + "_hold_reason"] = frame.hold_reason;
                observation_report();
                return false;
            }
            if (!frame.last_seq || frame.privacy_held || frame.capture_backend != "Display-GDI") {
                last_observe = frame.hold_reason.empty() ? "client_frame_unavailable" : frame.hold_reason;
                if (frame.privacy_held) last_privacy_reason = last_observe;
                Sleep(20);
                continue;
            }
            const auto seq = observe_screen_sequence(session.hub_port(), frame, minimum_sequence, deadline.h, last_observe);
            if (!seq) {
                Sleep(20);
                continue;
            }
            const auto checked = session.snapshot(false);
            if (checked.paused || !checked.connected) {
                report[detail] = checked.paused ? "client_paused_before_click" : "client_disconnected_before_click";
                observation_report();
                return false;
            }
            if (checked.privacy_held || checked.width != frame.width || checked.height != frame.height) {
                last_observe = checked.hold_reason.empty() ? "client_frame_changed_during_observe" : checked.hold_reason;
                if (checked.privacy_held) last_privacy_reason = last_observe;
                continue;
            }
            const auto point = at(fixture, step_one, frame);
            if (!point) {
                report[detail] = "fixture_hit_not_visible";
                observation_report();
                return false;
            }
            observation_report();
            const auto reply = screen_click(session.hub_port(), *point, seq);
            const auto result = screen_click_detail(reply);
            report[detail] = result;
            if (reply && screen_click_executed(*reply)) {
                if (wait_for(2000, [&] { return fixture.stage() == 1; })) {
                    last_click_sequence = *seq;
                    return true;
                }
                report[detail] = "fixture_state_did_not_change_after_click";
                return false;
            }
            if (!reply || !screen_click_rejected_before_input(*reply, *point)) {
                const auto after = session.snapshot(false);
                report[std::string(detail) + "_post_paused"] = after.paused;
                report[std::string(detail) + "_post_connected"] = after.connected;
                report[std::string(detail) + "_post_privacy_held"] = after.privacy_held;
                report[std::string(detail) + "_post_hold_reason"] = after.hold_reason;
                report[std::string(detail) + "_post_backend"] = after.capture_backend;
                report[std::string(detail) + "_post_seq"] = static_cast<int64_t>(after.last_seq);
                return false;
            }
            report[std::string(detail) + "_last_retryable_refusal"] = result;
            last_observe = result;
            minimum_sequence = *seq + 1;
        }
        report[detail] = "hub_frame_wait_timed_out";
        observation_report();
        return false;
    };
    const bool first_clicked = send_fixture_click(first, "first_click_detail") && second.stage() == 0;
    report["first_fixture_clicked"] = first_clicked;
    if (!first_clicked) return finish(1, "first_click");
    const bool first_active = GetForegroundWindow() == first.window;
    const bool second_clicked = send_fixture_click(second, "second_click_detail") && first.stage() == 1;
    report["second_fixture_clicked"] = second_clicked;
    const bool second_activated = first_active && GetForegroundWindow() == second.window;
    report["second_window_activated"] = second_activated;
    if (!second_clicked || !second_activated) return finish(1, "second_click");

    const auto previous = session.snapshot(false).last_seq;
    write_cmd(second.commands, "secret_on:screen");
    int privacy_hold_polls = 0;
    std::string last_mask_hold;
    std::string_view mask_status = "awaiting_fresh_frame";
    uint32_t checked_mask_seq = 0;
    bool password_patch_black = false, reference_patch_black = false;
    const bool masked = wait_for(6500, [&] {
        const auto f = session.snapshot();
        if (f.privacy_held) {
            ++privacy_hold_polls;
            last_mask_hold = f.hold_reason;
            mask_status = "privacy_held";
            return false;
        }
        if (f.last_seq <= previous) {
            mask_status = "awaiting_fresh_frame";
            return false;
        }
        const auto point = at(second, password_edit, f);
        const auto reference = at(second, step_one, f);
        if (!point || !reference) {
            mask_status = !point ? "password_point_unavailable" : "reference_point_unavailable";
            return false;
        }
        checked_mask_seq = f.last_seq;
        password_patch_black = black_screen_patch(f, *point);
        reference_patch_black = black_screen_patch(f, *reference);
        mask_status = !password_patch_black ? "password_patch_not_black"
                    : reference_patch_black ? "reference_patch_black" : "masked";
        return password_patch_black && !reference_patch_black;
    });
    report["password_pixels_black"] = masked;
    auto mask_diagnostics = ecu::json::Value::object();
    mask_diagnostics["status"] = std::string(mask_status);
    mask_diagnostics["initial_seq"] = static_cast<int64_t>(previous);
    mask_diagnostics["last_checked_seq"] = static_cast<int64_t>(checked_mask_seq);
    mask_diagnostics["privacy_hold_polls"] = privacy_hold_polls;
    if (!last_mask_hold.empty()) mask_diagnostics["last_hold_reason"] = last_mask_hold;
    if (checked_mask_seq) {
        mask_diagnostics["password_patch_black"] = password_patch_black;
        mask_diagnostics["reference_patch_black"] = reference_patch_black;
    }
    mask_diagnostics["password_point_visible"] = second.control_point(password_edit).has_value();
    mask_diagnostics["reference_point_visible"] = second.control_point(step_one).has_value();
    const HWND password_control = GetDlgItem(second.window, password_edit);
    mask_diagnostics["native_password_edit"] = password_control &&
        (GetWindowLongPtrW(password_control, GWL_STYLE) & ES_PASSWORD) != 0;
    mask_diagnostics["fixture_foreground"] = GetForegroundWindow() == second.window;
    GUITHREADINFO focus{};
    focus.cbSize = sizeof(focus);
    const DWORD fixture_thread = GetWindowThreadProcessId(second.window, nullptr);
    if (fixture_thread && GetGUIThreadInfo(fixture_thread, &focus)) {
        mask_diagnostics["focus"] =
            !focus.hwndFocus ? "none" : focus.hwndFocus == password_control ? "password_edit"
            : focus.hwndFocus == second.window ? "fixture_root"
            : IsChild(second.window, focus.hwndFocus) ? "other_fixture_control" : "outside_fixture";
    }
    report["password_mask_diagnostics"] = std::move(mask_diagnostics);
    const auto frame = session.snapshot(false);
    report["password_mask_diagnostics"]["latest_seq"] = static_cast<int64_t>(frame.last_seq);
    const auto stop_point = at(second, step_two, frame);
    session.emergency_stop("screen_test");
    const bool paused = wait_for(3000, [&] { return session.snapshot(false).paused; });
    report["emergency_stop_paused"] = paused;
    const auto denied = stop_point ? screen_click(session.hub_port(), *stop_point) : std::nullopt;
    const auto* offline = denied ? denied->get("offline") : nullptr;
    const bool offline_ack = offline && offline->is_bool() && offline->as_bool();
    const bool session_offline = offline_ack && wait_for(1500, [&] { return !session.is_connected(); });
    const bool fixture_unchanged = !wait_for(500, [&] { return second.stage() != 1 || first.stage() != 1; });
    if (offline_ack) report["post_stop_detail"] = session_offline ? "session_offline" : "offline_ack_client_still_connected";
    else report["post_stop_detail"] = stop_point ? screen_click_detail(denied) : "fixture_hit_not_visible";
    report["post_stop_offline_ack"] = offline_ack;
    report["session_offline"] = session_offline;
    report["post_stop_fixture_unchanged"] = fixture_unchanged;
    const bool blocked = fixture_unchanged && denied &&
                         (offline_ack ? session_offline : screen_click_refused(*denied));
    report["post_stop_action_blocked"] = blocked;
    session.stop();
    report["stopped"] = !session.is_connected();
    return finish(masked && paused && blocked && !session.is_connected() ? 0 : 1, "finished");
}

#include "wpin_latency_bench.inc"

struct MovieEffectsProbe {
    int decoded = 0;
    int trail_pixels = 0;
    int sparkle_pixels = 0;
    int protected_overlap_frames = 0;
    int hold_frames = 0;
    bool mask_clean = true;
    HRESULT error = S_OK;
};

MovieEffectsProbe inspect_movie_effects(const fs::path& path, int tip_x, int tip_y, MaskRect mask) {
    using Microsoft::WRL::ComPtr;
    MovieEffectsProbe probe;
    if (FAILED(probe.error = MFStartup(MF_VERSION))) return probe;
    struct ShutdownMf { ~ShutdownMf() { MFShutdown(); } } shutdown;
    ComPtr<IMFAttributes> attrs;
    ComPtr<IMFSourceReader> reader;
    ComPtr<IMFMediaType> format;
    constexpr DWORD stream = MF_SOURCE_READER_FIRST_VIDEO_STREAM;
    if (FAILED(probe.error = MFCreateAttributes(attrs.GetAddressOf(), 1)) ||
        FAILED(probe.error = attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE)) ||
        FAILED(probe.error = MFCreateSourceReaderFromURL(path.c_str(), attrs.Get(), reader.GetAddressOf())) ||
        FAILED(probe.error = reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE)) ||
        FAILED(probe.error = reader->SetStreamSelection(stream, TRUE)) ||
        FAILED(probe.error = MFCreateMediaType(format.GetAddressOf())) ||
        FAILED(probe.error = format->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) ||
        FAILED(probe.error = format->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32)) ||
        FAILED(probe.error = reader->SetCurrentMediaType(stream, nullptr, format.Get())) ||
        FAILED(probe.error = reader->GetCurrentMediaType(stream, format.ReleaseAndGetAddressOf()))) return probe;

    UINT32 width = 0, height = 0, raw_stride = 0;
    if (FAILED(probe.error = MFGetAttributeSize(format.Get(), MF_MT_FRAME_SIZE, &width, &height))) return probe;
    if (!width || !height || width > 8192 || height > 8192) { probe.error = E_UNEXPECTED; return probe; }
    LONG default_stride = 0;
    if (SUCCEEDED(format->GetUINT32(MF_MT_DEFAULT_STRIDE, &raw_stride))) default_stride = static_cast<LONG>(raw_stride);
    else if (FAILED(probe.error = MFGetStrideForBitmapInfoHeader(MFVideoFormat_RGB32.Data1, width, &default_stride)))
        return probe;

    const auto inspect = [&](const BYTE* top, LONG stride) {
        ++probe.decoded;
        const auto scan = [&](RECT r, auto matches) {
            int hits = 0;
            for (int y = std::max<LONG>(0, r.top); y < std::min<LONG>(height, r.bottom); ++y) {
                const auto* row = top + static_cast<ptrdiff_t>(y) * stride;
                for (int x = std::max<LONG>(0, r.left); x < std::min<LONG>(width, r.right); ++x) {
                    const auto* p = row + x * 4;
                    hits += matches(p[0], p[1], p[2]);
                }
            }
            return hits;
        };
        const auto cyan = [](int b, int g, int r) { return b > r + 17 && g > r + 13 && b > 75; };
        const auto purple = [](int b, int g, int r) { return b > g + 13 && r > g + 8 && b > 80; };
        const auto light = [](int b, int g, int r) { return std::max({b, g, r}) > 37; };
        // This is the upper-right purple spark. The expanding click ring is cyan.
        const int spark_pixels = scan({tip_x + 1, tip_y - 19, tip_x + 14, tip_y - 6}, purple);
        probe.sparkle_pixels = std::max(probe.sparkle_pixels, spark_pixels);
        if (spark_pixels >= 2) {
            // Require the trail far behind the clicked hotspot in the same decoded frame.
            probe.trail_pixels = std::max(probe.trail_pixels, scan({tip_x - 94, tip_y - 7, tip_x - 41, tip_y + 8}, cyan));
        }
        if (scan({mask.x - 18, tip_y - 3, mask.x - 5, tip_y + 20}, cyan) >= 3) {
            ++probe.protected_overlap_frames;
            probe.mask_clean &= scan({mask.x + 3, tip_y - 4, mask.x + 16, tip_y + 14}, light) == 0;
        }
        if (!scan({0, 0, static_cast<LONG>(width), static_cast<LONG>(height)}, light)) ++probe.hold_frames;
    };

    for (int i = 0; i < 180; ++i) {
        DWORD flags = 0;
        ComPtr<IMFSample> sample;
        probe.error = reader->ReadSample(stream, 0, nullptr, &flags, nullptr, sample.GetAddressOf());
        if (FAILED(probe.error) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) break;
        if (!sample) continue;
        ComPtr<IMFMediaBuffer> buffer;
        if (FAILED(probe.error = sample->ConvertToContiguousBuffer(buffer.GetAddressOf()))) break;
        ComPtr<IMF2DBuffer> surface;
        BYTE* top = nullptr;
        LONG stride = 0;
        if (SUCCEEDED(buffer.As(&surface)) && SUCCEEDED(surface->Lock2D(&top, &stride))) {
            if (top && std::abs(stride) >= static_cast<LONG>(width * 4)) inspect(top, stride);
            surface->Unlock2D();
        } else {
            DWORD bytes = 0;
            if (FAILED(probe.error = buffer->Lock(&top, nullptr, &bytes))) break;
            const auto pitch = static_cast<size_t>(std::abs(default_stride));
            if (top && pitch >= width * 4 && bytes >= pitch * height) {
                if (default_stride < 0) top += pitch * (height - 1);
                inspect(top, default_stride);
            }
            buffer->Unlock();
        }
    }
    return probe;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    SetConsoleOutputCP(CP_UTF8);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    fs::path out_dir = ecu::win::executable_dir() / L"e2e-out";
    bool screen = false, latency = false, low_latency_window = false;
    int argc = 0;
    if (LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
        for (int i = 1; i < argc; ++i) {
            if (wcscmp(argv[i], L"--out") == 0 && i + 1 < argc) out_dir = argv[++i];
            else if (wcscmp(argv[i], L"--screen") == 0) screen = true;
            else if (wcscmp(argv[i], L"--latency") == 0) latency = true;
            else if (wcscmp(argv[i], L"--low-latency-window") == 0) low_latency_window = true;
        }
        LocalFree(argv);
    }
    std::error_code ec;
    fs::create_directories(out_dir, ec);
    if (latency) return ec || screen ? 2 : latency_benchmark(out_dir, low_latency_window);
    if (screen) return ec ? 2 : screen_benchmark(out_dir, low_latency_window);

    const fs::path fixture_exe = ecu::win::executable_dir() / L"wpin_fixture.exe";
    const fs::path state_file = out_dir / L"fixture_state.json";
    const fs::path cmd_file = out_dir / L"fixture_cmd.txt";
    fs::remove(state_file, ec);
    fs::remove(cmd_file, ec);

    std::wstring cmdline = L"\"" + fixture_exe.native() + L"\" --state \"" + state_file.native() +
                           L"\" --cmd \"" + cmd_file.native() + L"\"";
    std::vector<wchar_t> cmd_mut(cmdline.begin(), cmdline.end());
    cmd_mut.push_back(L'\0');
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(fixture_exe.c_str(), cmd_mut.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        fprintf(stderr, "failed to launch wpin_fixture.exe\n");
        return 2;
    }
    CloseHandle(pi.hThread);

    HWND target = nullptr;
    const bool started = wait_for(5000, [&] {
        if (auto st = read_state(state_file); st && st->is_object()) {
            if (const auto* hv = st->get("hwnd"); hv && hv->is_int()) {
                HWND h = reinterpret_cast<HWND>(static_cast<uintptr_t>(hv->as_int()));
                if (IsWindow(h) && IsWindowVisible(h)) {
                    target = h;
                    return true;
                }
            }
        }
        return false;
    });
    if (!started || !target) {
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hProcess);
        fprintf(stderr, "fixture window did not appear\n");
        return 3;
    }

    ecu::json::Value rep = ecu::json::Value::object();
    rep["os_per_app_audio"] = WindowMovieRecorder::is_per_app_audio_supported();
    rep["os_wgc"] = SingleWindowCapturer::is_wgc_available();
    const bool require_legacy_backend = low_latency_window && is_server_2012_r2();
    rep["low_latency_window_requested"] = low_latency_window;
    rep["low_latency_window_backend_required"] = require_legacy_backend;

    // 1. Frame sequence watermark round-trip (100 samples incl. UINT32_MAX)
    bool watermark_ok = true;
    std::vector<uint8_t> wm_buf(128 * 16 * 4, 127);
    for (uint32_t seq : {0u, 1u, 42u, 0x5A5AA5A5u, 0xDEADBEEFu, 0xFFFFFFFFu}) {
        SingleWindowCapturer::stamp_seq_watermark(wm_buf, 128, 16, seq);
        uint32_t got = 0;
        if (!SingleWindowCapturer::read_seq_watermark(wm_buf.data(), 128, 16, got) || got != seq) {
            watermark_ok = false;
        }
    }
    rep["watermark_ok"] = watermark_ok;

    // 2. Capture + UIA 3-step verified task -> DONE 3/3 (background mode, zero focus steal!)
    SingleWindowCapturer cap;
    cap.set_target(target, low_latency_window);
    cap.set_max_edge(1280);
    cap.set_jpeg_quality(0.72f);
    cap.set_mask_provider(find_password_masks);

    WindowExecutor exec;
    exec.set_target(target);

    auto run_3step = [&](double& total_ms, double& step_to_frame_sum) -> bool {
        write_cmd(cmd_file, "reset:" + std::to_string(int(now_s() * 1000)));
        if (!wait_for(2000, [&] {
                auto st = read_state(state_file);
                return st && st->get("stage") && st->get("stage")->as_int() == 0;
            })) return false;
        const double t0 = now_s();
        const auto controls = query_controls(target, 64);
        if (controls.controls.empty()) return false;
        step_to_frame_sum = 0.0;
        for (const char* label : {"Step 1", "Step 2", "Step 3"}) {
            auto it = std::find_if(controls.controls.begin(), controls.controls.end(),
                                   [label](const NativeControl& c) { return c.title == label; });
            if (it == controls.controls.end()) return false;
            std::string det;
            const double ts = now_s();
            if (!background_press_control(target, *it, det)) return false;
            CapturedFrame pf;
            if (!cap.capture_frame(pf, true, true)) return false;
            step_to_frame_sum += (now_s() - ts) * 1000.0;
        }
        const bool done = wait_for(2000, [&] {
            auto st = read_state(state_file);
            return st && st->get("done") && st->get("done")->as_bool();
        });
        total_ms = (now_s() - t0) * 1000.0;
        return done;
    };

    double first_3step_ms = 0.0, dummy = 0.0;
    const bool done_3_3 = run_3step(first_3step_ms, dummy);
    rep["task_done_3_of_3"] = done_3_3;

    // 3. Password mask black-box & control-table redaction test
    write_cmd(cmd_file, "secret_on:1");
    wait_for(2000, [&] {
        auto st = read_state(state_file);
        return st && st->get("secret") && st->get("secret")->as_bool();
    });
    Sleep(100);
    std::vector<MaskRect> masks;
    std::string mask_err;
    const bool mask_found = find_password_masks(target, masks, mask_err) && !masks.empty();
    CapturedFrame secret_frame;
    const bool cap_secret_ok = cap.capture_frame(secret_frame, false, true);
    bool center_black = false;
    if (mask_found && cap_secret_ok && !secret_frame.bgra.empty()) {
        const auto& m = masks.front();
        const int cx = std::clamp((m.x + m.w / 2) * secret_frame.width / std::max(1, secret_frame.win_w), 0,
                                  secret_frame.width - 1);
        const int cy = std::clamp((m.y + m.h / 2) * secret_frame.height / std::max(1, secret_frame.win_h), 0,
                                  secret_frame.height - 1);
        const uint8_t* p = secret_frame.bgra.data() + (size_t(cy) * secret_frame.width + cx) * 4;
        center_black = (p[0] == 0 && p[1] == 0 && p[2] == 0);
    }
    const auto redacted_tbl = query_controls(target, 64);
    rep["password_mask_detected"] = mask_found;
    rep["password_pixels_black"] = center_black;
    rep["password_capture_backend"] = secret_frame.capture_backend;
    rep["password_table_redacted"] = (redacted_tbl.has_password_field && redacted_tbl.controls.empty());

    write_cmd(cmd_file, "secret_off:2");
    wait_for(2000, [&] {
        auto st = read_state(state_file);
        return st && st->get("secret") && !st->get("secret")->as_bool();
    });
    Sleep(100);

    // 4. Mapping change (window move) detection
    CapturedFrame before_move, after_move;
    cap.capture_frame(before_move, false, false);
    write_cmd(cmd_file, "move:3");
    Sleep(150);
    cap.capture_frame(after_move, false, false);
    rep["move_detected"] = (after_move.win_x != before_move.win_x || after_move.win_y != before_move.win_y);
    rep["capture_backend"] = after_move.capture_backend;

    // 5. 20-sample latency benchmark + CSV export
    std::vector<double> gap_ms, receipt_ms, post_frame_ms, cap_ms, task3_ms;
    std::ofstream csv(out_dir / L"windows_latency.csv");
    csv << "iter,action_to_receipt_ms,action_to_post_frame_ms,adjacent_action_gap_ms,capture_frame_ms\n";
    double prev_act_s = 0.0;
    const auto bench_controls = query_controls(target, 64);
    auto b1 = std::find_if(bench_controls.controls.begin(), bench_controls.controls.end(),
                           [](const NativeControl& c) { return c.title == "Step 1"; });
    for (int i = 0; i < 20; ++i) {
        const double t_sub = now_s();
        double r_ms = 0.0;
        if (b1 != bench_controls.controls.end()) {
            std::string det;
            background_press_control(target, *b1, det);
            r_ms = (now_s() - t_sub) * 1000.0;
        }
        const double t_cap = now_s();
        CapturedFrame f;
        cap.capture_frame(f, true, false);
        const double c_ms = (now_s() - t_cap) * 1000.0;
        const double pf_ms = (now_s() - t_sub) * 1000.0;
        const double g_ms = prev_act_s > 0.0 ? (t_sub - prev_act_s) * 1000.0 : 0.0;
        prev_act_s = t_sub;
        receipt_ms.push_back(r_ms);
        cap_ms.push_back(c_ms);
        post_frame_ms.push_back(pf_ms);
        if (i > 0) gap_ms.push_back(g_ms);
        csv << i << "," << r_ms << "," << pf_ms << "," << g_ms << "," << c_ms << "\n";
    }
    csv.close();

    for (int i = 0; i < 5; ++i) {
        double tm = 0.0, sm = 0.0;
        if (run_3step(tm, sm)) task3_ms.push_back(tm);
    }

    rep["bench_samples"] = static_cast<int64_t>(receipt_ms.size());
    rep["action_to_receipt_p50_ms"] = percentile(receipt_ms, 50);
    rep["action_to_receipt_p95_ms"] = percentile(receipt_ms, 95);
    rep["capture_jpeg_p50_ms"] = percentile(cap_ms, 50);
    rep["capture_jpeg_p95_ms"] = percentile(cap_ms, 95);
    rep["action_to_post_frame_p50_ms"] = percentile(post_frame_ms, 50);
    rep["action_to_post_frame_p95_ms"] = percentile(post_frame_ms, 95);
    rep["adjacent_action_gap_p50_ms"] = percentile(gap_ms, 50);
    rep["adjacent_action_gap_p95_ms"] = percentile(gap_ms, 95);
    rep["task_3step_p50_ms"] = percentile(task3_ms, 50);
    rep["task_3step_p95_ms"] = percentile(task3_ms, 95);

    // 6. ClientSession + real ecu-hub.exe WebSocket HMAC + emergency stop
    std::atomic_bool visual_pointer_moved{false};
    ClientSession sess;
    sess.on_pointer = [&](float, float, bool clicked) {
        if (!clicked) visual_pointer_moved.store(true);
    };
    SessionConfig scfg;
    scfg.mode = "background";
    scfg.max_edge = 1280;
    scfg.low_latency_window = low_latency_window;
    std::string sess_err;
    const bool sess_started = sess.start(target, scfg, sess_err);
    bool sess_conn = false;
    bool sess_frame = false;
    SessionSnapshot session_capture;
    bool session_password_pixels_black = false;
    bool session_password_cleared = false;
    bool emergency_stop_paused = false;
    bool hub_fixture_action = false, live_roundtrip = false, live_stopped = false;
    bool share_disconnected = false;
    bool live_revoked_on_target_loss = false;
    bool visual_verified = false, visual_fixture_action = false, visual_stopped = false;
    bool visual_fixture_move = false;
    std::string visual_detail;
    uint64_t visual_frames = 0;
    double visual_first_frame_ms = 0.0, visual_action_ms = 0.0;
    if (sess_started) {
        sess_conn = wait_for(4000, [&] { return sess.is_connected(); });
        sess_frame = wait_for(4000, [&] { return sess.snapshot(false).last_seq > 0; });
        session_capture = sess.snapshot(false);
        if (low_latency_window && sess_frame) {
            const auto fixture_secret_visible = [&](bool visible) {
                const auto state = read_state(state_file);
                const auto* field = state ? state->get("secret") : nullptr;
                return field && field->is_bool() && field->as_bool() == visible;
            };
            write_cmd(cmd_file, "secret_on:production-session");
            session_password_pixels_black = wait_for(3500, [&] {
                if (!fixture_secret_visible(true)) return false;
                const auto frame = sess.snapshot();
                if (!frame.connected || frame.privacy_held || frame.last_seq <= session_capture.last_seq ||
                    (require_legacy_backend && !is_legacy_low_latency_capture(frame))) return false;
                const HWND password = GetDlgItem(target, 202);
                RECT bounds{}, password_bounds{};
                POINT reference{380, 272};
                if (!password || !IsWindowVisible(password) || !GetWindowRect(target, &bounds) ||
                    !GetWindowRect(password, &password_bounds) || !ClientToScreen(target, &reference)) return false;
                const POINT center{(password_bounds.left + password_bounds.right) / 2,
                                   (password_bounds.top + password_bounds.bottom) / 2};
                const auto mask_point = screen_frame_point(bounds, frame, center);
                const auto reference_point = screen_frame_point(bounds, frame, reference);
                return mask_point && reference_point && black_screen_patch(frame, *mask_point) &&
                       !black_screen_patch(frame, *reference_point);
            });
            write_cmd(cmd_file, "secret_off:production-session");
            if (wait_for(2500, [&] { return fixture_secret_visible(false); })) {
                const auto after_clear = sess.snapshot(false).last_seq;
                session_password_cleared = wait_for(2000, [&] {
                    const auto frame = sess.snapshot(false);
                    return frame.connected && !frame.privacy_held && frame.last_seq > after_clear;
                });
            }
        }
        const auto fixture_reset = [&](const char* tag) {
            write_cmd(cmd_file, std::string("reset:") + tag);
            return wait_for(2500, [&] {
                const auto st = read_state(state_file);
                return st && st->get("stage") && st->get("stage")->as_int() == 0;
            });
        };
        const auto did_click = [&] {
            const auto st = read_state(state_file);
            return st && st->get("stage") && st->get("stage")->as_int() == 1;
        };
        if (sess_frame && fixture_reset("hub-test")) {
            const auto c = query_controls(target, 80);
            for (const auto& control : c.controls) {
                if (control.title != "Step 1") continue;
                auto request = ecu::json::Value::object();
                request["op"] = "step";
                request["after_ms"] = 0;
                request["lines"] = ecu::json::Value::Array{
                    "click " + std::to_string(control.x + control.w / 2) + " " + std::to_string(control.y + control.h / 2)};
                const auto pipe = ecu::win::connect_pipe(ecu::win::pipe_name(sess.hub_port()));
                if (pipe == static_cast<ecu::Control>(-1)) break;
                std::string carry, reply;
                if (ecu::win::write_pipe(pipe, ecu::json::dump(request) + "\n") &&
                    ecu::win::read_line(pipe, carry, reply, 10000)) {
                    hub_fixture_action = wait_for(2000, did_click);
                }
                ecu::win::close_pipe(pipe);
                break;
            }
        }
        if (sess_frame) {
            // An explicit local fixture starts no microphone and sends no external requests.
            LiveOptions live_options;
            live_options.provider = "fake:loopback";
            std::string error;
            if (sess.start_live(live_options, error)) {
                live_roundtrip = wait_for(8000, [&] {
                    const auto snap = sess.snapshot(false);
                    return snap.live_active && !snap.live_transcript.empty() && snap.live_reply_audio_frames > 0;
                });
                sess.stop_live();
                live_stopped = wait_for(3000, [&] {
                    const auto snap = sess.snapshot(false);
                    return !snap.live_active && !snap.live_connecting;
                });
                Sleep(100);
            }
            if (live_roundtrip && live_stopped && sess.start_live(live_options, error) &&
                wait_for(5000, [&] { return sess.snapshot(false).live_active; })) {
                const auto before_minimize = sess.snapshot(false).last_seq;
                ShowWindowAsync(target, SW_MINIMIZE);
                live_revoked_on_target_loss = wait_for(3500, [&] {
                    const auto snap = sess.snapshot();
                    return snap.privacy_held && !snap.live_active && !snap.live_connecting &&
                           snap.last_preview_bgra.empty();
                });
                ShowWindowAsync(target, SW_RESTORE);
                wait_for(3500, [&] {
                    const auto snap = sess.snapshot(false);
                    return !snap.privacy_held && snap.last_seq > before_minimize;
                });
            }
            sess.stop_live();
        }
        if (ClientSession::realtime_visual_available() && sess_frame && fixture_reset("rtc-test")) {
            const double started = now_s();
            if (sess.set_realtime_visual(true, visual_detail)) {
                visual_verified = wait_for(8000, [&] {
                    const auto snap = sess.snapshot(false);
                    visual_frames = snap.visual_verified_frames;
                    visual_detail = snap.visual_note;
                    return snap.visual_ready && visual_frames > 0;
                });
                if (visual_verified) {
                    visual_first_frame_ms = (now_s() - started) * 1000.0;
                    const auto c = query_controls(target, 80);
                    for (const auto& control : c.controls) {
                        if (control.title != "Step 1") continue;
                        const std::string line = "click " + std::to_string(control.x + control.w / 2) + " " +
                                                 std::to_string(control.y + control.h / 2);
                        const double submitted = now_s();
                        const bool acted = sess.visual_step_for_test(line, visual_detail);
                        visual_action_ms = (now_s() - submitted) * 1000.0;
                        visual_fixture_action = acted && wait_for(2000, did_click);
                        const auto previous_frame = sess.snapshot(false).visual_verified_frames;
                        if (visual_fixture_action && wait_for(3000, [&] {
                            return sess.snapshot(false).visual_verified_frames > previous_frame;
                        })) {
                            visual_pointer_moved.store(false);
                            std::string move_detail;
                            const auto move = "move " + std::to_string(control.x + control.w / 2) + " " +
                                              std::to_string(control.y + control.h / 2);
                            visual_fixture_move = sess.visual_step_for_test(move, move_detail) &&
                                                  wait_for(1000, [&] { return visual_pointer_moved.load(); });
                            rep["webrtc_move_status"] = move_detail;
                        }
                        break;
                    }
                }
                sess.set_realtime_visual(false, visual_detail);
                visual_stopped = wait_for(2500, [&] {
                    const auto snap = sess.snapshot(false);
                    return !snap.visual_enabled && !snap.visual_ready;
                });
            }
        }
        sess.emergency_stop("e2e_test");
        Sleep(120);
        emergency_stop_paused = sess.snapshot(false).paused;
        rep["emergency_stop_paused"] = emergency_stop_paused;
        sess.stop();
        const auto stopped = sess.snapshot();
        share_disconnected = !stopped.connected && !stopped.paused &&
            !stopped.live_active && !stopped.visual_enabled && stopped.last_preview_bgra.empty();
    }
    rep["share_disconnect_clears_state"] = share_disconnected;
    rep["session_capture_backend"] = session_capture.capture_backend;
    rep["low_latency_window_active"] = session_capture.low_latency_window;
    if (low_latency_window) {
        rep["session_password_pixels_black"] = session_password_pixels_black;
        rep["session_password_cleared"] = session_password_cleared;
    }
    rep["hub_fixture_real_action"] = hub_fixture_action;
    rep["live_local_roundtrip"] = live_roundtrip;
    rep["live_stop_ok"] = live_stopped;
    rep["live_revoked_on_target_loss"] = live_revoked_on_target_loss;
    rep["webrtc_built"] = ClientSession::realtime_visual_available();
    rep["webrtc_h264_verified"] = visual_verified;
    rep["webrtc_hub_fixture_action"] = visual_fixture_action;
    rep["webrtc_hub_fixture_move"] = visual_fixture_move;
    rep["webrtc_state_stopped"] = visual_stopped;
    rep["webrtc_verified_frames"] = static_cast<int64_t>(visual_frames);
    rep["webrtc_first_verified_frame_ms"] = visual_first_frame_ms;
    rep["webrtc_action_receipt_ms"] = visual_action_ms;
    if (!visual_detail.empty()) rep["webrtc_status"] = visual_detail;
    rep["hub_session_connected"] = sess_conn;
    rep["hub_session_frame_received"] = sess_frame;
    if (!sess_err.empty()) rep["hub_session_error"] = sess_err;

    // 7. Encode a local fixture and inspect pointer art and privacy in the decoded MP4.
    WindowMovieRecorder movie;
    MovieEvent final_ev{};
    std::atomic_bool movie_done{false}, movie_running{false}, force_hold{false}, held{false};
    write_cmd(cmd_file, "reset:movie-effects");
    const bool movie_fixture_ready = wait_for(2000, [&] {
        const auto state = read_state(state_file);
        return state && state->get("stage") && state->get("stage")->as_int() == 0;
    });
    RECT movie_bounds{};
    const bool movie_bounds_ok = GetWindowRect(target, &movie_bounds) && movie_bounds.right - movie_bounds.left >= 340 &&
                                 movie_bounds.bottom - movie_bounds.top >= 270;
    const int tip_x = 196;
    const int tip_y = movie_bounds.bottom - movie_bounds.top - 43;
    const MaskRect overlay_mask{tip_x + 65, tip_y - 16, 56, 37};
    const bool mov_started = movie_fixture_ready && movie_bounds_ok && movie.start(target, ecu::win::utf8(out_dir.native()), true,
        [&](HWND window, std::vector<MaskRect>& regions, std::string& error) {
            if (force_hold.load()) { error = "synthetic_recording_privacy_hold"; return false; }
            if (!find_password_masks(window, regions, error)) return false;
            regions.push_back(overlay_mask);
            return true;
        }, [&](const MovieEvent& ev) {
            if (ev.kind == MovieEventKind::Running) movie_running.store(true);
            if (ev.kind == MovieEventKind::PrivacyHold) held.store(true);
            if (ev.kind == MovieEventKind::Saved || ev.kind == MovieEventKind::Failed) {
                final_ev = ev;
                movie_done.store(true);
            }
        });
    if (mov_started) {
        if (wait_for(3500, [&] { return movie_running.load() || movie_done.load(); }) && movie_running.load()) {
            const auto pointer_at = [&](int x, bool click) {
                movie.update_pointer(static_cast<float>(movie_bounds.left + x),
                                     static_cast<float>(movie_bounds.top + tip_y), click);
            };
            Sleep(180);
            const auto trail_burst = [&] {
                // Queue the synthetic path together so coarse Sleep ticks do not age
                // its distant samples out before the clicked frame reaches the recorder.
                for (int i = 12; i > 0; --i) pointer_at(tip_x - i * 10, false);
                pointer_at(tip_x, true);
            };
            trail_burst();
            Sleep(450);
            trail_burst();
            Sleep(300);
            for (int i = 0; i < 3; ++i) {
                // Hotspot outside the mask, but the wing and effect extend across its edge.
                pointer_at(overlay_mask.x - 11, true);
                Sleep(100);
            }
            force_hold.store(true);
            for (int i = 0; i < 3; ++i) {
                pointer_at(tip_x, true);
                Sleep(100);
            }
        }
        movie.stop();
        wait_for(4000, [&] { return movie_done.load(); });
    }
    uint64_t mp4_bytes = 0;
    if (!final_ev.path.empty()) {
        mp4_bytes = fs::file_size(fs::path(ecu::win::wide(final_ev.path)), ec);
        if (ec) mp4_bytes = 0;
    }
    const bool movie_saved = final_ev.kind == MovieEventKind::Saved && mp4_bytes > 0;
    const auto movie_probe = movie_saved ? inspect_movie_effects(fs::path(ecu::win::wide(final_ev.path)), tip_x, tip_y, overlay_mask)
                                         : MovieEffectsProbe{};
    const bool movie_trail = movie_probe.trail_pixels >= 8;
    const bool movie_sparkles = movie_probe.sparkle_pixels >= 2;
    const bool movie_mask_protected = movie_probe.protected_overlap_frames > 0 && movie_probe.mask_clean;
    const bool movie_hold_black = held.load() && movie_probe.hold_frames > 0;
    rep["movie_saved"] = movie_saved;
    rep["movie_frames"] = static_cast<int64_t>(final_ev.frames_written);
    rep["movie_bytes"] = static_cast<int64_t>(mp4_bytes);
    rep["movie_has_audio"] = final_ev.has_audio;
    rep["movie_decoded_frames"] = movie_probe.decoded;
    rep["movie_decode_hresult"] = static_cast<int64_t>(movie_probe.error);
    rep["movie_pointer_trail_visible"] = movie_trail;
    rep["movie_pointer_sparkles_visible"] = movie_sparkles;
    rep["movie_pointer_mask_protected"] = movie_mask_protected;
    rep["movie_privacy_hold_black"] = movie_hold_black;
    rep["movie_trail_pixels"] = movie_probe.trail_pixels;
    rep["movie_sparkle_pixels"] = movie_probe.sparkle_pixels;
    rep["movie_mask_overlap_frames"] = movie_probe.protected_overlap_frames;
    rep["movie_black_frames"] = movie_probe.hold_frames;
    if (!final_ev.error.empty()) rep["movie_error"] = final_ev.error;

    // 8. Isolated 8-client MCP attach/detach test (does not touch real profile)
    {
        const fs::path iso_home = out_dir / L"iso-home";
        fs::create_directories(iso_home, ec);
        const std::string prev_up = ecu::win::environment("USERPROFILE");
        const std::string prev_ad = ecu::win::environment("APPDATA");
        SetEnvironmentVariableW(L"USERPROFILE", iso_home.c_str());
        SetEnvironmentVariableW(L"APPDATA", (iso_home / L"AppData" / L"Roaming").c_str());
        const std::string mcp_exe = ecu::win::utf8((ecu::win::executable_dir() / L"ecu-mcp.exe").native());
        auto before = discover_clients(mcp_exe);
        int attached_ok = 0;
        std::string last_client_err;
        for (const auto& c : before) {
            std::string m;
            if (set_client_attached(c.id, mcp_exe, true, m)) ++attached_ok;
            else last_client_err = c.id + ":" + m;
        }
        auto after_on = discover_clients(mcp_exe);
        int count_on = 0;
        std::string first_bad;
        for (const auto& c : after_on) {
            if (c.attached && !c.conflict) ++count_on;
            else if (first_bad.empty()) first_bad = c.id + ":" + c.message;
        }
        for (const auto& c : before) {
            std::string m;
            set_client_attached(c.id, mcp_exe, false, m);
        }
        SetEnvironmentVariableW(L"USERPROFILE", prev_up.empty() ? nullptr : ecu::win::wide(prev_up).c_str());
        SetEnvironmentVariableW(L"APPDATA", prev_ad.empty() ? nullptr : ecu::win::wide(prev_ad).c_str());
        rep["clients_attached_ok"] = (attached_ok == 8 && count_on == 8);
        rep["clients_attached_n"] = attached_ok;
        rep["clients_verified_n"] = count_on;
        if (!last_client_err.empty()) rep["clients_attach_err"] = last_client_err;
        if (!first_bad.empty()) rep["clients_bad"] = first_bad;
    }

    // Shutdown fixture cleanly
    write_cmd(cmd_file, "quit:999");
    WaitForSingleObject(pi.hProcess, 2000);
    TerminateProcess(pi.hProcess, 0);
    CloseHandle(pi.hProcess);

    const std::string json_out = ecu::json::dump(rep) + "\n";
    ecu::win::atomic_write(out_dir / L"e2e_report.json", json_out);
    printf("%s", json_out.c_str());
    const bool legacy = done_3_3 && watermark_ok && mask_found && center_black && sess_conn && sess_frame &&
                        hub_fixture_action && live_roundtrip && live_stopped && live_revoked_on_target_loss &&
                        share_disconnected;
    const bool realtime = !ClientSession::realtime_visual_available() ||
                          (visual_verified && visual_fixture_action && visual_fixture_move && visual_stopped);
    const bool movie_effects = movie_saved && movie_trail && movie_sparkles && movie_mask_protected && movie_hold_black;
    const bool low_latency_checks = !low_latency_window ||
        (session_password_pixels_black && session_password_cleared && emergency_stop_paused &&
         (!require_legacy_backend || (is_legacy_low_latency_capture(session_capture) &&
                                      secret_frame.capture_backend == "PrintWindow-Legacy")));
    return legacy && realtime && movie_effects && low_latency_checks ? 0 : 1;
}
#endif
