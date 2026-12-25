#pragma once

#include "wpin_capture.hpp"

#include <cstdint>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>

namespace wpin::client {

struct NativeControl {
    int n = 0;               // 1-based index used by #N commands
    std::string id;          // AutomationId or synthetic key
    std::string role;        // Mapped to AX-compatible role ("AXButton", "AXTextField", "AXSecureTextField", ...)
    std::string title;       // Empty when password field
    std::string value;       // Always empty when password field
    std::string label;
    int x = 0, y = 0, w = 0, h = 0; // Window-local coordinates matching captured frame
    bool enabled = true;
    bool password = false;
    HWND control_hwnd = nullptr;
};

struct ControlSnapshot {
    std::string table_id;
    uint64_t hwnd = 0;
    bool has_password_field = false;
    bool inspection_ok = false;
    std::string error;
    std::vector<NativeControl> controls;
};

/// Inspects a single HWND using UIAutomation + Win32 child enumeration.
/// Detects password fields (`UIA_IsPasswordPropertyId` / `ES_PASSWORD`).
/// Never returns password text or secret values.
ControlSnapshot query_controls(HWND hwnd, int max_items = 200);

/// Returns password bounding rects in window-local pixels.
/// Returns false (fail-closed!) if inspection fails or window is invalid.
bool find_password_masks(HWND hwnd, std::vector<MaskRect>& out_rects, std::string& out_error);

/// Performs a background action on a previously queried `#N` control without stealing focus.
/// Fails cleanly if control is missing, disabled, password, or unsupported.
bool background_press_control(HWND root_hwnd, const NativeControl& ctrl, std::string& out_detail);
bool background_focus_control(HWND root_hwnd, const NativeControl& ctrl, std::string& out_detail);
bool background_type_control(HWND root_hwnd, const NativeControl& ctrl, const std::string& utf8, std::string& out_detail);

}  // namespace wpin::client

#endif
