#include "wpin_h264.hpp"

#ifdef _WIN32

#include <windows.h>
#include <icodecapi.h>
#include <codecapi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdio>
#include <cstring>
#include <limits>
#include <utility>

namespace wpin::client {
namespace {

using Microsoft::WRL::ComPtr;
using Bytes = std::span<const uint8_t>;
constexpr size_t kMaxAccessUnit = 16 * 1024 * 1024;
constexpr UINT32 kMaxWidth = 4096;
constexpr UINT32 kMaxHeight = 4096;
constexpr size_t kMaxPixels = 4096 * 2304;
constexpr auto kMaxTimestamp = std::numeric_limits<int64_t>::max() / 10;
constexpr auto kNoTime = int64_t{-1};
constexpr std::array<uint8_t, 4> kStartCode{0, 0, 0, 1};

// The names in codecapi.h map to library GUID exports on some SDKs.
template<class... Tail>
constexpr GUID codec_guid(unsigned long a, unsigned short b, unsigned short c, Tail... tail) {
    return {a, b, c, {static_cast<unsigned char>(tail)...}};
}

constexpr GUID kMicrosoftEncoder{0x6ca50344, 0x051a, 0x4ded, {0x97, 0x79, 0xa4, 0x33, 0x05, 0x16, 0x5e, 0x35}};
constexpr GUID kMicrosoftDecoder{0x62ce7e72, 0x4c71, 0x4d20, {0xb1, 0x5d, 0x45, 0x28, 0x31, 0xa8, 0x7d, 0x9d}};
constexpr GUID kLowLatency = codec_guid(STATIC_CODECAPI_AVLowLatencyMode);
constexpr GUID kForceKeyframe = codec_guid(STATIC_CODECAPI_AVEncVideoForceKeyFrame);
constexpr GUID kBFrames = codec_guid(STATIC_CODECAPI_AVEncMPVDefaultBPictureCount);
constexpr GUID kGop = codec_guid(STATIC_CODECAPI_AVEncMPVGOPSize);

bool dimensions_valid(int width, int height) {
    return width >= 16 && height >= 16 && !(width & 1) && !(height & 1) &&
        width <= static_cast<int>(kMaxWidth) && height <= static_cast<int>(kMaxHeight) &&
        static_cast<size_t>(width) * height <= kMaxPixels;
}

bool fail(std::string& error, const char* name, HRESULT hr = E_INVALIDARG) {
    char hex[16]{};
    std::snprintf(hex, sizeof(hex), "0x%08lX", static_cast<unsigned long>(static_cast<DWORD>(hr)));
    error = std::string(name) + " (" + hex + ")";
    return false;
}

HRESULT configure(ICodecAPI* codec, const GUID& property, UINT32 value, bool boolean = false) {
    if (!codec) return E_NOINTERFACE;
    VARIANT v{};
    if (boolean) {
        v.vt = VT_BOOL;
        v.boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
    } else {
        v.vt = VT_UI4;
        v.ulVal = value;
    }
    return codec->SetValue(&property, &v);
}

struct Transform {
    ComPtr<IMFTransform> mft;
    ComPtr<ICodecAPI> codec;
    bool mf = false;
    bool com = false;
    int width = 0, height = 0;
    int64_t base_time = kNoTime, last_input = kNoTime;

    ~Transform() { close(); }

    HRESULT create(const GUID& id, int w, int h) {
        const auto initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE) return initialized;
        com = SUCCEEDED(initialized);
        HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
        if (FAILED(hr)) return hr;
        mf = true;
        hr = CoCreateInstance(id, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(mft.GetAddressOf()));
        if (FAILED(hr)) return hr;
        mft.As(&codec);
        width = w;
        height = h;
        return S_OK;
    }

    HRESULT start() {
        const auto hr = mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        if (FAILED(hr)) return hr;
        return mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    }

    void close() {
        if (mft) {
            mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
            mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
        }
        codec.Reset();
        mft.Reset();
        if (mf) MFShutdown();
        if (com) CoUninitialize();
        mf = com = false;
        width = height = 0;
        base_time = last_input = kNoTime;
    }

