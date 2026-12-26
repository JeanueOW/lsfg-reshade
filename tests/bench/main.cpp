#include "../support.hpp"
#include <core/layout.hpp>
#include <core/timer.hpp>
#include <chrono>
#include <thread>
#include <random>

namespace {
using namespace test;
struct Samples {
    std::vector<double> prep, flow, generate, total;
    void add(GpuTimes t) {
        prep.push_back(t.prep_ms);
        flow.push_back(t.flow_ms);
        generate.push_back(t.generate_ms);
        total.push_back(t.prep_ms + t.flow_ms + t.generate_ms);
    }
    static std::string summary(std::vector<double>& data) {
        std::sort(data.begin(), data.end());
        return std::format("{:.3f}/{:.3f}", data.front(), data[data.size() / 2]);
    }
    void print() {
        std::cout << summary(prep) << " " << summary(flow) << " " << summary(generate) << " " << summary(total)
                  << "\n";
    }
};
void benchmark(const Device& gpu, const ShaderPack& pack, Size size) {
    constexpr DXGI_FORMAT fmt = DXGI_FORMAT_R8G8B8A8_UNORM;
    Surface inputs[] = {Surface(gpu, size.w, size.h, fmt), Surface(gpu, size.w, size.h, fmt)};
    Surface output(gpu, size.w, size.h, fmt, D3D11_BIND_UNORDERED_ACCESS);
    std::mt19937 rng(42);
    std::vector<unsigned> pixels(size.w * size.h);
    for (auto& pixel : pixels)
        pixel = rng() | 0xff000000u;
    for (auto& input : inputs) {
        gpu.context->UpdateSubresource(input.texture.Get(), 0, nullptr, pixels.data(), size.w * 4, 0);
        std::rotate(pixels.begin(), pixels.begin() + 8, pixels.end());
    }
    constexpr unsigned warmup = 5, samples = 21;
    std::array<GpuTimer, samples> timers;
    for (auto& timer : timers)
        require(timer.initialize(gpu.context.Get()));
    for (auto algorithm : {Algorithm::Lsfg4, Algorithm::Lsfg3Balanced, Algorithm::Lsfg3Performance}) {
        GeneratorDesc desc{size.w, size.h, fmt, InputEncoding::Sdr, algorithm};
        std::unique_ptr<FrameGenerator> generator;
        require(FrameGenerator::create(gpu.context.Get(), pack, desc, generator));
        for (unsigned i = 0; i < warmup; ++i) {
            require(generator->push_frame(inputs[i % 2].srv.Get()));
            if (i) require(generator->generate(0.5f, output.uav.Get()));
        }
        for (unsigned i = 0; i < samples; ++i) {
            auto& timer = timers[i];
            timer.begin();
            require(generator->push_frame(inputs[(warmup + i) % 2].srv.Get(), &timer));
            require(generator->generate(0.5f, output.uav.Get(), &timer));
            timer.end();
        }
        gpu.context->Flush();
        Samples results;
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        for (auto& timer : timers) {
            GpuTimes times{};
            Status status;
            while ((status = timer.poll(times)).hr == S_FALSE) {
                expect(std::chrono::steady_clock::now() < deadline, "GPU query timed out");
                std::this_thread::yield();
            }
            if (status.hr == DXGI_ERROR_FRAME_STATISTICS_DISJOINT) continue;
            require(status);
            results.add(times);
        }
        expect(results.total.size() >= samples / 2, "Too many disjoint samples");
        const char* name = algorithm == Algorithm::Lsfg4           ? "4"
                           : algorithm == Algorithm::Lsfg3Balanced ? "3.1B"
                                                                   : "3.1P";
        std::cout << std::format("{}x{} {} {} ", size.w, size.h, name, results.total.size());
        results.print();
    }
}
} // namespace
int wmain(int argc, wchar_t** argv) try {
    std::filesystem::path path = library;
    if (argc == 3 && std::wstring_view(argv[1]) == L"--dll")
        path = argv[2];
    else if (argc != 1)
        throw std::runtime_error("Usage: lsfg_bench [--dll path]");
    ShaderPack pack;
    require(pack.load(path));
    Device gpu;
    std::cout << "RGBA8 flow=1 UI=on t=0.5. GPU ms min/median. 3.1 prep includes UI, flow per output.\n"
              << "size algorithm samples prep flow generate total\n";
    for (Size size : {Size{1920, 1080}, Size{2560, 1440}, Size{2560, 1600}, Size{3840, 2160}})
        benchmark(gpu, pack, size);
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << "\n";
    return 1;
}
