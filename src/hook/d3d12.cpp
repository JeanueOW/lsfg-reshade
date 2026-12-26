#include "dxgi.hpp"
#include <d3d12.h>
namespace lsfg {
namespace {
ComPtr<ID3D12CommandQueue> command_queue(IUnknown* object) noexcept {
    ComPtr<IUnknown> raw = object;
    ComPtr<ID3D12CommandQueue> queue;
    if (raw) {
        unwrap(raw);
        raw.As(&queue);
    }
    return queue;
}
class Capture12 final : public Capture {
    ComPtr<ID3D12Device> device_;
    ComPtr<IDXGISwapChain3> chain_;
    ComPtr<ID3D12CommandQueue> initial_;
    std::array<ComPtr<ID3D12CommandQueue>, DXGI_MAX_SWAP_CHAIN_BUFFERS> queues_;
    ComPtr<ID3D12CommandQueue> used_[DXGI_MAX_SWAP_CHAIN_BUFFERS];
    UINT used_count_{};
    ID3D12CommandQueue* last_{};
    bool needs_drain_{};
    struct Imported {
        uint64_t generation{};
        ComPtr<ID3D12Resource> texture;
        ComPtr<ID3D12Fence> fence, gate;
        ComPtr<ID3D12CommandAllocator> allocator;
    };
    Imported slots_[4];
    Slot held_;
    ComPtr<ID3D12GraphicsCommandList> list_;

public:
    bool init(IDXGISwapChain* chain, IUnknown* object) noexcept {
        initial_ = command_queue(object);
        if (!initial_ || FAILED(chain->QueryInterface(IID_PPV_ARGS(&chain_))) ||
            FAILED(chain->GetDevice(IID_PPV_ARGS(&device_))))
            return false;
        unwrap(device_);
        queues_.fill(initial_);
        for (auto& slot : slots_)
            if (FAILED(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                        IID_PPV_ARGS(&slot.allocator))))
                return false;
        return SUCCEEDED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slots_[0].allocator.Get(),
                                                     nullptr, IID_PPV_ARGS(&list_))) &&
               SUCCEEDED(list_->Close());
    }
    ~Capture12() override { drain(); }
    bool adapter(LUID& luid) const noexcept override {
        luid = device_->GetAdapterLuid();
        return true;
    }
    Sharing sharing() const noexcept override { return Sharing::Fence; }
    void resized(IUnknown* const* queues, UINT count) noexcept override {
        if (!queues) {
            queues_.fill(initial_);
            return;
        }
        queues_.fill(nullptr);
        if (!count) {
            DXGI_SWAP_CHAIN_DESC1 desc{};
            if (FAILED(chain_->GetDesc1(&desc))) return;
            count = desc.BufferCount;
        }
        for (UINT i = 0; i < count && i < queues_.size(); ++i)
            queues_[i] = command_queue(queues[i]);
    }
    bool copy(Session& session, IDXGISwapChain* chain, SurfaceDesc desc,
              const PresentInfo& info) noexcept override {
        UINT index = chain_->GetCurrentBackBufferIndex();
        ComPtr<ID3D12Resource> buffer;
        if (index >= queues_.size() || !queues_[index] || FAILED(chain->GetBuffer(index, IID_PPV_ARGS(&buffer))))
            return false;
        auto queue = queues_[index].Get();
        auto slot = session.begin_frame(desc);
        if (!slot) return true;
        // A replacement engine starts a new timeline, independent of any old GPU work.
        if ((needs_drain_ || (last_ && slot.value == 1)) && !drain()) return false;
        auto& dst = slots_[slot.index];
        if (dst.generation != slot.generation) {
            if (FAILED(device_->OpenSharedHandle(slot.texture, IID_PPV_ARGS(&dst.texture))) ||
                FAILED(device_->OpenSharedHandle(slot.fence, IID_PPV_ARGS(&dst.fence))) ||
                FAILED(device_->OpenSharedHandle(slot.gate, IID_PPV_ARGS(&dst.gate))))
                return false;
            dst.generation = slot.generation;
        }
        if (FAILED(dst.allocator->Reset()) || FAILED(list_->Reset(dst.allocator.Get(), nullptr))) return false;
        D3D12_RESOURCE_BARRIER barriers[2]{};
        barriers[0].Transition = {buffer.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                  D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE};
        list_->ResourceBarrier(1, barriers);
        list_->CopyResource(dst.texture.Get(), buffer.Get());
        // The destination was implicitly promoted from COMMON. Undo the write state explicitly.
        std::swap(barriers[0].Transition.StateBefore, barriers[0].Transition.StateAfter);
        barriers[1].Transition = {dst.texture.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                  D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON};
        list_->ResourceBarrier(2, barriers);
        if (FAILED(list_->Close())) return false;

        // Signals on different queues must not overtake one another on the shared timeline.
        if (last_ != queue) {
            if (last_ && FAILED(queue->Wait(dst.fence.Get(), slot.value - 1))) return false;
            UINT i = 0;
            while (i < used_count_ && used_[i].Get() != queue) ++i;
            if (i == used_count_) used_[used_count_++] = queue;
            last_ = queue;
        }
        ID3D12CommandList* lists[]{list_.Get()};
        queue->ExecuteCommandLists(1, lists);
        if (FAILED(queue->Signal(dst.fence.Get(), slot.value))) {
            // Cancellation makes this slot immediately reusable despite the executed copy.
            needs_drain_ = true;
            return false;
        }
        session.submit(info);
        held_ = slot;
        return true;
    }
    void hold() noexcept override {
        if (const auto slot = std::exchange(held_, {}); slot.hold)
            last_->Wait(slots_[slot.index].gate.Get(), slot.value);
    }
    bool drain() noexcept override {
        if (!used_count_) return true;
        auto until = GetTickCount64() + 1000;
        ComPtr<ID3D12Fence> fences[DXGI_MAX_SWAP_CHAIN_BUFFERS];
        bool ok = true;
        for (UINT i = 0; i < used_count_; ++i) {
            if (FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fences[i]))) ||
                FAILED(used_[i]->Signal(fences[i].Get(), 1))) {
                fences[i].Reset();
                ok = false;
            }
        }
        for (UINT i = 0; i < used_count_; ++i) {
            if (!fences[i]) continue;
            while (fences[i]->GetCompletedValue() == 0 && GetTickCount64() < until)
                SwitchToThread();
            if (fences[i]->GetCompletedValue() != 1) ok = false;
        }
        needs_drain_ = !ok;
        if (ok) {
            last_ = nullptr;
            while (used_count_) used_[--used_count_].Reset();
        }
        return ok;
    }
};
} // namespace
static std::unique_ptr<Capture> capture12(IDXGISwapChain* chain, IUnknown* device) {
    auto capture = std::make_unique<Capture12>();
    if (!capture->init(chain, device)) return {};
    return capture;
}
static BackendInit backend([] { register_dxgi(reshade::api::device_api::d3d12, "D3D12", capture12); });
} // namespace lsfg
