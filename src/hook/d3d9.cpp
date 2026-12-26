#include "common.hpp"
#include <addon/config.hpp>
#include <present/session.hpp>
#include <reshade.hpp>
#include <d3d9.h>
#include <algorithm>
#include <bit>
#include <mutex>

namespace lsfg {
namespace {
using Api = reshade::api::device_api;
using Chain = IDirect3DSwapChain9;
using Device = IDirect3DDevice9;
using DeviceEx = IDirect3DDevice9Ex;

struct Request {
    HWND hwnd{};
    bool fullscreen{};
    UINT interval{};
    Borderless screen; // still in place from before the reset
};
thread_local Request request;
thread_local bool creating, presenting, legacy_device;
thread_local HWND create_target;

using Create = HRESULT(STDMETHODCALLTYPE*)(IDirect3D9*, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS*,
                                           Device**);
using CreateEx = HRESULT(STDMETHODCALLTYPE*)(IDirect3D9Ex*, UINT, D3DDEVTYPE, HWND, DWORD,
                                             D3DPRESENT_PARAMETERS*, D3DDISPLAYMODEEX*, DeviceEx**);
Create original_create;
CreateEx original_create_ex;

DWORD creation_flags(HWND focus, const D3DPRESENT_PARAMETERS* params, DWORD flags) noexcept {
    if (params && create_target && create_target == (params->hDeviceWindow ? params->hDeviceWindow : focus)) {
        create_target = nullptr;
        if (settings()) flags |= D3DCREATE_MULTITHREADED;
    }
    return flags;
}
HRESULT STDMETHODCALLTYPE create_device(IDirect3D9* api, UINT adapter, D3DDEVTYPE type, HWND focus, DWORD flags,
                                        D3DPRESENT_PARAMETERS* params, Device** out) noexcept {
    return original_create(api, adapter, type, focus, creation_flags(focus, params, flags), params, out);
}
HRESULT STDMETHODCALLTYPE create_device_ex(IDirect3D9Ex* api, UINT adapter, D3DDEVTYPE type, HWND focus,
                                           DWORD flags, D3DPRESENT_PARAMETERS* params, D3DDISPLAYMODEEX* mode,
                                           DeviceEx** out) noexcept {
    return original_create_ex(api, adapter, type, focus, creation_flags(focus, params, flags), params, mode,
                              out);
}
HMODULE runtime() noexcept {
    static auto module = HookManager::system(L"d3d9.dll");
    return module;
}
bool install_creation() noexcept {
    if (!runtime()) return false;
    auto make = std::bit_cast<decltype(&Direct3DCreate9Ex)>(GetProcAddress(runtime(), "Direct3DCreate9Ex"));
    ComPtr<IDirect3D9Ex> api;
    if (!make || FAILED(make(D3D_SDK_VERSION, &api))) return false;
    const bool base = HookManager::queue(HookManager::method(runtime(), api.Get(), 16), create_device,
                                         reinterpret_cast<void**>(&original_create));
    const bool ex = HookManager::queue(HookManager::method(runtime(), api.Get(), 20), create_device_ex,
                                       reinterpret_cast<void**>(&original_create_ex));
    return (base || ex) && HookManager::apply();
}
bool on_create_device(Api api, uint32_t& version) noexcept {
    if (api != Api::d3d9) return false;
    creating = false;
    legacy_device = false;
    create_target = nullptr;
    auto cfg = settings();
    if (!cfg || cfg->presentation == Presentation::None || !cfg->pack) return false;
    if (version == 0x9000 && !cfg->upgrade) {
        legacy_device = true;
        return false;
    }
    static const bool installed = install_creation();
    creating = installed;
    if (version != 0x9000) return false;
    version = 0x9100;
    return true;
}
bool on_create_chain(Api api, reshade::api::swapchain_desc& desc, void* window) noexcept {
    if (api != Api::d3d9) return false;
    request = {};
    create_target = nullptr;
    const bool new_device = std::exchange(creating, false);
    const bool legacy = std::exchange(legacy_device, false);
    auto hwnd = static_cast<HWND>(window);
    if (!eligible(hwnd, "D3D9")) return false;
    if (legacy) {
        report("D3D9Ex required for shared textures");
        return false;
    }
    if (new_device) create_target = hwnd;
    request = {hwnd, desc.fullscreen_state};
    if (!desc.fullscreen_state && desc.present_mode != D3DSWAPEFFECT_FLIPEX) return false;
    desc.fullscreen_state = false;
    desc.fullscreen_refresh_rate = 0;
    if (desc.present_mode == D3DSWAPEFFECT_FLIPEX) desc.present_mode = D3DSWAPEFFECT_DISCARD;
    // Windowed devices cannot be created with an interval of two through four.
    if (desc.sync_interval >= 2 && desc.sync_interval <= 4)
        request.interval = std::exchange(desc.sync_interval, 1u);
    return true;
}
UINT interval(UINT value) noexcept {
    switch (value) {
    case D3DPRESENT_INTERVAL_IMMEDIATE:
        return 0;
    case D3DPRESENT_INTERVAL_TWO:
        return 2;
    case D3DPRESENT_INTERVAL_THREE:
        return 3;
    case D3DPRESENT_INTERVAL_FOUR:
        return 4;
    default:
        return 1;
    }
}
struct Imported {
    uint64_t generation{};
    ComPtr<IDirect3DTexture9> texture;
    ComPtr<IDirect3DSurface9> target;
    ComPtr<IDirect3DQuery9> query;
};
struct Capture9 {
    // ReShade owns both objects until destroy_swapchain, including across Reset.
    Device* device{};
    Chain* chain{};
    HWND hwnd{};
    std::atomic<bool> live{};
    bool primary{}, threaded{}, attempted{}, committed{}, failed{};
    RECT client{};
    LUID adapter{};
    SurfaceDesc desc{};
    D3DFORMAT format{};
    PresentInfo info{};
    Borderless screen;
    Imported slots[4];
    std::unique_ptr<Session> session;
    std::atomic_flag busy{};

