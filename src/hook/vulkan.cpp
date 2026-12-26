#include "vulkan_capture.hpp"
#include <psapi.h>
#include <cmath>

namespace lsfg {
namespace {
VkResult VKAPI_CALL create_surface(VkInstance instance, const VkWin32SurfaceCreateInfoKHR* info,
                                   const VkAllocationCallbacks* allocator, VkSurfaceKHR* out) noexcept {
    auto& i = *lookup(instance);
    auto result = i.CreateWin32SurfaceKHR(instance, info, allocator, out);
    if (result == VK_SUCCESS) try {
            auto surface = std::make_shared<Surface>();
            surface->hwnd = info->hwnd;
            i.surfaces.add(*out, surface);
        } catch (...) {
            // An untracked surface remains usable through the original WSI path.
        }
    return result;
}
void VKAPI_CALL destroy_surface(VkInstance instance, VkSurfaceKHR surface,
                                const VkAllocationCallbacks* allocator) noexcept {
    auto& i = *lookup(instance);
    if (auto entry = i.surfaces.take(surface); entry && entry->target) {
        entry->target->session.store(nullptr);
        // Normal swapchain destruction has drained all submissions. A timed
        // out retirement may still hold the hidden surface until device idle.
        if (auto chain = entry->target->previous.lock()) chain->drain();
    }
    i.DestroySurfaceKHR(instance, surface, allocator);
}
void VKAPI_CALL destroy_instance(VkInstance instance, const VkAllocationCallbacks* allocator) noexcept {
    if (!instance) return;
    std::unique_ptr<Instance> i(lookup(instance));
    auto& r = registry();
    {
        std::lock_guard guard(r.mutex);
        r.instances[i->index] = nullptr;
    }
    auto destroy = i->DestroyInstance;
    i.reset();
    destroy(instance, allocator);
}
void VKAPI_CALL destroy_device(VkDevice device, const VkAllocationCallbacks* allocator) noexcept {
    if (!device) return;
    auto& r = registry();
    std::list<Device> removed;
    {
        std::lock_guard guard(r.mutex);
        auto it = std::find_if(r.devices.begin(), r.devices.end(), [&](auto& d) { return d.handle == device; });
        removed.splice(removed.end(), r.devices, it);
    }
    auto& d = removed.front();
    auto destroy = d.DestroyDevice;
    // At device destruction Vulkan requires all outstanding work to have
    // completed (or the device to be lost).
    while (auto chain = std::move(d.deferred)) {
        d.deferred = std::move(chain->next);
        d.DestroySwapchainKHR(device, chain->retired, chain->allocator ? &*chain->allocator : nullptr);
    }
    removed.clear();
    destroy(device, allocator);
}

bool describe(Chain& c, const VkSwapchainCreateInfoKHR& info) noexcept {
    if (info.imageArrayLayers != 1 || (info.flags & VK_SWAPCHAIN_CREATE_PROTECTED_BIT_KHR) ||
        info.presentMode == VK_PRESENT_MODE_SHARED_DEMAND_REFRESH_KHR ||
        info.presentMode == VK_PRESENT_MODE_SHARED_CONTINUOUS_REFRESH_KHR)
        return false;
    auto& desc = c.desc;
    desc.width = info.imageExtent.width;
    desc.height = info.imageExtent.height;
    switch (info.imageFormat) {
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_R8G8B8A8_SRGB:
        desc.format = DXGI_FORMAT_R8G8B8A8_UNORM;
        c.format = VK_FORMAT_R8G8B8A8_UNORM;
        break;
    case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_B8G8R8A8_SRGB:
        desc.format = DXGI_FORMAT_B8G8R8A8_UNORM;
        c.format = VK_FORMAT_B8G8R8A8_UNORM;
        break;
    case VK_FORMAT_A2R10G10B10_UNORM_PACK32:
        desc.swap_rb = true;
        [[fallthrough]];
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
        desc.format = DXGI_FORMAT_R10G10B10A2_UNORM;
        c.format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        break;
    case VK_FORMAT_R16G16B16A16_SFLOAT:
        desc.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        c.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        break;
    default:
        return false;
    }
    switch (info.imageColorSpace) {
    case VK_COLOR_SPACE_SRGB_NONLINEAR_KHR:
        desc.color = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
        break;
    case VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT:
        desc.color = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
        break;
    case VK_COLOR_SPACE_HDR10_ST2084_EXT:
        desc.color = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
        break;
    default:
        return false;
    }
    c.info.interval = interval(info.presentMode);
    return true;
}

struct SwapchainRequest {
    VkSwapchainCreateInfoKHR info;
    VkSwapchainPresentModesCreateInfoKHR modes{};
    Extensions extensions;

