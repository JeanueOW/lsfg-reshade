#pragma once
#include "common.hpp"
#include <present/session.hpp>
#include <reshade.hpp>
namespace lsfg {
struct Capture {
    virtual ~Capture() = default;
    // Return the queue device's LUID here for APIs without IDXGIDevice.
    virtual bool adapter(LUID&) const noexcept { return false; }
    virtual Sharing sharing() const noexcept = 0;
    virtual bool copy(Session&, IDXGISwapChain*, SurfaceDesc, const PresentInfo&) noexcept = 0;
    // Lets the queue wait for the gate if the slot of the last copy asks for it.
    virtual void hold() noexcept {}
    virtual bool drain() noexcept = 0;
    virtual void resized(IUnknown* const*, UINT) noexcept {}
};
using CaptureFactory = std::unique_ptr<Capture> (*)(IDXGISwapChain*, IUnknown*);
void register_dxgi(reshade::api::device_api api, const char* name, CaptureFactory factory);
} // namespace lsfg
