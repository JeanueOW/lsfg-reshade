#include "backend.hpp"
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include <vulkan/vulkan.h>
#include <array>
#include <span>

namespace lsfg {
namespace {
void vk_check(VkResult result, const char* operation) {
    if (result != VK_SUCCESS)
        throw std::runtime_error(std::format("{} returned {}", operation, static_cast<int>(result)));
}
#define VK_CHECK(expr) vk_check((expr), #expr)

// clang-format off
#define VK_FUNCTIONS(X) \
    X(CreateInstance) X(DestroyInstance) X(EnumeratePhysicalDevices) X(GetPhysicalDeviceQueueFamilyProperties) \
    X(CreateWin32SurfaceKHR) X(DestroySurfaceKHR) X(GetPhysicalDeviceSurfaceSupportKHR) \
    X(GetPhysicalDeviceSurfaceCapabilitiesKHR) X(GetPhysicalDeviceSurfaceFormatsKHR) X(GetPhysicalDeviceSurfacePresentModesKHR) \
    X(CreateDevice) X(DestroyDevice) X(GetDeviceQueue) X(DeviceWaitIdle) X(QueueSubmit) \
    X(CreateCommandPool) X(DestroyCommandPool) X(AllocateCommandBuffers) X(ResetCommandBuffer) \
    X(BeginCommandBuffer) X(EndCommandBuffer) X(CmdBeginRenderPass) X(CmdEndRenderPass) X(CmdClearAttachments) \
    X(CreateRenderPass) X(DestroyRenderPass) X(CreateFramebuffer) X(DestroyFramebuffer) X(CreateImageView) X(DestroyImageView) \
    X(CreateFence) X(WaitForFences) X(ResetFences) X(DestroyFence) X(CreateSemaphore) X(DestroySemaphore) \
    X(CreateSwapchainKHR) X(DestroySwapchainKHR) X(GetSwapchainImagesKHR) X(AcquireNextImageKHR) X(QueuePresentKHR) \
    X(CreateShaderModule) X(DestroyShaderModule) X(CreatePipelineLayout) X(DestroyPipelineLayout) \
    X(CreateGraphicsPipelines) X(DestroyPipeline) X(CmdBindPipeline) X(CmdPushConstants) X(CmdSetViewport) \
    X(CmdSetScissor) X(CmdDraw)
// clang-format on
constexpr uint32_t load_vertex[] = {
#include "load.vert.inc"
};
constexpr uint32_t load_pixel[] = {
#include "load.frag.inc"
};

class Vulkan final : public Backend {
    const Options& o_;
    HMODULE loader_ = nullptr;
#define DECLARE(name) PFN_vk##name vk##name = nullptr;
    VK_FUNCTIONS(DECLARE)
#undef DECLARE
    VkInstance instance_{};
    VkSurfaceKHR surface_{};
    VkPhysicalDevice physical_{};
    uint32_t family_ = 0;
    VkDevice device_{};
    VkQueue queue_{};
    VkCommandPool pool_{};
    VkRenderPass pass_{};
    VkSwapchainKHR chain_{};
    VkExtent2D extent_{};
    VkSurfaceFormatKHR format_{};
    struct Frame {
        VkCommandBuffer command{};
        VkSemaphore acquired{};
        VkFence fence{};
    };
    struct Image {
        VkImageView view{};
        VkFramebuffer framebuffer{};
        VkSemaphore rendered{};
    };
    std::array<Frame, 2> frames_{};
    std::vector<Image> images_;
    uint32_t current_ = 0, index_ = 0;
    bool recreate_ = false;
    VkPipelineLayout layout_{};
    VkPipeline load_{};

