#pragma once

#include "wpin_capture.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#ifdef _WIN32
#include <windows.h>

namespace wpin::client {

enum class MovieEventKind { Running, PrivacyHold, Saved, Failed };

struct MovieEvent {
    MovieEventKind kind = MovieEventKind::Running;
    std::string path;
    std::string error;
    bool has_audio = false;
    bool interrupted = false;
    uint64_t frames_written = 0;
    double duration_s = 0.0;
};

/// Single-window H.264 MP4 recorder using Windows Media Foundation (`IMFSinkWriter`).
/// Audio policy matches macOS Wingpin strictly:
/// - Optional WASAPI loopback requires explicit authorization of the target process tree.
/// - On older OSes (e.g. Server 2012 R2) or when no audio device exists, NEVER captures
///   mixed system audio — records video-only MP4 and explicitly reports `has_audio=false`.
class WindowMovieRecorder {
public:
    WindowMovieRecorder();
    ~WindowMovieRecorder();
    WindowMovieRecorder(const WindowMovieRecorder&) = delete;
    WindowMovieRecorder& operator=(const WindowMovieRecorder&) = delete;

    static bool is_per_app_audio_supported();

    bool start(HWND target, const std::string& output_dir_utf8, bool include_pointer,
               std::function<bool(HWND, std::vector<MaskRect>&, std::string&)> mask_provider,
               std::function<void(const MovieEvent&)> on_event, bool include_app_audio = false);
    void stop();
    bool is_recording() const { return recording_.load(); }
    void update_pointer(float screen_x, float screen_y, bool clicking);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::atomic_bool recording_{false};
};

}  // namespace wpin::client

#endif
