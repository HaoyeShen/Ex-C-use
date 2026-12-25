#include "ecu_speech.hpp"

namespace ecu::speech {
bool runtime_available() { return false; }

std::string infer(std::string_view, std::span<float>, std::string_view, const std::atomic_bool*) {
    throw Error("此版本未启用 Windows ONNX Runtime，无法使用本地语音推理。");
}
}  // namespace ecu::speech
