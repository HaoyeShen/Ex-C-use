#include "wpingfx.hpp"

#ifdef _WIN32

#include <d2d1.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dwrite.h>
#include <dxgi1_3.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <tuple>
#include <unordered_map>

#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#endif

using Microsoft::WRL::ComPtr;

namespace wpin::gfx {
namespace {

constexpr double kPi = 3.14159265358979323846;

double qpc_us() {
    static const double inv_freq = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f.QuadPart > 0 ? 1e6 / static_cast<double>(f.QuadPart) : 0.0;
    }();
    LARGE_INTEGER t{};
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) * inv_freq;
}

std::wstring to_wide(std::string_view s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

inline uint8_t to_u8(float v) {
    return static_cast<uint8_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
}

inline float smoothstep(float e0, float e1, float x) {
    const float t = std::clamp((x - e0) / std::max(1e-6f, e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

inline float sd_rounded_box(float px, float py, float cx, float cy, float hx, float hy, float r) {
    const float dx = std::fabs(px - cx) - hx + r;
    const float dy = std::fabs(py - cy) - hy + r;
    if (std::min(dx, dy) <= 0.0f) return std::max(dx, dy) - r;
    return std::sqrt(dx * dx + dy * dy) - r;
}

inline float sd_segment(float px, float py, float ax, float ay, float bx, float by) {
    const float pax = px - ax, pay = py - ay;
    const float bax = bx - ax, bay = by - ay;
    const float denom = bax * bax + bay * bay;
    const float h = denom > 1e-6f ? std::clamp((pax * bax + pay * bay) / denom, 0.0f, 1.0f) : 0.0f;
    const float dx = pax - bax * h;
    const float dy = pay - bay * h;
    return std::sqrt(dx * dx + dy * dy);
}

inline Color lerp(const Color& a, const Color& b, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
}

// Blend straight-alpha src onto premultiplied BGRA8 buffer.
inline void blend_px(uint8_t* dst, float sr, float sg, float sb, float sa) {
    if (sa <= 0.001f) return;
    if (sa == 1.0f) {
        dst[0] = to_u8(sb);
        dst[1] = to_u8(sg);
        dst[2] = to_u8(sr);
        dst[3] = 255;
        return;
    }
    const float inv = 1.0f - sa;
    const float db = dst[0] / 255.0f;
    const float dg = dst[1] / 255.0f;
    const float dr = dst[2] / 255.0f;
    const float da = dst[3] / 255.0f;
    dst[0] = to_u8(sb * sa + db * inv);
    dst[1] = to_u8(sg * sa + dg * inv);
    dst[2] = to_u8(sr * sa + dr * inv);
    dst[3] = to_u8(sa + da * inv);
}

// Composite a constant premultiplied BGRA color over the interior of a rounded shape.
void blend_span(uint8_t* dst, int count, uint32_t b, uint32_t g, uint32_t r, uint32_t a) {
    const uint32_t inverse = 255 - a;
#if defined(__SSE2__) || defined(_M_X64)
    const auto lo = _mm_setzero_si128();
    const auto src = _mm_set_epi16(a, r, g, b, a, r, g, b);
    const auto inv = _mm_set1_epi16(static_cast<short>(inverse));
    const auto one = _mm_set1_epi16(1);
    for (; count >= 4; dst += 16, count -= 4) {
        const auto data = _mm_loadu_si128(reinterpret_cast<const __m128i*>(dst));
        const auto low_product = _mm_mullo_epi16(_mm_unpacklo_epi8(data, lo), inv);
        const auto high_product = _mm_mullo_epi16(_mm_unpackhi_epi8(data, lo), inv);
        // For an unsigned byte product n, (n + 1 + (n >> 8)) >> 8 gives floor(n / 255).
        const auto low = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(low_product, one),
                                                      _mm_srli_epi16(low_product, 8)), 8);
        const auto high = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(high_product, one),
                                                       _mm_srli_epi16(high_product, 8)), 8);
        const auto out = _mm_packus_epi16(_mm_add_epi16(src, low), _mm_add_epi16(src, high));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst), out);
    }
#endif
    for (; count > 0; dst += 4, --count) {
        dst[0] = static_cast<uint8_t>(std::min(255u, b + dst[0] * inverse / 255u));
        dst[1] = static_cast<uint8_t>(std::min(255u, g + dst[1] * inverse / 255u));
        dst[2] = static_cast<uint8_t>(std::min(255u, r + dst[2] * inverse / 255u));
        dst[3] = static_cast<uint8_t>(std::min(255u, a + dst[3] * inverse / 255u));
    }
}

// Minimal HLSL SM 4.0 uber-shader for D3D11 quad presentation & SDF liquid glass compositing.
constexpr const char* kUberShaderHLSL = R"(
Texture2D tex0 : register(t0);
SamplerState samp0 : register(s0);

struct VSOut {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

VSOut VSMain(uint id : SV_VertexID) {
    VSOut o;
    float2 p = float2((id == 2) ? 3.0 : -1.0, (id == 1) ? 3.0 : -1.0);
    o.pos = float4(p, 0.0, 1.0);
    o.uv  = float2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5);
    return o;
}

float4 PSMain(VSOut i) : SV_TARGET {
    float4 c = tex0.Sample(samp0, i.uv);
    return c;
}
)";

// Dynamic loader for D3DCompile (prefers 47 -> 46 -> 43 so Server 2012 R2 & Win11 both work).
using PFN_D3DCompileFn = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR,
                                          LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
PFN_D3DCompileFn load_d3d_compile() {
    static PFN_D3DCompileFn fn = []() -> PFN_D3DCompileFn {
        for (const wchar_t* dll : {L"d3dcompiler_47.dll", L"d3dcompiler_46.dll", L"d3dcompiler_43.dll"}) {
            if (HMODULE m = LoadLibraryW(dll)) {
                if (auto p = reinterpret_cast<PFN_D3DCompileFn>(GetProcAddress(m, "D3DCompile"))) return p;
            }
        }
        return nullptr;
    }();
    return fn;
}

// Dynamic loader for SetWindowDisplayAffinity (WDA_EXCLUDEFROMCAPTURE is Win10 2004+).
using PFN_SetAffinityFn = BOOL(WINAPI*)(HWND, DWORD);

struct CachedTextBitmap {
    int x = 0, y = 0, w = 0, h = 0;
    std::vector<uint8_t> coverage;
    uint64_t last_use = 0;
};

struct TextKey {
    std::string text;
    float size;
    int weight;
    int align;
    float max_w;
    int box_h;
    bool wrap;
    bool ellipsis;
    bool operator==(const TextKey&) const = default;
};

struct TextKeyHasher {
    size_t operator()(const TextKey& k) const {
        size_t h = std::hash<std::string>{}(k.text);
        h ^= std::hash<float>{}(k.size) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= std::hash<float>{}(k.max_w) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= std::hash<int>{}(k.weight * 31 + k.align * 7 + k.box_h) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= (k.wrap ? 1 : 0) | (k.ellipsis ? 2 : 0);
        return h;
    }
};

// WIC surfaces operate in physical pixels. Use 96 DPI so the caller's scale is applied once.
D2D1_RENDER_TARGET_PROPERTIES wic_target_properties() {
    return D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
}

// Shared per-process factories released automatically before CoUninitialize().
struct SharedGfxFactories {
    ComPtr<IDWriteFactory> dw;
    ComPtr<ID2D1Factory> d2d;
    ComPtr<IWICImagingFactory> wic;
};

std::shared_ptr<SharedGfxFactories> acquire_shared_factories() {
    static std::mutex mu;
    static std::weak_ptr<SharedGfxFactories> weak;
    std::lock_guard lock(mu);
    if (auto sp = weak.lock()) return sp;
    auto sp = std::make_shared<SharedGfxFactories>();
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                        reinterpret_cast<IUnknown**>(sp->dw.GetAddressOf()));
    D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, sp->d2d.GetAddressOf());
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(sp->wic.GetAddressOf()));
    weak = sp;
    return sp;
}

// Rasterizes UTF-8 text with DirectWrite and caches the occupied glyph coverage.
class TextRasterizer {
public:
    TextRasterizer() {
        com_initialized_ = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
        shared_ = acquire_shared_factories();
        if (shared_) {
            dw_ = shared_->dw;
            d2d_ = shared_->d2d;
            wic_ = shared_->wic;
        }
    }

    ~TextRasterizer() {
        reset_target();
        formats_.clear();
        wic_.Reset();
        d2d_.Reset();
        dw_.Reset();
        shared_.reset();
        if (com_initialized_) CoUninitialize();
    }

    ID2D1Factory* d2d() const { return d2d_.Get(); }
    IWICImagingFactory* wic() const { return wic_.Get(); }

    TextMetrics measure(std::string_view utf8, float font_size, int weight, float max_width) {
        if (!dw_ || utf8.empty()) return {static_cast<float>(utf8.size()) * font_size * 0.55f, font_size * 1.35f};
        const bool wrap = max_width > 0.0f;
        const float mw = wrap ? max_width : 4096.0f;
        TextKey key{std::string(utf8), font_size, weight, 0, mw, 0, wrap, false};
        if (auto it = metrics_.find(key); it != metrics_.end()) return it->second;
        auto* fmt = format(font_size, weight, 0, wrap);
        if (!fmt) return {0, font_size * 1.35f};
        const std::wstring w = to_wide(utf8);
        ComPtr<IDWriteTextLayout> layout;
        if (FAILED(dw_->CreateTextLayout(w.c_str(), static_cast<UINT32>(w.size()), fmt->text.Get(), mw, 4096.0f,
                                         layout.GetAddressOf()))) {
            return {0, font_size * 1.35f};
        }
        DWRITE_TEXT_METRICS tm{};
        if (FAILED(layout->GetMetrics(&tm))) return {0, font_size * 1.35f};
        if (metrics_.size() >= 256) metrics_.clear();
        return metrics_.emplace(std::move(key), TextMetrics{tm.widthIncludingTrailingWhitespace, tm.height})
            .first->second;
    }