    bool valid_timestamp(int64_t timestamp) const {
        return timestamp >= 0 && timestamp <= kMaxTimestamp && timestamp > last_input;
    }

    int64_t relative_ticks(int64_t timestamp) {
        if (base_time == kNoTime) base_time = timestamp;
        return (timestamp - base_time) * 10;
    }

    bool sample_time(IMFSample& sample, int64_t& timestamp) const {
        LONGLONG ticks = 0;
        if (base_time < 0 || FAILED(sample.GetSampleTime(&ticks)) || ticks < 0 ||
            ticks / 10 > kMaxTimestamp - base_time) return false;
        timestamp = base_time + ticks / 10;
        return true;
    }
};

HRESULT media_type(ComPtr<IMFMediaType>& type, const GUID& subtype, int width, int height, int fps) {
    HRESULT hr = MFCreateMediaType(type.GetAddressOf());
    if (SUCCEEDED(hr)) hr = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(hr)) hr = type->SetGUID(MF_MT_SUBTYPE, subtype);
    if (SUCCEEDED(hr)) hr = MFSetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, width, height);
    if (SUCCEEDED(hr) && fps > 0) hr = MFSetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, fps, 1);
    if (SUCCEEDED(hr)) hr = MFSetAttributeRatio(type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    if (SUCCEEDED(hr)) hr = type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    if (SUCCEEDED(hr)) hr = type->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    if (SUCCEEDED(hr)) hr = type->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT601);
    return hr;
}

HRESULT input_sample(IMFTransform& mft, Bytes bytes, int64_t ticks, int64_t duration, ComPtr<IMFSample>& sample) {
    MFT_INPUT_STREAM_INFO desc{};
    HRESULT hr = mft.GetInputStreamInfo(0, &desc);
    if (FAILED(hr)) return hr;
    if (desc.cbAlignment > 512) return E_INVALIDARG;
    const DWORD alignment = std::bit_ceil(std::max<DWORD>(desc.cbAlignment, 1)) - 1;
    ComPtr<IMFMediaBuffer> buffer;
    hr = MFCreateAlignedMemoryBuffer(static_cast<DWORD>(bytes.size()), alignment, buffer.GetAddressOf());
    if (FAILED(hr)) return hr;
    BYTE* memory = nullptr;
    hr = buffer->Lock(&memory, nullptr, nullptr);
    if (FAILED(hr)) return hr;
    std::memcpy(memory, bytes.data(), bytes.size());
    hr = buffer->Unlock();
    if (SUCCEEDED(hr)) hr = buffer->SetCurrentLength(static_cast<DWORD>(bytes.size()));
    if (SUCCEEDED(hr)) hr = MFCreateSample(sample.GetAddressOf());
    if (SUCCEEDED(hr)) hr = sample->AddBuffer(buffer.Get());
    if (SUCCEEDED(hr)) hr = sample->SetSampleTime(ticks);
    if (SUCCEEDED(hr) && duration > 0) hr = sample->SetSampleDuration(duration);
    return hr;
}

HRESULT output_sample(IMFTransform& mft, DWORD reserve, ComPtr<IMFSample>& sample) {
    MFT_OUTPUT_STREAM_INFO desc{};
    HRESULT hr = mft.GetOutputStreamInfo(0, &desc);
    if (FAILED(hr)) return hr;
    if (!(desc.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES))) {
        const DWORD capacity = std::max(desc.cbSize, reserve);
        if (!capacity || capacity > kMaxAccessUnit || desc.cbAlignment > 512) return E_INVALIDARG;
        const DWORD alignment = std::bit_ceil(std::max<DWORD>(desc.cbAlignment, 1)) - 1;
        ComPtr<IMFMediaBuffer> buffer;
        hr = MFCreateAlignedMemoryBuffer(capacity, alignment, buffer.GetAddressOf());
        if (SUCCEEDED(hr)) hr = MFCreateSample(sample.GetAddressOf());
        if (SUCCEEDED(hr)) hr = sample->AddBuffer(buffer.Get());
        if (FAILED(hr)) return hr;
    }
    MFT_OUTPUT_DATA_BUFFER data{};
    DWORD status = 0;
    data.pSample = sample.Get();
    hr = mft.ProcessOutput(0, 1, &data, &status);
    if (data.pEvents) data.pEvents->Release();
    if (data.pSample != sample.Get()) sample.Attach(data.pSample);
    if (FAILED(hr)) return hr;
    if (data.dwStatus == MFT_OUTPUT_DATA_BUFFER_NO_SAMPLE) sample.Reset();
    return S_OK;
}

