#pragma once

#ifdef _WIN32

#include <windows.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace wpin::client {

// Optional Windows Graphics Capture source for one already authorized HWND.
// Calls are serialized by its owner. This class has no desktop source and
// returns only a fresh local staging buffer for the caller's privacy masks.
class WgcWindowCapture {
public:
    WgcWindowCapture();
    ~WgcWindowCapture();
    WgcWindowCapture(const WgcWindowCapture&) = delete;
    WgcWindowCapture& operator=(const WgcWindowCapture&) = delete;

    // Checks WinRT factories and IsSupported. Only read() can confirm a frame
    // was obtained from a particular HWND on the current display stack.
    static bool is_supported();

    // The geometry is the physical GetWindowRect used by the mask provider.
    // The visible DWM bounds must fit inside it and match WGC ContentSize.
    // Pixels outside the visible bounds are opaque black, preserving the
    // existing window-relative mask coordinates.
    // captured_s is the compositor frame time in the capture pipeline's steady-clock timebase.
    bool read(HWND target, const RECT& window_rect, std::vector<uint8_t>& bgra, double& captured_s);
    void reset();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace wpin::client

#endif
