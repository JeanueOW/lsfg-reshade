#include "backend.hpp"
#include <fstream>
#include <filesystem>
#include <random>

namespace lsfg {
namespace {
Options parse(int argc, wchar_t** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        std::wstring_view k = argv[i];
        if (k == L"--waitable") {
            o.waitable = true;
            continue;
        }
        if (k == L"--present1") { o.present1 = true; continue; }
        if (k == L"--msaa") { o.msaa = true; continue; }
        if (k == L"--borderless") { o.borderless = true; continue; }
        if (k == L"--debug") {
            o.debug = true;
            continue;
        }
        require(++i < argc, "Missing option value");
        auto v = argv[i];
        if (k == L"--gutter")
            o.gutter = integer(v, 0, 640);
        else if (k == L"--api")
            o.api = v;
        else if (k == L"--format")
            o.format = v;
        else if (k == L"--fps")
            o.fps = std::wstring_view(v) == L"0" ? 0 : number(v, 1, 1000);
        else if (k == L"--seconds")
            o.seconds = number(v, 1, 20);
        else if (k == L"--vsync")
            o.vsync = integer(v, 0, 1);
        else if (k == L"--top")
            o.top = integer(v, 0, 720);
        else if (k == L"--cycles")
            o.cycles = integer(v, 1, 100);
        else if (k == L"--buffers")
            o.buffers = integer(v, 1, 16);
        else if (k == L"--gpu-load")
            o.load = integer(v, 0, 100);
        else if (k == L"--gpu-ms")
            o.gpu_ms = number(v, 0, 50);
        else if (k == L"--gpu-rate")
            loop_rate = number(v, 1e-3, 1e9);
        else if (k == L"--cpu-ms")
            o.cpu_ms = number(v, 0, 50);
        else if (k == L"--language") {
            // As if this was the language of Windows. The list ends with a second zero.
            require(SetProcessPreferredUILanguages(MUI_LANGUAGE_NAME, (std::wstring(v) + L'\0').c_str(), nullptr) !=
                        FALSE,
                    "Cannot set the language");
        } else if (k == L"--swap")
            o.swap = v;
        else if (k == L"--log")
            o.log = v;
        else if (k == L"--ready")
            o.ready = v;
        else if (k == L"--warmup")
            o.warmup = number(v, 0, 6);
        else if (k == L"--script")
            o.script = v;
        else if (k == L"--size") {
            std::wstring size = v;
            auto pos = size.find(L'x');
            require(pos != size.npos, "Expected WIDTHxHEIGHT");
            o.w = integer(size.substr(0, pos).c_str(), bits * cell, 1280);
            o.h = integer(v + pos + 1, 240, 720);
        } else
            throw std::runtime_error("Unknown fgprobe option");
    }
    if (o.borderless) {
        o.w = GetSystemMetrics(SM_CXSCREEN);
        o.h = GetSystemMetrics(SM_CYSCREEN);
    }
    require(o.h - o.top >= 240, "Scene height must be at least 240 pixels");
    require(o.w - o.gutter >= bits * cell, "Scene width must be at least 640 pixels");
    require(o.seconds + o.warmup <= 19, "Time budget exceeded");
    require((!o.gpu_ms && o.script != L"gpuhitch") || o.api == L"d3d11" || o.api == L"d3d12" ||
                o.api == L"vulkan" || o.api == L"opengl",
            "No GPU load for this API");
    require(o.script.empty() || o.script == L"resize" || o.script == L"fullscreen" || o.script == L"recreate" ||
                o.script == L"minimize" || o.script == L"jitter" || o.script == L"hitch" ||
                o.script == L"gpuhitch",
            "Invalid script");
    bool nine = o.api == L"d3d9" || o.api == L"d3d9ex";
    if (o.format.empty())
        o.format = (nine || o.api == L"vulkan") ? L"bgra8" : L"rgba8";
    if (o.swap.empty())
        o.swap = (nine || o.api == L"opengl" || o.api == L"d3d10") ? L"discard" : L"flip_discard";
    return o;
}

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wp, LPARAM lp) noexcept {
    if (message == WM_CLOSE || (message == WM_KEYDOWN && wp == VK_ESCAPE)) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wp, lp);
}

