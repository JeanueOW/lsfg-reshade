# 架构规格

## 1. 总体思路："接管"呈现

同一个窗口不能同时挂两个 flip-model 交换链，而额外的叠加层会引入合成延迟。所以采用接管：

- 游戏自己的交换链改为呈现到一个**隐藏的影子窗口**，游戏毫无察觉，照常渲染和 Present。
- 游戏**真正的窗口**交给我们自己的 DXGI flip-model 交换链（下称"输出交换链"），由我们的引擎线程呈现真实帧和生成帧。

原型验证结果如下。D3D9、D3D11、D3D12、OpenGL、Vulkan 下该方案均成立；隐藏窗口上的 Present 不会被阻塞（sync=0 时 0.15–0.47 ms），HDR10 色彩空间可用，帧延迟等待对象正常触发。

```
游戏线程                               引擎的计算线程                    引擎的显示线程
Present()
 ├ 拷贝后备缓冲 → 共享纹理槽，
 │   signal 栅栏，队列等闸门 ────────►  光流紧跟在拷贝后面执行
 ├ 影子交换链 Present(0)                记录到达时刻，排出计划
 └ 回压 / 对齐 / 限帧                   逐个生成 ─────────────────────►  写入输出后备缓冲，打开闸门
                                                                         等到预定时刻 → Present
```

帧生成关闭时，引擎走**直通**：收到真实帧立刻呈现。运行中开关帧生成，只在直通与生成之间切换，不重建交换链。

## 2. 模块

### 2.1 core（D3D11，不依赖 ReShade）

```cpp
namespace lsfg {
enum class Algorithm { Lsfg4, Lsfg3Balanced, Lsfg3Performance };
enum class InputEncoding { Sdr, ScRgbHdr, ScRgbSdrRange };   // 对应 (A,H) = (0,0) / (0,1) / (1,0)

struct GeneratorDesc {
    uint32_t width, height;
    DXGI_FORMAT color_format;        // color[] / out[] 的格式：RGBA8、RGB10A2、RGBA16F
    InputEncoding encoding;
    Algorithm algorithm;
    float flow_scale;                // 0.25 – 1.0
    bool  ui_detection;
    float ui_threshold;              // 仅 LSFG3，默认 0.5
};

class ShaderPack;                    // 从 Lossless.dll 读取并校验着色器
class FrameGenerator {               // 抽象接口，LSFG4 与 LSFG3 各一个实现
    virtual void push_frame(ID3D11ShaderResourceView* input) = 0;                 // Prep + Flow/UI
    virtual ID3D11ShaderResourceView* generate(float t, float tolerance) = 0;     // 见 01 文档 A.7 / B.7
    virtual void reset() = 0;        // 丢弃历史；之后至少要 push 两帧才能 generate
    virtual bool ready() const = 0;
};
}
```

上面是接口示意，实际实现遵循以下约束。错误用返回值或 `HRESULT` 表达并带可读原因；core 不碰线程、窗口和交换链；接受的 `ID3D11DeviceContext*` 归引擎独占，不需要保存/恢复状态。

`ShaderPack`：用 `LoadLibraryExW(path, nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE)` 加载（x86 进程读 x64 DLL 也可行），取出 `RT_RCDATA` 后立即 `FreeLibrary`，不长期占用文件。按 01 文档 C 节校验。

每次 `AddonInit` 确定一次 DLL 路径。先用插件模块的绝对路径找同目录的 `Lossless.dll`。存在本地文件时只验证这一份，便于固定版本。缺少本地文件时，`src/addon/steam.cpp` 只读查询 Steam 应用 993090 的卸载记录（32 位和 64 位视图），再查询当前用户和机器的 Steam 根目录，依次检查默认库和 `steamapps/libraryfolders.vdf` 列出的库。只接受绝对路径，不搜索工作目录、`PATH` 或旧的 `DllPath` 设置。插件无需启动 Steam 或 LS。

DLL 以数据和图像资源映射，读取着色器后解除映射。在“详细信息”里可查看路径和文件版本。缺失或不符时不接管，界面显示错误与候选路径，补齐或换好 DLL 后重启游戏生效。

### 2.2 present

`Session` 是 API 钩子与引擎之间**唯一的接口**，每个被接管的 HWND 至多一个，由游戏线程创建和销毁。各 API 后端只依赖它，它与图形 API 无关，线程约束写在头文件里。

每次 Present 在游戏线程上的流程：

1. `begin_frame(SurfaceDesc)`：返回一个可写槽位（序号、代号、共享纹理、栅栏、闸门、完成时应写入的值）。`SurfaceDesc` 含尺寸、格式、色彩空间、是否需要交换 R/B；与上一帧不同时换新一代。引擎不可用时返回空槽位。
2. API 后端把后备缓冲拷进槽位并发出完成信号，有三种方式：
   - `Fence`：共享栅栏（D3D11.4、D3D12、Vulkan、OpenGL）。`hold` 为真时，再让队列等这个槽位的闸门到达同一个值。
   - `Keyed`：键控互斥体（不支持栅栏的 D3D11 设备）。
   - `Legacy`：由引擎线程轮询的"是否完成"回调（D3D9、D3D10）。
