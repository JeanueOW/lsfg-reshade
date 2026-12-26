#include "common.hpp"
#include <addon/config.hpp>
#include <MinHook.h>
#include <dwmapi.h>
#include <mutex>
#include <thread>
namespace lsfg {
HMODULE HookManager::system(const wchar_t* name) noexcept {
    wchar_t path[MAX_PATH]{};
    if (!GetSystemDirectoryW(path, MAX_PATH) || wcscat_s(path, L"\\") || wcscat_s(path, name)) return nullptr;
    HMODULE module = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN, path, &module)) return module;
    return LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
}
void* HookManager::method(HMODULE module, void* object, unsigned index) noexcept {
    if (!module || !object) return nullptr;
    auto base = reinterpret_cast<uintptr_t>(module);
    auto field = *static_cast<void***>(object) + index;
    auto header = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    auto length = header->OptionalHeader.SizeOfImage;
    if (reinterpret_cast<uintptr_t>(*field) - base < length) return *field;
    auto offset = reinterpret_cast<uintptr_t>(field) - base;
    if (offset > length - sizeof(void*)) return nullptr;
    wchar_t path[MAX_PATH]{};
    if (!GetModuleFileNameW(module, path, MAX_PATH)) return nullptr;
    HANDLE file =
        CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return nullptr;
    HANDLE map = CreateFileMappingW(file, nullptr, PAGE_READONLY | SEC_IMAGE_NO_EXECUTE, 0, 0, nullptr);
    CloseHandle(file);
    if (!map) return nullptr;
    auto view = static_cast<const BYTE*>(MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0));
    CloseHandle(map);
    if (!view) return nullptr;
    auto rva = *reinterpret_cast<const uintptr_t*>(view + offset) - header->OptionalHeader.ImageBase;
    UnmapViewOfFile(view);
    return rva < length ? reinterpret_cast<void*>(base + rva) : nullptr;
}
bool HookManager::queue(void* address, void* detour, void** trampoline) noexcept {
    static auto init = MH_Initialize();
    return init == MH_OK && address && MH_CreateHook(address, detour, trampoline) == MH_OK &&
           MH_QueueEnableHook(address) == MH_OK;
}
bool HookManager::apply() noexcept {
    return MH_ApplyQueued() == MH_OK;
}

// Drivers can layer Vulkan or OpenGL presentation on a DXGI swap chain, which
// would otherwise ask us to take over our own hidden window.
static constexpr wchar_t shadow_mark[] = L"Lsfg.Shadow";
bool eligible(HWND hwnd, const char* api) noexcept {
    if (GetPropW(hwnd, shadow_mark)) return false;
    stats.api = api;
    auto cfg = settings();
    DWORD pid = 0;
    RECT r{};
    GetWindowThreadProcessId(hwnd, &pid);
    auto parent = GetAncestor(hwnd, GA_ROOT);
    RECT root{};
    if (!cfg || cfg->presentation == Presentation::None)
        report("Disabled in the settings");
    else if (!cfg->pack)
        report(cfg->status.reason, cfg->status.hr);
    else if (!hwnd || pid != GetCurrentProcessId() || !GetClientRect(hwnd, &r) || r.right < 320 || r.bottom < 240)
        report("Invalid or small window");
    else if (parent != hwnd && (!GetClientRect(parent, &root) || root.right > r.right || root.bottom > r.bottom))
        report("Child window does not cover its parent");
    else
        return true;
    return false;
}

static bool cover(HWND hwnd, const RECT& r, UINT flags) noexcept {
    return SetWindowPos(hwnd, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top,
                        SWP_FRAMECHANGED | SWP_NOACTIVATE | flags) != FALSE;
}
struct Borderless::Mode {
    HWND hwnd{};
    wchar_t device[CCHDEVICENAME]{};
    DWORD refresh{};
    DEVMODEW selected{};
    RECT bounds{};
    std::recursive_timed_mutex mutex;
    std::atomic<bool> stop{};
    bool active{}, changing{};

