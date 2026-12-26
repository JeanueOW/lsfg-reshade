#pragma once
#include "common.hpp"
#include <memory>

namespace lsfg {
struct Options {
    std::wstring api = L"d3d11", format, swap, script, log, ready;
    int cycles = 0, top = 0, gutter = 0, w = 960, h = 540, vsync = 0, buffers = 2, load = 0;
    bool waitable = false, debug = false, present1 = false, msaa = false, borderless = false;
    double fps = 60, seconds = 10, warmup = 0, cpu_ms = 0, gpu_ms = 0;
};

class Backend {
  protected:
    double stall_ = 0, rate_ = 0; // GPU time for the next draw, shader loops per millisecond

  public:
    virtual ~Backend() = default;
    virtual void resize(int w, int h) = 0;
    virtual bool fullscreen(bool) { return false; }
    virtual void draw(const Scene& rects) = 0;
    virtual bool present() = 0;
    virtual void finish() {}
    // Keeps the GPU busy during the next draw, like the rendering of a real game.
    void stall(double ms) { stall_ += ms; }
};

// Bound overdraw by both command count and pixel count, including fullscreen.
inline int passes(int load, int w, int h) {
    return 1 + static_cast<int>((int64_t(load) * std::min<int64_t>(96, 64000000LL / (w * h)) + 99) / 100);
}
// One draw takes 5 ms at most, so that other work can run in between.
struct Burst {
    int draws;
    unsigned loops;
    Burst(double ms, double rate)
        : draws(std::max(4, static_cast<int>(ms / 5))),
          loops(static_cast<unsigned>(std::max(1., ms * rate / draws))) {}
};
// Shader loops per millisecond. 0 until it is measured, or given to get the same load in every run.
inline double loop_rate = 0;
// Run draws a burst of 10 ms with the given rate and waits for the GPU.
template <class Run> double calibrate(Run run) {
    if (loop_rate) return loop_rate;
    double rate = 10;
    for (int i = 0; i < 12; ++i) {
        const auto start = qpc();
        run(Burst(10, rate));
        rate *= std::clamp(0.01 * frequency / (qpc() - start), 0.1, 10.);
    }
    return loop_rate = rate;
}
inline void unpack(unsigned rgb, float (&c)[4]) {
    c[0] = (rgb >> 16) & 1 ? 1.f : 0.f;
    c[1] = (rgb >> 8) & 1 ? 1.f : 0.f;
    c[2] = rgb & 1 ? 1.f : 0.f;
    c[3] = 1.f;
}
std::unique_ptr<Backend> make_d3d9(HWND window, const Options& options);
std::unique_ptr<Backend> make_opengl(HWND window, const Options& options);
std::unique_ptr<Backend> make_vulkan(HWND window, const Options& options);
std::unique_ptr<Backend> make_dxgi(HWND window, const Options& options);
} // namespace lsfg