    const CachedTextBitmap* rasterize(std::string_view utf8, float font_size, int weight, int align, int box_w,
                                      int box_h, bool wrap, bool ellipsis) {
        if (!dw_ || !d2d_ || !wic_ || utf8.empty() || box_w <= 0 || box_h <= 0) return nullptr;
        TextKey key{std::string(utf8), font_size, weight, align, static_cast<float>(box_w), box_h, wrap, ellipsis};
        ++clock_;
        if (auto it = masks_.find(key); it != masks_.end()) {
            it->second.last_use = clock_;
            return &it->second;
        }

        auto* fmt = format(font_size, weight, align, wrap);
        if (!fmt || !ensure_target(box_w, box_h)) return nullptr;
        const std::wstring w = to_wide(utf8);
        ComPtr<IDWriteTextLayout> layout;
        if (FAILED(dw_->CreateTextLayout(w.c_str(), static_cast<UINT32>(w.size()), fmt->text.Get(), key.max_w,
                                         static_cast<float>(box_h), layout.GetAddressOf()))) {
            return nullptr;
        }
        if (ellipsis) {
            const DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            if (!fmt->ellipsis) dw_->CreateEllipsisTrimmingSign(fmt->text.Get(), fmt->ellipsis.GetAddressOf());
            if (fmt->ellipsis) layout->SetTrimming(&trim, fmt->ellipsis.Get());
        }

        target_->BeginDraw();
        target_->PushAxisAlignedClip(D2D1::RectF(0, 0, key.max_w, static_cast<float>(box_h)),
                                     D2D1_ANTIALIAS_MODE_ALIASED);
        target_->Clear(D2D1::ColorF(0, 0, 0, 0));
        target_->DrawTextLayout(D2D1::Point2F(0, 0), layout.Get(), brush_.Get(),
                                D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
        target_->PopAxisAlignedClip();
        if (FAILED(target_->EndDraw())) {
            reset_target();
            return nullptr;
        }

        const WICRect box{0, 0, box_w, box_h};
        ComPtr<IWICBitmapLock> lock;
        UINT stride = 0;
        UINT bytes = 0;
        BYTE* data = nullptr;
        if (FAILED(bitmap_->Lock(&box, WICBitmapLockRead, lock.GetAddressOf())) ||
            FAILED(lock->GetStride(&stride)) || FAILED(lock->GetDataPointer(&bytes, &data))) {
            return nullptr;
        }
        int left = box_w, top = box_h, right = 0, bottom = 0;
        for (int y = 0; y < box_h; ++y) {
            const auto* row = data + static_cast<size_t>(y) * stride;
            for (int x = 0; x < box_w; ++x) {
                if (!row[x * 4 + 3]) continue;
                left = std::min(left, x);
                top = std::min(top, y);
                right = std::max(right, x + 1);
                bottom = y + 1;
            }
        }
        CachedTextBitmap out;
        out.last_use = clock_;
        if (left < right) {
            out.x = left;
            out.y = top;
            out.w = right - left;
            out.h = bottom - top;
            out.coverage.resize(static_cast<size_t>(out.w) * out.h);
            for (int y = 0; y < out.h; ++y) {
                const auto* row = data + static_cast<size_t>(y + top) * stride + left * 4;
                auto* coverage = out.coverage.data() + static_cast<size_t>(y) * out.w;
                for (int x = 0; x < out.w; ++x) coverage[x] = row[x * 4 + 3];
            }
        }
        if (masks_.size() >= 256) {
            auto oldest = std::min_element(masks_.begin(), masks_.end(), [](const auto& a, const auto& b) {
                return a.second.last_use < b.second.last_use;
            });
            masks_.erase(oldest);
        }
        return &masks_.emplace(std::move(key), std::move(out)).first->second;
    }

private:
    struct Format {
        ComPtr<IDWriteTextFormat> text;
        ComPtr<IDWriteInlineObject> ellipsis;
    };

    Format* format(float size, int weight, int align, bool wrap) {
        const DWRITE_FONT_WEIGHT fw = weight >= 700 ? DWRITE_FONT_WEIGHT_BOLD
                                    : weight >= 600 ? DWRITE_FONT_WEIGHT_SEMI_BOLD
                                    : weight >= 500 ? DWRITE_FONT_WEIGHT_MEDIUM
                                                    : DWRITE_FONT_WEIGHT_REGULAR;
        size = std::max(8.0f, size);
        const auto key = std::tuple{size, fw, align, wrap};
        if (auto it = formats_.find(key); it != formats_.end()) return &it->second;

        const std::wstring font = preferred_ui_font();
        Format fmt;
        if (FAILED(dw_->CreateTextFormat(font.c_str(), nullptr, fw, DWRITE_FONT_STYLE_NORMAL,
                                         DWRITE_FONT_STRETCH_NORMAL, size, L"zh-CN", fmt.text.GetAddressOf()))) {
            return nullptr;
        }
        fmt.text->SetTextAlignment(align == 1 ? DWRITE_TEXT_ALIGNMENT_CENTER
                                 : align == 2 ? DWRITE_TEXT_ALIGNMENT_TRAILING
                                              : DWRITE_TEXT_ALIGNMENT_LEADING);
        fmt.text->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        fmt.text->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
        if (formats_.size() >= 64) formats_.clear();
        return &formats_.emplace(key, std::move(fmt)).first->second;
    }

    bool ensure_target(int width, int height) {
        if (target_ && width <= target_w_ && height <= target_h_) return true;
        width = std::max(width, target_w_);
        height = std::max(height, target_h_);
        reset_target();
        const auto props = wic_target_properties();
        if (FAILED(wic_->CreateBitmap(static_cast<UINT>(width), static_cast<UINT>(height), GUID_WICPixelFormat32bppPBGRA,
                                      WICBitmapCacheOnLoad, bitmap_.GetAddressOf())) ||
            FAILED(d2d_->CreateWicBitmapRenderTarget(bitmap_.Get(), &props, target_.GetAddressOf())) ||
            FAILED(target_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), brush_.GetAddressOf()))) {
            reset_target();
            return false;
        }
        target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        target_w_ = width;
        target_h_ = height;
        return true;
    }

    void reset_target() {
        brush_.Reset();
        target_.Reset();
        bitmap_.Reset();
        target_w_ = target_h_ = 0;
    }

    bool com_initialized_ = false;
    std::shared_ptr<SharedGfxFactories> shared_;
    ComPtr<IDWriteFactory> dw_;
    ComPtr<ID2D1Factory> d2d_;
    ComPtr<IWICImagingFactory> wic_;
    ComPtr<IWICBitmap> bitmap_;
    ComPtr<ID2D1RenderTarget> target_;
    ComPtr<ID2D1SolidColorBrush> brush_;
    int target_w_ = 0, target_h_ = 0;
    std::map<std::tuple<float, DWRITE_FONT_WEIGHT, int, bool>, Format> formats_;
    std::unordered_map<TextKey, CachedTextBitmap, TextKeyHasher> masks_;
    std::unordered_map<TextKey, TextMetrics, TextKeyHasher> metrics_;
    uint64_t clock_ = 0;
};

// Reuse WIC drawing resources for animation and retain one exact-size sprite per state.
class PointerRasterizer {
public:
    const std::vector<uint8_t>* rasterize(ID2D1Factory* d2d, IWICImagingFactory* wic, PointerState state,
                                          float phase, float k, int side) {
        const bool clicking = state == PointerState::Clicking;
        size_t index = static_cast<size_t>(state);
        if (index >= sprites_.size()) index = static_cast<size_t>(PointerState::Idle);
        const auto st = clicking ? PointerState::Working : static_cast<PointerState>(index);
        if (!clicking && st != PointerState::Thinking) phase = 0.0f;
        auto& sprite = sprites_[index];
        if (sprite.scale == k && sprite.phase == phase) return &sprite.pixels;
        if (!d2d || !wic || !ensure_geometry(d2d) || !ensure_target(d2d, wic, side)) return nullptr;

        float squeeze = 0.0f;
        if (clicking) {
            const float age = phase * 0.28f;
            if (age < 0.056f) squeeze = std::sin(age / 0.056f * static_cast<float>(kPi) * 0.5f);
            else {
                const float u = (age - 0.056f) / 0.224f;
                squeeze = (1.0f - u) * (1.0f - u) * std::cos(u * 2.25f * static_cast<float>(kPi));
            }
        }

        const float pad = 4.0f * k;
        const auto base_tf = D2D1::Matrix3x2F::Scale(k, k) * D2D1::Matrix3x2F::Translation(pad, pad);
        const auto wing_tf = D2D1::Matrix3x2F::Translation(-3.0f, -3.0f) *
                             D2D1::Matrix3x2F::Scale(1.0f - 0.094f * squeeze, 1.0f - 0.124f * squeeze) *
                             D2D1::Matrix3x2F::Translation(3.0f, 3.0f) * base_tf;
        const float drop_xy = std::min(23.15f, 21.78f - 2.56f * squeeze);
        const auto drop_tf = D2D1::Matrix3x2F::Translation(drop_xy, drop_xy) * base_tf;
        const bool has_symbol = st == PointerState::Waiting || st == PointerState::Paused ||
                                st == PointerState::Done || st == PointerState::Error;
        const float drop_r = has_symbol ? 4.03f : 3.40f;
        const auto drop_el = D2D1::Ellipse({0, 0}, drop_r, drop_r);
        constexpr std::array<UINT32, 8> drop_colors{
            0xD7E5F5, 0x91ECFF, 0x9281FF, 0x39ECCA, 0xFFBF41, 0xD4DCEA, 0x52EBA3, 0xFF7685,
        };
        drop_->SetColor(D2D1::ColorF(drop_colors[static_cast<size_t>(st)], 1.0f));

        target_->BeginDraw();
        target_->SetTransform(D2D1::Matrix3x2F::Identity());
        target_->PushAxisAlignedClip(D2D1::RectF(0, 0, static_cast<float>(side), static_cast<float>(side)),
                                    D2D1_ANTIALIAS_MODE_ALIASED);
        target_->Clear(D2D1::ColorF(0, 0, 0, 0));
        target_->SetTransform(wing_tf * D2D1::Matrix3x2F::Translation(0.0f, 0.9f * k));
        target_->FillGeometry(wing_.Get(), shadow_.Get());

        target_->SetTransform(wing_tf);
        target_->FillGeometry(wing_.Get(), enamel_.Get());
        target_->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), wing_.Get()), layer_.Get());
        target_->DrawGeometry(wing_.Get(), rim_.Get(), 2.12f, stroke_.Get());
        target_->PopLayer();
        target_->DrawGeometry(wing_.Get(), edge_.Get(), 0.84f, stroke_.Get());

        target_->SetTransform(drop_tf);
        target_->FillEllipse(drop_el, drop_.Get());
        target_->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), drop_geometry_[has_symbol].Get()), layer_.Get());
        target_->DrawEllipse(drop_el, highlight_.Get(), 1.95f);
        target_->PopLayer();
        target_->DrawEllipse(drop_el, edge_.Get(), 1.05f);

        if (st == PointerState::Working) {
            target_->FillEllipse(D2D1::Ellipse({-0.55f, -0.56f}, 0.85f, 0.85f), white_.Get());
        } else if (st == PointerState::Thinking) {
            constexpr float degrees_per_turn = 6.283f * (180.0f / static_cast<float>(kPi));
            target_->SetTransform(D2D1::Matrix3x2F::Rotation(degrees_per_turn * phase) * drop_tf);
            target_->DrawGeometry(spinner_.Get(), white_.Get(), 1.16f, stroke_.Get());
        } else if (st == PointerState::Paused) {
            target_->DrawLine({-1.05f, -1.65f}, {-1.05f, 1.65f}, edge_.Get(), 1.16f, stroke_.Get());
            target_->DrawLine({1.05f, -1.65f}, {1.05f, 1.65f}, edge_.Get(), 1.16f, stroke_.Get());
        } else if (st == PointerState::Done) {
            target_->DrawLine({-2.02f, 0.0f}, {-0.62f, 1.39f}, edge_.Get(), 1.16f, stroke_.Get());
            target_->DrawLine({-0.62f, 1.39f}, {1.99f, -1.44f}, edge_.Get(), 1.16f, stroke_.Get());
        } else if (st == PointerState::Error) {
            target_->DrawLine({-1.45f, -1.45f}, {1.45f, 1.45f}, edge_.Get(), 1.16f, stroke_.Get());
            target_->DrawLine({1.45f, -1.45f}, {-1.45f, 1.45f}, edge_.Get(), 1.16f, stroke_.Get());
        } else if (st == PointerState::Waiting) {
            target_->DrawLine({0.0f, -1.95f}, {0.0f, 0.27f}, edge_.Get(), 1.16f, stroke_.Get());
            target_->FillEllipse(D2D1::Ellipse({0.0f, 1.96f}, 0.68f, 0.68f), edge_.Get());
        } else if (st == PointerState::Listening) {
            target_->DrawLine({-1.34f, -0.65f}, {-1.34f, 0.65f}, edge_.Get(), 0.79f, stroke_.Get());
            target_->DrawLine({0.0f, -1.62f}, {0.0f, 1.62f}, edge_.Get(), 0.79f, stroke_.Get());
            target_->DrawLine({1.34f, -0.65f}, {1.34f, 0.65f}, edge_.Get(), 0.79f, stroke_.Get());
        }

        target_->PopAxisAlignedClip();
        if (FAILED(target_->EndDraw())) {
            reset_target();
            return nullptr;
        }
        const WICRect area{0, 0, side, side};
        sprite.pixels.resize(static_cast<size_t>(side) * side * 4);
        if (FAILED(bitmap_->CopyPixels(&area, static_cast<UINT>(side * 4), static_cast<UINT>(sprite.pixels.size()),
                                       sprite.pixels.data()))) {
            sprite.scale = 0.0f;
            return nullptr;
        }
        sprite.scale = k;
        sprite.phase = phase;
        return &sprite.pixels;
    }

