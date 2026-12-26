#include "backend.hpp"
#include <dxgi1_6.h>
#include <d3d10_1.h>
#include <d3dcompiler.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <d3d11_1.h>
#include <d3d11sdklayers.h>

namespace lsfg {
namespace {
DXGI_FORMAT format_of(const Options& o) {
    if (o.format == L"rgba8" || o.format == L"rgba8_srgb")
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    if (o.format == L"bgra8")
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    if (o.format == L"rgb10a2" || o.format == L"hdr10")
        return DXGI_FORMAT_R10G10B10A2_UNORM;
    if (o.format == L"scrgb")
        return DXGI_FORMAT_R16G16B16A16_FLOAT;
    throw std::runtime_error("Unsupported DXGI format");
}

class Dxgi : public Backend {
  protected:
    const Options& o_;
    ComPtr<IDXGISwapChain> chain_;
    Handle latency_;
    bool exclusive_ = false;
    UINT flags_ = 0;
    explicit Dxgi(const Options& o) : o_(o) {}
    virtual void release_targets() = 0;
    virtual void targets() = 0;
    void color_space() {
        if (o_.format != L"scrgb" && o_.format != L"hdr10")
            return;
        ComPtr<IDXGISwapChain4> c;
        CHECK(chain_.As(&c));
        CHECK(c->SetColorSpace1(o_.format == L"scrgb" ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                                                      : DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020));
        if (o_.format == L"hdr10") {
            DXGI_HDR_METADATA_HDR10 meta = {
                {35400, 14600}, {8500, 39850}, {6550, 2300}, {15635, 16450}, 10000000, 1, 1000, 400};
            CHECK(c->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(meta), &meta));
        }
    }
    void create_chain(HWND window, IUnknown* device, IDXGIFactory2* factory) {
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Format = format_of(o_);
        desc.SampleDesc.Count = o_.msaa ? 4 : 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = o_.buffers;
        if (o_.swap == L"discard")
            desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        else if (o_.swap == L"sequential")
            desc.SwapEffect = DXGI_SWAP_EFFECT_SEQUENTIAL;
        else if (o_.swap == L"flip_seq")
            desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        else if (o_.swap == L"flip_discard")
            desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        else
            throw std::runtime_error("Unknown swap effect");
        const bool flip = desc.SwapEffect >= DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        require(!o_.msaa || (o_.api == L"d3d11" && !flip),"MSAA requires D3D11 blt");
        require(!flip || o_.buffers >= 2, "Flip requires at least two buffers");
        require(flip || !o_.waitable, "Waitable requires flip");
        if (o_.waitable)
            flags_ = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
        desc.Flags = flags_;
        if (flip) {
            ComPtr<IDXGISwapChain1> chain;
            CHECK(factory->CreateSwapChainForHwnd(device, window, &desc, nullptr, nullptr, &chain));
            chain_ = chain;
        } else {
            DXGI_SWAP_CHAIN_DESC legacy{};
            legacy.BufferDesc.Format = o_.format == L"rgba8_srgb" ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : desc.Format;
            legacy.SampleDesc = desc.SampleDesc;
            legacy.BufferUsage = desc.BufferUsage;
            legacy.BufferCount = desc.BufferCount;
            legacy.OutputWindow = window;
            legacy.Windowed = TRUE;
            legacy.SwapEffect = desc.SwapEffect;
            CHECK(factory->CreateSwapChain(device, &legacy, &chain_));
        }
        CHECK(factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER));
        if (o_.waitable) {
            ComPtr<IDXGISwapChain2> c;
            CHECK(chain_.As(&c));
            CHECK(c->SetMaximumFrameLatency(1));
            latency_.value = c->GetFrameLatencyWaitableObject();
            require(latency_.value != nullptr, "No latency handle");
        }
        color_space();
        targets();
    }
    void wait_latency() const {
        if (latency_.value)
            require(WaitForSingleObject(latency_.value, 1000) == WAIT_OBJECT_0, "Frame latency timeout");
    }

