#pragma once

#ifdef _WIN32

#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <deque>
#include <iterator>
#include <memory>
#include <mutex>
#include <new>
#include <thread>
#include <utility>
#include <vector>

namespace wpin::client {

enum class ProcessAudioScope { SingleProcess, AuthorizedProcessTree };
enum class ProcessAudioState { Idle, Starting, Capturing, Unavailable, TargetLost, Stopped };

struct ProcessAudioStatus {
    ProcessAudioState state = ProcessAudioState::Idle;
    HRESULT detail = S_OK;
};

struct ProcessAudioFormat {
    static constexpr uint32_t sample_rate = 44100;
    static constexpr uint16_t channels = 2;
    static constexpr uint16_t bits_per_sample = 16;
    static constexpr uint16_t block_align = channels * bits_per_sample / 8;
    static constexpr uint32_t bytes_per_second = sample_rate * block_align;
    static constexpr uint64_t ticks_per_second = 10000000;

    static constexpr uint64_t frames_to_100ns(uint64_t frames) {
        return (frames / sample_rate) * ticks_per_second +
               (frames % sample_rate) * ticks_per_second / sample_rate;
    }
};

struct ProcessAudioPacket {
    std::vector<uint8_t> pcm; // Interleaved stereo, signed 16-bit little-endian.
    uint32_t frames = 0;
    uint64_t qpc_100ns = 0; // First PCM frame in the QueryPerformanceCounter time domain.
    uint64_t duration_100ns = 0;
    bool timestamp_valid = false;
    bool discontinuity = false;
    bool silent = false;
};

namespace process_audio_detail {

using Microsoft::WRL::ComPtr;

struct CloseWinHandle {
    void operator()(HANDLE h) const noexcept { CloseHandle(h); }
};
using WinHandle = std::unique_ptr<void, CloseWinHandle>;

using ActivateFn = HRESULT(WINAPI*)(LPCWSTR, REFIID, PROPVARIANT*, IActivateAudioInterfaceCompletionHandler*,
                                    IActivateAudioInterfaceAsyncOperation**);

inline ActivateFn process_loopback_api() {
    static const auto activate = []() -> ActivateFn {
        using GetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
        const auto ntdll = GetModuleHandleW(L"ntdll.dll");
        if (!ntdll) return nullptr;
        const auto version = reinterpret_cast<GetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion"));
        OSVERSIONINFOW os{};
        os.dwOSVersionInfoSize = sizeof(os);
        if (!version || version(&os) != 0 || os.dwMajorVersion < 10 || os.dwBuildNumber < 20348) return nullptr;

        // Keep Mmdevapi loaded while Windows might still finish a timed-out activation.
        const auto module = LoadLibraryExW(L"mmdevapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        return module ? reinterpret_cast<ActivateFn>(GetProcAddress(module, "ActivateAudioInterfaceAsync")) : nullptr;
    }();
    return activate;
}

// The Windows 11 activation header is absent from older SDKs. These are the published ABI fields
// of AUDIOCLIENT_ACTIVATION_PARAMS for AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK.
struct ProcessLoopbackBlob {
    DWORD activation_type = 1;
    DWORD target_pid = 0;
    DWORD loopback_mode = 0; // PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE
};
static_assert(sizeof(ProcessLoopbackBlob) == 12);
inline constexpr wchar_t process_loopback_device[] = L"VAD\\Process_Loopback";

class ActivationHandler final : public IActivateAudioInterfaceCompletionHandler, public IAgileObject {
public:
    explicit ActivationHandler(DWORD pid) {
        blob_.target_pid = pid;
        params.vt = VT_BLOB;
        params.blob.cbSize = sizeof(blob_);
        params.blob.pBlobData = reinterpret_cast<BYTE*>(&blob_);
    }

    HRESULT initialize_marshaler() noexcept {
        return CoCreateFreeThreadedMarshaler(static_cast<IActivateAudioInterfaceCompletionHandler*>(this),
                                             marshaler_.GetAddressOf());
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) noexcept override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IActivateAudioInterfaceCompletionHandler)) {
            *out = static_cast<IActivateAudioInterfaceCompletionHandler*>(this);
        } else if (iid == __uuidof(IAgileObject)) {
            *out = static_cast<IAgileObject*>(this);
        } else if (iid == __uuidof(IMarshal) && marshaler_) {
            return marshaler_->QueryInterface(iid, out);
        } else {
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() noexcept override { return ++refs_; }

    ULONG STDMETHODCALLTYPE Release() noexcept override {
        const auto refs = --refs_;
        if (refs == 0) delete this;
        return refs;
    }

    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation* operation) noexcept override {
        // The callback owns its state and can outlive the cancelled caller safely.
        ComPtr<IUnknown> activated;
        HRESULT result = E_FAIL;
        const auto hr = operation->GetActivateResult(&result, activated.GetAddressOf());
        {
            std::lock_guard lock(mu_);
            result_ = FAILED(hr) ? hr : result;
            if (SUCCEEDED(result_)) result_ = activated ? activated.As(&client_) : E_UNEXPECTED;
        }
        SetEvent(done.get());
        return S_OK;
    }

