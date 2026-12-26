#ifndef _WIN32
int main() { return 0; }
#else
#include "wpin_anim.hpp"
#include "wpin_i18n.hpp"
#include "wpin_overlay.hpp"
#include "wpin_voice.hpp"
#include "wpin_resource.h"
#include "../client/wpin_capture.hpp"
#include "../client/wpin_connect_win.hpp"
#include "../client/wpin_input.hpp"
#include "../client/wpin_live_audio.hpp"
#include "../client/wpin_movie.hpp"
#include "../client/wpin_model_catalog.hpp"
#include "../client/wpin_session.hpp"
#include "../client/wpin_uia.hpp"
#include "../gfx/wpingfx.hpp"

#include "ecu_json.hpp"
#include "ecu_win.hpp"

#include <commctrl.h>
#include <shellapi.h>
#include <shcore.h>
#include <shellscalingapi.h>
#include <wincodec.h>
#include <windowsx.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <optional>
#include <thread>
#include <ctime>
#include <mutex>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <numeric>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;
using namespace wpin::gfx;
using namespace wpin::client;
using wpin::app::Lang;
using wpin::app::tr;

namespace {

constexpr char kWingpinVersion[] = "1.3.23";
constexpr int kCopyDiagnostics = 511;
constexpr UINT kTrayMsg = WM_APP + 42;
constexpr UINT kTrayID = 1001;
constexpr UINT_PTR kAnimTimer = 10;
constexpr UINT_PTR kTalkReleaseTimer = 11;
constexpr int kGlobalShortcutBase = 1500;
constexpr int kShortcutToggleBase = 440;
constexpr int kShortcutEditBase = 444;
constexpr UINT kShortcutModifiers = MOD_CONTROL | MOD_ALT | MOD_SHIFT;

enum class Shortcut { Settings, Panel, Stop, Talk };
struct ShortcutSpec {
    UINT key;
    const char* label_zh;
    const char* label_en;
    const char* preference;
    bool enabled;
};

constexpr std::array kShortcuts{
    ShortcutSpec{VK_F8, "打开设置", "Open settings", "hotkey_settings", true},
    ShortcutSpec{VK_F9, "打开控制台", "Open console", "hotkey_console", true},
    ShortcutSpec{VK_F10, "紧急停止", "Emergency stop", "hotkey_stop", true},
    ShortcutSpec{VK_F11, "按住说话", "Hold to talk", "hotkey_talk", false},
};

struct ShortcutChord {
    UINT modifiers = 0;
    UINT key = 0;
    bool operator==(const ShortcutChord&) const = default;
};

struct ShortcutState {
    ShortcutChord chord;
    bool enabled = false;
    int registered_id = 0;
    int cleanup_id = 0;
    DWORD error = ERROR_SUCCESS;
};

std::string shortcut_key_name(UINT key) {
    if ((key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9')) return std::string(1, static_cast<char>(key));
    if (key >= VK_F1 && key <= VK_F24 && key != VK_F12) return "F" + std::to_string(key - VK_F1 + 1);
    switch (key) {
        case VK_SPACE: return "Space";
        case VK_RETURN: return "Enter";
        case VK_BACK: return "Backspace";
        case VK_TAB: return "Tab";
        case VK_DELETE: return "Delete";
        case VK_INSERT: return "Insert";
        case VK_HOME: return "Home";
        case VK_END: return "End";
        case VK_PRIOR: return "PgUp";
        case VK_NEXT: return "PgDn";
        case VK_LEFT: return "Left";
        case VK_RIGHT: return "Right";
        case VK_UP: return "Up";
        case VK_DOWN: return "Down";
    }
    return {};
}

bool shortcut_allowed(ShortcutChord chord) {
    if ((chord.modifiers & ~kShortcutModifiers) || shortcut_key_name(chord.key).empty()) return false;
    return (chord.key >= VK_F1 && chord.key <= VK_F24) || (chord.modifiers & (MOD_CONTROL | MOD_ALT));
}

std::string shortcut_chord_name(ShortcutChord chord) {
    std::string label;
    if (chord.modifiers & MOD_CONTROL) label += "Ctrl+";
    if (chord.modifiers & MOD_ALT) label += "Alt+";
    if (chord.modifiers & MOD_SHIFT) label += "Shift+";
    return label + shortcut_key_name(chord.key);
}

constexpr auto default_shortcuts() {
    std::array<ShortcutState, kShortcuts.size()> defaults{};
    for (size_t i = 0; i < defaults.size(); ++i) {
        defaults[i].chord = {kShortcutModifiers, kShortcuts[i].key};
        defaults[i].enabled = kShortcuts[i].enabled;
    }
    return defaults;
}

constexpr UINT kSessionEvent = WM_APP + 43;
constexpr UINT kStartupDeferred = WM_APP + 45;
constexpr UINT kStartupLoaded = WM_APP + 46;
constexpr int kWinW = 640;
constexpr int kWinH = 398;
constexpr int kPopoverW = 360;
constexpr int kPopoverShort = 119;
constexpr int kPopoverTall = 565;
constexpr int kWindowsPerPage = 4;
constexpr int kHistoryPerPage = 6;
constexpr int kChooseLiveModel = 308;
constexpr int kSaveTaskCredential = 309;
constexpr int kDeleteTaskCredential = 310;
constexpr int kSaveLiveCredential = 311;
constexpr int kDeleteLiveCredential = 312;
constexpr int kOpenModelCatalog = 313;
constexpr int kSaveModelName = 314;
constexpr int kDismissAnswer = 919;
constexpr int kWindowScope = 222;
constexpr int kDisplayScope = 223;
constexpr int kChooseDisplay = 224;
constexpr int kToggleLowLatencyWindow = 422;
constexpr int kToggleLive = 923;
constexpr int kToggleVisual = 924;
constexpr int kChooseLiveMic = 925;
constexpr int kToggleLivePlayback = 926;

enum class Tab { Home, Models, Experience, Clients, History, Permissions };

enum class EventType { Pointer, Confirm, Task, Question, Stopped, Movie, Error };

bool history_running(std::string_view state) {
    return state == "active" || state == "running" || state == "working";
}

bool history_finished(std::string_view state) {
    return state == "done" || state == "completed" || state == "failed" || state == "error" ||
           state == "stopped" || state == "cancelled" || state == "dismissed";
}

struct TaskObservation {
    std::time_t wall = 0;
    std::chrono::steady_clock::time_point tick{};
};

struct HistoryTiming {
    std::time_t started_at = 0;
    std::time_t ended_at = 0;
    std::optional<int64_t> elapsed_ms;
    std::optional<std::chrono::steady_clock::time_point> start_tick;
};
struct UiEvent {
    EventType type{};
    std::string id, state, text;
    float x = 0, y = 0;
    bool click = false;
    TaskObservation observed{};
};

struct HitBox {
    Rect r;
    int id;
};

struct DisplayChoice {
    HMONITOR handle = nullptr;
    RECT bounds{};
    std::wstring device;
    bool primary = false;
};

struct CredentialStatus {
    bool available_in_environment = false;
    bool stored = false;
};

struct ModelCatalogJob {
    uint64_t generation;
    std::string provider;
    std::string destination;
    std::shared_ptr<std::atomic_bool> cancelled;
};

struct ModelCatalogWork {
    std::mutex mutex;
    std::condition_variable wake;
    bool exiting = false;
    std::optional<ModelCatalogJob> pending;
    std::optional<std::pair<uint64_t, ModelCatalogResult>> result;
};

struct ModelCatalogUi {
    HWND hwnd = nullptr;
    HWND destination_label = nullptr, search = nullptr, refresh = nullptr;
    HWND list = nullptr, status = nullptr, choose = nullptr, close = nullptr;
    HFONT font = nullptr;
    int provider = -1;
    Lang lang = Lang::Zh;
    std::string destination;
    std::vector<std::string> models;
    bool requested = false;
    bool loading = false;
    ModelCatalogStatus result_status = ModelCatalogStatus::Unavailable;
    uint64_t generation = 0;
    std::shared_ptr<std::atomic_bool> cancellation;
    ModelCatalogWork work;
    std::thread worker;
};

struct AppState {
    Tab tab = Tab::Home;
    ThemeMode theme = ThemeMode::System;
    Lang lang = Lang::Zh;
    bool dark_effective = false;

    std::vector<WindowInfo> windows;
    int selected_win = -1;
    std::string mode = "background";
    int quality_idx = 0; // 0=720p, 1=1080p, 2=4K, 3=Native
    float jpeg_quality = 0.72f;
    bool low_latency_window = false;
    bool confirmations = true;
    int max_refusals = 3;
    bool show_pointer = true;
    bool show_trail = true;
    bool show_sparkles = true;
    wpin::gfx::SparkLevel spark_level = wpin::gfx::SparkLevel::Full;
    bool edge_glow = true;
    bool record_pointer = true;
    bool record_app_audio = false;
    int provider_idx = 0;
    int live_model_idx = 0;
    bool live_playback = false;
    int experience_deck = 0;
    int window_page = 0;
    int history_page = 0;
    int history_detail = -1;
    int history_detail_page = 0;
    std::string model_name;
    ModelCatalogUi model_catalog;
    std::string history_search;
    std::string task_draft;
    std::string current_task;
    std::string current_state;
    std::string latest_answer;
    std::wstring live_microphone;
    std::string live_mic_label;
    std::string live_local_note, visual_local_note;
    std::vector<std::string> history_ids;
    std::vector<std::time_t> history_times;
    std::vector<HistoryTiming> history_timings;
    std::array<int, 7> history_daily{};
    bool popover_open = false;
    bool popover_details = false;
    bool voice_listening = false;
    bool shortcut_talk_active = false;
    ULONGLONG shortcut_talk_started = 0;
    std::array<ShortcutState, kShortcuts.size()> shortcuts = default_shortcuts();
    int shortcut_edit = -1;
    std::array<bool, 8> shortcut_edit_modifiers{};
    ShortcutChord last_recorded_chord;
    DWORD last_recorded_at = 0;
    HWND active_target = nullptr;
    HMONITOR active_display = nullptr;
    DisplayChoice confirmed_display{};
    std::vector<DisplayChoice> displays;
    int selected_display = -1;
    bool display_scope = false;
    bool share_confirming = false;
    HWND history_edit = nullptr, model_edit = nullptr;
    HWND task_key_edit = nullptr, live_key_edit = nullptr;
    std::array<CredentialStatus, 8> task_keys{};
    CredentialStatus live_key;
    HWND popover_hwnd = nullptr, composer_edit = nullptr;
    HWND reply_hwnd = nullptr, reply_edit = nullptr;
    HFONT main_font = nullptr, popover_font = nullptr, reply_font = nullptr;
    HBRUSH edit_brush = nullptr;
    COLORREF edit_background = CLR_INVALID;
    Surface popover_surf, reply_surf;
    Point popover_hover{-1, -1}, reply_hover{-1, -1}, pointer_tip{};
    std::vector<HitBox> popover_hits, reply_hits;
    std::mutex events_mutex;
    std::deque<UiEvent> events;
    std::mutex startup_mu;
    std::vector<ClientStatus> pending_clients;
    std::vector<WindowInfo> pending_windows;
    std::thread startup_worker;
    std::atomic_bool startup_stop{false};
    bool deferred_init_done = false;
    bool skip_first_paint = true;
    std::filesystem::path startup_profile_path;
    double startup_t0_ms = 0.0;
    double sp_dpi_com_ms = 0.0, sp_prefs_ms = 0.0, sp_wnd_ms = 0.0, sp_gfx_ms = 0.0;
    double sp_show_ms = 0.0, sp_render_ms = 0.0, sp_update_ms = 0.0, sp_tray_ms = 0.0;
    double sp_deferred_ms = 0.0, sp_loaded_ms = 0.0;

    std::vector<ClientStatus> clients;
    std::vector<std::string> history;
    std::string status_banner;
    std::string status_banner_shown;
    ULONGLONG status_banner_at = 0;
    bool status_banner_error = false;
    wpin::app::UiAnim anim;
    bool answer_dismissed = false;
    std::string pending_confirm_id;
    std::string pending_confirm_text;
    std::string pending_question_id;
    std::string pending_question_text;
    bool recording = false;
    uint64_t recording_id = 0;
    std::string last_recording_path;

    // Virtual pointer animation state
    float ptr_x = 240.0f, ptr_y = 180.0f;
    bool ptr_click = false;
    float ptr_pulse = 0.0f;
    std::deque<TrailSample> trail;
    std::vector<Sparkle> sparks;

    wpin::app::VoiceInput voice;
    ClientSession session;
    WindowMovieRecorder movie;
    wpin::app::PointerOverlay pointer_overlay;
    wpin::app::EdgeGlowOverlay edge_glow_overlay;
    Surface main_surf;
    HWND main_hwnd = nullptr;
    bool main_ready = false;
    FrameStats last_stats{};
    std::vector<HitBox> hits;
    Point hover{-1, -1};
};

AppState* g_app = nullptr;

int quality_max_edge(int idx) {
    switch (idx) {
        case 0: return 1280;
        case 1: return 1920;
        case 2: return 3840;
        default: return 0;
    }
}

const char* quality_label(int idx) {
    switch (idx) {
        case 0: return "720p";
        case 1: return "1080p";
        case 2: return "4K";
        default: return "Native";
    }
}

const char* const kProviders[] = {
    "openai", "anthropic", "gemini", "deepseek", "openrouter", "ollama", "gemini-cli", "codex"
};
constexpr const char* kProviderNames[] = {
    "OpenAI", "Anthropic", "Gemini", "DeepSeek", "OpenRouter", "Ollama", "Gemini CLI", "Codex"
};
const char* const kProviderEnv[] = {
    "OPENAI_API_KEY", "ANTHROPIC_API_KEY", "GEMINI_API_KEY", "DEEPSEEK_API_KEY",
    "OPENROUTER_API_KEY", "", "", ""
};

struct LiveModelOption { const char* name; const char* spec; const char* key; };
constexpr LiveModelOption kLiveModels[] = {
    {"Gemini Live", "gemini-live:gemini-live-1", "GEMINI_API_KEY"},
    {"Gemini Duplex", "gemini-duplex:gemini-live-duplex-1", "GEMINI_API_KEY"},
    {"OpenAI Realtime", "openai-realtime:gpt-realtime-2.1", "OPENAI_API_KEY"},
};

bool share_selected(const AppState& s) {
    return s.active_target || s.active_display;
}

const DisplayChoice* selected_display(const AppState& s) {
    if (s.selected_display < 0 || s.selected_display >= static_cast<int>(s.displays.size())) return nullptr;
    return &s.displays[s.selected_display];
}

std::string display_label(Lang lang, const DisplayChoice& display, size_t index) {
    const auto dimensions = std::to_string(display.bounds.right - display.bounds.left) + " × " +
                            std::to_string(display.bounds.bottom - display.bounds.top);
    return tr(lang, "显示器 ", "Display ") + std::to_string(index + 1) + " · " + dimensions +
           (display.primary ? tr(lang, " · 主显示器", " · Primary") : "");
}

bool save_bgra_png(const std::filesystem::path& path, const std::vector<uint8_t>& bgra, uint32_t w, uint32_t h) {
    if (bgra.size() < size_t(w) * size_t(h) * 4) return false;
    ComPtr<IWICImagingFactory> f;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(f.GetAddressOf())))) {
        return false;
    }
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> frame;
    if (FAILED(f->CreateStream(stream.GetAddressOf())) ||
        FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) ||
        FAILED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, enc.GetAddressOf())) ||
        FAILED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)) ||
        FAILED(enc->CreateNewFrame(frame.GetAddressOf(), nullptr)) ||
        FAILED(frame->Initialize(nullptr)) ||
        FAILED(frame->SetSize(w, h))) {
        return false;
    }
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(frame->SetPixelFormat(&fmt)) ||
        FAILED(frame->WritePixels(h, w * 4, static_cast<UINT>(bgra.size()), const_cast<BYTE*>(bgra.data()))) ||
        FAILED(frame->Commit()) || FAILED(enc->Commit())) {
        return false;
    }
    return true;
}

