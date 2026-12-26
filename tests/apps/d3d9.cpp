#include "backend.hpp"
#include <d3d9.h>

namespace lsfg {
namespace {
class D3d9 final : public Backend {
    const Options& o_;
    HWND window_;
    ComPtr<IDirect3D9> api_;
    ComPtr<IDirect3D9Ex> api_ex_;
    ComPtr<IDirect3DDevice9> device_;
    ComPtr<IDirect3DDevice9Ex> device_ex_;
    D3DPRESENT_PARAMETERS params_{};
    D3DDISPLAYMODEEX mode_{};
    bool exclusive_ = false, lost_ = false;

    void configure(int w, int h) {
        params_ = {};
        params_.BackBufferWidth = w;
        params_.BackBufferHeight = h;
        params_.BackBufferCount = o_.buffers;
        params_.BackBufferFormat = D3DFMT_X8R8G8B8;
        params_.Windowed = !exclusive_;
        params_.hDeviceWindow = window_;
        params_.PresentationInterval = o_.vsync ? D3DPRESENT_INTERVAL_ONE : D3DPRESENT_INTERVAL_IMMEDIATE;
        if (o_.swap == L"discard")
            params_.SwapEffect = D3DSWAPEFFECT_DISCARD;
        else if (o_.swap == L"sequential")
            params_.SwapEffect = D3DSWAPEFFECT_FLIP;
        else if (o_.swap == L"flip_seq" && api_ex_ && !exclusive_)
            params_.SwapEffect = D3DSWAPEFFECT_FLIPEX;
        else
            throw std::runtime_error("Unsupported D3D9 swap effect");
        if (exclusive_) {
            D3DDISPLAYMODE desktop;
            CHECK(api_->GetAdapterDisplayMode(D3DADAPTER_DEFAULT, &desktop));
            require(desktop.Width == UINT(w) && desktop.Height == UINT(h), "Fullscreen must match desktop");
            params_.BackBufferFormat = desktop.Format;
            params_.FullScreen_RefreshRateInHz = desktop.RefreshRate;
            if (api_ex_) {
                mode_.Size = sizeof(mode_);
                CHECK(api_ex_->GetAdapterDisplayModeEx(D3DADAPTER_DEFAULT, &mode_, nullptr));
            }
        }
    }
    void reset() {
        HRESULT hr =
            device_ex_ ? device_ex_->ResetEx(&params_, exclusive_ ? &mode_ : nullptr) : device_->Reset(&params_);
        lost_ = hr == D3DERR_DEVICELOST;
        if (!lost_)
            check(hr, "D3D9 Reset");
    }

  public:
    D3d9(HWND window, const Options& o) : o_(o), window_(window) {
        require(o.format == L"bgra8" && !o.waitable, "D3D9 requires bgra8 and no waitable object");
        if (o.api == L"d3d9ex") {
            CHECK(Direct3DCreate9Ex(D3D_SDK_VERSION, &api_ex_));
            api_ = api_ex_;
        } else
            api_.Attach(Direct3DCreate9(D3D_SDK_VERSION));
        require(api_ != nullptr, "D3D9 unavailable");
        configure(o.w, o.h);
        constexpr DWORD flags = D3DCREATE_HARDWARE_VERTEXPROCESSING;
        if (api_ex_) {
            CHECK(api_ex_->CreateDeviceEx(0, D3DDEVTYPE_HAL, window, flags, &params_, nullptr, &device_ex_));
            device_ = device_ex_;
        } else
            CHECK(api_->CreateDevice(0, D3DDEVTYPE_HAL, window, flags, &params_, &device_));
    }
    void resize(int w, int h) override {
        configure(w, h);
        reset();
    }
    bool fullscreen(bool on) override {
        exclusive_ = on;
        return false;
    }
    void draw(const Scene& rects) override {
        if (lost_) {
            HRESULT status = device_->TestCooperativeLevel();
            if (status == D3DERR_DEVICELOST)
                return;
            if (status != D3DERR_DEVICENOTRESET)
                check(status, "TestCooperativeLevel");
            reset();
            if (lost_)
                return;
        }
        CHECK(device_->BeginScene());
        for (int p = passes(o_.load, rects[0].w, rects[0].h); p > 0; --p)
            for (auto r : rects) {
                D3DRECT clip{r.x, r.y, r.x + r.w, r.y + r.h};
                CHECK(device_->Clear(1, &clip, D3DCLEAR_TARGET, 0xff000000 | r.rgb, 1.f, 0));
            }
        CHECK(device_->EndScene());
    }
    bool present() override {
        if (lost_)
            return false;
        auto hr = device_ex_ ? device_ex_->PresentEx(nullptr, nullptr, nullptr, nullptr, 0)
                             : device_->Present(nullptr, nullptr, nullptr, nullptr);
        if (hr == D3DERR_DEVICELOST || hr == S_PRESENT_MODE_CHANGED) {
            lost_ = true;
            return false;
        }
        check(hr, "D3D9 Present");
        return hr != S_PRESENT_OCCLUDED;
    }
};
} // namespace
std::unique_ptr<Backend> make_d3d9(HWND window, const Options& o) {
    return std::make_unique<D3d9>(window, o);
}
} // namespace lsfg