private:
    struct Sprite {
        float scale = 0.0f, phase = 0.0f;
        std::vector<uint8_t> pixels;
    };

    bool ensure_geometry(ID2D1Factory* d2d) {
        if (wing_) return true;
        ComPtr<ID2D1PathGeometry> wing;
        ComPtr<ID2D1GeometrySink> sink;
        if (FAILED(d2d->CreatePathGeometry(wing.GetAddressOf())) || FAILED(wing->Open(sink.GetAddressOf()))) return false;
        sink->BeginFigure(D2D1::Point2F(3.00f, 8.14f), D2D1_FIGURE_BEGIN_FILLED);
        sink->AddBezier(D2D1::BezierSegment({2.42f, 3.80f}, {3.80f, 2.42f}, {8.14f, 3.00f}));
        sink->AddBezier(D2D1::BezierSegment({14.66f, 3.52f}, {21.05f, 6.42f}, {23.84f, 12.42f}));
        sink->AddBezier(D2D1::BezierSegment({25.44f, 15.95f}, {22.83f, 18.95f}, {19.39f, 17.20f}));
        sink->AddLine(D2D1::Point2F(16.51f, 15.76f));
        sink->AddBezier(D2D1::BezierSegment({15.77f, 15.39f}, {15.39f, 15.77f}, {15.76f, 16.51f}));
        sink->AddLine(D2D1::Point2F(17.20f, 19.39f));
        sink->AddBezier(D2D1::BezierSegment({18.95f, 22.83f}, {15.95f, 25.44f}, {12.42f, 23.84f}));
        sink->AddBezier(D2D1::BezierSegment({6.42f, 21.05f}, {3.52f, 14.66f}, {3.00f, 8.14f}));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        if (FAILED(sink->Close())) return false;
        sink.Reset();

        spinner_.Reset();
        if (FAILED(d2d->CreatePathGeometry(spinner_.GetAddressOf())) ||
            FAILED(spinner_->Open(sink.GetAddressOf()))) return false;
        constexpr float r = 1.72f, a0 = -2.356f, a1 = 1.222f;
        sink->BeginFigure({std::cos(a0) * r, std::sin(a0) * r}, D2D1_FIGURE_BEGIN_HOLLOW);
        sink->AddArc(D2D1::ArcSegment({std::cos(a1) * r, std::sin(a1) * r}, {r, r}, 0,
                                      D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_LARGE));
        sink->EndFigure(D2D1_FIGURE_END_OPEN);
        if (FAILED(sink->Close())) return false;

        const auto stroke_props = D2D1::StrokeStyleProperties(
            D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
        if (FAILED(d2d->CreateStrokeStyle(&stroke_props, nullptr, 0, stroke_.ReleaseAndGetAddressOf())) ||
            FAILED(d2d->CreateEllipseGeometry(D2D1::Ellipse({0, 0}, 3.40f, 3.40f),
                                                drop_geometry_[0].ReleaseAndGetAddressOf())) ||
            FAILED(d2d->CreateEllipseGeometry(D2D1::Ellipse({0, 0}, 4.03f, 4.03f),
                                                drop_geometry_[1].ReleaseAndGetAddressOf()))) return false;
        wing_ = std::move(wing);
        return true;
    }

    bool ensure_target(ID2D1Factory* d2d, IWICImagingFactory* wic, int side) {
        if (target_ && side <= target_side_) return true;
        reset_target();
        const auto props = wic_target_properties();
        const D2D1_GRADIENT_STOP stops[] = {
            {0.0f, D2D1::ColorF(0xD4FFFF, 1.0f)},
            {0.5f, D2D1::ColorF(0x5AE6FE, 1.0f)},
            {1.0f, D2D1::ColorF(0x2977F2, 1.0f)},
        };
        ComPtr<ID2D1GradientStopCollection> gradient;
        if (FAILED(wic->CreateBitmap(static_cast<UINT>(side), static_cast<UINT>(side), GUID_WICPixelFormat32bppPBGRA,
                                     WICBitmapCacheOnLoad, bitmap_.GetAddressOf())) ||
            FAILED(d2d->CreateWicBitmapRenderTarget(bitmap_.Get(), &props, target_.GetAddressOf())) ||
            FAILED(target_->CreateLayer(layer_.GetAddressOf())) ||
            FAILED(target_->CreateGradientStopCollection(stops, static_cast<UINT>(std::size(stops)),
                                                          gradient.GetAddressOf())) ||
            FAILED(target_->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({16, 6}, {9, 21}),
                                                       gradient.Get(), enamel_.GetAddressOf())) ||
            FAILED(target_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.81f), rim_.GetAddressOf())) ||
            FAILED(target_->CreateSolidColorBrush(D2D1::ColorF(0x112E53, 1.0f), edge_.GetAddressOf())) ||
            FAILED(target_->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 0.24f), shadow_.GetAddressOf())) ||
            FAILED(target_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), drop_.GetAddressOf())) ||
            FAILED(target_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.68f), highlight_.GetAddressOf())) ||
            FAILED(target_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), white_.GetAddressOf()))) {
            reset_target();
            return false;
        }
        target_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        target_side_ = side;
        return true;
    }

    void reset_target() {
        enamel_.Reset();
        rim_.Reset();
        edge_.Reset();
        shadow_.Reset();
        drop_.Reset();
        highlight_.Reset();
        white_.Reset();
        layer_.Reset();
        target_.Reset();
        bitmap_.Reset();
        target_side_ = 0;
    }

    // The eight normal states and the click pose each retain a separate sprite.
    std::array<Sprite, static_cast<size_t>(PointerState::Clicking) + 1> sprites_;
    ComPtr<ID2D1PathGeometry> wing_, spinner_;
    std::array<ComPtr<ID2D1EllipseGeometry>, 2> drop_geometry_;
    ComPtr<ID2D1StrokeStyle> stroke_;
    ComPtr<IWICBitmap> bitmap_;
    ComPtr<ID2D1RenderTarget> target_;
    ComPtr<ID2D1Layer> layer_;
    ComPtr<ID2D1LinearGradientBrush> enamel_;
    ComPtr<ID2D1SolidColorBrush> rim_, edge_, shadow_, drop_, highlight_, white_;
    int target_side_ = 0;
};

class SettingsBackground {
public:
    void draw(const Rect& r, bool dark, const RECT& clip, float scale, uint8_t* dst, size_t stride) {
        const float left = r.x * scale, top = r.y * scale;
        const float width = r.w * scale, height = r.h * scale;
        if (width <= 0.0f || height <= 0.0f) return;
        const int x0 = std::max<int>(clip.left, static_cast<int>(std::ceil(left - 0.5f)));
        const int y0 = std::max<int>(clip.top, static_cast<int>(std::ceil(top - 0.5f)));
        const int x1 = std::min<int>(clip.right, static_cast<int>(std::ceil(left + width - 0.5f)));
        const int y1 = std::min<int>(clip.bottom, static_cast<int>(std::ceil(top + height - 0.5f)));
        if (x0 >= x1 || y0 >= y1) return;

        const Key key{width, height, x0 + 0.5f - left, y0 + 0.5f - top, scale, x1 - x0, y1 - y0, dark};
        if (key != key_) {
            rebuild(key);
            key_ = key;
        }
        const size_t row_bytes = static_cast<size_t>(key.columns) * sizeof(uint32_t);
        if (row_bytes == stride && x0 == 0) {
            std::memcpy(dst + static_cast<size_t>(y0) * stride, pixels_.data(), row_bytes * key.rows);
            return;
        }
        for (int y = 0; y < key.rows; ++y) {
            std::memcpy(dst + static_cast<size_t>(y0 + y) * stride + x0 * 4,
                        pixels_.data() + static_cast<size_t>(y) * key.columns, row_bytes);
        }
    }

private:
    struct Key {
        float width = 0, height = 0, x = 0, y = 0, scale = 0;
        int columns = 0, rows = 0;
        bool dark = false;
        bool operator==(const Key&) const = default;
    };

    void rebuild(const Key& key) {
        struct Light {
            float x, y, radius;
            uint32_t light, dark;
            float opacity;
        };
        // Calm, refined atmospheric backdrop (muted cool tones so elevated cards read cleanly).
        constexpr Light lights[] = {
            {-0.10f, 0.12f, 270.0f, 0xD7ECFF, 0x0C3A5E, 0.55f},
            {1.05f, 0.16f, 255.0f, 0xE2E8FF, 0x202A5A, 0.50f},
            {0.82f, 1.10f, 270.0f, 0xF0E6F8, 0x2E1F48, 0.36f},
            {0.02f, 1.02f, 235.0f, 0xDCEEFF, 0x0E2F5A, 0.44f},
        };
        const Color base = Color::hex(key.dark ? 0x0B1120 : 0xF4F7FB);
        const auto store = [](const Color& c) {
            return 0xFF000000u | (static_cast<uint32_t>(to_u8(c.r)) << 16) |
                   (static_cast<uint32_t>(to_u8(c.g)) << 8) | to_u8(c.b);
        };
        // Keep colors in floating point through the four blends so overlapping halos stay smooth.
        pixels_.resize(static_cast<size_t>(key.columns) * key.rows);
        struct Halo {
            float x, y, inverse_radius_squared;
            Color color;
        };
        std::array<Halo, std::size(lights)> halos;
        for (size_t i = 0; i < halos.size(); ++i) {
            const auto& light = lights[i];
            const float radius = light.radius * key.scale;
            halos[i] = {light.x * key.width, light.y * key.height, 1.0f / (radius * radius),
                        Color::hex(key.dark ? light.dark : light.light, light.opacity)};
        }
        for (int y = 0; y < key.rows; ++y) {
            std::array<float, halos.size()> dy_squared;
            for (size_t i = 0; i < halos.size(); ++i) {
                const float dy = key.y + y - halos[i].y;
                dy_squared[i] = dy * dy;
            }
            for (int x = 0; x < key.columns; ++x) {
                Color color = base;
                for (size_t i = 0; i < halos.size(); ++i) {
                    const auto& halo = halos[i];
                    const float dx = key.x + x - halo.x;
                    const float d2 = (dx * dx + dy_squared[i]) * halo.inverse_radius_squared;
                    if (d2 >= 1.0f) continue;
                    const float fade = 1.0f - std::sqrt(d2);
                    const float alpha = fade * fade * (3.0f - 2.0f * fade) * halo.color.a;
                    color = lerp(color, halo.color, alpha);
                }
                pixels_[static_cast<size_t>(y) * key.columns + x] = store(color);
            }
        }
    }

    // CPU pixels survive swaps, D3D device loss and WIC target recreation.
    Key key_;
    std::vector<uint32_t> pixels_;
};

struct ScopedTimer {
    double* duration = nullptr;
    double started = 0.0;

    void begin(double& value) {
        duration = &value;
        started = qpc_us();
    }
    ~ScopedTimer() {
        if (duration) *duration += qpc_us() - started;
    }
};