    HRESULT take_result(ComPtr<IAudioClient>& client) {
        // Called once, after the completion event has been observed.
        std::lock_guard lock(mu_);
        client = std::move(client_);
        return result_;
    }

    const WinHandle done{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    PROPVARIANT params{};

private:
    std::atomic<ULONG> refs_{1};
    ProcessLoopbackBlob blob_;
    std::mutex mu_;
    HRESULT result_ = E_PENDING;
    ComPtr<IAudioClient> client_;
    ComPtr<IUnknown> marshaler_;
};

inline HRESULT active_render_device() {
    ComPtr<IMMDeviceEnumerator> enumerator;
    auto hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                               IID_PPV_ARGS(enumerator.GetAddressOf()));
    if (FAILED(hr)) return hr;
    // Availability check only. Capture always activates the process-loopback virtual interface.
    ComPtr<IMMDeviceCollection> devices;
    hr = enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, devices.GetAddressOf());
    if (FAILED(hr)) return hr;
    UINT count = 0;
    hr = devices->GetCount(&count);
    if (FAILED(hr)) return hr;
    return count ? S_OK : HRESULT_FROM_WIN32(ERROR_DEVICE_NOT_CONNECTED);
}

inline bool same_window(HWND window, DWORD pid) {
    DWORD actual_pid = 0;
    return window && pid && GetWindowThreadProcessId(window, &actual_pid) && actual_pid == pid &&
           GetAncestor(window, GA_ROOT) == window && IsWindowVisible(window) && !IsIconic(window);
}

}  // namespace process_audio_detail

/// A bounded, pull-based PCM source. Start/stop belong to a single owner thread.
/// Status and packet reads may run on the Media Foundation writer thread.
class ProcessAudioCapture {
public:
    ~ProcessAudioCapture() { stop(); }

    static bool platform_supported() { return process_audio_detail::process_loopback_api() != nullptr; }

    static uint64_t qpc_now_100ns() {
        LARGE_INTEGER counter{}, frequency{};
        if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0 ||
            !QueryPerformanceCounter(&counter) || counter.QuadPart < 0) return 0;
        return static_cast<uint64_t>(static_cast<long double>(counter.QuadPart) *
                                     ProcessAudioFormat::ticks_per_second / frequency.QuadPart);
    }

    // A true return queues activation. The caller must check status() before adding an audio stream.
    bool start(HWND window, DWORD authorized_pid, ProcessAudioScope scope, DWORD activation_timeout_ms = 2000) {
        using namespace process_audio_detail;
        stop();
        if (scope != ProcessAudioScope::AuthorizedProcessTree || !platform_supported()) {
            publish(ProcessAudioState::Unavailable, HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED));
            return false;
        }
        if (authorized_pid == GetCurrentProcessId() || !same_window(window, authorized_pid)) {
            publish(ProcessAudioState::TargetLost, HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE));
            return false;
        }
        process_.reset(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, authorized_pid));
        if (!process_ || !same_window(window, authorized_pid)) {
            process_.reset();
            publish(ProcessAudioState::TargetLost, E_ACCESSDENIED);
            return false;
        }
        stop_.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!stop_) {
            process_.reset();
            publish(ProcessAudioState::Unavailable, HRESULT_FROM_WIN32(GetLastError()));
            return false;
        }
        window_ = window;
        pid_ = authorized_pid;
        publish(ProcessAudioState::Starting, E_PENDING);
        const DWORD timeout = activation_timeout_ms == 0 ? 2000 : (activation_timeout_ms > 5000 ? 5000 : activation_timeout_ms);
        try {
            worker_ = std::thread([this, timeout] { run(timeout); });
        } catch (...) {
            stop();
            publish(ProcessAudioState::Unavailable, E_FAIL);
            return false;
        }
        return true;
    }

    void stop() {
        {
            std::lock_guard lock(mu_);
            if (stop_) SetEvent(stop_.get());
            packets_.clear();
            queued_frames_ = 0;
            if (status_.state != ProcessAudioState::Idle) status_ = {ProcessAudioState::Stopped, S_OK};
        }
        if (worker_.joinable()) worker_.join();
        std::lock_guard lock(mu_);
        stop_.reset();
        process_.reset();
        window_ = nullptr;
        pid_ = 0;
    }

    ProcessAudioStatus status() const {
        std::lock_guard lock(mu_);
        return status_;
    }

    bool try_read(ProcessAudioPacket& packet) {
        std::lock_guard lock(mu_);
        if (status_.state != ProcessAudioState::Capturing || packets_.empty() || !target_live()) return false;
        packet = std::move(packets_.front());
        queued_frames_ -= packet.frames;
        packets_.pop_front();
        return true;
    }