  public:
    ~Dxgi() override {
        if (exclusive_)
            chain_->SetFullscreenState(FALSE, nullptr);
    }
    bool fullscreen(bool on) override {
        CHECK(chain_->SetFullscreenState(on, nullptr));
        exclusive_ = on;
        BOOL current = FALSE;
        CHECK(chain_->GetFullscreenState(&current, nullptr));
        require(!!current == on, "Fullscreen transition failed");
        return true;
    }
    void resize(int, int) override {
        release_targets();
        CHECK(chain_->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, flags_));
        color_space();
        targets();
    }
    bool present() override {
        if (o_.present1) {
            ComPtr<IDXGISwapChain1> chain;
            CHECK(chain_.As(&chain));
            DXGI_PRESENT_PARAMETERS params{};
            CHECK(chain->Present1(o_.vsync,0,&params));
        } else CHECK(chain_->Present(o_.vsync, 0));
        return true;
    }
};

ComPtr<IDXGIFactory2> device_factory(IUnknown* device) {
    ComPtr<IDXGIDevice> dx;
    CHECK(device->QueryInterface(IID_PPV_ARGS(&dx)));
    ComPtr<IDXGIAdapter> adapter;
    CHECK(dx->GetAdapter(&adapter));
    ComPtr<IDXGIFactory2> factory;
    CHECK(adapter->GetParent(IID_PPV_ARGS(&factory)));
    return factory;
}

ComPtr<ID3DBlob> compile(std::string_view source, const char* entry, const char* profile) {
    ComPtr<ID3DBlob> code;
    CHECK(D3DCompile(source.data(), source.size(), nullptr, nullptr, nullptr, entry, profile, 0, 0, &code, nullptr));
    return code;
}

constexpr std::string_view load_shader = R"(
    cbuffer data : register(b0) { uint loops; };
    float4 vertex(uint i: SV_VertexID) : SV_Position { return float4(i==2?3:-1, i==1?3:-1, 0, 1); }
    float4 pixel(float4 p: SV_Position) : SV_Target {
        float4 v = p.xyxy * 0.001;
        for (uint i = 0; i < loops; ++i) v = sin(v * 1.37 + v.yzwx) + 0.1;
        return v;
    }
)";

class D3d10 final : public Dxgi {
    ComPtr<ID3D10Device1> device_;
    ComPtr<ID3D10RenderTargetView> target_;
    ComPtr<ID3D10RasterizerState> raster_;
    ComPtr<ID3D10BlendState> blend_;
    ComPtr<ID3D10VertexShader> vs_;
    ComPtr<ID3D10PixelShader> ps_;
    void release_targets() override {
        device_->ClearState();
        target_.Reset();
        device_->Flush();
    }
    void targets() override {
        ComPtr<ID3D10Texture2D> buffer;
        CHECK(chain_->GetBuffer(0, IID_PPV_ARGS(&buffer)));
        D3D10_RENDER_TARGET_VIEW_DESC desc{};
        desc.Format = o_.format == L"rgba8_srgb" ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : format_of(o_);
        desc.ViewDimension = D3D10_RTV_DIMENSION_TEXTURE2D;
        CHECK(device_->CreateRenderTargetView(buffer.Get(), &desc, &target_));
    }

