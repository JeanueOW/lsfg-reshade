#include "dxgi.hpp"
#include <addon/config.hpp>
#include <d3d11_4.h>
namespace lsfg {
namespace {
class Capture11 final : public Capture {
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11Device5> device5_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<ID3D11DeviceContext4> context4_;
    struct Imported {
        uint64_t generation{};
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<IDXGIKeyedMutex> mutex;
        ComPtr<ID3D11Fence> fence, gate;
    };
    Imported slots_[4];
    Slot held_;
    Sharing sharing_ = Sharing::Keyed;

public:
    explicit Capture11(ID3D11Device* device) : device_(device) {
        device_->GetImmediateContext(&context_);
        if ((!testing || !testing->keyed) && SUCCEEDED(device_.As(&device5_)) &&
            SUCCEEDED(context_.As(&context4_))) {
            ComPtr<ID3D11Fence> probe;
            if (SUCCEEDED(device5_->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&probe))))
                sharing_ = Sharing::Fence;
        }
    }
    Sharing sharing() const noexcept override { return sharing_; }
    bool copy(Session& session, IDXGISwapChain* chain, SurfaceDesc desc,
              const PresentInfo& info) noexcept override {
        ComPtr<ID3D11Texture2D> buffer;
        if (FAILED(chain->GetBuffer(0, IID_PPV_ARGS(&buffer)))) return false;
        auto slot = session.begin_frame(desc);
        if (!slot) return true; // Session already reported why this frame was skipped.
        auto& dst = slots_[slot.index];
        if (dst.generation != slot.generation) {
            dst.mutex.Reset();
            if (slot.sharing == Sharing::Fence) {
                if (FAILED(device5_->OpenSharedResource1(slot.texture, IID_PPV_ARGS(&dst.texture))) ||
                    FAILED(device5_->OpenSharedFence(slot.fence, IID_PPV_ARGS(&dst.fence))) ||
                    FAILED(device5_->OpenSharedFence(slot.gate, IID_PPV_ARGS(&dst.gate))))
                    return false;
            } else {
                if (FAILED(device_->OpenSharedResource(slot.texture, IID_PPV_ARGS(&dst.texture))) ||
                    FAILED(dst.texture.As(&dst.mutex)))
                    return false;
            }
            dst.generation = slot.generation;
        }
        if (dst.mutex && dst.mutex->AcquireSync(0, 100) != S_OK) return false;
        D3D11_TEXTURE2D_DESC source{};
        buffer->GetDesc(&source);
        if (source.SampleDesc.Count > 1)
            context_->ResolveSubresource(dst.texture.Get(), 0, buffer.Get(), 0, desc.format);
        else
            context_->CopyResource(dst.texture.Get(), buffer.Get());
        if (dst.mutex) {
            if (FAILED(dst.mutex->ReleaseSync(1))) return false;
        } else if (FAILED(context4_->Signal(dst.fence.Get(), slot.value)))
            return false;
        context_->Flush();
        session.submit(info);
        held_ = slot;
        return true;
    }
    void hold() noexcept override {
        if (const auto slot = std::exchange(held_, {}); slot.hold)
            context4_->Wait(slots_[slot.index].gate.Get(), slot.value);
    }
    bool drain() noexcept override {
        ComPtr<ID3D11Query> query;
        D3D11_QUERY_DESC d{D3D11_QUERY_EVENT, 0};
        if (FAILED(device_->CreateQuery(&d, &query))) return false;
        context_->End(query.Get());
        context_->Flush();
        auto until = GetTickCount64() + 1000;
        HRESULT hr;
        do {
            hr = context_->GetData(query.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);
            if (hr != S_FALSE) return SUCCEEDED(hr);
            SwitchToThread();
        } while (GetTickCount64() < until);
        return false;
    }
};
} // namespace
static std::unique_ptr<Capture> capture11(IDXGISwapChain* chain, IUnknown*) {
    ComPtr<ID3D11Device> device;
    if (FAILED(chain->GetDevice(IID_PPV_ARGS(&device)))) return {};
    unwrap(device);
    return std::make_unique<Capture11>(device.Get());
}
static BackendInit backend([] { register_dxgi(reshade::api::device_api::d3d11, "D3D11", capture11); });
} // namespace lsfg
