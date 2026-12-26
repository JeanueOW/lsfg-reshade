// Records which frame of fgprobe the compositor rendered and when, either from the window of the
// probe or from the one in which Lossless Scaling shows it.
//
//   fglatency --log capture.csv [--external] [--gutter n] [--top n] --launch fgprobe.exe <arguments>
//   fglatency --launch-only --launch fgprobe.exe <arguments>  (separate ETW capture)
//
// tools/latency_summary.py turns the log into latencies. The probe gets the focus in every
// case, as a game has it, and Lossless Scaling only follows the active window.
#include "measure.hpp"
#include <d3d11.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>

namespace lsfg {
namespace {
namespace fs = std::filesystem;
using namespace winrt::Windows::Graphics;
using namespace winrt::Windows::Graphics::Capture;
using CaptureDevice = winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice;

struct Search {
    const wchar_t *name, *image;
    DWORD pid;
    HWND found;
};
std::wstring image_of(DWORD pid) {
    Handle process;
    process.value = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    wchar_t path[32768];
    DWORD length = 32768;
    if (!process.value || !QueryFullProcessImageNameW(process.value, 0, path, &length)) return {};
    return fs::path(path).filename().wstring();
}
// Only finds the windows of the test: the probe, or the output of Lossless Scaling.
HWND find(const wchar_t* name, const wchar_t* image, DWORD pid = 0) {
    Search search{name, image, pid, nullptr};
    EnumWindows(
        [](HWND window, LPARAM arg) noexcept -> BOOL {
            auto& s = *reinterpret_cast<Search*>(arg);
            wchar_t text[128]{};
            DWORD owner = 0;
            GetWindowThreadProcessId(window, &owner);
            if (!IsWindowVisible(window) || !GetClassNameW(window, text, 128) || wcscmp(text, s.name) ||
                (s.pid && s.pid != owner) || _wcsicmp(image_of(owner).c_str(), s.image))
                return TRUE;
            s.found = window;
            return FALSE;
        },
        reinterpret_cast<LPARAM>(&search));
    return search.found;
}

// Windows lets the process that got the last input choose the foreground window.
// A hotkey counts as input, and no other window sees it. The key does not exist.
bool activate(HWND window) {
    if (GetForegroundWindow() == window) return true;
    constexpr WORD key = 0xE8;
    INPUT input[2]{};
    input[0].type = input[1].type = INPUT_KEYBOARD;
    input[0].ki.wVk = input[1].ki.wVk = key;
    input[1].ki.dwFlags = KEYEVENTF_KEYUP;
    const bool registered = RegisterHotKey(nullptr, 1, MOD_NOREPEAT, key) != FALSE;
    if (registered) SendInput(2, input, sizeof(INPUT));
    MSG message{};
    const auto deadline = qpc() + frequency / 2;
    while (registered && qpc() < deadline && !PeekMessageW(&message, nullptr, WM_HOTKEY, WM_HOTKEY, PM_REMOVE))
        Sleep(2);
    SetForegroundWindow(window);
    if (registered) UnregisterHotKey(nullptr, 1);
    for (int i = 0; i < 50 && GetForegroundWindow() != window; ++i) Sleep(10);
    return GetForegroundWindow() == window;
}

struct Probe {
    Handle process, ready;
    DWORD pid = 0;
    HWND window = nullptr;
    Probe(int count, wchar_t** args) {
        const fs::path path = fs::absolute(args[0]);
        require(path.filename() == L"fgprobe.exe", "Only fgprobe.exe can be launched");
        const auto name = std::format(L"Local\\FgLatency-{}", GetCurrentProcessId());
        ready.value = CreateEventW(nullptr, TRUE, FALSE, name.c_str());
        std::wstring command = L"\"" + path.wstring() + L"\" --ready " + name;
        for (int i = 1; i < count; ++i) command += L" \"" + std::wstring(args[i]) + L"\"";
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        require(CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                               path.parent_path().c_str(), &si, &pi) != FALSE,
                "Cannot launch the probe");
        CloseHandle(pi.hThread);
        process.value = pi.hProcess;
        pid = pi.dwProcessId;
        const auto deadline = qpc() + 5 * frequency;
        while (running() && qpc() < deadline && !(window = find(window_class, L"fgprobe.exe", pid))) Sleep(10);
        require(window != nullptr, "Probe window unavailable");
    }
    bool running() const { return WaitForSingleObject(process.value, 0) == WAIT_TIMEOUT; }
    ~Probe() {
        if (running()) PostMessageW(window, WM_CLOSE, 0, 0);
        if (WaitForSingleObject(process.value, 2000) == WAIT_TIMEOUT) TerminateProcess(process.value, 3);
    }
};

class Recorder {
    struct Copy {
        ComPtr<ID3D11Texture2D> texture;
        Direct3D11CaptureFrame frame; // must not be reused before the GPU has read it
        int64_t arrival;
    };
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    std::deque<Copy> pending_;
    std::vector<ComPtr<ID3D11Texture2D>> free_;
    std::ofstream& log_;
    double previous_ = 0;
    // The first 240 lines of the pattern contain the barcode and a section of the stripe.
    static constexpr int rows = 240;

public:
    int width = 0, height = 0, gutter = 0, offset = 0; // of the client area of the probe
    unsigned clipped = 0, samples = 0;
    explicit Recorder(std::ofstream& log) : log_(log) {
        CHECK(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr,
                                0, D3D11_SDK_VERSION, &device_, nullptr, &context_));
    }
    CaptureDevice device() {
        ComPtr<IDXGIDevice> dxgi;
        CHECK(device_.As(&dxgi));
        winrt::com_ptr<IInspectable> object;
        CHECK(CreateDirect3D11DeviceFromDXGIDevice(dxgi.Get(), object.put()));
        return object.as<CaptureDevice>();
    }
    // The generators compete with the game for the GPU. Copy now, read later.
    void add(const Direct3D11CaptureFrame& frame) {
        const auto arrival = qpc();
        auto access = frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        ComPtr<ID3D11Texture2D> source;
        CHECK(access->GetInterface(IID_PPV_ARGS(&source)));
        D3D11_TEXTURE2D_DESC desc;
        source->GetDesc(&desc);
        const auto size = frame.ContentSize();
        // Lossless Scaling centers the picture on the monitor.
        const int left = (size.Width - width) / 2 + gutter, top = (size.Height - height) / 2 + offset;
        if (size.Width < width || size.Height < height || int(desc.Width) < size.Width ||
            int(desc.Height) < size.Height) {
            ++clipped;
            frame.Close();
            return;
        }
        ComPtr<ID3D11Texture2D> staging;
        if (free_.empty()) {
            desc.Width = width - gutter;
            desc.Height = rows;
            desc.Usage = D3D11_USAGE_STAGING;
            desc.BindFlags = desc.MiscFlags = 0;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            CHECK(device_->CreateTexture2D(&desc, nullptr, &staging));
        } else {
            staging = free_.back();
            free_.pop_back();
        }
        const D3D11_BOX box{UINT(left), UINT(top), 0, UINT(left + width - gutter), UINT(top + rows), 1};
        context_->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, source.Get(), 0, &box);
        context_->Flush();
        pending_.push_back({staging, frame, arrival});
    }
    void read(bool wait) {
        while (!pending_.empty()) {
            auto& copy = pending_.front();
            D3D11_MAPPED_SUBRESOURCE map{};
            const HRESULT hr =
                context_->Map(copy.texture.Get(), 0, D3D11_MAP_READ, wait ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT, &map);
            if (hr == DXGI_ERROR_WAS_STILL_DRAWING) return;
            CHECK(hr);
            const Image image{width - gutter, rows, map.RowPitch, static_cast<const unsigned char*>(map.pData)};
            unsigned frame = 0;
            const bool valid = image.decode(frame);
            const double anchor = valid ? frame : previous_, period = double(image.w - margin * 2) / step;
            const double time = anchor + std::remainder(image.phase() - anchor, period);
            const double position = std::fmod(previous_ * step, period * step);
            const bool seam = position + bar_width + step >= period * step || position < step;
            context_->Unmap(copy.texture.Get(), 0);
            // Multiplying the absolute QPC by 10^7 first overflows after about a day.
            const auto arrival = copy.arrival / frequency * 10000000 +
                                 copy.arrival % frequency * 10000000 / frequency;
            log_ << std::format("{},{},{},{},{:.5f},{}\n", copy.frame.SystemRelativeTime().count(),
                                arrival, int(valid), frame, time, int(seam));
            if (std::isfinite(time)) previous_ = time;
            ++samples;
            copy.frame.Close();
            free_.push_back(copy.texture);
            pending_.pop_front();
        }
    }
};

