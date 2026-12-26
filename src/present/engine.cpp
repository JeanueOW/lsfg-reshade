#include "engine.hpp"
#include <avrt.h>
#include <format>
#include <fstream>
#include <thread>
namespace lsfg {
namespace {
constexpr auto pq = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
constexpr auto half = DXGI_FORMAT_R16G16B16A16_FLOAT;
// Outputs this close to a real frame show the real frame.
constexpr double tolerance = 0.05;
bool fits(const GeneratorDesc& a, const GeneratorDesc& b) {
    return a.width == b.width && a.height == b.height && a.color_format == b.color_format &&
           a.encoding == b.encoding;
}
} // namespace

bool Engine::halt() noexcept {
    stop.set();
    return done.wait(2000);
}
bool Engine::unread(const Frame& f) const noexcept {
    return compute.fence->GetCompletedValue() >= f.computed && display.fence->GetCompletedValue() >= f.displayed &&
           (!incoming || incoming->GetCompletedValue() >= f.id);
}
void Engine::drop(Frame& f) noexcept {
    if (--f.users) return;
    f.state = State::Retired;
    consumed.set();
}
size_t Engine::record(const Record& row) noexcept {
    if (records.empty()) return 0;
    const size_t index = record_count++ % records.size();
    records[index] = row;
    return index;
}
void Engine::flush_trace() noexcept try {
    if (records.empty()) return;
    std::ofstream out(std::filesystem::path(testing->trace), std::ios::app);
    if (!out) return;
    out.seekp(0, std::ios::end);
    if (!out.tellp())
        out << "frame,type,t,arrival_ms,planned_ms,qpc,actual_ms,error_ms,prep_ms,flow_ms,generate_ms\n";
    const size_t count = record_count;
    for (size_t i = count - std::min(records.size(), count); i < count; ++i) {
        auto& r = records[i % records.size()];
        const double actual = r.stamp * 1000. / frequency();
        out << std::format("{},{},{:.6f},{:.6f},{:.6f},{},{:.6f},{:.6f},{:.6f},{:.6f},{:.6f}\n", r.id, r.type,
                           r.phase, r.arrival, r.planned, r.stamp, actual, actual - r.planned, r.gpu.prep_ms,
                           r.gpu.flow_ms, r.gpu.generate_ms);
    }
} catch (...) {
    report("Trace write failed", E_FAIL);
}

// Runs the body of an engine thread. When one thread ends, so does the other.
template <class Loop> void Engine::host(Loop loop) noexcept {
    DWORD task = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Games", &task);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    try {
        loop();
    } catch (Status error) {
        failed = true;
        report(error.reason, error.hr);
    } catch (...) {
        failed = true;
        report("Engine execution failed", E_FAIL);
    }
    stop.set();
    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
}
void Engine::run() noexcept {
    std::thread presenter;
    host([&] {
        presenter = std::thread([this, config = cfg] { host([&] { present_loop(config); }); });
        generate_loop();
    });
    if (presenter.joinable()) presenter.join();
    // Our GPU work may still wait for a copy, and the game for us. Finish before the device is reused.
    try {
        for (auto& f : frames)
            if (f.gate) check(compute.context->Signal(f.gate.Get(), UINT64_MAX - 1), "GPU signal failed");
        compute.submit(progress.value);
        for (const double end = now() + 100; !compute.idle() && now() < end;)
            progress.wait(10);
    } catch (Status) {
    }
    compute.context->ClearState();
    compute.context->Flush();
    // DXGI releases the window only after a flush.
    display.context->ClearState();
    release_output();
    latency.reset();
    display.context->Flush();
    audit();
    flush_trace();
    done.set();
}

