#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace wpin::client {

inline constexpr uint32_t live_microphone_rate = 16000;
inline constexpr uint32_t live_wire_rate = 24000;
inline constexpr size_t live_microphone_chunk_samples = live_microphone_rate * 40 / 1000;

struct LiveModelFrame {
    double timestamp = 0;
    uint32_t sequence = 0;
    std::vector<uint8_t> pcm;
};

// WebSocket Binary payloads. The session handles framing, authentication and transport.
std::string encode_live_microphone(std::span<const int16_t> pcm_16k, double timestamp, uint32_t sequence);
std::optional<LiveModelFrame> decode_live_model_voice(std::string_view payload);

#ifdef _WIN32

struct LiveMicrophone {
    std::wstring endpoint_id;
    std::wstring label;
};

enum class LiveAudioState { Stopped, Starting, Running, NoDevice, Failed };

struct LiveAudioStatus {
    LiveAudioState state = LiveAudioState::Stopped;
    int32_t detail = 0; // HRESULT
};

/// Local audio devices for a single Live session. Audio starts after the caller obtains consent
/// for the selected microphone or enables model playback for a nonzero session generation.
class LiveAudio {
public:
    LiveAudio();
    ~LiveAudio();
    LiveAudio(const LiveAudio&) = delete;
    LiveAudio& operator=(const LiveAudio&) = delete;

    static std::vector<LiveMicrophone> microphones(LiveAudioStatus* status = nullptr);

    // A true return starts the device worker. Consult the status for the actual result.
    bool start_microphone(std::wstring endpoint_id, uint64_t generation);
    bool try_read_microphone(uint64_t generation, std::string& payload);
    LiveAudioStatus microphone_status() const;
    void stop_microphone();

    bool start_model_playback(uint64_t generation);
    // Pass authenticated server Binary messages for the corresponding active generation.
    bool queue_model_frame(uint64_t generation, std::string_view payload);
    LiveAudioStatus playback_status() const;
    void stop_model_playback();

    // Invalidate both generations and wake their workers without waiting for device shutdown.
    void revoke();
    void stop();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

#endif

}  // namespace wpin::client