int run(int argc, wchar_t** argv) {
    fs::path log = L"capture.csv";
    bool external = false, launch_only = false;
    int gutter = 0, top = 0, first = 0;
    for (int i = 1; i < argc && !first; ++i) {
        const std::wstring_view key = argv[i];
        if (key == L"--external")
            external = true;
        else if (key == L"--launch-only")
            launch_only = true;
        else if (key == L"--log" && i + 1 < argc)
            log = argv[++i];
        else if (key == L"--gutter" && i + 1 < argc)
            gutter = integer(argv[++i], 0, 640);
        else if (key == L"--top" && i + 1 < argc)
            top = integer(argv[++i], 0, 720);
        else if (key == L"--launch" && i + 1 < argc)
            first = i + 1;
        else
            throw std::runtime_error("Unknown fglatency option");
    }
    require(first, "Missing --launch");
    HWND before = GetForegroundWindow();
    Probe probe(argc - first, argv + first);
    // Keep the same focus checks without creating a capture session or D3D device.
    if (launch_only) {
        require(!external, "External output requires capture");
        SetEvent(probe.ready.value);
        const auto start = qpc();
        require(activate(probe.window), "The probe did not get the focus");
        int64_t away = 0;
        while (probe.running() && qpc() - start < 20 * frequency) {
            WaitForSingleObject(probe.process.value, 25);
            if (!away && GetForegroundWindow() != probe.window) away = qpc();
        }
        const bool focused = !away || qpc() - away < frequency / 2;
        DWORD code = 1;
        GetExitCodeProcess(probe.process.value, &code);
        if (focused && before && IsWindow(before)) activate(before);
        printf("pid=%lu focused=%d probe_exit=%lu\n", probe.pid, int(focused), code);
        return code || !focused;
    }
    std::ofstream output(log);
    output.exceptions(std::ios::badbit | std::ios::failbit);
    output << "stamp_100ns,arrival_100ns,valid,frame,time,seam\n";
    Recorder recorder(output);
    recorder.gutter = gutter;
    recorder.offset = top;
    const auto device = recorder.device();

    RECT area{};
    GetClientRect(probe.window, &area);
    recorder.width = area.right;
    recorder.height = area.bottom;
    require(recorder.width - gutter >= bits * cell && recorder.height - top >= 240, "Probe area too small");
    SetEvent(probe.ready.value); // starts the warmup
    const auto start = qpc();
    require(activate(probe.window), "The probe did not get the focus");
    HWND target = probe.window;
    if (external) {
        target = nullptr;
        while (!target && probe.running() && qpc() - start < 5 * frequency) {
            Sleep(10);
            target = find(L"LosslessScaling", L"LosslessScaling.exe");
        }
        require(target != nullptr, "Lossless Scaling did not start scaling");
    }

    const auto factory = winrt::get_activation_factory<GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
    GraphicsCaptureItem item{nullptr};
    CHECK(factory->CreateForWindow(target, winrt::guid_of<GraphicsCaptureItem>(), winrt::put_abi(item)));
    const auto pool = Direct3D11CaptureFramePool::CreateFreeThreaded(
        device, winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized, 16, item.Size());
    auto signal = std::make_shared<Handle>();
    signal->value = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    const auto token = pool.FrameArrived([signal](auto const&, auto const&) noexcept { SetEvent(signal->value); });
    const auto session = pool.CreateCaptureSession(item);
    session.IsCursorCaptureEnabled(false);
    session.IsBorderRequired(false);
    session.MinUpdateInterval(winrt::Windows::Foundation::TimeSpan::zero());
    session.StartCapture();
    int64_t away = 0;
    while (probe.running() && qpc() - start < 20 * frequency) {
        WaitForSingleObject(signal->value, 4);
        while (auto frame = pool.TryGetNextFrame()) recorder.add(frame);
        recorder.read(false);
        if (!away && GetForegroundWindow() != probe.window) away = qpc();
    }
    const bool focused = !away || qpc() - away < frequency / 2; // closing the window also ends it
    recorder.read(true);
    session.Close();
    pool.FrameArrived(token);
    pool.Close();
    DWORD code = 1;
    GetExitCodeProcess(probe.process.value, &code);
    if (focused && before && IsWindow(before)) activate(before);
    printf("samples=%u clipped=%u focused=%d probe_exit=%lu\n", recorder.samples, recorder.clipped, int(focused), code);
    return code || !focused || !recorder.samples;
}
} // namespace
} // namespace lsfg

int wmain(int argc, wchar_t** argv) try {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    winrt::init_apartment();
    return lsfg::run(argc, argv);
} catch (const winrt::hresult_error& e) {
    fprintf(stderr, "fglatency: %s\n", winrt::to_string(e.message()).c_str());
    return 2;
} catch (const std::exception& e) {
    fprintf(stderr, "fglatency: %s\n", e.what());
    return 2;
}
