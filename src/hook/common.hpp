#pragma once
#include <core/core.hpp>
#include <dxgi1_6.h>
#include <utility>
namespace lsfg {
// Each capture backend is one source file that defines one static BackendInit.
// The callback runs on every AddonInit, which ReShade repeats: only register
// events in it, and install process-lifetime hooks once from those events.
struct BackendInit {
    void (*init)();
    BackendInit* next;
    static inline BackendInit* first = nullptr;
    explicit BackendInit(void (*callback)()) noexcept : init(callback), next(std::exchange(first, this)) {}
};
inline constexpr GUID unwrapped = {0x7f2c9a11, 0x3b4e, 0x4d6a, {0x81, 0x2f, 0x5e, 0x9c, 0xd3, 0x7a, 0x1b, 0x42}};
template <class T> void unwrap(ComPtr<T>& object) {
    ComPtr<IUnknown> raw;
    if (SUCCEEDED(object->QueryInterface(unwrapped, &raw))) {
        ComPtr<T> replacement;
        if (SUCCEEDED(raw.As(&replacement))) object = replacement;
    }
}
class HookManager {
public:
    // System DLLs and installed hooks live until process exit. Install once per
    // entry point, then apply the batch. Unarmed detours must call the trampoline.
    static HMODULE system(const wchar_t* name) noexcept;
    static void* method(HMODULE module, void* object, unsigned index) noexcept;
    static bool queue(void* target, void* detour, void** trampoline) noexcept;
    static bool apply() noexcept;
};
using CreateForHwnd = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
                                                  const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*,
                                                  IDXGISwapChain1**);
CreateForHwnd output_factory() noexcept;
bool eligible(HWND hwnd, const char* api) noexcept;
// A borderless window stands in for exclusive mode. The window procedure of the
// game runs inside enter and leave, and may call back into the hooks.
class Borderless {
public:
    // Entering again without leaving keeps what was remembered the first time.
    bool enter(HWND hwnd, RECT monitor, const wchar_t* device, UINT width, UINT height) noexcept;
    // Styles come back unless the game has changed them meanwhile.
    void leave(bool restore_position) noexcept;
    Borderless() = default;
    Borderless(Borderless&& o) noexcept;
    Borderless& operator=(Borderless o) noexcept;
    ~Borderless() { leave(false); }

private:
    struct Mode;
    std::shared_ptr<Mode> mode_;
    void resize(RECT& monitor, const wchar_t* device, UINT width, UINT height) noexcept;
    void restore() noexcept;
    HWND hwnd_{};
    LONG_PTR style_{}, extended_{};
    WINDOWPLACEMENT placement_{};
};
class ShadowWindow {
public:
    // Own on the caller thread. The hidden HWND has a separate DPI-matched
    // message pump. Keep it alive until the last shadow swap chain is released.
    // A Vulkan surface needs the exact client size. Its window is shown, but
    // cloaked by the compositor, because the driver may block every present to
    // a hidden one until the GPU is done.
    bool create(HWND real, UINT width = 0, UINT height = 0) noexcept;
    void sync() noexcept;
    HWND get() const noexcept;
    ~ShadowWindow();
    ShadowWindow() = default;
    ShadowWindow(const ShadowWindow&) = delete;

private:
    struct State;
    std::shared_ptr<State> state_;
    RECT last_{};
};
} // namespace lsfg