private:
    bool target_live() const {
        return process_ && WaitForSingleObject(process_.get(), 0) == WAIT_TIMEOUT &&
               process_audio_detail::same_window(window_, pid_);
    }

    bool stopping() const { return WaitForSingleObject(stop_.get(), 0) != WAIT_TIMEOUT; }

    void publish(ProcessAudioState state, HRESULT detail) {
        std::lock_guard lock(mu_);
        if (stop_ && stopping()) return;
        status_ = {state, detail};
        if (state != ProcessAudioState::Capturing) {
            packets_.clear();
            queued_frames_ = 0;
        }
    }

    HRESULT capture(DWORD timeout) {
        using namespace process_audio_detail;
        const auto device = active_render_device();
        if (FAILED(device)) return device;
        if (!target_live()) return HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE);
        const auto activate = process_loopback_api();
        if (!activate) return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);

        ComPtr<ActivationHandler> handler;
        handler.Attach(new (std::nothrow) ActivationHandler(pid_));
        if (!handler || !handler->done) return E_OUTOFMEMORY;
        HRESULT hr = handler->initialize_marshaler();
        if (FAILED(hr)) return hr;
        ComPtr<IActivateAudioInterfaceAsyncOperation> operation;
        hr = activate(process_loopback_device, __uuidof(IAudioClient), &handler->params, handler.Get(),
                      operation.GetAddressOf());
        if (FAILED(hr)) return hr;
        const HANDLE pending[] = {stop_.get(), process_.get(), handler->done.get()};
        const DWORD completion = WaitForMultipleObjects(static_cast<DWORD>(std::size(pending)), pending, FALSE, timeout);
        if (completion == WAIT_OBJECT_0) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        if (completion == WAIT_OBJECT_0 + 1) return HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE);
        if (completion == WAIT_TIMEOUT) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        if (completion != WAIT_OBJECT_0 + 2) return HRESULT_FROM_WIN32(GetLastError());

        WinHandle ready;
        ComPtr<IAudioClient> audio;
        hr = handler->take_result(audio);
        if (FAILED(hr)) return hr;
        if (stopping()) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        if (!target_live()) return HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE);

        WAVEFORMATEX format{};
        format.wFormatTag = WAVE_FORMAT_PCM;
        format.nChannels = ProcessAudioFormat::channels;
        format.nSamplesPerSec = ProcessAudioFormat::sample_rate;
        format.nAvgBytesPerSec = ProcessAudioFormat::bytes_per_second;
        format.nBlockAlign = ProcessAudioFormat::block_align;
        format.wBitsPerSample = ProcessAudioFormat::bits_per_sample;
        constexpr DWORD flags = AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                                AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM;
        hr = audio->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 0, 0, &format, nullptr);
        if (FAILED(hr)) return hr;
        ready.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        if (!ready) return HRESULT_FROM_WIN32(GetLastError());
        hr = audio->SetEventHandle(ready.get());
        if (FAILED(hr)) return hr;
        ComPtr<IAudioCaptureClient> reader;
        hr = audio->GetService(IID_PPV_ARGS(reader.GetAddressOf()));
        if (FAILED(hr)) return hr;
        if (stopping()) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        if (!target_live()) return HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE);
        hr = audio->Start();
        if (FAILED(hr)) return hr;
        publish(ProcessAudioState::Capturing, S_OK);
        const HANDLE signals[] = {stop_.get(), process_.get(), ready.get()};
        uint64_t total_frames = 0;
        try {
            while (!stopping() && target_live()) {
                const DWORD next = WaitForMultipleObjects(static_cast<DWORD>(std::size(signals)), signals, FALSE, 100);
                if (next == WAIT_OBJECT_0 || next == WAIT_OBJECT_0 + 1) break;
                if (next == WAIT_TIMEOUT) continue;
                if (next != WAIT_OBJECT_0 + 2) {
                    hr = HRESULT_FROM_WIN32(GetLastError());
                    break;
                }
                hr = read_packets(reader.Get(), total_frames);
                if (FAILED(hr)) break;
            }
        } catch (...) {
            hr = E_OUTOFMEMORY;
        }
        const HRESULT stopped = audio->Stop();
        if (FAILED(hr)) return hr;
        if (stopping()) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        if (!target_live()) return HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE);
        return stopped;
    }

    HRESULT read_packets(IAudioCaptureClient* reader, uint64_t& total_frames) {
        using Format = ProcessAudioFormat;
        while (!stopping() && target_live()) {
            UINT32 next_frames = 0;
            HRESULT hr = reader->GetNextPacketSize(&next_frames);
            if (FAILED(hr) || !next_frames) return hr;
            if (next_frames > Format::sample_rate * 2) return E_UNEXPECTED;
            ProcessAudioPacket packet;
            packet.pcm.resize(static_cast<size_t>(next_frames) * Format::block_align);

            BYTE* bytes = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            UINT64 qpc = 0;
            hr = reader->GetBuffer(&bytes, &frames, &flags, nullptr, &qpc);
            if (FAILED(hr) || frames == 0) return hr;
            const bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
            const bool valid = frames <= next_frames && (silent || bytes != nullptr);
            if (valid && !silent) std::memcpy(packet.pcm.data(), bytes, static_cast<size_t>(frames) * Format::block_align);
            hr = reader->ReleaseBuffer(frames);
            if (FAILED(hr) || !valid) return FAILED(hr) ? hr : E_UNEXPECTED;

            packet.pcm.resize(static_cast<size_t>(frames) * Format::block_align);
            packet.frames = frames;
            packet.qpc_100ns = qpc;
            packet.duration_100ns = Format::frames_to_100ns(total_frames + frames) - Format::frames_to_100ns(total_frames);
            total_frames += frames;
            packet.timestamp_valid = qpc && !(flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR);
            packet.discontinuity = (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) != 0;
            packet.silent = silent;

            std::lock_guard lock(mu_);
            if (stopping() || !target_live()) return S_OK;
            bool dropped = false;
            while (packets_.size() >= 128 || queued_frames_ + frames > Format::sample_rate * 2) {
                queued_frames_ -= packets_.front().frames;
                packets_.pop_front();
                dropped = true;
            }
            packets_.push_back(std::move(packet));
            queued_frames_ += frames;
            if (dropped) packets_.front().discontinuity = true;
        }
        return S_OK;
    }

    void run(DWORD timeout) noexcept {
        const auto com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(com)) {
            publish(ProcessAudioState::Unavailable, com);
            return;
        }
        const auto hr = capture(timeout);
        CoUninitialize();
        publish(hr == HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE) ? ProcessAudioState::TargetLost
                : FAILED(hr) ? ProcessAudioState::Unavailable : ProcessAudioState::Stopped, hr);
    }

    mutable std::mutex mu_;
    ProcessAudioStatus status_;
    std::deque<ProcessAudioPacket> packets_;
    uint32_t queued_frames_ = 0;
    process_audio_detail::WinHandle stop_, process_;
    HWND window_ = nullptr;
    DWORD pid_ = 0;
    std::thread worker_;
};

}  // namespace wpin::client

#endif
