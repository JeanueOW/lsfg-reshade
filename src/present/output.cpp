#include "engine.hpp"
#include <bit>
#include <hook/common.hpp>
#include <d3d11sdklayers.h>
namespace lsfg {
namespace {
// D3D11 keeps two kernel handles per device that has exported textures on
// this driver. Reuse the idle devices across sequential swap chains. The
// immediate contexts are never shared between live sessions.
struct IdleDevices {
    LUID adapter;
    ComPtr<ID3D11Device> compute, display;
};
std::atomic<std::shared_ptr<IdleDevices>> idle_devices;
constexpr UINT drawable = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;

DXGI_FORMAT output_format(DXGI_FORMAT f) {
    return f == DXGI_FORMAT_R16G16B16A16_FLOAT || f == DXGI_FORMAT_R10G10B10A2_UNORM ? f
                                                                                     : DXGI_FORMAT_R8G8B8A8_UNORM;
}
template <class T> T entry(const wchar_t* module, const char* name) {
    const auto handle = HookManager::system(module);
    const auto fn = handle ? GetProcAddress(handle, name) : nullptr;
    check(fn ? S_OK : E_FAIL, "System graphics module unavailable");
    return std::bit_cast<T>(fn);
}
ComPtr<IDXGIFactory4> system_factory() {
    ComPtr<IDXGIFactory4> factory;
    check(entry<decltype(&CreateDXGIFactory1)>(L"dxgi.dll", "CreateDXGIFactory1")(IID_PPV_ARGS(&factory)),
          "Cannot create system factory");
    unwrap(factory);
    return factory;
}
void share_fence(ID3D11Device5* device, ComPtr<ID3D11Fence>& fence, Handle& handle) {
    check(device->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&fence)), "Shared fences unsupported");
    check(fence->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &handle.value), "Cannot export fence");
}
bool alive(ID3D11Device* device) {
    return SUCCEEDED(device->GetDeviceRemovedReason());
}
} // namespace

void Session::unload() noexcept {
    idle_devices.store({});
}
void Image::create(ID3D11Device* device, SurfaceDesc desc, UINT bind, UINT flags) {
    D3D11_TEXTURE2D_DESC d{};
    d.Width = desc.width;
    d.Height = desc.height;
    d.Format = desc.format;
    d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
    d.BindFlags = bind;
    d.MiscFlags = flags;
    check(device->CreateTexture2D(&d, nullptr, &texture), "Cannot allocate frame texture");
    if (bind & D3D11_BIND_SHADER_RESOURCE)
        check(device->CreateShaderResourceView(texture.Get(), nullptr, &srv), "Cannot create frame SRV");
    if (bind & D3D11_BIND_RENDER_TARGET)
        check(device->CreateRenderTargetView(texture.Get(), nullptr, &rtv), "Cannot create frame RTV");
    if (bind & D3D11_BIND_UNORDERED_ACCESS)
        check(device->CreateUnorderedAccessView(texture.Get(), nullptr, &uav), "Cannot create frame UAV");
}
void Image::open(ID3D11Device* device, HANDLE legacy) {
    check(device->OpenSharedResource(legacy, IID_PPV_ARGS(&texture)), "Cannot open shared texture");
    check(device->CreateShaderResourceView(texture.Get(), nullptr, &srv), "Cannot create shared SRV");
}
HANDLE Image::share() const {
    ComPtr<IDXGIResource> resource;
    HANDLE handle{};
    check(texture.As(&resource), "Cannot share DXGI resource");
    check(resource->GetSharedHandle(&handle), "Cannot export legacy texture");
    return handle;
}
void Gpu::create(ID3D11Device* raw) {
    ComPtr<ID3D11DeviceContext> immediate;
    raw->GetImmediateContext(&immediate);
    check(raw->QueryInterface(IID_PPV_ARGS(&device)), "Windows 10 1703 required");
    check(immediate.As(&context), "Windows 10 1703 required");
    check(device->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&fence)), "Shared fences unsupported");
    ComPtr<IDXGIDevice> dx;
    if (SUCCEEDED(device.As(&dx))) dx->SetGPUThreadPriority(7);
}
void Gpu::connect(const Gpu& other) {
    Handle handle;
    check(other.fence->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &handle.value), "Cannot export fence");
    check(device->OpenSharedFence(handle.value, IID_PPV_ARGS(&peer)), "Cannot open fence");
}
uint64_t Gpu::submit(HANDLE finished) {
    check(context->Signal(fence.Get(), ++serial), "GPU signal failed");
    context->Flush();
    check(fence->SetEventOnCompletion(serial, finished), "GPU event failed");
    return serial;
}
void Frame::allocate(const Engine& e, SurfaceDesc surface) {
    handle.reset();
    mutex.Reset();
    copied = 0;
    desc = surface;
    const auto device = e.compute.device.Get();
    if (e.sharing == Sharing::Fence) {
        input.create(device, surface, drawable, D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE);
        ComPtr<IDXGIResource1> resource;
        check(input.texture.As(&resource), "Cannot share DXGI resource");
        check(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                                           nullptr, &handle.value),
              "Cannot export texture");
        check(e.display.device->OpenSharedResource1(handle.value, IID_PPV_ARGS(&shown.texture)),
              "Cannot open shared texture");
        check(e.display.device->CreateShaderResourceView(shown.texture.Get(), nullptr, &shown.srv),
              "Cannot create shared SRV");
        return;
    }
    input.create(device, surface, drawable, D3D11_RESOURCE_MISC_SHARED);
    legacy = input.share();
    shown.open(e.display.device.Get(), legacy);
    if (e.sharing == Sharing::Keyed) {
        locked.create(device, surface, drawable, D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX);
        check(locked.texture.As(&mutex), "No keyed mutex");
        legacy = locked.share();
    }
}
void Generated::allocate(const Engine& e, SurfaceDesc surface) {
    desc = {};
    target.create(e.compute.device.Get(), surface, D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
                  D3D11_RESOURCE_MISC_SHARED);
    shown.open(e.display.device.Get(), target.share());
    desc = surface;
}

