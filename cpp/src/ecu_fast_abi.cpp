#include "ecu_fast.hpp"

#include <cstdlib>
#include <cstring>

extern "C" {

bool cua_crop_png_b64(const uint8_t* jpeg_data, size_t jpeg_size, int x, int y, int w, int h,
                      char** out_b64, int* out_w, int* out_h) {
    if (!out_b64 || !out_w || !out_h) return false;
    *out_b64 = nullptr;
    *out_w = 0;
    *out_h = 0;
    auto res = ecu::fast::crop_png_base64(jpeg_data, jpeg_size, x, y, w, h);
    if (!res) return false;
    char* buf = static_cast<char*>(std::malloc(res->png_base64.size() + 1));
    if (!buf) return false;
    std::memcpy(buf, res->png_base64.data(), res->png_base64.size());
    buf[res->png_base64.size()] = '\0';
    *out_b64 = buf;
    *out_w = res->width;
    *out_h = res->height;
    return true;
}

void cua_free_str(char* ptr) {
    std::free(ptr);
}

bool cua_region_changed(const uint8_t* jpeg_a, size_t size_a,
                        const uint8_t* jpeg_b, size_t size_b,
                        int x0, int y0, int x1, int y1) {
    return ecu::fast::crop_region_changed(jpeg_a, size_a, jpeg_b, size_b, x0, y0, x1, y1);
}

void cua_map_to_global(int shot_w, int shot_h, double dx, double dy, double dw, double dh,
                       double x, double y, double* out_gx, double* out_gy) {
    const auto pt = ecu::fast::map_to_global(shot_w, shot_h, {dx, dy, dw, dh}, x, y);
    if (out_gx) *out_gx = pt.first;
    if (out_gy) *out_gy = pt.second;
}

}  // extern "C"
