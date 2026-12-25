#include "wpin_wgc.hpp"

#ifdef _WIN32

#include <d3d11_4.h>
#include <dwmapi.h>
#include <winstring.h>
#include <roapi.h>
#include <windows.graphics.capture.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <wrl/client.h>

#include <chrono>
#include <cstring>
#include <cwchar>
#include <new>
#include <thread>

namespace wpin::client {
namespace {

using Microsoft::WRL::ComPtr;
using namespace ABI::Windows::Graphics::Capture;
using ABI::Windows::Foundation::IClosable;
using ABI::Windows::Foundation::TimeSpan;
using ABI::Windows::Graphics::SizeInt32;
using ABI::Windows::Graphics::DirectX::DirectXPixelFormat_B8G8R8A8UIntNormalized;
using ABI::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice;
using ABI::Windows::Graphics::DirectX::Direct3D11::IDirect3DSurface;
using Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess;

using Clock = std::chrono::steady_clock;
constexpr auto kFrameWait = std::chrono::milliseconds(20);
constexpr auto kRetryDelay = std::chrono::seconds(1);
constexpr int64_t kMaxFrameAge = 1'000'000; // 100 ms in WinRT ticks
constexpr int kPoolSize = 2;
constexpr int kMaxDimension = 8192;
constexpr int64_t kMaxPixels = 16'777'216;

template<class Fn>
Fn load_proc(HMODULE module, const char* name) {
    const FARPROC raw = module ? GetProcAddress(module, name) : nullptr;
    Fn function = nullptr;
    static_assert(sizeof(function) == sizeof(raw));
    std::memcpy(&function, &raw, sizeof(function));
    return function;
}

struct WinRtFunctions {
    decltype(&RoInitialize) initialize = nullptr;
    decltype(&RoUninitialize) uninitialize = nullptr;
    decltype(&WindowsCreateString) create_string = nullptr;
    decltype(&WindowsDeleteString) delete_string = nullptr;
    decltype(&RoGetActivationFactory) get_factory = nullptr;
    using WrapDevice = HRESULT(WINAPI*)(IDXGIDevice*, IInspectable**);
    WrapDevice wrap_device = nullptr;

    bool available() const {
        return initialize && uninitialize && create_string && delete_string && get_factory && wrap_device;
    }
};

const WinRtFunctions& winrt_api() {
    static const auto api = [] {
        const HMODULE combase = GetModuleHandleW(L"combase.dll");
        const HMODULE d3d11 = GetModuleHandleW(L"d3d11.dll");
        return WinRtFunctions{
            load_proc<decltype(&RoInitialize)>(combase, "RoInitialize"),
            load_proc<decltype(&RoUninitialize)>(combase, "RoUninitialize"),
            load_proc<decltype(&WindowsCreateString)>(combase, "WindowsCreateString"),
            load_proc<decltype(&WindowsDeleteString)>(combase, "WindowsDeleteString"),
            load_proc<decltype(&RoGetActivationFactory)>(combase, "RoGetActivationFactory"),
            load_proc<WinRtFunctions::WrapDevice>(d3d11, "CreateDirect3D11DeviceFromDXGIDevice"),
        };
    }();
    return api;
}

class WinRtApartment {
public:
    WinRtApartment() {
        const auto& api = winrt_api();
        if (!api.available()) return;
        auto hr = api.initialize(RO_INIT_MULTITHREADED);
        if (hr == RPC_E_CHANGED_MODE) hr = api.initialize(RO_INIT_SINGLETHREADED);
        initialized_ = SUCCEEDED(hr);
    }

    ~WinRtApartment() {
        if (initialized_) winrt_api().uninitialize();
    }