void Engine::generate_loop() {
    while (!stopped()) {
        collect();
        // Never queue a frame behind another one. A GPU that cannot keep up
        // would otherwise fall behind further with every frame.
        if (next && compute.idle())
            process(*std::exchange(next, nullptr));
        else
            rest();
    }
}
// Selects the next frame to process.
void Engine::collect() {
    Frame* unfinished = nullptr;
    for (auto& f : frames) {
        if (f.state != State::Ready) continue;
        const HRESULT hr = arrived(f);
        if (hr == S_FALSE) {
            if (!unfinished || f.id < unfinished->id) unfinished = &f;
            continue;
        }
        f.state = State::InUse;
        f.poll = {};
        f.users = 1;
        // Only the newest one of the finished frames is kept.
        Frame* stale = &f;
        if (f.id > completed) {
            stamp(f);
            if (SUCCEEDED(hr)) std::swap(next, stale);
        }
        if (stale) {
            record({stale->id, "dropped", 1, stale->arrival, stale->arrival, ticks()});
            ++stats.dropped;
            --pending;
            open_gate(*stale);
            drop(*stale);
        }
        consumed.set();
    }
    // The optical flow can be queued behind the copy, since the GPU is able to wait for a fence.
    if (next || !unfinished || sharing != Sharing::Fence || !compute.idle()) return;
    next = unfinished;
    next->state = State::InUse;
    next->users = 1;
    next->arrival = 0;
}
void Engine::stamp(Frame& f) {
    f.arrival = now();
    landed[f.id % landed.size()] = f.arrival;
    completed = f.id.load();
}
// Returns false when the engine stops before the copy is done.
bool Engine::await(Frame& f) {
    if (f.arrival) return true;
    check(incoming->SetEventOnCompletion(f.id, landing.value), "GPU event failed");
    HANDLE events[]{stop.value, landing.value};
    while (!reached(incoming.Get(), f.id))
        if (WaitForMultipleObjects(2, events, FALSE, 100) == WAIT_OBJECT_0) return false;
    stamp(f);
    consumed.set();
    return true;
}
// S_FALSE while the producer's GPU is still writing.
HRESULT Engine::arrived(Frame& f) {
    if (sharing == Sharing::Fence) return reached(incoming.Get(), f.id) ? S_OK : S_FALSE;
    if (sharing == Sharing::Legacy) return f.poll ? f.poll() : E_INVALIDARG;
    if (!f.copied) {
        // The copy blocks this device until the producer's GPU is done, so take one at a time.
        if (next || !compute.idle()) return S_FALSE;
        const HRESULT hr = f.mutex->AcquireSync(1, 0);
        if (hr == static_cast<HRESULT>(WAIT_TIMEOUT)) return S_FALSE;
        check(hr == S_OK ? S_OK : E_FAIL, "Key acquisition failed");
        compute.context->CopyResource(f.input.texture.Get(), f.locked.texture.Get());
        check(f.mutex->ReleaseSync(0), "Key release failed");
        f.copied = compute.submit(progress.value);
    }
    if (!reached(compute.fence.Get(), f.copied)) return S_FALSE;
    f.copied = 0;
    return S_OK;
}
void Engine::rest() {
    HANDLE events[]{stop.value, wake.value, progress.value, poll_timer.value};
    const bool polling = sharing != Sharing::Fence && pending > (next ? 1u : 0u) && poll_timer.arm(0.3);
    WaitForMultipleObjects(polling ? 4 : 3, events, FALSE, 100);
}

// Decides between generation and passthrough and keeps the generator current.
bool Engine::prepare(const Frame& f) {
    const auto& d = f.desc;
    const bool hdr = d.color == pq || d.format == half;
    const double target = !cfg->adaptive ? 0 : cfg->target ? cfg->target : refresh.load();
    if (!cfg->enabled) passthrough = false; // turning it off and on tries again
    bool enabled =
        cfg->enabled && cfg->pack && !passthrough && (!hdr || cfg->hdr) && (target || cfg->multiplier > 1);
    bool restart = !generating || !previous || previous->desc != d;
    if (enabled) {
        const double scale = cfg->scale ? cfg->scale : std::clamp(std::round(21600. / d.height) * 5, 25., 100.);
        const GeneratorDesc want{d.width,
                                 d.height,
                                 hdr                                         ? half
                                 : d.format == DXGI_FORMAT_R10G10B10A2_UNORM ? d.format
                                                                             : DXGI_FORMAT_R8G8B8A8_UNORM,
                                 !hdr                           ? InputEncoding::Sdr
                                 : d.color == pq || hdr_monitor ? InputEncoding::ScRgbHdr
                                                                : InputEncoding::ScRgbSdrRange,
                                 cfg->algorithm,
                                 float(scale / 100),
                                 cfg->ui,
                                 cfg->threshold};
        if (building && building->ready) {
            auto built = std::exchange(building, {});
            if (!built->result) {
                report(built->result.reason, built->result.hr);
                rejected = built;
            } else if (fits(built->desc, want)) {
                active = built;
                restart = true;
            }
        }
        if (active && !fits(active->desc, want)) active.reset();
        const auto current = [&](const auto& b) { return b && b->desc == want && b->pack == cfg->pack; };
        if (!building && !current(active) && !current(rejected)) {
            // Creating the shaders takes a while. Carry on with what there is.
            building = std::make_shared<Build>();
            building->desc = want;
            building->pack = cfg->pack;
            std::thread([job = building, device = compute.device] {
                job->result = FrameGenerator::build(device.Get(), *job->pack, job->desc, job->generator);
                job->ready = true;
            }).detach();
        }
        enabled = active != nullptr;
    }
    if (enabled && restart) {
        if (active->activated)
            active->generator->reset();
        else
            active->generator->activate();
        active->activated = true;
        constexpr UINT drawn = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        if (d.color == pq) decoded.create(compute.device.Get(), {d.width, d.height, half}, drawn);
        if (d.swap_rb) swapped.create(compute.device.Get(), d, drawn);
    }
    if (!enabled) {
        busy = 0;
        gpu_cost = {};
    }
    if (restart || rate != target || multiplier != cfg->multiplier) pacer = {};
    rate = target;
    multiplier = cfg->multiplier;
    stats.generating = generating = enabled;
    return enabled;
}
void Engine::push(const Frame& f) {
    const auto& d = f.desc;
    auto view = f.input.srv.Get();
    if (d.swap_rb) {
        check(decode.draw(view, swapped.rtv.Get(), d.width, d.height, ColorOp::SwapRB));
        view = swapped.srv.Get();
    }
    if (d.color == pq) {
        check(decode.draw(view, decoded.rtv.Get(), d.width, d.height, ColorOp::PqToScRgb));
        view = decoded.srv.Get();
    }
    check(active->generator->push_frame(view, &gpu_timer));
    compute.context->Flush();
}
// Returns null when the engine stops while all images wait for their Present.
Generated* Engine::output(SurfaceDesc desc) {
    while (!stopped()) {
        for (auto& o : outputs) {
            if (o.busy) continue;
            if (o.desc != desc)
                o.allocate(*this, desc);
            else if (!reached(compute.peer.Get(), o.displayed))
                check(compute.context->Wait(compute.peer.Get(), o.displayed), "Output wait failed");
            o.busy = true;
            return &o;
        }
        HANDLE events[]{stop.value, released.value};
        WaitForMultipleObjects(2, events, FALSE, 100);
        collect();
    }
    return nullptr;
}
void Engine::enqueue(const Item& item) {
    ++item.frame->users;
    if (item.opens) ++item.opens->users;
    while (!items.push(item) && !stopped())
        Sleep(1);
    queued.set();
}
// Lets the game's GPU work behind this frame continue.
void Engine::open_gate(Frame& f) {
    if (!f.hold) return;
    check(compute.context->Signal(f.gate.Get(), f.id), "GPU signal failed");
    f.computed = compute.submit(progress.value);
}
void Engine::measure(const Frame& f) {
    ++inputs;
    const double span = f.arrival - measured;
    if (span < 500) return;
    stats.base = inputs * 1000 / span;
    stats.output = presented.exchange(0) * 1000 / span;
    stats.color = f.desc.color == pq      ? "HDR10"
                  : f.desc.format != half ? "SDR"
                  : hdr_monitor           ? "scRGB HDR"
                                          : "scRGB SDR";
    inputs = 0;
    measured = f.arrival;
    inspect_monitor();
}