// Pure-SIMD-friendly SDF rasterizer executing the WPinGfx CommandList into a premultiplied BGRA8 canvas.
// Used directly for transparent overlays, headless self-tests, and as input texture to D3D11/WARP swapchain.
void rasterize_command_list(const CommandList& list, uint8_t* bgra, int width, int height, float scale,
                            TextRasterizer& text_rt, PointerRasterizer& pointer_rt,
                            SettingsBackground& background, FrameStats* stats) {
    const size_t stride = static_cast<size_t>(width) * 4;
    std::vector<RECT> clips;
    clips.push_back({0, 0, width, height});

    auto cur_clip = [&]() -> RECT { return clips.empty() ? RECT{0, 0, width, height} : clips.back(); };

    for (const auto& cmd : list.commands()) {
        const RECT clip = cur_clip();
        ScopedTimer timer;
        if (stats) {
            switch (cmd.kind) {
                case CommandList::Kind::Clear:
                case CommandList::Kind::SettingsBackground: timer.begin(stats->background_us); break;
                case CommandList::Kind::Text: timer.begin(stats->text_us); break;
                case CommandList::Kind::Pointer: timer.begin(stats->pointer_us); break;
                default: break;
            }
        }
        if (cmd.kind == CommandList::Kind::SettingsBackground) {
            background.draw(cmd.r, cmd.flag, clip, scale, bgra, stride);
            continue;
        }
        if (cmd.kind == CommandList::Kind::Clear) {
            const uint8_t b = to_u8(cmd.c0.b * cmd.c0.a);
            const uint8_t g = to_u8(cmd.c0.g * cmd.c0.a);
            const uint8_t r = to_u8(cmd.c0.r * cmd.c0.a);
            const uint8_t a = to_u8(cmd.c0.a);
            if (b == 0 && g == 0 && r == 0 && a == 0) {
                std::memset(bgra, 0, stride * static_cast<size_t>(height));
            } else {
                uint32_t px = static_cast<uint32_t>(b) | (static_cast<uint32_t>(g) << 8) |
                              (static_cast<uint32_t>(r) << 16) | (static_cast<uint32_t>(a) << 24);
                uint32_t* p32 = reinterpret_cast<uint32_t*>(bgra);
                std::fill(p32, p32 + static_cast<size_t>(width) * static_cast<size_t>(height), px);
            }
            continue;
        }
        if (cmd.kind == CommandList::Kind::PushClip) {
            RECT nr{
                std::max<LONG>(clip.left, static_cast<LONG>(std::floor(cmd.r.x * scale))),
                std::max<LONG>(clip.top, static_cast<LONG>(std::floor(cmd.r.y * scale))),
                std::min<LONG>(clip.right, static_cast<LONG>(std::ceil((cmd.r.x + cmd.r.w) * scale))),
                std::min<LONG>(clip.bottom, static_cast<LONG>(std::ceil((cmd.r.y + cmd.r.h) * scale))),
            };
            clips.push_back(nr);
            continue;
        }
        if (cmd.kind == CommandList::Kind::PopClip) {
            if (clips.size() > 1) clips.pop_back();
            continue;
        }

        if (cmd.kind == CommandList::Kind::Shadow) {
            const float blur = std::max(1.0f, cmd.p1 * scale);
            const float ox = cmd.r.x * scale;
            const float oy = (cmd.r.y + cmd.p2) * scale;
            const float ow = cmd.r.w * scale;
            const float oh = cmd.r.h * scale;
            if (ow <= 0.0f || oh <= 0.0f || cmd.c0.a <= 0.001f) continue;
            const float rad = std::clamp(cmd.p0 * scale, 0.0f, std::min(ow, oh) * 0.5f);
            const int x0 = std::max<int>(clip.left, static_cast<int>(std::floor(ox - blur * 2.0f)));
            const int y0 = std::max<int>(clip.top, static_cast<int>(std::floor(oy - blur * 2.0f)));
            const int x1 = std::min<int>(clip.right, static_cast<int>(std::ceil(ox + ow + blur * 2.0f)));
            const int y1 = std::min<int>(clip.bottom, static_cast<int>(std::ceil(oy + oh + blur * 2.0f)));
            const float cx = ox + ow * 0.5f, cy = oy + oh * 0.5f, hx = ow * 0.5f, hy = oh * 0.5f;
            const int inner_left = std::max(x0, static_cast<int>(std::ceil(ox + rad - 0.5f)));
            const int inner_right = std::min(x1, static_cast<int>(std::floor(ox + ow - rad - 0.5f)) + 1);
            const int inner_top = std::max(y0, static_cast<int>(std::ceil(oy - 0.5f)));
            const int inner_bottom = std::min(y1, static_cast<int>(std::floor(oy + oh - 0.5f)) + 1);
            const bool has_interior = inner_right > inner_left && inner_bottom > inner_top;
            std::array<std::array<uint8_t, 256>, 4> table;
            if (has_interior) {
                for (int value = 0; value < 256; ++value) {
                    const auto byte = static_cast<uint8_t>(value);
                    uint8_t px[4]{byte, byte, byte, byte};
                    blend_px(px, cmd.c0.r, cmd.c0.g, cmd.c0.b, cmd.c0.a);
                    for (int channel = 0; channel < 4; ++channel) table[channel][value] = px[channel];
                }
            }
            for (int y = y0; y < y1; ++y) {
                uint8_t* row = bgra + static_cast<size_t>(y) * stride;
                const auto draw_edge = [&](int from, int to) {
                    for (int x = from; x < to; ++x) {
                        const float d = sd_rounded_box(x + 0.5f, y + 0.5f, cx, cy, hx, hy, rad);
                        if (d > blur * 2.0f) continue;
                        const float falloff = d <= 0.0f ? 1.0f : std::exp(-(d * d) / (2.0f * blur * blur * 0.45f));
                        blend_px(row + x * 4, cmd.c0.r, cmd.c0.g, cmd.c0.b, cmd.c0.a * falloff);
                    }
                };
                if (has_interior && y >= inner_top && y < inner_bottom) {
                    draw_edge(x0, inner_left);
                    for (int x = inner_left; x < inner_right; ++x) {
                        auto* px = row + x * 4;
                        for (int channel = 0; channel < 4; ++channel) px[channel] = table[channel][px[channel]];
                    }
                    draw_edge(inner_right, x1);
                } else {
                    draw_edge(x0, x1);
                }
            }
            continue;
        }

        if (cmd.kind == CommandList::Kind::Rect || cmd.kind == CommandList::Kind::GradientRect ||
            cmd.kind == CommandList::Kind::LiquidGlass) {
            const float rx = cmd.r.x * scale;
            const float ry = cmd.r.y * scale;
            const float rw = cmd.r.w * scale;
            const float rh = cmd.r.h * scale;
            if (rw <= 0 || rh <= 0) continue;
            const float rad = std::clamp(cmd.p0 * scale, 0.0f, std::min(rw, rh) * 0.5f);
            const float bw = (cmd.kind == CommandList::Kind::LiquidGlass ? 1.25f : cmd.p1) * scale;
            const int x0 = std::max<int>(clip.left, static_cast<int>(std::floor(rx - 2.0f)));
            const int y0 = std::max<int>(clip.top, static_cast<int>(std::floor(ry - 2.0f)));
            const int x1 = std::min<int>(clip.right, static_cast<int>(std::ceil(rx + rw + 2.0f)));
            const int y1 = std::min<int>(clip.bottom, static_cast<int>(std::ceil(ry + rh + 2.0f)));
            const float cx = rx + rw * 0.5f, cy = ry + rh * 0.5f, hx = rw * 0.5f, hy = rh * 0.5f;
            const float inv_diag = 1.0f / std::max(1.0f, rw + rh);
            // Fast interior bounds skip SDF sqrt/exp on >85% of pixels (pixel-identical output).
            const float pad = rad + bw + 2.0f;
            const int ix0 = std::max(x0, static_cast<int>(std::ceil(rx + pad)));
            const int iy0 = std::max(y0, static_cast<int>(std::ceil(ry + pad)));
            const int ix1 = std::min(x1, static_cast<int>(std::floor(rx + rw - pad)));
            const int iy1 = std::min(y1, static_cast<int>(std::floor(ry + rh - pad)));
            const bool has_interior = (ix1 > ix0 && iy1 > iy0);
            const uint8_t cr0 = to_u8(cmd.c0.r), cg0 = to_u8(cmd.c0.g), cb0 = to_u8(cmd.c0.b), ca0 = to_u8(cmd.c0.a);
            const uint32_t solid_px = static_cast<uint32_t>(cb0) | (static_cast<uint32_t>(cg0) << 8) |
                                      (static_cast<uint32_t>(cr0) << 16) | 0xFF000000u;

            for (int y = y0; y < y1; ++y) {
                uint8_t* row = bgra + static_cast<size_t>(y) * stride;
                const float ny = (y + 0.5f - ry) / std::max(1.0f, rh);
                const bool mid_y = has_interior && (y >= iy0 && y < iy1);
                for (int x = x0; x < x1; ) {
                    if (mid_y && x == ix0) {
                        if (cmd.kind == CommandList::Kind::Rect) {
                            if (ca0 == 255) {
                                uint32_t* p32 = reinterpret_cast<uint32_t*>(row) + ix0;
                                std::fill(p32, p32 + (ix1 - ix0), solid_px);
                            } else if (cmd.c0.a > 0.001f) {
                                const uint32_t a_i = static_cast<uint32_t>(cmd.c0.a * 255.0f + 0.5f);
                                const uint32_t sr = static_cast<uint32_t>(cmd.c0.r * a_i);
                                const uint32_t sg = static_cast<uint32_t>(cmd.c0.g * a_i);
                                const uint32_t sb = static_cast<uint32_t>(cmd.c0.b * a_i);
                                blend_span(row + ix0 * 4, ix1 - ix0, sb, sg, sr, a_i);
                            }
                        } else if (cmd.kind == CommandList::Kind::GradientRect) {
                            for (int k = ix0; k < ix1; ++k) {
                                const float t = ((k + 0.5f - rx) + (y + 0.5f - ry)) * inv_diag;
                                const Color fc = lerp(cmd.c0, cmd.c1, t);
                                blend_px(row + k * 4, fc.r, fc.g, fc.b, fc.a);
                            }
                        } else {
                            // LiquidGlass fast interior (no rim/corner SDF needed).
                            const float sheen = std::max(0.0f, 1.0f - ny * 2.4f) * cmd.p1 * 0.28f;
                            const float sa = std::clamp(cmd.c0.a, 0.0f, 1.0f);
                            const float inv_s = 1.0f - sheen;
                            const float mr = cmd.c0.r * sa * inv_s + sheen;
                            const float mg = cmd.c0.g * sa * inv_s + sheen;
                            const float mb = cmd.c0.b * sa * inv_s + sheen;
                            const float ma = std::clamp(sa + sheen * (1.0f - sa), 0.0f, 1.0f);
                            const uint32_t a_i = static_cast<uint32_t>(ma * 255.0f + 0.5f);
                            const uint32_t sr = static_cast<uint32_t>(std::clamp(mr, 0.0f, 1.0f) * 255.0f + 0.5f);
                            const uint32_t sg = static_cast<uint32_t>(std::clamp(mg, 0.0f, 1.0f) * 255.0f + 0.5f);
                            const uint32_t sb = static_cast<uint32_t>(std::clamp(mb, 0.0f, 1.0f) * 255.0f + 0.5f);
                            blend_span(row + ix0 * 4, ix1 - ix0, sb, sg, sr, a_i);
                        }
                        x = ix1;
                        continue;
                    }
                    const float d = sd_rounded_box(x + 0.5f, y + 0.5f, cx, cy, hx, hy, rad);
                    if (d <= 1.5f) {
                        const float outer = 1.0f - smoothstep(-0.6f, 0.7f, d);
                        if (cmd.kind == CommandList::Kind::Rect) {
                            if (cmd.c0.a > 0.001f) {
                                const float inner = bw > 0.01f ? (1.0f - smoothstep(-bw - 0.6f, -bw + 0.7f, d)) : outer;
                                blend_px(row + x * 4, cmd.c0.r, cmd.c0.g, cmd.c0.b, cmd.c0.a * inner);
                            }
                            if (bw > 0.01f && cmd.c1.a > 0.001f) {
                                const float edge = outer * smoothstep(-bw - 0.6f, -bw + 0.7f, d);
                                blend_px(row + x * 4, cmd.c1.r, cmd.c1.g, cmd.c1.b, cmd.c1.a * edge);
                            }
                        } else if (cmd.kind == CommandList::Kind::GradientRect) {
                            const float t = ((x + 0.5f - rx) + (y + 0.5f - ry)) * inv_diag;
                            const Color fc = lerp(cmd.c0, cmd.c1, t);
                            const float inner = bw > 0.01f ? (1.0f - smoothstep(-bw - 0.6f, -bw + 0.7f, d)) : outer;
                            blend_px(row + x * 4, fc.r, fc.g, fc.b, fc.a * inner);
                            if (bw > 0.01f && cmd.c2.a > 0.001f) {
                                const float edge = outer * smoothstep(-bw - 0.6f, -bw + 0.7f, d);
                                blend_px(row + x * 4, cmd.c2.r, cmd.c2.g, cmd.c2.b, cmd.c2.a * edge);
                            }
                        } else {
                            const float inner = 1.0f - smoothstep(-bw - 0.5f, -bw + 0.6f, d);
                            uint8_t* px = row + x * 4;
                            const float sheen = std::max(0.0f, 1.0f - ny * 2.4f) * cmd.p1 * 0.28f;
                            const float elev = std::clamp(cmd.p2, 0.2f, 2.0f);
                            const float fresnel = std::exp(-std::max(0.0f, -d) / (10.0f * scale * elev)) * 0.14f;
                            const float base_a = std::clamp(cmd.c0.a * inner, 0.0f, 1.0f);
                            blend_px(px, cmd.c0.r, cmd.c0.g, cmd.c0.b, base_a);
                            if (sheen > 0.001f) blend_px(px, 1.0f, 1.0f, 1.0f, sheen * inner);
                            if (fresnel > 0.001f) blend_px(px, cmd.c1.r, cmd.c1.g, cmd.c1.b, fresnel * inner * cmd.c1.a);
                            const float edge = outer * smoothstep(-bw - 0.5f, -bw + 0.7f, d);
                            const Color rim = lerp(cmd.c1, cmd.c2, ny);
                            blend_px(px, rim.r, rim.g, rim.b, rim.a * edge);
                        }
                    }
                    ++x;
                }
            }
            continue;
        }

        if (cmd.kind == CommandList::Kind::Circle) {
            const float r = cmd.p0 * scale;
            const float cx = (cmd.r.x + cmd.p0) * scale;
            const float cy = (cmd.r.y + cmd.p0) * scale;
            const float sw = cmd.p1 * scale;
            const int x0 = std::max<int>(clip.left, static_cast<int>(std::floor(cx - r - sw - 2)));
            const int y0 = std::max<int>(clip.top, static_cast<int>(std::floor(cy - r - sw - 2)));
            const int x1 = std::min<int>(clip.right, static_cast<int>(std::ceil(cx + r + sw + 2)));
            const int y1 = std::min<int>(clip.bottom, static_cast<int>(std::ceil(cy + r + sw + 2)));
            for (int y = y0; y < y1; ++y) {
                uint8_t* row = bgra + static_cast<size_t>(y) * stride;
                const float dy = y + 0.5f - cy;
                for (int x = x0; x < x1; ++x) {
                    const float dx = x + 0.5f - cx;
                    const float d = std::sqrt(dx * dx + dy * dy) - r;
                    if (d > sw * 0.5f + 1.5f) continue;
                    const float fill_a = 1.0f - smoothstep(-0.6f, 0.7f, d);
                    if (cmd.c0.a > 0.001f) blend_px(row + x * 4, cmd.c0.r, cmd.c0.g, cmd.c0.b, cmd.c0.a * fill_a);
                    if (sw > 0.01f && cmd.c1.a > 0.001f) {
                        const float st_a = 1.0f - smoothstep(sw * 0.5f - 0.6f, sw * 0.5f + 0.7f, std::fabs(d));
                        blend_px(row + x * 4, cmd.c1.r, cmd.c1.g, cmd.c1.b, cmd.c1.a * st_a);
                    }
                }
            }
            continue;
        }

        if (cmd.kind == CommandList::Kind::RingProgress) {
            const float r = cmd.p0 * scale;
            const float th = std::max(1.0f, cmd.p1 * scale);
            const float frac = cmd.p2;
            const float cx = (cmd.r.x + cmd.r.w * 0.5f) * scale;
            const float cy = (cmd.r.y + cmd.r.h * 0.5f) * scale;
            const int x0 = std::max<int>(clip.left, static_cast<int>(std::floor(cx - r - th - 2)));
            const int y0 = std::max<int>(clip.top, static_cast<int>(std::floor(cy - r - th - 2)));
            const int x1 = std::min<int>(clip.right, static_cast<int>(std::ceil(cx + r + th + 2)));
            const int y1 = std::min<int>(clip.bottom, static_cast<int>(std::ceil(cy + r + th + 2)));
            for (int y = y0; y < y1; ++y) {
                uint8_t* row = bgra + static_cast<size_t>(y) * stride;
                const float dy = y + 0.5f - cy;
                for (int x = x0; x < x1; ++x) {
                    const float dx = x + 0.5f - cx;
                    const float dist = std::fabs(std::sqrt(dx * dx + dy * dy) - r);
                    if (dist > th * 0.5f + 1.2f) continue;
                    const float alpha = 1.0f - smoothstep(th * 0.5f - 0.6f, th * 0.5f + 0.7f, dist);
                    blend_px(row + x * 4, cmd.c0.r, cmd.c0.g, cmd.c0.b, cmd.c0.a * alpha);
                    if (frac > 0.001f) {
                        float ang = static_cast<float>(std::atan2(dx, -dy)); // 0 at 12 o'clock, CW
                        if (ang < 0.0f) ang += static_cast<float>(2.0 * kPi);
                        if (ang / static_cast<float>(2.0 * kPi) <= frac) {
                            blend_px(row + x * 4, cmd.c1.r, cmd.c1.g, cmd.c1.b, cmd.c1.a * alpha);
                        }
                    }
                }
            }
            continue;
        }

        if (cmd.kind == CommandList::Kind::Line) {
            const float ax = cmd.a.x * scale, ay = cmd.a.y * scale;
            const float bx = cmd.b.x * scale, by = cmd.b.y * scale;
            const float half = std::max(0.5f, cmd.p0 * scale * 0.5f);
            const int x0 = std::max<int>(clip.left, static_cast<int>(std::floor(std::min(ax, bx) - half - 2)));
            const int y0 = std::max<int>(clip.top, static_cast<int>(std::floor(std::min(ay, by) - half - 2)));
            const int x1 = std::min<int>(clip.right, static_cast<int>(std::ceil(std::max(ax, bx) + half + 2)));
            const int y1 = std::min<int>(clip.bottom, static_cast<int>(std::ceil(std::max(ay, by) + half + 2)));
            for (int y = y0; y < y1; ++y) {
                uint8_t* row = bgra + static_cast<size_t>(y) * stride;
                for (int x = x0; x < x1; ++x) {
                    const float d = sd_segment(x + 0.5f, y + 0.5f, ax, ay, bx, by);
                    if (d > half + 1.2f) continue;
                    const float a = 1.0f - smoothstep(half - 0.6f, half + 0.7f, d);
                    blend_px(row + x * 4, cmd.c0.r, cmd.c0.g, cmd.c0.b, cmd.c0.a * a);
                }
            }
            continue;
        }

        if (cmd.kind == CommandList::Kind::CometTrail) {
            if (cmd.trail.size() < 2) continue;
            // Exact macOS AzureTrail reproduction (AzureArt.swift):
            // Layered blue/bright/cyan/ice tapered ribbon around the MotionTrail polyline
            // plus tip radial aura and bright specular tip disc.
            const float opacity = std::clamp(cmd.c0.a, 0.0f, 1.0f);
            if (opacity <= 0.004f) continue;
            const Color col_blue = Color::hex(0x008DFF, 1.0f);
            const Color col_bright = Color::hex(0x00C9FF, 1.0f);
            const Color col_cyan = Color::hex(0x50EEFF, 1.0f);
            const Color col_ice = Color::hex(0xCCFCFF, 1.0f);
            const float pad = 23.0f * scale;
            float min_x = 1e9f, min_y = 1e9f, max_x = -1e9f, max_y = -1e9f;
            for (const auto& pt : cmd.trail) {
                const float px = pt.x * scale, py = pt.y * scale;
                min_x = std::min(min_x, px - pad);
                min_y = std::min(min_y, py - pad);
                max_x = std::max(max_x, px + pad);
                max_y = std::max(max_y, py + pad);
            }
            const int x0 = std::max<int>(clip.left, static_cast<int>(std::floor(min_x)));
            const int y0 = std::max<int>(clip.top, static_cast<int>(std::floor(min_y)));
            const int x1 = std::min<int>(clip.right, static_cast<int>(std::ceil(max_x)));
            const int y1 = std::min<int>(clip.bottom, static_cast<int>(std::ceil(max_y)));
            const float tip_x = cmd.trail.front().x * scale;
            const float tip_y = cmd.trail.front().y * scale;
            const float inv_s = 1.0f / std::max(0.1f, scale);
            struct RibbonPass { float r; Color col; float a; };
            static constexpr RibbonPass kPasses[9] = {
                {13.0f, {0.0f, 141.0f/255.0f, 1.0f, 1.0f}, 0.07f},
                {10.0f, {0.0f, 141.0f/255.0f, 1.0f, 1.0f}, 0.08f},
                {7.0f,  {0.0f, 141.0f/255.0f, 1.0f, 1.0f}, 0.16f},
                {5.0f,  {0.0f, 201.0f/255.0f, 1.0f, 1.0f}, 0.15f},
                {3.5f,  {0.0f, 201.0f/255.0f, 1.0f, 1.0f}, 0.27f},
                {2.35f, {0.0f, 141.0f/255.0f, 1.0f, 1.0f}, 0.58f},
                {1.6f,  {0.0f, 201.0f/255.0f, 1.0f, 1.0f}, 0.94f},
                {1.05f, {80.0f/255.0f, 238.0f/255.0f, 1.0f, 1.0f}, 1.0f},
                {0.53f, {204.0f/255.0f, 252.0f/255.0f, 1.0f, 1.0f}, 0.85f},
            };
            for (int y = y0; y < y1; ++y) {
                uint8_t* row = bgra + static_cast<size_t>(y) * stride;
                const float py = y + 0.5f;
                for (int x = x0; x < x1; ++x) {
                    const float px = x + 0.5f;
                    uint8_t* dst = row + x * 4;
                    float best_norm = 1e9f;
                    for (size_t i = 1; i < cmd.trail.size(); ++i) {
                        const auto& p0 = cmd.trail[i - 1];
                        const auto& p1 = cmd.trail[i];
                        const float ax = p0.x * scale, ay = p0.y * scale;
                        const float bx = p1.x * scale, by = p1.y * scale;
                        const float bax = bx - ax, bay = by - ay;
                        const float denom = bax * bax + bay * bay;
                        const float t = denom > 1e-6f
                            ? std::clamp(((px - ax) * bax + (py - ay) * bay) / denom, 0.0f, 1.0f)
                            : 0.0f;
                        const float dx = px - (ax + bax * t);
                        const float dy = py - (ay + bay * t);
                        const float age = p0.age + (p1.age - p0.age) * t;
                        const float taper = std::max(0.0f, 1.0f - age);
                        if (taper <= 0.005f) continue;
                        const float nd = std::sqrt(dx * dx + dy * dy) * inv_s / taper;
                        if (nd < best_norm) best_norm = nd;
                    }
                    // Tip radial auras (matching macOS A.aura radius 22 & 10)
                    const float td = std::sqrt((px - tip_x) * (px - tip_x) + (py - tip_y) * (py - tip_y)) * inv_s;
                    if (td < 22.0f) {
                        const float u = td / 22.0f;
                        const float ga = (u < 0.42f ? (1.0f - 0.45f * u / 0.42f) : (0.55f * (1.0f - (u - 0.42f) / 0.58f)));
                        blend_px(dst, col_blue.r, col_blue.g, col_blue.b, 0.23f * ga * opacity);
                    }
                    if (td < 10.0f) {
                        const float u = td / 10.0f;
                        const float ga = (u < 0.42f ? (1.0f - 0.45f * u / 0.42f) : (0.55f * (1.0f - (u - 0.42f) / 0.58f)));
                        blend_px(dst, col_bright.r, col_bright.g, col_bright.b, 0.45f * ga * opacity);
                    }
                    if (best_norm <= 13.8f) {
                        for (const auto& pass : kPasses) {
                            if (best_norm > pass.r + 0.8f) continue;
                            const float cov = 1.0f - smoothstep(pass.r - 0.45f, pass.r + 0.65f, best_norm);
                            if (cov > 0.004f) blend_px(dst, pass.col.r, pass.col.g, pass.col.b, pass.a * cov * opacity);
                        }
                    }
                    // Tip discs (matching macOS 2.8 / 1.7 / 0.9)
                    if (td < 3.4f) {
                        const float a28 = 1.0f - smoothstep(2.3f, 3.3f, td);
                        blend_px(dst, col_bright.r, col_bright.g, col_bright.b, 0.26f * a28 * opacity);
                        const float a17 = 1.0f - smoothstep(1.25f, 2.15f, td);
                        blend_px(dst, col_cyan.r, col_cyan.g, col_cyan.b, a17 * opacity);
                        const float a09 = 1.0f - smoothstep(0.55f, 1.35f, td);
                        blend_px(dst, col_ice.r, col_ice.g, col_ice.b, a09 * opacity);
                    }
                }
            }
            continue;
        }

        if (cmd.kind == CommandList::Kind::ClickSpark) {
            // Exact macOS ClickSparkView::bloom reproduction (AzureArt.swift):
            // Supports both Full ("光环与碎光") and Subtle ("轻量").
            const auto level = static_cast<SparkLevel>(cmd.i0);
            if (level == SparkLevel::Off) continue;
            const float t = cmd.p0;
            const bool simple = (level == SparkLevel::Subtle) || cmd.flag;
            const float max_dur = simple ? 0.32f : 0.46f;
            if (t < 0.0f || t >= max_dur) continue;

            const float cx = cmd.a.x * scale;
            const float cy = cmd.a.y * scale;
            const float view_s = simple ? (0.73f * scale) : scale;
            const float inv_vs = 1.0f / std::max(0.1f, view_s);
            const float phase = std::fmod(static_cast<float>(cmd.i1 % 29) * 137.508f, 360.0f);
            const float extent = (simple ? 62.0f : 116.0f) * scale;
            const int x0 = std::max<int>(clip.left, static_cast<int>(std::floor(cx - extent)));
            const int y0 = std::max<int>(clip.top, static_cast<int>(std::floor(cy - extent)));
            const int x1 = std::min<int>(clip.right, static_cast<int>(std::ceil(cx + extent)));
            const int y1 = std::min<int>(clip.bottom, static_cast<int>(std::ceil(cy + extent)));

            auto clamp01 = [](float v) { return std::clamp(v, 0.0f, 1.0f); };
            auto soften = [&](float v) {
                const float u = clamp01(v);
                return u * u * (3.0f - 2.0f * u);
            };
            auto aura_at = [](float dist, float radius, float op) -> float {
                if (dist >= radius || radius <= 0.0f || op <= 0.0f) return 0.0f;
                const float u = dist / radius;
                const float fade = 1.0f - u;
                return op * fade * fade * (0.65f + 0.35f * fade);
            };
            auto crescent_dist = [&](float dist, float ang_deg, float r, float w, float start_deg, float len_deg) -> float {
                if (len_deg <= 0.1f) return 1e6f;
                float rel = std::fmod(ang_deg - start_deg, 360.0f);
                if (rel < 0.0f) rel += 360.0f;
                if (rel > len_deg) return 1e6f;
                const float frac = rel / len_deg;
                const float s = std::max(0.0f, std::sin(frac * static_cast<float>(kPi)));
                const float half = w * 0.5f * std::pow(s, 0.53f);
                return std::fabs(dist - r) - half;
            };
            auto tri_sd = [](float px, float py, float ax, float ay, float bx, float by, float cxp, float cyp) -> float {
                const float e0x = bx - ax, e0y = by - ay;
                const float e1x = cxp - bx, e1y = cyp - by;
                const float e2x = ax - cxp, e2y = ay - cyp;
                const float v0x = px - ax, v0y = py - ay;
                const float v1x = px - bx, v1y = py - by;
                const float v2x = px - cxp, v2y = py - cyp;
                auto clamp_seg = [](float vx, float vy, float ex, float ey) {
                    const float d2 = ex * ex + ey * ey;
                    const float h = d2 > 1e-6f ? std::clamp((vx * ex + vy * ey) / d2, 0.0f, 1.0f) : 0.0f;
                    const float dx = vx - ex * h, dy = vy - ey * h;
                    return dx * dx + dy * dy;
                };
                const float d = std::sqrt(std::min({clamp_seg(v0x, v0y, e0x, e0y),
                                                    clamp_seg(v1x, v1y, e1x, e1y),
                                                    clamp_seg(v2x, v2y, e2x, e2y)}));
                const float o0 = v0x * e0y - v0y * e0x;
                const float o1 = v1x * e1y - v1y * e1x;
                const float o2 = v2x * e2y - v2y * e2x;
                const bool inside = (o0 >= 0.0f && o1 >= 0.0f && o2 >= 0.0f) ||
                                    (o0 <= 0.0f && o1 <= 0.0f && o2 <= 0.0f);
                return inside ? -d : d;
            };

            const Color col_blue = Color::hex(0x008DFF, 1.0f);
            const Color col_bright = Color::hex(0x00C9FF, 1.0f);
            const Color col_cyan = Color::hex(0x50EEFF, 1.0f);
            const Color col_ice = Color::hex(0xCCFCFF, 1.0f);
            const Color col_disk = Color::hex(0x69A1FF, 1.0f);
            const Color col_disk_rim = Color::hex(0x5693FF, 1.0f);
            const Color col_rim = Color::hex(0x86EEFF, 1.0f);
            const Color col_aura1 = Color::hex(0x3876EF, 1.0f);
            const Color col_aura2 = Color::hex(0x80A5FF, 1.0f);

            if (simple) {
                const float u = clamp01(t / 0.32f);
                const float r = 10.0f + 34.0f * (1.0f - std::pow(1.0f - u, 3.0f));
                const float op = 1.0f - soften((u - 0.25f) / 0.75f);
                const float arc_start = phase - 180.0f * u;
                for (int y = y0; y < y1; ++y) {
                    uint8_t* row = bgra + static_cast<size_t>(y) * stride;
                    const float dy = (y + 0.5f - cy) * inv_vs;
                    for (int x = x0; x < x1; ++x) {
                        const float dx = (x + 0.5f - cx) * inv_vs;
                        const float dist = std::sqrt(dx * dx + dy * dy);
                        if (dist > r + 12.0f || dist < r - 6.0f) continue;
                        const float ang_deg = std::atan2(dy, dx) * (180.0f / static_cast<float>(kPi));
                        float dash_mask = 1.0f;
                        if (cmd.flag) {
                            const float arc_len = std::fmod(std::max(0.0f, ang_deg + 180.0f) * r * (static_cast<float>(kPi) / 180.0f), 9.0f);
                            dash_mask = arc_len < 5.0f ? 1.0f : 0.0f;
                        }
                        uint8_t* dst = row + x * 4;
                        const float rd = std::fabs(dist - r);
                        const float ab = (1.0f - smoothstep(1.05f, 1.95f, rd)) * dash_mask * op;
                        if (ab > 0.005f) blend_px(dst, col_blue.r, col_blue.g, col_blue.b, ab);
                        const float aw = (1.0f - smoothstep(0.45f, 1.25f, rd)) * dash_mask * op;
                        if (aw > 0.005f) blend_px(dst, 1.0f, 1.0f, 1.0f, aw);
                        if (!cmd.flag) {
                            const float cd = crescent_dist(dist, ang_deg, r + 6.0f, 2.7f, arc_start, 158.0f);
                            if (cd < 1.2f) {
                                const float ca = (1.0f - smoothstep(-0.35f, 0.85f, cd)) * op;
                                if (ca > 0.005f) blend_px(dst, col_cyan.r, col_cyan.g, col_cyan.b, ca);
                            }
                        }
                    }
                }
                continue;
            }

            // Full ("光环与碎光") precomputed per-frame state
            const float turn = phase - t * 343.0f;
            const float k = 1.0f - std::pow(1.0f - clamp01((t + 0.008f) / 0.29f), 3.0f);
            const float disk_r = 10.0f + 36.0f * k;
            const float fade = 1.0f - soften((t - 0.11f) / 0.09f);
            const float light = 1.0f - soften((t - 0.022f) / 0.037f);
            const float leave = 1.0f - soften((t - 0.19f) / 0.265f);
            const float film = 1.0f - soften((t - 0.155f) / 0.167f);
            const float light_r = 13.0f + 15.0f * soften(t / 0.052f);
            const float wave_r = 9.0f + 41.0f * (1.0f - std::pow(1.0f - clamp01((t + 0.005f) / 0.306f), 2.75f));
            const float wave_gap = 7.0f + 346.0f * std::pow(clamp01((t - 0.138f) / 0.19f), 1.68f);
            const float wave_w = 2.35f + 1.35f * film;
            const float outer_k = clamp01((t - 0.034f) / 0.415f);
            const bool has_outer = (outer_k > 0.0f && outer_k < 1.0f);
            const float rr = 27.0f + 31.0f * (1.0f - std::pow(1.0f - outer_k, 3.5f));
            const float outer_op = soften(outer_k / 0.23f) * leave;
            const float spin = phase + 86.0f - outer_k * 180.0f;
            const float outer_len = 156.0f * (1.0f - outer_k * outer_k) + 3.0f;

            struct TriInfo { bool active; float ax, ay, bx, by, cxp, cyp, alpha; Color tone; };
            TriInfo tris[6]{};
            const Color tones[4] = {Color::rgba(1, 1, 1, 1), Color::hex(0xBFFFFF), col_rim, Color::hex(0x6DCDFF)};
            for (int i = 0; i < 6; ++i) {
                const float n = static_cast<float>(i);
                const float j = 0.5f + 0.5f * std::cos(phase * 0.04f + n * 2.41f);
                const float prog = clamp01((t - j * 0.017f) / (0.301f + 0.144f * j));
                if (prog <= 0.0f || prog >= 1.0f) continue;
                const float pop = soften(prog / 0.24f);
                const float a_rad = (phase + n * 66.7f + 25.0f * std::sin(n * 3.765f + phase) - prog * 14.0f) *
                                    (static_cast<float>(kPi) / 180.0f);
                const float travel = 1.0f - std::pow(1.0f - clamp01(prog * 1.2f), 3.1f);
                const float dist_t = 15.0f + (38.0f + 12.0f * j) * travel;
                const float sz = (5.8f + 5.7f * j) * (0.08f + pop * 0.92f) * (1.0f - 0.70f * soften((prog - 0.47f) / 0.53f));
                const float tcx = std::cos(a_rad) * dist_t;
                const float tcy = std::sin(a_rad) * dist_t;
                const float sign = (i % 2 == 0) ? 1.0f : -1.0f;
                tris[i] = {
                    true,
                    tcx, tcy - sign * sz * 1.06f,
                    tcx - sz, tcy + sign * sz * 0.66f,
                    tcx + sz, tcy + sign * sz * 0.66f,
                    1.0f - soften((prog - 0.39f) / 0.6f),
                    tones[std::min(3, static_cast<int>(prog * 3.65f))],
                };
            }

            for (int y = y0; y < y1; ++y) {
                uint8_t* row = bgra + static_cast<size_t>(y) * stride;
                const float dy = (y + 0.5f - cy) * inv_vs;
                for (int x = x0; x < x1; ++x) {
                    const float dx = (x + 0.5f - cx) * inv_vs;
                    const float dist = std::sqrt(dx * dx + dy * dy);
                    if (dist > 112.0f) continue;
                    uint8_t* dst = row + x * 4;
                    const float ang_deg = std::atan2(dy, dx) * (180.0f / static_cast<float>(kPi));

                    const float a1 = aura_at(dist, 109.0f, 0.25f * leave);
                    if (a1 > 0.003f) blend_px(dst, col_aura1.r, col_aura1.g, col_aura1.b, a1);
                    const float a2 = aura_at(dist, disk_r + 36.0f, 0.53f * film);
                    if (a2 > 0.003f) blend_px(dst, col_aura2.r, col_aura2.g, col_aura2.b, a2);

                    if (fade > 0.001f && dist < disk_r + 2.0f) {
                        const float df = 1.0f - smoothstep(disk_r - 0.6f, disk_r + 0.7f, dist);
                        blend_px(dst, col_disk.r, col_disk.g, col_disk.b, 0.96f * fade * df);
                        const float dr = 1.0f - smoothstep(0.45f, 1.35f, std::fabs(dist - (disk_r - 0.8f)));
                        blend_px(dst, col_disk_rim.r, col_disk_rim.g, col_disk_rim.b, 0.7f * fade * dr);
                    }
                    if (light > 0.001f) {
                        const float al = aura_at(dist, light_r * 2.2f, 0.76f * light);
                        if (al > 0.003f) blend_px(dst, 1.0f, 1.0f, 1.0f, al);
                        if (dist < light_r + 1.5f) {
                            const float lf = 1.0f - smoothstep(light_r - 0.6f, light_r + 0.8f, dist);
                            blend_px(dst, 1.0f, 1.0f, 1.0f, light * lf);
                        }
                    }
                    if (film > 0.001f && std::fabs(dist - wave_r) < wave_w + 5.5f) {
                        if (wave_gap < 38.0f) {
                            const float tr = 1.0f - smoothstep(0.25f, 0.95f, std::fabs(dist - wave_r));
                            blend_px(dst, col_ice.r, col_ice.g, col_ice.b, 0.61f * film * tr);
                        }
                        const float cd = crescent_dist(dist, ang_deg, wave_r, wave_w, turn + wave_gap * 0.5f, 360.0f - wave_gap);
                        if (cd < 6.0f) {
                            const float halo = std::exp(-std::max(0.0f, cd) * std::max(0.0f, cd) / 7.5f) * 0.52f * film;
                            if (halo > 0.004f) blend_px(dst, col_ice.r, col_ice.g, col_ice.b, halo);
                            const float edge = (1.0f - smoothstep(0.0f, 0.9f, std::fabs(cd))) * 0.7f * film;
                            if (edge > 0.004f) blend_px(dst, col_blue.r, col_blue.g, col_blue.b, edge);
                            const float fill = (1.0f - smoothstep(-0.35f, 0.65f, cd)) * film;
                            if (fill > 0.004f) blend_px(dst, 1.0f, 1.0f, 1.0f, fill);
                        }
                    }
                    if (dist >= 10.0f && dist <= 76.0f) {
                        for (const auto& tri : tris) {
                            if (!tri.active) continue;
                            const float td = tri_sd(dx, dy, tri.ax, tri.ay, tri.bx, tri.by, tri.cxp, tri.cyp);
                            if (td > 1.4f) continue;
                            const float te = (1.0f - smoothstep(0.0f, 0.75f, std::fabs(td))) * 0.45f * tri.alpha;
                            if (te > 0.004f) blend_px(dst, col_blue.r, col_blue.g, col_blue.b, te);
                            const float tf = (1.0f - smoothstep(-0.35f, 0.65f, td)) * tri.alpha;
                            if (tf > 0.004f) blend_px(dst, tri.tone.r, tri.tone.g, tri.tone.b, tf);
                        }
                    }
                    if (has_outer && std::fabs(dist - rr) < 16.0f) {
                        const float d_sw = crescent_dist(dist, ang_deg, rr, 3.35f, spin, outer_len);
                        const float d_tl = crescent_dist(dist, ang_deg, rr - 3.9f, 1.55f, spin + 23.0f, outer_len * 0.74f);
                        const float d_hi = crescent_dist(dist, ang_deg, rr + 1.9f, 0.91f, spin + 16.0f, outer_len * 0.42f);
                        if (d_sw < 14.0f) {
                            const float gs = std::exp(-std::max(0.0f, d_sw) * std::max(0.0f, d_sw) / 34.0f) * 0.56f * outer_op;
                            if (gs > 0.004f) blend_px(dst, col_bright.r, col_bright.g, col_bright.b, gs);
                        }
                        if (d_tl < 9.0f) {
                            const float gt = std::exp(-std::max(0.0f, d_tl) * std::max(0.0f, d_tl) / 14.0f) * 0.45f * outer_op;
                            if (gt > 0.004f) blend_px(dst, col_cyan.r, col_cyan.g, col_cyan.b, gt);
                        }
                        if (d_sw < 1.2f) {
                            const float se = (1.0f - smoothstep(0.0f, 0.8f, std::fabs(d_sw))) * 0.75f * outer_op;
                            blend_px(dst, col_blue.r, col_blue.g, col_blue.b, se);
                            const float sf = (1.0f - smoothstep(-0.35f, 0.65f, d_sw)) * outer_op;
                            blend_px(dst, col_rim.r, col_rim.g, col_rim.b, sf);
                        }
                        if (d_tl < 1.1f) {
                            const float tf = (1.0f - smoothstep(-0.35f, 0.65f, d_tl)) * outer_op;
                            blend_px(dst, col_ice.r, col_ice.g, col_ice.b, tf);
                        }
                        if (d_hi < 1.1f) {
                            const float hf = (1.0f - smoothstep(-0.35f, 0.65f, d_hi)) * 0.9f * outer_op;
                            blend_px(dst, 1.0f, 1.0f, 1.0f, hf);
                        }
                    }
                }
            }
            continue;
        }

        if (cmd.kind == CommandList::Kind::Sparkles) {
            for (const auto& s : cmd.sparks) {
                const float cx = s.x * scale, cy = s.y * scale, r = std::max(1.0f, s.size * scale);
                const int x0 = std::max<int>(clip.left, static_cast<int>(std::floor(cx - r * 2)));
                const int y0 = std::max<int>(clip.top, static_cast<int>(std::floor(cy - r * 2)));
                const int x1 = std::min<int>(clip.right, static_cast<int>(std::ceil(cx + r * 2)));
                const int y1 = std::min<int>(clip.bottom, static_cast<int>(std::ceil(cy + r * 2)));
                for (int y = y0; y < y1; ++y) {
                    uint8_t* row = bgra + static_cast<size_t>(y) * stride;
                    const float dy = std::fabs(y + 0.5f - cy);
                    for (int x = x0; x < x1; ++x) {
                        const float dx = std::fabs(x + 0.5f - cx);
                        const float star = std::exp(-((dx * dx) / (r * r * 0.15f) + (dy * dy) / (r * r * 1.4f))) +
                                           std::exp(-((dx * dx) / (r * r * 1.4f) + (dy * dy) / (r * r * 0.15f)));
                        const float a = std::clamp(star * s.alpha * s.color.a, 0.0f, 1.0f);
                        if (a > 0.01f) blend_px(row + x * 4, s.color.r, s.color.g, s.color.b, a);
                    }
                }
            }
            continue;
        }

        if (cmd.kind == CommandList::Kind::Pointer) {
            // Exact macOS Wingpin AzurePointer reproduction (AzureArt.swift):
            // - Exact cubic Bezier double-lobe wing silhouette in 28x28 artboard, hotspot at (3, 3)
            // - Enamel linear gradient #D4FFFF -> #5AE6FE -> #2977F2 from (16, 6) to (9, 21)
            // - Clipped white inner specular rim (2.12px), crisp #112E53 outer stroke (0.84px)
            // - Trailing status droplet at (21.78, 21.78) with all 8 state symbols (no side badges!)
            // - Exact CometPose squash/stretch on click (`pulse_phase` = click age 0..1)
            const float tx = cmd.a.x * scale;
            const float ty = cmd.a.y * scale;
            const float base_pt = 32.0f * cmd.p0 * scale;
            const float k = base_pt / 28.0f; // 28-unit Azure artboard scale
            const auto raw_st = static_cast<PointerState>(cmd.i0);
            const float pulse = std::clamp(cmd.p1, 0.0f, 1.0f);

            const int side = std::max(1, static_cast<int>(std::ceil(36.0f * k)));
            const float pad = 4.0f * k;
            const int ox = static_cast<int>(std::floor(tx - pad - 3.0f * k));
            const int oy = static_cast<int>(std::floor(ty - pad - 3.0f * k));
            const int x0 = std::max<int>(clip.left, ox), y0 = std::max<int>(clip.top, oy);
            const int x1 = std::min<int>(clip.right, ox + side), y1 = std::min<int>(clip.bottom, oy + side);
            if (x0 >= x1 || y0 >= y1) continue;

            const auto* sprite = pointer_rt.rasterize(text_rt.d2d(), text_rt.wic(), raw_st, pulse, k, side);
            if (!sprite) continue;
            for (int y = y0; y < y1; ++y) {
                auto* dst = bgra + static_cast<size_t>(y) * stride + x0 * 4;
                const auto* src = sprite->data() + (static_cast<size_t>(y - oy) * side + x0 - ox) * 4;
                for (int x = x0; x < x1; ++x, dst += 4, src += 4) {
                    if (src[3] == 0) continue;
                    const float inv = 1.0f - src[3] / 255.0f;
                    for (int channel = 0; channel < 4; ++channel) {
                        dst[channel] = static_cast<uint8_t>(std::min(255.0f, src[channel] + dst[channel] * inv));
                    }
                }
            }
            continue;
        }

        if (cmd.kind == CommandList::Kind::Image && cmd.pixels && cmd.i0 > 0 && cmd.i1 > 0) {
            const float dx = cmd.r.x * scale, dy = cmd.r.y * scale;
            const float dw = cmd.r.w * scale, dh = cmd.r.h * scale;
            if (dw <= 0.0f || dh <= 0.0f) continue;
            const float rad = std::clamp(cmd.p0 * scale, 0.0f, std::min(dw, dh) * 0.5f);
            const int x0 = std::max<int>(clip.left, static_cast<int>(std::floor(dx)));
            const int y0 = std::max<int>(clip.top, static_cast<int>(std::floor(dy)));
            const int x1 = std::min<int>(clip.right, static_cast<int>(std::ceil(dx + dw)));
            const int y1 = std::min<int>(clip.bottom, static_cast<int>(std::ceil(dy + dh)));
            const float cx = dx + dw * 0.5f, cy = dy + dh * 0.5f, hx = dw * 0.5f, hy = dh * 0.5f;
            const int sw = cmd.i0, sh = cmd.i1;
            const uint8_t* src = cmd.pixels->data();
            for (int y = y0; y < y1; ++y) {
                uint8_t* row = bgra + static_cast<size_t>(y) * stride;
                const int sy = std::clamp(static_cast<int>((y + 0.5f - dy) * sh / std::max(1.0f, dh)), 0, sh - 1);
                for (int x = x0; x < x1; ++x) {
                    const float d = rad > 0.1f ? sd_rounded_box(x + 0.5f, y + 0.5f, cx, cy, hx, hy, rad) : -1.0f;
                    if (d > 1.0f) continue;
                    const float a = rad > 0.1f ? (1.0f - smoothstep(-0.6f, 0.7f, d)) : 1.0f;
                    const int sx = std::clamp(static_cast<int>((x + 0.5f - dx) * sw / std::max(1.0f, dw)), 0, sw - 1);
                    const uint8_t* sp = src + (static_cast<size_t>(sy) * sw + sx) * 4;
                    uint8_t* dst = row + x * 4;
                    if (a == 1.0f && sp[3] == 255) {
                        std::memcpy(dst, sp, 4);
                    } else {
                        blend_px(dst, sp[2] / 255.0f, sp[1] / 255.0f, sp[0] / 255.0f, (sp[3] / 255.0f) * a);
                    }
                }
            }
            continue;
        }

        if (cmd.kind == CommandList::Kind::Text) {
            const int bw = std::max(1, static_cast<int>(std::ceil(cmd.r.w * scale)));
            const int bh = std::max(1, static_cast<int>(std::ceil(cmd.r.h * scale)));
            const int ox = static_cast<int>(std::floor(cmd.r.x * scale));
            const int oy = static_cast<int>(std::floor(cmd.r.y * scale));
            if (ox >= clip.right || oy >= clip.bottom || ox + bw <= clip.left || oy + bh <= clip.top) continue;
            const auto* bm = text_rt.rasterize(cmd.text, cmd.p0 * scale, cmd.i0, cmd.i1, bw, bh, cmd.flag,
                                               cmd.key != 0);
            if (!bm || bm->coverage.empty()) continue;
            const int bx = ox + bm->x, by = oy + bm->y;
            const int x0 = std::max<int>(clip.left, bx);
            const int y0 = std::max<int>(clip.top, by);
            const int x1 = std::min<int>(clip.right, bx + bm->w);
            const int y1 = std::min<int>(clip.bottom, by + bm->h);
            for (int y = y0; y < y1; ++y) {
                uint8_t* row = bgra + static_cast<size_t>(y) * stride;
                const auto* coverage = bm->coverage.data() + static_cast<size_t>(y - by) * bm->w;
                for (int x = x0; x < x1; ++x) {
                    const float sa = (coverage[x - bx] / 255.0f) * cmd.c0.a;
                    if (sa <= 0.002f) continue;
                    blend_px(row + x * 4, cmd.c0.r, cmd.c0.g, cmd.c0.b, sa);
                }
            }
            continue;
        }
    }
}

}  // namespace

