#include "../support.hpp"
#include <core/color.hpp>
#include <core/layout.hpp>
#include "mismatch.h"
#include <random>
#include <fstream>

namespace {
using namespace test;
namespace fs = std::filesystem;
void sizes() {
    expect(Layout4({4, 8}, 1).levels == 0 && Layout4({5, 8}, 1).levels == 1, "LSFG4 minimum");
    expect(Layout4({512, 512}, 1).levels == 7 && Layout4({513, 513}, 1).levels == 8, "LSFG4 ceil boundary");
    expect(Layout4({8192, 8192}, 1).levels == 10, "LSFG4 level cap");
    Layout4 four({1366, 768}, 0.6f);
    expect(four.flow == Size{819, 460} && four.f(2) == Size{205, 115}, "LSFG4 fractional scale");
    Layout3 three({1366, 768}, 0.6f);
    expect(three.levels == 6 && three.h(1) == Size{205, 115} && three.q(1) == Size{103, 58}, "LSFG3 pyramid");
    expect(Layout3({1024, 512}, 1).levels == 6 && Layout3({1024, 513}, 1).levels == 7, "LSFG3 level threshold");
    Layout3 reduced({320, 200}, 0.25f);
    expect(reduced.scale == 0.64f && reduced.flow == Size{204, 128} && reduced.ui(5) == Size{1, 1},
           "LSFG3 minimum scale");
    expect(Layout3({125, 125}, 1).scale == 1 && Layout3({124, 124}, 1).scale > 1, "LSFG3 quarter boundary");
}
void invalid_pack(const fs::path& exe) {
    struct Temp {
        fs::path file;
        ~Temp() {
            std::error_code ec;
            fs::remove(file, ec);
        }
    } temp{exe.parent_path() / std::format("fixture_{}.bin", GetCurrentProcessId())};
    ShaderPack pack;
    auto verify = [&](const fs::path& file, std::string_view message, unsigned id = 0) {
        auto status = pack.load(file);
        std::cout << status.reason << " (" << status.shader_id << ")\n";
        expect(!status && status.reason == message && status.shader_id == id, "Wrong ShaderPack diagnostic");
    };
    verify(temp.file, "Lossless.dll not found. Install Lossless Scaling via Steam or copy the DLL next to the add-on, then restart");
    std::ofstream(temp.file) << "invalid PE";
    verify(temp.file, "Lossless.dll is not a valid DLL file");
    verify(exe, "Lossless.dll lacks LSFG shaders", 254);
    fs::copy_file(exe, temp.file, fs::copy_options::overwrite_existing);
    HANDLE update = BeginUpdateResourceW(temp.file.c_str(), TRUE);
    expect(update != nullptr, "BeginUpdateResource failed");
    for (unsigned id = 254; id <= 432; ++id) {
        if (id > 302 && id < 401) continue;
        if (!UpdateResourceW(update, RT_RCDATA, MAKEINTRESOURCEW(id), 0, const_cast<BYTE*>(mismatch),
                             sizeof(mismatch))) {
            EndUpdateResourceW(update, TRUE);
            throw std::runtime_error("UpdateResource failed");
        }
    }
    expect(EndUpdateResourceW(update, FALSE) != FALSE, "Cannot save fixture");
    verify(temp.file, "Unknown shaders in Lossless.dll. This add-on may need an update", 254);
}
unsigned color(bool debug, DXGI_FORMAT intermediate) {
    Device gpu(debug);
    ColorPass pass;
    require(pass.initialize(gpu.context.Get()));
    constexpr unsigned w = 1024, h = 258;
    constexpr DXGI_FORMAT pq = DXGI_FORMAT_R10G10B10A2_UNORM;
    constexpr unsigned drawn = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    Surface input(gpu, w, h, pq), linear(gpu, w, h, intermediate, drawn), output(gpu, w, h, pq, drawn),
        staging(gpu, w, h, pq, 0);
    std::vector<unsigned> expected(w * h), actual(w * h);
    std::mt19937 rng(993090);
    for (unsigned i = 0; i < w; ++i) {
        expected[i] = (i * 0x100401u) | 0xc0000000u;
        expected[i + w] = 0xc00003ffu | (i << 10);
    }
    for (unsigned i = w * 2; i < w * h; ++i)
        expected[i] = rng();
    gpu.context->UpdateSubresource(input.texture.Get(), 0, nullptr, expected.data(), w * 4, 0);
    require(pass.draw(input.srv.Get(), output.rtv.Get(), w, h));
    staging.read(gpu, output, actual.data(), w * 4, h);
    expect(actual == expected, "Point copy mismatch");
    require(pass.draw(input.srv.Get(), output.rtv.Get(), w, h, ColorOp::SwapRB));
    staging.read(gpu, output, actual.data(), w * 4, h);
    for (unsigned i = 0; i < w * h; ++i) {
        auto pixel = expected[i];
        expect(actual[i] == ((pixel & 0xc00ffc00u) | ((pixel & 1023) << 20) | ((pixel >> 20) & 1023)),
               "R/B swap mismatch");
    }
    require(pass.draw(input.srv.Get(), linear.rtv.Get(), w, h, ColorOp::PqToScRgb));
    if (intermediate == DXGI_FORMAT_R16G16B16A16_FLOAT) {
        Surface probe(gpu, w, h, intermediate, 0);
        std::vector<uint64_t> pixels(w * h);
        probe.read(gpu, linear, pixels.data(), w * 8, h);
        std::cout << std::format("FP16 (1023,0,0)={:016x}, (1023,64,0)={:016x}\n", pixels[w], pixels[w + 64]);
        expect(pixels[0] == 0x3c00000000000000ULL && pixels[w - 1] == 0x3c0057d057d057d0ULL,
               "Expected scRGB black and 125.0 full white");
    }
    require(pass.draw(linear.srv.Get(), output.rtv.Get(), w, h, ColorOp::ScRgbToPq));
    staging.read(gpu, output, actual.data(), w * 4, h);
    gpu.audit();
    int gray = 0, bright = 0, dark = 0, ramp = 0;
    unsigned failed = 0;
    for (unsigned i = 0; i < w * h; ++i) {
        expect((expected[i] >> 30) == (actual[i] >> 30), "Alpha mismatch");
        for (unsigned shift : {0, 10, 20}) {
            int code = (expected[i] >> shift) & 1023;
            int diff = std::abs(code - static_cast<int>((actual[i] >> shift) & 1023));
            auto& peak = i < w ? gray : i < 2 * w ? ramp : code < 64 ? dark : bright;
            peak = std::max(peak, diff);
            if (diff != 0 && ++failed <= 3)
                std::cout << std::format("input {:08x} output {:08x}\n", expected[i], actual[i]);
        }
    }
    std::cout << (intermediate == DXGI_FORMAT_R16G16B16A16_FLOAT ? "FP16" : "FP32 control") << " PQ gray max "
              << gray << ", ramp max " << ramp << ", random >=64 max " << bright << ", <64 max " << dark
              << ", failed channels " << failed << "\n";
    expect(!gray, "PQ grayscale round-trip precision");
    return failed;
}
} // namespace
int wmain(int argc, wchar_t** argv) try {
    bool debug = false, logic = true, pq = true;
    for (int i = 1; i < argc; ++i) {
        std::wstring_view key = argv[i];
        if (key == L"--debug-layer")
            debug = true;
        else if (key == L"--pq")
            logic = false;
        else if (key == L"--logic")
            pq = false;
        else
            throw std::runtime_error("Unknown argument");
    }
    if (!logic && !pq) throw std::runtime_error("Conflicting test selections");
    if (logic) {
        sizes();
        invalid_pack(std::filesystem::absolute(argv[0]));
    }
    if (pq) {
        expect(!color(debug, DXGI_FORMAT_R32G32B32A32_FLOAT), "FP32 PQ round-trip precision");
        expect(!color(debug, DXGI_FORMAT_R16G16B16A16_FLOAT), "PQ round-trip precision");
    }
    std::cout << "Core tests passed\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << "\n";
    return 1;
}