void Engine::create(HWND window, LUID luid, SurfaceDesc desc, Sharing mode, bool overlay) {
    hwnd = window;
    adapter = luid;
    sharing = mode;
    factory = system_factory();
    ComPtr<IDXGIAdapter1> gpu;
    check(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&gpu)), "Adapter not found");
    unwrap(gpu);
    DXGI_ADAPTER_DESC1 info{};
    check(gpu->GetDesc1(&info), "Cannot query GPU");
    if (info.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) throw Status{E_FAIL, "Software adapter"};

    auto cached = idle_devices.exchange({});
    if (cached && (memcmp(&cached->adapter, &luid, sizeof(luid)) || !alive(cached->compute.Get()) ||
                   !alive(cached->display.Get())))
        cached.reset();
    const auto make = entry<decltype(&D3D11CreateDevice)>(L"d3d11.dll", "D3D11CreateDevice");
    for (auto [device, idle] : {std::pair{&compute, cached ? cached->compute : nullptr},
                                std::pair{&display, cached ? cached->display : nullptr}}) {
        if (!idle) {
            constexpr D3D_FEATURE_LEVEL levels[]{D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
            // Handing commands to a driver thread costs more time than it saves here.
            UINT creation =
                D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS;
            if (testing && testing->debug) creation |= D3D11_CREATE_DEVICE_DEBUG;
            check(make(gpu.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, creation, levels, 2, D3D11_SDK_VERSION, &idle,
                       nullptr, nullptr),
                  "Engine device creation failed");
            unwrap(idle);
        }
        device->create(idle.Get());
    }
    compute.connect(display);
    display.connect(compute);
    if (sharing == Sharing::Fence) {
        share_fence(compute.device.Get(), incoming, fence);
        for (auto& f : frames) {
            share_fence(compute.device.Get(), f.gate, f.gate_handle);
            check(display.device->OpenSharedFence(f.gate_handle.value, IID_PPV_ARGS(&f.display_gate)),
                  "Cannot open fence");
        }
    }
    check(decode.initialize(compute.context.Get()));
    check(color.initialize(display.context.Get()));
    check(gpu_timer.initialize(compute.context.Get()));
    for (auto& frame : frames)
        frame.allocate(*this, desc);
    if (testing && !testing->trace.empty()) records.resize(65536);

    cfg = settings();
    if (!cfg) throw Status{E_FAIL, "Add-on no longer registered"};
    // The swap chain has to come from the factory that owns the device.
    ComPtr<IDXGIDevice> dx;
    ComPtr<IDXGIAdapter> parent;
    ComPtr<IDXGIFactory5> maker;
    check(display.device.As(&dx), "No DXGI device");
    check(dx->GetAdapter(&parent), "No device adapter");
    check(parent->GetParent(IID_PPV_ARGS(&maker)), "No device factory");
    unwrap(maker);
    BOOL supported = FALSE;
    maker->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &supported, sizeof(supported));
    tearing = supported != FALSE;
    flags =
        DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT | (tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
    DXGI_SWAP_CHAIN_DESC1 out{};
    out.Width = desc.width;
    out.Height = desc.height;
    out.Format = output_format(desc.format);
    out.SampleDesc.Count = 1;
    out.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    out.BufferCount = buffers = cfg->latency + 1;
    out.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    out.Scaling = DXGI_SCALING_STRETCH;
    out.Flags = flags;
    ComPtr<IDXGISwapChain1> swap;
    if (overlay) {
        using Create = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*, const DXGI_SWAP_CHAIN_DESC1*,
                                                   IDXGIOutput*, IDXGISwapChain1**);
        auto create = std::bit_cast<Create>(HookManager::method(HookManager::system(L"dxgi.dll"), maker.Get(), 24));
        constexpr auto reason = "Overlay creation failed";
        if (!create || (testing && testing->fail_overlay)) throw Status{E_FAIL, reason};
        out.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        check(create(maker.Get(), display.device.Get(), &out, nullptr, &swap), reason);
        auto compose = entry<decltype(&DCompositionCreateDevice2)>(L"dcomp.dll", "DCompositionCreateDevice2");
        check(compose(nullptr, IID_PPV_ARGS(&composition)), reason);
        check(composition->CreateTargetForHwnd(hwnd, TRUE, &layer), reason);
        check(composition->CreateVisual(&visual), reason);
        check(visual->SetContent(swap.Get()), reason);
    } else {
        auto create = output_factory();
        if (!create || (testing && testing->fail_create)) throw Status{E_FAIL, "Output creation unavailable"};
        check(create(maker.Get(), display.device.Get(), hwnd, &out, nullptr, nullptr, &swap),
              "Output swap chain creation failed");
    }
    check(swap.As(&chain), "No output swap chain 4");
    if (!overlay) maker->MakeWindowAssociation(hwnd, DXGI_MWA_NO_WINDOW_CHANGES | DXGI_MWA_NO_ALT_ENTER);
    check(chain->SetMaximumFrameLatency(cfg->latency), "Cannot set frame latency");
    latency.reset(chain->GetFrameLatencyWaitableObject());
    if (!latency.value) throw Status{E_FAIL, "No output latency handle"};
    shown = {desc.width, desc.height, out.Format, DXGI_COLOR_SPACE_CUSTOM};
    measured = now();
    inspect_monitor();
}
Engine::~Engine() {
    // Only left over when creation failed. The game still wants the window.
    if (!chain && !composition) return;
    release_output();
    display.context->ClearState();
    display.context->Flush();
}
void Engine::release_output() noexcept {
    if (layer) {
        layer->SetRoot(nullptr);
        composition->Commit();
        visual.Reset();
        layer.Reset();
        composition.Reset();
    }
    chain.Reset();
}
void Engine::set_visible(bool show) {
    if (visible == show) return;
    check(layer->SetRoot(show ? visual.Get() : nullptr), "Overlay update failed");
    check(composition->Commit(), "Overlay update failed");
    visible = show;
}
void Engine::recycle() noexcept try {
    if (!failed && settings() && alive(compute.device.Get()) && alive(display.device.Get()))
        idle_devices.store(std::make_shared<IdleDevices>(adapter, compute.device, display.device));
} catch (...) {
}
// The window can move to another monitor, and HDR can change at any time.
void Engine::inspect_monitor() {
    const auto handle = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (GetMonitorInfoW(handle, &info) && EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode) &&
        mode.dmDisplayFrequency > 1)
        refresh = mode.dmDisplayFrequency;
    if (handle == monitor && factory->IsCurrent()) return;
    if (!factory->IsCurrent()) factory = system_factory();
    monitor = handle;
    ComPtr<IDXGIAdapter1> gpu;
    for (UINT i = 0; SUCCEEDED(factory->EnumAdapters1(i, &gpu)); ++i) {
        ComPtr<IDXGIOutput> output;
        for (UINT k = 0; SUCCEEDED(gpu->EnumOutputs(k, &output)); ++k) {
            ComPtr<IDXGIOutput6> six;
            DXGI_OUTPUT_DESC1 desc{};
            if (SUCCEEDED(output.As(&six)) && SUCCEEDED(six->GetDesc1(&desc)) && desc.Monitor == handle)
                hdr_monitor = desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
        }
    }
}

