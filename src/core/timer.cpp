#include "timer.hpp"
namespace lsfg {
Status GpuTimer::initialize(ID3D11DeviceContext* context) noexcept {
    if (!context) return {E_POINTER, "Missing timer context"};
    context_ = context;
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    D3D11_QUERY_DESC desc{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
    HRESULT hr = device->CreateQuery(&desc, &disjoint_);
    if (FAILED(hr)) return {hr, "Cannot create disjoint query"};
    desc.Query = D3D11_QUERY_TIMESTAMP;
    for (auto& stamp : stamps_) {
        hr = device->CreateQuery(&desc, &stamp);
        if (FAILED(hr)) return {hr, "Cannot create timestamp query"};
    }
    return {};
}
void GpuTimer::begin() noexcept {
    context_->Begin(disjoint_.Get());
    context_->End(stamps_[0].Get());
}
void GpuTimer::after_prep() noexcept {
    context_->End(stamps_[1].Get());
}
void GpuTimer::after_flow() noexcept {
    context_->End(stamps_[2].Get());
}
void GpuTimer::end() noexcept {
    context_->End(stamps_[3].Get());
    context_->End(disjoint_.Get());
}
Status GpuTimer::poll(GpuTimes& result) noexcept {
    constexpr UINT flags = D3D11_ASYNC_GETDATA_DONOTFLUSH;
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT info{};
    HRESULT hr = context_->GetData(disjoint_.Get(), &info, sizeof(info), flags);
    if (hr != S_OK) return {hr, "Disjoint query unavailable"};
    if (info.Disjoint || !info.Frequency) return {DXGI_ERROR_FRAME_STATISTICS_DISJOINT, "GPU clock changed"};
    UINT64 ticks[4]{};
    for (unsigned i = 0; i < 4; ++i) {
        hr = context_->GetData(stamps_[i].Get(), &ticks[i], sizeof(ticks[i]), flags);
        if (hr != S_OK) return {hr, "Timestamp unavailable"};
    }
    double ms = 1000.0 / static_cast<double>(info.Frequency);
    result = {(ticks[1] - ticks[0]) * ms, (ticks[2] - ticks[1]) * ms, (ticks[3] - ticks[2]) * ms};
    return {};
}
} // namespace lsfg
