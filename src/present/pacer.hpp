#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <span>
namespace lsfg {
struct Output {
    double content, phase, display;
};
class Pacer {
    double peak_ = 0, previous_ = 0, last_ = 0, offset_ = 0, pos_ = 0, next_ = 0;
    unsigned cursor_ = 0;
    bool started_ = false;
    std::array<double, 16> window_{};
    std::array<Output, 101> outputs_{};

public:
    // Times are milliseconds. A nonzero target selects the adaptive clock.
    std::span<const Output> plan(double arrival, double proc, double multiplier, double target) noexcept {
        double delta = arrival - previous_;
        if (!started_ || delta > 100) {
            started_ = true;
            offset_ = proc;
            previous_ = last_ = arrival;
            peak_ = 0;
            window_.fill(0);
            pos_ = 0;
            next_ = target ? arrival + 1000 / target : 0;
            outputs_[0] = {arrival, 1, arrival + proc};
            return {outputs_.data(), 1};
        }
        size_t n = 0;
        if (target) {
            while (next_ <= arrival + 1e-6 && n < outputs_.size()) {
                outputs_[n++] = {next_, std::clamp((next_ - previous_) / delta, 0., 1.), 0};
                next_ += 1000 / target;
            }
        } else {
            double step = 1 / multiplier;
            while (pos_ + step <= 1.000001 && n < outputs_.size()) {
                pos_ += step;
                double t = std::min(1., pos_);
                outputs_[n++] = {previous_ + t * delta, t, 0};
            }
            pos_ -= 1;
            if (std::abs(pos_) < 1e-6) pos_ = 0;
        }
        previous_ = arrival;
        if (!n) return {};
        double required = arrival + proc - outputs_[0].content;
        window_[cursor_++ % 16] = required;
        double goal = *std::max_element(window_.begin(), window_.end());
        // Keep half a millisecond of headroom during sustained jitter.
        // Discard the guard immediately on a stable cadence or a large
        // rate change, so it cannot preserve a hitch or raise the peak.
        auto low = *std::min_element(window_.begin(), window_.end());
        if (goal - low < 1 || goal < peak_ - 2) peak_ = goal;
        peak_ = std::max(peak_, goal);
        goal = std::max(goal, peak_ - 0.5);
        offset_ = std::max(required, offset_);
        for (auto& item : std::span(outputs_.data(), n)) {
            if (offset_ > goal) offset_ = std::max(goal, offset_ - 0.10 * (item.content - last_));
            item.display = item.content + offset_;
            last_ = item.content;
        }
        return {outputs_.data(), n};
    }
};
class Throttle {
    double next_ = 0, rate_ = 0;

public:
    // A negative setting keeps the output within the refresh rate. The game's own
    // VSync always counts, because its hidden swap chain does not wait for it.
    static double limit(double setting, double refresh, unsigned sync, double multiplier) noexcept {
        const double divisor = std::max(double(sync), setting < 0 ? multiplier : 0);
        const double rate = divisor ? refresh / divisor : 0;
        return setting > 0 && (!rate || setting < rate) ? setting : rate;
    }
    double schedule(double now, double rate) noexcept {
        if (rate != rate_ || !rate) {
            rate_ = rate;
            return next_ = now;
        }
        double period = 1000 / rate;
        next_ += period;
        if (now - next_ > period) next_ = now;
        return next_;
    }
};
} // namespace lsfg
