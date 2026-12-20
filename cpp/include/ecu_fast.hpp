#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ecu::fast {

struct CropPngResult {
    std::string png_base64;
    int width = 0;
    int height = 0;
};

struct DisplayGeometry {
    double x = 0.0;
    double y = 0.0;
    double width_pt = 0.0;
    double height_pt = 0.0;
};

/// Fast coordinate mapping matching `act/mapping.py` and `ArchiveCore/Mapping.swift`.
std::pair<double, double> map_to_global(int shot_w, int shot_h, const DisplayGeometry& d, double x, double y);

/// Crops `jpeg_bytes` to [x, y, w, h] using native CoreGraphics/ImageIO and encodes as PNG + Base64.
/// Returns std::nullopt if the cropped region is smaller than 2x2 or decoding fails.
std::optional<CropPngResult> crop_png_base64(const uint8_t* jpeg_data, size_t jpeg_size, int x, int y, int w, int h);

/// Compares cropped RGB pixel regions [x0, y0, x1, y1) between two JPEG buffers using native CoreGraphics.
/// Returns true if the pixels differ or if decoding fails (fail-safe).
bool crop_region_changed(const uint8_t* jpeg_a, size_t size_a,
                         const uint8_t* jpeg_b, size_t size_b,
                         int x0, int y0, int x1, int y1);

/// Fast base64 encoder.
std::string base64_encode(const uint8_t* data, size_t size);

}  // namespace ecu::fast