  public:
    D3d10(HWND window, const Options& o) : Dxgi(o) {
        CHECK(D3D10CreateDevice1(nullptr, D3D10_DRIVER_TYPE_HARDWARE, nullptr, 0, D3D10_FEATURE_LEVEL_10_1,
                                 D3D10_1_SDK_VERSION, &device_));
        // D3D10 has no rectangular clear. Scissor a single fullscreen triangle.
        constexpr std::string_view shader = R"(
            float4 vertex(uint i: SV_VertexID) : SV_Position {
                return float4((i==1)?3:-1,(i==2)?3:-1,0,1);
            }
            float4 pixel() : SV_Target { return 1; }
        )";
        auto v = compile(shader, "vertex", "vs_4_0");
        auto p = compile(shader, "pixel", "ps_4_0");
        CHECK(device_->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), &vs_));
        CHECK(device_->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), &ps_));
        D3D10_RASTERIZER_DESC raster{};
        raster.FillMode = D3D10_FILL_SOLID;
        raster.CullMode = D3D10_CULL_NONE;
        raster.ScissorEnable = TRUE;
        raster.DepthClipEnable = TRUE;
        CHECK(device_->CreateRasterizerState(&raster, &raster_));
        D3D10_BLEND_DESC blend{};
        blend.BlendEnable[0] = TRUE;
        blend.SrcBlend = D3D10_BLEND_BLEND_FACTOR;
        blend.SrcBlendAlpha = D3D10_BLEND_ONE;
        blend.DestBlend = blend.DestBlendAlpha = D3D10_BLEND_ZERO;
        blend.BlendOp = blend.BlendOpAlpha = D3D10_BLEND_OP_ADD;
        blend.RenderTargetWriteMask[0] = D3D10_COLOR_WRITE_ENABLE_ALL;
        CHECK(device_->CreateBlendState(&blend, &blend_));
        create_chain(window, device_.Get(), device_factory(device_.Get()).Get());
    }
    void draw(const Scene& rects) override {
        wait_latency();
        D3D10_VIEWPORT vp{0, 0, UINT(rects[0].w), UINT(rects[0].h), 0.f, 1.f};
        device_->RSSetViewports(1, &vp);
        device_->OMSetRenderTargets(1, target_.GetAddressOf(), nullptr);
        device_->RSSetState(raster_.Get());
        device_->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        device_->VSSetShader(vs_.Get());
        device_->PSSetShader(ps_.Get());
        for (int p = passes(o_.load, rects[0].w, rects[0].h); p > 0; --p)
            for (auto r : rects) {
                D3D10_RECT clip{r.x, r.y, r.x + r.w, r.y + r.h};
                float c[4];
                unpack(r.rgb, c);
                device_->RSSetScissorRects(1, &clip);
                device_->OMSetBlendState(blend_.Get(), c, UINT_MAX);
                device_->Draw(3, 0);
            }
    }
    void finish() override {
        release_targets();
        chain_.Reset();
        device_->Flush();
    }
};
class D3d12 final : public Dxgi {
    ComPtr<ID3D12Device> device_;
    ComPtr<ID3D12CommandQueue> queue_;
    ComPtr<ID3D12Fence> fence_;
    ComPtr<ID3D12DescriptorHeap> heap_;
    ComPtr<ID3D12GraphicsCommandList> list_;
    ComPtr<IDXGISwapChain3> swap_;
    Handle event_;
    UINT64 value_ = 0;
    struct Buffer {
        ComPtr<ID3D12Resource> resource;
        ComPtr<ID3D12CommandAllocator> allocator;
        D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
        UINT64 value = 0;
    };
    std::vector<Buffer> buffers_;
    ComPtr<ID3D12RootSignature> root_;
    ComPtr<ID3D12PipelineState> load_;
    void create_load() {
        D3D12_ROOT_PARAMETER loops{D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS};
        loops.Constants.Num32BitValues = 1;
        D3D12_ROOT_SIGNATURE_DESC layout{1, &loops};
        ComPtr<ID3DBlob> code;
        CHECK(D3D12SerializeRootSignature(&layout, D3D_ROOT_SIGNATURE_VERSION_1, &code, nullptr));
        CHECK(device_->CreateRootSignature(0, code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(&root_)));
        auto v = compile(load_shader, "vertex", "vs_5_0");
        auto p = compile(load_shader, "pixel", "ps_5_0");
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{root_.Get()};
        desc.VS = {v->GetBufferPointer(), v->GetBufferSize()};
        desc.PS = {p->GetBufferPointer(), p->GetBufferSize()};
        desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        desc.SampleMask = UINT_MAX;
        desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        desc.NumRenderTargets = 1;
        desc.RTVFormats[0] = o_.format == L"rgba8_srgb" ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : format_of(o_);
        desc.SampleDesc.Count = 1;
        CHECK(device_->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&load_)));
    }
    void burn(const Buffer& b, const Rect& area, Burst burst) {
        const D3D12_VIEWPORT view{0, 0, float(area.w), float(area.h), 0, 1};
        const D3D12_RECT clip{0, 0, area.w, area.h};
        list_->SetGraphicsRootSignature(root_.Get());
        list_->SetPipelineState(load_.Get());
        list_->SetGraphicsRoot32BitConstant(0, burst.loops, 0);
        list_->RSSetViewports(1, &view);
        list_->RSSetScissorRects(1, &clip);
        list_->OMSetRenderTargets(1, &b.rtv, FALSE, nullptr);
        list_->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        for (int i = 0; i < burst.draws; ++i)
            list_->DrawInstanced(3, 1, 0, 0);
    }
    // Records with the buffer as render target and leaves it ready to present.
    template <class Record> void run(Buffer& b, Record record) {
        wait(b.value);
        CHECK(b.allocator->Reset());
        CHECK(list_->Reset(b.allocator.Get(), nullptr));
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition = {b.resource.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                              D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET};
        list_->ResourceBarrier(1, &barrier);
        record();
        std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
        list_->ResourceBarrier(1, &barrier);
        CHECK(list_->Close());
        ID3D12CommandList* lists[] = {list_.Get()};
        queue_->ExecuteCommandLists(1, lists);
        b.value = ++value_;
        CHECK(queue_->Signal(fence_.Get(), b.value));
    }
    void wait(UINT64 value) {
        if (fence_->GetCompletedValue() < value) {
            CHECK(fence_->SetEventOnCompletion(value, event_.value));
            require(WaitForSingleObject(event_.value, 1500) == WAIT_OBJECT_0, "D3D12 GPU timeout");
        }
    }
    void release_targets() override {
        CHECK(queue_->Signal(fence_.Get(), ++value_));
        wait(value_);
        list_.Reset();
        buffers_.clear();
        heap_.Reset();
    }
    void targets() override {
        D3D12_DESCRIPTOR_HEAP_DESC desc{};
        desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        desc.NumDescriptors = o_.buffers;
        CHECK(device_->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap_)));
        auto handle = heap_->GetCPUDescriptorHandleForHeapStart();
        buffers_.resize(o_.buffers);
        for (UINT i = 0; i < buffers_.size(); ++i) {
            auto& b = buffers_[i];
            b.rtv = handle;
            CHECK(chain_->GetBuffer(i, IID_PPV_ARGS(&b.resource)));
            CHECK(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&b.allocator)));
            D3D12_RENDER_TARGET_VIEW_DESC view{};
            view.Format = o_.format == L"rgba8_srgb" ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : format_of(o_);
            view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
            device_->CreateRenderTargetView(b.resource.Get(), &view, handle);
            handle.ptr += device_->GetDescriptorHandleIncrementSize(desc.Type);
        }
        CHECK(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, buffers_[0].allocator.Get(), nullptr,
                                         IID_PPV_ARGS(&list_)));
        CHECK(list_->Close());
    }

  public:
    D3d12(HWND window, const Options& o) : Dxgi(o) {
        if (o.debug) {
            ComPtr<ID3D12Debug> debug;
            CHECK(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)));
            debug->EnableDebugLayer();
        }
        CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device_)));
        D3D12_COMMAND_QUEUE_DESC desc{};
        CHECK(device_->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue_)));
        CHECK(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)));
        event_.value = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        require(event_.value != nullptr, "Fence event creation failed");
        ComPtr<IDXGIFactory2> factory;
        CHECK(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)));
        create_chain(window, queue_.Get(), factory.Get());
        CHECK(chain_.As(&swap_));
    }
    ~D3d12() override {
        if (!buffers_.empty()) {
            try {
                release_targets();
            } catch (...) {
            }
        }
    }
    void draw(const Scene& rects) override {
        wait_latency();
        auto& b = buffers_.at(swap_->GetCurrentBackBufferIndex());
        const double ms = std::exchange(stall_, 0);
        if (ms && !rate_) {
            create_load();
            rate_ = calibrate([&](Burst burst) {
                run(b, [&] { burn(b, rects[0], burst); });
                wait(b.value);
            });
        }
        run(b, [&] {
            if (ms) burn(b, rects[0], {ms, rate_});
            for (int p = passes(o_.load, rects[0].w, rects[0].h); p > 0; --p)
                for (auto r : rects) {
                    D3D12_RECT clip{r.x, r.y, r.x + r.w, r.y + r.h};
                    float color[4];
                    unpack(r.rgb, color);
                    list_->ClearRenderTargetView(b.rtv, color, 1, &clip);
                }
        });
    }
    void finish() override {
        release_targets();
        swap_.Reset();
        chain_.Reset();
        if (o_.debug) {
            ComPtr<ID3D12InfoQueue> info;
            CHECK(device_.As(&info));
            for (UINT64 i = 0; i < info->GetNumStoredMessages(); ++i) {
                SIZE_T size = 0;
                CHECK(info->GetMessage(i, nullptr, &size));
                std::vector<char> data(size);
                auto msg = reinterpret_cast<D3D12_MESSAGE*>(data.data());
                CHECK(info->GetMessage(i, msg, &size));
                require(msg->Severity > D3D12_MESSAGE_SEVERITY_WARNING, msg->pDescription);
            }
        }
    }
};
class D3d11 final : public Dxgi {
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext1> context_;
    ComPtr<ID3D11RenderTargetView> target_;
    ComPtr<ID3D11VertexShader> vs_;
    ComPtr<ID3D11PixelShader> ps_;
    ComPtr<ID3D11Buffer> loops_;
    void create_load() {
        auto v = compile(load_shader, "vertex", "vs_4_0");
        auto p = compile(load_shader, "pixel", "ps_4_0");
        CHECK(device_->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &vs_));
        CHECK(device_->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, &ps_));
        CD3D11_BUFFER_DESC buffer(16, D3D11_BIND_CONSTANT_BUFFER);
        CHECK(device_->CreateBuffer(&buffer, nullptr, &loops_));
    }
    void burn(const Rect& area, Burst burst) {
        const UINT data[4]{burst.loops};
        CD3D11_VIEWPORT view(0.f, 0.f, float(area.w), float(area.h));
        context_->UpdateSubresource(loops_.Get(), 0, nullptr, data, 0, 0);
        context_->RSSetViewports(1, &view);
        context_->OMSetRenderTargets(1, target_.GetAddressOf(), nullptr);
        context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context_->VSSetShader(vs_.Get(), nullptr, 0);
        context_->PSSetShader(ps_.Get(), nullptr, 0);
        context_->PSSetConstantBuffers(0, 1, loops_.GetAddressOf());
        for (int i = 0; i < burst.draws; ++i)
            context_->Draw(3, 0);
    }
    void release_targets() override {
        target_.Reset();
        context_->ClearState();
        context_->Flush();
    }
    void targets() override {
        ComPtr<ID3D11Texture2D> buffer;
        CHECK(chain_->GetBuffer(0, IID_PPV_ARGS(&buffer)));
        D3D11_RENDER_TARGET_VIEW_DESC view{};
        view.Format = o_.format == L"rgba8_srgb" ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : format_of(o_);
        view.ViewDimension = o_.msaa ? D3D11_RTV_DIMENSION_TEXTURE2DMS : D3D11_RTV_DIMENSION_TEXTURE2D;
        CHECK(device_->CreateRenderTargetView(buffer.Get(), &view, &target_));
    }

  public:
    D3d11(HWND window, const Options& o) : Dxgi(o) {
        ComPtr<ID3D11DeviceContext> context;
        CHECK(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                o.debug ? D3D11_CREATE_DEVICE_DEBUG : 0, nullptr, 0, D3D11_SDK_VERSION, &device_,
                                nullptr, &context));
        CHECK(context.As(&context_));
        auto factory = device_factory(device_.Get());
        create_chain(window, device_.Get(), factory.Get());
        if (o.cycles) {
            auto start = GetTickCount64();
            ComPtr<IDXGIDevice> dx;
            ComPtr<IDXGIAdapter> adapter;
            ComPtr<IDXGIAdapter3> memory;
            CHECK(device_.As(&dx));
            CHECK(dx->GetAdapter(&adapter));
            CHECK(adapter.As(&memory));
            auto sample = [&](int cycle) {
                DWORD handles = 0;
                auto process = GetCurrentProcess();
                DXGI_QUERY_VIDEO_MEMORY_INFO info{};
                CHECK(memory->QueryVideoMemoryInfo(0,DXGI_MEMORY_SEGMENT_GROUP_LOCAL,&info));
                require(!!GetProcessHandleCount(process,&handles),"Handle count unavailable");
                printf("cycle=%d handles=%lu gdi=%lu user=%lu local=%llu\n",cycle,handles,
                    GetGuiResources(process,GR_GDIOBJECTS),GetGuiResources(process,GR_USEROBJECTS),
                    static_cast<unsigned long long>(info.CurrentUsage));
            };
            for (int i = -3; i <= o.cycles; ++i) {
                const float black[4]{};
                context_->ClearRenderTargetView(target_.Get(),black);
                present();
                release_targets();
                chain_.Reset();
                context_->Flush();
                MSG msg;
                while (PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
                if (i >= 0 && (i % 25 == 0 || i == o.cycles)) {
                    Sleep(75);
                    sample(i);
                }
                require(GetTickCount64() - start < 17500,"Lifetime test time budget exceeded");
                if (i != o.cycles) create_chain(window,device_.Get(),factory.Get());
            }
        }
    }
    void draw(const Scene& rects) override {
        wait_latency();
        const double ms = std::exchange(stall_, 0);
        if (ms && !rate_) {
            create_load();
            ComPtr<ID3D11Query> done;
            CD3D11_QUERY_DESC query(D3D11_QUERY_EVENT);
            CHECK(device_->CreateQuery(&query, &done));
            rate_ = calibrate([&](Burst burst) {
                burn(rects[0], burst);
                context_->End(done.Get());
                while (context_->GetData(done.Get(), nullptr, 0, 0) == S_FALSE)
                    SwitchToThread();
            });
        }
        if (ms) burn(rects[0], {ms, rate_});
        for (int p = passes(o_.load, rects[0].w, rects[0].h); p > 0; --p)
            for (const Rect& r : rects) {
                D3D11_RECT clip{r.x, r.y, r.x + r.w, r.y + r.h};
                float color[4];
                unpack(r.rgb, color);
                context_->ClearView(target_.Get(), color, &clip, 1);
            }
    }
    void finish() override {
        release_targets();
        chain_.Reset();
        context_->Flush();
        if (o_.debug) {
            ComPtr<ID3D11InfoQueue> info;
            CHECK(device_.As(&info));
            for (UINT64 i = 0; i < info->GetNumStoredMessages(); ++i) {
                SIZE_T size = 0;
                CHECK(info->GetMessage(i, nullptr, &size));
                std::vector<char> data(size);
                auto msg = reinterpret_cast<D3D11_MESSAGE*>(data.data());
                CHECK(info->GetMessage(i, msg, &size));
                require(msg->Severity > D3D11_MESSAGE_SEVERITY_WARNING, msg->pDescription);
            }
        }
    }
};
} // namespace
std::unique_ptr<Backend> make_dxgi(HWND window, const Options& o) {
    if (o.api == L"d3d10")
        return std::make_unique<D3d10>(window, o);
    if (o.api == L"d3d12")
        return std::make_unique<D3d12>(window, o);
    require(o.api == L"d3d11", "Unknown API");
    return std::make_unique<D3d11>(window, o);
}
} // namespace lsfg
