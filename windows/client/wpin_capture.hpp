#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>

namespace wpin::client {

struct WindowInfo {
    uint64_t hwnd = 0;
    uint32_t pid = 0;
    std::string app_name;
    std::string title;
    std::string exe_path;
    int x = 0, y = 0, w = 0, h = 0;
    bool elevated = false; // True if target runs at higher integrity (UIPI blocks SendInput).
};

struct MaskRect {
    int x = 0, y = 0, w = 0, h = 0; // Window-local physical pixels.
};

struct DisplayWindowIdentity {
    HWND hwnd = nullptr;
    DWORD pid = 0;
    RECT bounds{};
};

struct CaptureTiming {
    double privacy_ms = 0.0;
    double capture_ms = 0.0;
    double jpeg_ms = 0.0;
    bool jpeg_reused = false;
};

struct CapturedFrame {
    uint32_t seq = 0;
    int width = 0;
    int height = 0;
    int win_x = 0, win_y = 0, win_w = 0, win_h = 0;
    double dpi_scale = 1.0;
    double captured_s = 0.0;
    bool changed = true;
    int changed_rect[4] = {0, 0, 0, 0};
    std::vector<MaskRect> password_masks; // Scaled frame coordinates, before any codec.
    std::vector<DisplayWindowIdentity> visible_windows; // Local input gate for display capture.
    bool password_masked = false;
    bool privacy_held = false;
    std::string hold_reason;
    std::string capture_backend; // "WGC" | "PrintWindow" | "BitBlt-HWND"
    std::vector<uint8_t> bgra;   // Top-down BGRA32 (when requested or previewed)
    std::vector<uint8_t> jpeg;   // WIC-encoded JPEG
    CaptureTiming timing;       // Local measurements only.
};

/// Enumerates visible, non-cloaked top-level user windows (excluding our own PID).
std::vector<WindowInfo> enumerate_windows();

/// Queries exact bounds, visibility, DPI scale, and integrity level of a single HWND.
bool inspect_window(HWND hwnd, WindowInfo& out);

/// Display-scope variant allowing desktop/taskbar/tool windows (Progman, WorkerW,
/// Shell_TrayWnd) while still rejecting invisible, minimized, cloaked, self-owned,
/// or invalid windows and reporting UIPI elevation accurately.
bool inspect_display_input_window(HWND hwnd, WindowInfo& out);

/// Computes a conservative bounding rect of pixel changes between two equal-size BGRA frames.
bool compute_changed_rect(const uint8_t* prev_bgra, const uint8_t* next_bgra, int w, int h, int out_rect[4]);

/// Single-window capturer honoring WGC on Win10 1903+/11 and PrintWindow(PW_RENDERFULLCONTENT)
/// on Win8.1 / Server 2012 R2. Never captures unrelated windows or the whole desktop.
class SingleWindowCapturer {
public:
    SingleWindowCapturer();
    ~SingleWindowCapturer();
    SingleWindowCapturer(const SingleWindowCapturer&) = delete;
    SingleWindowCapturer& operator=(const SingleWindowCapturer&) = delete;

    void set_target(HWND hwnd, bool low_latency_window = false);
    void release_capture_resources();
    void set_max_edge(int px);          // 0 = native, 1280 = 720p, 1920 = 1080p, 3840 = 4K
    void set_jpeg_quality(float q);     // 0.3 .. 0.95
    void set_mask_provider(std::function<bool(HWND, std::vector<MaskRect>&, std::string&)> fn);

    /// Captures one frame of the bound HWND. Applies privacy black masks; fails closed if mask check fails.
    bool capture_frame(CapturedFrame& out, bool encode_jpeg = true, bool keep_bgra = false);
    /// Writes a 32-bit frame sequence watermark strip into top row (matching macOS 32-bit WebRTC band).
    static void stamp_seq_watermark(std::vector<uint8_t>& bgra, int w, int h, uint32_t seq);
    static bool read_seq_watermark(const uint8_t* bgra, int w, int h, uint32_t& seq_out);

    static bool is_wgc_available();
    const char* active_backend() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

/// Fast WIC-based BGR/BGRA -> JPEG encoder with configurable quality.
std::vector<uint8_t> encode_bgra_jpeg(const uint8_t* bgra, int w, int h, float quality = 0.72f);

/// Crops a JPEG ROI in memory using WIC (mirrors macOS crop_jpeg_roi in ecu_hub.cpp).
bool crop_jpeg_roi_wic(const std::vector<uint8_t>& jpeg, const int rect[4], int full_w, int full_h,
                       std::vector<uint8_t>& out_jpeg, int out_rect[4], float quality = 0.70f);

}  // namespace wpin::client

#endif
