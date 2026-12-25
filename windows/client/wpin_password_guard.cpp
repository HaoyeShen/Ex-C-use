#include "wpin_password_guard.hpp"

#ifdef _WIN32

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <tuple>
#include <unordered_map>

namespace wpin::client::uia_guard {
namespace {

constexpr size_t kMaxChildren = 256;
constexpr size_t kBucketCount = 256;
constexpr UINT kEmTimeoutMs = 20;

std::atomic<uint64_t> g_stat_hit{0}, g_stat_miss_none{0}, g_stat_miss_epoch{0}, g_stat_miss_destroy{0},
    g_stat_miss_sig{0}, g_stat_miss_geom{0}, g_stat_inelig{0}, g_stat_rec_ok{0},
    g_stat_rec_desc{0}, g_stat_rec_mismatch{0}, g_stat_rec_race{0};
std::atomic<DWORD> g_last_bump_event{0};
std::atomic<LONG> g_last_bump_obj{0};

void hash_mix(uint64_t& h, uint64_t v) {
    h ^= v;
    h *= 1099511628211ULL;
}

size_t hwnd_bucket(HWND hwnd) {
    const uintptr_t v = reinterpret_cast<uintptr_t>(hwnd);
    return ((v >> 2) ^ (v >> 10)) & (kBucketCount - 1);
}

std::string ascii_lower(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

int standard_class_id(const wchar_t* cls) {
    if (!cls || !cls[0]) return 0;
    if (_wcsicmp(cls, L"Edit") == 0) return 1;
    if (_wcsicmp(cls, L"Button") == 0) return 2;
    if (_wcsicmp(cls, L"Static") == 0) return 3;
    if (_wcsicmp(cls, L"ComboBox") == 0) return 4;
    if (_wcsicmp(cls, L"ListBox") == 0) return 5;
    if (_wcsicmp(cls, L"ScrollBar") == 0) return 6;
    if (_wcsicmp(cls, L"SysHeader32") == 0) return 7;
    if (_wcsicmp(cls, L"msctls_progress32") == 0) return 8;
    if (_wcsicmp(cls, L"msctls_trackbar32") == 0) return 9;
    if (_wcsicmp(cls, L"msctls_statusbar32") == 0) return 10;
    if (_wcsicmp(cls, L"msctls_updown32") == 0) return 11;
    if (_wcsicmp(cls, L"SysTabControl32") == 0) return 12;
    return 0;
}

class WinEventMonitor {
public:
    static WinEventMonitor& instance() {
        static WinEventMonitor mon;
        return mon;
    }

    bool ensure_started() {
        if (ready_.load(std::memory_order_acquire)) return hook_ok_.load(std::memory_order_acquire);
        std::lock_guard lock(start_mu_);
        if (!started_) {
            started_ = true;
            worker_ = std::thread([this] { run(); });
        }
        // Wait briefly (up to 150 ms) on first start so Frame 1 already has a live hook.
        const ULONGLONG deadline = GetTickCount64() + 150;
        while (!ready_.load(std::memory_order_acquire) && GetTickCount64() < deadline) Sleep(1);
        return hook_ok_.load(std::memory_order_acquire);
    }

    bool active() const {
        return hook_ok_.load(std::memory_order_acquire);
    }

    uint64_t epoch(HWND hwnd) const {
        return buckets_[hwnd_bucket(hwnd)].load(std::memory_order_acquire);
    }

    uint64_t destroy_epoch() const {
        return destroy_epoch_.load(std::memory_order_acquire);
    }

    void bump_root(HWND root) {
        if (!root) {
            destroy_epoch_.fetch_add(1, std::memory_order_release);
            return;
        }
        buckets_[hwnd_bucket(root)].fetch_add(1, std::memory_order_release);
    }

    void bump_destroy() {
        destroy_epoch_.fetch_add(1, std::memory_order_release);
    }

private:
    WinEventMonitor() = default;
    ~WinEventMonitor() {
        if (thread_id_.load()) PostThreadMessageW(thread_id_.load(), WM_QUIT, 0, 0);
        if (worker_.joinable()) worker_.join();
    }

    static void CALLBACK proc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject, LONG, DWORD, DWORD) {
        auto& self = instance();
        if (!hwnd) {
            if (event == EVENT_OBJECT_DESTROY) self.bump_destroy();
            return;
        }
        if (event == EVENT_OBJECT_DESTROY) {
            g_last_bump_event.store(event, std::memory_order_relaxed);
            g_last_bump_obj.store(idObject, std::memory_order_relaxed);
            self.bump_destroy();
            return;
        }
        if (event == EVENT_OBJECT_CREATE || event == EVENT_OBJECT_SHOW ||
            event == EVENT_OBJECT_HIDE || event == EVENT_OBJECT_REORDER ||
            event == EVENT_OBJECT_LOCATIONCHANGE || event == EVENT_OBJECT_STATECHANGE ||
            event == EVENT_OBJECT_NAMECHANGE) {
            // Ignore benign focus/press state changes on standard Button/Static controls.
            if (event == EVENT_OBJECT_STATECHANGE && idObject == OBJID_CLIENT) {
                wchar_t cls[32]{};
                if (GetClassNameW(hwnd, cls, 32) > 0 &&
                    (_wcsicmp(cls, L"Button") == 0 || _wcsicmp(cls, L"Static") == 0)) {
                    return;
                }
            }
            HWND root = GetAncestor(hwnd, GA_ROOT);
            if (!root) {
                self.bump_destroy();
                return;
            }
            if (event == EVENT_OBJECT_NAMECHANGE && hwnd != root) return;
            // Ignore IME/popup windows owned by another top-level HWND; only the affected root bumps.
            g_last_bump_event.store(event, std::memory_order_relaxed);
            g_last_bump_obj.store(idObject, std::memory_order_relaxed);
            self.bump_root(root);
        }
    }

    void run() {
        thread_id_.store(GetCurrentThreadId(), std::memory_order_release);
        // Force creation of the thread message queue before installing hooks.
        MSG init{};
        PeekMessageW(&init, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
        HWINEVENTHOOK hook = SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_NAMECHANGE, nullptr, proc,
                                             0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        hook_ok_.store(hook != nullptr, std::memory_order_release);
        ready_.store(true, std::memory_order_release);
        if (!hook) return;
        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        hook_ok_.store(false, std::memory_order_release);
        UnhookWinEvent(hook);
    }

    std::mutex start_mu_;
    bool started_ = false;
    std::atomic<bool> ready_{false};
    std::atomic<bool> hook_ok_{false};
    std::atomic<DWORD> thread_id_{0};
    std::thread worker_;
    std::array<std::atomic<uint64_t>, kBucketCount> buckets_{};
    std::atomic<uint64_t> destroy_epoch_{0};
};

struct ChildEntry {
    HWND hwnd;
    int cls_id;
    LONG_PTR style;
    LONG_PTR exstyle;
    RECT rect;
    uint8_t pw;
};

struct EnumCtx {
    RECT wr{};
    std::vector<ChildEntry>* children = nullptr;
    std::vector<MaskRect>* masks = nullptr;
    bool eligible = true;
    bool failed = false;
};

BOOL CALLBACK enum_cb(HWND child, LPARAM lp) {
    auto* ctx = reinterpret_cast<EnumCtx*>(lp);
    if (!IsWindowVisible(child)) return TRUE;
    if (ctx->children->size() >= kMaxChildren) {
        ctx->eligible = false;
        return FALSE;
    }
    RECT cr{};
    if (!GetWindowRect(child, &cr)) {
        ctx->failed = true;
        ctx->eligible = false;
        return FALSE;
    }
    wchar_t cls[64]{};
    const int cn = GetClassNameW(child, cls, static_cast<int>(std::size(cls)));
    const int cls_id = cn > 0 ? standard_class_id(cls) : 0;
    if (cls_id == 0) {
        ctx->eligible = false;
        return FALSE;
    }
    const LONG_PTR st = GetWindowLongPtrW(child, GWL_STYLE);
    const LONG_PTR ex = GetWindowLongPtrW(child, GWL_EXSTYLE);
    uint8_t pw = 0;
    if (cls_id == 1) {  // Edit
        if ((st & ES_PASSWORD) != 0) pw = 1;
        DWORD_PTR pw_char = 0;
        if (!SendMessageTimeoutW(child, EM_GETPASSWORDCHAR, 0, 0, SMTO_ABORTIFHUNG, kEmTimeoutMs, &pw_char)) {
            ctx->failed = true;
            ctx->eligible = false;
            return FALSE;
        }
        if (pw_char != 0) pw = 1;
        if (pw) {
            ctx->masks->push_back({cr.left - ctx->wr.left, cr.top - ctx->wr.top, cr.right - cr.left, cr.bottom - cr.top});
        }
    }
    ctx->children->push_back({child, cls_id, st, ex, cr, pw});
    return TRUE;
}

bool masks_equal(std::vector<MaskRect> a, std::vector<MaskRect> b) {
    if (a.size() != b.size()) return false;
    const auto key = [](const MaskRect& r) { return std::tie(r.x, r.y, r.w, r.h); };
    const auto cmp = [&](const MaskRect& x, const MaskRect& y) { return key(x) < key(y); };
    std::sort(a.begin(), a.end(), cmp);
    std::sort(b.begin(), b.end(), cmp);
    return std::equal(a.begin(), a.end(), b.begin(), [&](const MaskRect& x, const MaskRect& y) {
        return key(x) == key(y);
    });
}

struct CachedBaseline {
    DWORD pid = 0;
    RECT wr{};
    LONG_PTR style = 0;
    LONG_PTR exstyle = 0;
    uint64_t child_sig = 0;
    size_t child_count = 0;
    uint64_t mutation_epoch = 0;
    uint64_t destroy_epoch = 0;
    bool root_password = false;
    bool nonclient_proxy = false;
};

std::mutex g_cache_mu;
std::unordered_map<HWND, CachedBaseline> g_cache;

bool scan_window(HWND hwnd, WindowScanState& out) {
    out = {};
    out.hwnd = hwnd;
    if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd) || IsIconic(hwnd)) return false;
    DWORD pid = 0;
    if (!GetWindowThreadProcessId(hwnd, &pid) || !pid || pid == GetCurrentProcessId()) return false;
    RECT wr{};
    if (!GetWindowRect(hwnd, &wr)) return false;
    out.pid = pid;
    out.wr = wr;
    out.style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    out.exstyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);

