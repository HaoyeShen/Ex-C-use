#include "wpin_movie.hpp"
#include "wpin_process_audio.hpp"
#include "../gfx/wpin_pointer_art.hpp"

#ifdef _WIN32

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <filesystem>
#include <mutex>
#include <thread>
#include <tuple>

using Microsoft::WRL::ComPtr;

namespace wpin::client {
namespace {

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

using Clock = std::chrono::steady_clock;

struct MoviePointerSample {
    gfx::Point position;
    bool clicking;
    Clock::time_point time;
};

class MoviePointer {
public:
    void clear() {
        art_.clear();
        art_.set_state(gfx::PointerState::Working);
        last_update_ = {};
        dirty_ = true;
    }

    void draw(std::vector<uint8_t>& image, int movie_w, int movie_h, const CapturedFrame& frame,
              const std::deque<MoviePointerSample>& samples, Clock::time_point now) {
        const auto geometry = std::tuple{frame.win_x, frame.win_y, frame.win_w, frame.win_h,
                                         frame.width, frame.height};
        if (geometry != geometry_) {
            clear();
            geometry_ = geometry;
        }
        if (frame.win_w <= 0 || frame.win_h <= 0 ||
            (frame.password_masked && frame.password_masks.empty())) {
            clear();
            return;
        }

        const int clip_w = std::min(movie_w, frame.width), clip_h = std::min(movie_h, frame.height);
        for (const auto& sample : samples) {
            advance(sample.time);
            constexpr auto max_age = std::chrono::milliseconds(450);
            if (now - sample.time > max_age) continue;
            const gfx::Point pt{
                (sample.position.x - frame.win_x) * frame.width / frame.win_w,
                (sample.position.y - frame.win_y) * frame.height / frame.win_h,
            };
            if (pt.x < 0 || pt.y < 0 || pt.x >= clip_w || pt.y >= clip_h || masked(frame, pt)) {
                clear();
                continue;
            }
            art_.push(pt, sample.clicking, true, true);
            dirty_ = true;
        }
        advance(now);
        if (!art_.active()) return;
        const auto tip = art_.tip();
        if (masked(frame, tip)) {
            clear();
            return;
        }

        constexpr int w = gfx::PointerArt::viewport_width, h = gfx::PointerArt::viewport_height;
        constexpr float anchor = gfx::PointerArt::viewport_anchor;
        const int origin_x = static_cast<int>(tip.x - w * anchor);
        const int origin_y = static_cast<int>(tip.y - h * anchor);
        if (dirty_ && !render_tile(origin_x, origin_y)) return;
        const int x0 = std::max(0, origin_x), y0 = std::max(0, origin_y);
        const int x1 = std::min(clip_w, origin_x + w), y1 = std::min(clip_h, origin_y + h);
        const size_t movie_stride = static_cast<size_t>(movie_w) * 4;
        for (int row = y0; row < y1; ++row) {
            auto* dst = image.data() + static_cast<size_t>(row) * movie_stride + x0 * 4;
            const auto* src = pixels_.data() + (static_cast<size_t>(row - origin_y) * w + x0 - origin_x) * 4;
            for (int col = x0; col < x1; ++col, dst += 4, src += 4) {
                if (src[3] == 0) continue;
                const unsigned inverse = 255 - src[3];
                for (int channel = 0; channel < 3; ++channel)
                    dst[channel] = static_cast<uint8_t>(src[channel] + (dst[channel] * inverse + 127) / 255);
            }
        }

        // Restore the exact protected source pixels after the decoration pass. This also preserves
        // the capture mask's edge coverage when the source was downscaled.
        const size_t source_stride = static_cast<size_t>(frame.width) * 4;
        for (const auto& mask : frame.password_masks) {
            const int left = std::max(x0, mask.x), right = std::min(x1, mask.x + mask.w);
            const int top = std::max(y0, mask.y), bottom = std::min(y1, mask.y + mask.h);
            if (left >= right || top >= bottom) continue;
            for (int row = top; row < bottom; ++row) {
                std::memcpy(image.data() + static_cast<size_t>(row) * movie_stride + left * 4,
                            frame.bgra.data() + static_cast<size_t>(row) * source_stride + left * 4,
                            static_cast<size_t>(right - left) * 4);
            }
        }
    }

private:
    void advance(Clock::time_point now) {
        if (last_update_ != Clock::time_point{} && now > last_update_) {
            dirty_ = dirty_ || art_.animated();
            art_.advance(std::chrono::duration<float>(now - last_update_).count());
        }
        if (now > last_update_) last_update_ = now;
    }

