#pragma once

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace ecu::speech {

inline constexpr int microphone_rate = 24000;
inline constexpr int model_rate = 16000;
inline constexpr int max_seconds = 120;
inline constexpr size_t max_pcm_bytes = microphone_rate * max_seconds * 2;

struct Error : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct Transcript {
    std::string text;
    std::string error;
    bool stop = false;
};

bool supported(std::string_view spec);
std::string normalize_language(std::string_view hint);
std::string clean(std::string_view text);
bool is_stop(std::string_view text);
bool heard_speech(std::string_view pcm, int rate);
std::vector<float> resample(std::string_view pcm, int rate);
Transcript transcribe(std::string_view spec, std::string_view pcm, int rate,
                      std::string_view hint, const std::atomic_bool* cancelled = nullptr);

// Only construct ONNX sessions when a local speech model is actually used.
bool runtime_available();
std::string infer(std::string_view spec, std::span<float> waveform, std::string_view language,
                  const std::atomic_bool* cancelled);

}  // namespace ecu::speech