    bool initialized() const { return initialized_; }

private:
    bool initialized_ = false;
};

template<class Interface>
bool activation_factory(const wchar_t* runtime_class, ComPtr<Interface>& result) {
    const auto& api = winrt_api();
    HSTRING name = nullptr;
    if (FAILED(api.create_string(runtime_class, static_cast<UINT32>(std::wcslen(runtime_class)), &name))) {
        return false;
    }
    const auto hr = api.get_factory(name, __uuidof(Interface),
                                    reinterpret_cast<void**>(result.ReleaseAndGetAddressOf()));
    api.delete_string(name);
    return SUCCEEDED(hr) && result;
}

bool graphics_capture_supported() {
    ComPtr<IGraphicsCaptureSessionStatics> statics;
    boolean supported = false;
    return activation_factory(RuntimeClass_Windows_Graphics_Capture_GraphicsCaptureSession, statics) &&
        SUCCEEDED(statics->IsSupported(&supported)) && supported;
}

template<class Interface>
void close_winrt(ComPtr<Interface>& object) {
    if (!object) return;
    ComPtr<IClosable> closable;
    if (SUCCEEDED(object.As(&closable))) closable->Close();
    object.Reset();
}

bool physical_window_geometry(HWND target, DWORD pid, const RECT& expected, RECT& visible) {
    using GetThreadContext = DPI_AWARENESS_CONTEXT(WINAPI*)();
    using GetAwareness = DPI_AWARENESS(WINAPI*)(DPI_AWARENESS_CONTEXT);
    static const auto user32 = GetModuleHandleW(L"user32.dll");
    static const auto thread_context = load_proc<GetThreadContext>(user32, "GetThreadDpiAwarenessContext");
    static const auto get_awareness = load_proc<GetAwareness>(user32, "GetAwarenessFromDpiAwarenessContext");
    if (!thread_context || !get_awareness || get_awareness(thread_context()) != DPI_AWARENESS_PER_MONITOR_AWARE) {
        return false;
    }

    DWORD actual_pid = 0;
    if (!target || !GetWindowThreadProcessId(target, &actual_pid) || !pid || pid != actual_pid ||
        !IsWindowVisible(target) || IsIconic(target)) return false;

    RECT actual{};
    return GetWindowRect(target, &actual) && EqualRect(&expected, &actual) &&
        SUCCEEDED(DwmGetWindowAttribute(target, DWMWA_EXTENDED_FRAME_BOUNDS, &visible, sizeof(visible))) &&
        visible.left >= actual.left && visible.top >= actual.top &&
        visible.right <= actual.right && visible.bottom <= actual.bottom &&
        visible.left < visible.right && visible.top < visible.bottom;
}

int64_t frame_clock() {
    LARGE_INTEGER counter{}, frequency{};
    if (!QueryPerformanceCounter(&counter) || !QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0) {
        return 0;
    }
    constexpr int64_t ticks_per_second = 10'000'000;
    const int64_t whole = counter.QuadPart / frequency.QuadPart;
    const int64_t rest = counter.QuadPart % frequency.QuadPart;
    const auto fraction = static_cast<int64_t>(static_cast<double>(rest) * ticks_per_second / static_cast<double>(frequency.QuadPart));
    return whole * ticks_per_second + fraction;
}

}  // namespace

struct WgcWindowCapture::Impl {
    ComPtr<IGraphicsCaptureItem> item;
    ComPtr<IDirect3D11CaptureFramePool> pool;
    ComPtr<IGraphicsCaptureSession> session;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11Texture2D> staging;
    HWND target = nullptr;
    DWORD pid = 0;
    SizeInt32 size{};
    Clock::time_point retry_at{};

    void release() {
        close_winrt(session);
        close_winrt(pool);
        item.Reset();
        staging.Reset();
        context.Reset();
        device.Reset();
        target = nullptr;
        pid = 0;
        size = {};
    }