struct Window {
    HWND hwnd;
    RECT normal;
    Window(const Options& o) {
        WNDCLASSW wc{};
        wc.style = CS_OWNDC;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpfnWndProc = window_proc;
        wc.lpszClassName = window_class;
        require(RegisterClassW(&wc) != 0, "RegisterClass failed");
        std::wstring title = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE
                                 ? L"帧生成测试 "
                                 : L"Frame generation probe ";
        title += o.api;
        hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, window_class, title.c_str(), WS_POPUP, o.borderless ? 0 : 32,
                               o.borderless ? 0 : 48, o.w, o.h, nullptr, nullptr, wc.hInstance, nullptr);
        require(hwnd != nullptr, "CreateWindow failed");
        GetWindowRect(hwnd, &normal);
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    }
    ~Window() { DestroyWindow(hwnd); }
    void move(RECT area) const {
        require(SetWindowPos(hwnd, nullptr, area.left, area.top, area.right - area.left, area.bottom - area.top,
                             SWP_NOZORDER | SWP_NOACTIVATE) != FALSE,
                "SetWindowPos failed");
    }
};

void pump() {
    MSG m;
    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
        require(m.message != WM_QUIT, "Probe interrupted");
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}

class Timer {
    Handle timer_;

  public:
    Timer() {
        timer_.value =
            CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        require(timer_.value != nullptr, "Timer creation failed");
    }
    void until(int64_t target) const {
        for (;;) {
            pump();
            auto left = target - qpc();
            if (left <= 0)
                return;
            LARGE_INTEGER delay;
            delay.QuadPart = -std::max<int64_t>(1, left * 10000000 / frequency);
            require(SetWaitableTimer(timer_.value, &delay, 0, nullptr, nullptr, FALSE) != FALSE,
                    "SetWaitableTimer failed");
            require(MsgWaitForMultipleObjects(1, &timer_.value, FALSE, 1500, QS_ALLINPUT) <= WAIT_OBJECT_0 + 1,
                    "Timer failed");
        }
    }
};

