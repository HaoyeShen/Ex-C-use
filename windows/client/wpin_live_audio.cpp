#include "wpin_live_audio.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

namespace wpin::client {
namespace {

constexpr size_t media_header_bytes = 13;
constexpr uint8_t model_voice_kind = 0x03;
constexpr uint8_t live_mic_kind = 0x04;
constexpr size_t max_model_pcm_bytes = live_wire_rate * sizeof(int16_t) * 2;

void append_be(std::string& out, uint64_t value, unsigned bytes) {
    for (unsigned i = bytes; i > 0; --i) out.push_back(static_cast<char>(value >> ((i - 1) * 8)));
}

uint64_t read_be(std::string_view bytes) {
    uint64_t value = 0;
    for (const unsigned char byte : bytes) value = (value << 8) | byte;
    return value;
}

}  // namespace

std::string encode_live_microphone(std::span<const int16_t> pcm, double timestamp, uint32_t sequence) {
    if (pcm.empty() || pcm.size() > live_microphone_chunk_samples || !std::isfinite(timestamp) || timestamp < 0) return {};
    // Resample 16 kHz capture to the Hub's 24 kHz PCM16 wire format.
    const size_t output_samples = pcm.size() * 3 / 2;
    std::string wire;
    wire.reserve(media_header_bytes + output_samples * sizeof(int16_t));
    wire.push_back(static_cast<char>(live_mic_kind));
    append_be(wire, std::bit_cast<uint64_t>(timestamp), 8);
    append_be(wire, sequence, 4);
    for (size_t i = 0; i < output_samples; ++i) {
        const size_t source = 2 * i / 3;
        const auto fraction = static_cast<int>((2 * i) % 3);
        const int a = pcm[source];
        const int b = pcm[std::min(source + 1, pcm.size() - 1)];
        const auto sample = static_cast<uint16_t>((a * (3 - fraction) + b * fraction) / 3);
        wire.push_back(static_cast<char>(sample));
        wire.push_back(static_cast<char>(sample >> 8));
    }
    return wire;
}

std::optional<LiveModelFrame> decode_live_model_voice(std::string_view wire) {
    if (wire.size() <= media_header_bytes || static_cast<uint8_t>(wire[0]) != model_voice_kind) return std::nullopt;
    const auto pcm = wire.substr(media_header_bytes);
    if (pcm.size() > max_model_pcm_bytes || pcm.size() % sizeof(int16_t)) return std::nullopt;
    const auto timestamp = std::bit_cast<double>(read_be(wire.substr(1, 8)));
    if (!std::isfinite(timestamp) || timestamp < 0) return std::nullopt;
    const auto sequence = static_cast<uint32_t>(read_be(wire.substr(9, 4)));
    return LiveModelFrame{timestamp, sequence, std::vector<uint8_t>(pcm.begin(), pcm.end())};
}

}  // namespace wpin::client

#ifdef _WIN32

#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <array>
#include <chrono>
#include <cstring>
#include <cwctype>
#include <deque>
#include <iterator>
#include <mutex>
#include <thread>
#include <utility>

namespace wpin::client {
namespace {

using Microsoft::WRL::ComPtr;

struct CloseEvent {
    void operator()(HANDLE handle) const noexcept { CloseHandle(handle); }
};
using EventHandle = std::unique_ptr<void, CloseEvent>;

constexpr HRESULT no_device = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
constexpr HRESULT cancelled = HRESULT_FROM_WIN32(ERROR_CANCELLED);
constexpr size_t capture_queue_max = 6;

class AudioApartment {
public:
    AudioApartment() : result(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)) {}
    ~AudioApartment() { if (SUCCEEDED(result)) CoUninitialize(); }
    const HRESULT result;
};

HRESULT make_enumerator(ComPtr<IMMDeviceEnumerator>& enumerator) {
    return CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                            IID_PPV_ARGS(enumerator.GetAddressOf()));
}