double pct(std::vector<double> vals, double p) {
    if (vals.empty()) return 0.0;
    std::sort(vals.begin(), vals.end());
    const size_t idx = std::min(vals.size() - 1, static_cast<size_t>(std::ceil((p / 100.0) * vals.size())) - 1);
    return vals[idx];
}

void add_hit(AppState& s, Rect r, int id) { s.hits.push_back({r, id}); }

void draw_pill(CommandList& cl, AppState& s, const ThemePalette& p, Rect r, const char* label, bool active,
               int hit_id, bool danger = false) {
    const bool enabled = hit_id > 0;
    const bool hov = enabled && r.contains(s.hover.x, s.hover.y);
    const float ht = s.anim.hover_value(hit_id, hov);
    const float po = s.anim.press_offset(hit_id);
    if (po != 0.0f) r.y += po;
    const float rad = std::min(10.0f, r.h * 0.5f);
    if (active) {
        Color top = danger ? Color::hex(p.dark ? 0xFB7185 : 0xE11D48) : Color::hex(p.dark ? 0x3B82F6 : 0x2563EB);
        Color bot = danger ? Color::hex(p.dark ? 0xE11D48 : 0xBE123C) : Color::hex(p.dark ? 0x2563EB : 0x1D4ED8);
        if (enabled && ht > 0.0f) {
            top = wpin::app::color_lerp(top, danger ? Color::hex(0xF43F5E) : Color::hex(0x60A5FA), ht * 0.35f);
            bot = wpin::app::color_lerp(bot, danger ? Color::hex(0xE11D48) : Color::hex(0x2563EB), ht * 0.35f);
        }
        if (!enabled) { top.a *= 0.45f; bot.a *= 0.45f; }
        else cl.shadow(r, rad, 4.0f + ht * 2.5f, Color::rgba(top.r, top.g, top.b, (p.dark ? 0.22f : 0.16f) + ht * 0.10f), 1.5f + ht * 0.5f);
        cl.gradient_rect(r, rad, top, bot, 0.0f, Color::rgba(0, 0, 0, 0));
        cl.text(r, label, 12.5f, Color::rgba(1, 1, 1, enabled ? 0.98f : 0.72f), 600, 1);
    } else {
        const Color base_fill = p.dark ? Color::hex(0x1E293B) : Color::hex(0xF1F5F9);
        const Color hov_fill = p.dark ? Color::hex(0x283548) : Color::hex(0xE2E8F0);
        Color fill = wpin::app::color_lerp(base_fill, hov_fill, ht);
        Color border = wpin::app::color_lerp(p.cardBorder, p.accentPrimary, ht);
        Color ink = danger ? p.danger : (p.dark ? Color::hex(0xE2E8F0) : Color::hex(0x334155));
        if (!enabled) {
            fill = Color::rgba(fill.r, fill.g, fill.b, 0.48f);
            border.a *= 0.50f;
            ink.a *= 0.42f;
        }
        cl.rect(r, rad, fill, 1.0f + ht * 0.25f, border);
        cl.text(r, label, 12.5f, ink, 550, 1);
    }
    if (enabled) add_hit(s, r, hit_id);
}

