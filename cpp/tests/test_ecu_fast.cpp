#include "ecu_fast.hpp"

#ifdef _WIN32
#include "ecu_wic.hpp"
#else
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#endif
#include <cassert>
#include <cmath>
#include <iostream>
#include <vector>

namespace {

std::vector<uint8_t> make_test_jpeg(int w, int h, uint8_t r, uint8_t g, uint8_t b, int box_x = -1, int box_y = -1) {
#ifdef _WIN32
    std::vector<uint8_t> pixels(static_cast<size_t>(w) * h * 3);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t i = (static_cast<size_t>(y) * w + x) * 3;
            const bool box = box_x >= 0 && x >= box_x && x < box_x + 12 && y >= box_y && y < box_y + 12;
            pixels[i] = box ? 220 : b;
            pixels[i + 1] = box ? 210 : g;
            pixels[i + 2] = box ? 200 : r;
        }
    }
    return ecu::win::encode_jpeg(pixels, w, h);
#else
    std::vector<uint8_t> rgba(static_cast<size_t>(w) * static_cast<size_t>(h) * 4, 255);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4;
            const bool in_box = box_x >= 0 && x >= box_x && x < box_x + 12 && y >= box_y && y < box_y + 12;
            rgba[idx + 0] = in_box ? 255 : r;
            rgba[idx + 1] = in_box ? 255 : g;
            rgba[idx + 2] = in_box ? 255 : b;
            rgba[idx + 3] = 255;
        }
    }
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(rgba.data(), w, h, 8, w * 4, cs,
                                             static_cast<uint32_t>(kCGImageAlphaPremultipliedLast) | static_cast<uint32_t>(kCGBitmapByteOrder32Big));
    CGImageRef img = CGBitmapContextCreateImage(ctx);
    CFMutableDataRef data = CFDataCreateMutable(kCFAllocatorDefault, 0);
    CGImageDestinationRef dest = CGImageDestinationCreateWithData(data, CFSTR("public.jpeg"), 1, nullptr);
    CGImageDestinationAddImage(dest, img, nullptr);
    CGImageDestinationFinalize(dest);
    std::vector<uint8_t> out(CFDataGetBytePtr(data), CFDataGetBytePtr(data) + CFDataGetLength(data));
    CFRelease(dest);
    CFRelease(data);
    CGImageRelease(img);
    CGContextRelease(ctx);
    CGColorSpaceRelease(cs);
    return out;
#endif
}

}  // namespace

int main() {
    const auto g = ecu::fast::map_to_global(1280, 800, {0, 0, 1440, 900}, 100, 200);
    assert(std::abs(g.first - 113.1) < 0.05);
    assert(std::abs(g.second - 225.6) < 0.05);

    const std::string b64 = ecu::fast::base64_encode(reinterpret_cast<const uint8_t*>("abc"), 3);
    assert(b64 == "YWJj");
    assert(ecu::fast::base64_encode(nullptr, 0).empty());
    const auto* text = reinterpret_cast<const uint8_t*>("foobar");
    const char* prefixes[] = {"", "Zg==", "Zm8=", "Zm9v", "Zm9vYg==", "Zm9vYmE=", "Zm9vYmFy"};
    for (size_t n = 0; n <= 6; ++n) assert(ecu::fast::base64_encode(text, n) == prefixes[n]);
    const uint8_t binary[] = {0xfb, 0xff, 0xff, 0, 0};
    assert(ecu::fast::base64_encode(binary, 5) == "+///AAA=");
    const std::vector<uint8_t> large(3 * 1024 * 1024 + 1, 0xff);
    assert(ecu::fast::base64_encode(large.data(), large.size()) == std::string(4 * 1024 * 1024, '/') + "/w==");

    const auto j1 = make_test_jpeg(160, 120, 20, 40, 80, 20, 20);
    const auto j2 = make_test_jpeg(160, 120, 20, 40, 80, 100, 80);

    const auto cropped = ecu::fast::crop_png_base64(j1.data(), j1.size(), 10, 10, 40, 30);
    assert(cropped.has_value());
    assert(cropped->width == 40 && cropped->height == 30);
    assert(!cropped->png_base64.empty());

    assert(!ecu::fast::crop_png_base64(j1.data(), j1.size(), 159, 10, 10, 10).has_value());
    assert(!ecu::fast::crop_region_changed(j1.data(), j1.size(), j1.data(), j1.size(), 0, 0, 40, 40));
    assert(ecu::fast::crop_region_changed(j1.data(), j1.size(), j2.data(), j2.size(), 16, 16, 36, 36));
    assert(!ecu::fast::crop_region_changed(j1.data(), j1.size(), j2.data(), j2.size(), 50, 50, 70, 70));

    std::cout << "PASS test_ecu_fast (all assertions passed)\n";
    return 0;
}
