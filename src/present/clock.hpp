#pragma once
#include <windows.h>
#include <algorithm>
#include <array>
namespace lsfg {
struct Handle {
    HANDLE value = nullptr;
    explicit Handle(HANDLE h = nullptr) noexcept : value(h) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { reset(); }
    void reset(HANDLE h = nullptr) noexcept {
        if (value) CloseHandle(value);
        value = h;
    }
};
struct Event : Handle {
    explicit Event(bool manual = false) noexcept : Handle(CreateEventW(nullptr, manual, FALSE, nullptr)) {}
    void set() const noexcept { SetEvent(value); }
    bool wait(DWORD ms) const noexcept { return WaitForSingleObject(value, ms) == WAIT_OBJECT_0; }
};
inline auto ticks() noexcept {
    LARGE_INTEGER q;
    QueryPerformanceCounter(&q);
    return q.QuadPart;
}
inline double frequency() noexcept {
    static const double hz = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return double(f.QuadPart);
    }();
    return hz;
}
inline double now() noexcept {
    return ticks() * 1000.0 / frequency();
}
struct Timer : Handle {
    // The high resolution timer fires up to this much late. Spin for the rest.
    static constexpr double slack = 0.5;
    Timer() noexcept
        : Handle(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                        TIMER_ALL_ACCESS)) {}
    bool arm(double ms) const noexcept {
        LARGE_INTEGER wait;
        wait.QuadPart = -std::max<LONGLONG>(1, LONGLONG(ms * 10000));
        return value && SetWaitableTimer(value, &wait, 0, nullptr, nullptr, FALSE);
    }
    static void spin(double target) noexcept {
        while (now() < target)
            YieldProcessor();
    }
    // Waits 100 ms at most, so that callers can react to changes. A sleep can end early by the slack.
    void sleep(double target) const noexcept {
        const double left = std::min(target - now(), 100.) - slack;
        if (left > 0 && arm(left)) WaitForSingleObject(value, 200);
    }
    void until(double target) const noexcept {
        sleep(target);
        spin(std::min(target, now() + slack));
    }
};
// How long the last 16 runs of a step took.
class Cost {
    std::array<double, 16> samples_{};
    unsigned count_{};
    double rank(unsigned n) const noexcept {
        auto sorted = samples_;
        std::nth_element(sorted.begin(), sorted.begin() + n, sorted.end());
        return sorted[n];
    }

public:
    explicit operator bool() const noexcept { return count_ != 0; }
    void add(double ms) noexcept {
        if (!count_) samples_.fill(ms);
        samples_[count_++ % samples_.size()] = ms;
    }
    // A single outlier does not count.
    double most() const noexcept { return rank(14); }
    double typical() const noexcept { return rank(8); }
    double least() const noexcept { return rank(1); }
};
} // namespace lsfg