3. `submit(...)`：附带本次 Present 的同步间隔、标志与 HDR 元数据。
4. 调用方呈现影子交换链后，调用 `throttle()`。

尺寸、格式、色彩空间、HDR 元数据都**随帧传递**，引擎处理到该帧时才应用到输出交换链，不需要跨线程的 resize 命令。

内部组成：

- `Engine`：两个线程，各用一个 D3D11 设备。`engine.cpp` 是计算线程，负责收帧、光流、生成和排计划。`output.cpp` 是显示线程，负责写输出后备缓冲和按时 Present。同一设备上的命令严格按顺序执行，写后备缓冲会排在前面所有光流之后；分成两个设备，GPU 就能让这次小拷贝先执行。
- 帧环：4 个共享纹理槽，状态 `Free → Writing → Ready → InUse → Retired`。`Retired` 的槽要等 GPU 用完才能再写。没有空槽时 `begin_frame` 最多等 100 ms，不覆盖已提交的帧。
- `Pacer` 和 `Throttle`：纯逻辑，可单测，不含任何 Win32/D3D 调用。规则见 03 文档。
- `Cost`：保留最近 16 次耗时，取第二大、中位数或第二小，单次异常不影响结果。

**生成器在后台线程创建**（只调用 `ID3D11Device` 的方法，它是线程安全的），完成后由计算线程换上；期间沿用旧生成器或直通。需要用到上下文的清空操作留给计算线程在首次使用前执行。切换算法、光流比例时，画面停顿不得超过 2 个真实帧间隔。

驱动在 `CreateComputeShader` 里就同步编译完，首次 `Dispatch` 不会再卡。NVIDIA 按可执行文件名缓存结果：某个游戏第一次使用时要编译 1.5 秒（LSFG4）、1.2 秒（3.1）或 0.4 秒（3.1 性能版），之后只要约 20 ms。因为在后台线程上，玩家只会看到头一两秒没有插帧，不需要另做预热。

#### GPU 上的先后顺序

游戏跑满 GPU 时，简单的做法会多出几毫秒延迟：CPU 得知拷贝完成后才提交光流，而这时游戏的下一帧已经在渲染，与光流抢 GPU，本来 1.4 ms 的光流要花约 5 ms。因此 `Fence` 方式下：

1. 计算线程看到已提交的槽就录制光流，让 GPU 等拷贝的栅栏，光流于是紧跟在拷贝后面执行。到达时刻随后补记。
2. 游戏的队列在拷贝之后等闸门。首个输出写进后备缓冲后，显示设备打开闸门，游戏的下一帧才开始占用 GPU。显示线程正忙、开了垂直同步或本帧没有输出时，由计算设备在光流之后打开。
3. 每个槽位有自己的闸门：两个设备都可能去开，共用一个栅栏的话，值可能倒退。
4. 丢弃一帧、引擎停止或出错时都必须打开闸门，否则游戏的 GPU 队列会一直等下去。

直通时 `hold` 为假，没有这些等待。

### 2.3 hook

- `HookManager`：MinHook 的薄封装。安装一次，进程存活期内不卸载。
- `ShadowWindow`：专用线程创建并泵消息的隐藏 `WS_POPUP` 窗口（`WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE`）。创建前把线程 DPI 感知设成与真实窗口一致。Vulkan 用的那个是“已显示”的，但用 `DWMWA_CLOAK` 让合成器不画它，并放在 Z 序最底层：NVIDIA 驱动向真正隐藏的窗口呈现时，每次都会阻塞到 GPU 完成（实测 8–10 ms，cloak 后 0.35 ms），游戏的 CPU 和 GPU 就只能轮流工作。
- `Borderless`：用无边框窗口代替独占全屏，DXGI 与 D3D9 共用。
- 每种 API 一个 `Capture` 实现，接口统一为"把当前后备缓冲拷进槽位并发出完成信号"。

### 2.4 addon

ReShade 入口、配置、界面、日志。不含图形逻辑。

界面有英文和简体中文，语言跟随 ReShade，因为它的字体只包含当前语言的字符。ReShade 绘制界面时会把自己的语言设到线程上：用户在它的设置里选过就用那一种，否则用 Windows 的界面语言。所以面板直接用 `GetThreadPreferredUILanguages` 判断，中文（含繁体）显示简体中文，其余显示英文。插件列表里的说明在注册时就被 ReShade 读走，要在注册之前先从 `ReShade.ini` 查出语言。日志一律用英文。

## 3. 生命周期规则

