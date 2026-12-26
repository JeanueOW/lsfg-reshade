# fgprobe、fgverify 和 fglatency

在对应架构的 VS 2022 开发者命令行中进入本目录。x86 用 `vcvarsamd64_x86.bat`，x64 用 `vcvars64.bat`。需要 Windows SDK 10.0.26100、Vulkan SDK（头文件和 glslc）、CMake、Ninja 和 7-Zip。

```powershell
cmake --preset x64-release
cmake --build --preset x64-release
ctest --test-dir ../../build/apps-x64-release --output-on-failure
```

也支持 `x64-debug`、`x86-release` 和 `x86-debug`。独立构建带有离线测量测试，有 Python 3.9 或更新版本时会一起检查延迟分析。由其他工程调用 `add_subdirectory(tests/apps)` 时只添加三个工具与空插件。

## 串行运行

以下命令在仓库根目录用 PowerShell 执行。默认使用 x64 Release，每例测量 5 秒。第一条跑裸测，第二条加载空插件，第三条组合不同配置。

```powershell
./tools/run_probe.ps1 -Bare -Api d3d9,d3d9ex,d3d10,d3d11,d3d12,opengl,vulkan
./tools/run_probe.ps1 -Arch x86 -Api d3d9,opengl,vulkan
./tools/run_probe.ps1 -Bare -Cases @(
    @{Api='d3d11'; ProbeArgs=@('--swap','discard','--buffers','1')}
    @{Api='d3d12'; Script='resize'; ProbeArgs=@('--waitable','--vsync','1')}
    @{Api='vulkan'; Script='recreate'}
)
```

- `-Addon <path>` 替换空插件，`.deps/Lossless.dll` 会一起放到它旁边。用例里的 `Dll=''` 让插件从 Steam 自动查找，配合 `Actions='no_steam'` 测试完全找不到的情况。`Dll='<path>'` 可以换成不兼容的文件。`-Config @{Enabled=1; Multiplier=2}` 写入 ReShade.ini 的 LSFG 段。验证预期独立指定，例如 `-AllowGenerated -Multiplier 2` 或 `-AllowGenerated -TargetFps 144`。
- 默认窗口为 1280×540，左侧留出 448 像素供 RTSS 使用。测试画面为右侧完整的 832×540 区域。无外部 OSD 时使用 `-Size 960x540 -Gutter 0` 检查窗口全部 RGB 像素。留白后宽度至少 640，窗口高度至少 240。
- `-Script` 支持 resize、fullscreen、recreate、minimize、jitter、hitch、gpuhitch。gpuhitch 让 GPU 卡住 250 ms。fullscreen 会请求前台，在 DXGI、D3D9 上会请求桌面分辨率的独占全屏，其他后端覆盖当前显示器，通常约 1 秒后恢复。
- `-ProbeArgs` 透传 `--format`、`--swap`、`--buffers`、`--vsync`、`--waitable`、`--cpu-ms`、`--gpu-ms`、`--gpu-load`、`--language`、`--debug`。`--language en-US` 让探针进程以为 Windows 是英文，用来检查界面语言。`--gpu-ms 10` 让每帧的着色器占用 GPU 约 10 ms，启动时自动标定，支持 D3D11、D3D12、Vulkan 和 OpenGL。D3D9 默认 BGRA8，OpenGL 使用双缓冲 RGBA8，Vulkan 默认 BGRA8。DXGI 的 flip 模式使用线性交换链格式和可选 sRGB RTV。GPU 负载 0–100 控制重复绘制次数，按像素总量和命令数封顶。D3D11、D3D12 的调试开关会检查设备消息队列，其他注入模块产生的警告同样会导致失败。
- `make_sandbox.ps1` 返回 Directory 和 Environment。Vulkan 层变量只在测试进程运行期间生效。脚本恢复环境并保留沙盒和 `sandbox/results/<run>/<case>/` 的时序、验证 CSV、汇总和 ReShade 日志。安装包只解压，哈希保存在 `.deps/reshade/SHA256SUMS`。
- `run_probe.ps1` 对比两个 CSV，整数倍率要求每个真实帧都出现（`hidden` 除外），所有模式检查 QPC 顺序。任一用例失败时返回 1。

## 单独使用

```powershell
$b = Resolve-Path ./build/apps-x64-release
& "$b/fgverify.exe" --fps 60 --gutter 448 --log "$b/verify.csv" --launch "$b/fgprobe.exe" --api d3d11 --seconds 5 --size 1280x540 --gutter 448 --log "$b/probe.csv"
```

