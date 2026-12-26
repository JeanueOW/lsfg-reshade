// Feeds the engine like a game does, but on a hidden window, and reads every
// image back from the output swap chain right before it is presented.
#include "../support.hpp"
#include <core/color.hpp>
#include <present/session.hpp>
#include <addon/config.hpp>
#include <hook/common.hpp>
#include <d3d11_4.h>
#include <bit>
#include <climits>
#include <cmath>
#include <mutex>
#include <random>
#include <span>

namespace {
using namespace test;
using Pixels = std::vector<unsigned char>;
constexpr UINT width = 512, height = 288;
constexpr auto pq = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
constexpr auto srgb = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
constexpr auto scrgb = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
constexpr auto rgba8 = DXGI_FORMAT_R8G8B8A8_UNORM, bgra8 = DXGI_FORMAT_B8G8R8A8_UNORM,
               rgb10 = DXGI_FORMAT_R10G10B10A2_UNORM, half = DXGI_FORMAT_R16G16B16A16_FLOAT;
constexpr UINT row_size(DXGI_FORMAT format) {
    return width * (format == half ? 8 : 4);
}
template <class T> std::span<T> view(Pixels& pixels) {
    return {reinterpret_cast<T*>(pixels.data()), pixels.size() / sizeof(T)};
}

struct Image {
    DXGI_FORMAT format{};
    DXGI_COLOR_SPACE_TYPE color{};
    Pixels metadata, pixels;
};
std::mutex lock;
std::vector<Image> images;
std::atomic<unsigned> failures;
std::atomic<std::shared_ptr<const Settings>> current;

// Replaces three methods of the output swap chain.
namespace tap {
Image state;
void* table[128]; // more than the interface has, since DXGI adds methods of its own
HRESULT(STDMETHODCALLTYPE* present)(IDXGISwapChain4*, UINT, UINT);
HRESULT(STDMETHODCALLTYPE* set_color)(IDXGISwapChain4*, DXGI_COLOR_SPACE_TYPE);
HRESULT(STDMETHODCALLTYPE* set_metadata)(IDXGISwapChain4*, DXGI_HDR_METADATA_TYPE, UINT, void*);

HRESULT STDMETHODCALLTYPE on_present(IDXGISwapChain4* chain, UINT interval, UINT flags) {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11Texture2D> buffer, staging;
    check(chain->GetDevice(IID_PPV_ARGS(&device)));
    device->GetImmediateContext(&context);
    check(chain->GetBuffer(0, IID_PPV_ARGS(&buffer)));
    D3D11_TEXTURE2D_DESC desc{};
    buffer->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.BindFlags = desc.MiscFlags = 0;
    check(device->CreateTexture2D(&desc, nullptr, &staging));
    context->CopyResource(staging.Get(), buffer.Get());
    D3D11_MAPPED_SUBRESOURCE map{};
    check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map));
    Image image = state;
    image.format = desc.Format;
    for (UINT y = 0; y < desc.Height; ++y) {
        auto row = static_cast<const unsigned char*>(map.pData) + y * map.RowPitch;
        image.pixels.insert(image.pixels.end(), row, row + row_size(desc.Format));
    }
    context->Unmap(staging.Get(), 0);
    {
        std::lock_guard guard(lock);
        images.push_back(std::move(image));
    }
    return present(chain, interval, flags);
}
HRESULT STDMETHODCALLTYPE on_color(IDXGISwapChain4* chain, DXGI_COLOR_SPACE_TYPE color) {
    state.color = color;
    return set_color(chain, color);
}
HRESULT STDMETHODCALLTYPE on_metadata(IDXGISwapChain4* chain, DXGI_HDR_METADATA_TYPE type, UINT size, void* data) {
    auto bytes = static_cast<const unsigned char*>(data);
    state.metadata.assign(bytes, bytes + size);
    return set_metadata(chain, type, size, data);
}
template <class T> void replace(unsigned index, T& original, T replacement) {
    original = std::bit_cast<T>(std::exchange(table[index], std::bit_cast<void*>(replacement)));
}
HRESULT STDMETHODCALLTYPE create(IDXGIFactory2* factory, IUnknown* device, HWND hwnd,
                                 const DXGI_SWAP_CHAIN_DESC1* desc, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* full,
                                 IDXGIOutput* output, IDXGISwapChain1** result) {
    const HRESULT hr = factory->CreateSwapChainForHwnd(device, hwnd, desc, full, output, result);
    ComPtr<IDXGISwapChain4> chain;
    if (FAILED(hr) || FAILED((*result)->QueryInterface(IID_PPV_ARGS(&chain)))) return hr;
    auto& methods = *reinterpret_cast<void***>(chain.Get());
    std::copy_n(methods, std::size(table), table);
    replace(8, present, &on_present);
    replace(38, set_color, &on_color);
    replace(40, set_metadata, &on_metadata);
    methods = table;
    return hr;
}
} // namespace tap
} // namespace