std::wstring preferred_ui_font() {
    static const std::wstring chosen = []() -> std::wstring {
        ComPtr<IDWriteFactory> dw;
        if (SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                          reinterpret_cast<IUnknown**>(dw.GetAddressOf())))) {
            ComPtr<IDWriteFontCollection> col;
            if (SUCCEEDED(dw->GetSystemFontCollection(col.GetAddressOf()))) {
                for (const wchar_t* name : {L"Microsoft YaHei UI", L"Microsoft YaHei", L"Segoe UI", L"Arial"}) {
                    UINT32 idx = 0;
                    BOOL exists = FALSE;
                    if (SUCCEEDED(col->FindFamilyName(name, &idx, &exists)) && exists) return name;
                }
            }
        }
        return L"Segoe UI";
    }();
    return chosen;
}

bool is_system_dark_mode() {
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 0, KEY_READ, &k) !=
        ERROR_SUCCESS) {
        return false;
    }
    DWORD val = 1, sz = sizeof(val);
    const LONG rc = RegQueryValueExW(k, L"AppsUseLightTheme", nullptr, nullptr, reinterpret_cast<LPBYTE>(&val), &sz);
    RegCloseKey(k);
    return rc == ERROR_SUCCESS && val == 0;
}

struct Surface::Impl {
    HWND hwnd = nullptr;
    uint32_t w = 0, h = 0;
    float scale = 1.0f;
    bool transparent = false;
    bool waitable = false;
    BackendKind kind = BackendKind::CpuSdf;