// Use the same microphone form factors as the native Windows voice panel.
constexpr PROPERTYKEY endpoint_form_factor{
    {0x1DA5D803, 0xD492, 0x4EDD, {0x8C, 0x23, 0xE0, 0xC0, 0xFF, 0xEE, 0x7F, 0x0E}}, 0};
constexpr PROPERTYKEY endpoint_friendly_name{
    {0xA45C254E, 0xDF1C, 0x4EFD, {0x80, 0x20, 0x67, 0xD1, 0x46, 0xA8, 0x50, 0xE0}}, 14};

HRESULT inspect_microphone(IMMDevice* device, std::wstring& label) {
    ComPtr<IMMEndpoint> flow;
    HRESULT hr = device->QueryInterface(IID_PPV_ARGS(flow.GetAddressOf()));
    if (FAILED(hr)) return hr;
    EDataFlow direction{};
    hr = flow->GetDataFlow(&direction);
    if (FAILED(hr)) return hr;
    DWORD state = 0;
    hr = device->GetState(&state);
    if (FAILED(hr)) return hr;
    if (direction != eCapture || !(state & DEVICE_STATE_ACTIVE)) return no_device;

    ComPtr<IPropertyStore> properties;
    hr = device->OpenPropertyStore(STGM_READ, properties.GetAddressOf());
    if (FAILED(hr)) return hr;
    PROPVARIANT form{};
    hr = properties->GetValue(endpoint_form_factor, &form);
    const bool is_microphone = SUCCEEDED(hr) && form.vt == VT_UI4 &&
        (form.ulVal == Microphone || form.ulVal == Headset || form.ulVal == Handset);
    PropVariantClear(&form);
    if (!is_microphone) return FAILED(hr) ? hr : no_device;

    PROPVARIANT name{};
    hr = properties->GetValue(endpoint_friendly_name, &name);
    if (SUCCEEDED(hr) && name.vt == VT_LPWSTR && name.pwszVal) label = name.pwszVal;
    PropVariantClear(&name);
    if (label.empty()) return FAILED(hr) ? hr : no_device;
    auto lower = label;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](wchar_t c) { return std::towlower(c); });
    for (const auto* excluded : {L"stereo mix", L"what u hear", L"loopback", L"virtual audio", L"立体声混音"}) {
        if (lower.find(excluded) != std::wstring::npos) return no_device;
    }
    return S_OK;
}

LiveAudioStatus device_status(HRESULT hr) {
    const bool missing = hr == no_device || hr == AUDCLNT_E_DEVICE_INVALIDATED ||
                         hr == AUDCLNT_E_SERVICE_NOT_RUNNING || hr == HRESULT_FROM_WIN32(ERROR_DEVICE_NOT_CONNECTED);
    return {missing ? LiveAudioState::NoDevice : LiveAudioState::Failed, static_cast<int32_t>(hr)};
}

struct AudioEndpoint {
    EventHandle ready{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    ComPtr<IAudioClient> client;
    UINT32 buffer_frames = 0;
    bool started = false;

    ~AudioEndpoint() { finish(); }

    HRESULT open(IMMDevice* device, uint32_t sample_rate) {
        if (!ready) return E_OUTOFMEMORY;
        HRESULT hr = device->Activate(__uuidof(IAudioClient), CLSCTX_INPROC_SERVER, nullptr,
                                      reinterpret_cast<void**>(client.GetAddressOf()));
        if (FAILED(hr)) return hr;
        WAVEFORMATEX format{};
        format.wFormatTag = WAVE_FORMAT_PCM;
        format.nChannels = 1;
        format.nSamplesPerSec = sample_rate;
        format.nAvgBytesPerSec = sample_rate * sizeof(int16_t);
        format.nBlockAlign = sizeof(int16_t);
        format.wBitsPerSample = 16;
        const DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                            AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 0, 0, &format, nullptr);
        if (FAILED(hr)) return hr;
        hr = client->SetEventHandle(ready.get());
        if (FAILED(hr)) return hr;
        hr = client->GetBufferSize(&buffer_frames);
        return SUCCEEDED(hr) && !buffer_frames ? E_UNEXPECTED : hr;
    }