    static bool masked(const CapturedFrame& frame, gfx::Point pt) {
        return std::any_of(frame.password_masks.begin(), frame.password_masks.end(), [&](const MaskRect& mask) {
            return pt.x >= mask.x && pt.y >= mask.y && pt.x < mask.x + mask.w && pt.y < mask.y + mask.h;
        });
    }

    bool render_tile(int x, int y) {
        constexpr uint32_t width = gfx::PointerArt::viewport_width, height = gfx::PointerArt::viewport_height;
        if (!surface_) {
            auto surface = std::make_unique<gfx::Surface>();
            if (!surface->init(nullptr, width, height, false, false, true)) return false;
            surface_ = std::move(surface);
        }
        commands_.reset();
        commands_.clear(gfx::Color::rgba(0, 0, 0, 0));
        art_.append(commands_, {static_cast<float>(x), static_cast<float>(y)}, true, true);
        uint32_t w = 0, h = 0;
        if (!surface_->render(commands_) || !surface_->copy_last_frame_bgra(pixels_, w, h) || w != width || h != height)
            return false;
        dirty_ = false;
        return true;
    }

    gfx::PointerArt art_;
    std::unique_ptr<gfx::Surface> surface_;
    gfx::CommandList commands_;
    std::vector<uint8_t> pixels_;
    std::tuple<int, int, int, int, int, int> geometry_{};
    Clock::time_point last_update_{};
    bool dirty_ = true;
};

void flip_vertical_bgra(const uint8_t* src, uint8_t* dst, int w, int h) {
    const size_t stride = static_cast<size_t>(w) * 4;
    for (int y = 0; y < h; ++y) {
        std::memcpy(dst + static_cast<size_t>(y) * stride, src + static_cast<size_t>(h - 1 - y) * stride, stride);
    }
}

}  // namespace

bool WindowMovieRecorder::is_per_app_audio_supported() {
    return ProcessAudioCapture::platform_supported();
}

struct WindowMovieRecorder::Impl {
    std::atomic_bool stop_flag{false};
    std::thread worker;
    std::mutex ptr_mu;
    std::deque<MoviePointerSample> pointer_samples;
    bool pointer_enabled = false;
    bool pointer_held = false;
};

WindowMovieRecorder::WindowMovieRecorder() : impl_(std::make_unique<Impl>()) {}
WindowMovieRecorder::~WindowMovieRecorder() { stop(); }

void WindowMovieRecorder::update_pointer(float screen_x, float screen_y, bool clicking) {
    if (!recording_.load() || impl_->stop_flag.load() || !std::isfinite(screen_x) || !std::isfinite(screen_y)) return;
    std::lock_guard lock(impl_->ptr_mu);
    if (!impl_->pointer_enabled || impl_->pointer_held) return;
    constexpr size_t max_pending_samples = 64;
    if (impl_->pointer_samples.size() >= max_pending_samples) impl_->pointer_samples.pop_front();
    impl_->pointer_samples.push_back({{screen_x, screen_y}, clicking, Clock::now()});
}

bool WindowMovieRecorder::start(HWND target, const std::string& output_dir_utf8, bool include_pointer,
                                std::function<bool(HWND, std::vector<MaskRect>&, std::string&)> mask_provider,
                                std::function<void(const MovieEvent&)> on_event, bool include_app_audio) {
    stop();
    DWORD pid = 0;
    if (!target || !GetWindowThreadProcessId(target, &pid) || !pid) {
        if (on_event) on_event({MovieEventKind::Failed, "", "target_window_closed", false, false, 0, 0.0});
        return false;
    }

    std::error_code ec;
    std::filesystem::path dir(utf8_to_wide(output_dir_utf8));
    std::filesystem::create_directories(dir, ec);
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t fname[96]{};
    swprintf(fname, std::size(fname), L"Wingpin-%04u%02u%02u-%02u%02u%02u-%03u-%lu.mp4",
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, GetCurrentProcessId());
    const std::filesystem::path full_path = dir / fname;

    {
        std::lock_guard lock(impl_->ptr_mu);
        impl_->pointer_samples.clear();
        impl_->pointer_enabled = include_pointer;
        impl_->pointer_held = false;
    }
    impl_->stop_flag.store(false);
    recording_.store(true);

    impl_->worker = std::thread([this, target, pid, full_path, include_pointer, include_app_audio, mask_provider, on_event] {
        const auto target_current = [target, pid] {
            DWORD current_pid = 0;
            return GetWindowThreadProcessId(target, &current_pid) && current_pid == pid;
        };
        if (!target_current()) {
            recording_.store(false);
            if (on_event) on_event({MovieEventKind::Failed, "", "target_window_closed", false, false, 0, 0.0});
            return;
        }
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const bool mf_ok = SUCCEEDED(MFStartup(MF_VERSION));
        if (!mf_ok) {
            recording_.store(false);
            if (on_event) on_event({MovieEventKind::Failed, "", "mf_startup_failed", false, false, 0, 0.0});
            CoUninitialize();
            return;
        }

        SingleWindowCapturer cap;
        cap.set_target(target);
        cap.set_max_edge(3840);
        cap.set_mask_provider(mask_provider);

        CapturedFrame first;
        if (!target_current() || !cap.capture_frame(first, false, true) ||
            !target_current() || first.width < 16 || first.height < 16) {
            MFShutdown();
            recording_.store(false);
            if (on_event) {
                on_event({MovieEventKind::Failed, "", first.hold_reason.empty() ? "no_frames" : first.hold_reason,
                          false, false, 0, 0.0});
            }
            cap.release_capture_resources();
            CoUninitialize();
            return;
        }

        const UINT32 vw = static_cast<UINT32>(first.width & ~1);
        const UINT32 vh = static_cast<UINT32>(first.height & ~1);
        constexpr UINT32 kFps = 30;
        constexpr LONGLONG kFrameDur = 10'000'000LL / kFps;

        ComPtr<IMFAttributes> attrs;
        MFCreateAttributes(attrs.GetAddressOf(), 2);
        if (attrs) {
            attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
            attrs->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, FALSE);
        }

        ProcessAudioCapture audio;
        bool audio_on = false;
        if (include_app_audio && audio.start(target, pid, ProcessAudioScope::AuthorizedProcessTree)) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2200);
            while (!impl_->stop_flag.load() && audio.status().state == ProcessAudioState::Starting &&
                   std::chrono::steady_clock::now() < deadline) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            audio_on = !impl_->stop_flag.load() && audio.status().state == ProcessAudioState::Capturing;
            if (!audio_on) audio.stop();
        }

