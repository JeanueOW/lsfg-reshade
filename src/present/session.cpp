#include "engine.hpp"
#include <map>
#include <mutex>
#include <thread>
namespace lsfg {
namespace {
std::mutex windows_lock;
std::map<HWND, std::shared_ptr<Engine>> windows; // the engine that owns each window
std::atomic<uint64_t> next_generation{};
} // namespace
struct Session::Impl {
    HWND hwnd{};
    LUID adapter{};
    Sharing mode{};
    bool overlay{};
    std::shared_ptr<Engine> engine; // set from the first successful start on
    Frame* writing{};
    uint64_t generation{}, sequence{};
    SurfaceDesc surface{};
    unsigned failures{}, interval{};
    double started{}, retry{};
    Throttle limiter;
    Timer timer;
    Event copied;
    double begun{};               // when the game got control back
    std::array<double, 8> sent{}; // when it submitted its last frames, by frame number
    Cost cpu, gpu;                // what the game needs per frame
    void start(SurfaceDesc desc) {
        auto e = std::make_shared<Engine>();
        e->passthrough = failures > 3;
        e->create(hwnd, adapter, desc, mode, overlay);
        surface = desc;
        generation = ++next_generation;
        for (auto& f : e->frames)
            f.generation = generation;
        sequence = 0;
        begun = 0;
        cpu = gpu = {};
        {
            std::lock_guard guard(windows_lock);
            windows[hwnd] = e;
        }
        std::thread([e] { e->run(); }).detach();
        engine = e;
        started = now();
        stats.presentation = overlay ? Presentation::Overlay : Presentation::Takeover;
        report(e->passthrough            ? "Recovery exhausted, passthrough"
               : failures                ? "Engine recovered after device loss"
               : overlay                 ? "Active (overlay)"
               : mode == Sharing::Keyed  ? "Active (keyed mutex)"
                                         : "Active");
    }
    // Replaces a failed engine. After three quick attempts, generation stays
    // off and a rebuild is tried once per second.
    bool recover(SurfaceDesc desc) {
        if (engine->evicted) return false;
        if (!engine->failed) {
            if (now() - started > 10000) failures = 0;
            return true;
        }
        if (now() < retry || !IsWindow(hwnd) || !engine->halt()) return false;
        if (++failures > 2) retry = now() + 1000;
        start(desc);
        return true;
    }
    bool finished(uint64_t id) const {
        return (engine->incoming ? engine->incoming->GetCompletedValue() : engine->completed.load()) >= id;
    }
    // Waits for the GPU to finish a frame, but not longer than until the given time.
    void wait(uint64_t id, double until) {
        const auto& e = *engine;
        if (e.incoming) e.incoming->SetEventOnCompletion(id, copied.value);
        HANDLE events[]{e.incoming ? copied.value : e.consumed.value, timer.value};
        for (double left; !finished(id) && !e.failed && (left = until - now() - Timer::slack) > 0 && timer.arm(left);)
            WaitForMultipleObjects(2, events, FALSE, 100);
    }
    // Starts the next frame just in time for the GPU. Any earlier, the frame
    // would only wait in the queue and compete with the optical flow.
    void align() {
        const auto& e = *engine;
        const auto id = sequence;
        if (id < 3 || !cpu) return;
        const auto at = [&](uint64_t frame) {
            const double time = e.landed[frame % e.landed.size()], start = sent[frame % sent.size()];
            return time >= start ? time : std::max(start, now());
        };
        gpu.add(at(id - 1) - std::max(at(id - 2), sent[(id - 1) % sent.size()]));
        // All of the game's work may reach the GPU as late as with the Present.
        const double lead = e.busy - cpu.most();
        double start = std::max(at(id - 1), sent[id % sent.size()]) + gpu.typical() + lead;
        wait(id, start);
        if (finished(id)) start = std::min(start, at(id) + lead);
        timer.sleep(start);
    }
    ~Impl() {
        if (!engine) return;
        if (engine->halt())
            engine->recycle();
        else
            report("Engine stop timed out", E_FAIL);
        std::lock_guard guard(windows_lock);
        if (auto it = windows.find(hwnd); it != windows.end() && it->second == engine) windows.erase(it);
        if (!windows.empty()) return;
        stats.presentation = Presentation::None;
        stats.generating = false;
    }
};
std::unique_ptr<Session> Session::create_preferred(HWND hwnd, LUID adapter, SurfaceDesc initial,
                                                   Sharing mode) noexcept {
    auto cfg = settings();
    if (!cfg || cfg->presentation == Presentation::None) return {};
    if (cfg->presentation == Presentation::Takeover)
        if (auto session = create(hwnd, adapter, initial, mode)) return session;
    return create(hwnd, adapter, initial, mode, true);
}
std::unique_ptr<Session> Session::create(HWND hwnd, LUID adapter, SurfaceDesc initial, Sharing mode,
                                        bool overlay) noexcept try {
    std::shared_ptr<Engine> old;
    {
        std::lock_guard guard(windows_lock);
        if (auto it = windows.find(hwnd); it != windows.end()) old = it->second;
    }
    // The game made a new swap chain before releasing its last one, which
    // DXGI allows for blt chains. Presents to the old one are dropped now.
    if (old) {
        old->evicted = true;
        old->halt();
    }
    auto p = std::unique_ptr<Session>(new Session);
    p->impl_ = std::make_unique<Impl>();
    auto& s = *p->impl_;
    s.hwnd = hwnd;
    s.adapter = adapter;
    s.mode = mode;
    s.overlay = overlay;
    s.start(initial);
    return p;
} catch (Status error) {
    report(error.reason, error.hr);
    return {};
} catch (...) {
    report("Session initialization failed", E_FAIL);
    return {};
}
Session::~Session() = default;
bool Session::overlay() const noexcept {
    return impl_->overlay;
}
Slot Session::begin_frame(SurfaceDesc surface) noexcept try {
    if (testing) test_tick();
    auto& s = *impl_;
    if (testing && testing->remove.load() && !s.engine->failed) {
        --testing->remove;
        report("Injected engine device removal", DXGI_ERROR_DEVICE_REMOVED);
        s.engine->failed = true;
    }
    if (!s.recover(surface)) return {};
    auto& e = *s.engine;
    if (surface != s.surface) {
        s.surface = surface;
        s.generation = ++next_generation;
    }
    Frame* slot = nullptr;
    for (const double end = now() + 100; !slot && !e.failed && now() < end;) {
        slot = reserve(e.frames, [&](const Frame& f) { return e.unread(f); });
        if (!slot) e.consumed.wait(1);
    }
    if (!slot) {
        ++stats.dropped;
        return {};
    }
    s.writing = slot;
    slot->id = ++s.sequence;
    if (slot->generation != s.generation) {
        slot->allocate(e, surface);
        slot->generation = s.generation;
    }
    slot->hold = slot->gate && e.generating;
    return {static_cast<unsigned>(slot - e.frames.data()),
            s.generation,
            s.sequence,
            slot->handle.value ? slot->handle.value : slot->legacy,
            e.fence.value,
            slot->gate_handle.value,
            e.sharing,
            slot->hold};
} catch (Status error) {
    cancel();
    report(error.reason, error.hr);
    return {};
} catch (...) {
    cancel();
    report("Frame allocation failed", E_FAIL);
    return {};
}
void Session::cancel() noexcept {
    if (auto f = std::exchange(impl_->writing, nullptr)) {
        --impl_->sequence;
        f->state = State::Free;
    }
}
void Session::submit(const PresentInfo& info, Poll poll) noexcept {
    auto& s = *impl_;
    auto f = std::exchange(s.writing, nullptr);
    if (!f) return;
    auto& e = *s.engine;
    f->poll = std::move(poll);
    f->info = info;
    f->info.bytes = std::min(info.bytes, static_cast<UINT>(sizeof(info.metadata)));
    if (s.overlay) f->info.interval = 0;
    s.interval = f->info.interval;
    ++e.pending;
    f->state = State::Ready;
    e.wake.set();
    const double time = s.sent[s.sequence % s.sent.size()] = now();
    if (s.begun) s.cpu.add(time - s.begun);
}
void Session::throttle() noexcept {
    auto& s = *impl_;
    auto& e = *s.engine;
    auto cfg = settings();
    if (!cfg || e.failed || e.evicted) return;
    // Only so many frames may wait for the engine.
    for (const double end = now() + 100; e.pending > unsigned(cfg->queue) && !e.failed && now() < end;)
        e.consumed.wait(10);
    // Neither may the GPU fall behind. The timeout only matters if it hangs,
    // since Windows resets the device after two seconds.
    if (const uint64_t queued = std::max(1, cfg->gpu_queue); s.sequence > queued)
        s.wait(s.sequence - queued, now() + 3000);
    if (!cfg->gpu_queue) s.align();
    const double limit = Throttle::limit(cfg->limit, e.refresh, s.interval,
                                         e.generating && !cfg->adaptive ? cfg->multiplier : 0);
    stats.limit = limit;
    const double next = s.limiter.schedule(now(), limit);
    while (now() < next && !e.failed && settings() == cfg)
        s.timer.until(next);
    s.begun = now();
}
HRESULT Session::status() const noexcept {
    return impl_->engine->status;
}
} // namespace lsfg