    static BOOL CALLBACK locate(HMONITOR monitor, HDC, LPRECT rect, LPARAM data) noexcept {
        auto& self = *reinterpret_cast<Mode*>(data);
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(monitor, &info) || wcscmp(info.szDevice, self.device)) return TRUE;
        self.bounds = *rect;
        return FALSE;
    }
    bool apply(DEVMODEW mode) noexcept {
        if (ChangeDisplaySettingsExW(device, &mode, nullptr, CDS_FULLSCREEN, nullptr) != DISP_CHANGE_SUCCESSFUL)
            return false;
        if (stop) {
            reset();
            return false;
        }
        active = true;
        selected = mode;
        // Display handles and coordinates may both change during the switch.
        EnumDisplayMonitors(nullptr, nullptr, locate, reinterpret_cast<LPARAM>(this));
        return true;
    }
    bool reset() const noexcept {
        return ChangeDisplaySettingsExW(device, nullptr, nullptr, 0, nullptr) == DISP_CHANGE_SUCCESSFUL;
    }
    void watch() noexcept {
        SetThreadDpiAwarenessContext(GetWindowDpiAwarenessContext(hwnd));
        while (!stop) {
            Sleep(100);
            std::unique_lock lock(mutex, std::try_to_lock);
            if (!lock || stop) continue;
            if (!IsWindow(hwnd)) {
                if (active) reset();
                active = false;
                return;
            }
            if (testing) continue;
            DWORD pid{};
            if (!GetWindowThreadProcessId(GetForegroundWindow(), &pid)) continue;
            if (pid != GetCurrentProcessId()) {
                if (active && reset()) {
                    active = false;
                    if (!stop) ShowWindowAsync(hwnd, SW_MINIMIZE);
                }
            } else if (!active && !IsIconic(hwnd) && apply(selected) && !stop)
                cover(hwnd, bounds, SWP_ASYNCWINDOWPOS);
        }
    }
};
void Borderless::restore() noexcept {
    if (auto mode = std::exchange(mode_, {})) {
        mode->stop = true;
        // A display change can itself be waiting for the caller's window procedure.
        std::unique_lock lock(mode->mutex, std::chrono::seconds(1));
        if (!lock || mode->active) mode->reset();
    }
}
void Borderless::resize(RECT& monitor, const wchar_t* device, UINT width, UINT height) noexcept try {
    if ((testing && !testing->mode) || !width || !height) return;
    if (mode_ && wcscmp(mode_->device, device)) restore();
    auto mode = mode_;
    std::unique_lock<std::recursive_timed_mutex> lock;
    if (mode) {
        lock = std::unique_lock(mode->mutex, std::chrono::seconds(1));
        if (!lock || mode->changing || mode->stop) return;
    }
    DEVMODEW current{};
    current.dmSize = sizeof(current);
    if (!EnumDisplaySettingsExW(device, ENUM_CURRENT_SETTINGS, &current, 0)) return;
    if (current.dmPelsWidth == width && current.dmPelsHeight == height) {
        if (mode && !mode->active) restore();
        return;
    }
    const DWORD limit = mode ? mode->refresh : current.dmDisplayFrequency;
    DEVMODEW best{}, candidate{};
    candidate.dmSize = sizeof(candidate);
    for (DWORD i = 0; EnumDisplaySettingsExW(device, i, &candidate, 0); ++i) {
        if (candidate.dmPelsWidth != width || candidate.dmPelsHeight != height || candidate.dmBitsPerPel != 32 ||
            (candidate.dmDisplayFlags & DM_INTERLACED))
            continue;
        const DWORD hz = candidate.dmDisplayFrequency, chosen = best.dmDisplayFrequency;
        if (!best.dmSize || (chosen > limit ? hz < chosen : hz <= limit && hz > chosen)) best = candidate;
    }
    if (!best.dmSize) return;
    const bool first = !mode;
    if (first) {
        mode = std::make_shared<Mode>();
        mode->hwnd = hwnd_;
        wcscpy_s(mode->device, device);
        mode->refresh = limit;
        mode->bounds = monitor;
        lock = std::unique_lock(mode->mutex);
        mode_ = mode;
    } else if (!mode->active) {
        mode->selected = best;
        return;
    }
    // WM_DISPLAYCHANGE may cause a nested Reset or leave during the switch.
    mode->changing = true;
    const bool changed = mode->apply(best);
    mode->changing = false;
    if (!changed) {
        if (first && mode_ == mode) mode_.reset();
        return;
    }
    if (first) std::thread([mode] { mode->watch(); }).detach();
    monitor = mode->bounds;
} catch (...) {
    restore();
}
static constexpr LONG_PTR frame = WS_OVERLAPPEDWINDOW | WS_POPUP, edges = WS_EX_CLIENTEDGE | WS_EX_WINDOWEDGE;
bool Borderless::enter(HWND hwnd, RECT monitor, const wchar_t* device, UINT width, UINT height) noexcept {
    const auto style = GetWindowLongPtrW(hwnd, GWL_STYLE), extended = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    RECT now{};
    const bool again = hwnd_ == hwnd;
    if (!again) {
        placement_.length = sizeof(placement_);
        if (!GetWindowPlacement(hwnd, &placement_)) return false;
        hwnd_ = hwnd;
        style_ = style & frame;
        extended_ = extended & edges;
    }
    resize(monitor, device, width, height);
    if (hwnd_ != hwnd) return true;
    if (again && (style & frame) == WS_POPUP && GetWindowRect(hwnd, &now) && EqualRect(&now, &monitor))
        return true;
    SetWindowLongPtrW(hwnd, GWL_STYLE, (style & ~frame) | WS_POPUP);
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, extended & ~edges);
    return cover(hwnd, monitor, 0);
}
void Borderless::leave(bool restore_position) noexcept {
    const auto hwnd = std::exchange(hwnd_, nullptr);
    restore();
    if (!hwnd || !IsWindow(hwnd)) return;
    // The game may have shown or disabled the window since, so only touch what enter has changed.
    if (const auto style = GetWindowLongPtrW(hwnd, GWL_STYLE); (style & frame) == WS_POPUP) {
        SetWindowLongPtrW(hwnd, GWL_STYLE, (style & ~frame) | style_);
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, GetWindowLongPtrW(hwnd, GWL_EXSTYLE) | extended_);
    }
    if (restore_position) SetWindowPlacement(hwnd, &placement_);
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                 SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
}
Borderless::Borderless(Borderless&& o) noexcept
    : mode_(std::move(o.mode_)), hwnd_(std::exchange(o.hwnd_, nullptr)), style_(o.style_), extended_(o.extended_),
      placement_(o.placement_) {}