namespace lsfg {
std::shared_ptr<const Settings> settings() noexcept {
    return current.load();
}
void report(const char* reason, HRESULT hr) noexcept {
    if (SUCCEEDED(hr)) return;
    ++failures;
    std::cerr << std::format("{} (0x{:08x})\n", reason, static_cast<unsigned>(hr));
}
void test_tick() noexcept {}
CreateForHwnd output_factory() noexcept {
    return tap::create;
}
} // namespace lsfg

namespace {
struct Case {
    const char* name;
    SurfaceDesc surface;
    DXGI_FORMAT output;
};
const Case cases[]{{"SDR RGBA8", {width, height, rgba8, srgb}, rgba8},
                   {"SDR BGRA8", {width, height, bgra8, srgb}, rgba8},
                   {"SDR RGB10A2", {width, height, rgb10, srgb}, rgb10},
                   {"HDR10", {width, height, rgb10, pq}, rgb10},
                   {"HDR10 BGR10A2", {width, height, rgb10, pq, true}, rgb10},
                   {"scRGB", {width, height, half, scrgb}, half},
                   {"SDR BGR10A2", {width, height, rgb10, srgb, true}, rgb10}};

class Game {
    const Device& gpu_;
    ComPtr<ID3D11Device5> device_;
    ComPtr<ID3D11DeviceContext4> context_;
    struct Import {
        uint64_t generation{};
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11Fence> fence, gate;
    } imports_[4];
    HWND window_ = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP, 0, 0, width, height, nullptr,
                                   nullptr, nullptr, nullptr);
    std::unique_ptr<Session> session_;

public:
    Game(const Device& gpu, const SurfaceDesc& desc) : gpu_(gpu) {
        check(gpu_.device.As(&device_));
        check(gpu_.context.As(&context_));
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        DXGI_ADAPTER_DESC info{};
        check(gpu_.device.As(&dxgi));
        check(dxgi->GetAdapter(&adapter));
        check(adapter->GetDesc(&info));
        session_ = Session::create(window_, info.AdapterLuid, desc, Sharing::Fence);
        expect(session_ != nullptr, "No session");
    }
    ~Game() {
        session_.reset();
        DestroyWindow(window_);
    }
    void present(const SurfaceDesc& desc, const Pixels& pixels, const PresentInfo& info) {
        const auto slot = session_->begin_frame(desc);
        expect(bool(slot), "No free slot");
        auto& to = imports_[slot.index];
        if (to.generation != slot.generation) {
            check(device_->OpenSharedResource1(slot.texture, IID_PPV_ARGS(&to.texture)));
            check(device_->OpenSharedFence(slot.fence, IID_PPV_ARGS(&to.fence)));
            check(device_->OpenSharedFence(slot.gate, IID_PPV_ARGS(&to.gate)));
            to.generation = slot.generation;
        }
        context_->UpdateSubresource(to.texture.Get(), 0, nullptr, pixels.data(), row_size(desc.format), 0);
        check(context_->Signal(to.fence.Get(), slot.value));
        if (slot.hold) check(context_->Wait(to.gate.Get(), slot.value));
        context_->Flush();
        session_->submit(info);
        session_->throttle();
    }
};

