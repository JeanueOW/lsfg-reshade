#include <reshade.hpp>

extern "C" __declspec(dllexport) bool AddonInit(HMODULE addon, HMODULE host) noexcept {
    if (!reshade::register_addon(addon, host))
        return false;
    reshade::log::message(reshade::log::level::info, "null_addon initialized");
    return true;
}

extern "C" __declspec(dllexport) void AddonUninit(HMODULE addon, HMODULE) noexcept {
    reshade::unregister_addon(addon);
}