1. ReShade 会反复加载/卸载 add-on（探测设备销毁时引用计数归零）。首次 `AddonInit` 就用 `GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN)` 钉住模块；钩子只装一次；`AddonInit`/`AddonUninit` 必须可重复进入。
2. 钩子在未"武装"时必须是纯直通。
3. `DllMain` 里不创建设备、线程或窗口。进程退出（`DLL_PROCESS_DETACH` 且 `lpReserved != nullptr`）时什么都不做。
4. 接管是**事务性**的：创建过程中任何一步失败，都要释放已创建的对象，然后用原始参数在真实窗口上正常创建，返回给游戏。
5. 接管成功后引擎出错（设备移除等）：立即重建，最多连续 3 次；仍失败就只做"拷贝 + 呈现"的直通，并且每秒最多重建一次。关闭再打开帧生成会重新尝试。任何情况下都不得让游戏线程阻塞或崩溃。
6. 所有等待都要有超时，或能被停止事件打断。槽位、键控互斥体和引擎回压为 100 ms；等 GPU 的地方为 1–3 秒，因为慢不等于坏，而真正卡死的设备会在 2 秒后被 Windows 重置。
7. 销毁顺序：停引擎线程 → 引擎上下文 `ClearState` + `Flush` → 释放输出交换链 → 释放游戏设备侧的截帧资源 → 释放影子交换链 → 销毁影子窗口。必须保证返回后，真实 HWND 上可以立刻再建交换链。
8. 游戏在释放旧交换链之前就在同一窗口上新建一个（DXGI 允许 blt 交换链这样做）：旧的引擎先停下，它之后的 Present 直接丢弃。

## 4. 引擎设备

- 与游戏设备同一适配器（按 LUID 匹配）。软件适配器不接管。
- `D3D11CreateDevice`：`BGRA_SUPPORT` 和 `PREVENT_INTERNAL_THREADING_OPTIMIZATIONS`（经驱动线程转交命令在这里反而更慢），特性级别 11_1、11_0。创建后 `IDXGIDevice::SetGPUThreadPriority(7)`，失败忽略。
- 光流每 48 次 `Dispatch` 提交一次，GPU 可以边录边做。
- 引擎停止后把两个设备留给下一个引擎。本机驱动会为每个导出过纹理的 D3D11 设备留下两个内核句柄，反复重建交换链时不能每次新建设备。
- 必须是**未被 ReShade 包装**的原始设备，否则 ReShade 会给输出交换链再挂一层特效。做法：创建后对设备 `QueryInterface(IID_UnwrappedObject)`，成功则改用返回的原始对象并释放代理。`IID_UnwrappedObject = {7F2C9A11-3B4E-4D6A-812F-5E9CD37A1B42}`。在 DXGI 创建钩子内创建设备时，ReShade 的线程局部标志已为真，本来就不会包装；两种情况都要处理。
- 工厂从原始设备取：`IDXGIDevice → GetAdapter → GetParent(IDXGIFactory2)`。
- 创建输出交换链时，直接调用"原始函数体"的跳板指针（见 5.1），绕过 Steam 等对工厂虚表的改写。

### 输出交换链

`FLIP_DISCARD`；`BufferCount = MaxFrameLatency + 1`（最少 2，默认 4）；`Scaling = STRETCH`；支持时带 `ALLOW_TEARING`；带 `FRAME_LATENCY_WAITABLE_OBJECT`。尺寸等于游戏后备缓冲尺寸。格式与色彩空间见 03 文档。创建后 `MakeWindowAssociation(hwnd, DXGI_MWA_NO_WINDOW_CHANGES | DXGI_MWA_NO_ALT_ENTER)`，用我们自己的工厂调用。

输出交换链在"游戏调用创建交换链"的那个线程上同步创建，避免与窗口线程互等；之后的 `ResizeBuffers`、`SetColorSpace1`、`Present` 全部在显示线程执行，且此时游戏线程不得阻塞等待引擎（带超时的回压除外）。

### 共享纹理与栅栏

- 槽位纹理由引擎设备创建：`SHARED | SHARED_NTHANDLE`，绑定 `SRV | RENDER_TARGET`，格式取后备缓冲的 UNORM/FLOAT 形式（去掉 sRGB 与 typeless）。D3D9 与 D3D10 用旧式共享句柄（`SHARED`）。**纹理一律由引擎创建、各 API 打开**，已在以上 API 上验证。
- 栅栏由引擎设备创建：`ID3D11Device5::CreateFence(D3D11_FENCE_FLAG_SHARED)`，导出句柄给各 API 导入。一条所有槽位共用的时间线表示"拷贝完成"，每个槽位另有一个闸门。
- 槽位归还也要有同步：两个引擎设备读完一个槽之后，各自在自己的栅栏上 signal；这些值和拷贝的值都到达后，槽才能再写。
- 尺寸或格式变化时换新一代，各槽位在下次被取用时才重建纹理，这时旧纹理一定已经没有人在用。

## 5. DXGI（D3D10 / D3D11 / D3D12）

### 5.1 拦截点

ReShade 的顺序（已核对源码）：游戏 → ReShade 工厂代理或虚表钩子 → 触发 `create_swapchain` 事件 → 在同一线程调用系统工厂的 `CreateSwapChain` / `CreateSwapChainForHwnd` → 用自己的代理包装返回的交换链。

