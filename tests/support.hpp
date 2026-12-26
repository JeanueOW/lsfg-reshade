#pragma once
#include <core/core.hpp>
#include <d3d11sdklayers.h>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <format>

namespace test {
using namespace lsfg;
// The developer's own copy, in a folder that git ignores. Tests run in the root of the
// repository. Without the file, those that need it are skipped with exit code 77.
inline const std::filesystem::path library = L".deps/Lossless.dll";
inline void require(Status status) {
    if (!status)
        throw std::runtime_error(std::format("{} (0x{:08x}, shader {})", status.reason,
                                             static_cast<unsigned>(status.hr), status.shader_id));
}
inline void check(HRESULT hr) {
    require({hr, "D3D11 call failed"});
}
inline void expect(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

struct Device {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11InfoQueue> queue;
    explicit Device(bool debug = false) {
        D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
        check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, debug ? D3D11_CREATE_DEVICE_DEBUG : 0,
                                &level, 1, D3D11_SDK_VERSION, &device, nullptr, &context));
        if (debug) {
            check(device.As(&queue));
            check(queue->SetMessageCountLimit(100000));
        }
    }
    void audit() {
        if (!queue) return;
        context->ClearState();
        context->Flush();
        unsigned warnings = 0;
        for (UINT64 i = 0; i < queue->GetNumStoredMessages(); ++i) {
            SIZE_T size = 0;
            check(queue->GetMessage(i, nullptr, &size));
            std::vector<unsigned char> data(size);
            auto* msg = reinterpret_cast<D3D11_MESSAGE*>(data.data());
            check(queue->GetMessage(i, msg, &size));
            if (msg->Severity <= D3D11_MESSAGE_SEVERITY_WARNING && ++warnings <= 5)
                std::cerr << msg->pDescription << '\n';
        }
        expect(warnings == 0 && !queue->GetNumMessagesDiscardedByMessageCountLimit(),
               "D3D11 debug layer warnings/errors or dropped messages");
        queue->ClearStoredMessages();
    }
};
struct Surface {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11UnorderedAccessView> uav;
    // No bind flags make a staging texture for read().
    Surface(const Device& gpu, unsigned width, unsigned height, DXGI_FORMAT format,
            unsigned bind = D3D11_BIND_SHADER_RESOURCE) {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = width;
        d.Height = height;
        d.Format = format;
        d.SampleDesc.Count = d.MipLevels = d.ArraySize = 1;
        d.Usage = bind ? D3D11_USAGE_DEFAULT : D3D11_USAGE_STAGING;
        d.CPUAccessFlags = bind ? 0 : D3D11_CPU_ACCESS_READ;
        d.BindFlags = bind;
        check(gpu.device->CreateTexture2D(&d, nullptr, &texture));
        if (bind & D3D11_BIND_SHADER_RESOURCE)
            check(gpu.device->CreateShaderResourceView(texture.Get(), nullptr, &srv));
        if (bind & D3D11_BIND_RENDER_TARGET)
            check(gpu.device->CreateRenderTargetView(texture.Get(), nullptr, &rtv));
        if (bind & D3D11_BIND_UNORDERED_ACCESS)
            check(gpu.device->CreateUnorderedAccessView(texture.Get(), nullptr, &uav));
    }
    void read(const Device& gpu, const Surface& source, void* dest, unsigned pitch, unsigned rows) const {
        gpu.context->CopyResource(texture.Get(), source.texture.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        check(gpu.context->Map(texture.Get(), 0, D3D11_MAP_READ, 0, &mapped));
        for (unsigned i = 0; i < rows; ++i)
            memcpy(static_cast<char*>(dest) + pitch * i,
                   static_cast<const char*>(mapped.pData) + mapped.RowPitch * i, pitch);
        gpu.context->Unmap(texture.Get(), 0);
    }
};
} // namespace test
