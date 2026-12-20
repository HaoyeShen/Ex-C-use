#include "ECUNative.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

bool ecu_sample_grid(const void *pixels, intptr_t width, intptr_t height, intptr_t stride, uint8_t *grid) {
    constexpr auto limit = std::numeric_limits<intptr_t>::max();
    if (!pixels || !grid || width <= 0 || height <= 0 || stride <= 0 ||
        width > stride / 4 || width > limit / ECUGridColumns || height > limit / ECUGridRows ||
        height > limit / stride) return false;
    std::array<intptr_t, ECUGridColumns> offsets{};
    for (intptr_t col = 0; col < ECUGridColumns; ++col)
        offsets[col] = 4 * ((col * width + width / 2) / ECUGridColumns);
    for (intptr_t row = 0; row < ECUGridRows; ++row) {
        const auto y = (row * height + height / 2) / ECUGridRows;
        const auto *line = static_cast<const uint8_t *>(pixels) + y * stride;
        for (auto x : offsets)
            *grid++ = static_cast<uint8_t>((line[x] * 29 + line[x + 1] * 150 + line[x + 2] * 77) >> 8);
    }
    return true;
}

bool ecu_grid_change(const uint8_t *before, const uint8_t *after, intptr_t count, intptr_t threshold,
                     intptr_t width, intptr_t height, CGRect *out) {
    if (!before || !after || !out || count <= 0 || threshold >= 255) return false;
    intptr_t left = ECUGridColumns, top = count, right = -1, bottom = -1;
    auto changed = [&](intptr_t i) {
        const auto row = i / ECUGridColumns, col = i % ECUGridColumns;
        left = std::min(left, col);
        right = std::max(right, col);
        top = std::min(top, row);
        bottom = row;
    };
    intptr_t i = 0;
#if defined(__ARM_NEON)
    if (count == ECUGridColumns * ECUGridRows) {
        // Reduce once by row and once by column. A full-screen change and a
        // one-pixel edit cost about the same, without branching per changed pixel.
        static_assert(ECUGridColumns % 16 == 0);
        constexpr int blocks = ECUGridColumns / 16;
        uint8x16_t columns[blocks]{};
        for (int row = 0; row < ECUGridRows; ++row) {
            uint8x16_t maximum = vdupq_n_u8(0);
            for (int block = 0; block < blocks; ++block, i += 16) {
                const auto diff = vabdq_u8(vld1q_u8(before + i), vld1q_u8(after + i));
                maximum = vmaxq_u8(maximum, diff);
                columns[block] = vmaxq_u8(columns[block], diff);
            }
            if (vmaxvq_u8(maximum) > threshold) {
                top = std::min<intptr_t>(top, row);
                bottom = row;
            }
        }
        if (bottom < 0) return false;
        for (int block = 0; block < blocks; ++block) {
            if (vmaxvq_u8(columns[block]) <= threshold) continue;
            uint8_t lanes[16];
            vst1q_u8(lanes, columns[block]);
            for (int lane = 0; lane < 16; ++lane) {
                if (lanes[lane] <= threshold) continue;
                right = 16 * block + lane;
                left = std::min(left, right);
            }
        }
    }
#endif
    for (; i < count; ++i) {
        if (std::abs(after[i] - before[i]) > threshold) changed(i);
    }
    if (right < 0) return false;
    const double cw = static_cast<double>(width) / static_cast<double>(ECUGridColumns);
    const double rh = static_cast<double>(height) / static_cast<double>(ECUGridRows);
    const double x = std::trunc(left * cw), y = std::trunc(top * rh);
    *out = CGRectMake(x, y, std::trunc((right + 1) * cw) - x, std::trunc((bottom + 1) * rh) - y);
    return true;
}