void draw_toggle(CommandList& cl, AppState& s, const ThemePalette& p, Rect row, const char* label, bool on, int hit_id) {
    const bool enabled = hit_id > 0;
    const bool hov = enabled && row.contains(s.hover.x, s.hover.y);
    const float ht = s.anim.hover_value(hit_id, hov);
    const float kt = s.anim.toggle_value(hit_id, on);
    Color ink = p.textPrimary;
    if (!enabled) ink.a *= 0.46f;
    cl.text({row.x, row.y, row.w - 54.0f, row.h}, label, 13.0f, ink, 550, 0);
    const Rect sw{row.x + row.w - 44.0f, row.y + (row.h - 24.0f) * 0.5f, 44.0f, 24.0f};
    const Color off_track = p.dark ? Color::hex(0x334155, enabled ? 1.0f : 0.45f)
                                   : Color::hex(0xCBD5E1, enabled ? 1.0f : 0.45f);
    Color on_top = Color::hex(p.dark ? 0x3B82F6 : 0x2563EB);
    Color on_bot = Color::hex(p.dark ? 0x2563EB : 0x1D4ED8);
    if (!enabled) { on_top.a *= 0.45f; on_bot.a *= 0.45f; }
    if (kt > 0.01f && kt < 0.99f) {
        cl.gradient_rect(sw, 12.0f, wpin::app::color_lerp(off_track, on_top, kt),
                         wpin::app::color_lerp(off_track, on_bot, kt));
    } else if (kt >= 0.99f) {
        cl.gradient_rect(sw, 12.0f, on_top, on_bot);
    } else {
        cl.rect(sw, 12.0f, off_track);
    }
    if (enabled && ht > 0.01f) {
        cl.rect({sw.x - 1.5f, sw.y - 1.5f, sw.w + 3.0f, sw.h + 3.0f}, 13.5f, Color::rgba(0, 0, 0, 0),
                1.2f, Color::rgba(p.accentPrimary.r, p.accentPrimary.g, p.accentPrimary.b, 0.35f * ht));
    }
    const float kx = wpin::app::anim_lerp(sw.x + 12.0f, sw.x + 32.0f, kt);
    cl.circle(kx, sw.y + 13.0f, 9.0f, Color::rgba(0, 0, 0, enabled ? 0.14f : 0.06f));
    cl.circle(kx, sw.y + 12.0f, 9.0f + ht * 0.45f, Color::rgba(1, 1, 1, enabled ? 1.0f : 0.72f));
    if (enabled) add_hit(s, row, hit_id);
}

