# 测试规格

## 1. 黄金数据（引擎逐位比对）

参考图由原版 Lossless.dll 的 LSFG 引擎生成，两次独立运行结果一致。仓库与发布包不包含这些图像。

`manifest.csv` 列：`case, algo(1=LSFG4 2=LSFG3), perf, w, h, flow_scale, hdr, ui, advanced_color_kind, format, frames`

每个用例目录：

- `in_<i>.raw`，i = 0..frames-1
- `out_<i>_<ttt>.raw`，i = 1..frames-1，ttt ∈ {025, 050, 075}

像素紧密排列、自上而下、无行填充。`rgba8` 每像素 4 字节，`rgba16f` 每像素 8 字节。

驱动顺序（必须相同）：

```
for i in 0..frames-1:
    push_frame(in_i)
    if i >= 1:
        generate(0.25); 比对   generate(0.50); 比对   generate(0.75); 比对
```

tolerance = 0.05。编码：`advanced_color_kind == 1` → `ScRgbSdrRange`；否则 `hdr == 1` → `ScRgbHdr`；否则 `Sdr`。UiThreshold = 0.5。

**验收：13 个用例的 195 张输出全部逐字节相同**（含 alpha）。不接受容差。

结果不一致时，先核对资源绑定、尺寸、首帧内容与调度顺序。

测试程序参数：`golden_test [--data <dir>] [--dll <Lossless.dll>] [--case <name>] [--jobs n]`。默认使用仓库根目录下的 `re/golden/data` 和 `.deps/Lossless.dll`。

`.deps/Lossless.dll` 是开发者自己复制的一份，已被 git 忽略，所有需要它的测试都从这里读。数据或 DLL 不存在时返回"跳过"（退出码 77），不算失败。

## 2. 单元测试

`Pacer`（见 03 文档 2.5）、`Throttle` 的时间表、PQ/scRGB 往返、配置解析、界面语言的判断与翻译、槽位状态机。不需要窗口。

`session_tests [--debug-layer] [--trace <csv>]`：在隐藏窗口上像游戏一样驱动 `Session`，在每次 Present 前读回输出后备缓冲。同一个会话依次切换 7 种格式与色彩空间，每种都跑 ×2 和直通：

- 真实帧用噪声图，要求逐位一致、不缺不乱，格式、色彩空间和 HDR 元数据正确；
- 生成帧用移动的图案，与独立计算的参考图比较，HDR10 每通道允许差 1 级，其余必须相同。

约 8 秒，没有 `.deps/Lossless.dll` 时跳过。HDR 显示器没开 HDR 也能跑，所以它检查不到显示器真正处于 HDR 模式时的表现。

## 3. 测试程序 fgprobe

一个可执行文件，模拟"游戏"，覆盖全部 API。x64 与 x86 各构建一份（x86 不含 D3D12 也可以）。

```
fgprobe --api d3d9|d3d9ex|d3d10|d3d11|d3d12|opengl|vulkan
        --format rgba8|bgra8|rgba8_srgb|rgb10a2|hdr10|scrgb
        --size 960x540  --fps 60  --vsync 0|1  --seconds 10
        --swap discard|sequential|flip_seq|flip_discard  --buffers 2  --waitable
        --script <名称>          resize / fullscreen / recreate / minimize / jitter / hitch / gpuhitch
        --gpu-ms <毫秒>          每帧用着色器占住 GPU 这么久，用来模拟 GPU 瓶颈（D3D11、D3D12、Vulkan、OpenGL）
        --gpu-load <0-100>       重复绘制，不需要着色器，负载不精确
        --cpu-ms <毫秒>          每帧绘制前占住 CPU 这么久
        --language <名称>        让本进程以为 Windows 是这种语言，例如 en-US
        --log <csv>              每帧：帧号、QPC（帧开始、Present 前、Present 后）
```

画面只用"矩形清除"绘制（各 API 都有，无需着色器），颜色只用 0 与 1 的分量，保证各种格式下都精确：

- 左上角条码：同步头 + 24 位帧号 + 8 位 CRC，每位 16×16 像素。
- 一根竖条：每帧右移固定像素（默认 8），到边缘回绕。
- 若干静止与运动的纹理块，给光流提供特征。

D3D10 没有矩形清除，改用最小着色器加剪裁矩形。

本机 RTSS 的 OSD 画在窗口左上角，会盖住条码，所以默认窗口为 1280×540，左侧留 448 像素空白，只验证右侧 832×540。ReShade 启动后约 5 秒内会显示自己的横幅，没有开关可以关掉，测量要等它消失（`--warmup`）。

## 4. 屏幕验证器 fgverify

用 Windows.Graphics.Capture 只采集 fgprobe 的窗口（`IsBorderRequired = false`，`MinUpdateInterval` 设到最小）。对每个采集帧输出：