因此：

1. 在 `create_swapchain` 事件里判断是否接管，并设置线程局部的"武装"标记 `{hwnd, api}`。**DXGI 路径不修改 `desc`**，也不在 `set_fullscreen_state` 里阻止，全部由下面的包装器处理。
2. 用 MinHook 内联钩住系统 dxgi.dll 中 `IDXGIFactory::CreateSwapChain`（虚表 10）与 `IDXGIFactory2::CreateSwapChainForHwnd`（虚表 15）的**原始函数体**。钩子看到武装标记匹配就执行接管，并清除标记；否则直通。

原始函数体地址：其他软件（Steam、Ubisoft、NVIDIA）可能已改写内存中的虚表项。取到的地址若不在 dxgi.dll 模块范围内，就从磁盘上的 dxgi.dll 映像读取同一虚表位置的原值，再加上实际加载基址。

**取系统模块必须用完整路径**（`%SystemRoot%\System32\dxgi.dll`）：ReShade 自己通常就叫 `dxgi.dll`，按短名取到的会是它。d3d9、d3d11、opengl32 同理。

判断接管的条件：`Presentation` 不是 `none`；已找到并校验通过 Lossless.dll（没有它就不接管，免得白白增加延迟）；HWND 有效、属于本进程、是顶层窗口或全屏子窗口；客户区不小于 320×240；该 HWND 当前没有被接管；设备是硬件适配器；没有 `HW_PROTECTED`、`RESTRICTED_CONTENT` 之类的内容保护标志。不满足时在界面和日志里说明原因。

武装标记 2 秒后失效，避免 ReShade 中途放弃创建时，误伤同一线程上后来的无关调用。

### 5.2 包装器

返回给 ReShade 的是我们实现的 `IDXGISwapChain4` 薄包装，内部持有影子交换链。独立引用计数，归零时按第 3 节顺序销毁。

- `QueryInterface`：对 `IUnknown`、`IDXGIObject`、`IDXGIDeviceSubObject`、`IDXGISwapChain`–`4` 返回自己（影子不支持的版本返回 `E_NOINTERFACE`）；`IDXGISwapChainTest` 返回 `E_NOINTERFACE`；其余转发。D3D12 下 ReShade 需要 `IDXGISwapChain3`。
- `Set/GetPrivateData*`、`GetBuffer`、`GetCurrentBackBufferIndex`、帧延迟相关方法、`GetFrameStatistics`、`GetLastPresentCount`：转发给影子。影子没有有效统计时，`GetFrameStatistics` 返回 `DXGI_ERROR_FRAME_STATISTICS_DISJOINT`。
- `GetDesc`、`GetDesc1`、`GetHwnd`、`GetFullscreenDesc`：窗口句柄改回真实 HWND，窗口化状态用模拟值。
- `Present` / `Present1`：
  - 带 `DXGI_PRESENT_TEST` 时返回输出交换链最近一次的状态，不产生帧。
  - 否则：截帧 → 提交给引擎 → 影子 `Present(0, …)`（去掉 `ALLOW_TEARING`）→ `Throttle`。
  - 返回值：影子返回的错误码（设备移除等）原样返回；影子的 `DXGI_STATUS_OCCLUDED` 一律不返回给游戏，改为返回输出交换链的遮挡状态。
- `ResizeBuffers` / `ResizeBuffers1`：宽高为 0 时代入真实窗口的客户区；先释放截帧侧对后备缓冲的引用并等 GPU 用完，再转发；成功后通知引擎。
- `SetColorSpace1`、`SetHDRMetaData`：转发给影子并记录，同时交给引擎应用到输出交换链。`CheckColorSpaceSupport` 转发。
- `SetFullscreenState` / `GetFullscreenState`：不进独占全屏，改为模拟。TRUE：保存样式与位置，去边框并覆盖目标显示器；FALSE：恢复位置，样式只在游戏没有改过时恢复（公共类 `Borderless`）。`GetFullscreenState` 返回模拟值与对应的 `IDXGIOutput`。
- `ResizeTarget`：窗口化时按 DXGI 行为调整真实窗口的客户区大小；模拟全屏时按新尺寸切换显示模式（5.4）。
- `GetContainingOutput`：影子窗口始终与真实窗口保持同一位置，转发即可。

影子交换链的描述与游戏请求一致，只改：窗口句柄换成影子、`Windowed = TRUE`、`pFullscreenDesc = nullptr`、宽高 0 代入真实客户区。

### 5.3 截帧