    bool open(HWND hwnd, DWORD owner, SizeInt32 expected) {
        if (!graphics_capture_supported()) return false;
        ComPtr<IGraphicsCaptureItemInterop> item_factory;
        ComPtr<IDirect3D11CaptureFramePoolStatics2> pool_factory;
        if (!activation_factory(RuntimeClass_Windows_Graphics_Capture_GraphicsCaptureItem, item_factory) ||
            !activation_factory(RuntimeClass_Windows_Graphics_Capture_Direct3D11CaptureFramePool, pool_factory)) {
            return false;
        }

        if (FAILED(item_factory->CreateForWindow(hwnd, IID_PPV_ARGS(item.GetAddressOf()))) || !item) return false;
        SizeInt32 item_size{};
        if (FAILED(item->get_Size(&item_size)) || item_size.Width != expected.Width ||
            item_size.Height != expected.Height) return false;

        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                    nullptr, 0, D3D11_SDK_VERSION, device.GetAddressOf(), nullptr,
                                    context.GetAddressOf()))) return false;

        ComPtr<ID3D11Multithread> multithread;
        if (SUCCEEDED(context.As(&multithread))) multithread->SetMultithreadProtected(TRUE);
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IInspectable> wrapped;
        ComPtr<IDirect3DDevice> graphics_device;
        if (FAILED(device.As(&dxgi)) ||
            FAILED(winrt_api().wrap_device(dxgi.Get(), wrapped.GetAddressOf())) || !wrapped ||
            FAILED(wrapped.As(&graphics_device))) return false;

        if (FAILED(pool_factory->CreateFreeThreaded(graphics_device.Get(), DirectXPixelFormat_B8G8R8A8UIntNormalized,
                                                   kPoolSize, expected, pool.GetAddressOf())) || !pool ||
            FAILED(pool->CreateCaptureSession(item.Get(), session.GetAddressOf())) || !session) return false;
        ComPtr<IGraphicsCaptureSession2> cursor;
        if (SUCCEEDED(session.As(&cursor))) cursor->put_IsCursorCaptureEnabled(false);
        // Keep the system capture border and the default single-window scope.
        if (FAILED(session->StartCapture())) return false;

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = static_cast<UINT>(expected.Width);
        desc.Height = static_cast<UINT>(expected.Height);
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, staging.GetAddressOf()))) return false;

        target = hwnd;
        pid = owner;
        size = expected;
        return true;
    }

    bool copy(IDirect3D11CaptureFrame* frame, const RECT& outer, const RECT& visible,
              std::vector<uint8_t>& pixels) {
        ComPtr<IDirect3DSurface> surface;
        ComPtr<IDirect3DDxgiInterfaceAccess> access;
        ComPtr<ID3D11Texture2D> texture;
        if (FAILED(frame->get_Surface(surface.GetAddressOf())) || !surface || FAILED(surface.As(&access)) ||
            FAILED(access->GetInterface(IID_PPV_ARGS(texture.GetAddressOf()))) || !texture) return false;

        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        const auto width = static_cast<UINT>(size.Width);
        const auto height = static_cast<UINT>(size.Height);
        if (desc.Width != width || desc.Height != height || desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM ||
            desc.SampleDesc.Count != 1 || desc.ArraySize != 1 || desc.MipLevels != 1) return false;
        const size_t pitch = static_cast<size_t>(outer.right - outer.left) * 4;
        const size_t output_bytes = pitch * static_cast<size_t>(outer.bottom - outer.top);
        const size_t start_row = static_cast<size_t>(visible.top - outer.top);
        const size_t start_column = static_cast<size_t>(visible.left - outer.left) * 4;
        const size_t row_bytes = static_cast<size_t>(width) * 4;
        try {
            pixels.resize(output_bytes);
        } catch (const std::bad_alloc&) {
            return false;
        }
        if (output_bytes != row_bytes * height) {
            constexpr uint8_t black[] = {0, 0, 0, 255};
            for (size_t offset = 0; offset < output_bytes; offset += sizeof(black)) {
                std::memcpy(pixels.data() + offset, black, sizeof(black));
            }
        }

        context->CopyResource(staging.Get(), texture.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
        const bool valid = mapped.pData && mapped.RowPitch >= row_bytes;
        if (valid) {
            const auto* base = static_cast<const uint8_t*>(mapped.pData);
            for (UINT row = 0; row < height; ++row) {
                const auto offset = static_cast<size_t>(row);
                auto* destination = pixels.data() + (start_row + offset) * pitch + start_column;
                std::memcpy(destination, base + offset * mapped.RowPitch, row_bytes);
            }
        }
        context->Unmap(staging.Get(), 0);
        return valid && SUCCEEDED(device->GetDeviceRemovedReason());
    }
};