- 时间戳；条码是否有效及帧号（有效 = 真实帧）
- 竖条质心换算出的"内容时刻" `content_time`（帧号 + 小数）

汇总并给出通过/失败，判据如下：

- 真实帧（条码有效，且竖条在整数位置）的画面与 fgprobe 预期逐像素相同（SDR）。
- 内容时刻严格递增。WGC 会重送同一画面：与上一采集帧逐像素相同的算"重复"，不参与统计，真实帧和生成帧都一样。
- **整数倍率 m**：每个真实帧都出现；相邻真实帧之间恰好 m−1 个生成帧，内容时刻为 n + k/m。
- **小数倍率与自适应**：只有相位接近整数时才会显示真实帧，所以允许缺失；改为检查相邻内容时刻间隔的均值与离散程度。
- 竖条跨越左右边缘的那几帧，光流不可能预测，生成帧单独标记：不检查内容时刻，但仍计入数量。
- 输出帧率符合倍率（±2%）。
- **延迟**：同一真实帧的采集时间戳，减去 fgprobe 记录的"Present 前"时刻，报告中位数与 p95。采集时间戳以显示器刷新为粒度（240 Hz 下 4.2 ms），比较两种配置时看几百帧样本的均值之差。基础帧率不能整除刷新率，例如用 57 fps 而不是 60 fps，否则每次运行都会带着一个固定的相位误差，最多差 4 ms。同时加 `--gpu-ms`，让显卡保持正常频率。

采集上限受显示器刷新率限制，测试配置不要超过刷新率（本机 240 Hz）。

## 5. 进程内追踪

环境变量 `LSFG_RESHADE_TRACE=<csv>`：引擎线程记录每个真实帧与每次 Present：QPC、帧号、t、类型、到达时刻、计划时刻、prep/flow/generate 的 GPU 耗时。写文件不得发生在呈现关键路径上（先进内存环形缓冲）。

环境变量 `LSFG_RESHADE_TEST`：测试用的定时动作，例如 `2.0:Enabled=0;3.0:Algorithm=3;4.0:fail_device`，用来在运行中改设置、注入故障。两个变量都不存在时，产品代码不得有额外开销。不带时间的选项从一开始就生效：

| 选项 | 作用 |
|---|---|
| `fail_create` | 接管的输出交换链创建失败，应自动改用叠加层 |
| `no_steam` | 跳过注册表和 Steam 库查找，只检查插件旁的 DLL |
| `fail_overlay` | 叠加层创建失败；与 `fail_create` 同用时应完全按原样呈现 |
| `keyed` | D3D11 改用键控互斥体 |
| `debug` | 引擎设备打开调试层 |
| `mode` | 允许切换显示模式（02 文档 5.4）。会改变屏幕分辨率，只在专门验证模式切换时开启 |

## 6. 沙盒

`tools/make_sandbox.ps1` 在 `sandbox/` 下组装测试环境，不改动系统和用户的任何安装：

- ReShade：从 `https://reshade.me/downloads/ReShade_Setup_6.9.1_Addon.exe` 下载到 `.deps/reshade/`，用 7z 解出 `ReShade64.dll` / `ReShade32.dll`，记录 SHA-256。**只解压，不运行安装程序。**
- D3D9 放成 `d3d9.dll`，D3D10/11/12 放成 `dxgi.dll`，OpenGL 放成 `opengl32.dll`。
- Vulkan：自建层清单（层名用 `VK_LAYER_reshade_test`），通过 `VK_ADD_LAYER_PATH` + `VK_INSTANCE_LAYERS` 启用；同时设 `DISABLE_VK_LAYER_reshade_2=1` 关掉用户全局安装的那份。不写注册表。
- `ReShade.ini` 预置：跳过教程、关闭更新检查、`[LSFG]` 测试配置。
- 默认把 `.deps/Lossless.dll` 复制到插件旁边。`-Dll ''` 留空以测试 Steam 自动查找，搭配 `LSFG_RESHADE_TEST=no_steam` 模拟本机也没有安装。`-Dll <文件>` 换成不符的文件，检查本地副本优先及错误回退。

## 7. 运行环境

常规探针默认使用小窗口。全屏和延迟测试使用当前桌面分辨率并占用前台焦点。保持显示模式、HDR、驱动设置与电源计划不变，以便比较不同配置。采集范围限定在测试窗口。

