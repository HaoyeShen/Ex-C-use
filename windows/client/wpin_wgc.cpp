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

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <mutex>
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

bool env_flag_enabled(const wchar_t* name) {
    wchar_t buf[16]{};
    const DWORD n = GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)));
    return n > 0 && n < std::size(buf) && (buf[0] == L'1' || buf[0] == L'y' || buf[0] == L'Y' || buf[0] == L't' || buf[0] == L'T');
}

using FrameArrivedHandlerInterface =
    ABI::Windows::Foundation::ITypedEventHandler<
        ABI::Windows::Graphics::Capture::Direct3D11CaptureFramePool*, IInspectable*>;

class FrameArrivedEvent final : public FrameArrivedHandlerInterface {
public:
    static FrameArrivedEvent* create(HANDLE ev) {
        if (!ev) return nullptr;
        HANDLE dup = nullptr;
        if (!DuplicateHandle(GetCurrentProcess(), ev, GetCurrentProcess(), &dup, 0, FALSE, DUPLICATE_SAME_ACCESS))
            return nullptr;
        auto* self = new (std::nothrow) FrameArrivedEvent(dup);
        if (!self) {
            CloseHandle(dup);
            return nullptr;
        }
        return self;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(FrameArrivedHandlerInterface)) {
            *ppv = static_cast<FrameArrivedHandlerInterface*>(this);
            AddRef();
            return S_OK;
        }
        // Provide FreeThreadedMarshaler so CreateFreeThreaded accepts cross-thread callbacks safely.
        if (riid == IID_IMarshal) {
            std::call_once(ftm_once_, [this] {
                CoCreateFreeThreadedMarshaler(static_cast<FrameArrivedHandlerInterface*>(this),
                                              ftm_.GetAddressOf());
            });
            if (ftm_) return ftm_->QueryInterface(riid, ppv);
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(refs_.fetch_add(1, std::memory_order_relaxed) + 1);
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG n = static_cast<ULONG>(refs_.fetch_sub(1, std::memory_order_acq_rel) - 1);
        if (n == 0) delete this;
        return n;
    }

    HRESULT STDMETHODCALLTYPE Invoke(IDirect3D11CaptureFramePool*, IInspectable*) override {
        if (event_) SetEvent(event_);
        return S_OK;
    }

private:
    explicit FrameArrivedEvent(HANDLE dup) : event_(dup) {}
    ~FrameArrivedEvent() {
        if (event_) CloseHandle(event_);
    }

    std::atomic_long refs_{1};
    HANDLE event_ = nullptr;
    std::once_flag ftm_once_;
    ComPtr<IUnknown> ftm_;
};

}  // namespace

struct WgcWindowCapture::Impl {
    ComPtr<IGraphicsCaptureItem> item;
    ComPtr<IDirect3D11CaptureFramePool> pool;
    ComPtr<IGraphicsCaptureSession> session;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11Texture2D> staging;
    ComPtr<FrameArrivedHandlerInterface> arrived_handler;
    EventRegistrationToken arrived_token{};
    bool arrived_registered = false;
    HANDLE frame_event = nullptr;
    HWND target = nullptr;
    DWORD pid = 0;
    SizeInt32 size{};
    bool opt_mode = false;
    bool captures_outer = false;
    Clock::time_point retry_at{};

    void release() {
        // Stop capture and unregister callback BEFORE releasing the event handle.
        if (arrived_registered && pool) {
            pool->remove_FrameArrived(arrived_token);
            arrived_registered = false;
        }
        close_winrt(session);
        close_winrt(pool);
        arrived_handler.Reset();
        if (frame_event) {
            CloseHandle(frame_event);
            frame_event = nullptr;
        }
        item.Reset();
        staging.Reset();
        context.Reset();
        device.Reset();
        target = nullptr;
        pid = 0;
        size = {};
        captures_outer = false;
    }