    // D3D11 / DXGI pipeline
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<IDXGISwapChain1> sc1;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11SamplerState> samp;
    ComPtr<ID3D11Texture2D> upload_tex;
    ComPtr<ID3D11ShaderResourceView> upload_srv;
    HANDLE waitable_obj = nullptr;
    bool frame_submitted = false;
    std::optional<CommandList> submitted_panel;

    // Layered GDI DIB section for transparent click-through overlays (works everywhere Win8.1..11)
    HDC mem_dc = nullptr;
    HBITMAP dib = nullptr;
    HGDIOBJ old_obj = nullptr;
    uint8_t* dib_bits = nullptr;

    // CPU canvas backing (used for both CPU-SDF and D3D11 upload staging)
    std::vector<uint8_t> canvas;
    TextRasterizer text;
    PointerRasterizer pointer;
    SettingsBackground background;

    void release_swapchain() {
        submitted_panel.reset();
        frame_submitted = false;
        if (ctx && sc1) ctx->ClearState();
        upload_srv.Reset();
        upload_tex.Reset();
        rtv.Reset();
        const bool flush = ctx && sc1;
        sc1.Reset();
        if (flush) ctx->Flush();
        if (waitable_obj) {
            CloseHandle(waitable_obj);
            waitable_obj = nullptr;
        }
        waitable = false;
    }

