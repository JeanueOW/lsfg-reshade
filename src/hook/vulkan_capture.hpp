#pragma once
#include "vulkan_dispatch.hpp"
#pragma push_macro("small")
#undef small // rpcndr.h
#include <vulkan/utility/vk_small_containers.hpp>
#include <optional>

namespace lsfg {
namespace {
struct Target {
    Instance& instance;
    LUID luid;
    ShadowWindow window;
    VkSurfaceKHR shadow{};
    std::atomic<std::shared_ptr<Session>> session;
    std::atomic_flag writing{};
    std::weak_ptr<Chain> previous;
    VkQueue last_queue{};

    Target(Instance& i, LUID id) : instance(i), luid(id) {}
    ~Target() {
        session.store(nullptr);
        if (shadow) instance.DestroySurfaceKHR(instance.handle, shadow, nullptr);
    }
};
struct Surface {
    HWND hwnd{};
    std::shared_ptr<Target> target;
};

constexpr uint64_t timeout_ns = 1'000'000'000;
struct CaptureSlot {
    uint64_t generation{};
    VkImage image{};
    VkDeviceMemory memory{};
    VkSemaphore incoming{}, gate{};
    VkFence done{};
    bool pending{};
    uint32_t family{};
    VkCommandPool pool{};
    VkCommandBuffer command{};

    void release_imports(const Device& d) noexcept {
        if (image) d.DestroyImage(d.handle, image, nullptr);
        if (memory) d.FreeMemory(d.handle, memory, nullptr);
        if (incoming) d.DestroySemaphore(d.handle, incoming, nullptr);
        if (gate) d.DestroySemaphore(d.handle, gate, nullptr);
        image = VK_NULL_HANDLE;
        memory = VK_NULL_HANDLE;
        incoming = gate = VK_NULL_HANDLE;
        generation = 0;
    }
    void release(const Device& d) noexcept {
        if (pool) d.DestroyCommandPool(d.handle, pool, nullptr);
        if (done) d.DestroyFence(d.handle, done, nullptr);
        release_imports(d);
    }
    static bool import(const Device& d, HANDLE handle, VkSemaphore& out) noexcept {
        VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
        type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        VkSemaphoreCreateInfo create{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        if (d.timeline) create.pNext = &type;
        VkSemaphore sem{};
        if (d.CreateSemaphore(d.handle, &create, nullptr, &sem) != VK_SUCCESS) return false;
        out = sem;
        VkImportSemaphoreWin32HandleInfoKHR info{VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR};
        info.semaphore = sem;
        info.handleType = fence_type;
        info.handle = handle;
        return d.ImportSemaphoreWin32HandleKHR(d.handle, &info) == VK_SUCCESS;
    }
    bool import(const Device& d, const Slot& slot, VkFormat format, VkExtent3D size) noexcept {
        if (slot.sharing != Sharing::Fence || !slot.fence || !slot.texture) return false;
        if (generation == slot.generation) return true;
        release_imports(d);

        // Win32 NT imports retain the underlying object and do not consume
        // either handle. Session remains the owner of both handles.
        VkExternalMemoryImageCreateInfo external{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
        external.handleTypes = texture_type;
        VkImageCreateInfo desc{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &external};
        desc.imageType = VK_IMAGE_TYPE_2D;
        desc.format = format;
        desc.extent = size;
        desc.mipLevels = desc.arrayLayers = 1;
        desc.samples = VK_SAMPLE_COUNT_1_BIT;
        desc.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        VkImage resource{};
        if (d.CreateImage(d.handle, &desc, nullptr, &resource) != VK_SUCCESS) return false;
        image = resource;
        VkMemoryWin32HandlePropertiesKHR props{VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR};
        if (d.GetMemoryWin32HandlePropertiesKHR(d.handle, texture_type, slot.texture, &props) != VK_SUCCESS)
            return false;
        VkMemoryRequirements req{};
        d.GetImageMemoryRequirements(d.handle, image, &req);
        auto bits = req.memoryTypeBits & props.memoryTypeBits;
        if (!bits) return false;
        VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, nullptr, image};
        VkImportMemoryWin32HandleInfoKHR win32{VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR, &dedicated,
                                               texture_type, slot.texture};
        VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &win32, req.size,
                                   static_cast<uint32_t>(std::countr_zero(bits))};
        VkDeviceMemory mem{};
        if (d.AllocateMemory(d.handle, &alloc, nullptr, &mem) != VK_SUCCESS) return false;
        memory = mem;
        if (d.BindImageMemory(d.handle, image, memory, 0) != VK_SUCCESS) return false;
        if (!import(d, slot.fence, incoming) || !import(d, slot.gate, gate)) return false;
        generation = slot.generation;
        return true;
    }