class BufferLock {
public:
    ~BufferLock() { if (data) buffer->Unlock(); }

    HRESULT open(IMFSample& sample) {
        HRESULT hr = sample.ConvertToContiguousBuffer(buffer.GetAddressOf());
        if (SUCCEEDED(hr)) hr = buffer->Lock(&data, nullptr, &length);
        return hr;
    }

    Bytes bytes() const { return {data, length}; }

private:
    ComPtr<IMFMediaBuffer> buffer;
    BYTE* data = nullptr;
    DWORD length = 0;
};

uint8_t clamp_byte(int value) {
    return static_cast<uint8_t>(std::clamp(value, 0, 255));
}

void nv12_from_bgra(Bytes bgra, int width, int height, std::vector<uint8_t>& nv12) {
    const size_t luma_size = static_cast<size_t>(width) * height;
    nv12.resize(luma_size + luma_size / 2);
    auto* y_plane = nv12.data();
    auto* uv_plane = y_plane + luma_size;
    for (int y = 0; y < height; y += 2) {
        const auto row = static_cast<size_t>(y) * width;
        for (int x = 0; x < width; x += 2) {
            const size_t p = row + x;
            const auto y_value = [&](size_t i) {
                const auto* pixel = bgra.data() + i * 4;
                y_plane[i] = static_cast<uint8_t>(((66 * pixel[2] + 129 * pixel[1] + 25 * pixel[0] + 128) >> 8) + 16);
            };
            for (const auto i : {p, p + 1, p + width, p + width + 1}) y_value(i);
            const auto average = [&](size_t c) {
                return (bgra[p * 4 + c] + bgra[(p + 1) * 4 + c] +
                        bgra[(p + width) * 4 + c] + bgra[(p + width + 1) * 4 + c] + 2) / 4;
            };
            const int b = average(0), g = average(1), r = average(2);
            const auto chroma = row / 2 + x;
            uv_plane[chroma] = clamp_byte(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128);
            uv_plane[chroma + 1] = clamp_byte(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128);
        }
    }
}

struct Nal {
    Bytes bytes;
    int type() const { return bytes[0] & 31; }
};

size_t start_code(Bytes bytes, size_t from, size_t& length) {
    for (size_t offset = from; offset + 2 < bytes.size(); ++offset) {
        if (bytes[offset] || bytes[offset + 1]) continue;
        if (bytes[offset + 2] == 1) { length = 3; return offset; }
        if (offset + 3 < bytes.size() && !bytes[offset + 2] && bytes[offset + 3] == 1) {
            length = 4;
            return offset;
        }
    }
    return bytes.size();
}

bool parse_annex_b(Bytes bytes, std::vector<Nal>& nals) {
    if (bytes.empty() || bytes.size() > kMaxAccessUnit) return false;
    size_t prefix = 0;
    size_t offset = start_code(bytes, 0, prefix);
    if (offset > 3 || offset == bytes.size()) return false;
    if (std::any_of(bytes.begin(), bytes.begin() + offset, [](uint8_t value) { return value != 0; })) return false;
    while (offset < bytes.size()) {
        const size_t payload = offset + prefix;
        offset = start_code(bytes, payload, prefix);
        size_t end = offset;
        while (end > payload && bytes[end - 1] == 0) --end;
        if (end <= payload || bytes[payload] & 0x80u || (bytes[payload] & 31u) == 0 || nals.size() >= 1024) {
            return false;
        }
        nals.push_back({bytes.subspan(payload, end - payload)});
    }
    return !nals.empty();
}