double decode(uint16_t bits) {
    const int exponent = bits >> 10 & 31, fraction = bits & 1023;
    const double value = exponent ? std::ldexp(1024. + fraction, exponent - 25) : std::ldexp(double(fraction), -24);
    return bits & 0x8000 ? -value : value;
}
uint16_t encode(double value) {
    const double size = std::abs(value);
    const int exponent = size ? std::max(std::ilogb(size) + 15, 1) : 1;
    // Rounding up to the next power of two carries into the exponent.
    const auto bits = ((exponent - 1) << 10) + int(std::nearbyint(std::ldexp(size, 25 - exponent)));
    return uint16_t((value < 0 ? 0x8000 : 0) | bits);
}
// SMPTE ST 2084, with 1.0 for 80 nits like in scRGB.
constexpr double m1 = 2610. / 16384, m2 = 2523. / 32, c1 = 3424. / 4096, c2 = 2413. / 128, c3 = 2392. / 128;
double light(double code) {
    const double p = std::pow(code, 1 / m2);
    return 125 * std::pow(std::max(p - c1, 0.) / (c2 - c3 * p), 1 / m1);
}
double code(double light) {
    const double p = std::pow(std::clamp(light / 125, 0., 1.), m1);
    return std::pow((c1 + c2 * p) / (1 + c3 * p), m2);
}

// What a real frame has to look like in the output.
Pixels convert(const Case& c, Pixels pixels) {
    if (c.surface.format == c.output && !c.surface.swap_rb) return pixels;
    const unsigned bits = c.output == rgba8 ? 8 : 10, mask = (1u << bits) - 1;
    for (auto& p : view<unsigned>(pixels))
        p = (p & ~(mask | mask << 2 * bits)) | (p >> 2 * bits & mask) | (p & mask) << 2 * bits;
    return pixels;
}
// Rows of moving ramps through all shades of different colors.
Pixels chart(const Case& c, UINT offset) {
    constexpr double colors[][3]{{1, 1, 1}, {1, 0, 0}, {0, 1, 0},   {0, 0, 1},  {1, 1, 0},
                                 {0, 1, 1}, {1, 0, 1}, {1, .5, .2}, {.2, .6, 1}};
    constexpr UINT rows = height / UINT(std::size(colors));
    Pixels pixels(row_size(c.surface.format) * height);
    for (UINT i = 0; i < width * height; ++i) {
        const double shade = double((i + offset) % width) / (width - 1);
        const auto& color = colors[i / width / rows];
        if (c.surface.format == half) {
            // Up to 10000 nits, and outside of BT.709 where a channel is off.
            for (unsigned k = 0; k < 3; ++k)
                view<uint16_t>(pixels)[i * 4 + k] =
                    encode(color[k] ? 125 * std::pow(shade * color[k], 4) : -5 * std::pow(shade, 4));
            view<uint16_t>(pixels)[i * 4 + 3] = 0x3c00;
        } else {
            const unsigned bits = c.output == rgba8 ? 8 : 10, peak = (1u << bits) - 1;
            auto& p = view<unsigned>(pixels)[i] = ~0u << 3 * bits;
            for (unsigned k = 0; k < 3; ++k)
                p |= unsigned(std::lround(shade * color[k] * peak)) << k * bits;
        }
    }
    return pixels;
}