    bool prepare(const Device& d, uint32_t index) noexcept {
        if (pending) {
            if (d.WaitForFences(d.handle, 1, &done, VK_TRUE, timeout_ns) != VK_SUCCESS) return false;
            pending = false;
        }
        if (!done) {
            VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            VkFence f{};
            if (d.CreateFence(d.handle, &info, nullptr, &f) != VK_SUCCESS) return false;
            done = f;
        } else if (d.ResetFences(d.handle, 1, &done) != VK_SUCCESS)
            return false;
        if (pool && family == index && command) return true;
        if (pool) d.DestroyCommandPool(d.handle, pool, nullptr);
        pool = VK_NULL_HANDLE;
        command = VK_NULL_HANDLE;
        family = index;
        VkCommandPoolCreateInfo info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        info.queueFamilyIndex = index;
        VkCommandPool p{};
        if (d.CreateCommandPool(d.handle, &info, nullptr, &p) != VK_SUCCESS) return false;
        pool = p;
        VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool,
                                          VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        return d.AllocateCommandBuffers(d.handle, &alloc, &command) == VK_SUCCESS;
    }

    bool record(const Device& d, VkImage source, VkExtent3D size) const noexcept {
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (d.BeginCommandBuffer(command, &begin) != VK_SUCCESS) return false;

        VkImageMemoryBarrier barriers[2]{};
        auto& src = barriers[0];
        auto& dst = barriers[1];
        src.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        src.image = source;
        src.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        src.srcQueueFamilyIndex = src.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        src.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        src.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        src.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        src.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        dst.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        dst.image = image;
        dst.subresourceRange = src.subresourceRange;
        dst.srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
        dst.dstQueueFamilyIndex = family;
        dst.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        dst.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        dst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        d.CmdPipelineBarrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0,
                             nullptr, 0, nullptr, 2, barriers);

        VkImageCopy region{};
        region.srcSubresource = region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.extent = size;
        d.CmdCopyImage(command, source, src.newLayout, image, dst.newLayout, 1, &region);

        src.srcAccessMask = src.dstAccessMask;
        src.dstAccessMask = 0;
        std::swap(src.oldLayout, src.newLayout);
        dst.srcAccessMask = dst.dstAccessMask;
        dst.dstAccessMask = 0;
        dst.oldLayout = dst.newLayout;
        dst.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        std::swap(dst.srcQueueFamilyIndex, dst.dstQueueFamilyIndex);
        d.CmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0,
                             nullptr, 0, nullptr, 2, barriers);
        return d.EndCommandBuffer(command) == VK_SUCCESS;
    }
};

struct Waits {
    vku::small::vector<VkPipelineStageFlags, 4> stages;
    vku::small::vector<uint64_t, 4> values;
    VkSemaphore last{};
    explicit Waits(uint32_t count)
        : stages(std::max(1u, count), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT), values(stages.size()) {}
};

struct Chain {
    Device& d;
    std::shared_ptr<Target> target;
    SurfaceDesc desc{};
    VkFormat format{};
    VkPresentModeKHR mode{};
    PresentInfo info{};
    std::vector<VkImage> images;
    std::vector<VkSemaphore> ready;
    CaptureSlot slots[4]{};
    bool failed{};
    VkSwapchainKHR retired{};
    std::optional<VkAllocationCallbacks> allocator;
    std::shared_ptr<Chain> next;