int run(const Options& o) {
    std::ofstream log;
    if (!o.log.empty()) {
        log.exceptions(std::ios::badbit | std::ios::failbit);
        log.open(std::filesystem::path(o.log));
        log << "frame,start_qpc,before_present_qpc,after_present_qpc,qpc_frequency,width,height,present_id\n";
    }
    Window window(o);
    HWND hwnd = window.hwnd;
    Timer timer;
    auto create = [&]() {
        if (o.api == L"d3d9" || o.api == L"d3d9ex")
            return make_d3d9(hwnd, o);
        if (o.api == L"opengl")
            return make_opengl(hwnd, o);
        if (o.api == L"vulkan")
            return make_vulkan(hwnd, o);
        return make_dxgi(hwnd, o);
    };
    auto backend = create();
    if (o.cycles) { backend->finish(); return 0; }
    if (!o.ready.empty()) {
        Handle signal;
        signal.value = OpenEventW(SYNCHRONIZE, FALSE, o.ready.c_str());
        require(signal.value != nullptr && WaitForSingleObject(signal.value, 5000) == WAIT_OBJECT_0,
                "Verifier not ready");
    }
    int w = o.w, h = o.h;
    unsigned frame = 1;
    bool transitioning = false;
    auto transition = [&]() {
        transitioning = true;
        require(SetPropW(hwnd, transition_property, reinterpret_cast<HANDLE>(static_cast<uintptr_t>(frame))) !=
                    FALSE,
                "Cannot mark window transition");
    };
    auto resize = [&]() {
        pump();
        RECT area;
        require(GetClientRect(hwnd, &area) && area.right >= bits * cell + o.gutter && area.bottom >= 240,
                "Invalid client area");
        w = area.right;
        h = area.bottom;
        backend->resize(w, h);
    };
    auto fullscreen = [&](bool on) {
        transition();
        if (on)
            SetForegroundWindow(hwnd);
        bool managed = backend->fullscreen(on);
        if (!on)
            window.move(window.normal);
        else if (!managed) {
            MONITORINFO info{};
            info.cbSize = sizeof(info);
            require(GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &info) != FALSE,
                    "Monitor unavailable");
            window.move(info.rcMonitor);
        }
        resize();
    };
    auto draw = [&](unsigned id) {
        Scene rects = scene(w - o.gutter, h - o.top, id);
        for (Rect& r : rects) {
            r.x += o.gutter;
            r.y += o.top;
        }
        rects.front() = {0, 0, w, h, 0};
        for (const auto end = qpc() + static_cast<int64_t>(o.cpu_ms * frequency / 1000); qpc() < end;)
            YieldProcessor();
        backend->stall(o.gpu_ms);
        backend->draw(rects);
    };
    const auto interval = o.fps ? static_cast<int64_t>(frequency / o.fps) : 0;
    auto warm_next = qpc();
    const auto warm_end = warm_next + static_cast<int64_t>(o.warmup * frequency);
    unsigned warm_frames = 0;
    while (qpc() < warm_end) {
        draw(0);
        if (backend->present()) ++warm_frames;
        const auto after = qpc();
        warm_next = o.borderless ? std::max(warm_next + interval, after) : after + interval;
        timer.until(warm_next);
    }

    const auto start = qpc(), duration = static_cast<int64_t>(o.seconds * frequency);
    auto next = start;
    int stage = 0;
    std::mt19937 rng(42);
    for (;;) {
        timer.until(next);
        auto elapsed = qpc() - start;
        if (elapsed >= duration)
            break;
        if (!stage && elapsed >= duration / 3) {
            stage = 1;
            if (o.script == L"resize") {
                transition();
                RECT area = window.normal;
                if (o.w - o.gutter >= 768)
                    area.right -= 128;
                else if (o.w <= 1152)
                    area.right += 128;
                area.bottom += o.h > 400 ? -80 : 80;
                window.move(area);
                resize();
            } else if (o.script == L"recreate") {
                transition();
                backend->finish();
                backend.reset();
                backend = create();
            } else if (o.script == L"fullscreen")
                fullscreen(true);
            else if (o.script == L"minimize") {
                transition();
                ShowWindow(hwnd, SW_SHOWMINNOACTIVE);
                timer.until(qpc() + std::min(duration / 5, frequency / 2));
                ShowWindow(hwnd, SW_SHOWNOACTIVATE);
                resize();
            } else if (o.script == L"hitch")
                timer.until(qpc() + frequency / 5);
            else if (o.script == L"gpuhitch")
                backend->stall(250);
        } else if (stage == 1 && elapsed >= duration / 3 + std::min(duration / 3, frequency)) {
            stage = 2;
            if (o.script == L"resize") {
                transition();
                window.move(window.normal);
                resize();
            }
            if (o.script == L"fullscreen")
                fullscreen(false);
        }
        if (IsIconic(hwnd)) {
            timer.until(qpc() + frequency / 30);
            continue;
        }
        const auto begin = qpc();
        draw(frame);
        auto before = qpc();
        bool shown = backend->present();
        auto after = qpc();
        if (shown) {
            if (log.is_open())
                log << frame << ',' << begin << ',' << before << ',' << after << ',' << frequency << ',' << w
                    << ',' << h << ',' << warm_frames + frame << '\n';
            ++frame;
        }
        int64_t delta = interval;
        if (o.script == L"jitter")
            delta = interval * std::uniform_int_distribution<int>(65, 135)(rng) / 100;
        // A window transition can consume most of a period. Do not turn it
        // into a burst of presents while DWM is still resizing the surface.
        // In latency runs the cap applies to frame starts. A blocking Present
        // already consumes the budget, so don't append a half-frame sleep.
        next = transitioning ? after + delta : std::max(next + delta, o.borderless ? after : after + delta / 2);
        transitioning = false;
    }
    if (stage == 1 && o.script == L"fullscreen")
        fullscreen(false);
    timer.until(qpc() + frequency / 10);
    backend->finish();
    if (log.is_open())
        log.close();
    require(frame > 1 && (o.script.empty() || stage > 0), "Incomplete run");
    printf("fgprobe frames=%u frequency=%lld gpu_rate=%.4f\n", frame - 1, static_cast<long long>(frequency), loop_rate);
    return 0;
}
} // namespace
} // namespace lsfg
int wmain(int argc, wchar_t** argv) try {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    return lsfg::run(lsfg::parse(argc, argv));
} catch (const std::exception& e) {
    fprintf(stderr, "fgprobe: %s\n", e.what());
    return 2;
}