`--launch` 后面都是探针命令。也可以改成 `--hwnd 0x...`，仅允许附加到 fgprobe 窗口。验证器退出码 0 表示通过，1 表示测量不符，2 表示参数、进程或采集错误。日志中的 WGC 时间戳单位为 100 ns，探针日志中的 QPC 频率单独给出。

条码使用 0xA7、24 位大端帧号和 CRC-8/ATM。竖条宽 24 像素，每帧前移 8 像素。验证器围绕亮度最高的列展开环形坐标，用灰阶加权质心换算内容时刻。即使继承了有效条码，偏离整数位置的竖条仍按插帧检查。SDR 真实帧逐像素检查，`--hdr` 跳过 RGB 对比。

`startup` 包含首帧前的空画面和 ReShade 预热用的第 0 帧。`repeat` 是 WGC 重送的逐像素完全相同的画面（含生成帧）。`resize` 标记尺寸变化时的上一个缓冲区或不完整的过渡画面，每次变化最多等待 100 ms。它们都保留在 CSV 中，不计入内容帧率。常规测试检查输出帧率与固定倍率误差均在 ±2% 内。脚本用例传入 `--variable`，固定倍率以输出帧数和真实帧数之比验收，同时报告包含停顿的墙钟帧率。指定 `--target-fps` 始终按墙钟帧率验收。

## D3D11 帧生成验收

先单独构建测试程序，再从仓库根目录运行。各组串行执行，计时期间不要同时编译。

用 `./tools/run_m3.ps1 -Group rates` 运行一组固定用例。可选 `control`、`rates`、`blt1`、`blt2`、`flip1`、`flip2`、`window`、`fullscreen`、`timing`、`faults`、`switch`、`color`、`x86`、`steam`、`steam32`、`ui`。四组交换链用例按 discard、sequential、flip_seq、flip_discard 排序，每组连续五项。全屏测试单独执行。`ui` 分别以中文和英文保存测试窗口到 `sandbox/results/ui.zh-CN.png` 和 `ui.en-US.png`。

`steam` 和 `steam32` 要求已用 Steam 安装 LS，并准备好 `.deps/Lossless.dll`。两者分别运行 64 位和 32 位探针，先检查不复制 DLL 时是否从 Steam 找到，再检查同目录副本是否优先。两次都必须实际插帧。`faults` 独立模拟找不到 DLL，不要求卸载 LS。

```powershell
$addon = './build/x64-release/lsfg.addon64'
./tools/run_probe.ps1 -Addon $addon -Trace -AllowGenerated -Cases @(
    @{Multiplier=2; Config=@{Enabled=1;Multiplier=2}}
    @{Multiplier=2.5; Config=@{Enabled=1;Multiplier=2.5}}
    @{TargetFps=144; Config=@{Enabled=1;Mode='adaptive';TargetFps=144}}
)
./tools/run_probe.ps1 -Addon $addon -Trace -AllowGenerated -Multiplier 2 -Config @{Enabled=1;Multiplier=2} -Script resize
./tools/run_probe.ps1 -Addon $addon -Trace -Switching -Seconds 9 -Config @{Enabled=1;Multiplier=2} -Actions '6:Enabled=0;7:Enabled=1;8:Algorithm=3;9:Algorithm=3p;10:Multiplier=3;11:FlowScale=75;12:Algorithm=4;13:Multiplier=2'
./tools/check_lifetime.ps1
```