    auto& mon = WinEventMonitor::instance();
    if (!mon.ensure_started()) return false;
    out.destroy_epoch = mon.destroy_epoch();
    out.mutation_epoch = mon.epoch(hwnd);

    std::vector<ChildEntry> children;
    children.reserve(32);
    EnumCtx ctx{wr, &children, &out.win32_masks, true, false};
    EnumChildWindows(hwnd, enum_cb, reinterpret_cast<LPARAM>(&ctx));
    out.scan_ok = !ctx.failed;
    if (ctx.failed || !ctx.eligible) {
        out.eligible = false;
        return false;
    }
    std::sort(children.begin(), children.end(), [](const ChildEntry& a, const ChildEntry& b) {
        return reinterpret_cast<uintptr_t>(a.hwnd) < reinterpret_cast<uintptr_t>(b.hwnd);
    });
    uint64_t sig = 1469598103934665603ULL;
    for (const auto& c : children) {
        hash_mix(sig, reinterpret_cast<uintptr_t>(c.hwnd));
        hash_mix(sig, static_cast<uint64_t>(c.cls_id));
        hash_mix(sig, static_cast<uint64_t>(c.style));
        hash_mix(sig, static_cast<uint64_t>(c.exstyle));
        hash_mix(sig, static_cast<uint64_t>(c.rect.left - wr.left) ^ (static_cast<uint64_t>(c.rect.top - wr.top) << 32));
        hash_mix(sig, static_cast<uint64_t>(c.rect.right - c.rect.left) ^ (static_cast<uint64_t>(c.rect.bottom - c.rect.top) << 32));
        hash_mix(sig, c.pw);
    }
    out.child_count = children.size();
    out.child_sig = sig;
    out.eligible = true;
    return true;
}

}  // namespace