- D3D11：设备与立即上下文从影子交换链的 `GetDevice` 获得（原始对象）。非 MSAA 用 `CopyResource`/`CopySubresourceRegion`，MSAA 用 `ResolveSubresource`。完成后 `ID3D11DeviceContext4::Signal`，然后 `Flush`；`hold` 时再 `Wait` 闸门。不支持 `ID3D11Device5` 或 `CreateFence` 的设备退回键控互斥体：引擎取得互斥体后把槽位拷到自己的纹理，并在自己的上下文上用事件查询得到到达时刻，不需要碰游戏的上下文。
- D3D12：命令队列是创建交换链时传入的 `pDevice`（或 `ResizeBuffers1` 指定的队列）。每个槽一个命令分配器。屏障：后备缓冲 `PRESENT → COPY_SOURCE → PRESENT`；共享纹理从 `COMMON` 隐式提升为 `COPY_DEST`，写完要显式转回 `COMMON`（写状态不会自动衰减）。`ExecuteCommandLists` 后 `Queue::Signal(导入的栅栏)`，`hold` 时再 `Queue::Wait(闸门)`。MSAA 后备缓冲在 D3D12 flip 模型下不存在，不处理。
- D3D10：`OpenSharedResource` 打开旧式共享句柄，`CopyResource` 或 `ResolveSubresource`，再用事件查询 + `Flush`，由引擎线程轮询（D3D10 设备默认线程安全）。用 `D3D10_CREATE_DEVICE_SINGLETHREADED` 创建的设备改由游戏线程自旋等待。10.0 设备打不开 BGRA8，遇到就不接管。

### 5.4 独占全屏的分辨率

游戏以非桌面分辨率独占全屏时，如果只用无边框窗口铺满屏幕，画面会按错误的比例拉伸，客户区尺寸也与游戏预期不符，菜单里的鼠标就会对不准。所以 `Borderless` 要像真正的独占全屏一样临时切换显示模式，由显卡或屏幕按用户自己的设置缩放：

1. 请求的宽高与目标显示器当前模式相同：不切换。这是最常见的情况。
2. 否则用 `EnumDisplaySettingsExW` 找宽高相同、32 位色、逐行扫描的模式，取不超过桌面当前刷新率的最高者，没有就取最低的一个。忽略游戏指定的刷新率：它只适合游戏自己的帧率。找不到该分辨率时不切换，保持现在的拉伸。
3. 用 `ChangeDisplaySettingsExW(设备名, &模式, nullptr, CDS_FULLSCREEN, nullptr)` 切换，再让窗口覆盖显示器的新矩形。`CDS_FULLSCREEN` 是临时模式，不写注册表，进程异常退出时系统会恢复。
4. 全屏中再次请求别的尺寸（`ResizeTarget`、D3D9 的 `Reset`）：直接切到新模式，不先恢复。记住的窗口样式和位置仍是第一次的。
5. 离开全屏、窗口销毁或会话结束：先恢复桌面模式（`ChangeDisplaySettingsExW(设备名, nullptr, nullptr, 0, nullptr)`），再还原窗口。
6. 切换过模式期间，由一个小线程每 100 ms 看一次前台窗口：换成别的进程时恢复桌面模式，并用 `ShowWindowAsync` 最小化游戏窗口，这与系统对独占全屏的处理一致；重新回到本进程且窗口没有最小化时，再切换并重新铺满。前台窗口为空时当作没有变化。
7. 测试运行（`testing` 不为空）时一律不切换，除非测试选项里有 `mode`；有 `mode` 时视为一直在前台。

DXGI 用后备缓冲尺寸（`ResizeTarget` 用它给出的尺寸），D3D9 用 `BackBufferWidth/Height`。OpenGL 与 Vulkan 的游戏自己切换显示模式，不用处理。

## 6. D3D9

1. `create_device` 事件：把 `api_version` 从 0x9000 提升到 0x9100，得到 `IDirect3DDevice9Ex`（ReShade 会处理 `D3DPOOL_MANAGED` 的映射）。提供配置开关，个别游戏不兼容时可关闭。
2. `create_swapchain` 事件：强制窗口化；`D3DSWAPEFFECT_FLIPEX` 改为 `DISCARD`。原本要独占全屏的窗口按 5.2 的方式改成无边框覆盖，截帧不可用时也一样，因为设备已经变成窗口化。退出时与 Direct3D 9 自身的行为一致：只还原游戏没有动过的样式，位置和大小交给游戏（有的游戏在 `Reset` 之前就已移动窗口）。全屏之间切换时不动窗口。
3. 钩住系统 d3d9.dll 的 `IDirect3DDevice9::Present`（17）、`IDirect3DDevice9Ex::PresentEx`（121）、`IDirect3DSwapChain9::Present`（3）的函数体，地址从 `init_swapchain`/`init_device` 事件给出的原生对象虚表取得。已接管的交换链：截帧后**不再调用**原始 Present，直接返回 `D3D_OK`。
4. 截帧：`StretchRect(后备缓冲 → 共享渲染目标)`，它同时完成 MSAA 解析和格式转换。共享纹理用 `CreateTexture(…, D3DUSAGE_RENDERTARGET, 格式, D3DPOOL_DEFAULT, &tex, &handle)` 打开：BGRA8 对应 `A8R8G8B8`，RGB10A2 对应 `A2B10G10R10`，RGBA16F 对应 `A16B16G16R16F`。`A2R10G10B10` 后备缓冲直接拷到 RGB10A2 即可，红蓝由 `StretchRect` 处理。
5. 同步：D3D9 没有栅栏。游戏线程在拷贝后对 `D3DQUERYTYPE_EVENT` 调用一次 `GetData(D3DGETDATA_FLUSH)` 提交命令（实测约 0.02 ms），之后由引擎线程轮询。跨线程轮询要求设备带 `D3DCREATE_MULTITHREADED`，所以在系统 `CreateDevice(Ex)` 上加钩子补上；补不上时，由游戏线程自旋等待。
6. 设备不是 Ex 时不接管（界面说明原因）。
7. 只接管呈现到设备主窗口的调用：`hDestWindowOverride` 指向别的窗口时直通。`pSourceRect`/`pDestRect` 有值时，按它们缩放到整幅画面再提交。
8. `IDirect3DDevice9::Present` 内部可能再走到交换链的 `Present`，用线程局部标记防止同一帧截两次。
9. `Reset` 之前（ReShade 的 `destroy_swapchain` 事件）释放所有对后备缓冲和共享纹理的引用，之后重新打开。

