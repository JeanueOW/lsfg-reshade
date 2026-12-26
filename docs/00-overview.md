# lsfg-reshade 设计概览

本插件的目标是降低独立运行 Lossless Scaling（LS）时引入的额外帧生成延迟。它在游戏提交画面时读取后备缓冲，用用户自己安装的 `Lossless.dll` 中的计算着色器生成中间帧。

- 独立运行 LS 时，游戏提交画面后，LS 捕获窗口，在另一个进程里插帧，再由覆盖游戏的窗口输出。
- 默认的接管模式在游戏进程内完成 GPU 拷贝、插帧和输出，直接向原游戏窗口呈现。遇到兼容性问题可以改用叠加层模式。

[延迟报告](benchmarks/README.zh-CN.md)比较从探针开始一帧到首次观察到这张真实帧的窗口合成时间。它不涵盖输入硬件、面板扫描和像素响应。以下为设计目标和实现说明，具体限制见[使用说明](../README.zh-CN.md#已知限制)。

## 设计目标

1. 图形 API：D3D9、D3D10、D3D11、D3D12、OpenGL、Vulkan。x64 与 x86 都要能构建（老游戏多为 32 位）。
2. HDR：支持 scRGB（FP16）与 HDR10（PQ/BT.2020）交换链，真实帧原样输出，不经过有损转换。
3. 算法：LSFG 4；LSFG 3.1 的 Balanced 与 Performance。模式：固定倍率（1–20，可带小数）与自适应目标帧率（10–1000）。光流比例 25%–100%。
4. 画质：同一输入下，引擎输出必须与原版 DLL **逐位一致**（见 04-testing.md 的黄金数据）。
5. 初始化失败时尽量保留游戏原有的呈现路径，关闭帧生成并报告原因。
6. 不做锐化。不附加任何改变画面观感的处理。

## 明确不做

- 不分发 `Lossless.dll`、其着色器或反编译产物。运行时优先读取插件旁的副本，缺少副本时从用户的 Steam 安装记录和游戏库自动查找。
- 不绕过 LS 的授权或 Steam 校验；找不到 DLL 就停用帧生成，并写明应该放在哪里。
- 不支持 LSFG 1/2、LSFI、缩放（LS1/FSR 等）。
- 不要在带反作弊的联机游戏中使用。
- 不与其他帧生成（DLSS-G、FSR FG、NVIDIA Smooth Motion、LS 本体）叠加使用。

## 关键事实

`Lossless.dll` 的导出函数只能驱动它自己的"捕获窗口 + 叠加层"程序，没有"输入两帧、输出中间帧"的接口。所以"调用 Lossless.dll"的可行含义是：以数据文件方式加载 DLL，取出 RCDATA 里的 DXBC 着色器，由我们自己创建资源并按同样顺序调度。

## 文档

| 文件 | 内容 |
|---|---|
| [00-overview.md](00-overview.md) | 本文 |
| [01-lsfg-pipeline.md](01-lsfg-pipeline.md) | LSFG 4 / 3.1 的资源、通道、绑定与分派 |
| [02-architecture.md](02-architecture.md) | 进程内接管方案、各 API 的截取方式、线程与同步 |
| [03-color-and-pacing.md](03-color-and-pacing.md) | HDR/色彩路径、帧节奏、限帧、延迟控制 |
| [04-testing.md](04-testing.md) | 测试数据、探针、验证方法与延迟定义 |
| [benchmarks](benchmarks/README.zh-CN.md) | 0.1.0 与独立运行 LS 的延迟对比、逐轮数据与复测条件 |

## 目录结构

```
CMakeLists.txt  CMakePresets.json
docs/           设计、测试与基准数据
src/core/       LSFG 引擎：着色器包、LSFG4/3 管线、色彩转换。只依赖 D3D11，不依赖 ReShade
src/present/    呈现器：引擎线程、帧环、节奏器、限帧器、输出交换链
src/hook/       各 API 的接管与截帧：DXGI、D3D9、OpenGL、Vulkan、影子窗口
src/addon/      ReShade 入口、配置、界面、日志
tests/unit/     纯逻辑测试
tests/golden/   与原版 DLL 输出逐位比对
tests/apps/     多 API 测试程序、屏幕采集验证器（可独立构建）
tools/          组装测试沙盒、运行测试矩阵的脚本
```
