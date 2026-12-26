#pragma once
#include "core.hpp"
namespace lsfg {
enum class ColorOp { Copy, SwapRB, PqToScRgb, ScRgbToPq };
class ColorPass {
public:
    Status initialize(ID3D11DeviceContext* context) noexcept;
    Status draw(ID3D11ShaderResourceView* source, ID3D11RenderTargetView* destination, unsigned width,
                unsigned height, ColorOp op = ColorOp::Copy) noexcept;

private:
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<ID3D11VertexShader> vs_;
    std::array<ComPtr<ID3D11PixelShader>, 5> ps_;
    ComPtr<ID3D11SamplerState> point_;
};
} // namespace lsfg