## 7. OpenGL

1. ReShade 以 `opengl32.dll` 代理形式工作，最后调用系统 `wglSwapBuffers`。钩住系统 opengl32.dll 的 `wglSwapBuffers` 函数体。用 `present`/`finish_present` 事件之间的线程局部标记确认"现在是 ReShade 调下来的"，否则直通。
   **不要用 `create_swapchain` 事件判断 OpenGL 窗口**：NVIDIA 的 Vulkan 驱动创建交换链时，会在内部给影子窗口设置像素格式，ReShade 因此会对 Vulkan 游戏也发出一次 `api=opengl` 的事件（已实测）。以带 OpenGL 上下文的 `present` 事件为准。
2. 已接管的窗口：截帧后不调用原始 `wglSwapBuffers`，返回 TRUE。
3. 截帧：把引擎的共享纹理通过 `GL_EXT_memory_object_win32`（`GL_HANDLE_TYPE_D3D11_IMAGE_EXT`，专用分配）导入，`glBlitFramebuffer` 从默认帧缓冲拷入并**上下翻转**。注意关闭 `GL_FRAMEBUFFER_SRGB` 与剪裁测试，并在之后恢复全部改过的状态。
4. 同步：`GL_EXT_semaphore_win32` 导入栅栏（`GL_HANDLE_TYPE_D3D12_FENCE_EXT`），用 `GL_D3D12_FENCE_VALUE_EXT` 设值，`glSignalSemaphoreEXT` + `glFlush`。`hold` 时再用 `glWaitSemaphoreEXT` 等闸门。
   **共享纹理一律用 RGBA8、RGB10A2 或 RGBA16F，不要用 BGRA8**：GL 没有 BGRA 内部格式，写进 BGRA8 纹理会红蓝互换。
   以上导入、翻转拷贝、栅栏在本机（NVIDIA 621.72）已验证可行。
5. 缺少上述扩展时，退回 `WGL_NV_DX_interop2`。都没有则不接管。
6. 队列深度：跳过 SwapBuffers 后驱动不再限流，由 `throttle()` 根据拷贝的栅栏限制。
7. 默认帧缓冲带 MSAA 时，先等尺寸解析到中间纹理，再翻转拷贝：多重采样的 blit 不允许源与目标矩形不同。
8. `PresentInfo.interval` 取 `wglGetSwapIntervalEXT()`，没有该函数时按 1。
9. 导入的对象属于共享上下文组。`SwapBuffers` 时的上下文与上次不同时，重新导入；不得留下或吞掉 `glGetError` 状态。
10. GL 没有“交换链销毁”通知。在 `wglDeleteContext`、`destroy_swapchain` 事件和每次 `SwapBuffers` 时，清理窗口已失效的 `Session`。

## 8. Vulkan

全部在 **ICD 层**拦截，位于加载器、ReShade 层和其他叠加层（RTSS、Steam）之下，因此截到的是最终画面。