    void create_load() {
        VkPushConstantRange range{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(uint32_t)};
        VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        layout.pushConstantRangeCount = 1;
        layout.pPushConstantRanges = &range;
        VK_CHECK(vkCreatePipelineLayout(device_, &layout, nullptr, &layout_));
        std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
        auto stage = [this](std::span<const uint32_t> code, VkShaderStageFlagBits kind) {
            VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            info.codeSize = code.size_bytes();
            info.pCode = code.data();
            VkPipelineShaderStageCreateInfo result{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
            result.stage = kind;
            result.pName = "main";
            VK_CHECK(vkCreateShaderModule(device_, &info, nullptr, &result.module));
            return result;
        };
        stages[0] = stage(load_vertex, VK_SHADER_STAGE_VERTEX_BIT);
        stages[1] = stage(load_pixel, VK_SHADER_STAGE_FRAGMENT_BIT);
        VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo assembly{
            VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo view{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        view.viewportCount = view.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.lineWidth = 1;
        VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState target{};
        target.colorWriteMask = 15;
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend.attachmentCount = 1;
        blend.pAttachments = &target;
        const VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dynamic.dynamicStateCount = 2;
        dynamic.pDynamicStates = states;
        VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        info.stageCount = 2;
        info.pStages = stages.data();
        info.pVertexInputState = &input;
        info.pInputAssemblyState = &assembly;
        info.pViewportState = &view;
        info.pRasterizationState = &raster;
        info.pMultisampleState = &samples;
        info.pColorBlendState = &blend;
        info.pDynamicState = &dynamic;
        info.layout = layout_;
        info.renderPass = pass_;
        VK_CHECK(vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &info, nullptr, &load_));
        for (auto& s : stages)
            vkDestroyShaderModule(device_, s.module, nullptr);
    }
    void burn(VkCommandBuffer cmd, Burst burst) {
        const VkViewport view{0, 0, float(extent_.width), float(extent_.height), 0, 1};
        const VkRect2D clip{{}, extent_};
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, load_);
        vkCmdSetViewport(cmd, 0, 1, &view);
        vkCmdSetScissor(cmd, 0, 1, &clip);
        vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(burst.loops), &burst.loops);
        for (int i = 0; i < burst.draws; ++i)
            vkCmdDraw(cmd, 3, 1, 0, 0);
    }
    void choose_device() {
        uint32_t count = 0;
        VK_CHECK(vkEnumeratePhysicalDevices(instance_, &count, nullptr));
        std::vector<VkPhysicalDevice> devices(count);
        VK_CHECK(vkEnumeratePhysicalDevices(instance_, &count, devices.data()));
        for (auto device : devices) {
            uint32_t n = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(device, &n, nullptr);
            std::vector<VkQueueFamilyProperties> families(n);
            vkGetPhysicalDeviceQueueFamilyProperties(device, &n, families.data());
            for (uint32_t i = 0; i < n; ++i) {
                VkBool32 supported = 0;
                VK_CHECK(vkGetPhysicalDeviceSurfaceSupportKHR(device, i, surface_, &supported));
                if (supported && (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
                    physical_ = device;
                    family_ = i;
                    return;
                }
            }
        }
        throw std::runtime_error("No Vulkan graphics/present queue");
    }
    void create_pass() {
        uint32_t count = 0;
        VK_CHECK(vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &count, nullptr));
        std::vector<VkSurfaceFormatKHR> formats(count);
        VK_CHECK(vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &count, formats.data()));
        format_.colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        if (o_.format == L"rgba8")
            format_.format = VK_FORMAT_R8G8B8A8_UNORM;
        else if (o_.format == L"bgra8")
            format_.format = VK_FORMAT_B8G8R8A8_UNORM;
        else if (o_.format == L"rgba8_srgb")
            format_.format = VK_FORMAT_R8G8B8A8_SRGB;
        else if (o_.format == L"rgb10a2" || o_.format == L"hdr10") {
            format_.format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
            if (o_.format == L"hdr10")
                format_.colorSpace = VK_COLOR_SPACE_HDR10_ST2084_EXT;
        } else if (o_.format == L"scrgb") {
            format_ = {VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT};
        }
        require(std::any_of(
                    formats.begin(), formats.end(),
                    [this](auto f) { return f.format == format_.format && f.colorSpace == format_.colorSpace; }),
                "Requested Vulkan format/color space unavailable");
        VkAttachmentDescription attachment{};
        attachment.format = format_.format;
        attachment.samples = VK_SAMPLE_COUNT_1_BIT;
        attachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachment.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};
        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount = 1;
        sub.pColorAttachments = &ref;
        VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        info.attachmentCount = 1;
        info.pAttachments = &attachment;
        info.subpassCount = 1;
        info.pSubpasses = &sub;
        VK_CHECK(vkCreateRenderPass(device_, &info, nullptr, &pass_));
    }
    void release_images() noexcept {
        for (auto& img : images_) {
            vkDestroyFramebuffer(device_, img.framebuffer, nullptr);
            vkDestroyImageView(device_, img.view, nullptr);
            vkDestroySemaphore(device_, img.rendered, nullptr);
        }
        images_.clear();
    }
    void rebuild() {
        VK_CHECK(vkDeviceWaitIdle(device_));
        VkSurfaceCapabilitiesKHR caps;
        VK_CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_, surface_, &caps));
        extent_ = caps.currentExtent;
        require(extent_.width && extent_.height, "Cannot present to an empty surface");
        VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
        info.surface = surface_;
        info.minImageCount = std::max(caps.minImageCount, uint32_t(o_.buffers));
        require(!caps.maxImageCount || info.minImageCount <= caps.maxImageCount,
                "Vulkan buffer count exceeds limit");
        info.imageFormat = format_.format;
        info.imageColorSpace = format_.colorSpace;
        info.imageExtent = extent_;
        info.imageArrayLayers = 1;
        info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        info.preTransform = caps.currentTransform;
        info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
        if (!o_.vsync) {
            uint32_t n = 0;
            VK_CHECK(vkGetPhysicalDeviceSurfacePresentModesKHR(physical_, surface_, &n, nullptr));
            std::vector<VkPresentModeKHR> modes(n);
            VK_CHECK(vkGetPhysicalDeviceSurfacePresentModesKHR(physical_, surface_, &n, modes.data()));
            for (auto mode : {VK_PRESENT_MODE_IMMEDIATE_KHR, VK_PRESENT_MODE_MAILBOX_KHR})
                if (std::find(modes.begin(), modes.end(), mode) != modes.end()) {
                    info.presentMode = mode;
                    break;
                }
        }
        info.clipped = VK_TRUE;
        info.oldSwapchain = chain_;
        VkSwapchainKHR next{};
        VK_CHECK(vkCreateSwapchainKHR(device_, &info, nullptr, &next));
        release_images();
        if (chain_)
            vkDestroySwapchainKHR(device_, chain_, nullptr);
        chain_ = next;
        uint32_t n = 0;
        VK_CHECK(vkGetSwapchainImagesKHR(device_, chain_, &n, nullptr));
        std::vector<VkImage> buffers(n);
        VK_CHECK(vkGetSwapchainImagesKHR(device_, chain_, &n, buffers.data()));
        images_.resize(n);
        for (uint32_t i = 0; i < n; ++i) {
            auto& img = images_[i];
            VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            view.image = buffers[i];
            view.viewType = VK_IMAGE_VIEW_TYPE_2D;
            view.format = format_.format;
            view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            VK_CHECK(vkCreateImageView(device_, &view, nullptr, &img.view));
            VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fb.renderPass = pass_;
            fb.attachmentCount = 1;
            fb.pAttachments = &img.view;
            fb.width = extent_.width;
            fb.height = extent_.height;
            fb.layers = 1;
            VK_CHECK(vkCreateFramebuffer(device_, &fb, nullptr, &img.framebuffer));
            // Reacquiring this image guarantees presentation consumed its last semaphore.
            VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            VK_CHECK(vkCreateSemaphore(device_, &sem, nullptr, &img.rendered));
        }
        recreate_ = false;
    }

  public:
    explicit Vulkan(const Options& o) : o_(o) {}
    void init(HWND window) {
        require(!o_.waitable && o_.swap == L"flip_discard", "Vulkan does not support DXGI swap options");
        loader_ = LoadLibraryW(L"vulkan-1.dll");
        require(loader_ != nullptr, "Vulkan loader unavailable");
#define LOAD(name)                                                                                                \
    vk##name = std::bit_cast<PFN_vk##name>(GetProcAddress(loader_, "vk" #name));                                  \
    require(vk##name != nullptr, "Missing vk" #name);
        VK_FUNCTIONS(LOAD)
#undef LOAD
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.pApplicationName = "fgprobe";
        app.apiVersion = VK_API_VERSION_1_2;
        const char* extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME,
                                    VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME};
        VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        info.pApplicationInfo = &app;
        info.enabledExtensionCount = o_.format == L"hdr10" || o_.format == L"scrgb" ? 3 : 2;
        info.ppEnabledExtensionNames = extensions;
        VK_CHECK(vkCreateInstance(&info, nullptr, &instance_));
        VkWin32SurfaceCreateInfoKHR surface{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
        surface.hwnd = window;
        surface.hinstance = GetModuleHandleW(nullptr);
        VK_CHECK(vkCreateWin32SurfaceKHR(instance_, &surface, nullptr, &surface_));
        choose_device();
        float priority = 1.f;
        VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        queue.queueFamilyIndex = family_;
        queue.queueCount = 1;
        queue.pQueuePriorities = &priority;
        const char* swap = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
        VkDeviceCreateInfo device{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        device.queueCreateInfoCount = 1;
        device.pQueueCreateInfos = &queue;
        device.enabledExtensionCount = 1;
        device.ppEnabledExtensionNames = &swap;
        VK_CHECK(vkCreateDevice(physical_, &device, nullptr, &device_));
        vkGetDeviceQueue(device_, family_, 0, &queue_);
        VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pool.queueFamilyIndex = family_;
        VK_CHECK(vkCreateCommandPool(device_, &pool, nullptr, &pool_));
        for (auto& frame : frames_) {
            VkCommandBufferAllocateInfo cmd{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            cmd.commandPool = pool_;
            cmd.commandBufferCount = 1;
            VK_CHECK(vkAllocateCommandBuffers(device_, &cmd, &frame.command));
            VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            VK_CHECK(vkCreateSemaphore(device_, &sem, nullptr, &frame.acquired));
            VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
            VK_CHECK(vkCreateFence(device_, &fence, nullptr, &frame.fence));
        }
        create_pass();
        rebuild();
    }
    ~Vulkan() override {
        if (device_) {
            vkDeviceWaitIdle(device_);
            release_images();
            if (chain_)
                vkDestroySwapchainKHR(device_, chain_, nullptr);
            for (auto& frame : frames_) {
                vkDestroySemaphore(device_, frame.acquired, nullptr);
                vkDestroyFence(device_, frame.fence, nullptr);
            }
            vkDestroyCommandPool(device_, pool_, nullptr);
            vkDestroyPipeline(device_, load_, nullptr);
            vkDestroyPipelineLayout(device_, layout_, nullptr);
            vkDestroyRenderPass(device_, pass_, nullptr);
            vkDestroyDevice(device_, nullptr);
        }
        if (surface_)
            vkDestroySurfaceKHR(instance_, surface_, nullptr);
        if (instance_)
            vkDestroyInstance(instance_, nullptr);
        if (loader_)
            FreeLibrary(loader_);
    }
    void resize(int, int) override { rebuild(); }
    void draw(const Scene& rects) override {
        auto& frame = frames_[current_];
        VK_CHECK(vkWaitForFences(device_, 1, &frame.fence, VK_TRUE, 1000000000));
        if (recreate_)
            rebuild();
        for (int attempt = 0;; ++attempt) {
            auto result =
                vkAcquireNextImageKHR(device_, chain_, 1000000000, frame.acquired, VK_NULL_HANDLE, &index_);
            if (result == VK_ERROR_OUT_OF_DATE_KHR && attempt < 2) {
                rebuild();
                continue;
            }
            if (result == VK_SUBOPTIMAL_KHR)
                recreate_ = true;
            else
                vk_check(result, "vkAcquireNextImageKHR");
            break;
        }
        require(extent_.width == UINT(rects[0].w) && extent_.height == UINT(rects[0].h),
                "Unexpected Vulkan surface size");
        auto& img = images_[index_];
        auto cmd = frame.command;
        uint32_t waits = 1; // only the first submission waits for the image
        auto run = [&](uint32_t signals, auto record) {
            VK_CHECK(vkResetCommandBuffer(cmd, 0));
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            VK_CHECK(vkBeginCommandBuffer(cmd, &begin));
            VkRenderPassBeginInfo render{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
            render.renderPass = pass_;
            render.framebuffer = img.framebuffer;
            render.renderArea.extent = extent_;
            vkCmdBeginRenderPass(cmd, &render, VK_SUBPASS_CONTENTS_INLINE);
            record();
            vkCmdEndRenderPass(cmd);
            VK_CHECK(vkEndCommandBuffer(cmd));
            VkPipelineStageFlags stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            submit.waitSemaphoreCount = std::exchange(waits, 0);
            submit.pWaitSemaphores = &frame.acquired;
            submit.pWaitDstStageMask = &stage;
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &cmd;
            submit.signalSemaphoreCount = signals;
            submit.pSignalSemaphores = &img.rendered;
            VK_CHECK(vkResetFences(device_, 1, &frame.fence));
            VK_CHECK(vkQueueSubmit(queue_, 1, &submit, frame.fence));
        };
        const double ms = std::exchange(stall_, 0);
        if (ms && !rate_) {
            create_load();
            rate_ = calibrate([&](Burst burst) {
                run(0, [&] { burn(cmd, burst); });
                VK_CHECK(vkWaitForFences(device_, 1, &frame.fence, VK_TRUE, 1000000000));
            });
        }
        run(1, [&] {
            if (ms)
                burn(cmd, {ms, rate_});
            for (int p = passes(o_.load, rects[0].w, rects[0].h); p > 0; --p)
                for (auto r : rects) {
                    VkClearAttachment clear{};
                    clear.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                    unpack(r.rgb, clear.clearValue.color.float32);
                    VkClearRect clip{{{r.x, r.y}, {UINT(r.w), UINT(r.h)}}, 0, 1};
                    vkCmdClearAttachments(cmd, 1, &clear, 1, &clip);
                }
        });
    }
    bool present() override {
        VkPresentInfoKHR info{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        info.waitSemaphoreCount = 1;
        info.pWaitSemaphores = &images_[index_].rendered;
        info.swapchainCount = 1;
        info.pSwapchains = &chain_;
        info.pImageIndices = &index_;
        auto result = vkQueuePresentKHR(queue_, &info);
        current_ = (current_ + 1) % 2;
        if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR)
            recreate_ = true;
        else
            vk_check(result, "vkQueuePresentKHR");
        return result != VK_ERROR_OUT_OF_DATE_KHR;
    }
};
} // namespace
std::unique_ptr<Backend> make_vulkan(HWND window, const Options& o) {
    auto backend = std::make_unique<Vulkan>(o);
    backend->init(window);
    return backend;
}
} // namespace lsfg
