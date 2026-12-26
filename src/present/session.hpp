#pragma once
#include <windows.h>
#include <dxgi1_6.h>
#include <memory>
#include <functional>
#include <cstdint>
namespace lsfg {
struct SurfaceDesc {
    UINT width{}, height{};
    DXGI_FORMAT format{}; // Typed, linear UNORM or FLOAT. Do not use an sRGB view.
    DXGI_COLOR_SPACE_TYPE color{};
    bool swap_rb{};
    bool operator==(const SurfaceDesc&) const = default;
};
struct PresentInfo {
    UINT interval{}, flags{};
    DXGI_HDR_METADATA_TYPE type{};
    UINT bytes{};
    unsigned char metadata[sizeof(DXGI_HDR_METADATA_HDR10PLUS)]{};
};
enum class Sharing { Fence, Keyed, Legacy };
struct Slot {
    unsigned index{};
    uint64_t generation{}, value{};
    HANDLE texture{}, fence{}, gate{};
    Sharing sharing{};
    bool hold{};
    explicit operator bool() const noexcept { return value != 0; }
};
class Session {
public:
    // One serialized producer per HWND. Create before publishing a redirected
    // chain or on the first native Present. Destroy before releasing
    // device-side imports, the shadow chain and its HWND (in that order).
    static std::unique_ptr<Session> create(HWND window, LUID adapter, SurfaceDesc initial,
                                           Sharing sharing, bool overlay = false) noexcept;
    static std::unique_ptr<Session> create_preferred(HWND window, LUID adapter, SurfaceDesc initial,
                                                     Sharing sharing) noexcept;
    bool overlay() const noexcept;
    ~Session();
    static void unload() noexcept; // AddonUninit, after sessions are destroyed.
    // For each non-test Present: begin -> copy/signal -> submit -> native Present
    // -> throttle. Skip empty slots. Cancel unused reservations before retrying.
    // Reopen imports on generation changes. Handles are borrowed, never close
    // them (duplicate first for consuming imports). Four indices, 0 through 3.
    Slot begin_frame(SurfaceDesc surface) noexcept;
    void cancel() noexcept;
    // Fence: import the NT fences, signal value AFTER copying and flush. With
    // hold, also let the queue wait until the gate reaches the same value. The
    // next frame then stays off the GPU until the engine's urgent work is done.
    // Below an overlay, that wait has to follow the native Present.
    // The fence is common to all slots, but every slot has a gate of its own.
    // Keyed: acquire key 0 and release key 1. Legacy: pass a nonblocking
    // completion callback (S_FALSE pending, S_OK complete, failure aborts).
    // It runs on the engine thread and must own all captured state. Open the
    // engine-provided legacy handle with D3D9Ex or D3D10 on the producer.
    using Poll = std::function<HRESULT()>;
    void submit(const PresentInfo& info, Poll completed = {}) noexcept;
    void throttle() noexcept;
    HRESULT status() const noexcept;

private:
    Session() = default;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace lsfg