1. 时机：ReShade 在自己的 `vkCreateInstance` 里加载 add-on，此时加载器已经载入 ICD，但 ICD 的 `vkCreateInstance` 还没有被调用。枚举本进程中导出 `vk_icdGetInstanceProcAddr` 的模块（可能不止一个）。
2. 做法：内联钩住 `vk_icdGetInstanceProcAddr`，并替换它返回的 `vkGetDeviceProcAddr`，由此对下列函数返回我们的包装。已在 ReShade 层下实测可行，包括重建实例。
3. 需要包装的函数：
   - `vkCreateWin32SurfaceKHR` / `vkDestroySurfaceKHR`：**不改参数**，只记录 surface →（ICD 实例，真实 HWND）；销毁时结束对应的 `Session`，再销毁影子 surface 与影子窗口。加载器会延迟创建 ICD surface，钩子必须常驻。应用的 surface 始终在真实窗口上，所以查询能力、格式、呈现模式的函数都不用包装。
   - `vkCreateDevice`：补上 `VK_KHR_external_memory_win32`、`VK_KHR_external_semaphore_win32`、`VK_KHR_timeline_semaphore` 及对应特性（支持且未启用时）。ReShade 已经启用了其中大部分，本机只缺 `external_semaphore_win32`。补充失败就按原参数创建，并放弃接管。
   - `vkCreateSwapchainKHR`：**接管在这里发生**。先判断条件，再建 `Session`（输出交换链），再建影子窗口（客户区等于 `imageExtent`）并对它调用 ICD 的 `vkCreateWin32SurfaceKHR` 得到影子 surface，最后把 `surface` 换成它。任何一步失败就释放这些对象，用原始参数在应用自己的 surface 上创建，画面不受影响。
     - `imageUsage` 加 `TRANSFER_SRC`（先查 surface 能力）；`presentMode` 换成 `IMMEDIATE`，不支持则 `MAILBOX`，再不行保持原样；应用请求的模式换算成 `PresentInfo.interval`（FIFO 类为 1，其余为 0）。
     - 去掉 `VkSurfaceFullScreenExclusive*` 结构；`VkSwapchainPresentModesCreateInfoEXT` 的列表必须与改后的模式一致，或整个去掉。应用的 `pNext` 链是只读的，要改就复制。
     - `oldSwapchain` 必须与新交换链属于同一个窗口。接管状态变化（上次接管、这次没接管，或相反）时改传 `VK_NULL_HANDLE`。
     - `imageArrayLayers > 1`、共享可呈现图像（`SHARED_*` 呈现模式）、受保护内容：不接管。
     - 影子窗口、影子 surface 和 `Session` 跟随应用的 surface，不跟随交换链，重建交换链时沿用，避免闪烁。
   - `vkDestroySwapchainKHR`：等我们自己的拷贝命令执行完再转发。
   - `vkGetDeviceQueue` / `vkGetDeviceQueue2`：记录每个队列属于哪个队列族，供创建命令池使用。
   - `vkQueuePresentKHR`：提交我们的拷贝命令（等待应用给出的信号量，signal 我们的二值信号量与导入的栅栏），然后让真正的 present 改为等待我们的二值信号量。保留 `pNext`，但 `VkSwapchainPresentModeInfoEXT` 要去掉（模式已被我们换掉），它给出的模式记入 `PresentInfo.interval`。一次呈现多个交换链时，只处理其中被接管的，其余原样。
   - `vkSetHdrMetadataEXT`：转发并记录。
   - `vkAcquireFullScreenExclusiveModeEXT` / `Release…`：对影子 surface 直接返回成功。
   - `vkWaitForPresentKHR` 不需要处理：隐藏窗口上的呈现会正常完成，返回时间与可见窗口一致。DXVK 等依赖它控制帧延迟。
4. 图像导入用 `VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT`，拷贝前后与 `VK_QUEUE_FAMILY_EXTERNAL` 做所有权转移。只用 `vkCmdCopyImage`，不用 blit，这样计算/传输队列也能呈现。D3D11 栅栏句柄可用 `VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT` 直接导入为时间线信号量；先用 `vkGetPhysicalDeviceExternalSemaphoreProperties` 查询，不支持时间线就用二值信号量 + `VkD3D12FenceSubmitInfoKHR`，这时没有闸门，因为二值信号量不能等待尚未提交的信号。`hold` 时在驱动的 present 返回之后，再提交一个只等闸门的空批次，它会挡住同一队列上之后的全部提交。不能放在 present 之前，否则驱动的 present 会阻塞到闸门打开。
   四种格式（RGBA8、BGRA8、RGB10A2、RGBA16F）在图形、计算、传输三种队列上的导入与写入已在本机验证。
5. 影子窗口大小变化会让驱动返回 `VK_ERROR_OUT_OF_DATE_KHR`，游戏据此重建交换链。每次 present 时检查真实窗口大小，有变化就同步。
6. 混合显卡的机器上可能有多个 ICD，状态要按 ICD 分开保存。

## 9. 备用呈现路径：叠加层

用户选择“叠加层”，或接管失败时使用。游戏的交换链留在真实窗口上照常呈现，我们的输出放进同一窗口的 DirectComposition 置顶视觉，盖在上面。截帧、引擎和节奏与接管相同，差别只有两处：输出交换链怎样创建，以及游戏的原始 Present 仍要执行。

以下行为已通过原型验证。

- 游戏用 flip 或 blt 交换链时都成立；同一窗口上再建一个 flip 交换链则返回 `E_ACCESSDENIED`。
- 从 Present 到合成的时间与接管相同（中位数 2.6 与 2.5 ms），系统可以把它提升为独立的硬件平面。游戏自己的 Present 耗时不变。
- 可以带 `ALLOW_TEARING` 与 `FRAME_LATENCY_WAITABLE_OBJECT`，可以设置 HDR10 和 scRGB 色彩空间。
- 显示和隐藏在 4–8 ms 内生效；释放后立即重建 60 次全部成功，没有句柄泄漏；创建、使用、释放可以在三个不同的线程上。
- 窗口已有别的置顶目标时，`CreateTargetForHwnd` 返回 `DCOMPOSITION_ERROR_WINDOW_ALREADY_COMPOSED`（0x88980800）。

