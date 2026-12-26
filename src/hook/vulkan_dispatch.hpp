#pragma once
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include "common.hpp"
#include <addon/config.hpp>
#include <present/session.hpp>
#include <vulkan/utility/vk_struct_helper.hpp>
#include <algorithm>
#include <bit>
#include <cstring>
#include <list>
#include <limits>
#include <map>
#include <mutex>

namespace lsfg {
namespace {
// Only the prefix through an edited node needs copying. Unknown extensions
// in the tail stay intact. Never guess the size of an unknown prefix node.
class Extensions {
    std::vector<std::shared_ptr<void>> copies_;

    template <class... T> VkBaseInStructure* clone(const VkBaseInStructure* src) {
        auto copy = [&]<class S>() {
            if (src->sType != vku::GetSType<S>()) return false;
            copies_.push_back(std::make_shared<S>(*reinterpret_cast<const S*>(src)));
            return true;
        };
        if (!(copy.template operator()<T>() || ...)) return nullptr;
        return static_cast<VkBaseInStructure*>(copies_.back().get());
    }

public:
    template <class... T> bool replace(const void*& head, const void* node, const void* replacement) {
        auto src = static_cast<const VkBaseInStructure*>(head);
        const VkBaseInStructure* result{};
        auto link = &result;
        for (; src != node; src = src->pNext) {
            auto next = clone<T...>(src);
            if (!next) return false;
            *link = next;
            link = &next->pNext;
        }
        *link = static_cast<const VkBaseInStructure*>(replacement);
        head = result;
        return true;
    }
};

template <class T> const T* find_ext(const void* head) noexcept {
    return vku::FindStructInPNextChain<T>(head);
}

template <class Handle, class Object> class Table {
    std::mutex mutex_;
    std::map<Handle, std::shared_ptr<Object>> entries_;

public:
    bool add(Handle h, const std::shared_ptr<Object>& entry) {
        std::lock_guard guard(mutex_);
        return entries_.try_emplace(h, entry).second;
    }
    std::shared_ptr<Object> get(Handle h) noexcept {
        std::lock_guard guard(mutex_);
        auto it = entries_.find(h);
        return it == entries_.end() ? nullptr : it->second;
    }
    std::shared_ptr<Object> take(Handle h) noexcept {
        std::lock_guard guard(mutex_);
        auto node = entries_.extract(h);
        return node ? std::move(node.mapped()) : nullptr;
    }
};

struct Surface;
struct Chain;

struct Instance {
    VkInstance handle;
    PFN_vkGetInstanceProcAddr gipa;
    size_t index{};
    Table<VkSurfaceKHR, Surface> surfaces;
    Instance(VkInstance i, PFN_vkGetInstanceProcAddr fn) : handle(i), gipa(fn) {}
    template <class T> T load(const char* name, const char* alias = nullptr) const noexcept {
        auto fn = gipa(handle, name);
        if (!fn && alias) fn = gipa(handle, alias);
        return std::bit_cast<T>(fn);
    }
#define INSTANCE_PROC(name) PFN_vk##name name = load<PFN_vk##name>("vk" #name)
#define INSTANCE_CORE(name) PFN_vk##name name = load<PFN_vk##name>("vk" #name, "vk" #name "KHR")
    INSTANCE_PROC(DestroyInstance);
    INSTANCE_PROC(CreateWin32SurfaceKHR);
    INSTANCE_PROC(DestroySurfaceKHR);
    INSTANCE_PROC(CreateDevice);
    INSTANCE_PROC(GetDeviceProcAddr);
    INSTANCE_PROC(EnumerateDeviceExtensionProperties);
    INSTANCE_CORE(GetPhysicalDeviceProperties2);
    INSTANCE_CORE(GetPhysicalDeviceFeatures2);
    INSTANCE_CORE(GetPhysicalDeviceExternalSemaphoreProperties);
    INSTANCE_PROC(GetPhysicalDeviceSurfaceCapabilitiesKHR);
    INSTANCE_PROC(GetPhysicalDeviceSurfacePresentModesKHR);
    INSTANCE_PROC(GetPhysicalDeviceQueueFamilyProperties);
#undef INSTANCE_PROC
#undef INSTANCE_CORE
};

struct Queue {
    VkQueue handle{};
    uint32_t family{};
    bool copy{};
};

// Keep the original device dispatch even when negotiation fails. Loaders
// may also call device commands obtained from the instance dispatch table.
// clang-format off
#define WSI_PROCS(X) \
    X(DestroyDevice) X(GetDeviceQueue) X(GetDeviceQueue2) X(CreateSwapchainKHR) X(DestroySwapchainKHR) \
    X(QueuePresentKHR) X(SetHdrMetadataEXT) X(AcquireFullScreenExclusiveModeEXT) X(ReleaseFullScreenExclusiveModeEXT)
#define COPY_PROCS(X) \
    X(GetSwapchainImagesKHR) X(CreateSemaphore) X(DestroySemaphore) X(ImportSemaphoreWin32HandleKHR) \
    X(GetMemoryWin32HandlePropertiesKHR) X(CreateImage) X(DestroyImage) X(GetImageMemoryRequirements) \
    X(AllocateMemory) X(FreeMemory) X(BindImageMemory) X(CreateCommandPool) X(DestroyCommandPool) \
    X(AllocateCommandBuffers) X(BeginCommandBuffer) X(EndCommandBuffer) X(CmdPipelineBarrier) X(CmdCopyImage) \
    X(CreateFence) X(DestroyFence) X(WaitForFences) X(ResetFences) X(QueueSubmit)
// clang-format on

struct Device {
    Instance& instance;
    VkPhysicalDevice physical;
    VkDevice handle{};
    bool enabled{}, timeline{};
    LUID luid{};
    std::vector<VkQueueFamilyProperties> families;
    std::vector<Queue> queues;
    Table<VkSwapchainKHR, Chain> chains;
    std::shared_ptr<Chain> deferred;
    Device(Instance& i, VkPhysicalDevice p) : instance(i), physical(p) {}
#define DECLARE(name) PFN_vk##name name{};
    WSI_PROCS(DECLARE)
    COPY_PROCS(DECLARE)
#undef DECLARE
    void load(VkDevice d) noexcept {
        handle = d;
#define LOAD(name) name = std::bit_cast<PFN_vk##name>(instance.GetDeviceProcAddr(d, "vk" #name));
        WSI_PROCS(LOAD)
#define FALLBACK(name)                                                                                           \
    if (!name) name = instance.load<PFN_vk##name>("vk" #name);
        WSI_PROCS(FALLBACK)
#undef FALLBACK
        if (!enabled) return;
        COPY_PROCS(LOAD)
#undef LOAD
#define REQUIRE(name)                                                                                            \
    if (!name) enabled = false;
        COPY_PROCS(REQUIRE)
#undef REQUIRE
    }
};
#undef COPY_PROCS
#undef WSI_PROCS

// VkCreateDevice has no VkInstance argument. Bind its thunk to the instance
// that provided it, including when the loader used the Win32 adapter enumerator.
constexpr size_t instance_limit = 64;
struct Registry {
    std::mutex mutex;
    Instance* instances[instance_limit]{};
    std::list<Device> devices;
};
Registry& registry() {
    // Hooks stay installed until process exit. Never tear down a live
    // session from the CRT's process-detach path.
    static auto* state = new Registry;
    return *state;
}
Instance* lookup(VkInstance i) noexcept {
    auto& r = registry();
    std::lock_guard guard(r.mutex);
    for (auto* entry : r.instances)
        if (entry && entry->handle == i) return entry;
    return nullptr;
}
Instance* lookup(size_t slot) noexcept {
    auto& r = registry();
    std::lock_guard guard(r.mutex);
    return r.instances[slot];
}
Device* lookup(VkDevice d) noexcept {
    auto& r = registry();
    std::lock_guard guard(r.mutex);
    for (auto& device : r.devices)
        if (device.handle == d) return &device;
    return nullptr;
}
Device* lookup(VkQueue q, Queue& out) noexcept {
    auto& r = registry();
    std::lock_guard guard(r.mutex);
    for (auto& device : r.devices)
        for (const auto& entry : device.queues)
            if (entry.handle == q) {
                out = entry;
                return &device;
            }
    return nullptr;
}
void remember(Device& d, VkQueue q, uint32_t family, bool unprotected) noexcept {
    if (!q) return;
    constexpr auto transfer = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT;
    const bool copy =
        d.enabled && unprotected && family < d.families.size() && (d.families[family].queueFlags & transfer);
    std::lock_guard guard(registry().mutex);
    for (auto& entry : d.queues)
        if (!entry.handle || entry.handle == q) {
            entry = {q, family, copy};
            return;
        }
}
void VKAPI_CALL get_queue(VkDevice device, uint32_t family, uint32_t index, VkQueue* out) noexcept {
    auto& d = *lookup(device);
    d.GetDeviceQueue(device, family, index, out);
    remember(d, *out, family, true);
}
void VKAPI_CALL get_queue2(VkDevice device, const VkDeviceQueueInfo2* info, VkQueue* out) noexcept {
    auto& d = *lookup(device);
    d.GetDeviceQueue2(device, info, out);
    remember(d, *out, info->queueFamilyIndex, !(info->flags & VK_DEVICE_QUEUE_CREATE_PROTECTED_BIT));
}

constexpr auto fence_type = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT;
constexpr auto texture_type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;

bool importable(const Device& d, bool timeline) noexcept {
    VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkPhysicalDeviceExternalSemaphoreInfo info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO};
    info.handleType = fence_type;
    if (timeline) info.pNext = &type;
    VkExternalSemaphoreProperties props{VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
    d.instance.GetPhysicalDeviceExternalSemaphoreProperties(d.physical, &info, &props);
    return (props.externalSemaphoreFeatures & VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT) != 0;
}

struct DeviceRequest {
    VkDeviceCreateInfo info;
    std::vector<const char*> names;
    Extensions extensions;
    VkPhysicalDeviceTimelineSemaphoreFeatures timeline{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
    VkPhysicalDeviceVulkan12Features v12{};

    bool enable_timeline() {
        auto* features = find_ext<VkPhysicalDeviceVulkan12Features>(info.pNext);
        auto* semaphore = find_ext<VkPhysicalDeviceTimelineSemaphoreFeatures>(info.pNext);
        const void* before;
        const void* after;
        if (features) {
            if (features->timelineSemaphore) return true;
            v12 = *features;
            v12.timelineSemaphore = VK_TRUE;
            before = features;
            after = &v12;
        } else {
            if (semaphore && semaphore->timelineSemaphore) return true;
            timeline.timelineSemaphore = VK_TRUE;
            timeline.pNext = const_cast<void*>(semaphore ? semaphore->pNext : info.pNext);
            if (!semaphore) {
                info.pNext = &timeline;
                return true;
            }
            before = semaphore;
            after = &timeline;
        }
        return extensions.replace<
            VkPhysicalDeviceFeatures2, VkPhysicalDeviceVulkan11Features, VkPhysicalDeviceVulkan13Features,
            VkPhysicalDeviceVulkan14Features, VkDeviceGroupDeviceCreateInfo, VkDevicePrivateDataCreateInfo,
            VkPhysicalDevicePrivateDataFeatures, VkPhysicalDeviceMaintenance10FeaturesKHR,
            VkPhysicalDeviceMaintenance5Features, VkPhysicalDeviceExtendedDynamicStateFeaturesEXT,
            VkPhysicalDeviceDynamicRenderingFeatures, VkPhysicalDeviceHostQueryResetFeatures,
            VkPhysicalDeviceSynchronization2Features, VkPhysicalDeviceDescriptorIndexingFeatures,
            VkPhysicalDeviceBufferDeviceAddressFeatures, VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR,
            VkPhysicalDevicePresentIdFeaturesKHR, VkPhysicalDevicePresentWaitFeaturesKHR>(info.pNext, before,
                                                                                          after);
    }
    bool prepare(Device& d) {
        const auto config = settings();
        auto& i = d.instance;
        if (!config || config->presentation == Presentation::None || !config->pack || !i.CreateWin32SurfaceKHR ||
            !i.DestroySurfaceKHR || !i.GetPhysicalDeviceProperties2 || !i.GetPhysicalDeviceFeatures2 ||
            !i.GetPhysicalDeviceExternalSemaphoreProperties || !i.GetPhysicalDeviceSurfaceCapabilitiesKHR ||
            !i.GetPhysicalDeviceSurfacePresentModesKHR || !i.EnumerateDeviceExtensionProperties ||
            !i.GetPhysicalDeviceQueueFamilyProperties)
            return false;
        for (uint32_t k = 0; k < info.enabledExtensionCount; ++k)
            names.push_back(info.ppEnabledExtensionNames[k]);
        auto has = [&](const char* name) {
            return std::any_of(names.begin(), names.end(), [&](const char* s) { return !strcmp(name, s); });
        };
        if (!has(VK_KHR_SWAPCHAIN_EXTENSION_NAME)) return false;
        VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
        VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
        i.GetPhysicalDeviceProperties2(d.physical, &props);
        if (!id.deviceLUIDValid || props.properties.apiVersion < VK_API_VERSION_1_1) return false;
        std::memcpy(&d.luid, id.deviceLUID, sizeof(d.luid));
        uint32_t n{};
        i.GetPhysicalDeviceQueueFamilyProperties(d.physical, &n, nullptr);
        d.families.resize(n);
        i.GetPhysicalDeviceQueueFamilyProperties(d.physical, &n, d.families.data());
        if (i.EnumerateDeviceExtensionProperties(d.physical, nullptr, &n, nullptr) != VK_SUCCESS) return false;
        std::vector<VkExtensionProperties> available(n);
        if (i.EnumerateDeviceExtensionProperties(d.physical, nullptr, &n, available.data()) != VK_SUCCESS)
            return false;
        auto enable = [&](const char* name) {
            if (has(name)) return true;
            for (const auto& ext : available)
                if (!strcmp(ext.extensionName, name)) {
                    names.push_back(name);
                    return true;
                }
            return false;
        };
        if (!enable(VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME) ||
            !enable(VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME))
            return false;
        if (enable(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME) ||
            props.properties.apiVersion >= VK_API_VERSION_1_2) {
            VkPhysicalDeviceTimelineSemaphoreFeatures tf{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
            VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &tf};
            i.GetPhysicalDeviceFeatures2(d.physical, &features);
            if (tf.timelineSemaphore && importable(d, true)) {
                if (!enable_timeline()) return false;
                d.timeline = true;
            }
        }
        if (!d.timeline && !importable(d, false)) return false;
        info.enabledExtensionCount = static_cast<uint32_t>(names.size());
        info.ppEnabledExtensionNames = names.data();
        return true;
    }
};

VkResult create_device(Instance& i, VkPhysicalDevice p, const VkDeviceCreateInfo* info,
                       const VkAllocationCallbacks* allocator, VkDevice* out) noexcept try {
    std::list<Device> staging;
    auto& d = staging.emplace_back(i, p);
    size_t count{};
    for (uint32_t k = 0; k < info->queueCreateInfoCount; ++k) count += info->pQueueCreateInfos[k].queueCount;
    d.queues.resize(count);
    DeviceRequest request{*info};
    bool prepared{};
    try {
        prepared = request.prepare(d);
    } catch (...) {
        // Keep tracking the device for commands obtained via instance dispatch.
    }
    if (prepared) {
        d.enabled = i.CreateDevice(p, &request.info, allocator, out) == VK_SUCCESS;
        if (!d.enabled) report("Vulkan interop device creation failed, retrying unmodified", E_FAIL);
    }
    if (!d.enabled) {
        VkResult result = i.CreateDevice(p, info, allocator, out);
        if (result != VK_SUCCESS) return result;
    }
    d.load(*out);
    auto& r = registry();
    std::lock_guard guard(r.mutex);
    r.devices.splice(r.devices.end(), staging);
    return VK_SUCCESS;
} catch (...) {
    return i.CreateDevice(p, info, allocator, out);
}
} // namespace
} // namespace lsfg
