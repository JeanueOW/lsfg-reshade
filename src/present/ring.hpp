#pragma once
#include <atomic>
#include <array>
#include <cstdint>
namespace lsfg {
// The producer owns Free and Writing. The engine owns Ready and InUse, until
// the last user lets go. A Retired slot may still be in use by the GPU.
enum class State { Free, Writing, Ready, InUse, Retired };
struct Reservation {
    std::atomic<State> state{State::Free};
    std::atomic<uint64_t> id{};
};
template <class T, size_t N, class Idle> T* reserve(std::array<T, N>& frames, Idle idle) noexcept {
    for (auto& f : frames) {
        const auto state = f.state.load();
        if (state != State::Free && !(state == State::Retired && idle(f))) continue;
        f.state = State::Writing;
        return &f;
    }
    return nullptr;
}
// One thread pushes and another one pops. Items stay in place until popped.
template <class T, unsigned N> class Queue {
    static_assert((N & (N - 1)) == 0);
    std::array<T, N> items_{};
    std::atomic<unsigned> head_{}, tail_{};

public:
    bool push(const T& item) noexcept {
        const auto tail = tail_.load();
        if (tail - head_.load() == N) return false;
        items_[tail % N] = item;
        tail_ = tail + 1;
        return true;
    }
    T* peek(unsigned ahead = 0) noexcept {
        const auto head = head_.load();
        return tail_.load() - head > ahead ? &items_[(head + ahead) % N] : nullptr;
    }
    void pop() noexcept { ++head_; }
};
} // namespace lsfg