void append_nal(std::vector<uint8_t>& bytes, Bytes nal) {
    bytes.insert(bytes.end(), kStartCode.begin(), kStartCode.end());
    bytes.insert(bytes.end(), nal.begin(), nal.end());
}

struct Layout {
    int width = 0, height = 0, x = 0, y = 0;
    bool operator==(const Layout&) const = default;
};

class SpsBits {
public:
    explicit SpsBits(Bytes ebsp) {
        size_t zeros = 0;
        for (const uint8_t byte : ebsp) {
            if (zeros == 2 && byte == 3) { zeros = 0; continue; }
            buffer.push_back(byte);
            zeros = byte ? 0 : zeros + 1;
        }
    }

    unsigned read(unsigned count) {
        unsigned value = 0;
        for (unsigned i = 0; i < count; ++i) {
            const auto offset = position++;
            if (offset / 8 >= buffer.size()) { ok = false; return 0; }
            value = (value << 1) | ((buffer[offset / 8] >> (7 - offset % 8)) & 1u);
        }
        return value;
    }

    unsigned ue() {
        unsigned zeroes = 0;
        while (!read(1) && ok) {
            if (++zeroes > 20) { ok = false; return 0; }
        }
        return ((1u << zeroes) - 1u) + read(zeroes);
    }

    void se() { ue(); }

    bool ok = true;

private:
    std::vector<uint8_t> buffer;
    size_t position = 0;
};

bool sequence_layout(Bytes nal, int width, int height, Layout& layout) {
    if (nal.size() < 5 || nal.size() > 4096) return false;
    SpsBits bits(nal.subspan(1));
    const auto profile = bits.read(8);
    if (profile != 66 && profile != 77 && profile != 88) return false;
    bits.read(8); // constraint flags
    bits.read(8); // level
    if (bits.ue() > 31 || bits.ue() > 12) return false;
    const unsigned order = bits.ue();
    if (order == 0 && bits.ue() > 12) return false;
    if (order == 1) {
        bits.read(1);
        bits.se();
        bits.se();
        const unsigned cycle = bits.ue();
        if (cycle > 255) return false;
        for (unsigned i = 0; i < cycle; ++i) bits.se();
    }
    if (order > 2 || bits.ue() > 16) return false;
    bits.read(1); // gaps_in_frame_num_value_allowed_flag
    const unsigned columns = bits.ue() + 1;
    const unsigned rows = bits.ue() + 1;
    if (!bits.read(1)) return false; // only progressive 4:2:0
    bits.read(1); // direct_8x8_inference_flag
    unsigned left = 0, right = 0, top = 0, bottom = 0;
    if (bits.read(1)) {
        left = bits.ue() * 2;
        right = bits.ue() * 2;
        top = bits.ue() * 2;
        bottom = bits.ue() * 2;
    }
    if (!bits.ok || columns > kMaxWidth / 16 || rows > kMaxHeight / 16) return false;
    const unsigned coded_width = columns * 16, coded_height = rows * 16;
    if (static_cast<size_t>(coded_width) * coded_height > kMaxPixels ||
        left + right >= coded_width || top + bottom >= coded_height ||
        coded_width - left - right != static_cast<unsigned>(width) ||
        coded_height - top - bottom != static_cast<unsigned>(height)) return false;
    layout = {static_cast<int>(coded_width), static_cast<int>(coded_height), static_cast<int>(left), static_cast<int>(top)};
    return true;
}

}  // namespace

struct H264Encoder::Impl {
    Transform transform;
    int64_t duration = 0;
    std::vector<uint8_t> input;
    std::vector<uint8_t> sps, pps;

    void parameters(const std::vector<Nal>& nals) {
        for (const auto nal : nals) {
            if (nal.type() == 7) sps.assign(nal.bytes.begin(), nal.bytes.end());
            if (nal.type() == 8) pps.assign(nal.bytes.begin(), nal.bytes.end());
        }
    }

