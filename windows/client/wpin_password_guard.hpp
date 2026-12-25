#pragma once

#include "wpin_uia.hpp"

#ifdef _WIN32
#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace wpin::client::uia_guard {

struct WindowScanState {
    HWND hwnd = nullptr;
    DWORD pid = 0;
    RECT wr{};
    LONG_PTR style = 0;
    LONG_PTR exstyle = 0;
    uint64_t child_sig = 0;
    uint64_t mutation_epoch = 0;
    uint64_t destroy_epoch = 0;
    size_t child_count = 0;
    bool eligible = false;
    bool scan_ok = false;
    bool root_password = false;
    std::vector<MaskRect> win32_masks;
};

/// Validates that a UIA CachedProviderDescription contains only Microsoft's
/// unmanaged uiautomationcore.dll built-in proxies (no browser/WPF/custom provider).
bool is_builtin_uia_provider_desc(const std::string& desc);

/// Fast synchronous child scan + ES_PASSWORD + EM_GETPASSWORDCHAR check (~0.10 ms).
/// Populates `state` and returns true if `hwnd` has an up-to-date, event-verified
/// baseline matching `state` so the redundant cross-process UIA descendant walk
/// can be skipped safely.
bool try_fast_password_masks(HWND hwnd, WindowScanState& state, std::vector<MaskRect>& out_rects);

/// Checks if a previously verified pure-Win32 window still has a live WinEventHook
/// and verified built-in Non-Client Proxy (used by ordinary-mode chrome caching).
bool is_verified_pure_win32_window(HWND hwnd);

/// Records the result of a completed full UIA `find_password_masks` scan.
/// Only caches a fast-path baseline when provider_desc is built-in unmanaged UIA,
/// all visible children are strict standard Win32 controls, the WinEventHook is
/// active with no intervening mutation, and UIA masks match Win32 masks identically.
void record_verified_scan(const WindowScanState& before_state, const std::string& provider_desc,
                          bool root_password, const std::vector<MaskRect>& uia_masks);

/// Invalidates any cached baseline for `hwnd` (e.g. when a capture target changes).
void invalidate_window(HWND hwnd);

/// Exposes current WinEventHook mutation epoch for `hwnd` (for diagnostics/tests).
uint64_t current_mutation_epoch(HWND hwnd);
std::string debug_stats_json();

}  // namespace wpin::client::uia_guard
#endif
