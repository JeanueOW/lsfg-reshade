#pragma once
#include "session.hpp"
#include "clock.hpp"
#include "pacer.hpp"
#include "ring.hpp"
#include <core/color.hpp>
#include <core/timer.hpp>
#include <addon/config.hpp>
#include <d3d11_4.h>
#include <dcomp.h>
namespace lsfg {
inline void check(HRESULT hr, const char* reason) {
    if (FAILED(hr)) throw Status{hr, reason};
}
inline void check(Status result) {
    if (!result) throw result;
}
// Only a removed device is fatal. A slow GPU just takes longer.
inline bool reached(ID3D11Fence* fence, uint64_t value) {
    const auto done = fence->GetCompletedValue();
    if (done == UINT64_MAX) throw Status{DXGI_ERROR_DEVICE_REMOVED, "Graphics device removed"};
    return done >= value;
}
struct Engine;
struct Image {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11UnorderedAccessView> uav;
    void create(ID3D11Device* device, SurfaceDesc desc, UINT bind, UINT flags = 0);
    void open(ID3D11Device* device, HANDLE legacy);
    HANDLE share() const; // for textures created with MISC_SHARED
};
// The engine runs on two devices. Work queued on one device always waits for
// what is queued before it, but the GPU lets the small copy of the display
// device overtake the optical flow of the compute device.
struct Gpu {
    ComPtr<ID3D11Device5> device;
    ComPtr<ID3D11DeviceContext4> context;
    ComPtr<ID3D11Fence> fence, peer; // our own progress, and that of the other device
    uint64_t serial{};
    void create(ID3D11Device* raw);
    void connect(const Gpu& other);
    uint64_t submit(HANDLE finished); // signals the event once the GPU gets there
    bool idle() const { return reached(fence.Get(), serial); }
};
struct Frame : Reservation {
    uint64_t generation{};
    SurfaceDesc desc{};
    Image input, shown; // the same texture on the compute and the display device
    Handle handle;
    HANDLE legacy{};
    Image locked; // keyed mutex only: written by the producer, then copied to input
    ComPtr<IDXGIKeyedMutex> mutex;
    uint64_t copied{};
    Session::Poll poll;
    PresentInfo info{};
    double arrival{};
    std::atomic<unsigned> users{};
    uint64_t computed{}, displayed{}; // last reads on each device
    // With hold, the game's GPU waits behind its copy until the gate opens.
    // Every frame has its own, because either device may open it.
    ComPtr<ID3D11Fence> gate, display_gate;
    Handle gate_handle;
    bool hold{};
    void allocate(const Engine& engine, SurfaceDesc surface);
};
struct Generated {
    SurfaceDesc desc{};
    Image target, shown;
    std::atomic<bool> busy{};
    uint64_t displayed{};
    void allocate(const Engine& engine, SurfaceDesc surface);
};
struct Item { // one Present
    Frame* frame{};      // the real image, or the newer neighbour of a generated one
    Generated* output{}; // null for a real image
    uint64_t ready{};    // compute progress that completes the output
    double phase = 1, display = 0;
    bool direct{};    // no pacing
    double arrival{}; // on the first image after an arrival, to measure the delay
    Frame* opens{};   // the gate to open once the back buffer is filled
};
struct Engine {
    // Shared with the producer.
    HWND hwnd{};
    Sharing sharing{};
    std::array<Frame, 4> frames;
    ComPtr<ID3D11Fence> incoming;
    Handle fence;
    Event wake, consumed, stop{true}, done{true};
    std::atomic<bool> failed{}, evicted{}, passthrough{}, generating{};
    std::atomic<unsigned> pending{};
    std::atomic<uint64_t> completed{};
    std::array<std::atomic<double>, 8> landed{}; // when the last copies were done, by frame number
    std::atomic<double> busy{};                  // GPU time that the engine needs after each copy
    std::atomic<HRESULT> status{S_OK};
    std::atomic<double> refresh{60};
    void create(HWND window, LUID adapter, SurfaceDesc desc, Sharing mode, bool overlay);
    ~Engine();
    void run() noexcept;
    bool halt() noexcept; // true once the window is free for another swap chain
    void recycle() noexcept;
    bool unread(const Frame& frame) const noexcept;

    // Shared by both engine threads.
    Gpu compute, display;
    Queue<Item, 128> items;
    std::array<Generated, 4> outputs;
    Event progress, copied, queued, released, landing;
    std::atomic<double> delay{}; // from the arrival of a frame until its first output is ready to show
    std::atomic<unsigned> presented{};
    std::atomic<bool> hdr_monitor{};
    struct Record {
        uint64_t id;
        const char* type;
        double phase, arrival, planned;
        LONGLONG stamp;
        GpuTimes gpu;
    };
    std::vector<Record> records;
    std::atomic<size_t> record_count{};
    template <class Loop> void host(Loop loop) noexcept;
    bool stopped() const noexcept { return stop.wait(0); }
    void drop(Frame& frame) noexcept;
    size_t record(const Record& row) noexcept;
    void flush_trace() noexcept;
    void audit() noexcept;

    // Compute thread, engine.cpp.
    struct Build {
        GeneratorDesc desc{};
        std::shared_ptr<const ShaderPack> pack;
        std::unique_ptr<FrameGenerator> generator;
        Status result;
        bool activated{};
        std::atomic<bool> ready{};
    };
    std::shared_ptr<const Settings> cfg;
    std::shared_ptr<Build> building, active, rejected;
    Frame *next{}, *previous{};
    Pacer pacer;
    GpuTimer gpu_timer;
    Cost gpu_cost;
    size_t timed{};
    bool timing{};
    ColorPass decode;
    Image decoded, swapped;
    double multiplier{}, rate{}, last_arrival{}, measured{};
    unsigned inputs{};
    Timer poll_timer;
    HMONITOR monitor{};
    ComPtr<IDXGIFactory4> factory;
    void generate_loop();
    void collect();
    HRESULT arrived(Frame& frame);
    bool await(Frame& frame);
    void stamp(Frame& frame);
    void rest();
    void process(Frame& frame);
    bool prepare(const Frame& frame);
    void push(const Frame& frame);
    Generated* output(SurfaceDesc desc);
    void enqueue(const Item& item);
    void open_gate(Frame& frame);
    void measure(const Frame& frame);
    void inspect_monitor();

    // Display thread, output.cpp.
    ComPtr<IDXGISwapChain4> chain;
    ComPtr<IDCompositionDesktopDevice> composition;
    ComPtr<IDCompositionTarget> layer;
    ComPtr<IDCompositionVisual2> visual;
    bool visible{};
    float scale_x = 1, scale_y = 1;
    void set_visible(bool show);
    void release_output() noexcept;
    Handle latency;
    Timer timer;
    ColorPass color;
    SurfaceDesc shown{};
    PresentInfo applied{};
    UINT flags{}, buffers{};
    bool tearing{};
    Cost cost;
    struct {
        uint64_t value{};
        double arrival{};
        bool waited{}; // for the Present of older images
    } sample;
    double freed{}; // when the last Present returned
    void measure_delay();
    LUID adapter{};
    void present_loop(std::shared_ptr<const Settings> config);
    void show(const Item& item, const Config& config);
    void finish(const Item& item, uint64_t read) noexcept;
    void configure(const Frame& frame, const Config& config);
    void draw(const Image& image, DXGI_FORMAT format, ColorOp op);
};
} // namespace lsfg
