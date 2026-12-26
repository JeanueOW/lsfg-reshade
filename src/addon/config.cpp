#include "config.hpp"
#include <charconv>
#include <cmath>
#include <format>
namespace lsfg {
bool Config::parse(std::string_view name, std::string_view value) {
    auto number = [&](auto& out, double low, double high) {
        std::decay_t<decltype(out)> parsed{};
        const auto end = value.data() + value.size();
        auto [ptr, error] = std::from_chars(value.data(), end, parsed);
        if (ptr != end || error != std::errc{} || !(parsed >= low && parsed <= high)) return false;
        out = parsed;
        return true;
    };
    auto flag = [&](bool& out) {
        if (value != "0" && value != "1") return false;
        out = value == "1";
        return true;
    };
    if (name == "Enabled") return flag(enabled);
    if (name == "UiDetection") return flag(ui);
    if (name == "UpgradeD3D9Ex") return flag(upgrade);
    if (name == "Presentation") {
        if (value != "takeover" && value != "overlay" && value != "none") return false;
        presentation = value == "takeover"  ? Presentation::Takeover
                       : value == "overlay" ? Presentation::Overlay
                                            : Presentation::None;
        return true;
    }
    if (name == "Algorithm") {
        if (value != "4" && value != "3" && value != "3p") return false;
        algorithm = value == "4"   ? Algorithm::Lsfg4
                    : value == "3" ? Algorithm::Lsfg3Balanced
                                   : Algorithm::Lsfg3Performance;
        return true;
    }
    if (name == "Mode") {
        if (value != "adaptive" && value != "fixed") return false;
        adaptive = value == "adaptive";
        return true;
    }
    if (name == "Hdr") {
        if (value != "auto" && value != "off") return false;
        hdr = value == "auto";
        return true;
    }
    if (name == "SyncMode") {
        if (value == "off" || value == "default") {
            sync = value == "off" ? -1 : 0;
            return true;
        }
        return number(sync, 1, 4);
    }
    if (name == "BaseFpsLimit") {
        if (value == "auto") {
            limit = -1;
            return true;
        }
        return number(limit, 1, 10000) || number(limit, 0, 0);
    }
    if (name == "Multiplier") {
        double x;
        if (!number(x, 1, 20) || std::abs(x * 1000 - std::round(x * 1000)) > 1e-8) return false;
        multiplier = x;
        return true;
    }
    if (name == "TargetFps") return number(target, 10, 1000) || number(target, 0, 0);
    if (name == "FlowScale") return number(scale, 25, 100) || number(scale, 0, 0);
    if (name == "UiThreshold") return number(threshold, 0, 1);
    if (name == "MaxFrameLatency") return number(latency, 1, 15);
    if (name == "QueueTarget") return number(queue, 0, 2);
    if (name == "MaxGpuQueuedFrames") return number(gpu_queue, 0, 3);
    if (name == "ToggleKey") {
        unsigned code = 0, mods = 0;
        if (!value.empty()) {
            auto pos = value.find('+');
            auto tail = value.substr(0, pos);
            auto [ptr, error] = std::from_chars(tail.data(), tail.data() + tail.size(), code);
            if (error != std::errc{} || ptr != tail.data() + tail.size() || code > 255) return false;
            if (pos != value.npos) {
                value.remove_prefix(pos + 1);
                if (!number(mods, 0, 7)) return false;
            }
        }
        key = code;
        modifiers = mods;
        return true;
    }
    return false;
}
Config::Values Config::values() const {
    return {{"Enabled", std::to_string(enabled)},
            {"Presentation", presentation == Presentation::Takeover  ? "takeover"
                             : presentation == Presentation::Overlay ? "overlay"
                                                                     : "none"},
            {"Algorithm", algorithm == Algorithm::Lsfg4           ? "4"
                          : algorithm == Algorithm::Lsfg3Balanced ? "3"
                                                                  : "3p"},
            {"Mode", adaptive ? "adaptive" : "fixed"},
            {"Multiplier", std::format("{}", multiplier)},
            {"TargetFps", std::format("{}", target)},
            {"FlowScale", std::to_string(scale)},
            {"UiDetection", std::to_string(ui)},
            {"UiThreshold", std::format("{}", threshold)},
            {"SyncMode", sync < 0    ? "off"
                         : sync == 0 ? "default"
                                     : std::to_string(sync)},
            {"MaxFrameLatency", std::to_string(latency)},
            {"BaseFpsLimit", limit < 0 ? "auto" : std::format("{}", limit)},
            {"QueueTarget", std::to_string(queue)},
            {"MaxGpuQueuedFrames", std::to_string(gpu_queue)},
            {"Hdr", hdr ? "auto" : "off"},
            {"UpgradeD3D9Ex", std::to_string(upgrade)},
            {"ToggleKey", key ? std::format("{}+{}", key, modifiers) : ""}};
}
} // namespace lsfg