    void release_d3d() {
        release_swapchain();
        samp.Reset();
        ps.Reset();
        vs.Reset();
        ctx.Reset();
        dev.Reset();
    }

    void release_dib() {
        if (mem_dc && old_obj) SelectObject(mem_dc, old_obj);
        if (dib) DeleteObject(dib);
        if (mem_dc) DeleteDC(mem_dc);
        mem_dc = nullptr;
        dib = nullptr;
        old_obj = nullptr;
        dib_bits = nullptr;
    }

    bool init_d3d(bool force_warp) {
        if (transparent || !hwnd) return false;
        const auto d3d_compile = load_d3d_compile();
        if (!d3d_compile) return false; // Fall back cleanly to CPU-SDF if compiler DLL absent.

        D3D_DRIVER_TYPE drivers[2] = {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP};
        const int count = force_warp ? 1 : 2;
        if (force_warp) drivers[0] = D3D_DRIVER_TYPE_WARP;

        static const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                                   D3D_FEATURE_LEVEL_10_0};
        D3D_FEATURE_LEVEL got{};
        for (int i = 0; i < count; ++i) {
            HRESULT hr = D3D11CreateDevice(nullptr, drivers[i], nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
                                           static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
                                           dev.GetAddressOf(), &got, ctx.GetAddressOf());
            if (SUCCEEDED(hr)) {
                kind = drivers[i] == D3D_DRIVER_TYPE_HARDWARE ? BackendKind::D3D11Hardware : BackendKind::D3D11Warp;
                break;
            }
        }
        if (!dev) return false;

