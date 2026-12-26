#include "measure.hpp"
#include <d3d11.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <fstream>
#include <wincodec.h>
#include <filesystem>
#include <memory>

namespace lsfg {
namespace {
using namespace winrt::Windows::Graphics;
using namespace winrt::Windows::Graphics::Capture;
namespace fs = std::filesystem;

bool probe_window(HWND hwnd, DWORD pid) {
    wchar_t name[128]{};
    DWORD owner = 0;
    GetWindowThreadProcessId(hwnd, &owner);
    return pid && pid == owner && GetClassNameW(hwnd, name, 128) && std::wstring_view(name) == window_class;
}

struct Child {
    Handle process, ready;
    DWORD pid = 0;
    HWND hwnd = nullptr;
    ~Child() {
        if (process.value && WaitForSingleObject(process.value, 0) == WAIT_TIMEOUT) {
            if (probe_window(hwnd, pid))
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
            SetEvent(ready.value);
            if (WaitForSingleObject(process.value, 1000) == WAIT_TIMEOUT) {
                TerminateProcess(process.value, 3);
                WaitForSingleObject(process.value, 1000);
            }
        }
    }
    void launch(int count, wchar_t** args) {
        auto path = fs::absolute(args[0]);
        require(path.filename() == L"fgprobe.exe", "Launch expects fgprobe.exe");
        auto event_name = std::format(L"Local\\FgProbeReady-{}-{}", GetCurrentProcessId(), qpc());
        ready.value = CreateEventW(nullptr, TRUE, FALSE, event_name.c_str());
        require(ready.value != nullptr, "CreateEvent failed");
        std::wstring command = L"\"" + path.wstring() + L"\" --ready " + event_name;
        for (int i = 1; i < count; ++i) {
            std::wstring arg = args[i];
            require(arg.find(L'"') == arg.npos && arg != L"--ready", "Invalid probe argument");
            command += L" \"" + arg + L"\"";
        }
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        require(CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                               path.parent_path().c_str(), &si, &pi) != FALSE,
                "Cannot launch probe");
        CloseHandle(pi.hThread);
        process.value = pi.hProcess;
        pid = pi.dwProcessId;
        auto deadline = qpc() + frequency * 5;
        do {
            EnumWindows(
                [](HWND window, LPARAM arg) noexcept -> BOOL {
                    auto child = reinterpret_cast<Child*>(arg);
                    if (probe_window(window, child->pid) && IsWindowVisible(window)) {
                        child->hwnd = window;
                        return FALSE;
                    }
                    return TRUE;
                },
                reinterpret_cast<LPARAM>(this));
            if (hwnd)
                return;
        } while (WaitForSingleObject(process.value, 10) == WAIT_TIMEOUT && qpc() < deadline);
        throw std::runtime_error("Probe window unavailable");
    }
    void attach(HWND window) {
        hwnd = window;
        GetWindowThreadProcessId(hwnd, &pid);
        require(probe_window(hwnd, pid), "Only an fgprobe window can be captured");
        Handle target;
        target.value = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        wchar_t path[32768];
        DWORD length = 32768;
        require(target.value && QueryFullProcessImageNameW(target.value, 0, path, &length) &&
                    fs::path(path).filename() == L"fgprobe.exe",
                "Unexpected capture process");
    }
};

void save_png(const fs::path& path, UINT width, UINT height, D3D11_MAPPED_SUBRESOURCE map) {
    ComPtr<IWICImagingFactory> factory;
    CHECK(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory)));
    ComPtr<IWICStream> stream;
    CHECK(factory->CreateStream(&stream));
    CHECK(stream->InitializeFromFilename(path.c_str(),GENERIC_WRITE));
    ComPtr<IWICBitmapEncoder> encoder;
    CHECK(factory->CreateEncoder(GUID_ContainerFormatPng,nullptr,&encoder));
    CHECK(encoder->Initialize(stream.Get(),WICBitmapEncoderNoCache));
    ComPtr<IWICBitmapFrameEncode> frame;
    CHECK(encoder->CreateNewFrame(&frame,nullptr));
    CHECK(frame->Initialize(nullptr));
    CHECK(frame->SetSize(width,height));
    auto format = GUID_WICPixelFormat32bppBGRA;
    CHECK(frame->SetPixelFormat(&format));
    require(format == GUID_WICPixelFormat32bppBGRA,"PNG format unsupported");
    CHECK(frame->WritePixels(height,map.RowPitch,map.RowPitch*height,static_cast<BYTE*>(map.pData)));
    CHECK(frame->Commit());
    CHECK(encoder->Commit());
}

