#include "common.hpp"
#include <addon/config.hpp>
#include <present/session.hpp>
#include <reshade.hpp>
#include <gl/GL.h>
#include <algorithm>
#include <bit>
#include <map>
#include <mutex>

namespace lsfg {
namespace {
using Chain = reshade::api::swapchain;
using Device = reshade::api::device;
using Api = reshade::api::device_api;
constexpr GLenum read_fbo = 0x8CA8, draw_fbo = 0x8CA9, read_binding = 0x8CAA, draw_binding = 0x8CA6;
constexpr GLenum color0 = 0x8CE0, complete = 0x8CD5, framebuffer_srgb = 0x8DB9, samples = 0x80A9;
constexpr GLenum attachment_type = 0x8211, red_size = 0x8212, rgba8 = 0x8058, rgb10a2 = 0x8059,
                 rgba16f = 0x881A;
constexpr GLenum dedicated_memory = 0x9581, d3d11_image = 0x958B, general_layout = 0x958D;
constexpr GLenum d3d12_fence = 0x9594, fence_value = 0x9595, extension_count = 0x821D;

HMODULE module;
decltype(&wglGetProcAddress) get_proc;
decltype(&wglGetCurrentContext) current_context;
decltype(&wglGetCurrentDC) current_dc;
decltype(&wglDeleteContext) original_delete;
BOOL(WINAPI* original_swap)(HDC);
decltype(&glGetError) original_error;

template <class T> bool load(T& fn, const char* name) noexcept {
    auto address = GetProcAddress(module, name);
    if (!address && get_proc) address = get_proc(name);
    const auto value = reinterpret_cast<uintptr_t>(address);
    if (value <= 3 || value == UINTPTR_MAX) return false;
    fn = std::bit_cast<T>(address);
    return true;
}

struct Gl {
    decltype(&glGetIntegerv) get{};
    decltype(&glGetString) string{};
    decltype(&glReadBuffer) read_buffer{};
    decltype(&glIsEnabled) enabled{};
    decltype(&glEnable) enable{};
    decltype(&glDisable) disable{};
    decltype(&glGenTextures) gen_textures{};
    decltype(&glDeleteTextures) delete_textures{};
    decltype(&glBindTexture) bind_texture{};
    decltype(&glFlush) flush{};
    const GLubyte*(APIENTRY* string_at)(GLenum, GLuint){};
    GLboolean(APIENTRY* enabled_at)(GLenum, GLuint) {};
    void(APIENTRY* enable_at)(GLenum, GLuint){};
    void(APIENTRY* disable_at)(GLenum, GLuint){};
    void(APIENTRY* gen_fbo)(GLsizei, GLuint*){};
    void(APIENTRY* delete_fbo)(GLsizei, const GLuint*){};
    void(APIENTRY* bind_fbo)(GLenum, GLuint){};
    void(APIENTRY* attach)(GLenum, GLenum, GLenum, GLuint, GLint){};
    void(APIENTRY* attachment)(GLenum, GLenum, GLenum, GLint*){};
    GLenum(APIENTRY* status)(GLenum) {};
    void(APIENTRY* blit)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum){};
    void(APIENTRY* storage)(GLenum, GLsizei, GLenum, GLsizei, GLsizei){};
    void(APIENTRY* create_memory)(GLsizei, GLuint*){};
    void(APIENTRY* delete_memory)(GLsizei, const GLuint*){};
    void(APIENTRY* memory_parameter)(GLuint, GLenum, const GLint*){};
    void(APIENTRY* import_memory)(GLuint, uint64_t, GLenum, void*){};
    void(APIENTRY* storage_memory)(GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLuint, uint64_t){};
    void(APIENTRY* gen_semaphores)(GLsizei, GLuint*){};
    void(APIENTRY* delete_semaphores)(GLsizei, const GLuint*){};
    void(APIENTRY* import_semaphore)(GLuint, GLenum, void*){};
    void(APIENTRY* semaphore_parameter)(GLuint, GLenum, const uint64_t*){};
    void(APIENTRY* signal)(GLuint, GLuint, const GLuint*, GLuint, const GLuint*, const GLenum*){};
    void(APIENTRY* wait)(GLuint, GLuint, const GLuint*, GLuint, const GLuint*, const GLenum*){};
    int(WINAPI* swap_interval)(){};
    HDC(WINAPI* read_dc)() {};