// Generates the image between two real frames of the output on its own. For
// HDR10, the CPU checks one conversion and does the other with more precision.
class Reference {
    const Device& gpu_;
    const DXGI_FORMAT output_format_, format_;
    const bool hdr10_ = format_ != output_format_;
    std::unique_ptr<FrameGenerator> generator_;
    ColorPass pass_;
    Surface frame_{gpu_, width, height, output_format_},
        input_{gpu_, width, height, format_, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET},
        output_{gpu_, width, height, format_, D3D11_BIND_UNORDERED_ACCESS},
        staging_{gpu_, width, height, format_, 0};
    Pixels read(const Surface& surface) {
        Pixels pixels(row_size(format_) * height);
        staging_.read(gpu_, surface, pixels.data(), row_size(format_), height);
        return pixels;
    }
    void push(Pixels pixels) {
        gpu_.context->UpdateSubresource(frame_.texture.Get(), 0, nullptr, pixels.data(), row_size(output_format_), 0);
        require(pass_.draw(frame_.srv.Get(), input_.rtv.Get(), width, height,
                           hdr10_ ? ColorOp::PqToScRgb : ColorOp::Copy));
        require(generator_->push_frame(input_.srv.Get()));
        if (!hdr10_) return;
        auto linear = read(input_);
        for (unsigned i = 0; i < width * height * 4; ++i)
            if (i % 4 < 3) {
                const auto expected = encode(light((view<unsigned>(pixels)[i / 4] >> i % 4 * 10 & 1023) / 1023.));
                expect(std::abs(view<uint16_t>(linear)[i] - expected) <= 1, "PQ decoded inaccurately");
            }
    }

public:
    Reference(const Device& gpu, const Case& c, const ShaderPack& pack, InputEncoding encoding)
        : gpu_(gpu), output_format_(c.output), format_(c.surface.color == pq ? half : c.output) {
        require(pass_.initialize(gpu.context.Get()));
        require(FrameGenerator::create(gpu.context.Get(), pack,
                                       {width, height, format_, encoding, Algorithm::Lsfg4, 1, false}, generator_));
    }
    Pixels between(const Pixels& a, const Pixels& b) {
        generator_->reset();
        push(a);
        push(b);
        require(generator_->generate(0.5f, output_.uav.Get()));
        auto pixels = read(output_);
        if (!hdr10_) return pixels;
        Pixels narrow(pixels.size() / 2);
        for (unsigned i = 0; i < width * height * 4; ++i)
            view<unsigned>(narrow)[i / 4] |=
                i % 4 == 3 ? 3u << 30
                           : unsigned(std::lround(code(decode(view<uint16_t>(pixels)[i])) * 1023)) << i % 4 * 10;
        return narrow;
    }
};
// The largest error of any channel, in units of the last place.
int difference(DXGI_FORMAT format, Pixels a, Pixels b) {
    int worst = 0;
    if (format == half) {
        for (size_t i = 0; i < a.size() / 2; ++i)
            worst = std::max(worst, std::abs(view<int16_t>(a)[i] - view<int16_t>(b)[i]));
        return worst;
    }
    const unsigned bits = format == rgba8 ? 8 : 10, mask = (1u << bits) - 1;
    for (size_t i = 0; i < a.size() / 4; ++i)
        for (unsigned shift = 0; shift < 32; shift += bits)
            worst = std::max(worst, std::abs(int(view<unsigned>(a)[i] >> shift & mask) -
                                             int(view<unsigned>(b)[i] >> shift & mask)));
    return worst;
}