#include "wpin_dashboard.inc"
#include "wpin_dashboard_pages.inc"

void protect_window(HWND hwnd) {
    // 0x11 excludes the window on newer Windows. Server 2012 R2 uses monitor-only.
    if (!SetWindowDisplayAffinity(hwnd, 0x11)) SetWindowDisplayAffinity(hwnd, WDA_MONITOR);
}

void build_main_ui(AppState& s, CommandList& cl, float w, float h) {
    s.hits.clear();
    const bool dark = s.theme == ThemeMode::System ? is_system_dark_mode() : s.theme == ThemeMode::Dark;
    s.dark_effective = dark;
    const ThemePalette p = dashboard_palette(dark);
    const auto snap = s.session.snapshot(s.tab == Tab::Home || s.tab == Tab::Permissions);
    s.anim.trigger_tab(static_cast<int>(s.tab), s.history_detail);
    draw_dashboard_chrome(s, cl, p, snap, w, h);
    const size_t body_start = cl.size();
    if (s.tab == Tab::Home) draw_dashboard(s, cl, p, snap, w, h);
    else draw_dashboard_page(s, cl, p, snap, w, h);
    const float slide_dx = (s.tab == Tab::Models || s.tab == Tab::History)
        ? 0.0f
        : (1.0f - wpin::app::ease_out_cubic(s.anim.page_t)) * 8.0f * s.anim.page_dir;
    if (s.anim.enabled && s.anim.page_t < 1.0f) {
        cl.transform_from(body_start, slide_dx, 0.0f, 0.55f + 0.45f * wpin::app::ease_out_cubic(s.anim.page_t));
    }

    if (!s.status_banner.empty()) s.status_banner_shown = s.status_banner;
    const float bt = s.anim.enabled ? wpin::app::ease_out_cubic(s.anim.banner_t) : (s.status_banner.empty() ? 0.0f : 1.0f);
    if (!s.status_banner_shown.empty() && bt > 0.02f) {
        const float max_w = s.tab == Tab::Home ? 310.0f : (s.tab == Tab::Models ? 304.0f : 380.0f);
        const float measured = s.main_surf.measure_text(s.status_banner_shown, 12.0f, 600).width + 38.0f;
        const float toast_w = std::clamp(measured, 120.0f, max_w);
        const Rect toast = s.tab == Tab::Home
            ? Rect{108.0f, 12.0f, toast_w, 28.0f}
            : Rect{w - 18.0f - toast_w - (s.tab == Tab::Models ? 102.0f : 0.0f), 38.0f, toast_w, 30.0f};
        const size_t toast_start = cl.size();
        const Color tone = s.status_banner_error ? p.danger : p.accentPrimary;
        cl.shadow(toast, toast.h * 0.5f, 6.0f, p.shadow, 2.0f);
        cl.rect(toast, toast.h * 0.5f, p.cardFill, 1.1f, tone);
        cl.text({toast.x + 11.0f, toast.y, toast.w - 32.0f, toast.h}, s.status_banner_shown, 12.0f,
                s.status_banner_error ? p.danger : p.textPrimary, 600, 0, false, true);
        cl.text({toast.x + toast.w - 22.0f, toast.y, 18.0f, toast.h}, "×", 13.0f, tone, 700, 1);
        cl.transform_from(toast_start, 0.0f, (1.0f - bt) * -8.0f, bt);
        if (!s.status_banner.empty()) add_hit(s, toast, 906);
    }

    if (!s.pending_confirm_id.empty()) {
        s.hits.clear();
        cl.rect({0, 0, w, h}, 0, Color::rgba(0, 0, 0, 0.26f));
        const Rect cf{w * 0.5f - 185, h * 0.5f - 72, 370, 144};
        cl.rect(cf, 18, p.cardFill, 1, p.cardBorder);
        cl.text({cf.x + 16, cf.y + 10, 338, 28}, tr(s.lang, "允许此操作？", "Allow this action?"),
                17, p.textPrimary, 700);
        cl.text({cf.x + 16, cf.y + 42, 338, 52}, s.pending_confirm_text, 13, p.textPrimary, 500, 0, true);
        draw_pill(cl, s, p, {cf.x + 194, cf.y + 102, 70, 30}, tr(s.lang, "取消", "Deny"), false, 802);
        draw_pill(cl, s, p, {cf.x + 274, cf.y + 102, 80, 30}, tr(s.lang, "允许", "Allow"), true, 801);
    }
}