bool is_builtin_uia_provider_desc(const std::string& desc) {
    if (desc.empty() || desc.size() > 4096) return false;
    const std::string lower = ascii_lower(desc);
    if (lower.find("unmanaged:uiautomationcore.dll") == std::string::npos) return false;
    static constexpr const char* kForbidden[] = {
        "(managed:", " managed:", "chrome", "chromium", "edge", "mozilla", "gecko", "electron",
        "webview", "directui", "wpf", "winforms", "avalonia", "qt", "java", "scintilla", "richedit",
    };
    for (const char* token : kForbidden) {
        if (lower.find(token) != std::string::npos) return false;
    }
    // Every parenthesized provider tag containing ':' must strictly be unmanaged:uiautomationcore.dll.
    size_t pos = 0;
    while ((pos = lower.find('(', pos)) != std::string::npos) {
        const size_t end = lower.find(')', pos + 1);
        if (end == std::string::npos) return false;
        const std::string inside = lower.substr(pos + 1, end - pos - 1);
        if (inside.find(':') != std::string::npos && inside != "unmanaged:uiautomationcore.dll") return false;
        pos = end + 1;
    }
    return true;
}

bool try_fast_password_masks(HWND hwnd, WindowScanState& state, std::vector<MaskRect>& out_rects) {
    out_rects.clear();
    if (!scan_window(hwnd, state)) {
        g_stat_inelig.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    std::lock_guard lock(g_cache_mu);
    const auto it = g_cache.find(hwnd);
    if (it == g_cache.end()) {
        g_stat_miss_none.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    const auto& b = it->second;
    if (b.pid != state.pid || b.style != state.style || b.exstyle != state.exstyle || !EqualRect(&b.wr, &state.wr)) {
        g_stat_miss_geom.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    if (b.child_count != state.child_count || b.child_sig != state.child_sig) {
        g_stat_miss_sig.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    if (b.destroy_epoch != state.destroy_epoch) {
        g_stat_miss_destroy.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    if (b.mutation_epoch != state.mutation_epoch) {
        g_stat_miss_epoch.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    auto& mon = WinEventMonitor::instance();
    if (!mon.active() || mon.epoch(hwnd) != state.mutation_epoch || mon.destroy_epoch() != state.destroy_epoch) {
        g_stat_miss_epoch.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    g_stat_hit.fetch_add(1, std::memory_order_relaxed);
    state.root_password = b.root_password;
    out_rects = state.win32_masks;
    if (b.root_password) out_rects.push_back({0, 0, state.wr.right - state.wr.left, state.wr.bottom - state.wr.top});
    return true;
}

bool is_verified_pure_win32_window(HWND hwnd) {
    if (!WinEventMonitor::instance().active()) return false;
    std::lock_guard lock(g_cache_mu);
    const auto it = g_cache.find(hwnd);
    return it != g_cache.end() && it->second.nonclient_proxy;
}

void record_verified_scan(const WindowScanState& before_state, const std::string& provider_desc,
                          bool root_password, const std::vector<MaskRect>& uia_masks) {
    if (!before_state.eligible || !before_state.scan_ok) {
        invalidate_window(before_state.hwnd);
        return;
    }
    if (!is_builtin_uia_provider_desc(provider_desc)) {
        g_stat_rec_desc.fetch_add(1, std::memory_order_relaxed);
        invalidate_window(before_state.hwnd);
        return;
    }
    auto& mon = WinEventMonitor::instance();
    if (!mon.active() || mon.epoch(before_state.hwnd) != before_state.mutation_epoch ||
        mon.destroy_epoch() != before_state.destroy_epoch) {
        g_stat_rec_race.fetch_add(1, std::memory_order_relaxed);
        invalidate_window(before_state.hwnd);
        return;
    }
    // Confirm the synchronous Win32 mask list matches the completed UIA mask list identically.
    std::vector<MaskRect> expected = before_state.win32_masks;
    if (root_password) {
        expected.push_back({0, 0, before_state.wr.right - before_state.wr.left,
                            before_state.wr.bottom - before_state.wr.top});
    }
    if (!masks_equal(expected, uia_masks)) {
        g_stat_rec_mismatch.fetch_add(1, std::memory_order_relaxed);
        invalidate_window(before_state.hwnd);
        return;
    }
    g_stat_rec_ok.fetch_add(1, std::memory_order_relaxed);
    const std::string lower = ascii_lower(provider_desc);
    const bool nc_proxy = lower.find("non-client proxy") != std::string::npos;

    std::lock_guard lock(g_cache_mu);
    if (g_cache.size() > 512) g_cache.clear();
    g_cache[before_state.hwnd] = CachedBaseline{
        before_state.pid, before_state.wr, before_state.style, before_state.exstyle,
        before_state.child_sig, before_state.child_count, before_state.mutation_epoch,
        before_state.destroy_epoch, root_password, nc_proxy,
    };
}

std::string debug_stats_json() {
    char buf[384];
    std::snprintf(buf, sizeof(buf),
                  "{\"hit\":%llu,\"miss_none\":%llu,\"miss_epoch\":%llu,\"miss_destroy\":%llu,"
                  "\"miss_sig\":%llu,\"miss_geom\":%llu,\"inelig\":%llu,\"rec_ok\":%llu,"
                  "\"rec_desc\":%llu,\"rec_mismatch\":%llu,\"rec_race\":%llu,\"last_ev\":\"0x%lx\",\"last_obj\":%ld}",
                  (unsigned long long)g_stat_hit.load(), (unsigned long long)g_stat_miss_none.load(),
                  (unsigned long long)g_stat_miss_epoch.load(), (unsigned long long)g_stat_miss_destroy.load(),
                  (unsigned long long)g_stat_miss_sig.load(), (unsigned long long)g_stat_miss_geom.load(),
                  (unsigned long long)g_stat_inelig.load(), (unsigned long long)g_stat_rec_ok.load(),
                  (unsigned long long)g_stat_rec_desc.load(), (unsigned long long)g_stat_rec_mismatch.load(),
                  (unsigned long long)g_stat_rec_race.load(),
                  (unsigned long)g_last_bump_event.load(), g_last_bump_obj.load());
    return buf;
}

void invalidate_window(HWND hwnd) {
    std::lock_guard lock(g_cache_mu);
    g_cache.erase(hwnd);
}

uint64_t current_mutation_epoch(HWND hwnd) {
    return WinEventMonitor::instance().epoch(hwnd);
}

}  // namespace wpin::client::uia_guard

#endif