    HRESULT begin() {
        const auto hr = client->Start();
        started = SUCCEEDED(hr);
        return hr;
    }

    HRESULT finish() {
        if (!started) return S_OK;
        started = false;
        const auto hr = client->Stop();
        return FAILED(hr) ? hr : client->Reset();
    }
};

DWORD wait_audio(std::span<const HANDLE> handles) {
    const auto count = static_cast<DWORD>(handles.size());
    for (;;) {
        const DWORD state = MsgWaitForMultipleObjectsEx(count, handles.data(), 100, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (state != WAIT_OBJECT_0 + count) return state;
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT) return WAIT_OBJECT_0;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
}

double elapsed_s() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

}  // namespace

struct LiveAudio::Impl {
    struct Worker {
        std::thread thread;
        EventHandle stop;
        uint64_t generation = 0;
        LiveAudioStatus status;
    };

    mutable std::mutex mu;
    std::mutex lifecycle;
    Worker mic, speaker;
    EventHandle playback_ready{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    std::deque<std::string> microphone_frames;
    std::deque<std::vector<uint8_t>> model_pcm;
    size_t pending_bytes = 0;
    size_t first_offset = 0;
    std::optional<uint32_t> last_model_sequence;
    uint64_t revoke_serial = 0;

    bool cancelled_now(const Worker& worker) const {
        return WaitForSingleObject(worker.stop.get(), 0) != WAIT_TIMEOUT;
    }

    void clear_queue(const Worker& worker) {
        if (&worker == &mic) {
            microphone_frames.clear();
        } else {
            model_pcm.clear();
            pending_bytes = first_offset = 0;
            last_model_sequence.reset();
        }
    }

    // Called under mu so that stopping and dropping queued audio are one transition.
    void signal_stop(Worker& worker) {
        if (worker.stop) SetEvent(worker.stop.get());
        worker.generation = 0;
        worker.status = {};
        clear_queue(worker);
    }

    void join_worker(Worker& worker) {
        if (worker.thread.joinable()) worker.thread.join();
        std::lock_guard lock(mu);
        worker.stop.reset();
    }

    void stop_worker(Worker& worker) {
        {
            std::lock_guard lock(mu);
            signal_stop(worker);
        }
        join_worker(worker);
    }

    void publish(Worker& worker, LiveAudioStatus status) {
        std::lock_guard lock(mu);
        if (!worker.generation) return;
        worker.status = status;
        if (status.state != LiveAudioState::Running) clear_queue(worker);
    }

    template <typename Run>
    bool start_worker(Worker& worker, uint64_t generation, Run run) {
        uint64_t serial = 0;
        {
            std::lock_guard lock(mu);
            serial = revoke_serial;
        }
        stop_worker(worker);
        if (!generation) return false;
        EventHandle stop{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
        {
            std::lock_guard lock(mu);
            if (serial != revoke_serial) return false;
            worker.stop = std::move(stop);
            worker.generation = generation;
            worker.status = worker.stop ? LiveAudioStatus{LiveAudioState::Starting, 0} : device_status(E_OUTOFMEMORY);
        }
        if (!worker.stop) return false;
        try {
            worker.thread = std::thread([this, &worker, run = std::move(run)] {
                if (cancelled_now(worker)) return;
                try {
                    AudioApartment com;
                    const HRESULT hr = FAILED(com.result) ? com.result : run();
                    publish(worker, FAILED(hr) && hr != cancelled ? device_status(hr) : LiveAudioStatus{});
                } catch (...) {
                    publish(worker, device_status(E_FAIL));
                }
            });
        } catch (...) {
            publish(worker, device_status(E_FAIL));
            return false;
        }
        return true;
    }

    HRESULT run_microphone(const std::wstring& id) {
        if (id.empty() || id.find(L'\0') != id.npos) return no_device;
        ComPtr<IMMDeviceEnumerator> enumerator;
        HRESULT hr = make_enumerator(enumerator);
        if (FAILED(hr)) return hr;
        ComPtr<IMMDevice> device;
        hr = enumerator->GetDevice(id.c_str(), device.GetAddressOf());
        if (FAILED(hr)) return hr;
        std::wstring label;
        hr = inspect_microphone(device.Get(), label);
        if (FAILED(hr)) return hr;
        AudioEndpoint endpoint;
        hr = endpoint.open(device.Get(), live_microphone_rate);
        if (FAILED(hr)) return hr;
        ComPtr<IAudioCaptureClient> reader;
        hr = endpoint.client->GetService(IID_PPV_ARGS(reader.GetAddressOf()));
        if (FAILED(hr)) return hr;
        if (cancelled_now(mic)) return cancelled;
        hr = endpoint.begin();
        if (FAILED(hr)) return hr;
        publish(mic, {LiveAudioState::Running, 0});

        const HANDLE signals[] = {mic.stop.get(), endpoint.ready.get()};
        std::array<int16_t, live_microphone_chunk_samples> chunk{};
        size_t filled = 0;
        uint32_t sequence = 0;
        auto last_packet = std::chrono::steady_clock::now();
        const auto capture_stalled = [&] {
            if (std::chrono::steady_clock::now() - last_packet <= std::chrono::seconds(2)) return false;
            DWORD state = 0;
            hr = device->GetState(&state);
            if (SUCCEEDED(hr)) hr = (state & DEVICE_STATE_ACTIVE) ? HRESULT_FROM_WIN32(ERROR_TIMEOUT) : no_device;
            return true;
        };
        while (!cancelled_now(mic)) {
            const DWORD event = wait_audio(signals);
            if (event == WAIT_OBJECT_0) break;
            if (event == WAIT_TIMEOUT) {
                if (capture_stalled()) break;
                continue;
            }
            if (event != WAIT_OBJECT_0 + 1) { hr = E_FAIL; break; }
            if (cancelled_now(mic)) break;
            size_t packets = 0;
            while (!cancelled_now(mic)) {
                UINT32 next = 0;
                hr = reader->GetNextPacketSize(&next);
                if (FAILED(hr) || !next) break;
                if (next > live_microphone_rate) { hr = E_UNEXPECTED; break; }
                std::array<int16_t, live_microphone_rate> pcm;
                BYTE* bytes = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                hr = reader->GetBuffer(&bytes, &frames, &flags, nullptr, nullptr);
                if (FAILED(hr) || !frames) break;
                const bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
                const bool valid = frames <= pcm.size() && (bytes || silent);
                if (valid) {
                    if (silent) std::fill_n(pcm.begin(), frames, 0);
                    else std::memcpy(pcm.data(), bytes, static_cast<size_t>(frames) * sizeof(int16_t));
                }
                hr = reader->ReleaseBuffer(frames);
                if (FAILED(hr)) break;
                if (!valid) { hr = E_UNEXPECTED; break; }
                if (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) filled = 0;
                for (size_t i = 0; i < frames && !cancelled_now(mic);) {
                    const size_t count = std::min(chunk.size() - filled, frames - i);
                    std::copy_n(pcm.begin() + i, count, chunk.begin() + filled);
                    filled += count;
                    i += count;
                    if (filled < chunk.size()) continue;
                    filled = 0;
                    auto wire = encode_live_microphone(chunk, elapsed_s(), sequence++);
                    std::lock_guard lock(mu);
                    if (!mic.generation) break;
                    if (microphone_frames.size() >= capture_queue_max) microphone_frames.pop_front();
                    microphone_frames.push_back(std::move(wire));
                }
                ++packets;
            }
            if (FAILED(hr)) break;
            if (packets) last_packet = std::chrono::steady_clock::now();
            else if (capture_stalled()) break;
        }
        const HRESULT stopped = endpoint.finish();
        return FAILED(hr) ? hr : stopped;
    }

    HRESULT run_speaker() {
        if (!playback_ready) return E_OUTOFMEMORY;
        ComPtr<IMMDeviceEnumerator> enumerator;
        HRESULT hr = make_enumerator(enumerator);
        if (FAILED(hr)) return hr;
        ComPtr<IMMDevice> device;
        hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.GetAddressOf());
        if (FAILED(hr)) return hr;
        AudioEndpoint endpoint;
        hr = endpoint.open(device.Get(), live_wire_rate);
        if (FAILED(hr)) return hr;
        ComPtr<IAudioRenderClient> writer;
        hr = endpoint.client->GetService(IID_PPV_ARGS(writer.GetAddressOf()));
        if (FAILED(hr)) return hr;
        if (cancelled_now(speaker)) return cancelled;
        hr = endpoint.begin();
        if (FAILED(hr)) return hr;
        publish(speaker, {LiveAudioState::Running, 0});

        const HANDLE signals[] = {speaker.stop.get(), endpoint.ready.get(), playback_ready.get()};
        constexpr size_t chunk_bytes = live_wire_rate * sizeof(int16_t) * 40 / 1000;
        std::array<uint8_t, chunk_bytes> pcm{};
        while (!cancelled_now(speaker)) {
            const DWORD event = wait_audio(signals);
            if (event == WAIT_OBJECT_0) break;
            if (event == WAIT_TIMEOUT) continue;
            if (event != WAIT_OBJECT_0 + 1 && event != WAIT_OBJECT_0 + 2) { hr = E_FAIL; break; }

            UINT32 padding = 0;
            hr = endpoint.client->GetCurrentPadding(&padding);
            if (FAILED(hr)) break;
            if (padding >= endpoint.buffer_frames) continue;
            const size_t limit = std::min(static_cast<size_t>(endpoint.buffer_frames - padding) * sizeof(int16_t), pcm.size());
            size_t copied = 0;
            {
                std::lock_guard lock(mu);
                while (speaker.generation && !model_pcm.empty() && copied < limit) {
                    const auto& first = model_pcm.front();
                    const auto count = std::min(first.size() - first_offset, limit - copied);
                    std::copy_n(first.begin() + first_offset, count, pcm.begin() + copied);
                    pending_bytes -= count;
                    first_offset += count;
                    copied += count;
                    if (first_offset == first.size()) {
                        model_pcm.pop_front();
                        first_offset = 0;
                    }
                }
            }
            if (!copied || cancelled_now(speaker)) continue;
            BYTE* dest = nullptr;
            const auto frames = static_cast<UINT32>(copied / sizeof(int16_t));
            hr = writer->GetBuffer(frames, &dest);
            if (FAILED(hr)) break;
            const bool silence = !dest || cancelled_now(speaker);
            if (!silence) std::memcpy(dest, pcm.data(), copied);
            hr = writer->ReleaseBuffer(frames, silence ? AUDCLNT_BUFFERFLAGS_SILENT : 0);
            if (FAILED(hr)) break;
        }
        const HRESULT stopped = endpoint.finish();
        return FAILED(hr) ? hr : stopped;
    }
};

LiveAudio::LiveAudio() : impl_(std::make_unique<Impl>()) {}
LiveAudio::~LiveAudio() { stop(); }

std::vector<LiveMicrophone> LiveAudio::microphones(LiveAudioStatus* status) {
    AudioApartment com;
    if (FAILED(com.result) && com.result != RPC_E_CHANGED_MODE) {
        if (status) *status = device_status(com.result);
        return {};
    }
    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = make_enumerator(enumerator);
    ComPtr<IMMDeviceCollection> devices;
    if (SUCCEEDED(hr)) hr = enumerator->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, devices.GetAddressOf());
    UINT count = 0;
    if (SUCCEEDED(hr)) hr = devices->GetCount(&count);
    if (FAILED(hr)) {
        if (status) *status = device_status(hr);
        return {};
    }