    void media_parameters() {
        ComPtr<IMFMediaType> type;
        UINT32 length = 0;
        if (FAILED(transform.mft->GetOutputCurrentType(0, type.GetAddressOf())) ||
            FAILED(type->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &length)) ||
            !length || length > 8192) return;
        std::vector<uint8_t> header(length);
        if (FAILED(type->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, header.data(), length, nullptr))) return;
        std::vector<Nal> nals;
        if (parse_annex_b(header, nals)) parameters(nals);
    }

    HRESULT collect(std::vector<H264AccessUnit>& packets) {
        for (int i = 0; i < 16; ++i) {
            ComPtr<IMFSample> sample;
            const auto pixels = static_cast<size_t>(transform.width) * transform.height;
            const auto reserve = static_cast<DWORD>(pixels * 3 / 2 + 64 * 1024);
            HRESULT hr = output_sample(*transform.mft.Get(), reserve, sample);
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return S_OK;
            if (FAILED(hr)) return hr;
            if (!sample) continue;
            BufferLock buffer;
            hr = buffer.open(*sample.Get());
            if (FAILED(hr)) return hr;
            std::vector<Nal> nals;
            if (!parse_annex_b(buffer.bytes(), nals)) return MF_E_INVALID_STREAM_DATA;
            parameters(nals);
            const bool vcl = std::any_of(nals.begin(), nals.end(), [](const Nal& n) {
                return n.type() >= 1 && n.type() <= 5;
            });
            if (!vcl) continue;
            H264AccessUnit packet;
            if (!transform.sample_time(*sample.Get(), packet.timestamp_us)) return MF_E_NO_SAMPLE_TIMESTAMP;
            packet.keyframe = std::any_of(nals.begin(), nals.end(), [](const Nal& n) { return n.type() == 5; });
            if (packet.keyframe) {
                if (sps.empty() || pps.empty()) media_parameters();
                if (sps.empty() || pps.empty()) return MF_E_INVALID_STREAM_DATA;
                for (const auto nal : nals) {
                    if (nal.type() == 9) append_nal(packet.annex_b, nal.bytes);
                }
                append_nal(packet.annex_b, sps);
                append_nal(packet.annex_b, pps);
            }
            for (const auto nal : nals) {
                if (packet.keyframe && (nal.type() == 7 || nal.type() == 8 || nal.type() == 9)) continue;
                append_nal(packet.annex_b, nal.bytes);
            }
            if (packet.annex_b.size() > kMaxAccessUnit) return MF_E_INVALID_STREAM_DATA;
            packets.push_back(std::move(packet));
        }
        return E_UNEXPECTED;
    }
};

H264Encoder::H264Encoder() = default;
H264Encoder::~H264Encoder() = default;

bool H264Encoder::open(int width, int height, int fps, int bitrate, std::string& error) {
    reset();
    error.clear();
    if (!dimensions_valid(width, height) || fps < 1 || fps > 60 || bitrate < 10000 || bitrate > 50'000'000) {
        return fail(error, "Invalid H.264 encoder settings");
    }

    auto impl = std::make_unique<Impl>();
    auto& transform = impl->transform;
    HRESULT hr = transform.create(kMicrosoftEncoder, width, height);
    if (FAILED(hr)) return fail(error, "Microsoft H.264 encoder is unavailable", hr);
    const HRESULT low_latency = configure(transform.codec.Get(), kLowLatency, 1, true);
    configure(transform.codec.Get(), kBFrames, 0);
    configure(transform.codec.Get(), kGop, static_cast<UINT32>(fps));

    ComPtr<IMFMediaType> output, input;
    hr = media_type(output, MFVideoFormat_H264, width, height, fps);
    if (SUCCEEDED(hr)) hr = output->SetUINT32(MF_MT_AVG_BITRATE, static_cast<UINT32>(bitrate));
    if (SUCCEEDED(hr)) hr = output->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Base);
    if (SUCCEEDED(hr)) hr = transform.mft->SetOutputType(0, output.Get(), 0);

    if (SUCCEEDED(hr)) hr = media_type(input, MFVideoFormat_NV12, width, height, fps);
    if (SUCCEEDED(hr)) hr = input->SetUINT32(MF_MT_DEFAULT_STRIDE, static_cast<UINT32>(width));
    if (SUCCEEDED(hr)) hr = transform.mft->SetInputType(0, input.Get(), 0);
    if (SUCCEEDED(hr) && FAILED(low_latency)) hr = configure(transform.codec.Get(), kLowLatency, 1, true);
    if (SUCCEEDED(hr)) hr = transform.start();
    if (FAILED(hr)) return fail(error, "Could not configure the low-latency H.264 encoder", hr);
    impl->duration = 10'000'000 / fps;
    impl_ = std::move(impl);
    return true;
}