void Engine::process(Frame& f) {
    --pending;
    consumed.set();
    if (auto latest = settings()) cfg = latest;
    const bool generate = prepare(f);
    if (generate) {
        if (GpuTimes gpu; std::exchange(timing, false) && gpu_timer.poll(gpu).hr == S_OK) {
            gpu_cost.add(gpu.prep_ms + gpu.flow_ms + gpu.generate_ms);
            busy = gpu_cost.least();
            stats.gpu = gpu.prep_ms + gpu.flow_ms + gpu.generate_ms;
            if (!records.empty()) records[timed].gpu = gpu;
        }
        // The optical flow starts right behind the copy, without a detour to the CPU.
        if (!f.arrival) check(compute.context->Wait(incoming.Get(), f.id), "Frame wait failed");
        gpu_timer.begin();
        push(f);
    } else
        open_gate(f);
    if (!await(f)) return;
    measure(f);
    const size_t arrival =
        record({f.id, "arrival", 1, f.arrival, f.arrival, LONGLONG(f.arrival * frequency() / 1000)});
    const double delta = f.arrival - std::exchange(last_arrival, f.arrival);
    if (!generate) {
        enqueue({.frame = &f, .direct = true});
        if (previous) drop(*std::exchange(previous, nullptr));
        drop(f);
        stats.offset = stats.gpu = 0;
        return;
    }
    const auto plan = pacer.plan(f.arrival, std::min(delay ? delay.load() : 3., delta), multiplier, rate);
    if (!plan.empty()) stats.offset = plan.back().display - plan.back().content;

    timed = arrival;
    timing = true;
    for (const auto& o : plan) {
        const bool first = &o == plan.data();
        Item item{.frame = &f, .phase = o.phase, .display = o.display, .arrival = first ? f.arrival : 0};
        if (o.phase > tolerance && o.phase < 1 - tolerance) {
            item.output = output({f.desc.width, f.desc.height, active->desc.color_format});
            if (!item.output) return;
            check(active->generator->generate(float(o.phase), item.output->target.uav.Get(), &gpu_timer));
            item.ready = compute.submit(progress.value);
        } else if (o.phase <= tolerance && previous)
            item.frame = previous;
        // The first output has to reach the back buffer as soon as possible.
        if (first && f.hold && cfg->sync <= 0 && !items.peek())
            item.opens = &f;
        else if (first)
            open_gate(f);
        enqueue(item);
    }
    if (plan.empty()) open_gate(f);
    if (active->desc.algorithm != Algorithm::Lsfg4 && plan.empty()) gpu_timer.after_flow();
    gpu_timer.end();
    f.computed = compute.submit(progress.value);
    if (previous) drop(*previous);
    previous = &f;
}
} // namespace lsfg