    std::vector<LiveMicrophone> result;
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> device;
        if (FAILED(devices->Item(i, device.GetAddressOf()))) continue;
        std::wstring label;
        if (FAILED(inspect_microphone(device.Get(), label))) continue;
        wchar_t* endpoint_id = nullptr;
        if (SUCCEEDED(device->GetId(&endpoint_id)) && endpoint_id) {
            const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> id(endpoint_id, &CoTaskMemFree);
            result.push_back({id.get(), std::move(label)});
        }
    }
    if (status) *status = result.empty() ? device_status(no_device) : LiveAudioStatus{};
    return result;
}

bool LiveAudio::start_microphone(std::wstring endpoint_id, uint64_t generation) {
    std::lock_guard lock(impl_->lifecycle);
    return impl_->start_worker(impl_->mic, generation, [impl = impl_.get(), id = std::move(endpoint_id)] {
        return impl->run_microphone(id);
    });
}

bool LiveAudio::try_read_microphone(uint64_t generation, std::string& payload) {
    std::lock_guard lock(impl_->mu);
    if (!generation || generation != impl_->mic.generation || impl_->microphone_frames.empty()) return false;
    payload = std::move(impl_->microphone_frames.front());
    impl_->microphone_frames.pop_front();
    return true;
}

LiveAudioStatus LiveAudio::microphone_status() const {
    std::lock_guard lock(impl_->mu);
    return impl_->mic.status;
}