bool H264Encoder::encode(Bytes bgra, int64_t timestamp_us, bool keyframe,
                         std::vector<H264AccessUnit>& packets, std::string& error) {
    packets.clear();
    error.clear();
    if (!impl_) return fail(error, "H.264 encoder is closed", MF_E_NOT_INITIALIZED);
    auto& transform = impl_->transform;
    if (!transform.valid_timestamp(timestamp_us) ||
        bgra.size() != static_cast<size_t>(transform.width) * transform.height * 4) {
        return fail(error, "Invalid BGRA frame size or timestamp");
    }

    nv12_from_bgra(bgra, transform.width, transform.height, impl_->input);
    ComPtr<IMFSample> sample;
    HRESULT hr = input_sample(*transform.mft.Get(), impl_->input, transform.relative_ticks(timestamp_us),
                              impl_->duration, sample);
    if (FAILED(hr)) return fail(error, "Could not prepare H.264 input", hr);
    if (keyframe) {
        hr = configure(transform.codec.Get(), kForceKeyframe, 1);
        if (FAILED(hr)) return fail(error, "Could not request an H.264 keyframe", hr);
    }

    hr = transform.mft->ProcessInput(0, sample.Get(), 0);
    if (hr == MF_E_NOTACCEPTING) {
        hr = impl_->collect(packets);
        if (SUCCEEDED(hr)) hr = transform.mft->ProcessInput(0, sample.Get(), 0);
    }
    if (SUCCEEDED(hr)) {
        transform.last_input = timestamp_us;
        hr = impl_->collect(packets);
    }
    if (FAILED(hr)) {
        packets.clear();
        reset();
        return fail(error, "H.264 encoding failed", hr);
    }
    return true;
}

void H264Encoder::reset() { impl_.reset(); }

struct H264Decoder::Impl {
    Transform transform;
    Layout sps_layout{};
    Layout output_layout{};
    size_t stride = 0;
    bool began = false;