WgcWindowCapture::WgcWindowCapture() : impl_(std::make_unique<Impl>()) {}
WgcWindowCapture::~WgcWindowCapture() { reset(); }

bool WgcWindowCapture::is_supported() {
    const WinRtApartment apartment;
    if (!apartment.initialized() || !graphics_capture_supported()) return false;
    ComPtr<IGraphicsCaptureItemInterop> item_factory;
    ComPtr<IDirect3D11CaptureFramePoolStatics2> pool_factory;
    return activation_factory(RuntimeClass_Windows_Graphics_Capture_GraphicsCaptureItem, item_factory) &&
        activation_factory(RuntimeClass_Windows_Graphics_Capture_Direct3D11CaptureFramePool, pool_factory);
}

void WgcWindowCapture::reset() {
    const WinRtApartment apartment;
    impl_->release();
    impl_->retry_at = {};
}

bool WgcWindowCapture::read(HWND target, const RECT& window_rect, std::vector<uint8_t>& bgra, double& captured_s) {
    bgra.clear();
    captured_s = 0.0;
    const auto width = static_cast<int64_t>(window_rect.right) - window_rect.left;
    const auto height = static_cast<int64_t>(window_rect.bottom) - window_rect.top;
    DWORD pid = 0;
    if (target) GetWindowThreadProcessId(target, &pid);
    RECT visible{};
    if (width < 16 || height < 16 || width > kMaxDimension || height > kMaxDimension ||
        width * height > kMaxPixels || !physical_window_geometry(target, pid, window_rect, visible) ||
        static_cast<int64_t>(visible.right) - visible.left < 16 ||
        static_cast<int64_t>(visible.bottom) - visible.top < 16) {
        if (impl_->session) reset();
        return false;
    }

    const auto after_inspection = frame_clock();
    if (!after_inspection) return false;
    const WinRtApartment apartment;
    if (!apartment.initialized()) return false;

    const SizeInt32 size{visible.right - visible.left, visible.bottom - visible.top};
    if (!impl_->session || impl_->target != target || impl_->pid != pid ||
        impl_->size.Width != size.Width || impl_->size.Height != size.Height) {
        if (Clock::now() < impl_->retry_at) return false;
        impl_->release();
        if (!impl_->open(target, pid, size)) {
            impl_->release();
            impl_->retry_at = Clock::now() + kRetryDelay;
            return false;
        }
    }

    // The frame pool can hold earlier window contents. Drop anything rendered
    // before this read, which the caller starts after a fresh mask inspection.
    // A static or stalled compositor can leave the pool empty.
    const auto deadline = Clock::now() + kFrameWait;
    do {
        ComPtr<IDirect3D11CaptureFrame> frame;
        if (FAILED(impl_->pool->TryGetNextFrame(frame.GetAddressOf()))) {
            impl_->release();
            return false;
        }
        if (!frame) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }

        TimeSpan stamp{};
        const auto now = frame_clock();
        if (FAILED(frame->get_SystemRelativeTime(&stamp)) || stamp.Duration < after_inspection ||
            stamp.Duration > now) {
            close_winrt(frame);
            continue;
        }

        SizeInt32 content{};
        if (FAILED(frame->get_ContentSize(&content)) || content.Width != size.Width || content.Height != size.Height) {
            close_winrt(frame);
            impl_->release();
            return false;
        }
        const bool copied = impl_->copy(frame.Get(), window_rect, visible, bgra);
        close_winrt(frame);
        RECT current_visible{};
        const auto reference = Clock::now();
        const auto completed = frame_clock();
        if (!copied || completed < stamp.Duration || completed - stamp.Duration > kMaxFrameAge ||
            !physical_window_geometry(target, pid, window_rect, current_visible) ||
            !EqualRect(&visible, &current_visible)) {
            bgra.clear();
            impl_->release();
            return false;
        }
        captured_s = std::chrono::duration<double>(reference.time_since_epoch()).count() -
                     static_cast<double>(completed - stamp.Duration) / 10'000'000.0;
        return true;
    } while (Clock::now() < deadline);
    return false;
}

}  // namespace wpin::client

#endif
