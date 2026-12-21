#pragma once
#include <cstdint>
#include <span>
#include <vector>

namespace ecu::win {
// 原点在左上，BGR24、行间无填充。用于已遮罩画面与合成测试图。
std::vector<uint8_t> encode_jpeg(std::span<const uint8_t> bgr, int width, int height);
}  // namespace ecu::win