    GLint integer(GLenum key) const noexcept {
        GLint value = 0;
        get(key, &value);
        return value;
    }
    bool init() noexcept {
        if (!load(get, "glGetIntegerv") || !load(string, "glGetString")) return false;
        const auto version = reinterpret_cast<const char*>(string(GL_VERSION));
        // Avoid querying GL_NUM_EXTENSIONS or split FBO state on a legacy 1.x/2.x context.
        if (!version || version[0] < '3' || version[0] > '9' || !load(string_at, "glGetStringi")) {
            report("OpenGL framebuffer blit unavailable");
            return false;
        }
        bool memory = false, semaphore = false;
        bool indexed = version[0] > '4' || (version[0] == '4' && version[2] >= '1');
        const GLint count = integer(extension_count);
        for (GLint i = 0; i < count; ++i) {
            const auto name = reinterpret_cast<const char*>(string_at(GL_EXTENSIONS, i));
            if (!name) continue;
            memory |= !strcmp(name, "GL_EXT_memory_object_win32");
            semaphore |= !strcmp(name, "GL_EXT_semaphore_win32");
            indexed |= !strcmp(name, "GL_ARB_viewport_array");
        }
        if (!memory || !semaphore) {
            report(!memory ? "GL_EXT_memory_object_win32 unavailable" : "GL_EXT_semaphore_win32 unavailable");
            return false;
        }
        load(swap_interval, "wglGetSwapIntervalEXT");
        load(read_dc, "wglGetCurrentReadDCARB");
        load(storage, "glTexStorage2D");
        if ((indexed && (!load(enabled_at, "glIsEnabledi") || !load(enable_at, "glEnablei") ||
                         !load(disable_at, "glDisablei"))) ||
            !load(read_buffer, "glReadBuffer") || !load(enabled, "glIsEnabled") || !load(enable, "glEnable") ||
            !load(disable, "glDisable") || !load(gen_textures, "glGenTextures") ||
            !load(delete_textures, "glDeleteTextures") || !load(bind_texture, "glBindTexture") ||
            !load(flush, "glFlush") || !load(gen_fbo, "glGenFramebuffers") ||
            !load(delete_fbo, "glDeleteFramebuffers") || !load(bind_fbo, "glBindFramebuffer") ||
            !load(attach, "glFramebufferTexture2D") ||
            !load(attachment, "glGetFramebufferAttachmentParameteriv") ||
            !load(status, "glCheckFramebufferStatus") || !load(blit, "glBlitFramebuffer") ||
            !load(create_memory, "glCreateMemoryObjectsEXT") ||
            !load(delete_memory, "glDeleteMemoryObjectsEXT") ||
            !load(memory_parameter, "glMemoryObjectParameterivEXT") ||
            !load(import_memory, "glImportMemoryWin32HandleEXT") ||
            !load(storage_memory, "glTexStorageMem2DEXT") || !load(gen_semaphores, "glGenSemaphoresEXT") ||
            !load(delete_semaphores, "glDeleteSemaphoresEXT") ||
            !load(import_semaphore, "glImportSemaphoreWin32HandleEXT") ||
            !load(semaphore_parameter, "glSemaphoreParameterui64vEXT") ||
            !load(signal, "glSignalSemaphoreEXT") || !load(wait, "glWaitSemaphoreEXT")) {
            report("OpenGL capture entry points unavailable");
            return false;
        }
        return true;
    }
};

struct State {
    const Gl& gl;
    GLint read, draw, buffer, texture;
    bool scissor, srgb;
    explicit State(const Gl& g) noexcept : gl(g) {
        read = gl.integer(read_binding);
        draw = gl.integer(draw_binding);
        // Blit ignores color masks. Bind only on the already active unit.
        texture = gl.integer(GL_TEXTURE_BINDING_2D);
        scissor = (gl.enabled_at ? gl.enabled_at(GL_SCISSOR_TEST, 0) : gl.enabled(GL_SCISSOR_TEST)) != 0;
        srgb = gl.enabled(framebuffer_srgb) != 0;
        if (scissor) {
            if (gl.disable_at)
                gl.disable_at(GL_SCISSOR_TEST, 0);
            else
                gl.disable(GL_SCISSOR_TEST);
        }
        if (srgb) gl.disable(framebuffer_srgb);
        gl.bind_fbo(draw_fbo, 0);
        gl.bind_fbo(read_fbo, 0);
        // GL_READ_BUFFER belongs to the framebuffer. Preserve the default
        // framebuffer's selector even if the application left an FBO bound.
        buffer = gl.integer(GL_READ_BUFFER);
    }
    ~State() {
        gl.bind_texture(GL_TEXTURE_2D, texture);
        gl.bind_fbo(read_fbo, 0);
        gl.read_buffer(buffer);
        gl.bind_fbo(read_fbo, read);
        gl.bind_fbo(draw_fbo, draw);
        if (srgb) gl.enable(framebuffer_srgb);
        if (scissor) {
            if (gl.enable_at)
                gl.enable_at(GL_SCISSOR_TEST, 0);
            else
                gl.enable(GL_SCISSOR_TEST);
        }
    }
};

struct Target {
    uint64_t generation{};
    GLuint memory{}, texture{}, fbo{}, semaphore{}, gate{};
    void clear(const Gl& gl) noexcept {
        if (fbo) gl.delete_fbo(1, &fbo);
        if (texture) gl.delete_textures(1, &texture);
        if (memory) gl.delete_memory(1, &memory);
        if (semaphore) gl.delete_semaphores(1, &semaphore);
        if (gate) gl.delete_semaphores(1, &gate);
        *this = {};
    }
    bool bind(const Gl& gl, Slot slot, GLenum format, GLsizei w, GLsizei h, bool local) noexcept {
        if (generation == slot.generation) {
            gl.bind_fbo(draw_fbo, fbo);
            return true;
        }
        clear(gl);
        gl.gen_textures(1, &texture);
        if (!texture) return false;
        gl.bind_texture(GL_TEXTURE_2D, texture);
        if (local) {
            if (!gl.storage) return false;
            gl.storage(GL_TEXTURE_2D, 1, format, w, h);
        } else {
            gl.gen_semaphores(1, &semaphore);
            gl.gen_semaphores(1, &gate);
            if (!semaphore || !gate) return false;
            gl.import_semaphore(semaphore, d3d12_fence, slot.fence);
            gl.import_semaphore(gate, d3d12_fence, slot.gate);
            if (original_error() != GL_NO_ERROR) return false;
            gl.create_memory(1, &memory);
            if (!memory) return false;
            const GLint one = 1;
            gl.memory_parameter(memory, dedicated_memory, &one);
            const uint64_t bytes = uint64_t(w) * h * (format == rgba16f ? 8 : 4);
            gl.import_memory(memory, bytes * 2, d3d11_image, slot.texture);
            gl.storage_memory(GL_TEXTURE_2D, 1, format, w, h, memory, 0);
        }
        gl.gen_fbo(1, &fbo);
        if (!fbo) return false;
        gl.bind_fbo(draw_fbo, fbo);
        gl.attach(draw_fbo, color0, GL_TEXTURE_2D, texture, 0);
        if (gl.status(draw_fbo) != complete || original_error() != GL_NO_ERROR) return false;
        generation = slot.generation;
        return true;
    }
};

bool clear_errors() noexcept {
    for (unsigned i = 0; i < 16; ++i)
        if (original_error() == GL_NO_ERROR) return i == 0;
    return false;
}
struct Imports {
    Target targets[4], resolved;
    std::unique_ptr<Imports> next;
    void clear(const Gl& gl) noexcept {
        for (auto& target : targets)
            target.clear(gl);
        resolved.clear(gl);
    }
    bool copy(const Gl& gl, Slot slot, GLenum format, GLsizei w, GLsizei h, bool msaa) noexcept {
        if (slot.sharing != Sharing::Fence || !slot.fence || !slot.texture) return false;
        // Resize retires slots independently. Only the returned index is
        // guaranteed free of outstanding readers and writers.
        gl.read_buffer(GL_BACK);
        if (msaa) {
            if (!resolved.bind(gl, slot, format, w, h, true)) return false;
            gl.blit(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            gl.bind_fbo(read_fbo, resolved.fbo);
        }
        auto& target = targets[slot.index];
        if (!target.bind(gl, slot, format, w, h, false)) return false;
        gl.blit(0, 0, w, h, 0, h, w, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        return true;
    }
    bool signal(const Gl& gl, Slot slot) const noexcept {
        const auto& target = targets[slot.index];
        gl.semaphore_parameter(target.semaphore, fence_value, &slot.value);
        if (original_error() != GL_NO_ERROR) return false;
        gl.signal(target.semaphore, 0, nullptr, 1, &target.texture, &general_layout);
        gl.flush();
        return original_error() == GL_NO_ERROR;
    }
    void hold(const Gl& gl, Slot slot) const noexcept {
        const auto& target = targets[slot.index];
        gl.semaphore_parameter(target.gate, fence_value, &slot.value);
        gl.wait(target.gate, 0, nullptr, 0, nullptr, nullptr);
        clear_errors();
    }
};

// glGetError consumes a flag and GL has no setter for it. Keep application
// errors on their HGLRC until the application actually asks for them.
std::atomic<unsigned> pending_errors{};
struct Context {
    HGLRC rc{};
    Device* group{};
    Gl gl;
    bool checked{}, supported{};
    GLenum errors[16]{};
    unsigned count{};
    std::mutex lock;
    std::unique_ptr<Imports> deferred;

    ~Context() { pending_errors -= count; }
    bool save_errors() noexcept {
        for (unsigned i = 0; i < std::size(errors) && count < std::size(errors); ++i) {
            GLenum error = original_error();
            if (error == GL_NO_ERROR) return true;
            if (std::find(errors, errors + count, error) == errors + count) {
                errors[count++] = error;
                ++pending_errors;
            }
        }
        return false;
    }
    GLenum take_error() noexcept {
        const auto result = errors[0];
        std::move(errors + 1, errors + count, errors);
        --count;
        --pending_errors;
        return result;
    }
    void release(std::unique_ptr<Imports> objects) noexcept {
        if (!objects) return;
        if (current_context() == rc) {
            objects->clear(gl);
            return;
        }
        // FBO names are local to the old context, even for shared textures.
        std::lock_guard guard(lock);
        objects->next = std::move(deferred);
        deferred = std::move(objects);
    }
    void collect() noexcept {
        std::unique_ptr<Imports> objects;
        {
            std::lock_guard guard(lock);
            objects = std::move(deferred);
        }
        while (objects) {
            auto item = std::move(objects);
            objects = std::move(item->next);
            item->clear(gl);
        }
    }
};
struct Capture {
    HWND hwnd{};
    Chain* chain{};
    HGLRC rc{};
    std::atomic_flag busy{};
    std::shared_ptr<Context> context;
    std::unique_ptr<Imports> objects;
    std::unique_ptr<Session> session;
    Slot held;
    SurfaceDesc desc{};
    GLenum format{};
    bool msaa{}, committed{}, failed{};

    ~Capture() {
        session.reset();
        if (context) context->release(std::move(objects));
    }
    bool start() {
        const auto& gl = context->gl;
        LUID adapter{};
        if (!context->group->get_property(reshade::api::device_properties::adapter_luid, &adapter)) {
            report("OpenGL adapter LUID unavailable");
            return false;
        }
        {
            State state(gl);
            if (!gl.integer(GL_DOUBLEBUFFER)) {
                report("OpenGL double buffering required");
                return false;
            }
            GLint bits = 0, type = 0;
            gl.attachment(read_fbo, GL_BACK_LEFT, red_size, &bits);
            gl.attachment(read_fbo, GL_BACK_LEFT, attachment_type, &type);
            msaa = gl.integer(samples) > 1;
            desc.color = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
            if (bits == 16 && type == GL_FLOAT) {
                format = rgba16f;
                desc.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                desc.color = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
            } else if (bits == 10) {
                format = rgb10a2;
                desc.format = DXGI_FORMAT_R10G10B10A2_UNORM;
            } else if (bits == 8) {
                format = rgba8;
                desc.format = DXGI_FORMAT_R8G8B8A8_UNORM;
            } else {
                report("Unsupported OpenGL framebuffer format");
                return false;
            }
        }
        if (original_error() != GL_NO_ERROR) {
            report("OpenGL framebuffer query failed", E_FAIL);
            return false;
        }
        if (!objects) objects = std::make_unique<Imports>();
        session = Session::create_preferred(hwnd, adapter, desc, Sharing::Fence);
        return session != nullptr;
    }
    bool capture(const std::shared_ptr<Context>& current, HDC dc, UINT width, UINT height) {
        const bool changed = context != current;
        if (!changed && !session && desc.width == width && desc.height == height) return false;
        if (changed) {
            if (context && context->group != current->group) session.reset();
            if (context) context->release(std::move(objects));
            context = current;
        }
        desc.width = width;
        desc.height = height;
        if (!session && !eligible(hwnd, "OpenGL")) return false;
        if (!context->save_errors()) return false;
        struct Errors {
            ~Errors() { clear_errors(); }
        } errors;
        auto& gl = context->gl;
        if (!context->checked) {
            context->supported = gl.init();
            context->checked = true;
        }
        if (!context->supported) {
            session.reset();
            return false;
        }
        if (gl.read_dc) {
            const auto read = gl.read_dc();
            if (read != dc && WindowFromDC(read) != hwnd) {
                if (!session) desc = {};
                return false;
            }
        }
        if (!session) {
            committed = failed = false;
            if (!start()) return false;
        }
        if (!objects) objects = std::make_unique<Imports>();
        if (auto slot = session->begin_frame(desc)) {
            bool copied;
            {
                State state(gl);
                copied = objects->copy(gl, slot, format, width, height, msaa);
            }
            // cancel() reuses the value, so never signal before validating
            // both the blit and the framebuffer state restoration.
            if (!clear_errors() || !copied || !objects->signal(gl, slot)) {
                session->cancel();
                if (!failed) report("OpenGL frame import or copy failed", E_FAIL);
                failed = true;
                if (!committed || slot.sharing != Sharing::Fence) {
                    session.reset();
                    context->release(std::move(objects));
                    return false;
                }
            } else {
                PresentInfo info{};
                const int interval = gl.swap_interval ? gl.swap_interval() : 1;
                info.interval = static_cast<UINT>(interval < 0 ? -int64_t(interval) : interval);
                session->submit(info);
                held = slot;
                committed = true;
                failed = false;
            }
        }
        return true;
    }
    void hold() noexcept {
        if (const auto slot = std::exchange(held, {}); slot.hold) objects->hold(context->gl, slot);
    }
};

// Keep process-lifetime detours usable without running GL or joining engine
// threads from a static destructor on process exit.
struct Registry {
    std::mutex lock;
    std::map<HGLRC, std::shared_ptr<Context>> contexts;
    std::map<HWND, std::shared_ptr<Capture>> windows;
};
auto& registry = *new Registry;
GLenum APIENTRY get_error() noexcept {
    if (pending_errors.load()) {
        const auto rc = current_context();
        std::lock_guard guard(registry.lock);
        auto it = registry.contexts.find(rc);
        if (it != registry.contexts.end() && it->second->count) return it->second->take_error();
    }
    return original_error();
}
void cleanup(Chain* chain = nullptr, HGLRC deleted = nullptr) noexcept {
    const auto rc = current_context();
    std::shared_ptr<Context> current;
    for (;;) {
        std::shared_ptr<Capture> retired;
        {
            std::lock_guard guard(registry.lock);
            auto& windows = registry.windows;
            const auto it = std::find_if(windows.begin(), windows.end(), [&](const auto& item) {
                const auto& capture = *item.second;
                return !IsWindow(item.first) || (chain && capture.chain == chain) ||
                       (deleted && capture.rc == deleted);
            });
            if (it == windows.end()) {
                if (auto ctx = registry.contexts.find(rc); ctx != registry.contexts.end())
                    current = ctx->second;
                break;
            }
            retired = std::move(it->second);
            windows.erase(it);
        }
    }
    if (current) current->collect();
}

struct Ticket {
    Chain* chain{};
    HGLRC rc{};
    HWND hwnd{};
};
thread_local Ticket armed;
template <class Forward> BOOL present(HDC dc, Ticket ticket, Forward forward) noexcept try {
    if (!ticket.chain) return forward();
    const HGLRC rc = current_context();
    if (!rc || ticket.rc != rc || !settings()) return forward();
    const auto hwnd = WindowFromDC(dc);
    if (!hwnd || hwnd != ticket.hwnd || WindowFromDC(current_dc()) != hwnd) return forward();
    RECT area{};
    if (!GetClientRect(hwnd, &area) || IsRectEmpty(&area)) return forward();
    auto group = ticket.chain->get_device();
    std::shared_ptr<Capture> capture;
    std::shared_ptr<Context> context;
    {
        std::lock_guard guard(registry.lock);
        if (auto it = registry.contexts.find(rc); it != registry.contexts.end()) {
            context = it->second;
        } else {
            context = std::make_shared<Context>();
            context->rc = rc;
            context->group = group;
            registry.contexts.emplace(rc, context);
        }
        if (auto it = registry.windows.find(hwnd); it != registry.windows.end()) {
            capture = it->second;
        } else {
            capture = std::make_shared<Capture>();
            registry.windows.emplace(hwnd, capture);
        }
        if (capture->busy.test_and_set())
            capture.reset();
        else {
            capture->hwnd = hwnd;
            capture->chain = ticket.chain;
            capture->rc = rc;
        }
    }
    if (!capture) return forward();
    struct Release {
        Capture& capture;
        ~Release() { capture.busy.clear(); }
    } release{*capture};
    if (!capture->capture(context, dc, area.right, area.bottom)) return forward();
    auto& session = *capture->session;
    const BOOL result = session.overlay() ? forward() : TRUE;
    capture->hold();
    session.throttle();
    return result;
} catch (...) {
    report("OpenGL capture initialization failed", E_FAIL);
    return forward();
}
BOOL WINAPI swap_buffers(HDC dc) noexcept {
    // Consume once even on failure, since ReShade omits finish_present when
    // the real SwapBuffers fails.
    const auto ticket = std::exchange(armed, {});
    cleanup();
    return present(dc, ticket, [&] { return original_swap(dc); });
}
BOOL WINAPI delete_context(HGLRC rc) noexcept {
    if (armed.rc == rc) armed = {};
    cleanup(nullptr, rc);
    const auto result = original_delete(rc);
    if (result) {
        std::lock_guard guard(registry.lock);
        registry.contexts.erase(rc);
    }
    return result;
}
bool install() noexcept {
    module = HookManager::system(L"opengl32.dll");
    if (!module || !load(get_proc, "wglGetProcAddress") || !load(current_context, "wglGetCurrentContext") ||
        !load(current_dc, "wglGetCurrentDC"))
        return false;
    return HookManager::queue(GetProcAddress(module, "glGetError"), get_error,
                              reinterpret_cast<void**>(&original_error)) &&
           HookManager::queue(GetProcAddress(module, "wglDeleteContext"), delete_context,
                              reinterpret_cast<void**>(&original_delete)) &&
           HookManager::queue(GetProcAddress(module, "wglSwapBuffers"), swap_buffers,
                              reinterpret_cast<void**>(&original_swap)) &&
           HookManager::apply();
}
void on_present(reshade::api::command_queue*, Chain* chain, const reshade::api::rect*,
                const reshade::api::rect*, uint32_t, const reshade::api::rect*) noexcept {
    if (chain->get_device()->get_api() != Api::opengl) return;
    static const bool installed = [] {
        if (install()) return true;
        report("OpenGL hook installation failed", E_FAIL);
        return false;
    }();
    if (installed) armed = {chain, current_context(), static_cast<HWND>(chain->get_hwnd())};
}
void finish_present(reshade::api::command_queue*, Chain* chain) noexcept {
    if (armed.chain == chain) armed = {};
}
void destroy_chain(Chain* chain, bool resize) noexcept {
    if (chain->get_device()->get_api() != Api::opengl || !current_context) return;
    if (armed.chain == chain) armed = {};
    cleanup(resize ? nullptr : chain);
}
void destroy_queue(reshade::api::command_queue* queue) noexcept {
    // ReShade still has the dying context current here, unlike at the
    // subsequent system wglDeleteContext call.
    if (queue->get_device()->get_api() == Api::opengl && current_context) cleanup();
}
} // namespace
static BackendInit backend([] {
    using Event = reshade::addon_event;
    reshade::register_event<Event::present>(on_present);
    reshade::register_event<Event::finish_present>(finish_present);
    reshade::register_event<Event::destroy_swapchain>(destroy_chain);
    reshade::register_event<Event::destroy_command_queue>(destroy_queue);
});
} // namespace lsfg