#include "wpin_popover.inc"

void build_pointer_overlay(AppState& s, CommandList& cl, float w, float h, bool clear_transparent = true) {
    (void)w; (void)h;
    if (clear_transparent) cl.clear(Color::rgba(0, 0, 0, 0));
    if (!s.show_pointer) return;
    const Color primary = Color::hex(0x36D7FF, 1.0f);
    const Color secondary = Color::hex(0x9D5CFF, 1.0f);
    if (s.show_trail && s.trail.size() >= 2) {
        std::vector<TrailSample> samples(s.trail.begin(), s.trail.end());
        cl.comet_trail(samples, Color::hex(0x36D7FF, 0.85f), Color::hex(0xA86BFF, 0.0f));
    }
    if (s.show_sparkles && !s.sparks.empty()) {
        cl.sparkles(s.sparks);
    }
    if (s.ptr_click && s.spark_level != SparkLevel::Off) {
        cl.click_spark(s.ptr_x, s.ptr_y, 0.14f, 3, s.spark_level, false);
    }
    cl.wingpin_pointer(s.ptr_x, s.ptr_y, 1.18f,
                       s.ptr_click ? PointerState::Clicking : PointerState::Working,
                       primary, secondary, s.ptr_pulse);
}

double startup_now_ms() {
    LARGE_INTEGER c{}, f{};
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&f);
    return f.QuadPart > 0 ? static_cast<double>(c.QuadPart) * 1000.0 / static_cast<double>(f.QuadPart) : 0.0;
}

void write_startup_profile(const AppState& s) {
    if (s.startup_profile_path.empty()) return;
    ecu::json::Value j = ecu::json::Value::object();
    j["dpi_com_ms"] = s.sp_dpi_com_ms;
    j["prefs_ms"] = s.sp_prefs_ms;
    j["create_window_ms"] = s.sp_wnd_ms;
    j["gfx_init_ms"] = s.sp_gfx_ms;
    j["first_show_ms"] = s.sp_show_ms;
    j["first_render_ms"] = s.sp_render_ms;
    j["first_update_ms"] = s.sp_update_ms;
    j["tray_ms"] = s.sp_tray_ms;
    j["deferred_ms"] = s.sp_deferred_ms;
    j["loaded_ms"] = s.sp_loaded_ms;
    j["gfx_backend"] = s.last_stats.backend_name();
    j["clients_count"] = static_cast<int64_t>(s.clients.size());
    j["windows_count"] = static_cast<int64_t>(s.windows.size());
    ecu::win::atomic_write(s.startup_profile_path, ecu::json::dump(j) + "\n");
}

#include "wpin_app_events.inc"

struct HotkeyProbe {
    const char* status;
    DWORD error;
};

HotkeyProbe probe_hotkey_conflict(HWND owner, const WNDCLASSW& window_class) {
    if (!owner) return {"unavailable", ERROR_INVALID_WINDOW_HANDLE};
    const HWND competing = CreateWindowExW(0, window_class.lpszClassName, nullptr, 0, 0, 0, 0, 0,
                                            HWND_MESSAGE, nullptr, window_class.hInstance, nullptr);
    if (!competing) return {"unavailable", GetLastError()};

    // Neither test window dispatches shortcuts. Probe a different physical
    // chord from all app defaults, without test key injection or polling.
    constexpr int first_id = 1650, second_id = 1651;
    constexpr UINT modifiers = kShortcutModifiers | MOD_NOREPEAT;
    SetLastError(ERROR_SUCCESS);
    if (!RegisterHotKey(owner, first_id, modifiers, VK_F24)) {
        const auto error = GetLastError();
        DestroyWindow(competing);
        return {"unavailable", error};
    }

    SetLastError(ERROR_SUCCESS);
    const BOOL duplicate = RegisterHotKey(competing, second_id, modifiers, VK_F24);
    const auto conflict_error = GetLastError();
    const BOOL released_duplicate = !duplicate || UnregisterHotKey(competing, second_id);
    const BOOL released = UnregisterHotKey(owner, first_id);
    const auto release_error = GetLastError();
    DestroyWindow(competing);
    if (!released || !released_duplicate)
        return {"failed", release_error ? release_error : ERROR_GEN_FAILURE};
    if (duplicate || conflict_error != ERROR_HOTKEY_ALREADY_REGISTERED)
        return {"failed", conflict_error};
    return {"passed", conflict_error};
}