- `-Trace` 在每个用例目录记录 `trace.csv`。用 `python tools/trace_summary.py <结果目录>` 汇总。实际时刻为调用 Present 前的 QPC，计划与实际之差按绝对值统计，排除预热。直通没有计划时刻。WGC 延迟由真实帧采集时间减去探针 Present 前的 QPC 得出。
- `-Actions` 设置进程环境变量 `LSFG_RESHADE_TEST`。时间从接管后第一帧算起，包括预热。可用 `keyed`、`debug`、`fail_create`、`6.2:fail_device`、`overlay`，分号分隔。设备移除只模拟引擎错误。热键配置 `ToggleKey` 为十进制虚拟键码加修饰键掩码，例如 `87+5` 表示 Ctrl+Alt+W，Ctrl、Shift、Alt 分别为 1、2、4。
- D3D11 支持 `--present1` 和 blt 的 `--msaa`（4 倍）。`--cycles 100` 在同一设备上重建交换链，含预热，采样句柄、GDI、USER 和本地显存。
- 轨道左右各留 96 像素，避免屏幕边界破坏光流质心。`wrap` 标记跨越轨道边缘的生成帧，只计数。WGC 可在同一刷新时刻交付不同内容，用 `timestamp_ties` 单列。内容时间仍须严格递增。小数和自适应模式检查平均间隔误差不超过 2%，标准差小于半个目标间隔。整数模式逐个检查相位误差小于半步。
- 窗口变化时 ReShade 会重新显示启动横幅。相关脚本用 `--top 96` 下移完整测试图案。重置时不能跨尺寸插帧，若第二帧仍处在后台创建期间，必须由 `-Trace` 证实该真实帧确为直通。尺寸变化前的最后一帧可能到窗口变化之后才显示，这时只能采到拉伸的画面，单独计为 `hidden`。引擎重新启动时可能跳过迟到的一帧，变化后的前 4 帧内允许一次，`trace.csv` 里必须有对应的 `dropped`，也计入 `hidden`。真实帧逐像素和连续性检查不变。`-Switching` 用于运行时切换整数倍率，按每对真实帧间的实际输出数检查各相位，同时检查动作日志、过期帧和最长呈现间隔。
- `--borderless` 让探针覆盖整个主屏幕，`--gpu-rate <n>` 直接给出每毫秒的着色器循环数，不再标定，使多次运行的 GPU 负载完全相同。这两项供延迟测试使用。
- `fgverify --snapshot <png>` 只保存自身启动或已核实的 fgprobe 窗口第 6 秒的画面，跳过图案验收。配合 `make_sandbox.ps1 -Panel` 把 ReShade 停靠在右侧，避免 RTSS 盖住设置。

## 延迟复测

在仓库根目录使用 PowerShell 7。准备好自己的 `.deps/Lossless.dll`。先构建插件和探针。下列命令会反复在主屏打开无边框测试窗口，期间要保持前台，并停止其他计时或高负载任务。每个测试进程先预热 5.3 秒，再采样指定时长。建议在空闲时分批运行。

```powershell
./tools/build.ps1 -Preset x64-release
./tools/build.ps1 -Preset x64-release -Apps
$pm = (Resolve-Path './.deps/PresentMon-2.3.1-x64.exe').Path
$cases = @('takeover2-full-q0g0','takeover2-full-q1g1','takeover2-light-q0g0','takeover2-light-q1g1',
           'takeover4-full-q0g0','takeover4-full-q1g1','takeover4-light-q0g0','takeover4-light-q1g1',
           'bare-full','bare-light')
$dir = 'sandbox/results/etw'
./tools/latency.ps1 -Cases $cases -PresentMon $pm -Seconds 8 -Rounds 6 -Results $dir
python tools/latency_summary.py $dir
```

