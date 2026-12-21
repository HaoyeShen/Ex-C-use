#include "ecu_fast.hpp"

#ifndef _WIN32
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#endif
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

namespace ecu::fast {
#ifndef _WIN32
namespace {

template <typename T>
struct CFRef {
    T ptr = nullptr;
    CFRef() = default;
    explicit CFRef(T p) : ptr(p) {}
    ~CFRef() {
        if (ptr) CFRelease(ptr);
    }
    CFRef(const CFRef&) = delete;
    CFRef& operator=(const CFRef&) = delete;
    CFRef(CFRef&& other) noexcept : ptr(other.ptr) { other.ptr = nullptr; }
    CFRef& operator=(CFRef&& other) noexcept {
        if (this != &other) {
            if (ptr) CFRelease(ptr);
            ptr = other.ptr;
            other.ptr = nullptr;
        }
        return *this;
    }
    explicit operator bool() const { return ptr != nullptr; }
};

CFRef<CGImageRef> decode_jpeg(const uint8_t* data, size_t size) {
    if (!data || size == 0) return {};
    CFRef<CFDataRef> cf_data(CFDataCreateWithBytesNoCopy(kCFAllocatorDefault, data, static_cast<CFIndex>(size), kCFAllocatorNull));
    if (!cf_data) return {};
    CFRef<CGImageSourceRef> src(CGImageSourceCreateWithData(cf_data.ptr, nullptr));
    if (!src) return {};
    return CFRef<CGImageRef>(CGImageSourceCreateImageAtIndex(src.ptr, 0, nullptr));
}

bool render_rgb_crop(CGImageRef img, int x0, int y0, int w, int h, std::vector<uint8_t>& out_rgba) {
    if (!img || w <= 0 || h <= 0) return false;
    const int img_w = static_cast<int>(CGImageGetWidth(img));
    const int img_h = static_cast<int>(CGImageGetHeight(img));
    const int cx0 = std::max(0, x0);
    const int cy0 = std::max(0, y0);
    const int cx1 = std::min(img_w, x0 + w);
    const int cy1 = std::min(img_h, y0 + h);
    const int cw = cx1 - cx0;
    const int ch = cy1 - cy0;
    if (cw <= 0 || ch <= 0) {
        out_rgba.clear();
        return true;
    }
    CFRef<CGImageRef> sub(CGImageCreateWithImageInRect(img, CGRectMake(cx0, cy0, cw, ch)));
    if (!sub) return false;
    out_rgba.assign(static_cast<size_t>(cw) * static_cast<size_t>(ch) * 4, 0);
    CFRef<CGColorSpaceRef> cs(CGColorSpaceCreateDeviceRGB());
    if (!cs) return false;
    CFRef<CGContextRef> ctx(CGBitmapContextCreate(
        out_rgba.data(),
        static_cast<size_t>(cw),
        static_cast<size_t>(ch),
        8,
        static_cast<size_t>(cw) * 4,
        cs.ptr,
        static_cast<uint32_t>(kCGImageAlphaPremultipliedLast) | static_cast<uint32_t>(kCGBitmapByteOrder32Big)));
    if (!ctx) return false;
    CGContextDrawImage(ctx.ptr, CGRectMake(0, 0, cw, ch), sub.ptr);
    return true;
}

}  // namespace
#endif
std::pair<double, double> map_to_global(int shot_w, int shot_h, const DisplayGeometry& d, double x, double y) {
    const int sw = std::max(1, shot_w);
    const int sh = std::max(1, shot_h);
    const double cx = std::min(std::max(x, 0.0), static_cast<double>(sw - 1));
    const double cy = std::min(std::max(y, 0.0), static_cast<double>(sh - 1));
    const double gx = d.x + (cx + 0.5) * d.width_pt / static_cast<double>(sw);
    const double gy = d.y + (cy + 0.5) * d.height_pt / static_cast<double>(sh);
    return {std::round(gx * 10.0) / 10.0, std::round(gy * 10.0) / 10.0};
}

std::string base64_encode(const uint8_t* data, size_t size) {
    static constexpr char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((size + 2) / 3) * 4);
    size_t i = 0;
    while (i + 3 <= size) {
        const uint32_t v = (static_cast<uint32_t>(data[i]) << 16) |
                           (static_cast<uint32_t>(data[i + 1]) << 8) |
                           static_cast<uint32_t>(data[i + 2]);
        out.push_back(kTable[(v >> 18) & 0x3F]);
        out.push_back(kTable[(v >> 12) & 0x3F]);
        out.push_back(kTable[(v >> 6) & 0x3F]);
        out.push_back(kTable[v & 0x3F]);
        i += 3;
    }
    const size_t rem = size - i;
    if (rem == 1) {
        const uint32_t v = static_cast<uint32_t>(data[i]) << 16;
        out.push_back(kTable[(v >> 18) & 0x3F]);
        out.push_back(kTable[(v >> 12) & 0x3F]);
        out.push_back('=');
        out.push_back('=');
    } else if (rem == 2) {
        const uint32_t v = (static_cast<uint32_t>(data[i]) << 16) | (static_cast<uint32_t>(data[i + 1]) << 8);
        out.push_back(kTable[(v >> 18) & 0x3F]);
        out.push_back(kTable[(v >> 12) & 0x3F]);
        out.push_back(kTable[(v >> 6) & 0x3F]);
        out.push_back('=');
    }
    return out;
}