    explicit Chain(Device& device) : d(device) {}
    ~Chain() {
        for (auto& slot : slots) slot.release(d);
        for (auto sem : ready)
            if (sem) d.DestroySemaphore(d.handle, sem, nullptr);
    }
    bool initialize(VkSwapchainKHR swapchain) {
        uint32_t n{};
        if (d.GetSwapchainImagesKHR(d.handle, swapchain, &n, nullptr) != VK_SUCCESS || !n) return false;
        images.resize(n);
        if (d.GetSwapchainImagesKHR(d.handle, swapchain, &n, images.data()) != VK_SUCCESS) return false;
        images.resize(n);
        // Reacquiring an image guarantees that presentation consumed its
        // previous wait. Recycling a Session slot gives no such guarantee.
        ready.resize(n);
        VkSemaphoreCreateInfo create{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        for (auto& sem : ready) {
            VkSemaphore s{};
            if (d.CreateSemaphore(d.handle, &create, nullptr, &s) != VK_SUCCESS) return false;
            sem = s;
        }
        return true;
    }
    bool drain() const noexcept {
        VkFence fences[4]{};
        uint32_t count{};
        for (auto& slot : slots)
            if (slot.pending) fences[count++] = slot.done;
        if (!count) return true;
        VkResult result = d.WaitForFences(d.handle, count, fences, VK_TRUE, timeout_ns);
        return result == VK_SUCCESS || result == VK_ERROR_DEVICE_LOST;
    }
    VkExtent3D size() const noexcept { return {desc.width, desc.height, 1}; }
    bool copy(Queue queue, uint32_t image, const Slot& slot, VkPresentInfoKHR& present, Waits& waits) noexcept {
        if (!queue.copy || image >= images.size()) return false;
        auto& dst = slots[slot.index];
        if (!dst.prepare(d, queue.family) || !dst.import(d, slot, format, size()) ||
            !dst.record(d, images[image], size()))
            return false;

        VkSemaphore signals[]{dst.incoming, ready[image]};
        uint64_t values[]{slot.value, 0};
        VkTimelineSemaphoreSubmitInfo timeline{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
                                               nullptr,
                                               present.waitSemaphoreCount,
                                               waits.values.data(),
                                               2,
                                               values};
        VkD3D12FenceSubmitInfoKHR binary{VK_STRUCTURE_TYPE_D3D12_FENCE_SUBMIT_INFO_KHR,
                                         nullptr,
                                         present.waitSemaphoreCount,
                                         waits.values.data(),
                                         2,
                                         values};
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.pNext = d.timeline ? static_cast<const void*>(&timeline) : &binary;
        submit.waitSemaphoreCount = present.waitSemaphoreCount;
        submit.pWaitSemaphores = present.pWaitSemaphores;
        submit.pWaitDstStageMask = waits.stages.data();
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &dst.command;
        submit.signalSemaphoreCount = 2;
        submit.pSignalSemaphores = signals;

        if (d.QueueSubmit(queue.handle, 1, &submit, holds(slot) ? VK_NULL_HANDLE : dst.done) != VK_SUCCESS)
            return false;
        dst.pending = true;
        // Each successful copy consumes the preceding wait list exactly
        // once. A failed copy leaves it for the next copy or the real present.
        waits.last = ready[image];
        present.pWaitSemaphores = &waits.last;
        present.waitSemaphoreCount = 1;
        return true;
    }
    // Only timeline semaphores can wait for a signal that is yet to come.
    bool holds(const Slot& slot) const noexcept { return slot.hold && d.timeline; }
    // Keeps the next frame off the GPU, since a semaphore wait also covers
    // everything later in submission order. Call this after the present, which
    // would otherwise block until the gate opens.
    void hold(Queue queue, const Slot& slot) noexcept {
        auto& dst = slots[slot.index];
        const VkPipelineStageFlags all = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        VkTimelineSemaphoreSubmitInfo open{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, nullptr, 1,
                                           &slot.value};
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, &open, 1, &dst.gate, &all};
        d.QueueSubmit(queue.handle, 1, &submit, dst.done);
    }
};

UINT interval(VkPresentModeKHR mode) noexcept {
    return mode == VK_PRESENT_MODE_FIFO_KHR || mode == VK_PRESENT_MODE_FIFO_RELAXED_KHR ||
           mode == VK_PRESENT_MODE_FIFO_LATEST_READY_KHR;
}