- `-PresentMon` 接受 [PresentMon 2.3.1 控制台程序](https://github.com/GameTechDev/PresentMon/releases/tag/v2.3.1)的路径。需要有权创建 ETW 会话。只记录 `fgprobe.exe`，不记录键鼠输入，不启用画面采集。插件轨迹中的帧号包括预热，和探针的 `present_id` 一致。分析脚本要求同一个交换链的事件逐个匹配，排除影子窗口。帧在到期时未提交、或提交后未显示，均不计入真实帧延迟。
- 不传 `-PresentMon` 时，通过 Windows Graphics Capture 实际解码测试窗口画面。原版 LS 的输出使用这种方式。条码和竖条从左侧 448 像素、上方 480 像素以外开始绘制和读取，以避开常见的叠加提示。主屏至少需要 1088×720。失去焦点或配置不符时检查本次目录的记录。
- 用例中的 `q` 代表待处理帧，`g` 代表 GPU 排队帧。插件固定最大帧延迟 3、关闭同步和自动限帧。默认使用 D3D11，另可传 `-Api d3d12`。通过 `-GpuRate` 给另一批实验复用相同的着色器循环数。省略时按裸跑约 60 FPS 标定一次，随后复用本目录的 `rate.txt`。更改 API、二进制、计时方式或时长时使用新目录。
- `light` 每帧模拟 3 ms CPU 工作，GPU 工作量取满载时的大约一半，游戏按帧开始时刻限制到 57 FPS。`full` 为 6 ms CPU 工作和全量着色器循环，传入 `--fps 0` 完全取消探针限帧。每轮反转用例顺序，首尾各去掉 10 个输入帧。用 `--partial` 只查看已完成的记录。

### 复测混合队列、D3D12 与自动光流比例

在本机为每种图形 API 单独标定，再通过 `-GpuRate` 沿用相同 API 的结果。各组使用单独目录，避免把不同条件下的测量合并。

```powershell
$rate = [double](Get-Content "$dir/rate.txt")
$mixed = 'sandbox/results/mixed'
$cases = @('takeover2-full-q0g1','takeover2-full-q1g0','takeover4-full-q0g1','takeover4-full-q1g0')
./tools/latency.ps1 -Cases $cases -PresentMon $pm -Seconds 8 -Rounds 4 -GpuRate $rate -Results $mixed
$dx12 = 'sandbox/results/dx12'
$cases = @('bare-full','takeover2-full-q0g0','takeover2-full-q1g1','takeover4-full-q0g0','takeover4-full-q1g1')
./tools/latency.ps1 -Api d3d12 -Cases $cases -Seconds 6 -Rounds 4 -Results $dx12 -PresentMon $pm
$automatic = 'sandbox/results/auto'
$cases = @('takeover2-full-q0g0','takeover2-full-q1g0','takeover2-full-q1g1',
           'takeover4-full-q0g0','takeover4-full-q1g0','takeover4-full-q1g1')
./tools/latency.ps1 -FlowScale 0 -Cases $cases -Seconds 6 -Rounds 4 -GpuRate $rate -Results $automatic -PresentMon $pm
python tools/latency_summary.py $mixed $dx12 $automatic
```

延迟工具默认将光流比例固定为 75%，以便和原版 LS 匹配。传 `-FlowScale 0` 测插件的自动模式，画面高 1600 像素时自动选 70%。也可指定 25 到 100 的整数百分比。原版 LS 对照需要固定比例。

### 与独立运行的 Lossless Scaling 对照

先正常退出 Lossless Scaling，设置 `$ls` 为原版程序所在目录。仅带 `ls` 的测试会启动它。脚本会备份本机设置、临时关闭其他配置的自动缩放，用专属配置启动测试程序，并在结束时关闭 LS、还原并校验原文件。强行终止 PowerShell 可能阻止恢复，备份在 `sandbox/latency/Settings-*.backup.xml`。不要公开这些备份和 ReShade 日志。

需要提前结束时，在另一个 PowerShell 终端执行 `New-Item -ItemType File -Path sandbox/latency/stop-after-round`。脚本跑完本轮后会正常关闭原版并恢复设置。继续前移走该文件。每次只对同一结果目录追加完整轮次。

```powershell
foreach ($api in 'd3d11','d3d12') {
    $wgc = "sandbox/results/compare-$api"
    ./tools/latency.ps1 -CompareLS -Api $api -LosslessScaling $ls -Seconds 6 -Rounds 3 -FlowScale 75 -Results $wgc
    python -B tools/latency_summary.py $wgc
}
```

`-CompareLS` 每轮 31 次。`light` 和 `full` 各测 2、3、4 倍，`cap40` 测 40 FPS ×4，`cap90` 测 90 FPS ×2。后两组只改 `light` 的帧率上限。每一负载都有裸跑基线。插件接管使用 `0/0`、最大帧延迟 3。`wgc0m3` 指原版 LS 使用 WGC、Queue Target 0、最大帧延迟 3，另测最大帧延迟 1，4 倍还测 2。双方 DLL 的 SHA-256 必须相同。

想先跑一次短对照，可用 `-Cases 'bare-light','ls2-light-wgc0m3','takeover2-light-q0g0'` 代替 `-CompareLS`，只跑一轮并指定新目录。`-Rounds` 表示追加的轮数。同一组建议偶数轮，奇数轮正序、偶数轮逆序。使用 `--partial` 检查进度。正式汇总会检查整组是否齐全。

每组有独立的 `run.json` 和 `rounds.csv`。`ls-pairs.csv` 按轮次、倍率和负载配对，以独立运行的 LS 为基准。`latency` 为负值表示插件延迟更低，最后两列分别为双方的覆盖率。`pairs.csv` 仅用于有 `1/1` 与 `0/0` 的队列实验。解读方法见[测试说明](../../docs/04-testing.md#9-延迟测量)。

本次发布保留每种 API 最先完成的 3 轮，顺序为正、反、正。主测使用系统 DXGI。若 LS 安装目录含有额外的 dxgi.dll，工具会把哈希写入 external_dxgi，建议单独保存该组结果。