    HRESULT choose_output(bool permit_placeholder) {
        for (DWORD i = 0; i < 32; ++i) {
            ComPtr<IMFMediaType> type;
            HRESULT hr = transform.mft->GetOutputAvailableType(0, i, type.GetAddressOf());
            if (FAILED(hr)) return hr;
            GUID subtype{};
            UINT32 width = 0, height = 0;
            if (FAILED(type->GetGUID(MF_MT_SUBTYPE, &subtype)) || subtype != MFVideoFormat_NV12 ||
                FAILED(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &width, &height)) ||
                width > kMaxWidth || height > kMaxHeight ||
                !dimensions_valid(static_cast<int>(width), static_cast<int>(height))) continue;

            Layout layout{static_cast<int>(width), static_cast<int>(height), 0, 0};
            if (layout.width == sps_layout.width && layout.height == sps_layout.height) {
                layout.x = sps_layout.x;
                layout.y = sps_layout.y;
            } else if (!permit_placeholder && (layout.width != transform.width || layout.height != transform.height)) {
                continue;
            }

            UINT32 reported_pitch = 0;
            const UINT32 pitch = SUCCEEDED(type->GetUINT32(MF_MT_DEFAULT_STRIDE, &reported_pitch))
                ? reported_pitch : width;
            if (pitch < width || pitch > kMaxWidth * 2 ||
                static_cast<size_t>(pitch) * height * 3 / 2 > kMaxAccessUnit) continue;
            hr = transform.mft->SetOutputType(0, type.Get(), 0);
            if (SUCCEEDED(hr)) {
                output_layout = layout;
                stride = pitch;
                return S_OK;
            }
        }
        return MF_E_INVALIDMEDIATYPE;
    }

    HRESULT convert_nv12(IMFSample& sample, H264DecodedFrame& frame) const {
        const auto& layout = output_layout;
        const int width = transform.width, height = transform.height;
        if (layout.width < layout.x + width || layout.height < layout.y + height) return MF_E_INVALID_STREAM_DATA;
        if ((layout.width != width || layout.height != height) &&
            (layout.width != sps_layout.width || layout.height != sps_layout.height)) return MF_E_INVALID_STREAM_DATA;

        ComPtr<IMFMediaBuffer> media;
        HRESULT hr = sample.ConvertToContiguousBuffer(media.GetAddressOf());
        if (FAILED(hr)) return hr;

        ComPtr<IMF2DBuffer> surface;
        std::vector<uint8_t> tight;
        BufferLock buffer;
        Bytes nv12;
        size_t pitch = stride;
        if (SUCCEEDED(media.As(&surface))) {
            DWORD length = 0;
            const size_t expected = static_cast<size_t>(layout.width) * layout.height * 3 / 2;
            hr = surface->GetContiguousLength(&length);
            if (FAILED(hr)) return hr;
            if (length != expected) return MF_E_INVALID_STREAM_DATA;
            tight.resize(length);
            hr = surface->ContiguousCopyTo(tight.data(), length);
            if (FAILED(hr)) return hr;
            nv12 = tight;
            pitch = static_cast<size_t>(layout.width);
        } else {
            hr = buffer.open(sample);
            if (FAILED(hr)) return hr;
            nv12 = buffer.bytes();
        }

        const size_t chroma = pitch * layout.height;
        if (nv12.size() < chroma + chroma / 2) return MF_E_INVALID_STREAM_DATA;
        frame.width = width;
        frame.height = height;
        frame.bgra.resize(static_cast<size_t>(width) * height * 4);
        for (int y = 0; y < height; ++y) {
            const auto source_y = static_cast<size_t>(y + layout.y);
            for (int x = 0; x < width; ++x) {
                const auto source_x = static_cast<size_t>(x + layout.x);
                const auto uv = chroma + pitch * (source_y / 2) + (source_x & ~size_t{1});
                const int luma = 298 * std::max(0, nv12[pitch * source_y + source_x] - 16);
                const int u = nv12[uv] - 128, v = nv12[uv + 1] - 128;
                auto* pixel = frame.bgra.data() + (static_cast<size_t>(y) * width + x) * 4;
                pixel[0] = clamp_byte((luma + 516 * u + 128) >> 8);
                pixel[1] = clamp_byte((luma - 100 * u - 208 * v + 128) >> 8);
                pixel[2] = clamp_byte((luma + 409 * v + 128) >> 8);
                pixel[3] = 255;
            }
        }
        return S_OK;
    }

    HRESULT collect(std::vector<H264DecodedFrame>& frames) {
        for (int i = 0; i < 16; ++i) {
            ComPtr<IMFSample> sample;
            const auto reserve = static_cast<DWORD>(stride * output_layout.height * 3 / 2);
            HRESULT hr = output_sample(*transform.mft.Get(), reserve, sample);
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return S_OK;
            if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
                hr = choose_output(false);
                if (FAILED(hr)) return hr;
                continue;
            }
            if (FAILED(hr)) return hr;
            if (!sample) continue;
            H264DecodedFrame frame;
            if (!transform.sample_time(*sample.Get(), frame.timestamp_us)) return MF_E_NO_SAMPLE_TIMESTAMP;
            hr = convert_nv12(*sample.Get(), frame);
            if (FAILED(hr)) return hr;
            frames.push_back(std::move(frame));
        }
        return E_UNEXPECTED;
    }
};