class Reader {
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<ID3D11Texture2D> staging_;
    SizeInt32 size_{};

  public:
    winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice create() {
        CHECK(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                nullptr, 0, D3D11_SDK_VERSION, &device_, nullptr, &context_));
        ComPtr<IDXGIDevice> dx;
        CHECK(device_.As(&dx));
        winrt::com_ptr<IInspectable> inspectable;
        CHECK(CreateDirect3D11DeviceFromDXGIDevice(dx.Get(), inspectable.put()));
        return inspectable.as<winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice>();
    }
    Analysis::Sample measure(const Direct3D11CaptureFrame& frame, Analysis& analysis, int64_t stamp, int gutter,
                             HWND window, int top, const fs::path& snapshot) {
        auto access = frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        ComPtr<ID3D11Texture2D> source;
        CHECK(access->GetInterface(IID_PPV_ARGS(&source)));
        D3D11_TEXTURE2D_DESC desc;
        source->GetDesc(&desc);
        auto size = frame.ContentSize();
        if (desc.Width < UINT(size.Width) || desc.Height < UINT(size.Height)) {
            Analysis::Sample clipped;
            clipped.kind = "clipped";
            return clipped;
        }
        desc.Width = size.Width;
        desc.Height = size.Height;
        if (!staging_ || size_ != size) {
            desc.Usage = D3D11_USAGE_STAGING;
            desc.BindFlags = 0;
            desc.MiscFlags = 0;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            CHECK(device_->CreateTexture2D(&desc, nullptr, staging_.ReleaseAndGetAddressOf()));
            size_ = size;
        }
        D3D11_BOX box{0, 0, 0, desc.Width, desc.Height, 1};
        context_->CopySubresourceRegion(staging_.Get(), 0, 0, 0, 0, source.Get(), 0, &box);
        D3D11_MAPPED_SUBRESOURCE map{};
        CHECK(context_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &map));
        if (!snapshot.empty()) save_png(snapshot, desc.Width, desc.Height, map);
        Image image{size.Width - gutter, size.Height - top, map.RowPitch,
                    static_cast<unsigned char*>(map.pData) + 4 * gutter + top * map.RowPitch};
        auto transition = reinterpret_cast<uintptr_t>(GetPropW(window, transition_property));
        auto sample = analysis.observe(image, stamp, transition);
        context_->Unmap(staging_.Get(), 0);
        return sample;
    }
};

