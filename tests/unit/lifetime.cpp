#include "../support.hpp"
#include <dxgi1_4.h>

namespace {
using namespace test;
struct Usage {
    DWORD handles = 0, gdi = 0, user = 0;
    UINT64 local_bytes = 0;
    explicit Usage(const Device& gpu) {
        auto process = GetCurrentProcess();
        expect(GetProcessHandleCount(process, &handles) != FALSE, "Cannot query handles");
        gdi = GetGuiResources(process, GR_GDIOBJECTS);
        user = GetGuiResources(process, GR_USEROBJECTS);
        ComPtr<IDXGIDevice> device;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIAdapter3> memory;
        check(gpu.device.As(&device));
        check(device->GetAdapter(&adapter));
        check(adapter.As(&memory));
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        check(memory->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info));
        local_bytes = info.CurrentUsage;
        std::cout << std::format("handles {} GDI {} USER {} local GPU bytes {}\n", handles, gdi, user, local_bytes);
    }
};

void exercise(Device& gpu, const ShaderPack& pack, Algorithm algorithm) {
    constexpr unsigned w = 320, h = 200;
    GeneratorDesc desc{w, h, DXGI_FORMAT_R10G10B10A2_UNORM, InputEncoding::Sdr, algorithm, 0.5f};
    Surface input(gpu, w, h, desc.color_format), staging(gpu, w, h, desc.color_format, 0),
        output(gpu, w, h, desc.color_format, D3D11_BIND_UNORDERED_ACCESS);
    std::vector<unsigned> pixels(w * h);
    std::unique_ptr<FrameGenerator> generator;
    require(FrameGenerator::create(gpu.context.Get(), pack, desc, generator));
    for (unsigned c : {0xc00003ffu, 0xfff00000u}) {
        std::fill(pixels.begin(), pixels.end(), c);
        gpu.context->UpdateSubresource(input.texture.Get(), 0, nullptr, pixels.data(), w * 4, 0);
        require(generator->push_frame(input.srv.Get()));
    }
    require(generator->generate(0.5f, output.uav.Get()));
    expect(generator->generate(1, output.uav.Get()).hr == E_INVALIDARG, "Accepted an endpoint");
    generator->reset();
    require(generator->push_frame(input.srv.Get()));
    expect(!generator->ready() && generator->generate(0.5f, output.uav.Get()).hr == E_PENDING,
           "History survived reset");
    require(generator->push_frame(input.srv.Get()));
    require(generator->generate(0.5f, output.uav.Get()));
    staging.read(gpu, output, pixels.data(), w * 4, h);
}

void cycle(Device& gpu, const ShaderPack& pack, unsigned i) {
    exercise(gpu, pack, static_cast<Algorithm>(i % 3));
    gpu.context->ClearState();
    gpu.context->Flush();
    gpu.audit();
}
} // namespace
int wmain(int argc, wchar_t** argv) try {
    if (!std::filesystem::is_regular_file(library)) return 77;
    ShaderPack pack;
    require(pack.load(library));
    Device gpu(argc == 2 && std::wstring_view(argv[1]) == L"--debug-layer");
    // Compare equal batches after the driver has populated its lazy caches.
    for (unsigned i = 0; i < 100; ++i)
        cycle(gpu, pack, i);
    std::cout << "After warmup: ";
    Usage baseline(gpu);
    for (unsigned i = 0; i < 100; ++i)
        cycle(gpu, pack, i);
    std::cout << "After 100 cycles: ";
    Usage final(gpu);
    // Under load the driver starts a few more threads. A leak shows up in every third cycle at least.
    expect(final.gdi <= baseline.gdi && final.user <= baseline.user && final.handles < baseline.handles + 16,
           "Handle count increased");
    expect(final.local_bytes <= baseline.local_bytes, "Local GPU memory usage increased");
    std::cout << "100 cycles passed\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << "\n";
    return 1;
}