`tools/run_probe.ps1` 和 `tools/latency.ps1` 通过同一个互斥量串行运行。与独立 LS 对照时，先正常退出 LS 并备份设置。脚本会临时调整 LS 配置，运行完毕后恢复。避免强制中断。详见[复测步骤](../tests/apps/README.md#延迟复测)。

## 8. 验收时的通用检查

- D3D11/D3D12 调试层开启时，零错误、零警告（由我们的对象产生的）。RTSS 注入 D3D12 进程时会触发警告 1328（调用栈经 `RTSSHooks64.dll → d3d11on12.dll`），只允许忽略这一条。
- 反复创建/销毁 100 次：句柄数、GDI/USER 对象、显存回到基线。本机不加插件时，每创建一个 DXGI 交换链也会多出 2 个句柄，所以要与无插件的对照组比较增量。
- 编译零警告（`/W4 /WX`）。
- 禁用插件、找不到 DLL、DLL 版本不符、不支持的格式：游戏照常显示。

## 9. 延迟测量

### 0.1.0 的测量方法

运行方式见[探针说明](../tests/apps/README.md#延迟复测)。对同一图形 API 和负载，固定窗口、CPU 工作量和 GPU 着色器循环数。`q0g0` 表示默认的 `QueueTarget=0` 及 `MaxGpuQueuedFrames=0`，`q1g1` 表示两者均为 1。插件固定 LSFG 4、关闭同步和自动限帧、最大帧延迟 3。原版对照固定双方光流比例为 75%。测试结果见[实测报告](benchmarks/README.zh-CN.md)。

#### 游戏内部的起点

- `start_qpc` 是探针开始一帧的时间，随后才执行模拟的 CPU 和 GPU 工作。它近似游戏读取输入的时刻。测试没有注入或测量真实的鼠标事件。
- `before_present_qpc` 位于游戏调用 Present 之前。它和 `start_qpc` 的差包含本帧 CPU 工作及提交过程中发生的等待。只看 Present 以后的时间可能掩盖队列对游戏线程的影响。
- 每轮忽略首尾各 10 个输入帧，防止静态预热和退出时清空队列影响计数。真实帧延迟只用实际观测到的真实帧。缺失时保留空值，另报覆盖率。以每轮均值等权汇总，P95 用各轮最近秩分位数的平均值。原版对照以同轮、同倍率、同负载的独立 LS 为基准，负值表示插件 `0/0` 延迟更低。队列对照仍取 `1/1` 减 `0/0`。差值用未舍入数据计算。

#### 比较插件队列设置

使用 [PresentMon 2.3.1](https://github.com/GameTechDev/PresentMon/blob/v2.3.1/README-ConsoleApplication.md) 的 ETW 显示事件，关闭 WGC。只记录探针进程，使用 `--v1_metrics --qpc_time --no_track_input --no_track_gpu`。在同一 QPC 时钟域按以下步骤关联记录。

1. 将探针的 `present_id` 与插件轨迹的 `frame` 对齐。两者都从进程第一帧开始计数，包含预热。
2. 用插件调用输出 Present 前的时刻和下一次调用前的时刻构成区间，从交换链中找出唯一一条逐个区间各有且只有一个事件的连续记录。裸跑用游戏调用前后时刻。丢弃事件同样必须匹配，以免后面的帧号错位。若有缺失或歧义，整次测量报错。
3. 计算显示时刻 `QPCTime × 1000 / qpc_frequency + msUntilDisplayed`。排除 PresentMon 标记为 Dropped 的事件。插件主动跳过的 `expired` 没有 DXGI 提交，另计。真实帧的显示时刻减去起点得到延迟。
4. `first` 取使用本次输入的最早一次输出，可能是插值相位 0.25 或 0.5 的中间帧。它只能反映这次输入最早参与显示的时间，不能说明准星、文字等特定像素一定已经更新。
5. `output` 按有效显示事件数与首末事件时间差计算。`under_1ms` 统计相邻事件间隔小于 1 ms 的比例。允许撕裂时，系统认为已显示的两张图也可能只隔很短时间，不保证全屏每个像素都展示过完整的一帧。

#### 与独立运行的 LS 对照

外部 LS 不提供插件的源帧编号。裸跑、LS 和插件统一用 WGC 读取测试窗口里的条码及移动竖条，LS 情况只读它为探针创建的输出窗口。只有条码校验通过且竖条相位与同一帧号相差不到 0.02 帧才确认为真实帧，每个编号取第一次出现。终点是 [SystemRelativeTime](https://learn.microsoft.com/en-us/uwp/api/windows.graphics.capture.direct3d11captureframe.systemrelativetime) 给出的合成器绘制时刻。它可能漏采，同一时刻也可能交付多张图。这里的覆盖率和不同画面采样率只能反映采集结果，不能推断每帧实际显示了多久。

两套测量都不包括面板扫描和像素响应。WGC 本身也会占用 GPU，不能将它与 ETW 的数字直接相减。

#### 为什么面板读数有时更低

固定整数倍率下，面板的“插帧延迟”对应 `offset`，即计划显示真实帧的时刻减去引擎收到该帧的时刻。汇总表的 `ready` 记录从游戏帧开始到引擎收到该帧的时间。前两项都按已经排好输出计划的输入帧计算，包括后来过期的真实帧。即便两项相加，也还没有算实际提交比计划晚了多少、以及提交后到系统显示的时间。判断延迟时应看带显示记录的 `latency` 并核对 `coverage`。