int run_self_test(const std::wstring& out_dir_w) {
    fs::path out_dir(out_dir_w);
    std::error_code ec;
    fs::create_directories(out_dir, ec);

    // Create a hidden top-level host window so D3D11 swapchain initializes for real (HW or WARP).
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"WingpinSelfTestWnd";
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"Wingpin SelfTest", WS_POPUP, 0, 0, kWinW, kWinH,
                                nullptr, nullptr, wc.hInstance, nullptr);

    const auto hotkey_probe = probe_hotkey_conflict(hwnd, wc);
    AppState s;
    s.anim.enabled = false;
    s.main_hwnd = hwnd;
    s.shortcuts[static_cast<size_t>(Shortcut::Settings)].registered_id = kGlobalShortcutBase;
    s.shortcuts[static_cast<size_t>(Shortcut::Panel)].error = ERROR_HOTKEY_ALREADY_REGISTERED;
    s.shortcuts[static_cast<size_t>(Shortcut::Stop)].registered_id = kGlobalShortcutBase + 2;
    s.windows = {
        {101, 1234, "Notepad", "demo.txt - Notepad", "", 100, 100, 800, 600, false},
        {102, 5678, "Chrome", "Wingpin Documentation", "", 200, 150, 1280, 720, false},
        {103, 9012, "Explorer", "Documents", "", 300, 200, 960, 640, false},
    };
    s.selected_win = 0;
    s.clients = discover_clients("C:\\Wingpin\\ecu-mcp.exe");
    s.history = {"done\nVerify the selected window\nConfirmed the preview and its dimensions.",
                 "done\nRead the sample document", "failed\nOpen the test dialog"};
    const auto now = std::time(nullptr);
    s.history_times = {now, now - 24 * 60 * 60, now - 3 * 24 * 60 * 60};
    s.history_timings = {{now - 42, now, 42000, {}}, {}, {}};
    update_daily(s);
    const bool surf_ok = s.main_surf.init(hwnd, kWinW, kWinH, false, false, false);

    // Render 20 frames for timing benchmark
    std::vector<double> render_us, present_us, total_us, background_us, text_us, geometry_us, pointer_us;
    std::vector<double> wait_us, upload_us, present_call_us, panel_request_us;
    int wait_timeouts = 0;
    bool rendered = true;
    CommandList cl;
    for (int i = 0; i < 20; ++i) {
        s.theme = ThemeMode::Light;
        s.tab = Tab::Home;
        const auto request_start = std::chrono::steady_clock::now();
        build_main_ui(s, cl, kWinW, kWinH);
        FrameStats st{};
        rendered = s.main_surf.render(cl, &st) && rendered;
        const auto request_duration = std::chrono::steady_clock::now() - request_start;
        s.last_stats = st;
        if (i >= 2) {
            panel_request_us.push_back(std::chrono::duration<double, std::micro>(request_duration).count());
            render_us.push_back(st.render_us);
            present_us.push_back(st.present_us);
            total_us.push_back(st.frame_total_us);
            background_us.push_back(st.background_us);
            text_us.push_back(st.text_us);
            geometry_us.push_back(st.geometry_us);
            pointer_us.push_back(st.pointer_us);
            wait_us.push_back(st.wait_us);
            upload_us.push_back(st.upload_us);
            present_call_us.push_back(st.present_call_us);
            if (st.wait_timed_out) ++wait_timeouts;
        }
        cl.reset();
    }

    // Separate normal-path probe for repeated, unchanged panels.
    std::vector<double> repeated_panel_us;
    for (int i = 0; i < 20; ++i) {
        const auto request_start = std::chrono::steady_clock::now();
        build_main_ui(s, cl, kWinW, kWinH);
        FrameStats st{};
        rendered = s.main_surf.render_panel(std::move(cl), &st) && rendered;
        const auto request_duration = std::chrono::steady_clock::now() - request_start;
        if (st.reused)
            repeated_panel_us.push_back(std::chrono::duration<double, std::micro>(request_duration).count());
        cl.reset();
    }

    size_t screenshots = 0;
    auto dump_frame = [&](Surface& surface, const CommandList& list, const std::wstring& name) {
        std::vector<uint8_t> bgra;
        uint32_t w = 0, h = 0;
        if (surface.render(list) && surface.copy_last_frame_bgra(bgra, w, h) &&
            save_bgra_png(out_dir / name, bgra, w, h)) ++screenshots;
    };

    const std::array pages{
        std::pair{Tab::Home, L"home"}, std::pair{Tab::Clients, L"clients"},
        std::pair{Tab::Experience, L"experience"}, std::pair{Tab::Models, L"models"},
        std::pair{Tab::Permissions, L"permissions"}, std::pair{Tab::History, L"history"},
    };
    Surface panel;
    panel.init(nullptr, kPopoverW, kPopoverTall, false, false, true);
    for (auto mode : {ThemeMode::Light, ThemeMode::Dark}) {
        s.theme = mode;
        const std::wstring theme = mode == ThemeMode::Dark ? L"dark-" : L"light-";
        for (auto lang : {Lang::Zh, Lang::En}) {
            s.lang = lang;
            const std::wstring key = theme + (s.lang == Lang::Zh ? L"zh-" : L"en-");
            for (const auto& [page, name] : pages) {
                s.tab = page;
                CommandList view;
                build_main_ui(s, view, kWinW, kWinH);
                dump_frame(s.main_surf, view, L"ui-" + key + name + L".png");
            }
            s.tab = Tab::Permissions;
            s.display_scope = true;
            s.displays = {{nullptr, {0, 0, 1920, 1080}, L"Synthetic display", true}};
            s.selected_display = 0;
            CommandList display_view;
            build_main_ui(s, display_view, kWinW, kWinH);
            dump_frame(s.main_surf, display_view, L"ui-" + key + L"display-scope.png");
            s.display_scope = false;
            s.selected_display = -1;
            s.displays.clear();
            const bool zh = lang == Lang::Zh;
            s.current_task = zh ? "检查示例文档" : "Review the example document";
            s.latest_answer = zh ? "已核对窗口尺寸和可见控件。" : "Checked the window dimensions and visible controls.";
            for (bool expanded : {false, true}) {
                s.popover_details = expanded;
                const auto snap = s.session.snapshot(false);
                const int height = popover_height(s, snap);
                panel.resize(kPopoverW, height);
                CommandList view;
                build_popover(s, view, snap, static_cast<float>(height));
                dump_frame(panel, view, L"popover-" + key + (expanded ? L"expanded.png" : L"compact.png"));
            }
            for (auto [deck, name] : {std::pair{1, L"advanced"}, std::pair{2, L"recording"},
                                      std::pair{3, L"shortcuts"}}) {
                s.tab = Tab::Experience;
                s.experience_deck = deck;
                CommandList view;
                build_main_ui(s, view, kWinW, kWinH);
                dump_frame(s.main_surf, view, L"ui-" + key + name + L".png");
            }
            s.experience_deck = 0;
            s.pending_question_text = zh ? "需要打开示例文档的第二页吗？" : "Should I open page two of the example document?";
            panel.resize(kReplyW, kReplyH);
            CommandList view;
            build_reply(s, view);
            dump_frame(panel, view, L"reply-" + key.substr(0, key.size() - 1) + L".png");
        }
    }

    // Exercise display states without starting a session, opening audio, or contacting a provider.
    s.popover_details = true;
    s.live_mic_label = "Sample microphone";
    s.live_playback = true;
    s.theme = ThemeMode::Dark;
    s.dark_effective = true;
    s.lang = Lang::Zh;
    SessionSnapshot live;
    live.connected = live.live_allowed = live.live_active = true;
    live.target_app = "Notepad";
    live.live_transcript = "已根据共享窗口中的内容整理出两条要点。";
    const auto dump_realtime = [&](const SessionSnapshot& snap, const wchar_t* name) {
        const int height = popover_height(s, snap);
        panel.resize(kPopoverW, height);
        CommandList view;
        build_popover(s, view, snap, static_cast<float>(height));
        dump_frame(panel, view, name);
    };
    dump_realtime(live, L"popover-dark-zh-live-active.png");
    s.theme = ThemeMode::Light;
    s.dark_effective = false;
    s.lang = Lang::En;
    SessionSnapshot visual;
    visual.connected = visual.live_allowed = visual.visual_enabled = visual.visual_ready = true;
    visual.visual_verified_frames = 3;
    visual.target_app = "Notepad";
    dump_realtime(visual, L"popover-light-en-visual-ready.png");

    // Render standalone AzurePointer gallery + comet trail + all 8 macOS state droplets!
    Surface ov;
    ov.init(nullptr, 680, 320, false, false, true);
    CommandList pcl;
    pcl.gradient_rect({0, 0, 680, 320}, 0, Color::hex(0x0B1020), Color::hex(0x16203C));
    // Hero motion trail + active AzurePointer with click ring & sparkles
    s.show_pointer = true; s.show_trail = true; s.show_sparkles = true;
    s.ptr_x = 470; s.ptr_y = 82; s.ptr_click = true; s.ptr_pulse = 0.25f;
    s.trail.clear();
    for (int i = 0; i < 16; ++i) {
        const float t = i / 15.0f;
        s.trail.push_back({130.0f + t * 340.0f, 148.0f - std::sin(t * 2.4f) * 68.0f, 1.0f - t, 7.5f});
    }
    s.sparks = {
        {458, 56, 6, 0.9f, Color::hex(0x5AE6FE)},
        {516, 98, 5, 0.85f, Color::hex(0x9281FF)},
        {454, 128, 4, 0.75f, Color::hex(0x39ECCA)},
    };
    build_pointer_overlay(s, pcl, 680, 320, false);
    pcl.text({24, 18, 624, 26}, "Wingpin AzurePointer", 13.5f,
             Color::rgba(0.95f, 0.97f, 1.0f, 0.95f), 600, 0);
    // All 8 exact macOS state droplets
    struct StShow { PointerState st; const char* lbl; };
    const StShow states[] = {
        {PointerState::Idle, "常态 Idle"},
        {PointerState::Working, "执行 Working"},
        {PointerState::Thinking, "思考 Thinking"},
        {PointerState::Listening, "聆听 Listen"},
        {PointerState::Waiting, "等待 Waiting"},
        {PointerState::Paused, "暂停 Paused"},
        {PointerState::Done, "完成 Done"},
        {PointerState::Error, "错误 Error"},
    };
    for (int i = 0; i < 8; ++i) {
        const float sx = 34.0f + i * 79.0f;
        pcl.liquid_glass({sx - 10, 200, 72, 92}, 14.0f, Color::rgba(1, 1, 1, 0.08f),
                         Color::rgba(0.55f, 0.88f, 1.0f, 0.30f), Color::rgba(1, 1, 1, 0.08f));
        pcl.wingpin_pointer(sx + 6, 214, 1.25f, states[i].st, Color::hex(0x5AE6FE), Color::hex(0x2977F2), 0.15f);
        pcl.text({sx - 10, 264, 72, 22}, states[i].lbl, 9.5f, Color::rgba(0.84f, 0.90f, 1.0f, 0.92f), 500, 1);
    }
    dump_frame(ov, pcl, L"pointer-overlay.png");
    // Render dual macOS ClickSpark preview (Full vs Subtle) + AzureTrail for visual audit (outside the 55-frame count).
    {
        Surface fx;
        fx.init(nullptr, 640, 260, false, false, true);
        CommandList fcl;
        fcl.gradient_rect({0, 0, 640, 260}, 0, Color::hex(0x0B1020), Color::hex(0x16203C));
        fcl.click_spark(180, 140, 0.16f, 2, SparkLevel::Full, false);
        fcl.click_spark(460, 140, 0.10f, 5, SparkLevel::Subtle, false);
        fcl.text({20, 20, 300, 24}, "光环与碎光 (Full)", 13, Color::rgba(0.95f, 0.98f, 1.0f, 1.0f), 600, 1);
        fcl.text({320, 20, 300, 24}, "轻量 (Subtle)", 13, Color::rgba(0.95f, 0.98f, 1.0f, 1.0f), 600, 1);
        std::vector<uint8_t> bgra;
        uint32_t fw = 0, fh = 0;
        if (fx.render(fcl, nullptr) && fx.copy_last_frame_bgra(bgra, fw, fh)) {
            save_bgra_png(out_dir / L"click-effects-preview.png", bgra, fw, fh);
        }
    }
    const bool ok = surf_ok && rendered && screenshots == 55 &&
                    std::string_view(hotkey_probe.status) != "failed";

    if (hwnd) DestroyWindow(hwnd);

    ecu::json::Value rep = ecu::json::Value::object();
    rep["ok"] = ok;
    rep["screenshots"] = static_cast<int64_t>(screenshots);
    rep["hotkey_conflict_test"] = hotkey_probe.status;
    rep["hotkey_conflict_error"] = static_cast<int64_t>(hotkey_probe.error);
    rep["version"] = kWingpinVersion;
    rep["gfx_backend"] = s.last_stats.backend_name();
    rep["vsync_waitable"] = s.main_surf.supports_vsync_waitable();
    rep["wgc_available"] = SingleWindowCapturer::is_wgc_available();
    rep["per_app_audio_supported"] = WindowMovieRecorder::is_per_app_audio_supported();
    rep["clients_count"] = static_cast<int64_t>(s.clients.size());
    rep["render_p50_ms"] = pct(render_us, 50) / 1000.0;
    rep["render_p95_ms"] = pct(render_us, 95) / 1000.0;
    rep["present_p50_ms"] = pct(present_us, 50) / 1000.0;
    rep["present_p95_ms"] = pct(present_us, 95) / 1000.0;
    rep["present_call_p50_ms"] = pct(present_call_us, 50) / 1000.0;
    rep["present_call_p95_ms"] = pct(present_call_us, 95) / 1000.0;
    rep["frame_total_p50_ms"] = pct(total_us, 50) / 1000.0;
    rep["frame_total_p95_ms"] = pct(total_us, 95) / 1000.0;
    rep["panel_request_p50_ms"] = pct(panel_request_us, 50) / 1000.0;
    rep["panel_request_p95_ms"] = pct(panel_request_us, 95) / 1000.0;
    rep["background_p50_ms"] = pct(background_us, 50) / 1000.0;
    rep["geometry_p50_ms"] = pct(geometry_us, 50) / 1000.0;
    rep["text_p50_ms"] = pct(text_us, 50) / 1000.0;
    rep["pointer_p50_ms"] = pct(pointer_us, 50) / 1000.0;
    rep["wait_p50_ms"] = pct(wait_us, 50) / 1000.0;
    rep["wait_p95_ms"] = pct(wait_us, 95) / 1000.0;
    rep["wait_timeouts"] = wait_timeouts;
    rep["upload_p50_ms"] = pct(upload_us, 50) / 1000.0;
    rep["upload_p95_ms"] = pct(upload_us, 95) / 1000.0;
    rep["repeated_panel_reused"] = static_cast<int64_t>(repeated_panel_us.size());
    if (!repeated_panel_us.empty()) rep["repeated_panel_reuse_p95_ms"] = pct(repeated_panel_us, 95) / 1000.0;
    rep["samples"] = static_cast<int64_t>(total_us.size());
    const std::string out_json = ecu::json::dump(rep) + "\n";
    ecu::win::atomic_write(out_dir / L"result.json", out_json);
    printf("%s", out_json.c_str());
    return ok ? 0 : 1;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    const double t0 = startup_now_ms();
    SetProcessDpiAwareness(PROCESS_PER_MONITOR_DPI_AWARE);
    SetConsoleOutputCP(CP_UTF8);

    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const double t_dpi_com = startup_now_ms() - t0;
    std::filesystem::path startup_profile_path;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i + 1 < argc; ++i) {
        if (wcscmp(argv[i], L"--self-test") == 0) {
            const int rc = run_self_test(argv[i + 1]);
            LocalFree(argv);
            if (SUCCEEDED(com)) CoUninitialize();
            return rc;
        }
        if (wcscmp(argv[i], L"--startup-profile") == 0) {
            startup_profile_path = argv[i + 1];
        }
    }
    if (argv) LocalFree(argv);

    SetEnvironmentVariableW(L"EX_C_USE_USE_CREDENTIAL_MANAGER", L"1");
    AppState app;
    app.startup_profile_path = std::move(startup_profile_path);
    app.startup_t0_ms = t0;
    app.sp_dpi_com_ms = t_dpi_com;
    g_app = &app;
    load_preferences(app);
    app.sp_prefs_ms = startup_now_ms() - t0;

    WNDCLASSW wc{};
    wc.lpfnWndProc = main_wnd_proc;
    wc.hInstance = inst;
    wc.lpszClassName = L"WingpinDashboard";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_WINGPIN));
    RegisterClassW(&wc);

    app.main_hwnd = CreateWindowExW(WS_EX_APPWINDOW, wc.lpszClassName, L"Wingpin",
                                    WS_POPUP | WS_MINIMIZEBOX | WS_CLIPCHILDREN, 160, 80, kWinW, kWinH,
                                    nullptr, nullptr, inst, nullptr);
    if (!app.main_hwnd) {
        g_app = nullptr;
        if (SUCCEEDED(com)) CoUninitialize();
        return 1;
    }
    app.sp_wnd_ms = startup_now_ms() - t0;
    init_main_window(app);
    app.sp_gfx_ms = startup_now_ms() - t0;

    // Paint the first Dashboard frame into the DIB BEFORE ShowWindow so there is
    // zero blank white flash; defer tray RPC + shortcuts + child EDITs until after paint!
    render_main(app, true);
    app.sp_render_ms = startup_now_ms() - t0;
    ShowWindow(app.main_hwnd, SW_SHOW);
    app.sp_show_ms = startup_now_ms() - t0;
    UpdateWindow(app.main_hwnd);
    app.sp_update_ms = startup_now_ms() - t0;
    app.sp_tray_ms = app.sp_update_ms;
    write_startup_profile(app);

    SetTimer(app.main_hwnd, kAnimTimer, 16, nullptr);
    PostMessageW(app.main_hwnd, kStartupDeferred, 0, 0);
    app.startup_worker = std::thread([&app, mcp_exe = ecu::win::utf8((ecu::win::executable_dir() / L"ecu-mcp.exe").native())] {
        auto clients = discover_clients(mcp_exe);
        if (app.startup_stop.load()) return;
        auto windows = enumerate_windows();
        if (app.startup_stop.load()) return;
        {
            std::lock_guard lock(app.startup_mu);
            app.pending_clients = std::move(clients);
            app.pending_windows = std::move(windows);
        }
        PostMessageW(app.main_hwnd, kStartupLoaded, 0, 0);
    });

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (app.model_catalog.hwnd && IsDialogMessageW(app.model_catalog.hwnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    g_app = nullptr;
    if (SUCCEEDED(com)) CoUninitialize();
    return 0;
}
#endif