void run(const Device& gpu, Game& game, const Case& c, const std::shared_ptr<const ShaderPack>& pack, bool enabled) {
    static std::mt19937 rng(993090);
    auto cfg = std::make_shared<Settings>();
    cfg->pack = pack;
    cfg->enabled = enabled;
    cfg->ui = false;
    cfg->limit = 50;
    current = cfg;
    {
        std::lock_guard guard(lock);
        images.clear();
    }
    PresentInfo info;
    if (c.surface.color == pq) {
        info.type = DXGI_HDR_METADATA_TYPE_HDR10;
        info.bytes = sizeof(DXGI_HDR_METADATA_HDR10);
        for (UINT i = 0; i < info.bytes; ++i)
            info.metadata[i] = static_cast<unsigned char>(rng());
    }
    std::vector<Pixels> sent;
    const auto send = [&](Pixels pixels) {
        game.present(c.surface, pixels, info);
        sent.push_back(convert(c, std::move(pixels)));
    };
    // Every bit pattern has to survive, even those that are no valid numbers.
    const auto noise = [&] {
        Pixels pixels(row_size(c.surface.format) * height);
        for (auto& p : view<unsigned>(pixels))
            p = rng();
        send(std::move(pixels));
    };
    // Changing the format may take longer than a frame, and passthrough only shows the latest one then.
    stats.offset = 0;
    const auto end = GetTickCount64() + 10000;
    for (unsigned i = 0; i < 3 || (enabled && stats.offset == 0); ++i) {
        expect(GetTickCount64() < end, "The generator never started");
        noise();
    }
    sent.clear();
    for (unsigned i = 0; i < 10; ++i)
        noise();
    const size_t moving = sent.size();
    for (unsigned i = 0; i < 6; ++i)
        send(chart(c, i * 6));
    noise();
    // The last image takes longer while something else uses the GPU.
    const auto done = [&] {
        std::lock_guard guard(lock);
        return !images.empty() && images.back().pixels == sent.back();
    };
    for (const auto limit = GetTickCount64() + 1000; !done() && GetTickCount64() < limit;)
        Sleep(5);

    std::lock_guard guard(lock);
    const Pixels metadata(info.metadata, info.metadata + info.bytes);
    std::vector<size_t> shown; // the image that shows each real frame
    for (size_t i = 0; i < images.size(); ++i) {
        const auto& image = images[i];
        expect(image.format == c.output && image.color == c.surface.color && image.metadata == metadata,
               "Wrong output configuration");
        if (shown.size() < sent.size() && image.pixels == sent[shown.size()]) shown.push_back(i);
    }
    std::cout << std::format("{}, {}: {} of {} real frames exact", c.name, enabled ? "x2" : "off", shown.size(),
                             sent.size());
    int worst = INT_MAX;
    if (enabled && shown.size() == sent.size()) {
        // The encoding of scRGB depends on whether the monitor is in HDR mode.
        for (auto encoding : {InputEncoding::Sdr, InputEncoding::ScRgbHdr, InputEncoding::ScRgbSdrRange}) {
            Reference reference(gpu, c, *pack, encoding);
            int error = 0;
            for (size_t i = moving; i + 2 < sent.size(); ++i) {
                expect(shown[i + 1] == shown[i] + 2, "Missing generated image");
                error = std::max(error, difference(c.output, images[shown[i] + 1].pixels,
                                                   reference.between(sent[i], sent[i + 1])));
            }
            worst = std::min(worst, error);
        }
        std::cout << std::format(", generated ones differ by {} from the reference", worst);
    }
    std::cout << std::endl;
    expect(shown.size() == sent.size(), "Real frames were changed, lost or reordered");
    expect(enabled || images.size() == shown.front() + sent.size(), "Unexpected images");
    expect(!enabled || worst <= int(c.surface.color == pq), "Generated image too inaccurate");
}
} // namespace

int wmain(int argc, wchar_t** argv) try {
    static TestOptions options;
    for (int i = 1; i < argc; ++i) {
        const std::wstring_view key = argv[i];
        testing = &options;
        if (key == L"--debug-layer")
            options.debug = true;
        else if (key == L"--trace" && i + 1 < argc)
            options.trace = argv[++i];
        else
            throw std::runtime_error("Unknown argument");
    }
    if (!std::filesystem::is_regular_file(library)) return 77;
    auto pack = std::make_shared<ShaderPack>();
    require(pack->load(library));
    auto cfg = std::make_shared<Settings>();
    cfg->pack = pack;
    current = cfg;
    Device gpu;
    {
        // One session for all, so that this also covers changes of the format and color space.
        Game game(gpu, cases[0].surface);
        for (const auto& c : cases) {
            run(gpu, game, c, pack, true);
            run(gpu, game, c, pack, false);
        }
    }
    expect(!failures, "The engine reported errors");
    std::cout << "Session tests passed\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << "\n";
    return 1;
}