    // The device has become windowed. As in Direct3D itself, moving the window
    // back later is up to the game, which may even do that before the reset.
    void cover() noexcept {
        D3DDEVICE_CREATION_PARAMETERS cp{};
        ComPtr<IDirect3D9> api;
        MONITORINFOEXW monitor{};
        D3DPRESENT_PARAMETERS pp{};
        monitor.cbSize = sizeof(monitor);
        chain->GetPresentParameters(&pp);
        if (FAILED(device->GetCreationParameters(&cp)) || FAILED(device->GetDirect3D(&api)) ||
            !GetMonitorInfoW(api->GetAdapterMonitor(cp.AdapterOrdinal), &monitor) ||
            !screen.enter(hwnd, monitor.rcMonitor, monitor.szDevice, pp.BackBufferWidth, pp.BackBufferHeight))
            report("Borderless full screen failed", E_FAIL);
    }
    bool init(const Request& req) noexcept {
        D3DPRESENT_PARAMETERS pp{};
        D3DDEVICE_CREATION_PARAMETERS cp{};
        ComPtr<IDirect3D9> api;
        ComPtr<IDirect3D9Ex> ex;
        ComPtr<Chain> main;
        if (FAILED(chain->GetPresentParameters(&pp)) || !pp.Windowed ||
            FAILED(device->GetCreationParameters(&cp)) || FAILED(device->GetDirect3D(&api)) || FAILED(api.As(&ex)) ||
            FAILED(ex->GetAdapterLUID(cp.AdapterOrdinal, &adapter)) || FAILED(device->GetSwapChain(0, &main)) ||
            hwnd != (pp.hDeviceWindow ? pp.hDeviceWindow : cp.hFocusWindow))
            return false;
        primary = main.Get() == chain;
        threaded = (cp.BehaviorFlags & D3DCREATE_MULTITHREADED) != 0;
        info.interval = req.interval ? req.interval : interval(pp.PresentationInterval);
        desc = {pp.BackBufferWidth, pp.BackBufferHeight, DXGI_FORMAT_UNKNOWN,
                DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709};
        switch (pp.BackBufferFormat) {
        case D3DFMT_X8R8G8B8:
        case D3DFMT_A8R8G8B8:
        case D3DFMT_X8B8G8R8:
        case D3DFMT_A8B8G8R8:
            desc.format = DXGI_FORMAT_B8G8R8A8_UNORM;
            format = D3DFMT_A8R8G8B8;
            break;
        case D3DFMT_A2R10G10B10:
        case D3DFMT_A2B10G10R10:
            desc.format = DXGI_FORMAT_R10G10B10A2_UNORM;
            format = D3DFMT_A2B10G10R10;
            break;
        case D3DFMT_A16B16G16R16F:
            desc.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
            desc.color = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
            format = D3DFMT_A16B16G16R16F;
            break;
        default:
            return false;
        }
        return true;
    }
    HRESULT copy(Slot slot, const RECT* source, const RECT* dest) {
        auto& dst = slots[slot.index];
        HRESULT hr;
        if (dst.generation != slot.generation) {
            Imported next;
            HANDLE handle = slot.texture;
            hr = device->CreateTexture(desc.width, desc.height, 1, D3DUSAGE_RENDERTARGET, format,
                                       D3DPOOL_DEFAULT, &next.texture, &handle);
            if (FAILED(hr)) return hr;
            if (FAILED(hr = next.texture->GetSurfaceLevel(0, &next.target))) return hr;
            if (FAILED(hr = device->CreateQuery(D3DQUERYTYPE_EVENT, &next.query))) return hr;
            next.generation = slot.generation;
            dst = std::move(next);
        }
        // Build the owning callback before issuing GPU work. A single-threaded
        // device must not even release the query on the engine thread.
        Session::Poll completed;
        if (threaded)
            completed = [query = dst.query]() noexcept { return query->GetData(nullptr, 0, 0); };
        else
            completed = []() noexcept { return S_OK; };
        ComPtr<IDirect3DSurface9> buffer;
        if (FAILED(hr = chain->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &buffer))) return hr;
        RECT mapped{};
        if (dest) {
            RECT area{};
            if (!GetClientRect(hwnd, &area) || IsRectEmpty(&area)) return E_INVALIDARG;
            mapped = {MulDiv(dest->left, desc.width, area.right), MulDiv(dest->top, desc.height, area.bottom),
                      MulDiv(dest->right, desc.width, area.right),
                      MulDiv(dest->bottom, desc.height, area.bottom)};
            dest = &mapped;
            if (FAILED(hr = device->ColorFill(dst.target.Get(), nullptr, 0xff000000))) return hr;
        }
        hr = device->StretchRect(buffer.Get(), source, dst.target.Get(), dest, D3DTEXF_NONE);
        if (FAILED(hr)) return hr;
        if (FAILED(hr = dst.query->Issue(D3DISSUE_END))) return hr;
        hr = dst.query->GetData(nullptr, 0, D3DGETDATA_FLUSH);
        if (FAILED(hr)) return hr;
        if (!threaded) {
            const auto until = GetTickCount64() + 1000;
            while (hr == S_FALSE && GetTickCount64() < until) {
                SwitchToThread();
                hr = dst.query->GetData(nullptr, 0, 0);
            }
            if (hr != S_OK) return FAILED(hr) ? hr : HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        }
        session->submit(info, std::move(completed));
        return S_OK;
    }
    template <class Forward> HRESULT present(const RECT* source, const RECT* dest, Forward forward) {
        if (busy.test_and_set()) return forward();
        struct Release {
            std::atomic_flag& busy;
            ~Release() { busy.clear(); }
        } release{busy};
        if (!live) return forward();
        if (!session) {
            RECT area{};
            if (!GetClientRect(hwnd, &area) || (attempted && EqualRect(&client, &area))) return forward();
            attempted = true;
            client = area;
            session = Session::create_preferred(hwnd, adapter, desc, Sharing::Legacy);
            if (!session || !live) return forward();
        }
        if (auto slot = session->begin_frame(desc)) {
            HRESULT hr = E_FAIL;
            try {
                hr = copy(slot, source, dest);
            } catch (...) {
                hr = E_OUTOFMEMORY;
            }
            if (FAILED(hr)) {
                session->cancel();
                if (!failed) report("D3D9 back buffer capture failed", hr);
                failed = true;
                if (!committed) {
                    session.reset();
                    for (auto& item : slots)
                        item = {};
                    return forward();
                }
            } else {
                committed = true;
                failed = false;
            }
        }
        const auto result = session->overlay() ? forward() : D3D_OK;
        session->throttle();
        return result;
    }
};

std::mutex registry_lock;
// Do not tear down a live engine from the CRT's process-detach handlers.
auto& captures = *new std::vector<std::shared_ptr<Capture9>>;
template <class Forward>
HRESULT route(Device* device, Chain* chain, const RECT* source, const RECT* dest, HWND override_window,
              DWORD flags, Forward forward) noexcept {
    if (presenting) return forward();
    struct Guard {
        Guard() { presenting = true; }
        ~Guard() { presenting = false; }
    } guard;
    if (!(flags & D3DPRESENT_DONOTFLIP) && settings()) {
        try {
            std::shared_ptr<Capture9> capture;
            {
                std::lock_guard lock(registry_lock);
                for (const auto& c : captures) {
                    if (chain ? c->chain == chain : c->primary && c->device == device) {
                        capture = c;
                        break;
                    }
                }
            }
            if (capture && (!override_window || override_window == capture->hwnd))
                return capture->present(source, dest, forward);
        } catch (...) {
            report("D3D9 present failed", E_FAIL);
        }
    }
    return forward();
}
using Present = HRESULT(STDMETHODCALLTYPE*)(Device*, const RECT*, const RECT*, HWND, const RGNDATA*);
using PresentEx = HRESULT(STDMETHODCALLTYPE*)(DeviceEx*, const RECT*, const RECT*, HWND, const RGNDATA*, DWORD);
using PresentChain = HRESULT(STDMETHODCALLTYPE*)(Chain*, const RECT*, const RECT*, HWND, const RGNDATA*, DWORD);
Present original_present;
PresentEx original_present_ex;
PresentChain original_present_chain;
HRESULT STDMETHODCALLTYPE present(Device* d, const RECT* src, const RECT* dst, HWND w,
                                  const RGNDATA* dirty) noexcept {
    return route(d, nullptr, src, dst, w, 0, [&] { return original_present(d, src, dst, w, dirty); });
}
HRESULT STDMETHODCALLTYPE present_ex(DeviceEx* d, const RECT* src, const RECT* dst, HWND w,
                                     const RGNDATA* dirty, DWORD flags) noexcept {
    return route(d, nullptr, src, dst, w, flags,
                 [&] { return original_present_ex(d, src, dst, w, dirty, flags); });
}
HRESULT STDMETHODCALLTYPE present_chain(Chain* c, const RECT* src, const RECT* dst, HWND w,
                                        const RGNDATA* dirty, DWORD flags) noexcept {
    return route(nullptr, c, src, dst, w, flags,
                 [&] { return original_present_chain(c, src, dst, w, dirty, flags); });
}
bool install_present(DeviceEx* device, Chain* chain) noexcept {
    return HookManager::queue(HookManager::method(runtime(), device, 17), present,
                              reinterpret_cast<void**>(&original_present)) &&
           HookManager::queue(HookManager::method(runtime(), device, 121), present_ex,
                              reinterpret_cast<void**>(&original_present_ex)) &&
           HookManager::queue(HookManager::method(runtime(), chain, 3), present_chain,
                              reinterpret_cast<void**>(&original_present_chain)) &&
           HookManager::apply();
}
void init_chain(reshade::api::swapchain* swap, bool) noexcept try {
    auto api = swap->get_device();
    if (api->get_api() != Api::d3d9) return;
    create_target = nullptr;
    auto req = std::exchange(request, {});
    if (!req.hwnd) return;
    auto capture = std::make_shared<Capture9>();
    auto device = capture->device = reinterpret_cast<Device*>(static_cast<uintptr_t>(api->get_native()));
    auto chain = capture->chain = reinterpret_cast<Chain*>(static_cast<uintptr_t>(swap->get_native()));
    capture->hwnd = req.hwnd;
    capture->screen = std::move(req.screen);
    {
        std::lock_guard lock(registry_lock);
        captures.push_back(capture);
    }
    // Needed even if the capture is impossible. The game may answer the window
    // messages with another reset, which retires this capture.
    if (req.fullscreen) capture->cover();
    ComPtr<DeviceEx> ex;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&ex)))) {
        report("D3D9Ex required for shared textures");
        return;
    }
    static const bool installed = install_present(ex.Get(), chain);
    if (!installed) {
        report("D3D9 hook installation failed", E_FAIL);
        return;
    }
    if (!capture->init(req)) {
        report("Unsupported D3D9 swap chain");
        return;
    }
    capture->live = true;
} catch (...) {
    report("D3D9 capture initialization failed", E_FAIL);
}
void destroy_chain(reshade::api::swapchain* swap, bool) noexcept {
    if (swap->get_device()->get_api() != Api::d3d9) return;
    auto chain = reinterpret_cast<Chain*>(static_cast<uintptr_t>(swap->get_native()));
    std::shared_ptr<Capture9> retired;
    {
        std::lock_guard lock(registry_lock);
        auto it =
            std::find_if(captures.begin(), captures.end(), [chain](auto& c) { return c->chain == chain; });
        if (it == captures.end()) return;
        retired = std::move(*it);
        retired->live = false;
        captures.erase(it);
    }
    // From one full screen mode to another the window stays as it is.
    if (request.fullscreen && request.hwnd == retired->hwnd) request.screen = std::move(retired->screen);
    // ReShade sends this event before either Reset entry point. Stop polling
    // before releasing DEFAULT-pool surfaces and the per-slot event queries.
    const auto until = GetTickCount64() + 100;
    while (retired->busy.test()) {
        if (GetTickCount64() >= until) {
            report("D3D9 capture shutdown timed out", E_FAIL);
            return;
        }
        SwitchToThread();
    }
    retired->session.reset();
    for (auto& slot : retired->slots)
        slot = {};
}
} // namespace
static BackendInit backend([] {
    using Event = reshade::addon_event;
    reshade::register_event<Event::create_device>(on_create_device);
    reshade::register_event<Event::create_swapchain>(on_create_chain);
    reshade::register_event<Event::init_swapchain>(init_chain);
    reshade::register_event<Event::destroy_swapchain>(destroy_chain);
});
} // namespace lsfg
