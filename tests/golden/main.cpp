#include "../support.hpp"
#include <algorithm>
#include <atomic>
#include <fstream>
#include <sstream>
#include <syncstream>
#include <thread>

namespace {
using namespace test;
namespace fs = std::filesystem;
struct Case {
    std::string name;
    GeneratorDesc desc;
    unsigned frames;
};

std::vector<Case> manifest(const fs::path& dir, const std::string& selected) {
    std::ifstream file(dir / "manifest.csv");
    std::vector<Case> cases;
    std::string line;
    std::getline(file, line);
    while (std::getline(file, line)) {
        std::replace(line.begin(), line.end(), ',', ' ');
        std::istringstream row(line);
        Case item{};
        int algo, perf, hdr, ui, kind;
        std::string format;
        auto& d = item.desc;
        expect(static_cast<bool>(row >> item.name >> algo >> perf >> d.width >> d.height >> d.flow_scale >> hdr >>
                                 ui >> kind >> format >> item.frames) &&
                   item.frames >= 2 && (algo == 1 || algo == 2) && (format == "rgba16f" || format == "rgba8"),
               "Invalid manifest");
        if (!selected.empty() && item.name != selected) continue;
        d.algorithm = algo == 1 ? Algorithm::Lsfg4 : perf ? Algorithm::Lsfg3Performance : Algorithm::Lsfg3Balanced;
        d.encoding = kind == 1 ? InputEncoding::ScRgbSdrRange : hdr ? InputEncoding::ScRgbHdr : InputEncoding::Sdr;
        d.color_format = format == "rgba16f" ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;
        d.ui_detection = ui != 0;
        cases.push_back(item);
    }
    expect(!cases.empty(), "No matching cases");
    return cases;
}

void read_file(const fs::path& path, std::vector<unsigned char>& data) {
    std::ifstream in(path, std::ios::binary);
    if (!in.read(reinterpret_cast<char*>(data.data()), data.size()) || in.peek() != EOF)
        throw std::runtime_error("Incorrect file size: " + path.filename().string());
}

unsigned run(const Device& gpu, const ShaderPack& pack, const fs::path& dir, const Case& item) {
    const auto& d = item.desc;
    std::unique_ptr<FrameGenerator> generator;
    require(FrameGenerator::create(gpu.context.Get(), pack, d, generator));
    Surface input(gpu, d.width, d.height, d.color_format), staging(gpu, d.width, d.height, d.color_format, 0),
        output(gpu, d.width, d.height, d.color_format, D3D11_BIND_UNORDERED_ACCESS);
    const unsigned pitch = d.width * (d.color_format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8 : 4);
    std::vector<unsigned char> data(pitch * d.height), actual(data.size());
    unsigned passed = 0;
    for (unsigned i = 0; i < item.frames; ++i) {
        read_file(dir / std::format("in_{}.raw", i), data);
        gpu.context->UpdateSubresource(input.texture.Get(), 0, nullptr, data.data(), pitch, 0);
        require(generator->push_frame(input.srv.Get()));
        expect(generator->ready() == (i >= 1), "Incorrect ready state");
        if (!i) continue;
        for (int time : {25, 50, 75}) {
            require(generator->generate(time / 100.0f, output.uav.Get()));
            staging.read(gpu, output, actual.data(), pitch, d.height);
            const auto filename = std::format("out_{}_{:03}.raw", i, time);
            read_file(dir / filename, data);
            if (actual == data)
                ++passed;
            else {
                const auto offset =
                    std::mismatch(actual.begin(), actual.end(), data.begin()).first - actual.begin();
                std::osyncstream(std::cerr) << std::format("{} {} byte {} got {}, expected {}\n", item.name,
                                                           filename, offset, actual[offset], data[offset]);
            }
        }
    }
    return passed;
}

int execute(int argc, wchar_t** argv) {
    fs::path dir = L"re/golden/data", dll = library;
    std::string selected;
    unsigned jobs = 1;
    bool debug = false;
    for (int i = 1; i < argc; ++i) {
        std::wstring_view key = argv[i];
        if (key == L"--debug-layer") {
            debug = true;
            continue;
        }
        expect(++i < argc, "Missing argument");
        if (key == L"--case")
            selected = fs::path(argv[i]).string();
        else if (key == L"--data")
            dir = argv[i];
        else if (key == L"--dll")
            dll = argv[i];
        else if (key == L"--jobs")
            jobs = std::stoul(argv[i]);
        else
            throw std::runtime_error("Unknown argument");
    }
    expect(jobs > 0, "Jobs must be positive");
    if (!fs::is_regular_file(dll) || !fs::is_regular_file(dir / "manifest.csv")) {
        std::cerr << "SKIP: Missing data or DLL\n";
        return 77;
    }
    ShaderPack pack;
    require(pack.load(dll));
    auto cases = manifest(dir, selected);
    unsigned total = 0;
    for (const auto& item : cases) {
        total += (item.frames - 1) * 3;
        for (unsigned i = 0; i < item.frames; ++i) {
            const auto root = dir / item.name;
            if (!fs::is_regular_file(root / std::format("in_{}.raw", i))) return 77;
            if (i)
                for (int time : {25, 50, 75})
                    if (!fs::is_regular_file(root / std::format("out_{}_{:03}.raw", i, time))) return 77;
        }
    }
    std::atomic_uint next = 0, passed = 0, outputs = 0;
    auto worker = [&] {
        try {
            Device gpu(debug);
            for (unsigned i = next++; i < cases.size(); i = next++) {
                const auto& item = cases[i];
                const unsigned count = run(gpu, pack, dir / item.name, item);
                gpu.audit();
                outputs += count;
                if (count == (item.frames - 1) * 3) ++passed;
                std::osyncstream(std::cout) << item.name << " " << count << "/" << (item.frames - 1) * 3 << "\n";
            }
        } catch (const std::exception& e) {
            std::osyncstream(std::cerr) << e.what() << "\n";
        }
    };
    {
        std::vector<std::jthread> threads;
        for (unsigned i = 0; i < std::min<size_t>(jobs, cases.size()); ++i)
            threads.emplace_back(worker);
    }
    std::cout << passed << "/" << cases.size() << " cases, " << outputs << "/" << total
              << " byte-identical outputs";
    if (debug && passed == cases.size()) std::cout << ", 0 debug warnings/errors";
    std::cout << "\n";
    return passed == cases.size() ? 0 : 1;
}
} // namespace
int wmain(int argc, wchar_t** argv) try { return execute(argc, argv); } catch (const std::exception& e) {
    std::cerr << e.what() << "\n";
    return 1;
}
