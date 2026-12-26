#include "dxgi.hpp"
#include <addon/config.hpp>
#include <bit>
namespace lsfg {
namespace {
using Api = reshade::api::device_api;
struct Backend {
    Api api{};
    const char* name{};
    CaptureFactory factory{};
};
Backend backends[3]{};
struct Armed {
    HWND hwnd{};
    CaptureFactory factory{};
    ULONGLONG until{};
};
thread_local Armed armed;
using CreateLegacy = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*,
                                                 IDXGISwapChain**);
CreateForHwnd create_hwnd;
CreateLegacy create_legacy;
bool install() noexcept;

DXGI_FORMAT linear(DXGI_FORMAT f) {
    switch (f) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default:
        return f;
    }
}
void dimensions(HWND hwnd, UINT& w, UINT& h) noexcept {
    RECT area{};
    if (GetClientRect(hwnd, &area)) {
        if (!w) w = std::max(1L, area.right);
        if (!h) h = std::max(1L, area.bottom);
    }
}
class SwapChain final : public IDXGISwapChain4 {
    std::atomic<ULONG> refs_{1};
    HWND hwnd_;
    ShadowWindow window_;
    ComPtr<IDXGISwapChain> chain_;
    ComPtr<IDXGISwapChain1> one_;
    ComPtr<IDXGISwapChain2> two_;
    ComPtr<IDXGISwapChain3> three_;
    ComPtr<IDXGISwapChain4> four_;
    std::unique_ptr<Capture> capture_;
    std::unique_ptr<Session> session_;
    SurfaceDesc surface_{};
    PresentInfo info_{};
    LUID luid_{};
    RECT client_{};
    bool overlay_{}, attempted_{};
    bool fullscreen_{}, explicit_color_{}, capture_failed_{};
    Borderless screen_;
    ComPtr<IDXGIOutput> target_;

