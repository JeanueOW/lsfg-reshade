#pragma once
#include "core.hpp"

namespace lsfg {
struct GpuTimes {
    double prep_ms, flow_ms, generate_ms;
};

// Use one timer per outstanding sample and pass it to both frame calls.
// Begin before push_frame, end after generate, poll asynchronously.
class GpuTimer {
public:
    Status initialize(ID3D11DeviceContext* context) noexcept;
    void begin() noexcept;
    void after_prep() noexcept;
    void after_flow() noexcept;
    void end() noexcept;
    Status poll(GpuTimes& result) noexcept; // S_FALSE while pending
private:
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<ID3D11Query> disjoint_;
    std::array<ComPtr<ID3D11Query>, 4> stamps_;
};
} // namespace lsfg
