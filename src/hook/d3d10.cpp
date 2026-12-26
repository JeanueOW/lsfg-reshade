#include "dxgi.hpp"
#include <d3d10_1.h>
namespace lsfg {
namespace {
HRESULT poll(ID3D10Query* query) noexcept {
    BOOL done{};
    return query->GetData(&done, sizeof(done), D3D10_ASYNC_GETDATA_DONOTFLUSH);
}
bool wait_for_copy(ID3D10Query* query) noexcept {
    auto until = GetTickCount64() + 1000;
    do {
        auto hr = poll(query);
        if (hr != S_FALSE) return hr == S_OK;
        SwitchToThread();
    } while (GetTickCount64() < until);
    return false;
}
class Capture10 final : public Capture {
    ComPtr<ID3D10Device> device_;
    bool single_threaded_;
    struct Imported {
        uint64_t generation{};
        ComPtr<ID3D10Texture2D> texture;
        ComPtr<ID3D10Query> query;
    };
    Imported slots_[4];
    static constexpr D3D10_QUERY_DESC event{D3D10_QUERY_EVENT, 0};

public:
    explicit Capture10(ID3D10Device* device)
        : device_(device), single_threaded_((device->GetCreationFlags() & D3D10_CREATE_DEVICE_SINGLETHREADED) != 0) {}
    Sharing sharing() const noexcept override { return Sharing::Legacy; }
    bool copy(Session& session, IDXGISwapChain* chain, SurfaceDesc desc,
              const PresentInfo& info) noexcept override try {
        ComPtr<ID3D10Texture2D> buffer;
        if (FAILED(chain->GetBuffer(0, IID_PPV_ARGS(&buffer)))) return false;
        auto slot = session.begin_frame(desc);
        if (!slot) return true;
        auto& dst = slots_[slot.index];
        if (dst.generation != slot.generation) {
            if (FAILED(device_->OpenSharedResource(slot.texture, IID_PPV_ARGS(&dst.texture)))) return false;
            dst.generation = slot.generation;
        }
        if (!dst.query && FAILED(device_->CreateQuery(&event, &dst.query))) return false;

        // Allocate the callback before issuing GPU work. Even releasing a query on
        // the engine thread would violate the single-threaded device contract.
        Session::Poll completed;
        if (single_threaded_)
            completed = []() noexcept { return S_OK; };
        else
            completed = [query = dst.query]() noexcept { return poll(query.Get()); };

        D3D10_TEXTURE2D_DESC source{};
        buffer->GetDesc(&source);
        if (source.SampleDesc.Count > 1)
            device_->ResolveSubresource(dst.texture.Get(), 0, buffer.Get(), 0, desc.format);
        else
            device_->CopyResource(dst.texture.Get(), buffer.Get());
        dst.query->End();
        device_->Flush();
        if (single_threaded_ && !wait_for_copy(dst.query.Get())) return false;
        session.submit(info, std::move(completed));
        return true;
    } catch (...) {
        return false;
    }
    bool drain() noexcept override {
        ComPtr<ID3D10Query> query;
        if (FAILED(device_->CreateQuery(&event, &query))) return false;
        query->End();
        device_->Flush();
        return wait_for_copy(query.Get());
    }
};
} // namespace
static std::unique_ptr<Capture> capture10(IDXGISwapChain* chain, IUnknown*) {
    ComPtr<ID3D10Device> device;
    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(chain->GetDevice(IID_PPV_ARGS(&device))) || FAILED(chain->GetDesc(&desc))) return {};
    unwrap(device);
    auto format = desc.BufferDesc.Format;
    if (format == DXGI_FORMAT_B8G8R8A8_UNORM || format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
        format == DXGI_FORMAT_B8G8R8A8_TYPELESS) {
        ComPtr<ID3D10Device1> device1;
        if (FAILED(device.As(&device1)) || device1->GetFeatureLevel() == D3D10_FEATURE_LEVEL_10_0) return {};
    }
    return std::make_unique<Capture10>(device.Get());
}
static BackendInit backend([] { register_dxgi(reshade::api::device_api::d3d10, "D3D10", capture10); });
} // namespace lsfg
