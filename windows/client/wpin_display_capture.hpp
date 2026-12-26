#pragma once

#include "wpin_capture.hpp"

#include <vector>

#ifdef _WIN32
namespace wpin::client {

class SingleDisplayCapturer {
public:
    SingleDisplayCapturer();
    ~SingleDisplayCapturer();
    SingleDisplayCapturer(const SingleDisplayCapturer&) = delete;
    SingleDisplayCapturer& operator=(const SingleDisplayCapturer&) = delete;

    bool set_target(HMONITOR monitor);
    void set_max_edge(int pixels);
    void set_jpeg_quality(float quality);
    void set_decorative_pointer_overlay(HWND hwnd);
    void set_decorative_overlays(const std::vector<HWND>& hwnds);
    bool capture_frame(CapturedFrame& out, bool encode_jpeg = true, bool keep_bgra = false);
    void release_capture_resources();
    bool target_bounds(RECT& out) const;
    bool authorized_desktop_is_active() const;
    const char* authorized_desktop_failure() const;

private:
    const char* target_failure(RECT& out) const;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace wpin::client
#endif