    void describe() noexcept {
        DXGI_SWAP_CHAIN_DESC d{};
        chain_->GetDesc(&d);
        surface_.width = d.BufferDesc.Width;
        surface_.height = d.BufferDesc.Height;
        surface_.format = linear(d.BufferDesc.Format);
        if (!explicit_color_)
            surface_.color = surface_.format == DXGI_FORMAT_R16G16B16A16_FLOAT
                                 ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                                 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    }
    HRESULT present(UINT interval, UINT flags, bool extended, const DXGI_PRESENT_PARAMETERS* params) noexcept {
        auto forward = [&] {
            return extended ? one_->Present1(interval, flags, params) : chain_->Present(interval, flags);
        };
        if (flags & DXGI_PRESENT_TEST) return overlay_ ? forward() : session_->status();
        if (!session_) {
            RECT area{};
            if (!GetClientRect(hwnd_, &area) || (attempted_ && EqualRect(&client_, &area))) return forward();
            attempted_ = true;
            client_ = area;
            session_ = Session::create(hwnd_, luid_, surface_, capture_->sharing(), true);
            if (!session_) return forward();
        }
        window_.sync();
        info_.interval = interval;
        info_.flags = flags;
        if (!capture_->copy(*session_, chain_.Get(), surface_, info_)) {
            session_->cancel();
            if (!capture_failed_) report("Back buffer capture failed", E_FAIL);
            capture_failed_ = true;
        } else
            capture_failed_ = false;
        // A failed attempt would make the game present this frame twice.
        flags &= ~DXGI_PRESENT_DO_NOT_WAIT;
        if (!overlay_) {
            interval = 0;
            flags &= ~DXGI_PRESENT_ALLOW_TEARING;
            capture_->hold();
        }
        HRESULT hr = forward();
        // The visible Present must not wait for the engine, only what follows.
        if (overlay_) capture_->hold();
        session_->throttle();
        if (overlay_ || FAILED(hr)) return hr;
        return hr == DXGI_STATUS_OCCLUDED || hr == S_OK ? session_->status() : hr;
    }
    HRESULT resize(UINT count, UINT w, UINT h, DXGI_FORMAT format, UINT flags, bool extended, const UINT* nodes,
                   IUnknown* const* queues) noexcept {
        if (!overlay_) dimensions(hwnd_, w, h);
        window_.sync();
        if (!capture_->drain()) report("Capture drain timed out", E_FAIL);
        auto hr = extended ? three_->ResizeBuffers1(count, w, h, format, flags, nodes, queues)
                           : chain_->ResizeBuffers(count, w, h, format, flags);
        if (SUCCEEDED(hr)) {
            describe();
            capture_->resized(queues, count);
        }
        return hr;
    }

public:
    SwapChain(HWND hwnd, bool overlay) : hwnd_(hwnd), overlay_(overlay) {}
    ~SwapChain() {
        session_.reset();
        if (fullscreen_) SetFullscreenState(FALSE, nullptr);
        if (capture_) capture_->drain();
    }
    template <class Create> bool init(IUnknown* device, CaptureFactory factory, Create make, bool full) {
        if (!overlay_ && !window_.create(hwnd_)) {
            report("Shadow window creation failed", E_FAIL);
            return false;
        }
        HRESULT hr = make(overlay_ ? hwnd_ : window_.get(), chain_);
        if (FAILED(hr)) {
            if (!overlay_) report("Shadow swap chain creation failed", hr);
            return false;
        }
        chain_.As(&one_);
        chain_.As(&two_);
        chain_.As(&three_);
        chain_.As(&four_);
        capture_ = factory(chain_.Get(), device);
        if (!capture_) {
            report("Unsupported capture device", E_FAIL);
            return false;
        }
        describe();
        ComPtr<IDXGIDevice> dx;
        if (SUCCEEDED(chain_->GetDevice(IID_PPV_ARGS(&dx)))) {
            ComPtr<IDXGIAdapter> gpu;
            DXGI_ADAPTER_DESC d{};
            if (FAILED(dx->GetAdapter(&gpu)) || FAILED(gpu->GetDesc(&d))) return false;
            luid_ = d.AdapterLuid;
        } else if (!capture_->adapter(luid_)) {
            ComPtr<IDXGIOutput> monitor;
            ComPtr<IDXGIAdapter> gpu;
            DXGI_ADAPTER_DESC d{};
            if (FAILED(chain_->GetContainingOutput(&monitor)) || FAILED(monitor->GetParent(IID_PPV_ARGS(&gpu))) ||
                FAILED(gpu->GetDesc(&d)))
                return false;
            luid_ = d.AdapterLuid;
        }
        if (!overlay_) {
            session_ = Session::create(hwnd_, luid_, surface_, capture_->sharing());
            if (!session_) return false;
        }
        return !full || SUCCEEDED(SetFullscreenState(TRUE, nullptr));
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) noexcept override {
        if (!out) return E_POINTER;
        *out = nullptr;
        static constexpr GUID test{0x8c803e30, 0x9e41, 0x4ddf, {0xb2, 6, 0x46, 0xf2, 0x8e, 0x90, 0xe4, 5}};
        if (id == test) return E_NOINTERFACE;
        if (id == __uuidof(IUnknown) || id == __uuidof(IDXGIObject) || id == __uuidof(IDXGIDeviceSubObject) ||
            id == __uuidof(IDXGISwapChain) || (id == __uuidof(IDXGISwapChain1) && one_) ||
            (id == __uuidof(IDXGISwapChain2) && two_) || (id == __uuidof(IDXGISwapChain3) && three_) ||
            (id == __uuidof(IDXGISwapChain4) && four_)) {
            *out = static_cast<IDXGISwapChain4*>(this);
            AddRef();
            return S_OK;
        }
        return chain_->QueryInterface(id, out);
    }
    ULONG STDMETHODCALLTYPE AddRef() noexcept override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() noexcept override {
        auto count = --refs_;
        if (!count) delete this;
        return count;
    }
#define HR(method) HRESULT STDMETHODCALLTYPE method
    HR(SetPrivateData)(REFGUID g, UINT n, const void* data) override { return chain_->SetPrivateData(g, n, data); }
    HR(SetPrivateDataInterface)(REFGUID g, const IUnknown* p) override {
        return chain_->SetPrivateDataInterface(g, p);
    }
    HR(GetPrivateData)(REFGUID g, UINT* n, void* data) override { return chain_->GetPrivateData(g, n, data); }
    HR(GetParent)(REFIID id, void** out) override { return chain_->GetParent(id, out); }
    HR(GetDevice)(REFIID id, void** out) override { return chain_->GetDevice(id, out); }
    HR(GetBuffer)(UINT i, REFIID id, void** out) override { return chain_->GetBuffer(i, id, out); }
    HR(Present)(UINT i, UINT f) override { return present(i, f, false, nullptr); }
    HR(Present1)(UINT i, UINT f, const DXGI_PRESENT_PARAMETERS* p) override { return present(i, f, true, p); }
    HR(ResizeBuffers)(UINT n, UINT w, UINT h, DXGI_FORMAT f, UINT flags) override {
        return resize(n, w, h, f, flags, false, nullptr, nullptr);
    }
    HR(ResizeBuffers1)(UINT n, UINT w, UINT h, DXGI_FORMAT f, UINT flags, const UINT* nodes,
                       IUnknown* const* q) override {
        return resize(n, w, h, f, flags, true, nodes, q);
    }
    HR(GetDesc)(DXGI_SWAP_CHAIN_DESC* d) override {
        auto hr = chain_->GetDesc(d);
        if (SUCCEEDED(hr)) {
            d->OutputWindow = hwnd_;
            d->Windowed = !fullscreen_;
        }
        return hr;
    }
    HR(GetDesc1)(DXGI_SWAP_CHAIN_DESC1* d) override { return one_->GetDesc1(d); }
    HR(GetHwnd)(HWND* out) override {
        if (!out) return E_POINTER;
        *out = hwnd_;
        return S_OK;
    }
    HR(GetFullscreenDesc)(DXGI_SWAP_CHAIN_FULLSCREEN_DESC* d) override {
        auto hr = one_->GetFullscreenDesc(d);
        if (SUCCEEDED(hr)) d->Windowed = !fullscreen_;
        return hr;
    }
    HR(GetFullscreenState)(BOOL* on, IDXGIOutput** output) override {
        if (on) *on = fullscreen_;
        if (output) target_.CopyTo(output);
        return S_OK;
    }
    HR(SetFullscreenState)(BOOL on, IDXGIOutput* target) override {
        if (!!on == fullscreen_) return S_OK;
        if (on) {
            ComPtr<IDXGIOutput> monitor = target;
            if (!monitor && FAILED(GetContainingOutput(&monitor))) return DXGI_ERROR_NOT_CURRENTLY_AVAILABLE;
            DXGI_OUTPUT_DESC d{};
            if (FAILED(monitor->GetDesc(&d))) return E_FAIL;
            target_ = monitor;
            fullscreen_ = true;
            if (!screen_.enter(hwnd_, d.DesktopCoordinates, d.DeviceName, surface_.width, surface_.height)) {
                SetFullscreenState(FALSE, nullptr);
                return E_FAIL;
            }
        } else {
            fullscreen_ = false;
            target_.Reset();
            screen_.leave(true);
        }
        window_.sync();
        return S_OK;
    }
    HR(ResizeTarget)(const DXGI_MODE_DESC* d) override {
        if (!d) return E_INVALIDARG;
        if (fullscreen_) {
            DXGI_OUTPUT_DESC output{};
            if (FAILED(target_->GetDesc(&output)) ||
                !screen_.enter(hwnd_, output.DesktopCoordinates, output.DeviceName, d->Width, d->Height))
                return E_FAIL;
            window_.sync();
            return S_OK;
        }
        RECT r{0, 0, LONG(d->Width), LONG(d->Height)};
        AdjustWindowRectExForDpi(&r, GetWindowLongW(hwnd_, GWL_STYLE), GetMenu(hwnd_) != nullptr,
                                 GetWindowLongW(hwnd_, GWL_EXSTYLE), GetDpiForWindow(hwnd_));
        return SetWindowPos(hwnd_, nullptr, 0, 0, r.right - r.left, r.bottom - r.top,
                            SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOZORDER)
                   ? S_OK
                   : E_FAIL;
    }
    HR(GetContainingOutput)(IDXGIOutput** out) override {
        window_.sync();
        return chain_->GetContainingOutput(out);
    }
    HR(GetFrameStatistics)(DXGI_FRAME_STATISTICS* s) override {
        auto hr = chain_->GetFrameStatistics(s);
        return SUCCEEDED(hr) && !s->PresentCount ? DXGI_ERROR_FRAME_STATISTICS_DISJOINT : hr;
    }
    HR(GetLastPresentCount)(UINT* n) override { return chain_->GetLastPresentCount(n); }
    HR(GetCoreWindow)(REFIID id, void** out) override { return one_->GetCoreWindow(id, out); }
    BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported() override { return one_->IsTemporaryMonoSupported(); }
    HR(GetRestrictToOutput)(IDXGIOutput** out) override { return one_->GetRestrictToOutput(out); }
    HR(SetBackgroundColor)(const DXGI_RGBA* c) override { return one_->SetBackgroundColor(c); }
    HR(GetBackgroundColor)(DXGI_RGBA* c) override { return one_->GetBackgroundColor(c); }
    HR(SetRotation)(DXGI_MODE_ROTATION r) override { return one_->SetRotation(r); }
    HR(GetRotation)(DXGI_MODE_ROTATION* r) override { return one_->GetRotation(r); }
    HR(SetSourceSize)(UINT w, UINT h) override { return two_->SetSourceSize(w, h); }
    HR(GetSourceSize)(UINT* w, UINT* h) override { return two_->GetSourceSize(w, h); }
    HR(SetMaximumFrameLatency)(UINT n) override { return two_->SetMaximumFrameLatency(n); }
    HR(GetMaximumFrameLatency)(UINT* n) override { return two_->GetMaximumFrameLatency(n); }
    HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject() override {
        return two_->GetFrameLatencyWaitableObject();
    }
    HR(SetMatrixTransform)(const DXGI_MATRIX_3X2_F* m) override { return two_->SetMatrixTransform(m); }
    HR(GetMatrixTransform)(DXGI_MATRIX_3X2_F* m) override { return two_->GetMatrixTransform(m); }
    UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex() override { return three_->GetCurrentBackBufferIndex(); }
    HR(CheckColorSpaceSupport)(DXGI_COLOR_SPACE_TYPE space, UINT* flags) override {
        return three_->CheckColorSpaceSupport(space, flags);
    }
    HR(SetColorSpace1)(DXGI_COLOR_SPACE_TYPE space) override {
        auto hr = three_->SetColorSpace1(space);
        if (SUCCEEDED(hr)) {
            surface_.color = space;
            explicit_color_ = true;
        }
        return hr;
    }
    HR(SetHDRMetaData)(DXGI_HDR_METADATA_TYPE type, UINT n, void* data) override {
        auto hr = four_->SetHDRMetaData(type, n, data);
        if (SUCCEEDED(hr) && n <= sizeof(info_.metadata)) {
            info_.type = type;
            info_.bytes = n;
            if (n && data) memcpy(info_.metadata, data, n);
        }
        return hr;
    }
#undef HR
};