    bool open(HWND hwnd, DWORD owner, SizeInt32 outer_size, SizeInt32 visible_size) {
        if (!graphics_capture_supported()) return false;
        opt_mode = env_flag_enabled(L"WPIN_WGC_OPT");
        const bool diag = env_flag_enabled(L"WPIN_WGC_DIAG");
        ComPtr<IGraphicsCaptureItemInterop> item_factory;
        ComPtr<IDirect3D11CaptureFramePoolStatics2> pool_factory;
        if (!activation_factory(RuntimeClass_Windows_Graphics_Capture_GraphicsCaptureItem, item_factory) ||
            !activation_factory(RuntimeClass_Windows_Graphics_Capture_Direct3D11CaptureFramePool, pool_factory)) {
            if (diag) std::fprintf(stderr, "wgc diag: activation_factory failed\n");
            return false;
        }

        if (FAILED(item_factory->CreateForWindow(hwnd, IID_PPV_ARGS(item.GetAddressOf()))) || !item) {
            if (diag) std::fprintf(stderr, "wgc diag: CreateForWindow failed\n");
            return false;
        }
        SizeInt32 item_size{};
        if (FAILED(item->get_Size(&item_size))) {
            if (diag) std::fprintf(stderr, "wgc diag: get_Size failed\n");
            return false;
        }
        const bool matches_visible = item_size.Width == visible_size.Width && item_size.Height == visible_size.Height;
        const bool matches_outer = item_size.Width == outer_size.Width && item_size.Height == outer_size.Height;
        if (!matches_visible && !matches_outer) {
            if (diag) std::fprintf(stderr, "wgc diag: item size mismatch item=%dx%d vis=%dx%d outer=%dx%d\n",
                                   item_size.Width, item_size.Height, visible_size.Width, visible_size.Height,
                                   outer_size.Width, outer_size.Height);
            return false;
        }
        captures_outer = matches_outer && !matches_visible;
        const SizeInt32 expected = item_size;

        const char* used_driver = "HARDWARE";
        HRESULT dhr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                        nullptr, 0, D3D11_SDK_VERSION, device.GetAddressOf(), nullptr,
                                        context.GetAddressOf());
        if (FAILED(dhr)) {
            used_driver = "WARP";
            dhr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                    nullptr, 0, D3D11_SDK_VERSION, device.GetAddressOf(), nullptr,
                                    context.GetAddressOf());
        }
        if (FAILED(dhr)) {
            if (diag) std::fprintf(stderr, "wgc diag: D3D11CreateDevice failed hr=0x%08lx\n", static_cast<unsigned long>(dhr));
            return false;
        }

        ComPtr<ID3D11Multithread> multithread;
        if (SUCCEEDED(context.As(&multithread))) multithread->SetMultithreadProtected(TRUE);
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IInspectable> wrapped;
        ComPtr<IDirect3DDevice> graphics_device;
        if (FAILED(device.As(&dxgi)) ||
            FAILED(winrt_api().wrap_device(dxgi.Get(), wrapped.GetAddressOf())) || !wrapped ||
            FAILED(wrapped.As(&graphics_device))) {
            if (diag) std::fprintf(stderr, "wgc diag: wrap_device failed\n");
            return false;
        }

        if (FAILED(pool_factory->CreateFreeThreaded(graphics_device.Get(), DirectXPixelFormat_B8G8R8A8UIntNormalized,
                                                   opt_mode ? 3 : kPoolSize, expected, pool.GetAddressOf())) || !pool) {
            if (diag) std::fprintf(stderr, "wgc diag: CreateFreeThreaded failed\n");
            return false;
        }
        if (opt_mode) {
            frame_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (frame_event) {
                arrived_handler.Attach(FrameArrivedEvent::create(frame_event));
                if (arrived_handler && SUCCEEDED(pool->add_FrameArrived(arrived_handler.Get(), &arrived_token))) {
                    arrived_registered = true;
                } else {
                    arrived_handler.Reset();
                    CloseHandle(frame_event);
                    frame_event = nullptr;
                }
            }
        }
        if (FAILED(pool->CreateCaptureSession(item.Get(), session.GetAddressOf())) || !session) {
            if (diag) std::fprintf(stderr, "wgc diag: CreateCaptureSession failed\n");
            return false;
        }
        ComPtr<IGraphicsCaptureSession2> cursor;
        if (SUCCEEDED(session.As(&cursor))) cursor->put_IsCursorCaptureEnabled(false);
        ComPtr<IGraphicsCaptureSession3> border3;
        const bool has_session3 = SUCCEEDED(session.As(&border3)) && border3 != nullptr;
        if (diag) {
            ComPtr<IDXGIAdapter> adapter;
            DXGI_ADAPTER_DESC ad{};
            if (SUCCEEDED(dxgi->GetAdapter(adapter.GetAddressOf())) && adapter) adapter->GetDesc(&ad);
            std::fprintf(stderr, "wgc diag: open ok driver=%s opt=%d outer=%d arrived_ev=%d session3=%d adapter=%ls size=%dx%d\n",
                         used_driver, opt_mode ? 1 : 0, captures_outer ? 1 : 0, arrived_registered ? 1 : 0,
                         has_session3 ? 1 : 0, ad.Description, expected.Width, expected.Height);
            std::fflush(stderr);
        }
        // Keep the system capture border and the default single-window scope.
        if (FAILED(session->StartCapture())) {
            if (diag) std::fprintf(stderr, "wgc diag: StartCapture failed\n");
            return false;
        }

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
        const size_t start_row = captures_outer ? 0 : static_cast<size_t>(visible.top - outer.top);
        const size_t start_column = captures_outer ? 0 : static_cast<size_t>(visible.left - outer.left) * 4;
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
            if (opt_mode && output_bytes == row_bytes * height && mapped.RowPitch == row_bytes &&
                start_row == 0 && start_column == 0) {
                std::memcpy(pixels.data(), base, output_bytes);
            } else {
                for (UINT row = 0; row < height; ++row) {
                    const auto offset = static_cast<size_t>(row);
                    auto* destination = pixels.data() + (start_row + offset) * pitch + start_column;
                    std::memcpy(destination, base + offset * mapped.RowPitch, row_bytes);
                }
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

    const SizeInt32 outer_size{static_cast<int32_t>(width), static_cast<int32_t>(height)};
    const SizeInt32 visible_size{visible.right - visible.left, visible.bottom - visible.top};
    const SizeInt32 expected_item = impl_->captures_outer ? outer_size : visible_size;
    if (!impl_->session || impl_->target != target || impl_->pid != pid ||
        impl_->size.Width != expected_item.Width || impl_->size.Height != expected_item.Height) {
        if (Clock::now() < impl_->retry_at) return false;
        impl_->release();
        if (!impl_->open(target, pid, outer_size, visible_size)) {
            impl_->release();
            impl_->retry_at = Clock::now() + kRetryDelay;
            return false;
        }
    }
    const SizeInt32 size = impl_->size;

    // The frame pool can hold earlier window contents. Drop anything rendered
    // before this read, which the caller starts after a fresh mask inspection.
    // A static or stalled compositor can leave the pool empty.
    const auto deadline = Clock::now() + (impl_->arrived_registered ? std::chrono::milliseconds(40) : kFrameWait);
    int dropped_stale = 0;
    int empty_waits = 0;
    do {
        ComPtr<IDirect3D11CaptureFrame> newest_frame;
        TimeSpan newest_stamp{};
        while (true) {
            ComPtr<IDirect3D11CaptureFrame> frame;
            if (FAILED(impl_->pool->TryGetNextFrame(frame.GetAddressOf()))) {
                close_winrt(newest_frame);
                impl_->release();
                return false;
            }
            if (!frame) break;
            TimeSpan stamp{};
            const auto now = frame_clock();
            if (FAILED(frame->get_SystemRelativeTime(&stamp)) || stamp.Duration < after_inspection ||
                stamp.Duration > now) {
                ++dropped_stale;
                close_winrt(frame);
                continue;
            }
            if (newest_frame) close_winrt(newest_frame);
            newest_frame = std::move(frame);
            newest_stamp = stamp;
        }
        if (!newest_frame) {
            ++empty_waits;
            if (impl_->arrived_registered && impl_->frame_event) {
                const auto now_t = Clock::now();
                if (now_t >= deadline) break;
                const auto rem_ms = static_cast<DWORD>(std::max<int64_t>(
                    1, std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now_t).count()));
                WaitForSingleObject(impl_->frame_event, rem_ms);
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            continue;
        }

        SizeInt32 content{};
        if (FAILED(newest_frame->get_ContentSize(&content)) || content.Width != size.Width || content.Height != size.Height) {
            close_winrt(newest_frame);
            impl_->release();
            return false;
        }
        const bool copied = impl_->copy(newest_frame.Get(), window_rect, visible, bgra);
        close_winrt(newest_frame);
        RECT current_visible{};
        const auto reference = Clock::now();
        const auto completed = frame_clock();
        if (!copied || completed < newest_stamp.Duration || completed - newest_stamp.Duration > kMaxFrameAge ||
            !physical_window_geometry(target, pid, window_rect, current_visible) ||
            !EqualRect(&visible, &current_visible)) {
            bgra.clear();
            impl_->release();
            return false;
        }
        captured_s = std::chrono::duration<double>(reference.time_since_epoch()).count() -
                     static_cast<double>(completed - newest_stamp.Duration) / 10'000'000.0;
        return true;
    } while (Clock::now() < deadline);
    static std::atomic<int> miss_logs{0};
    if (env_flag_enabled(L"WPIN_WGC_DIAG") && miss_logs.fetch_add(1) < 5) {
        std::fprintf(stderr, "wgc diag: read timeout empty=%d stale=%d opt=%d outer=%d\n",
                     empty_waits, dropped_stale, impl_->opt_mode ? 1 : 0, impl_->captures_outer ? 1 : 0);
        std::fflush(stderr);
    }
    return false;
}

}  // namespace wpin::client

#endif