int run(int argc, wchar_t** argv) {
    Child child;
    Criteria criteria;
    fs::path log = L"verify.csv";
    fs::path probe_log, snapshot;
    double seconds = 20;
    int gutter = 0, top = 0;
    bool launched = false;
    HWND attach = nullptr;
    for (int i = 1; i < argc; ++i) {
        std::wstring_view key = argv[i];
        if (key == L"--allow-generated") {
            criteria.allow = true;
            continue;
        }
        if (key == L"--switching") {
            criteria.switching = true;
            criteria.allow = true;
            continue;
        }
        if (key == L"--hdr") {
            criteria.sdr = false;
            continue;
        }
        if (key == L"--variable") {
            criteria.variable = true;
            continue;
        }
        require(++i < argc, "Missing option value");
        auto v = argv[i];
        if (key == L"--launch") {
            require(!attach, "Choose --launch or --hwnd");
            for (int j = i + 1; j + 1 < argc; ++j)
                if (std::wstring_view(argv[j]) == L"--log")
                    probe_log = fs::absolute(v).parent_path() / argv[j + 1];
            child.launch(argc - i, argv + i);
            launched = true;
            break;
        }
        if (key == L"--hwnd") {
            wchar_t* end;
            auto id = wcstoull(v, &end, 0);
            require(!*end && id && id <= UINTPTR_MAX, "Invalid window handle");
            attach = reinterpret_cast<HWND>(static_cast<uintptr_t>(id));
        } else if (key == L"--gutter")
            gutter = integer(v, 0, 640);
        else if (key == L"--log")
            log = v;
        else if (key == L"--top")
            top = integer(v, 0, 128);
        else if (key == L"--snapshot")
            snapshot = v;
        else if (key == L"--fps")
            criteria.fps = number(v, 1, 1000);
        else if (key == L"--multiplier")
            criteria.multiplier = number(v, 1, 20);
        else if (key == L"--target-fps")
            criteria.target = number(v, 1, 1000);
        else if (key == L"--seconds")
            seconds = number(v, 1, 20);
        else
            throw std::runtime_error("Unknown fgverify option");
    }
    if (!launched)
        child.attach(attach);
    std::ofstream output(log);
    output.exceptions(std::ios::badbit | std::ios::failbit);
    output << "timestamp_100ns,width,height,barcode_valid,frame,content_time,pixel_errors,kind\n";
    Analysis analysis(criteria);
    Reader reader;
    auto device = reader.create();
    auto factory = winrt::get_activation_factory<GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
    GraphicsCaptureItem item{nullptr};
    CHECK(factory->CreateForWindow(child.hwnd, winrt::guid_of<GraphicsCaptureItem>(), winrt::put_abi(item)));
    // Reserve enough room for windowed resize without truncating the first larger frame.
    auto size = item.Size();
    size.Width = std::max(size.Width, 1280);
    size.Height = std::max(size.Height, 720);
    constexpr auto format = winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized;
    auto pool = Direct3D11CaptureFramePool::CreateFreeThreaded(device, format, 4, size);
    auto signal = std::make_shared<Handle>();
    signal->value = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    require(signal->value != nullptr, "Capture event creation failed");
    auto token = pool.FrameArrived([signal](auto const&, auto const&) noexcept { SetEvent(signal->value); });
    auto session = pool.CreateCaptureSession(item);
    session.IsCursorCaptureEnabled(false);
    session.IsBorderRequired(false);
    session.MinUpdateInterval(winrt::Windows::Foundation::TimeSpan::zero());
    session.StartCapture();
    if (launched)
        SetEvent(child.ready.value);
    auto capture_at = qpc() + 6 * frequency;
    bool saved = false;
    auto end = qpc() + static_cast<int64_t>(frequency * seconds);
    while (qpc() < end && probe_window(child.hwnd, child.pid)) {
        WaitForSingleObject(signal->value, 50);
        while (qpc() < end) {
            auto frame = pool.TryGetNextFrame();
            if (!frame)
                break;
            auto stamp = frame.SystemRelativeTime().count();
            auto actual = frame.ContentSize();
            Analysis::Sample s;
            if (actual.Width < bits * cell + gutter || actual.Height < 240 + top)
                s.kind = "hidden";
            else if (actual.Width > size.Width || actual.Height > size.Height) {
                size = actual;
                frame.Close();
                pool.Recreate(device, format, 4, size);
                s.kind = "resize";
            } else {
                bool save = !snapshot.empty() && !saved && qpc() >= capture_at;
                s = reader.measure(frame, analysis, stamp, gutter, child.hwnd, top, save ? snapshot : fs::path{});
                if (save) saved = true;
            }
            output << std::format("{},{},{},{},{},{:.6f},{},{}\n", stamp, actual.Width, actual.Height,
                                  int(s.valid), s.frame, s.time, s.errors, s.kind);
        }
    }
    session.Close();
    pool.FrameArrived(token);
    pool.Close();
    output.close();
    if (launched) {
        DWORD code = 0;
        require(WaitForSingleObject(child.process.value, 1500) == WAIT_OBJECT_0 &&
                    GetExitCodeProcess(child.process.value, &code) && code == 0,
                "Probe failed or timed out");
    }
    if (!snapshot.empty()) return saved ? 0 : 1;
    bool complete = true, confirmed = false;
    if (!probe_log.empty()) {
        std::ifstream input(probe_log);
        std::string row;
        require(bool(std::getline(input, row)), "Probe log missing");
        std::vector<double> before, latency;
        while (std::getline(input, row)) {
            unsigned frame;
            long long begin, present, end_qpc, hz;
            require(sscanf_s(row.c_str(), "%u,%lld,%lld,%lld,%lld", &frame, &begin, &present, &end_qpc, &hz) == 5 &&
                    frame == before.size() + 1 && begin <= present && present <= end_qpc && hz > 0, "Invalid probe log");
            before.push_back(present * 1000.0 / hz);
        }
        const auto &gaps = analysis.passthrough_checks(), &drops = analysis.drop_checks();
        if (!gaps.empty() || !drops.empty()) {
            wchar_t trace[4096]{};
            auto length = GetEnvironmentVariableW(L"LSFG_RESHADE_TRACE",trace,4096);
            require(length && length < 4096,"Missing trace for passthrough confirmation");
            std::ifstream records{fs::path(trace)};
            std::vector<double> direct, dropped;
            while (std::getline(records,row)) {
                const bool drop = row.find(",dropped,") != row.npos;
                if (!drop && row.find(",direct,") == row.npos) continue;
                size_t pos = 0;
                for (int i=0; i<6; ++i) pos = row.find(',',pos)+1;
                (drop ? dropped : direct).push_back(std::stod(row.substr(pos)));
            }
            // Looks for an event between the presents of two frames.
            const auto happened = [&](const std::vector<double>& events, unsigned first, unsigned last) {
                require(first > 0 && first <= before.size(),"Invalid transition frame");
                auto lower = before[first-1];
                auto upper = last <= before.size() ? before[last-1] : lower+100;
                return std::any_of(events.begin(),events.end(),[&](double when) {
                    return when >= lower && when < upper;
                });
            };
            // One of the two frames around the gap bypassed the generator.
            for (unsigned frame : gaps)
                require(happened(direct,std::max(frame,2u)-1,frame+1),"Missing interpolated output after transition");
            for (unsigned frame : drops)
                require(happened(dropped,frame,frame+3),"Frame lost after transition");
            printf("confirmed_direct=%zu confirmed_drops=%zu\n",gaps.size(),drops.size());
            confirmed = true;
        }
        for (auto [frame, stamp] : analysis.stamps) {
            require(frame && frame <= before.size(), "Barcode outside probe log");
            latency.push_back(stamp / 1e4 - before[frame - 1]);
        }
        // While switching, run_probe.ps1 counts the presents in the trace instead.
        if (!criteria.target && !criteria.switching && criteria.multiplier == floor(criteria.multiplier))
            complete = latency.size() + analysis.hidden() == before.size();
        if (!latency.empty()) {
            std::sort(latency.begin(), latency.end());
            double sum = 0;
            for (double t : latency) sum += t;
            size_t n = latency.size();
            printf("latency_ms n=%zu avg=%.3f median=%.3f p95=%.3f inputs=%zu\n", n, sum / n,
                (latency[(n-1)/2] + latency[n/2]) / 2, latency[(95*n-1)/100], before.size());
        }
    }
    return analysis.summary(true,confirmed) && complete ? 0 : 1;
}
} // namespace
} // namespace lsfg
int wmain(int argc, wchar_t** argv) try {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    winrt::init_apartment();
    return lsfg::run(argc, argv);
} catch (const winrt::hresult_error& e) {
    fprintf(stderr, "fgverify: %s\n", winrt::to_string(e.message()).c_str());
    return 2;
} catch (const std::exception& e) {
    fprintf(stderr, "fgverify: %s\n", e.what());
    return 2;
}
