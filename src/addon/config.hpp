#pragma once
#include <core/core.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <atomic>
namespace lsfg {
// How the output reaches the screen: with our own swap chain on the window of
// the game, or in a layer above it. Read when the game creates a swap chain.
enum class Presentation { None, Takeover, Overlay };
struct Config {
    bool enabled = true, adaptive = false, ui = true, hdr = true, upgrade = true;
    Presentation presentation = Presentation::Takeover;
    Algorithm algorithm = Algorithm::Lsfg4;
    double multiplier = 2, target = 0, limit = 0;
    float threshold = 0.5f;
    int scale = 0, sync = -1, latency = 3, queue = 0, gpu_queue = 0;
    unsigned key = 0, modifiers = 0;
    bool parse(std::string_view name, std::string_view value);
    using Values = std::vector<std::pair<std::string, std::string>>;
    Values values() const;
};
struct Settings : Config {
    std::shared_ptr<const ShaderPack> pack;
    std::string path, version;
    Status status;
};
std::shared_ptr<const Settings> settings() noexcept;
struct Stats {
    std::atomic<const char*> api{"-"}, reason{"Waiting for a swap chain"}, color{"-"};
    std::atomic<Presentation> presentation{}; // in use
    std::atomic<bool> generating{};
    std::atomic<double> base{}, output{}, offset{}, gpu{}, limit{};
    std::atomic<unsigned> dropped{};
};
inline Stats stats;
void report(const char* reason, HRESULT hr = S_OK) noexcept;
struct TestOptions {
    bool keyed{}, fail_create{}, fail_overlay{}, debug{}, panel{}, no_steam{};
    bool mode{}; // display mode changes are allowed
    std::atomic<unsigned> remove{};
    std::wstring trace;
};
inline TestOptions* testing = nullptr;
void test_tick() noexcept;
} // namespace lsfg