        ComPtr<ID3DBlob> vs_blob, ps_blob, err_blob;
        if (FAILED(d3d_compile(kUberShaderHLSL, std::strlen(kUberShaderHLSL), "wpingfx.hlsl", nullptr, nullptr,
                               "VSMain", "vs_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, vs_blob.GetAddressOf(),
                               err_blob.GetAddressOf())) ||
            FAILED(d3d_compile(kUberShaderHLSL, std::strlen(kUberShaderHLSL), "wpingfx.hlsl", nullptr, nullptr,
                               "PSMain", "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, ps_blob.GetAddressOf(),
                               err_blob.GetAddressOf()))) {
            dev.Reset();
            ctx.Reset();
            return false;
        }
        if (FAILED(dev->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), nullptr,
                                           vs.GetAddressOf())) ||
            FAILED(dev->CreatePixelShader(ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(), nullptr,
                                          ps.GetAddressOf()))) {
            dev.Reset();
            ctx.Reset();
            return false;
        }
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        if (FAILED(dev->CreateSamplerState(&sd, samp.GetAddressOf()))) return false;

        return create_swapchain();
    }

    bool create_swapchain() {
        if (!dev || !hwnd || w == 0 || h == 0) return false;
        release_swapchain();
        ComPtr<IDXGIDevice1> dxgi_dev;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIFactory2> factory;
        if (FAILED(dev.As(&dxgi_dev)) || FAILED(dxgi_dev->GetAdapter(adapter.GetAddressOf())) ||
            FAILED(adapter->GetParent(IID_PPV_ARGS(factory.GetAddressOf())))) {
            return false;
        }
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width = w;
        desc.Height = h;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

        HRESULT hr = factory->CreateSwapChainForHwnd(dev.Get(), hwnd, &desc, nullptr, nullptr, sc1.GetAddressOf());
        if (FAILED(hr)) {
            desc.Flags = 0;
            desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
            hr = factory->CreateSwapChainForHwnd(dev.Get(), hwnd, &desc, nullptr, nullptr, sc1.GetAddressOf());
            if (FAILED(hr)) return false;
        } else {
            ComPtr<IDXGISwapChain2> sc2;
            if (SUCCEEDED(sc1.As(&sc2))) {
                sc2->SetMaximumFrameLatency(1);
                waitable_obj = sc2->GetFrameLatencyWaitableObject();
                waitable = (waitable_obj != nullptr);
            }
        }
        factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);

        ComPtr<ID3D11Texture2D> back;
        if (FAILED(sc1->GetBuffer(0, IID_PPV_ARGS(back.GetAddressOf()))) ||
            FAILED(dev->CreateRenderTargetView(back.Get(), nullptr, rtv.GetAddressOf()))) {
            release_swapchain();
            return false;
        }

        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DYNAMIC;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, upload_tex.GetAddressOf())) ||
            FAILED(dev->CreateShaderResourceView(upload_tex.Get(), nullptr, upload_srv.GetAddressOf()))) {
            release_swapchain();
            return false;
        }
        return true;
    }

    bool create_dib() {
        release_dib();
        if (w == 0 || h == 0) return false;
        HDC screen = GetDC(nullptr);
        mem_dc = CreateCompatibleDC(screen);
        ReleaseDC(nullptr, screen);
        if (!mem_dc) return false;
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = static_cast<LONG>(w);
        bmi.bmiHeader.biHeight = -static_cast<LONG>(h); // top-down
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        dib = CreateDIBSection(mem_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dib || !bits) {
            release_dib();
            return false;
        }
        old_obj = SelectObject(mem_dc, dib);
        if (!old_obj || old_obj == HGDI_ERROR) {
            old_obj = nullptr;
            release_dib();
            return false;
        }
        dib_bits = static_cast<uint8_t*>(bits);
        return true;
    }

    bool use_cpu() {
        release_d3d();
        kind = BackendKind::CpuSdf;
        return !hwnd || create_dib();
    }
};

Surface::Surface() : impl_(std::make_unique<Impl>()) {}
Surface::~Surface() {
    impl_->release_swapchain();
    impl_->release_dib();
}

bool Surface::init(HWND hwnd, uint32_t width, uint32_t height, bool transparent_overlay, bool force_warp,
                   bool force_cpu) {
    impl_->release_d3d();
    impl_->release_dib();
    impl_->hwnd = hwnd;
    impl_->w = std::max<uint32_t>(1, width);
    impl_->h = std::max<uint32_t>(1, height);
    impl_->transparent = transparent_overlay;
    impl_->canvas.assign(static_cast<size_t>(impl_->w) * static_cast<size_t>(impl_->h) * 4, 0);

    // Flip-model DXGI swapchains composite over Win32 child controls (e.g. EDIT)
    // on Windows 8.1/10/11. For WS_CLIPCHILDREN hosts, render via DIB + GDI BitBlt
    // so the kernel clips cleanly around every child input control without wasting a swapchain.
    const bool hosts_children = hwnd && ((GetWindowLongW(hwnd, GWL_STYLE) & WS_CLIPCHILDREN) != 0);
    if (!transparent_overlay && !force_cpu && !hosts_children && impl_->init_d3d(force_warp)) {
        return true;
    }
    return impl_->use_cpu();
}

bool Surface::resize(uint32_t width, uint32_t height) {
    const uint32_t nw = std::max<uint32_t>(1, width);
    const uint32_t nh = std::max<uint32_t>(1, height);
    if (nw == impl_->w && nh == impl_->h) return !impl_->hwnd || impl_->sc1 || impl_->dib_bits || impl_->use_cpu();
    impl_->w = nw;
    impl_->h = nh;
    impl_->canvas.assign(static_cast<size_t>(nw) * static_cast<size_t>(nh) * 4, 0);
    if (impl_->kind != BackendKind::CpuSdf) {
        return impl_->create_swapchain() || impl_->use_cpu();
    }
    return impl_->hwnd ? impl_->create_dib() : true;
}

bool Surface::render_panel(CommandList list, FrameStats* stats_out, bool force) {
    const double started = stats_out ? qpc_us() : 0.0;
    if (!force && impl_->submitted_panel && impl_->submitted_panel->same_content(list)) {
        if (stats_out) {
            *stats_out = {};
            stats_out->backend = impl_->kind;
            stats_out->width = impl_->w;
            stats_out->height = impl_->h;
            stats_out->command_count = static_cast<uint32_t>(list.size());
            stats_out->reused = true;
            stats_out->frame_total_us = qpc_us() - started;
        }
        return true;
    }

    const bool rendered = render(list, stats_out);
    if (rendered && impl_->frame_submitted) impl_->submitted_panel = std::move(list);
    if (stats_out && rendered) stats_out->frame_total_us = qpc_us() - started;
    return rendered;
}

bool Surface::render(const CommandList& list, FrameStats* stats_out, const RECT* dirty) {
    impl_->submitted_panel.reset();
    impl_->frame_submitted = false;
    if (impl_->canvas.empty()) return false;
    if (impl_->hwnd && impl_->kind == BackendKind::CpuSdf && !impl_->dib_bits && !impl_->create_dib()) return false;
    const double t0 = stats_out ? qpc_us() : 0.0;
    if (stats_out) *stats_out = {};
    uint8_t* target_buf = impl_->dib_bits ? impl_->dib_bits : impl_->canvas.data();
    rasterize_command_list(list, target_buf, static_cast<int>(impl_->w), static_cast<int>(impl_->h), impl_->scale,
                           impl_->text, impl_->pointer, impl_->background, stats_out);
    const double t1 = stats_out ? qpc_us() : 0.0;

    if (impl_->sc1 && impl_->upload_tex && impl_->rtv) {
        if (impl_->waitable && impl_->waitable_obj) {
            ScopedTimer wait;
            if (stats_out) wait.begin(stats_out->wait_us);
            const DWORD wait_result = WaitForSingleObjectEx(impl_->waitable_obj, 16, TRUE);
            if (stats_out) stats_out->wait_timed_out = wait_result == WAIT_TIMEOUT;
        }
        D3D11_MAPPED_SUBRESOURCE mapped{};
        const double upload_start = stats_out ? qpc_us() : 0.0;
        HRESULT hr = impl_->ctx->Map(impl_->upload_tex.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
        if (SUCCEEDED(hr)) {
            const size_t row_bytes = static_cast<size_t>(impl_->w) * 4;
            if (mapped.RowPitch == row_bytes) {
                std::memcpy(mapped.pData, target_buf, row_bytes * impl_->h);
            } else {
                for (uint32_t y = 0; y < impl_->h; ++y) {
                    std::memcpy(static_cast<uint8_t*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch,
                                target_buf + y * row_bytes, row_bytes);
                }
            }
            impl_->ctx->Unmap(impl_->upload_tex.Get(), 0);
        }
        if (stats_out) stats_out->upload_us = qpc_us() - upload_start;
        if (SUCCEEDED(hr)) {
            D3D11_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(impl_->w), static_cast<float>(impl_->h), 0.0f, 1.0f};
            impl_->ctx->RSSetViewports(1, &vp);
            impl_->ctx->OMSetRenderTargets(1, impl_->rtv.GetAddressOf(), nullptr);
            impl_->ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            impl_->ctx->IASetInputLayout(nullptr);
            impl_->ctx->VSSetShader(impl_->vs.Get(), nullptr, 0);
            impl_->ctx->PSSetShader(impl_->ps.Get(), nullptr, 0);
            impl_->ctx->PSSetShaderResources(0, 1, impl_->upload_srv.GetAddressOf());
            impl_->ctx->PSSetSamplers(0, 1, impl_->samp.GetAddressOf());
            impl_->ctx->Draw(3, 0);
            ScopedTimer present;
            if (stats_out) present.begin(stats_out->present_call_us);
            if (dirty) {
                RECT d = *dirty;
                DXGI_PRESENT_PARAMETERS pp{};
                pp.DirtyRectsCount = 1;
                pp.pDirtyRects = &d;
                hr = impl_->sc1->Present1(0, 0, &pp);
            }
            if (!dirty || hr == DXGI_ERROR_INVALID_CALL) hr = impl_->sc1->Present(0, 0);
            impl_->frame_submitted = hr == S_OK;
        }
        if (FAILED(hr)) {
            if (!impl_->use_cpu()) return false;
            std::memcpy(impl_->dib_bits, impl_->canvas.data(), impl_->canvas.size());
            dirty = nullptr;
        }
    }
    if (impl_->hwnd && impl_->mem_dc && impl_->dib_bits) {
        if (impl_->transparent) {
            RECT wr{};
            GetWindowRect(impl_->hwnd, &wr);
            POINT dst_pos{wr.left, wr.top};
            SIZE sz{static_cast<LONG>(impl_->w), static_cast<LONG>(impl_->h)};
            POINT src_pos{0, 0};
            BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
            UpdateLayeredWindow(impl_->hwnd, nullptr, &dst_pos, &sz, impl_->mem_dc, &src_pos, 0, &bf, ULW_ALPHA);
        } else {
            HDC hdc = GetDC(impl_->hwnd);
            if (hdc) {
                const BOOL ok = dirty
                    ? BitBlt(hdc, dirty->left, dirty->top, dirty->right - dirty->left, dirty->bottom - dirty->top,
                             impl_->mem_dc, dirty->left, dirty->top, SRCCOPY)
                    : BitBlt(hdc, 0, 0, static_cast<int>(impl_->w), static_cast<int>(impl_->h), impl_->mem_dc, 0, 0,
                             SRCCOPY);
                impl_->frame_submitted = (ok != FALSE);
                ReleaseDC(impl_->hwnd, hdc);
            }
        }
    }

    if (stats_out) {
        const double t2 = qpc_us();
        stats_out->backend = impl_->kind;
        stats_out->render_us = t1 - t0;
        stats_out->geometry_us = std::max(0.0, stats_out->render_us - stats_out->background_us -
                                              stats_out->text_us - stats_out->pointer_us);
        stats_out->present_us = t2 - t1;
        stats_out->frame_total_us = t2 - t0;
        stats_out->command_count = static_cast<uint32_t>(list.size());
        stats_out->width = impl_->w;
        stats_out->height = impl_->h;
    }
    return true;
}

bool Surface::copy_last_frame_bgra(std::vector<uint8_t>& out, uint32_t& width, uint32_t& height) const {
    width = impl_->w;
    height = impl_->h;
    const size_t bytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
    const uint8_t* src = impl_->dib_bits ? impl_->dib_bits : impl_->canvas.data();
    if (!src || bytes == 0) return false;
    out.assign(src, src + bytes);
    return true;
}

TextMetrics Surface::measure_text(std::string_view utf8, float font_size, int weight, float max_width) {
    return impl_->text.measure(utf8, font_size, weight, max_width);
}

BackendKind Surface::backend() const { return impl_->kind; }
uint32_t Surface::width() const { return impl_->w; }
uint32_t Surface::height() const { return impl_->h; }
bool Surface::supports_vsync_waitable() const { return impl_->waitable; }
void Surface::set_window_dpi_scale(float scale) {
    const float clamped = std::clamp(scale, 0.5f, 4.0f);
    if (impl_->scale == clamped) return;
    impl_->scale = clamped;
    impl_->submitted_panel.reset();
    impl_->frame_submitted = false;
}
float Surface::dpi_scale() const { return impl_->scale; }

}  // namespace wpin::gfx

#endif