void LiveAudio::stop_microphone() {
    std::lock_guard lock(impl_->lifecycle);
    impl_->stop_worker(impl_->mic);
}

bool LiveAudio::start_model_playback(uint64_t generation) {
    std::lock_guard lock(impl_->lifecycle);
    return impl_->start_worker(impl_->speaker, generation, [impl = impl_.get()] { return impl->run_speaker(); });
}

bool LiveAudio::queue_model_frame(uint64_t generation, std::string_view payload) {
    auto frame = decode_live_model_voice(payload);
    if (!frame || !generation) return false;
    std::lock_guard lock(impl_->mu);
    const auto state = impl_->speaker.status.state;
    if (generation != impl_->speaker.generation || (state != LiveAudioState::Starting && state != LiveAudioState::Running))
        return false;
    if (impl_->last_model_sequence) {
        const uint32_t delta = frame->sequence - *impl_->last_model_sequence;
        if (!delta || delta >= 0x80000000u) return false;
    }
    if (impl_->pending_bytes + frame->pcm.size() > max_model_pcm_bytes) return false;
    const auto bytes = frame->pcm.size();
    impl_->model_pcm.push_back(std::move(frame->pcm));
    impl_->pending_bytes += bytes;
    impl_->last_model_sequence = frame->sequence;
    SetEvent(impl_->playback_ready.get());
    return true;
}

LiveAudioStatus LiveAudio::playback_status() const {
    std::lock_guard lock(impl_->mu);
    return impl_->speaker.status;
}

void LiveAudio::stop_model_playback() {
    std::lock_guard lock(impl_->lifecycle);
    impl_->stop_worker(impl_->speaker);
}

void LiveAudio::revoke() {
    std::lock_guard lock(impl_->mu);
    ++impl_->revoke_serial;
    impl_->signal_stop(impl_->mic);
    impl_->signal_stop(impl_->speaker);
}

void LiveAudio::stop() {
    std::lock_guard lock(impl_->lifecycle);
    revoke();
    impl_->join_worker(impl_->mic);
    impl_->join_worker(impl_->speaker);
}

}  // namespace wpin::client

#endif