struct Frame {
    std::shared_ptr<Chain> chain;
    std::shared_ptr<Session> session;
    Slot slot; // set after a copy
    void capture(Queue queue, uint32_t image, VkPresentInfoKHR& present, Waits& waits) noexcept {
        auto& c = *chain;
        auto& target = *c.target;
        if (target.writing.test_and_set()) return;
        session = target.session.load();
        if (!session) {
            target.writing.clear();
            return;
        }
        target.window.sync();
        auto next = session->begin_frame(c.desc);
        if (!next) return;
        // Do not let a later signal on a different queue overtake an older
        // write to the same imported D3D fence.
        auto previous = target.previous.lock();
        if ((!previous || (previous == chain && target.last_queue == queue.handle) || previous->drain()) &&
            c.copy(queue, image, next, present, waits)) {
            target.previous = chain;
            target.last_queue = queue.handle;
            slot = next;
            session->submit(c.info);
            c.failed = false;
        } else {
            session->cancel();
            if (!c.failed) report("Vulkan back buffer capture failed", E_FAIL);
            c.failed = true;
        }
    }
    void finish(Queue queue) noexcept {
        if (!session) return;
        if (slot && chain->holds(slot)) chain->hold(queue, slot);
        session->throttle();
        chain->target->writing.clear();
    }
};

VkResult present(Device& d, Queue queue, const VkPresentInfoKHR* original) noexcept try {
    if (!d.enabled) return d.QueuePresentKHR(queue.handle, original);
    vku::small::vector<Frame, 2> frames(original->swapchainCount);
    uint32_t shadows{};
    bool capturing = false;
    for (uint32_t k = 0; k < frames.size(); ++k) {
        frames[k].chain = d.chains.get(original->pSwapchains[k]);
        if (frames[k].chain) {
            capturing = true;
            if (frames[k].chain->target->shadow) ++shadows;
        }
    }
    if (!capturing) return d.QueuePresentKHR(queue.handle, original);

    auto info = *original;
    Extensions extensions;
    std::vector<VkPresentModeKHR> modes;
    VkSwapchainPresentModeInfoKHR mixed{};
    if (auto requested = find_ext<VkSwapchainPresentModeInfoKHR>(info.pNext); shadows && requested) {
        const void* replacement = requested->pNext;
        if (shadows < info.swapchainCount) {
            // A mixed batch still needs the application's dynamic mode for
            // each untouched swapchain. Keep one driver call and its pResults.
            mixed = *requested;
            modes.assign(mixed.pPresentModes, mixed.pPresentModes + mixed.swapchainCount);
            mixed.pPresentModes = modes.data();
            replacement = &mixed;
        }
        for (uint32_t k = 0; k < frames.size(); ++k) {
            if (auto& chain = frames[k].chain; chain && chain->target->shadow) {
                chain->info.interval = interval(requested->pPresentModes[k]);
                if (!modes.empty()) modes[k] = chain->mode;
            }
        }
        if (!extensions.replace<VkDisplayPresentInfoKHR, VkPresentRegionsKHR, VkDeviceGroupPresentInfoKHR,
                                VkPresentIdKHR, VkPresentId2KHR, VkPresentTimingsInfoEXT,
                                VkPresentTimesInfoGOOGLE, VkFrameBoundaryEXT, VkSwapchainPresentFenceInfoKHR,
                                VkSetPresentConfigNV, VkFrameBoundaryTensorsARM>(info.pNext, requested,
                                                                                 replacement))
            return d.QueuePresentKHR(queue.handle, original);
    }
    // Finish all potentially throwing allocations before the first submit.
    Waits waits(info.waitSemaphoreCount);
    for (uint32_t k = 0; k < frames.size(); ++k)
        if (frames[k].chain) frames[k].capture(queue, info.pImageIndices[k], info, waits);
    auto result = d.QueuePresentKHR(queue.handle, &info);
    for (auto& frame : frames) frame.finish(queue);
    return result;
} catch (...) {
    return d.QueuePresentKHR(queue.handle, original);
}
} // namespace
} // namespace lsfg
#pragma pop_macro("small")
