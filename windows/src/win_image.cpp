#include "ecu_win.hpp"
#include "ecu_fast.hpp"
#include "ecu_wic.hpp"
#include <wincodec.h>
#include <algorithm>
#include <limits>

namespace ecu {
namespace {
template <class T> struct Com {
    T* ptr = nullptr;
    Com() = default;
    ~Com() { if (ptr) ptr->Release(); }
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    T* operator->() const { return ptr; }
};
struct Apartment {
    const HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~Apartment() { if (SUCCEEDED(result)) CoUninitialize(); }
};
struct Codec {
    Apartment com;
    Com<IWICImagingFactory> factory;
    bool ready() {
        return (SUCCEEDED(com.result) || com.result == RPC_E_CHANGED_MODE) &&
               SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                          IID_PPV_ARGS(&factory.ptr)));
    }
};
bool valid_dimensions(int64_t w, int64_t h) {
    return w > 0 && h > 0 && w <= 16384 && h <= 16384 && w * h <= 64 * 1024 * 1024;
}
struct Region {
    int width = 0, height = 0;
    std::vector<uint8_t> bgr;
    bool operator==(const Region&) const = default;
};

std::optional<Region> decode(Codec& ctx, const uint8_t* bytes, size_t count,
                             int64_t x0, int64_t y0, int64_t x1, int64_t y1) {
    if (!bytes || count == 0 || count > 16 * 1024 * 1024) return {};
    Com<IWICStream> stream;
    Com<IWICBitmapDecoder> decoder;
    Com<IWICBitmapFrameDecode> frame;
    Com<IWICFormatConverter> convert;
    UINT width = 0, height = 0;
    if (FAILED(ctx.factory->CreateStream(&stream.ptr)) ||
        FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(bytes), static_cast<DWORD>(count))) ||
        FAILED(ctx.factory->CreateDecoder(GUID_ContainerFormatJpeg, &GUID_VendorMicrosoft, &decoder.ptr)) ||
        FAILED(decoder->Initialize(stream.ptr, WICDecodeMetadataCacheOnDemand)) ||
        FAILED(decoder->GetFrame(0, &frame.ptr)) || FAILED(frame->GetSize(&width, &height)) ||
        !valid_dimensions(width, height)) return {};
    x0 = std::max<int64_t>(0, x0);
    y0 = std::max<int64_t>(0, y0);
    x1 = std::min<int64_t>(width, x1);
    y1 = std::min<int64_t>(height, y1);
    if (!valid_dimensions(x1 - x0, y1 - y0)) return {};
    WICRect rect{static_cast<INT>(x0), static_cast<INT>(y0),
                 static_cast<INT>(x1 - x0), static_cast<INT>(y1 - y0)};
    if (FAILED(ctx.factory->CreateFormatConverter(&convert.ptr)) ||
        FAILED(convert->Initialize(frame.ptr, GUID_WICPixelFormat24bppBGR, WICBitmapDitherTypeNone,
                                   nullptr, 0.0, WICBitmapPaletteTypeCustom))) return {};
    const UINT stride = static_cast<UINT>(rect.Width) * 3;
    const UINT length = stride * static_cast<UINT>(rect.Height);
    Region region{rect.Width, rect.Height, std::vector<uint8_t>(length)};
    if (FAILED(convert->CopyPixels(&rect, stride, length, region.bgr.data()))) return {};
    return region;
}

std::vector<uint8_t> encode(Codec& ctx, REFGUID format, std::span<const uint8_t> bgr, int w, int h) {
    if (!valid_dimensions(w, h) || bgr.size() != static_cast<size_t>(w) * h * 3) return {};
    Com<IStream> stream;
    Com<IWICBitmapEncoder> encoder;
    Com<IWICBitmapFrameEncode> frame;
    auto pixels = GUID_WICPixelFormat24bppBGR;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream.ptr)) ||
        FAILED(ctx.factory->CreateEncoder(format, &GUID_VendorMicrosoft, &encoder.ptr)) ||
        FAILED(encoder->Initialize(stream.ptr, WICBitmapEncoderNoCache)) ||
        FAILED(encoder->CreateNewFrame(&frame.ptr, nullptr)) ||
        FAILED(frame->Initialize(nullptr)) || FAILED(frame->SetSize(w, h)) ||
        FAILED(frame->SetPixelFormat(&pixels)) || !IsEqualGUID(pixels, GUID_WICPixelFormat24bppBGR) ||
        FAILED(frame->WritePixels(h, static_cast<UINT>(w) * 3, static_cast<UINT>(bgr.size()),
                                  const_cast<BYTE*>(bgr.data()))) ||
        FAILED(frame->Commit()) || FAILED(encoder->Commit())) return {};
    STATSTG stat{};
    if (FAILED(stream->Stat(&stat, STATFLAG_NONAME)) || stat.cbSize.QuadPart > 256 * 1024 * 1024 ||
        FAILED(stream->Seek(LARGE_INTEGER{}, STREAM_SEEK_SET, nullptr))) return {};
    std::vector<uint8_t> data(static_cast<size_t>(stat.cbSize.QuadPart));
    ULONG read = 0;
    if (FAILED(stream->Read(data.data(), static_cast<ULONG>(data.size()), &read)) || read != data.size()) return {};
    return data;
}
}  // namespace

namespace win {
std::vector<uint8_t> encode_jpeg(std::span<const uint8_t> bgr, int width, int height) {
    Codec ctx;
    if (!ctx.ready()) return {};
    return encode(ctx, GUID_ContainerFormatJpeg, bgr, width, height);
}
}  // namespace win

namespace fast {
std::optional<CropPngResult> crop_png_base64(const uint8_t* bytes, size_t n, int x, int y, int w, int h) {
    Codec ctx;
    if (!ctx.ready()) return {};
    auto image = decode(ctx, bytes, n, x, y, int64_t{x} + w, int64_t{y} + h);
    if (!image || image->width < 2 || image->height < 2) return {};
    auto result = encode(ctx, GUID_ContainerFormatPng, image->bgr, image->width, image->height);
    if (result.empty()) return {};
    return CropPngResult{base64_encode(result.data(), result.size()), image->width, image->height};
}

bool crop_region_changed(const uint8_t* a, size_t size_a, const uint8_t* b, size_t size_b,
                         int x0, int y0, int x1, int y1) {
    Codec ctx;
    if (!ctx.ready()) return true;
    const auto first = decode(ctx, a, size_a, x0, y0, x1, y1);
    if (!first) return true;
    const auto second = decode(ctx, b, size_b, x0, y0, x1, y1);
    return !second || *first != *second;
}
}  // namespace fast
}  // namespace ecu