template <class T, class Create>
bool redirect(IDXGIFactory* factory, HWND hwnd, IUnknown* device, UINT flags, bool full, T** result,
              Create make) noexcept try {
    if (!armed.factory || armed.hwnd != hwnd) return false;
    auto ticket = std::exchange(armed, {});
    auto cfg = settings();
    if (!device || !result || GetTickCount64() > ticket.until || !cfg || cfg->presentation == Presentation::None)
        return false;
    if (flags & (DXGI_SWAP_CHAIN_FLAG_HW_PROTECTED | DXGI_SWAP_CHAIN_FLAG_RESTRICTED_CONTENT |
                 DXGI_SWAP_CHAIN_FLAG_DISPLAY_ONLY | DXGI_SWAP_CHAIN_FLAG_RESTRICT_SHARED_RESOURCE_DRIVER)) {
        report("Protected content");
        return false;
    }
    for (bool overlay : {false, true}) {
        if (!overlay && cfg->presentation == Presentation::Overlay) continue;
        auto chain = std::make_unique<SwapChain>(hwnd, overlay);
        if (!chain->init(device, ticket.factory, make, full)) continue;
        if (overlay) factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
        *result = chain.release();
        return true;
    }
    return false;
} catch (...) {
    report("Swap chain takeover failed", E_FAIL);
    return false;
}
HRESULT STDMETHODCALLTYPE legacy(IDXGIFactory* factory, IUnknown* device, DXGI_SWAP_CHAIN_DESC* d,
                                 IDXGISwapChain** result) {
    if (d && redirect(factory, d->OutputWindow, device, d->Flags, !d->Windowed, result,
                      [&](HWND window, ComPtr<IDXGISwapChain>& chain) {
                          auto desc = *d;
                          if (window != d->OutputWindow)
                              dimensions(d->OutputWindow, desc.BufferDesc.Width, desc.BufferDesc.Height);
                          desc.OutputWindow = window;
                          desc.Windowed = TRUE;
                          return create_legacy(factory, device, &desc, &chain);
                      }))
        return S_OK;
    return create_legacy(factory, device, d, result);
}
HRESULT STDMETHODCALLTYPE modern(IDXGIFactory2* factory, IUnknown* device, HWND hwnd,
                                 const DXGI_SWAP_CHAIN_DESC1* d, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* full,
                                 IDXGIOutput* restrict_to, IDXGISwapChain1** result) {
    if (d && redirect(factory, hwnd, device, d->Flags, full && !full->Windowed, result,
                      [&](HWND window, ComPtr<IDXGISwapChain>& chain) {
                          auto desc = *d;
                          if (window != hwnd) dimensions(hwnd, desc.Width, desc.Height);
                          DXGI_SWAP_CHAIN_FULLSCREEN_DESC windowed{};
                          if (window == hwnd && full) {
                              windowed = *full;
                              windowed.Windowed = TRUE;
                          }
                          ComPtr<IDXGISwapChain1> one;
                          auto hr = create_hwnd(factory, device, window, &desc,
                                                windowed.Windowed ? &windowed : nullptr, restrict_to, &one);
                          chain = one;
                          return hr;
                      }))
        return S_OK;
    return create_hwnd(factory, device, hwnd, d, full, restrict_to, result);
}
bool install() noexcept {
    auto module = HookManager::system(L"dxgi.dll");
    if (!module) return false;
    auto create = std::bit_cast<decltype(&CreateDXGIFactory1)>(GetProcAddress(module, "CreateDXGIFactory1"));
    ComPtr<IDXGIFactory2> f;
    if (!create || FAILED(create(IID_PPV_ARGS(&f)))) return false;
    unwrap(f);
    return HookManager::queue(HookManager::method(module, f.Get(), 10), legacy,
                              reinterpret_cast<void**>(&create_legacy)) &&
           HookManager::queue(HookManager::method(module, f.Get(), 15), modern,
                              reinterpret_cast<void**>(&create_hwnd)) &&
           HookManager::apply();
}
bool arm(Api api, reshade::api::swapchain_desc&, void* window) noexcept {
    armed = {};
    for (auto& b : backends)
        if (b.factory && b.api == api) {
            auto hwnd = static_cast<HWND>(window);
            if (eligible(hwnd, b.name)) {
                if (output_factory())
                    armed = {hwnd, b.factory, GetTickCount64() + 2000};
                else
                    report("DXGI hook installation failed", E_FAIL);
            }
            break;
        }
    return false;
}
} // namespace
CreateForHwnd output_factory() noexcept {
    static const bool installed = install();
    return installed ? create_hwnd : nullptr;
}
void register_dxgi(Api api, const char* name, CaptureFactory factory) {
    if (!backends[0].factory || backends[0].api == api)
        reshade::register_event<reshade::addon_event::create_swapchain>(arm);
    for (auto& b : backends)
        if (!b.factory || b.api == api) {
            b = {api, name, factory};
            break;
        }
}
} // namespace lsfg