H264Decoder::H264Decoder() = default;
H264Decoder::~H264Decoder() = default;

bool H264Decoder::open(int width, int height, std::string& error) {
    reset();
    error.clear();
    if (!dimensions_valid(width, height)) return fail(error, "Invalid H.264 decoder dimensions");
    auto impl = std::make_unique<Impl>();
    auto& transform = impl->transform;
    HRESULT hr = transform.create(kMicrosoftDecoder, width, height);
    if (FAILED(hr)) return fail(error, "Microsoft H.264 decoder is unavailable", hr);
    const HRESULT low_latency = configure(transform.codec.Get(), kLowLatency, 1);
    ComPtr<IMFMediaType> input;
    hr = media_type(input, MFVideoFormat_H264, width, height, 0);
    if (SUCCEEDED(hr)) hr = input->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_MixedInterlaceOrProgressive);
    if (SUCCEEDED(hr)) hr = transform.mft->SetInputType(0, input.Get(), 0);
    if (SUCCEEDED(hr) && FAILED(low_latency)) hr = configure(transform.codec.Get(), kLowLatency, 1);
    if (SUCCEEDED(hr)) hr = impl->choose_output(true);
    if (SUCCEEDED(hr)) hr = transform.start();
    if (FAILED(hr)) return fail(error, "Could not configure the low-latency H.264 decoder", hr);
    impl_ = std::move(impl);
    return true;
}

bool H264Decoder::decode(Bytes annex_b, int64_t timestamp_us, std::vector<H264DecodedFrame>& frames,
                         std::string& error) {
    frames.clear();
    error.clear();
    if (!impl_) return fail(error, "H.264 decoder is closed", MF_E_NOT_INITIALIZED);
    auto& transform = impl_->transform;
    std::vector<Nal> nals;
    if (!transform.valid_timestamp(timestamp_us) || !parse_annex_b(annex_b, nals)) {
        return fail(error, "Invalid Annex B access unit or timestamp");
    }

    bool idr = false, sps = false, pps = false, vcl = false;
    auto layout = impl_->sps_layout;
    for (const auto nal : nals) {
        idr |= nal.type() == 5;
        vcl |= nal.type() == 1 || nal.type() == 5;
        pps |= nal.type() == 8;
        if (nal.type() != 7) continue;
        Layout sequence;
        if (!sequence_layout(nal.bytes, transform.width, transform.height, sequence) ||
            (layout.width && sequence != layout)) return fail(error, "Unexpected H.264 sequence size or layout");
        sps = true;
        layout = sequence;
    }
    if (!vcl || (!impl_->began && !(idr && sps && pps))) {
        return fail(error, "H.264 stream requires an initial IDR with SPS and PPS");
    }
    impl_->sps_layout = layout;

    ComPtr<IMFSample> sample;
    HRESULT hr = input_sample(*transform.mft.Get(), annex_b, transform.relative_ticks(timestamp_us), 0, sample);
    if (FAILED(hr)) return fail(error, "Could not prepare H.264 decoder input", hr);
    if (idr) sample->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
    hr = transform.mft->ProcessInput(0, sample.Get(), 0);
    if (hr == MF_E_NOTACCEPTING) {
        hr = impl_->collect(frames);
        if (SUCCEEDED(hr)) hr = transform.mft->ProcessInput(0, sample.Get(), 0);
    }
    if (SUCCEEDED(hr)) {
        transform.last_input = timestamp_us;
        impl_->began = true;
        hr = impl_->collect(frames);
    }
    if (FAILED(hr)) {
        frames.clear();
        reset();
        return fail(error, "H.264 decoding failed", hr);
    }
    return true;
}

void H264Decoder::reset() { impl_.reset(); }

}  // namespace wpin::client

#endif