### 9.1 引擎

1. `Session::create` 增加参数 `overlay`。为真时，用工厂虚表 24 的原始函数体（`HookManager::method`）创建 `CreateSwapChainForComposition`：描述与接管时相同，另加 `AlphaMode = DXGI_ALPHA_MODE_IGNORE`。再依次 `DCompositionCreateDevice2(nullptr, IDCompositionDesktopDevice)` → `CreateTargetForHwnd(hwnd, TRUE)` → `CreateVisual` → `SetContent(交换链)`。不需要 `MakeWindowAssociation`。
2. **显示**：视觉起初不挂到目标上。显示线程 Present 第一幅画面之后才 `SetRoot(视觉)` + `Commit`，否则会先闪一下黑。
3. **直通时隐藏**：轮到直通帧时 `SetRoot(nullptr)` + `Commit`，不写后备缓冲也不 Present，用户看到的就是游戏自己的画面，没有附加延迟。这种帧照常归还槽位、计入输出帧率，并在追踪里记为 `direct`。
   隐藏过之后重新显示，要在 Present 之后等一个刷新周期再 `SetRoot`：桌面合成器可能还会用一次 `ResizeBuffers` 之前的画面（实测第 122 帧之后又闪出第 120 帧）。这段时间下面就是同一幅真实帧，看不出等待。
4. **缩放**：视觉的坐标是窗口自己的逻辑坐标。显示线程先采用窗口的 DPI 感知（`SetThreadDpiAwarenessContext(GetWindowDpiAwarenessContext(hwnd))`），每次呈现前比较客户区与后备缓冲尺寸，有变化才 `SetTransform` + `Commit`。
5. **闸门放在 Present 之后**：先执行游戏的原生 Present，再让队列等闸门。反过来的话，下面的画面要等引擎，有的驱动还会让 Present 阻塞到闸门打开。
   闸门不能省：最初叠加层不用闸门，显卡跑满时延迟从 39 ms 升到 50 ms，约 10% 的生成帧来不及显示。
6. **限帧**：游戏自己的 Present 仍会等垂直同步，所以 `PresentInfo.interval` 按 0 处理。
7. 引擎停止时先 `SetRoot(nullptr)` + `Commit` 并释放视觉、目标，再释放交换链，窗口才能给下一个引擎使用。

### 9.2 各 API

规则相同：设置为接管时先试接管，失败再试叠加层；设置为叠加层时直接用它；都失败就完全按原样呈现，不插帧。

- **DXGI**：包装器不变，但内部持有真实窗口上的原生交换链，没有影子窗口。按游戏的描述创建，只把独占全屏改成窗口化（全屏仍由 `Borderless` 模拟），并用同一个工厂 `MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER)`，否则系统自带的 Alt+Enter 会切到独占全屏，叠加层就看不见了。
  - `Session` 推迟到首次 Present 才创建。失败后，窗口客户区变化时才重试；没有 `Session` 时原样转发。这样叠加层失败时不必销毁已经交给游戏的交换链。
  - Present 的顺序：截帧、提交 → 原生 Present → 等闸门 → `throttle`，返回原生的结果。间隔和标志保持原样，只去掉 `DO_NOT_WAIT`（游戏失败后会再呈现一次，同一帧就被截两次）。`DXGI_PRESENT_TEST` 直接转发。
- **D3D9、OpenGL**：提交之后调用原始的 Present 或 SwapBuffers，再 `throttle`，返回原始结果。OpenGL 在两者之间等闸门。
- **Vulkan**：`Target` 没有影子窗口和影子 surface。交换链仍建在应用的 surface 上，`presentMode` 与呈现模式相关的结构保持原样，只加 `TRANSFER_SRC`，并去掉全屏独占结构。present 时保留 `VkSwapchainPresentModeInfoEXT`。`oldSwapchain` 只在它属于另一个 surface（接管时的影子）时才置空：同一 surface 上还有未退役的交换链时，置空会得到 `VK_ERROR_NATIVE_WINDOW_IN_USE_KHR`。

### 9.3 限制

游戏自己切到真正的独占全屏时（OpenGL、Vulkan 驱动的全屏优化也可能如此），叠加层可能不可见。这时应改用无边框窗口或接管。

## 10. 与其他软件共存

- RTSS：在测试机上，它会内联改写 dxgi.dll 中 `Present`、`Present1`、`ResizeBuffers` 的函数体，但不碰两个创建函数，所以 5.1 的拦截点不受影响。它会同时看到影子交换链和输出交换链的 Present。必须验证 RTSS 注入时不崩溃，OSD 出现在最终画面里。
- Steam 叠加层：它钩住返回给它的交换链的 Present，会画进游戏后备缓冲，再被我们截走，天然可见。
- ReShade 自身界面与特效：画在游戏后备缓冲上，随画面一起插帧，与 LS 行为一致。