#ifndef _WIN32
std::optional<CropPngResult> crop_png_base64(const uint8_t* jpeg_data, size_t jpeg_size, int x, int y, int w, int h) {
    auto img = decode_jpeg(jpeg_data, jpeg_size);
    if (!img) return std::nullopt;

    const int img_w = static_cast<int>(CGImageGetWidth(img.ptr));
    const int img_h = static_cast<int>(CGImageGetHeight(img.ptr));
    const int x0 = std::max(0, x);
    const int y0 = std::max(0, y);
    const int x1 = std::min(img_w, x + w);
    const int y1 = std::min(img_h, y + h);
    const int cw = x1 - x0;
    const int ch = y1 - y0;
    if (cw < 2 || ch < 2) return std::nullopt;

    const CGRect crop_rect = CGRectMake(x0, y0, cw, ch);
    CFRef<CGImageRef> cropped(CGImageCreateWithImageInRect(img.ptr, crop_rect));
    if (!cropped) return std::nullopt;

    CFRef<CFMutableDataRef> png_data(CFDataCreateMutable(kCFAllocatorDefault, 0));
    if (!png_data) return std::nullopt;

    CFRef<CGImageDestinationRef> dest(CGImageDestinationCreateWithData(png_data.ptr, CFSTR("public.png"), 1, nullptr));
    if (!dest) return std::nullopt;

    CGImageDestinationAddImage(dest.ptr, cropped.ptr, nullptr);
    if (!CGImageDestinationFinalize(dest.ptr)) return std::nullopt;

    const uint8_t* bytes = CFDataGetBytePtr(png_data.ptr);
    const size_t len = static_cast<size_t>(CFDataGetLength(png_data.ptr));
    return CropPngResult{base64_encode(bytes, len), cw, ch};
}

bool crop_region_changed(const uint8_t* jpeg_a, size_t size_a,
                         const uint8_t* jpeg_b, size_t size_b,
                         int x0, int y0, int x1, int y1) {
    if (size_a == size_b && std::memcmp(jpeg_a, jpeg_b, size_a) == 0) return false;

    auto img_a = decode_jpeg(jpeg_a, size_a);
    auto img_b = decode_jpeg(jpeg_b, size_b);
    if (!img_a || !img_b) return true;

    const int w = std::max(1, x1 - x0);
    const int h = std::max(1, y1 - y0);
    std::vector<uint8_t> buf_a;
    std::vector<uint8_t> buf_b;
    if (!render_rgb_crop(img_a.ptr, x0, y0, w, h, buf_a)) return true;
    if (!render_rgb_crop(img_b.ptr, x0, y0, w, h, buf_b)) return true;
    return buf_a != buf_b;
}
#endif
}  // namespace ecu::fast