Borderless& Borderless::operator=(Borderless o) noexcept {
    std::swap(mode_, o.mode_);
    std::swap(hwnd_, o.hwnd_);
    std::swap(style_, o.style_);
    std::swap(extended_, o.extended_);
    std::swap(placement_, o.placement_);
    return *this;
}

struct ShadowWindow::State {
    HWND real{};
    UINT width{}, height{};
    std::atomic<HWND> shadow{};
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ~State() {
        if (ready) CloseHandle(ready);
        if (stop) CloseHandle(stop);
        if (done) CloseHandle(done);
    }
    void pump() noexcept {
        SetThreadDpiAwarenessContext(GetWindowDpiAwarenessContext(real));
        RECT r{};
        GetClientRect(real, &r);
        MapWindowPoints(real, nullptr, reinterpret_cast<POINT*>(&r), 2);
        if (width) r.right = r.left + static_cast<LONG>(width);
        if (height) r.bottom = r.top + static_cast<LONG>(height);
        HWND w = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"", WS_POPUP, r.left, r.top,
                                 r.right - r.left, r.bottom - r.top, nullptr, nullptr, GetModuleHandleW(nullptr),
                                 nullptr);
        if (w) SetPropW(w, shadow_mark, reinterpret_cast<HANDLE>(1));
        // Below all other windows, so that it cannot catch the mouse either.
        const BOOL cloaked = TRUE;
        if (w && width && SUCCEEDED(DwmSetWindowAttribute(w, DWMWA_CLOAK, &cloaked, sizeof(cloaked))))
            SetWindowPos(w, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        shadow = w;
        SetEvent(ready);
        while (w && MsgWaitForMultipleObjects(1, &stop, FALSE, 100, QS_ALLINPUT) != WAIT_OBJECT_0) {
            MSG m;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
        }
        if (w) {
            RemovePropW(w, shadow_mark);
            DestroyWindow(w);
        }
        SetEvent(done);
    }
};
bool ShadowWindow::create(HWND real, UINT width, UINT height) noexcept try {
    auto s = std::make_shared<State>();
    if (!s->ready || !s->stop || !s->done) return false;
    s->real = real;
    s->width = width;
    s->height = height;
    std::thread([s] { s->pump(); }).detach();
    state_ = s;
    if (WaitForSingleObject(s->ready, 2000) != WAIT_OBJECT_0 || !get()) return false;
    if (!width && !height) sync();
    return true;
} catch (...) {
    return false;
}
HWND ShadowWindow::get() const noexcept {
    return state_ ? state_->shadow.load() : nullptr;
}
void ShadowWindow::sync() noexcept {
    if (!state_) return;
    RECT area{};
    if (!GetClientRect(state_->real, &area)) return;
    MapWindowPoints(state_->real, nullptr, reinterpret_cast<POINT*>(&area), 2);
    if (!EqualRect(&area, &last_) && !IsRectEmpty(&area) &&
        SetWindowPos(get(), nullptr, area.left, area.top, area.right - area.left, area.bottom - area.top,
                     SWP_NOACTIVATE | SWP_NOZORDER | SWP_ASYNCWINDOWPOS))
        last_ = area;
}
ShadowWindow::~ShadowWindow() {
    if (state_) {
        SetEvent(state_->stop);
        WaitForSingleObject(state_->done, 2000);
    }
}
} // namespace lsfg