void Engine::present_loop(std::shared_ptr<const Settings> config) {
    if (layer) SetThreadDpiAwarenessContext(GetWindowDpiAwarenessContext(hwnd));
    bool granted = false;
    while (!stopped()) {
        auto item = items.peek();
        if (!item) {
            HANDLE events[]{stop.value, queued.value, copied.value};
            // An occluded game only sends test presents and waits for a better status.
            if (WaitForMultipleObjects(3, events, FALSE, 100) == WAIT_TIMEOUT && status == DXGI_STATUS_OCCLUDED)
                status = chain->Present(0, DXGI_PRESENT_TEST);
            measure_delay();
            continue;
        }
        // The game's own Present supplies this image and consumes no latency grant.
        if (layer && item->direct) {
            set_visible(false);
            const auto stamp = ticks();
            record({item->frame->id, "direct", 1, item->frame->arrival, stamp * 1000. / frequency(), stamp});
            ++presented;
            finish(*item, 0);
            items.pop();
            continue;
        }
        // Skip an image once its successor is due as well.
        if (auto after = items.peek(1); after && after->display <= now() && !item->opens) {
            record({item->frame->id, "expired", item->phase, item->frame->arrival, item->display, ticks()});
            ++stats.dropped;
            finish(*item, 0);
            items.pop();
            continue;
        }
        if (auto current = settings()) config = current;
        if (config->sync > 0 && !std::exchange(granted, true)) {
            // DXGI stops granting frames to a hidden window. Do not stall the game then.
            HANDLE events[]{stop.value, latency.value};
            WaitForMultipleObjects(2, events, FALSE, 100);
            continue;
        }
        granted = false;
        show(*item, *config);
        items.pop();
    }
}
void Engine::measure_delay() {
    if (!sample.value || !reached(display.fence.Get(), sample.value)) return;
    // Time spent waiting is no cost. It would push the next images back, which then wait even longer.
    const double time = now() - sample.arrival;
    cost.add(sample.waited && delay ? std::min(time, delay.load()) : time);
    delay = cost.most();
    sample.value = 0;
}
// Fills the back buffer as early as possible, then presents it on time.
void Engine::show(const Item& item, const Config& config) {
    auto& f = *item.frame;
    HANDLE events[]{stop.value, copied.value, timer.value};
    // Allow two copies in flight. More would only add latency on a slow GPU.
    while (display.serial && !reached(display.fence.Get(), display.serial - 1)) {
        WaitForMultipleObjects(2, events, FALSE, 100);
        if (stopped()) return;
    }
    measure_delay();
    configure(f, config);
    const bool ready = reached(display.peer.Get(), item.ready);
    if (item.output) {
        if (!ready) check(display.context->Wait(display.peer.Get(), item.ready), "Output wait failed");
        draw(item.output->shown, item.output->desc.format,
             f.desc.color == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ? ColorOp::ScRgbToPq : ColorOp::Copy);
    } else
        draw(f.shown, f.desc.format, f.desc.swap_rb ? ColorOp::SwapRB : ColorOp::Copy);
    if (item.opens)
        check(display.context->Signal(item.opens->display_gate.Get(), item.opens->id), "GPU signal failed");
    const auto value = display.submit(copied.value);
    if (item.arrival) sample = {value, item.arrival, ready && freed > item.arrival};
    Record row{f.id, item.direct ? "direct" : item.output ? "generated" : "real", item.phase, f.arrival,
               item.display};
    finish(item, value);

    for (double left; (left = item.display - now() - Timer::slack) > 0 && timer.arm(left);) {
        WaitForMultipleObjects(3, events, FALSE, 100);
        if (stopped()) return;
        measure_delay();
    }
    Timer::spin(item.display);
    row.stamp = ticks();
    if (item.direct) row.planned = row.stamp * 1000. / frequency();
    const HRESULT hr = chain->Present(std::max(0, config.sync),
                                      config.sync < 0 && tearing ? DXGI_PRESENT_ALLOW_TEARING : 0);
    check(hr, "Output Present failed");
    if (layer && !visible) {
        // On reattachment DWM can briefly reuse the image from before ResizeBuffers.
        // Let it latch this Present while the same real frame is visible underneath.
        if (freed && timer.arm(1000. / refresh)) {
            HANDLE resume[]{stop.value, timer.value};
            if (WaitForMultipleObjects(2, resume, FALSE, 100) == WAIT_OBJECT_0) return;
        }
        set_visible(true);
    }
    freed = now();
    status = hr;
    ++presented;
    record(row);
}
// The slot and the image can be reused once the GPU has passed the given copy.
void Engine::finish(const Item& item, uint64_t read) noexcept {
    if (item.output) {
        if (read) item.output->displayed = read;
        item.output->busy = false;
        released.set();
    }
    for (auto f : {item.frame, item.opens}) {
        if (!f) continue;
        if (read) f->displayed = read;
        drop(*f);
    }
}
void Engine::configure(const Frame& f, const Config& config) {
    const auto& d = f.desc;
    const auto format = output_format(d.format);
    const UINT count = config.latency + 1;
    const bool change = shown.width != d.width || shown.height != d.height || shown.format != format ||
                        buffers != count;
    if (change) {
        display.context->ClearState();
        check(chain->ResizeBuffers(count, d.width, d.height, format, flags), "Output resize failed");
        check(chain->SetMaximumFrameLatency(config.latency), "Cannot change latency");
        buffers = count;
    }
    if (change || shown.color != d.color)
        if (const HRESULT hr = chain->SetColorSpace1(d.color); FAILED(hr))
            report("Output color space unsupported", hr);
    shown = {d.width, d.height, format, d.color};
    if (layer) {
        RECT area{};
        if (GetClientRect(hwnd, &area) && !IsRectEmpty(&area)) {
            const float x = float(area.right) / d.width, y = float(area.bottom) / d.height;
            if (x != scale_x || y != scale_y) {
                check(visual->SetTransform(D2D_MATRIX_3X2_F{x, 0, 0, y, 0, 0}), "Overlay update failed");
                check(composition->Commit(), "Overlay update failed");
                scale_x = x;
                scale_y = y;
            }
        }
    }
    const auto& info = f.info;
    if (info.type != applied.type || info.bytes != applied.bytes ||
        memcmp(info.metadata, applied.metadata, info.bytes) || (change && info.bytes)) {
        const HRESULT hr = chain->SetHDRMetaData(info.type, info.bytes,
                                                 info.bytes ? const_cast<unsigned char*>(info.metadata) : nullptr);
        if (FAILED(hr)) report("Output metadata unsupported", hr);
        applied = info;
    }
}
void Engine::draw(const Image& image, DXGI_FORMAT format, ColorOp op) {
    ComPtr<ID3D11Texture2D> buffer;
    check(chain->GetBuffer(0, IID_PPV_ARGS(&buffer)), "Output buffer unavailable");
    if (format == shown.format && op == ColorOp::Copy) {
        display.context->CopyResource(buffer.Get(), image.texture.Get());
        return;
    }
    ComPtr<ID3D11RenderTargetView> rtv;
    check(display.device->CreateRenderTargetView(buffer.Get(), nullptr, &rtv), "Cannot create output RTV");
    check(color.draw(image.srv.Get(), rtv.Get(), shown.width, shown.height, op));
}
void Engine::audit() noexcept {
    if (!testing || !testing->debug) return;
    for (auto* gpu : {&compute, &display}) {
        ComPtr<ID3D11InfoQueue> queue;
        if (FAILED(gpu->device.As(&queue))) continue;
        for (UINT64 i = 0; i < queue->GetNumStoredMessages(); ++i) {
            alignas(D3D11_MESSAGE) BYTE bytes[8192];
            SIZE_T size = sizeof(bytes);
            auto msg = reinterpret_cast<D3D11_MESSAGE*>(bytes);
            if (SUCCEEDED(queue->GetMessage(i, msg, &size)) && msg->Severity <= D3D11_MESSAGE_SEVERITY_WARNING) {
                report("Engine debug layer warning", E_FAIL);
                OutputDebugStringA(msg->pDescription);
            }
        }
        queue->ClearStoredMessages();
    }
}
} // namespace lsfg
