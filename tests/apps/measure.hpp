#pragma once
#include "common.hpp"
#include <array>

namespace lsfg {
struct Image {
    int w, h;
    UINT pitch;
    const unsigned char* bytes;
    const uint32_t* row(int y) const { return reinterpret_cast<const uint32_t*>(bytes + y * pitch); }
    static unsigned brightness(unsigned p) { return (p & 255) + ((p >> 8) & 255) + ((p >> 16) & 255); }
    // Decode only the center of each cell. Verify the entire picture separately.
    bool decode(unsigned& frame) const {
        uint64_t word = 0;
        for (int i = 0; i < bits; ++i) {
            unsigned sum = 0;
            for (int y = 4; y < 12; ++y)
                for (int x = 4; x < 12; ++x)
                    sum += brightness(row(y)[i * cell + x]);
            if (sum > 64 * 90 && sum < 64 * 675) return false;
            word = (word << 1) | (sum > 64 * 382);
        }
        frame = static_cast<unsigned>((word >> 8) & 0xffffff);
        return (word >> 32) == sync && crc8(frame) == (word & 255);
    }
    double phase() const {
        // Unwrap around the brightest column before computing the linear moment.
        const int track = w - margin * 2;
        std::vector<int> weight(track);
        int end = h * 2 / 3 - 4;
        for (int y = lane_top + 4; y < end; y += 4)
            for (int x = 0; x < track; ++x)
                weight[x] += brightness(row(y)[margin + x]);
        int peak = static_cast<int>(std::max_element(weight.begin(), weight.end()) - weight.begin());
        double mass = 0, moment = 0;
        for (int x = 0; x < track; ++x) {
            int d = (x - peak + track + track / 2) % track - track / 2;
            mass += weight[x];
            moment += (peak + d + 0.5) * weight[x];
        }
        double normal = bar_width * 765.0 * ((end - lane_top - 4 + 3) / 4);
        if (mass < normal * 0.45 || mass > normal * 1.55) return NAN;
        return std::fmod(moment / mass - bar_width / 2 + track, track) / step;
    }
    int mismatches(unsigned frame) const {
        std::vector<unsigned> expected(static_cast<size_t>(w) * h);
        for (auto r : scene(w, h, frame)) {
            if (!r.rgb) continue;
            for (int y = r.y; y < r.y + r.h; ++y)
                std::fill_n(expected.data() + y * w + r.x, r.w, r.rgb);
        }
        int differences = 0;
        for (int y = 0; y < h; ++y) {
            auto p = row(y);
            for (int x = 0; x < w; ++x)
                differences += ((p[x] & white) != expected[y * w + x]);
        }
        return differences;
    }
};

struct Criteria {
    double fps = 60, multiplier = 1, target = 0;
    bool allow = false, sdr = true, variable = false, switching = false;
};

class Analysis {
    Criteria criteria_;
    unsigned last_real_ = 0, real_ = 0, generated_ = 0, bad_ = 0, duplicates_ = 0;
    unsigned ties_ = 0, between_ = 0, count_ = 0, pixel_failures_ = 0, transitions_ = 0, cadence_errors_ = 0;
    double previous_ = 0, sum_ = 0, sum_sq_ = 0;
    int64_t first_ = 0, last_ = 0, resize_until_ = 0;
    int width_ = 0, height_ = 0;
    uintptr_t transition_ = 0;
    std::vector<uint32_t> prior_;
    bool integer() const { return !criteria_.target && std::floor(criteria_.multiplier) == criteria_.multiplier; }
    bool repeat(const Image& image) {
        bool same = width_ == image.w && height_ == image.h;
        prior_.resize(size_t(image.w) * image.h);
        for (int y = 0; y < image.h; ++y) {
            auto dst = prior_.data() + y * image.w;
            auto bytes = image.w * sizeof(uint32_t);
            same = same && !memcmp(dst, image.row(y), bytes);
            memcpy(dst, image.row(y), bytes);
        }
        width_ = image.w;
        height_ = image.h;
        return same;
    }

public:
    explicit Analysis(Criteria criteria) : criteria_(criteria) {}
    struct Sample {
        unsigned frame = 0;
        double time = NAN;
        int errors = -1;
        bool valid = false;
        const char* kind = "startup";
    };
    std::vector<std::pair<unsigned, int64_t>> stamps;
    Sample observe(const Image& image, int64_t stamp, uintptr_t transition = 0) {
        Sample s;
        s.valid = image.decode(s.frame);
        double anchor = s.valid ? s.frame : previous_;
        double period = double(image.w - margin * 2) / step;
        s.time = anchor + std::remainder(image.phase() - anchor, period);
        bool endpoint = s.valid && std::abs(s.time - s.frame) < 0.02;
        bool started = real_ + generated_ != 0;
        if (!started && (integer() ? !endpoint || !s.frame : !(s.time >= 1))) return s;
        if (started && (width_ != image.w || height_ != image.h ||
                        (transition != transition_ && transition == last_real_ + 1)))
            resize_until_ = stamp + 1000000;
        if (transition <= last_real_ + 1) transition_ = transition;
        if (repeat(image)) {
            ++duplicates_;
            s.kind = "repeat";
            return s;
        }
        if (resize_until_ && stamp <= resize_until_ && (!endpoint || s.frame <= last_real_)) {
            s.kind = "resize";
            ++transitions_;
            return s;
        }
        const bool resized = std::exchange(resize_until_, 0) != 0;
        const bool reset = criteria_.variable && (resized || stamp - last_ > 1000000);
        if (endpoint) {
            s.time = s.frame;
            if (criteria_.sdr) s.errors = image.mismatches(s.frame);
            if (s.errors > 0) ++pixel_failures_;
        }
        // Optical flow cannot transport pixels across the seam. Keep these
        // outputs in the count without using their centroid in the statistics.
        const double position = std::fmod(previous_ * step, period * step);
        bool seam = !endpoint && started && (position + bar_width + step >= period * step || position < step);
        if (!seam && !std::isfinite(s.time)) {
            ++bad_;
            s.kind = "invalid";
            return s;
        }
        const double expected = criteria_.target ? criteria_.fps / criteria_.target : 1 / criteria_.multiplier;
        if (started) {
            // WGC can timestamp multiple distinct surfaces with one DWM tick.
            if (stamp == last_) ++ties_;
            if (stamp < last_) ++cadence_errors_;
            if (seam) s.time = previous_ + expected;
            double delta = s.time - previous_;
            if (!seam && !previous_seam_) {
                if (delta <= 0) ++cadence_errors_;
                ++count_;
                sum_ += delta;
                sum_sq_ += delta * delta;
            }
        } else
            first_ = stamp;
        if (endpoint) {
            if (integer() && real_) {
                // Turning generation off removes its delay at once, so two
                // presents can meet in one DWM tick. run_probe.ps1 checks the
                // trace for them instead.
                unsigned advance = s.frame - last_real_, span = 1;
                if (advance == 2 && criteria_.variable && transition && s.frame >= transition &&
                    s.frame <= transition + 4) {
                    if (s.frame > transition) {
                        // The engine may skip a frame to catch up while it
                        // starts again. The trace has to prove that.
                        pending_drops_.push_back(s.frame - 1);
                        span = 2;
                    }
                    // Otherwise the window has changed its size while the last frame before
                    // the change was still on its way. That one only shows up stretched.
                    if (span == 2 || resized) {
                        ++hidden_;
                        advance = 1;
                    }
                }
                if (!advance || advance > (criteria_.switching ? 2u : 1u)) ++cadence_errors_;
                if (reset && !between_)
                    ++resets_;
                else if (!between_ && criteria_.variable && criteria_.multiplier > 1 && transition &&
                         s.frame > transition && s.frame <= transition + 3) {
                    // Only accept these gaps if the engine trace proves that
                    // it presented direct frames during reconstruction.
                    pending_direct_.push_back(s.frame);
                } else if (!criteria_.switching && between_ + 1 != criteria_.multiplier)
                    ++cadence_errors_;
                const double share = criteria_.switching ? 1. / (between_ + 1) : expected;
                for (unsigned i = 0; i < std::min(20u, between_); ++i)
                    if (std::abs(phases_[i] / span - (i + 1) * share) >= share / 2) ++cadence_errors_;
            }
            ++real_;
            between_ = 0;
            last_real_ = s.frame;
            s.kind = "real";
            stamps.emplace_back(s.frame, stamp);
        } else {
            ++generated_;
            ++between_;
            if (between_ <= phases_.size()) phases_[between_ - 1] = seam ? NAN : s.time - last_real_;
            if (!criteria_.allow || (integer() && between_ >= (criteria_.switching ? 20 : criteria_.multiplier)))
                ++cadence_errors_;
            s.kind = seam ? "wrap" : "generated";
        }
        previous_ = s.time;
        previous_seam_ = seam;
        last_ = stamp;
        return s;
    }
    bool summary(bool print = true, bool confirmed = false) const {
        double n = double(real_ + generated_) - 1;
        double mean = count_ ? sum_ / count_ : 0;
        double sigma = count_ ? sqrt(std::max(0., sum_sq_ / count_ - mean * mean)) : 0;
        double fps = last_ > first_ ? n * 1e7 / (last_ - first_) : 0;
        double expected = criteria_.target ? criteria_.target : criteria_.fps * criteria_.multiplier;
        double ratio = fps / criteria_.fps;
        if (integer() && real_ >= 2) ratio = n / (real_ - 1);
        bool wall_rate = std::abs(fps - expected) <= 0.02 * expected;
        bool ratio_ok = std::abs(ratio - criteria_.multiplier) <= 0.02 * criteria_.multiplier;
        double step_time = criteria_.fps / expected;
        bool rate = integer()
                        ? ratio_ok && (criteria_.variable || wall_rate) && !between_
                        : wall_rate && std::abs(mean - step_time) <= 0.02 * step_time && sigma < step_time / 2;
        if (criteria_.switching) rate = generated_ && real_ > 1 && !between_;
        bool ok = (confirmed || (pending_direct_.empty() && pending_drops_.empty())) && !bad_ && !pixel_failures_ &&
                  !cadence_errors_ && rate && n > 0;
        if (print)
            printf("fgverify %s real=%u generated=%u invalid=%u repeats=%u transitions=%u pixel_failures=%u "
                   "cadence_errors=%u timestamp_ties=%u resets=%u hidden=%u fps=%.3f target=%.3f ratio=%.4f mean=%.6f "
                   "sd=%.6f\n",
                   ok ? "PASS" : "FAIL", real_, generated_, bad_, duplicates_, transitions_, pixel_failures_,
                   cadence_errors_, ties_, resets_, hidden_, fps, expected, ratio, mean, sigma);
        return ok;
    }

private:
    bool previous_seam_ = false;
    std::array<double, 20> phases_{};
    unsigned resets_ = 0, hidden_ = 0;
    std::vector<unsigned> pending_direct_, pending_drops_;

public:
    const auto& passthrough_checks() const { return pending_direct_; }
    const auto& drop_checks() const { return pending_drops_; }
    unsigned hidden() const { return hidden_; }
};
} // namespace lsfg
