#include "backend.hpp"
#include <gl/GL.h>

namespace lsfg {
namespace {
struct Context {
    HWND window;
    HDC dc;
    HGLRC rc = nullptr;
    ~Context() {
        if (rc) {
            wglMakeCurrent(nullptr, nullptr);
            wglDeleteContext(rc);
        }
        if (dc)
            ReleaseDC(window, dc);
    }
};
template <class F> F load_function(const char* name) {
    auto f = std::bit_cast<F>(wglGetProcAddress(name));
    require(f != nullptr, name);
    return f;
}
class OpenGl final : public Backend {
    Context context_;
    const Options& o_;
    int h_;
    GLuint load_ = 0;
    void(APIENTRY* use_)(GLuint) = nullptr;
    void(APIENTRY* uniform_)(GLint, GLint) = nullptr;
    // The vertices still come from the fixed-function pipeline.
    void create_load() {
        const char* source = R"(#version 130
            uniform int loops;
            void main() {
                vec4 v = gl_FragCoord.xyxy * 0.001;
                for (int i = 0; i < loops; ++i) v = sin(v * 1.37 + v.yzwx) + 0.1;
                gl_FragColor = v;
            }
        )";
        constexpr GLenum fragment_shader = 0x8B30, link_status = 0x8B82;
        using Create = GLuint(APIENTRY*)(GLenum, GLsizei, const char* const*);
        using Get = void(APIENTRY*)(GLuint, GLenum, GLint*);
        use_ = load_function<decltype(use_)>("glUseProgram");
        uniform_ = load_function<decltype(uniform_)>("glUniform1i");
        load_ = load_function<Create>("glCreateShaderProgramv")(fragment_shader, 1, &source);
        GLint linked = 0;
        load_function<Get>("glGetProgramiv")(load_, link_status, &linked);
        require(linked != 0, "GPU load shader failed");
    }
    void burn(Burst burst) {
        use_(load_);
        uniform_(0, static_cast<GLint>(burst.loops)); // the only uniform
        for (int i = 0; i < burst.draws; ++i)
            glRectf(-1, -1, 1, 1);
        use_(0);
    }

  public:
    OpenGl(HWND window, const Options& o) : context_{window, GetDC(window)}, o_(o), h_(o.h) {
        require(o.format == L"rgba8" && !o.waitable && o.swap == L"discard" && o.buffers == 2,
                "OpenGL expects double-buffered RGBA8");
        auto dc = context_.dc;
        require(dc != nullptr, "GetDC failed");
        if (!GetPixelFormat(dc)) {
            PIXELFORMATDESCRIPTOR pfd{};
            pfd.nSize = sizeof(pfd);
            pfd.nVersion = 1;
            pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
            pfd.iPixelType = PFD_TYPE_RGBA;
            pfd.cColorBits = 32;
            pfd.cAlphaBits = 8;
            int index = ChoosePixelFormat(dc, &pfd);
            require(index && SetPixelFormat(dc, index, &pfd), "SetPixelFormat failed");
        }
        context_.rc = wglCreateContext(dc);
        require(context_.rc && wglMakeCurrent(dc, context_.rc), "WGL context creation failed");
        using Interval = BOOL(WINAPI*)(int);
        auto set_interval = std::bit_cast<Interval>(wglGetProcAddress("wglSwapIntervalEXT"));
        require(set_interval && set_interval(o.vsync), "WGL swap interval unavailable");
        resize(o.w, o.h);
    }
    void resize(int w, int h) override {
        h_ = h;
        glViewport(0, 0, w, h);
    }
    void draw(const Scene& rects) override {
        const double ms = std::exchange(stall_, 0);
        if (ms && !rate_) {
            create_load();
            rate_ = calibrate([this](Burst burst) {
                burn(burst);
                glFinish();
            });
        }
        if (ms)
            burn({ms, rate_});
        glEnable(GL_SCISSOR_TEST);
        for (int p = passes(o_.load, rects[0].w, rects[0].h); p > 0; --p)
            for (auto r : rects) {
                float c[4];
                unpack(r.rgb, c);
                glScissor(r.x, h_ - r.y - r.h, r.w, r.h);
                glClearColor(c[0], c[1], c[2], 1.f);
                glClear(GL_COLOR_BUFFER_BIT);
            }
        glDisable(GL_SCISSOR_TEST);
        require(glGetError() == GL_NO_ERROR, "OpenGL draw failed");
    }
    bool present() override {
        require(SwapBuffers(context_.dc) != FALSE, "SwapBuffers failed");
        return true;
    }
};
} // namespace
std::unique_ptr<Backend> make_opengl(HWND window, const Options& o) {
    return std::make_unique<OpenGl>(window, o);
}
} // namespace lsfg