    bool replace(const void* node, const void* replacement) {
        return extensions.replace<VkSwapchainCounterCreateInfoEXT, VkDeviceGroupSwapchainCreateInfoKHR,
                                  VkSwapchainDisplayNativeHdrCreateInfoAMD, VkImageFormatListCreateInfo,
                                  VkSwapchainPresentBarrierCreateInfoNV, VkImageCompressionControlEXT,
                                  VkSwapchainPresentModesCreateInfoKHR, VkSwapchainPresentScalingCreateInfoKHR,
                                  VkSwapchainLatencyCreateInfoNV, VkSurfaceFullScreenExclusiveInfoEXT,
                                  VkSurfaceFullScreenExclusiveWin32InfoEXT>(info.pNext, node, replacement);
    }
    bool prepare(const Device& d, bool overlay) {
        const auto& i = d.instance;
        VkSurfaceCapabilitiesKHR caps{};
        if (i.GetPhysicalDeviceSurfaceCapabilitiesKHR(d.physical, info.surface, &caps) != VK_SUCCESS ||
            !(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT))
            return false;
        info.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        if (auto* e = find_ext<VkSurfaceFullScreenExclusiveInfoEXT>(info.pNext))
            if (!replace(e, e->pNext)) return false;
        if (auto* e = find_ext<VkSurfaceFullScreenExclusiveWin32InfoEXT>(info.pNext))
            if (!replace(e, e->pNext)) return false;
        if (overlay) return true;
        uint32_t n{};
        if (i.GetPhysicalDeviceSurfacePresentModesKHR(d.physical, info.surface, &n, nullptr) != VK_SUCCESS)
            return false;
        std::vector<VkPresentModeKHR> available(n);
        if (i.GetPhysicalDeviceSurfacePresentModesKHR(d.physical, info.surface, &n, available.data()) !=
            VK_SUCCESS)
            return false;
        for (auto mode : {VK_PRESENT_MODE_IMMEDIATE_KHR, VK_PRESENT_MODE_MAILBOX_KHR})
            if (std::find(available.begin(), available.end(), mode) != available.end()) {
                info.presentMode = mode;
                break;
            }
        if (auto* e = find_ext<VkSwapchainPresentModesCreateInfoKHR>(info.pNext)) {
            modes = *e;
            modes.presentModeCount = 1;
            modes.pPresentModes = &info.presentMode;
            if (!replace(e, &modes)) return false;
        }
        return true;
    }
};

bool redirect(Device& d, Surface& surface, const VkSwapchainCreateInfoKHR& original,
              const VkAllocationCallbacks* allocator, VkSwapchainKHR* out,
              const std::shared_ptr<Chain>& old, bool overlay, VkSwapchainKHR& fallback_old) noexcept try {
    auto c = std::make_shared<Chain>(d);
    SwapchainRequest request{original};
    if (!describe(*c, original) || !request.prepare(d, overlay)) return false;
    auto& info = request.info;
    c->mode = info.presentMode;
    auto& i = d.instance;
    auto target = surface.target;
    if (target && (overlay != (target->shadow == VK_NULL_HANDLE) ||
                   std::memcmp(&target->luid, &d.luid, sizeof(LUID)))) {
        target->session.store(nullptr);
        surface.target.reset();
        target.reset();
    }
    if (!target) {
        target = std::make_shared<Target>(i, d.luid);
        std::shared_ptr<Session> session = Session::create(surface.hwnd, d.luid, c->desc, Sharing::Fence, overlay);
        if (!session) return false;
        target->session.store(session);
        // Import one borrowed slot before publishing a chain, so that a driver
        // that cannot do it still gets the original swap chain.
        auto probe = session->begin_frame(c->desc);
        if (!probe) return false;
        bool imported = c->slots[probe.index].import(d, probe, c->format, c->size());
        session->cancel();
        if (!imported) {
            report("Vulkan shared texture or fence import failed", E_FAIL);
            return false;
        }
    }
    if (!overlay && !target->shadow) {
        if (!target->window.create(surface.hwnd, c->desc.width, c->desc.height)) {
            report("Vulkan shadow window creation failed", E_FAIL);
            return false;
        }
        VkWin32SurfaceCreateInfoKHR win32{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
        win32.hinstance = GetModuleHandleW(nullptr);
        win32.hwnd = target->window.get();
        VkSurfaceKHR shadow{};
        if (i.CreateWin32SurfaceKHR(i.handle, &win32, nullptr, &shadow) != VK_SUCCESS) {
            report("Vulkan shadow surface creation failed", E_FAIL);
            return false;
        }
        target->shadow = shadow;
    } else if (!overlay) {
        RECT area{};
        auto hwnd = target->window.get();
        int width = static_cast<int>(c->desc.width), height = static_cast<int>(c->desc.height);
        if (!GetClientRect(hwnd, &area) ||
            ((area.right != width || area.bottom != height) &&
             !SetWindowPos(hwnd, nullptr, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE)))
            return false;
    }
    c->target = target;
    if (overlay) {
        // Passing an old chain to the ICD retires it even if creation fails.
        info.oldSwapchain = std::exchange(fallback_old, VkSwapchainKHR{});
    } else {
        info.surface = target->shadow;
        if (!old || old->target != target) info.oldSwapchain = VK_NULL_HANDLE;
    }
    VkSwapchainKHR chain{};
    if (d.CreateSwapchainKHR(d.handle, &info, allocator, &chain) != VK_SUCCESS) {
        report(overlay ? "Overlay creation failed" : "Vulkan shadow swap chain creation failed", E_FAIL);
        return false;
    }
    try {
        if (c->initialize(chain) && d.chains.add(chain, c)) {
            surface.target = target;
            *out = chain;
            return true;
        }
    } catch (...) {
        // The actual swapchain exists but hasn't been published to the caller.
    }
    d.DestroySwapchainKHR(d.handle, chain, allocator);
    report(overlay ? "Overlay creation failed" : "Vulkan shadow swap chain setup failed", E_FAIL);
    return false;
} catch (...) {
    report(overlay ? "Overlay creation failed" : "Vulkan swap chain takeover failed", E_FAIL);
    return false;
}

VkResult VKAPI_CALL create_swapchain(VkDevice device, const VkSwapchainCreateInfoKHR* info,
                                     const VkAllocationCallbacks* allocator, VkSwapchainKHR* out) noexcept {
    auto& d = *lookup(device);
    auto surface = d.instance.surfaces.get(info->surface);
    auto old = d.chains.get(info->oldSwapchain);
    auto fallback = *info;
    if (old && old->target->shadow) fallback.oldSwapchain = VK_NULL_HANDLE;
    if (surface) {
        auto cfg = settings();
        if (d.enabled && cfg && eligible(surface->hwnd, "Vulkan")) {
            if (cfg->presentation == Presentation::Takeover &&
                redirect(d, *surface, *info, allocator, out, old, false, fallback.oldSwapchain))
                return VK_SUCCESS;
            if (redirect(d, *surface, *info, allocator, out, old, true, fallback.oldSwapchain)) return VK_SUCCESS;
        }
        // A retired shadow chain may still exist. Keep its hidden HWND alive,
        // but detach the output chain before the ICD reclaims the real HWND.
        if (auto target = std::exchange(surface->target, {})) target->session.store(nullptr);
    }
    return d.CreateSwapchainKHR(device, &fallback, allocator, out);
}
void VKAPI_CALL destroy_swapchain(VkDevice device, VkSwapchainKHR swapchain,
                                  const VkAllocationCallbacks* allocator) noexcept {
    auto& d = *lookup(device);
    auto chain = d.chains.take(swapchain);
    std::shared_ptr<Target> target;
    if (chain) {
        target = chain->target;
        if (!chain->drain()) {
            report("Vulkan capture drain timed out, deferring destruction", E_FAIL);
            chain->retired = swapchain;
            if (allocator) chain->allocator = *allocator;
            std::lock_guard guard(registry().mutex);
            chain->next = std::move(d.deferred);
            d.deferred = std::move(chain);
            return;
        }
        chain.reset();
    }
    d.DestroySwapchainKHR(device, swapchain, allocator);
}

template <class T> T quantize(float value, double scale = 1) noexcept {
    if (!(value > 0)) return 0;
    return static_cast<T>(
        std::min(std::round(value * scale), static_cast<double>(std::numeric_limits<T>::max())));
}
void VKAPI_CALL set_hdr(VkDevice device, uint32_t count, const VkSwapchainKHR* chains,
                        const VkHdrMetadataEXT* metadata) noexcept {
    auto& d = *lookup(device);
    d.SetHdrMetadataEXT(device, count, chains, metadata);
    for (uint32_t k = 0; k < count; ++k) {
        auto c = d.chains.get(chains[k]);
        if (!c) continue;
        auto& m = metadata[k];
        DXGI_HDR_METADATA_HDR10 hdr{};
        auto point = [](UINT16* out, VkXYColorEXT color) {
            out[0] = quantize<UINT16>(color.x, 50000);
            out[1] = quantize<UINT16>(color.y, 50000);
        };
        point(hdr.RedPrimary, m.displayPrimaryRed);
        point(hdr.GreenPrimary, m.displayPrimaryGreen);
        point(hdr.BluePrimary, m.displayPrimaryBlue);
        point(hdr.WhitePoint, m.whitePoint);
        hdr.MaxMasteringLuminance = quantize<UINT>(m.maxLuminance);
        hdr.MinMasteringLuminance = quantize<UINT>(m.minLuminance, 10000);
        hdr.MaxContentLightLevel = quantize<UINT16>(m.maxContentLightLevel);
        hdr.MaxFrameAverageLightLevel = quantize<UINT16>(m.maxFrameAverageLightLevel);
        c->info.type = DXGI_HDR_METADATA_TYPE_HDR10;
        c->info.bytes = sizeof(hdr);
        std::memcpy(c->info.metadata, &hdr, sizeof(hdr));
    }
}
VkResult VKAPI_CALL acquire_fullscreen(VkDevice device, VkSwapchainKHR chain) noexcept {
    auto& d = *lookup(device);
    return d.chains.get(chain) ? VK_SUCCESS : d.AcquireFullScreenExclusiveModeEXT(device, chain);
}
VkResult VKAPI_CALL release_fullscreen(VkDevice device, VkSwapchainKHR chain) noexcept {
    auto& d = *lookup(device);
    return d.chains.get(chain) ? VK_SUCCESS : d.ReleaseFullScreenExclusiveModeEXT(device, chain);
}
template <size_t SlotIndex> VkResult VKAPI_CALL queue_present(VkQueue q, const VkPresentInfoKHR* info) noexcept {
    Queue queue{};
    if (auto d = lookup(q, queue)) return present(*d, queue, info);
    // A queue fetched before the hook was installed has no recorded family.
    auto& i = *lookup(SlotIndex);
    auto original = i.load<PFN_vkQueuePresentKHR>("vkQueuePresentKHR");
    return original ? original(q, info) : VK_ERROR_INITIALIZATION_FAILED;
}

#define WRAP(name, fn)                                                                                           \
    if (!strcmp(command, "vk" #name)) return std::bit_cast<PFN_vkVoidFunction>(static_cast<PFN_vk##name>(fn))
PFN_vkVoidFunction device_proc(const char* command, PFN_vkVoidFunction original,
                               PFN_vkQueuePresentKHR submit) noexcept {
    WRAP(DestroyDevice, destroy_device);
    WRAP(GetDeviceQueue, get_queue);
    WRAP(GetDeviceQueue2, get_queue2);
    WRAP(CreateSwapchainKHR, create_swapchain);
    WRAP(DestroySwapchainKHR, destroy_swapchain);
    WRAP(QueuePresentKHR, submit);
    WRAP(SetHdrMetadataEXT, set_hdr);
    WRAP(AcquireFullScreenExclusiveModeEXT, acquire_fullscreen);
    WRAP(ReleaseFullScreenExclusiveModeEXT, release_fullscreen);
    return original;
}

template <size_t SlotIndex>
VkResult VKAPI_CALL make_device(VkPhysicalDevice physical, const VkDeviceCreateInfo* info,
                                const VkAllocationCallbacks* allocator, VkDevice* out) noexcept {
    return create_device(*lookup(SlotIndex), physical, info, allocator, out);
}
template <size_t SlotIndex>
PFN_vkVoidFunction VKAPI_CALL get_device_proc(VkDevice device, const char* command) noexcept {
    auto d = lookup(device);
    auto& i = d ? d->instance : *lookup(SlotIndex);
    auto original = i.GetDeviceProcAddr(device, command);
    if (!original || !d) return original;
    WRAP(GetDeviceProcAddr, get_device_proc<SlotIndex>);
    return device_proc(command, original, queue_present<SlotIndex>);
}
struct BoundProcs {
    PFN_vkCreateDevice create;
    PFN_vkGetDeviceProcAddr gdpa;
    PFN_vkQueuePresentKHR present;
};
template <size_t... K> constexpr auto bind_instances(std::index_sequence<K...>) {
    return std::array{BoundProcs{make_device<K>, get_device_proc<K>, queue_present<K>}...};
}
constexpr auto bound = bind_instances(std::make_index_sequence<instance_limit>{});

Instance* track(VkInstance handle, PFN_vkGetInstanceProcAddr gipa) {
    if (auto* i = lookup(handle)) return i;
    auto entry = std::make_unique<Instance>(handle, gipa);
    if (!entry->DestroyInstance || !entry->CreateDevice || !entry->GetDeviceProcAddr) return nullptr;
    auto& r = registry();
    std::lock_guard guard(r.mutex);
    for (auto* i : r.instances)
        if (i && i->handle == handle) return i;
    for (size_t k = 0; k < instance_limit; ++k)
        if (!r.instances[k]) {
            entry->index = k;
            return r.instances[k] = entry.release();
        }
    return nullptr;
}

struct Driver {
    void* address{};
    PFN_vkGetInstanceProcAddr gipa{};
};
Driver drivers[16]{};
template <size_t K>
PFN_vkVoidFunction VKAPI_CALL get_instance_proc(VkInstance instance, const char* command) noexcept {
    auto gipa = drivers[K].gipa;
    auto original = gipa(instance, command);
    if (!original || !instance) return original;
    try {
        auto* i = track(instance, gipa);
        if (!i) return original;
        WRAP(DestroyInstance, destroy_instance);
        WRAP(CreateWin32SurfaceKHR, create_surface);
        WRAP(DestroySurfaceKHR, destroy_surface);
        WRAP(CreateDevice, bound[i->index].create);
        WRAP(GetDeviceProcAddr, bound[i->index].gdpa);
        return device_proc(command, original, bound[i->index].present);
    } catch (...) {
        return original;
    }
}
#undef WRAP
template <size_t... K> constexpr auto bind_drivers(std::index_sequence<K...>) {
    return std::array<PFN_vkGetInstanceProcAddr, sizeof...(K)>{get_instance_proc<K>...};
}
void install() noexcept {
    static std::atomic_flag installing{};
    if (installing.test_and_set()) return;
    constexpr auto hooks = bind_drivers(std::make_index_sequence<std::size(drivers)>{});
    try {
        registry();
        std::vector<HMODULE> modules(256);
        DWORD bytes{};
        while (EnumProcessModules(GetCurrentProcess(), modules.data(),
                                  static_cast<DWORD>(modules.size() * sizeof(HMODULE)), &bytes)) {
            if (bytes > modules.size() * sizeof(HMODULE)) {
                modules.resize(bytes / sizeof(HMODULE));
                continue;
            }
            bool queued = false;
            for (size_t n = 0; n < bytes / sizeof(HMODULE); ++n) {
                auto address = std::bit_cast<void*>(GetProcAddress(modules[n], "vk_icdGetInstanceProcAddr"));
                if (!address) continue;
                size_t k = 0;
                while (k < std::size(drivers) && drivers[k].address && drivers[k].address != address) ++k;
                if (k == std::size(drivers) || drivers[k].address) continue;
                HMODULE pinned{};
                if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                                        static_cast<LPCWSTR>(address), &pinned))
                    continue;
                if (HookManager::queue(address, std::bit_cast<void*>(hooks[k]),
                                       reinterpret_cast<void**>(&drivers[k].gipa))) {
                    drivers[k].address = address;
                    queued = true;
                } else
                    report("Vulkan ICD hook installation failed", E_FAIL);
            }
            if (queued && !HookManager::apply()) report("Vulkan ICD hook activation failed", E_FAIL);
            break;
        }
    } catch (...) {
        report("Vulkan ICD enumeration failed", E_FAIL);
    }
    installing.clear();
}
} // namespace
static BackendInit backend(install);
} // namespace lsfg
