# LSFG for ReShade

[English](README.md) · [下载 v0.1.0](https://github.com/JeanueOW/lsfg-reshade/releases/download/v0.1.0/lsfg-reshade-0.1.0.zip) · [安装](#安装) · [完整实测报告](docs/benchmarks/README.zh-CN.md)

**LSFG for ReShade 的目标是降低 Lossless Scaling 帧生成（LSFG）的延迟。** 插件从你自己的 Lossless Scaling 中读取着色器，直接在游戏进程内生成中间帧。

在 57 FPS、2 倍帧生成的合成测试中，插件缩短了从游戏开始一帧到窗口合成的时间。与独立运行的 LS 相比，平均延迟变化为 **D3D11 -3.72 ms、D3D12 -3.91 ms**。[查看实测条件和结果](#延迟)。

## 为什么能降低延迟

独立运行的 Lossless Scaling 先捕获游戏窗口，在另一个进程里生成中间帧，再通过覆盖游戏的窗口输出。画面在这些步骤之间传递时，可能需要等待下一次捕获或呈现。

1. **在游戏调用 `Present` 时取帧。** 游戏提交画面时，插件直接在 GPU 上复制后备缓冲。复制完成后，引擎就能处理这一帧，省去等待另一个程序捕获窗口的时间。
2. **直接向游戏窗口输出。** 插件以资源方式读取 `Lossless.dll` 中的 LSFG 着色器，在游戏进程内执行。默认的“接管窗口”模式通过自己的输出交换链，将真实帧和生成帧直接呈现到游戏窗口。
3. **减少排队。** 待处理帧和 GPU 排队帧默认都是 `0`。游戏等引擎开始处理当前帧后再继续，插件还会按 GPU 预计空闲的时间安排下一帧。显卡满载时，这样做可能降低延迟，也可能牺牲一些基础帧率。

插帧仍然需要前后两张真实帧，输出也需要按节奏安排。下方测到的是整套方案的差值，无法单独归因于某一步。

## 延迟

**0.1.0 与独立运行的 Lossless Scaling 3.3** 在同一台 RTX 4080 Laptop 上对照。探针限到 57 FPS，2560×1600、240 Hz。双方都用 LSFG 4、75% 光流比例、关闭同步、队列目标 0、最大帧延迟 3。插件采用默认的 `0/0` 队列并接管游戏窗口。

下表统计从游戏开始一帧到 Windows Graphics Capture（WGC）首次识别该真实帧的合成时间，单位为毫秒。表内 11,592 张真实帧均被识别。每项 3 轮，按轮等权，先作差再舍入。以独立运行的 LS 为基准，负值表示插件延迟更低。

| API | 倍率 | 原版 LS | 插件 | 延迟减少 | 三轮范围 |
| --- | --- | ---: | ---: | ---: | ---: |
| D3D11 | ×2 | 30.64 | 26.92 | -3.72 | -4.07 … -3.42 |
| D3D11 | ×3 | 38.36 | 30.47 | -7.89 | -15.44 … -1.49 |
| D3D11 | ×4 | 36.26 | 31.30 | -4.95 | -5.00 … -4.92 |
| D3D12 | ×2 | 30.89 | 26.98 | -3.91 | -4.37 … -3.64 |
| D3D12 | ×3 | 32.58 | 30.92 | -1.66 | -2.10 … -1.24 |
| D3D12 | ×4 | 36.99 | 31.66 | -5.33 | -5.79 … -4.84 |

D3D11 的 3 倍结果波动最大，三轮的延迟变化范围为 -15.44 至 -1.49 ms。将原版的最大帧延迟改为 2、插件保留 3 时，57 FPS ×4 的平均延迟变化为 D3D11 **-8.96 ms**、D3D12 **-4.80 ms**。

这组 SDR 合成负载测试未包含鼠标硬件、面板扫描与像素响应。满载时 WGC 会漏采部分真实帧，均值只代表成功识别的样本。[完整报告](docs/benchmarks/README.zh-CN.md)包含 186 次主测，列出了裸跑基线、P95、覆盖率、40 和 90 FPS 上限及满载结果。[下载逐帧数据和复算脚本](https://github.com/JeanueOW/lsfg-reshade/releases/download/v0.1.0/lsfg-reshade-0.1.0-latency.zip)。

## 功能

- 支持 LSFG 4、LSFG 3.1 均衡版和性能版。固定倍率可设为 1–20 倍，支持小数，也可按目标帧率自适应调整。
- 支持 Direct3D 9、10、11、12，OpenGL 和 Vulkan，兼容 32 位和 64 位游戏。
- 支持 HDR10 和 scRGB。真实帧保留原始像素。引擎测试中 195 张生成帧与原版参考结果逐位一致。另测 HDR10 颜色转换时，生成帧与高精度参考图每通道相差最多 1 级。
- 界面自动切换英文或简体中文，可绑定开关快捷键，遇到兼容性问题可选叠加层模式。

## 需要准备

- Windows 10 1703 或更新版本，支持 Direct3D 11 的显卡。目前只在 NVIDIA 显卡上测试过。
- 你自己的正版 [Lossless Scaling](https://store.steampowered.com/app/993090/)，插件要用到其中的 `Lossless.dll`。测试版本为 3.3。
- [ReShade](https://reshade.me) 6.9.1 或更新的 6.x 版本，必须是**带完整插件支持**（with full add-on support）的那一个。

本插件不包含 `Lossless.dll`，也不包含它的着色器，只在运行时读取你自己的那一份。

> [!WARNING]
> **不要在带反作弊的联机游戏里使用。** 完整插件版的 ReShade 和本插件都会改动游戏进程，可能被当作作弊而封号。

## 安装

下载并解压 [`lsfg-reshade-0.1.0.zip`](https://github.com/JeanueOW/lsfg-reshade/releases/download/v0.1.0/lsfg-reshade-0.1.0.zip)。插件位数以游戏进程为准。

1. 运行 ReShade 安装程序，选择游戏和它使用的图形 API。效果包可以不装。
2. 把 `lsfg.addon64` 放进 ReShade 所在的文件夹，通常就是游戏 exe 所在的文件夹。32 位游戏用 `lsfg.addon32`。
3. 确认已在 Steam 安装 Lossless Scaling。插件会自动查找 `Lossless.dll`，无需启动 Lossless Scaling。
4. 启动游戏，按 Home 打开 ReShade，切到 **LSFG** 标签页。绿色状态表示正在生成帧。在“详细信息”里可以查看实际使用的 DLL 路径。

插件先检查 `lsfg.addon64` 或 `lsfg.addon32` 旁边的 `Lossless.dll`，没有时再查 Steam 安装记录、默认库和其他游戏库。需要固定 DLL 版本或自动查找失败时，可将自己的 DLL 放在插件旁边。32 位和 64 位游戏使用同一个文件。旧的 `DllPath` 配置会被忽略。

本地副本优先，即使它损坏或版本不匹配也会保留并提示错误。要重新使用 Steam 安装的版本，请把本地副本移出插件目录，再重启游戏。

每个游戏第一次使用时，显卡驱动要编译着色器，开头一两秒没有生成的帧，这是正常的。

## 设置

把鼠标停在任意一项上，可以看到说明。设置保存在 `ReShade.ini` 的 `[LSFG]` 一节。

界面跟随 ReShade 的语言选择。没有指定时，按 Windows 提供给当前线程的首选界面语言选择。中文环境显示简体中文，其他语言显示英文。日志保留英文，便于搜索错误信息。

新默认值只适用于没有保存过相应选项的游戏。升级后如需采用全部新默认值，可在“高级”里点击“恢复默认”，已绑定的快捷键会保留。

| 设置 | 说明 |
|---|---|
| 算法 | LSFG 4 画质最好；LSFG 3.1 性能版最省显卡 |
| 模式 | 固定倍率：每个真实帧变成几帧。自适应：始终补到目标帧率 |
| 光流比例 | 越低越省显卡，运动细节也越粗。自动值适合多数情况 |
| 界面检测 | 减轻准星、血条等静止界面的拖影 |
| 输出方式 | 默认接管游戏窗口。遇到兼容性问题可尝试叠加层，重启游戏后生效 |
| 同步 | 关闭时延迟最低，适合 G-SYNC 和 FreeSync 屏幕。看到撕裂时改成“默认” |
| 自动限帧 | 让生成后的帧率不超过屏幕刷新率。默认关闭 |
| 最大帧延迟 | 输出交换链允许排队的帧数，默认 3 |
| 待处理帧 | 默认 0。游戏等引擎开始处理当前帧后再继续 |
| GPU 排队帧 | 默认 0。插件按 GPU 预计空闲的时间安排下一帧 CPU 工作，可能降低基础帧率 |

## 怎样得到最低延迟

- 先用默认的 `0/0`。如果基础帧率下降，尤其在 D3D9、D3D10 游戏中，可把待处理帧改为 1，保留 GPU 排队帧为 0。留意基础帧率和输出间隔。
- 关闭其他帧生成：游戏自带的 DLSS 与 FSR 帧生成、显卡驱动的 Smooth Motion，以及 Lossless Scaling 本身。
- 输出帧率不要超过屏幕刷新率。例如 240 Hz 屏幕使用 2 倍时，游戏应该在 120 FPS 以内。可以用游戏自带的限帧，也可以打开本插件的“自动限帧”。
- 不要用 RTSS 或显卡驱动限帧，它们会把生成的帧也算进去。
- 显卡太吃力时，先降低游戏画质，再降低光流比例。

## 已知限制

- 显卡设备丢失后，重建输出交换链期间可能短暂停顿或跳过画面。
- 游戏的独占全屏会改用无边框全屏实现。分辨率与桌面不同时，会像独占全屏一样临时切换屏幕分辨率。
- ReShade 特效、ReShade 界面和 Steam 叠加层画在游戏画面上，会一起参与插帧。
- Direct3D 9 游戏会以 D3D9Ex 方式运行，否则无法共享画面。极少数游戏不兼容，这时可以关闭“升级 D3D9Ex”，但也就不能生成帧。
- OpenGL 需要 3.0 或更高版本。
- 不支持 UWP 程序和受保护的内容。
- 使用叠加层时，如果 OpenGL 或 Vulkan 游戏进入真正的独占全屏，生成的画面可能不显示，请改用无边框窗口。

## 出问题时

| 现象 | 处理 |
|---|---|
| 提示找不到 `Lossless.dll` | 在 Steam 里右键 Lossless Scaling → 管理 → 浏览本地文件，把 DLL 复制到插件旁边，再重启游戏 |
| 提示着色器与本插件不匹配 | 你的 Lossless Scaling 版本改动了着色器，需要等插件更新 |
| 有帧生成，但画面或鼠标不正常 | 在“高级”里把输出方式改成“叠加层”，重启游戏 |
| 游戏无法启动或崩溃 | 在 `ReShade.ini` 的 `[LSFG]` 一节写上 `Presentation=none`，看是否与本插件有关 |
| 没有 LSFG 标签页 | 确认 ReShade 是完整插件版，插件的位数与游戏一致，并且放对了文件夹 |

更多线索在 ReShade 所在文件夹的 `ReShade.log` 里，搜索 `LSFG`。

## 从源码构建

需要 Visual Studio 2022（C++ 桌面开发）、CMake 3.21 以上、Ninja 和 Vulkan SDK。安装 SDK 后重新打开 PowerShell，检查 `VULKAN_SDK` 是否指向安装目录。

```powershell
./tools/build.ps1 -Preset x64-release   # 或 x86-release
./tools/package.ps1                     # 构建两种架构并打包到 dist/
```

依赖 `Lossless.dll` 的测试从 `.deps` 文件夹读取你自己的副本。逐位比对测试还需要未随项目分发的参考图，缺失时会跳过。延迟表格可以按[实测报告](docs/benchmarks/README.zh-CN.md)里的步骤离线复算。

实现细节见[设计概览](https://github.com/JeanueOW/lsfg-reshade/blob/v0.1.0/docs/00-overview.md)。

## 声明

本项目与 Lossless Scaling 的作者没有关系，也未经其认可。请购买并使用正版。

使用的开源组件：[ReShade](https://github.com/crosire/reshade) 插件接口、[MinHook](https://github.com/TsudaKageyu/minhook)、[Dear ImGui](https://github.com/ocornut/imgui)、[Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) 与 [Vulkan-Utility-Libraries](https://github.com/KhronosGroup/Vulkan-Utility-Libraries)。许可证见发布包里的 `THIRD_PARTY_NOTICES.txt`。
