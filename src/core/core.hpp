#pragma once
#include <d3d11.h>
#include <wrl/client.h>
#include <array>
#include <cstdint>
#include <memory>
#include <filesystem>
#include <vector>

namespace lsfg {
using Microsoft::WRL::ComPtr;

struct Status {
    HRESULT hr = S_OK;
    const char* reason = "OK";
    unsigned shader_id = 0;
    explicit operator bool() const noexcept { return SUCCEEDED(hr); }
};

enum class Algorithm { Lsfg4, Lsfg3Balanced, Lsfg3Performance };
enum class InputEncoding { Sdr, ScRgbHdr, ScRgbSdrRange };

struct GeneratorDesc {
    uint32_t width, height;
    DXGI_FORMAT color_format;
    InputEncoding encoding;
    Algorithm algorithm;
    float flow_scale = 1;
    bool ui_detection = true;
    float ui_threshold = 0.5f;
    bool operator==(const GeneratorDesc&) const = default;
};

class ShaderPack {
public:
    // Reads the shaders of Lossless.dll without running any of its code.
    Status load(const std::filesystem::path& path) noexcept;
    Status create_shader(ID3D11Device* device, unsigned id, ID3D11ComputeShader** shader) const noexcept;

private:
    std::array<std::vector<unsigned char>, 81> code_;
};

class GpuTimer;
class FrameGenerator {
public:
    virtual ~FrameGenerator() = default;
    // Build on a worker with a multithreaded device. Call activate once on
    // the engine thread before push/reset. create combines both steps.
    static Status build(ID3D11Device* device, const ShaderPack& pack, const GeneratorDesc& desc,
                        std::unique_ptr<FrameGenerator>& result) noexcept;
    virtual void activate() noexcept = 0;
    static Status create(ID3D11DeviceContext* context, const ShaderPack& pack, const GeneratorDesc& desc,
                         std::unique_ptr<FrameGenerator>& result) noexcept;
    // Supply a non-MSAA 2D SRV of the configured size, using UNORM (not sRGB)
    // for SDR. The immediate context belongs exclusively to the engine.
    virtual Status push_frame(ID3D11ShaderResourceView* input, GpuTimer* timer = nullptr) noexcept = 0;
    // Renders the image at 0 < t < 1 between the last two frames. The target
    // needs the configured size and format.
    virtual Status generate(float t, ID3D11UnorderedAccessView* target, GpuTimer* timer = nullptr) noexcept = 0;
    virtual void reset() noexcept = 0;
    virtual bool ready() const noexcept = 0;
};
} // namespace lsfg