        ComPtr<IMFSinkWriter> writer;
        DWORD video_stream = 0, audio_stream = 0;
        const auto init_writer = [&](bool with_audio) {
            auto hr = MFCreateSinkWriterFromURL(full_path.c_str(), nullptr, attrs.Get(), writer.ReleaseAndGetAddressOf());
            if (FAILED(hr)) return hr;
            ComPtr<IMFMediaType> video_out, video_in;
            if (FAILED(hr = MFCreateMediaType(video_out.GetAddressOf())) ||
                FAILED(hr = MFCreateMediaType(video_in.GetAddressOf()))) return hr;
            for (auto* type : {video_out.Get(), video_in.Get()}) {
                type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
                type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
                MFSetAttributeSize(type, MF_MT_FRAME_SIZE, vw, vh);
                MFSetAttributeRatio(type, MF_MT_FRAME_RATE, kFps, 1);
                MFSetAttributeRatio(type, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
            }
            video_out->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
            video_out->SetUINT32(MF_MT_AVG_BITRATE, std::min<UINT32>(12'000'000, vw * vh * 4));
            video_in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
            if (FAILED(hr = writer->AddStream(video_out.Get(), &video_stream)) ||
                FAILED(hr = writer->SetInputMediaType(video_stream, video_in.Get(), nullptr))) return hr;
            if (with_audio) {
                ComPtr<IMFMediaType> aac, pcm;
                if (FAILED(hr = MFCreateMediaType(aac.GetAddressOf())) ||
                    FAILED(hr = MFCreateMediaType(pcm.GetAddressOf()))) return hr;
                for (auto* type : {aac.Get(), pcm.Get()}) {
                    type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
                    type->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, ProcessAudioFormat::channels);
                    type->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, ProcessAudioFormat::sample_rate);
                    type->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, ProcessAudioFormat::bits_per_sample);
                }
                aac->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
                aac->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 16000);
                aac->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);
                pcm->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
                pcm->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, ProcessAudioFormat::block_align);
                pcm->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, ProcessAudioFormat::bytes_per_second);
                if (FAILED(hr = writer->AddStream(aac.Get(), &audio_stream)) ||
                    FAILED(hr = writer->SetInputMediaType(audio_stream, pcm.Get(), nullptr))) return hr;
            }
            return writer->BeginWriting();
        };
        auto hr = init_writer(audio_on);
        if (FAILED(hr) && audio_on) {
            audio.stop();
            audio_on = false;
            writer.Reset();
            std::error_code remove_error;
            std::filesystem::remove(full_path, remove_error);
            hr = init_writer(false);
        }
        if (FAILED(hr) || !writer) {
            audio.stop();
            MFShutdown();
            recording_.store(false);
            if (on_event) on_event({MovieEventKind::Failed, "", "mf_h264_init_failed", false, false, 0, 0.0});
            CoUninitialize();
            return;
        }

        if (on_event) on_event({MovieEventKind::Running, wide_to_utf8(full_path.native()), "", false, false, 0, 0.0});

        const auto t0 = std::chrono::steady_clock::now();
        LARGE_INTEGER qpc{}, freq{};
        uint64_t epoch = 0, last_audio_end = 0;
        if (QueryPerformanceCounter(&qpc) && QueryPerformanceFrequency(&freq) && freq.QuadPart > 0) {
            epoch = static_cast<uint64_t>(qpc.QuadPart / freq.QuadPart) * ProcessAudioFormat::ticks_per_second +
                    static_cast<uint64_t>(qpc.QuadPart % freq.QuadPart) * ProcessAudioFormat::ticks_per_second /
                        static_cast<uint64_t>(freq.QuadPart);
        }
        bool wrote_audio = false;
        uint64_t frames = 0;
        bool interrupted = false;
        bool was_held = false;
        std::vector<uint8_t> frame_buf(static_cast<size_t>(vw) * static_cast<size_t>(vh) * 4);
        MoviePointer pointer;
        std::vector<uint8_t> bottom_up(static_cast<size_t>(vw) * static_cast<size_t>(vh) * 4);

        auto write_sample = [&](const uint8_t* top_down_bgra, LONGLONG ts_100ns) {
            flip_vertical_bgra(top_down_bgra, bottom_up.data(), static_cast<int>(vw), static_cast<int>(vh));
            ComPtr<IMFMediaBuffer> buf;
            const DWORD cb = static_cast<DWORD>(bottom_up.size());
            if (FAILED(MFCreateMemoryBuffer(cb, buf.GetAddressOf()))) return;
            BYTE* ptr = nullptr;
            if (SUCCEEDED(buf->Lock(&ptr, nullptr, nullptr))) {
                std::memcpy(ptr, bottom_up.data(), cb);
                buf->Unlock();
                buf->SetCurrentLength(cb);
            }
            ComPtr<IMFSample> sample;
            if (SUCCEEDED(MFCreateSample(sample.GetAddressOf()))) {
                sample->AddBuffer(buf.Get());
                sample->SetSampleTime(ts_100ns);
                sample->SetSampleDuration(kFrameDur);
                if (SUCCEEDED(writer->WriteSample(video_stream, sample.Get()))) ++frames;
            }
        };

        const auto write_audio = [&] {
            ProcessAudioPacket packet;
            while (audio_on && !impl_->stop_flag.load() && audio.try_read(packet)) {
                const uint64_t qpc_time = packet.qpc_100ns;
                if (!epoch || !packet.timestamp_valid || qpc_time < epoch || packet.pcm.empty()) continue;
                const uint64_t start = qpc_time - epoch;
                if (start < last_audio_end) continue;
                ComPtr<IMFMediaBuffer> buffer;
                const auto size = static_cast<DWORD>(packet.pcm.size());
                if (FAILED(MFCreateMemoryBuffer(size, buffer.GetAddressOf()))) continue;
                BYTE* data = nullptr;
                if (FAILED(buffer->Lock(&data, nullptr, nullptr))) continue;
                std::memcpy(data, packet.pcm.data(), size);
                buffer->Unlock();
                buffer->SetCurrentLength(size);
                ComPtr<IMFSample> sample;
                if (FAILED(MFCreateSample(sample.GetAddressOf()))) continue;
                if (FAILED(sample->AddBuffer(buffer.Get())) ||
                    FAILED(sample->SetSampleTime(static_cast<LONGLONG>(start))) ||
                    FAILED(sample->SetSampleDuration(static_cast<LONGLONG>(packet.duration_100ns)))) continue;
                if (packet.discontinuity) sample->SetUINT32(MFSampleExtension_Discontinuity, TRUE);
                if (SUCCEEDED(writer->WriteSample(audio_stream, sample.Get()))) {
                    wrote_audio = true;
                    last_audio_end = start + packet.duration_100ns;
                }
            }
        };

        while (!impl_->stop_flag.load()) {
            if (!target_current()) {
                interrupted = true;
                break;
            }
            const auto now = std::chrono::steady_clock::now();
            const LONGLONG ts = std::chrono::duration_cast<std::chrono::nanoseconds>(now - t0).count() / 100;

            CapturedFrame f;
            const bool ok = cap.capture_frame(f, false, true);
            if (!target_current()) {
                interrupted = true;
                break;
            }
            if (!ok || f.privacy_held || f.width <= 0 || f.height <= 0 ||
                f.bgra.size() / 4 < static_cast<size_t>(f.width) * f.height) {
                if (include_pointer) {
                    std::lock_guard lock(impl_->ptr_mu);
                    impl_->pointer_held = true;
                    impl_->pointer_samples.clear();
                    pointer.clear();
                }
                if (audio_on) { audio.stop(); audio_on = false; }
                // Fail-closed: write solid black frame while held so secrets never flash.
                if (!was_held && on_event) {
                    on_event({MovieEventKind::PrivacyHold, "", f.hold_reason, false, false, frames, ts / 1e7});
                }
                was_held = true;
                std::memset(frame_buf.data(), 0, frame_buf.size());
                write_sample(frame_buf.data(), ts);
            } else {
                if (was_held && on_event) {
                    on_event({MovieEventKind::Running, wide_to_utf8(full_path.native()), "", false, false, frames,
                              ts / 1e7});
                }
                was_held = false;
                if (f.width == static_cast<int>(vw) && f.height == static_cast<int>(vh)) {
                    std::memcpy(frame_buf.data(), f.bgra.data(), frame_buf.size());
                } else {
                    std::memset(frame_buf.data(), 0, frame_buf.size());
                    const int cw = std::min(static_cast<int>(vw), f.width);
                    const int ch = std::min(static_cast<int>(vh), f.height);
                    for (int y = 0; y < ch; ++y) {
                        std::memcpy(frame_buf.data() + static_cast<size_t>(y) * vw * 4,
                                    f.bgra.data() + static_cast<size_t>(y) * f.width * 4,
                                    static_cast<size_t>(cw) * 4);
                    }
                }
                if (include_pointer) {
                    std::deque<MoviePointerSample> samples;
                    {
                        std::lock_guard lock(impl_->ptr_mu);
                        // Discard any positions generated while this recording was privacy-held.
                        if (impl_->pointer_held) impl_->pointer_samples.clear();
                        impl_->pointer_held = false;
                        samples.swap(impl_->pointer_samples);
                    }
                    pointer.draw(frame_buf, static_cast<int>(vw), static_cast<int>(vh), f, samples, Clock::now());
                }
                write_sample(frame_buf.data(), ts);
                write_audio();
            }
            const auto elapsed = std::chrono::steady_clock::now() - now;
            const auto budget = std::chrono::milliseconds(33);
            if (elapsed < budget) std::this_thread::sleep_for(budget - elapsed);
        }

        const double dur_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        audio.stop();
        const HRESULT fin_hr = writer->Finalize();
        writer.Reset();
        cap.release_capture_resources();
        MFShutdown();
        recording_.store(false);
        if (on_event) {
            if (SUCCEEDED(fin_hr) && frames > 0) {
                on_event({MovieEventKind::Saved, wide_to_utf8(full_path.native()), "", wrote_audio, interrupted, frames,
                          dur_s});
            } else {
                on_event({MovieEventKind::Failed, "", "mf_finalize_failed", false, interrupted, frames, dur_s});
            }
        }
        CoUninitialize();
    });
    return true;
}

void WindowMovieRecorder::stop() {
    impl_->stop_flag.store(true);
    if (impl_->worker.joinable()) impl_->worker.join();
    {
        std::lock_guard lock(impl_->ptr_mu);
        impl_->pointer_samples.clear();
        impl_->pointer_enabled = false;
        impl_->pointer_held = false;
    }
    recording_.store(false);
}

}  // namespace wpin::client

#endif
