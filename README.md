# LSFG for ReShade

[简体中文](README.zh-CN.md) · [Download v0.1.0](https://github.com/JeanueOW/lsfg-reshade/releases/download/v0.1.0/lsfg-reshade-0.1.0.zip) · [Installation](#installation) · [Full benchmarks](docs/benchmarks/README.md)

**LSFG for ReShade aims to reduce the latency of Lossless Scaling Frame Generation (LSFG).** It runs frame generation inside the game, using the shaders from your own copy of Lossless Scaling.

At 57 FPS with 2× generation, our synthetic test showed lower mean latency from frame start to window composition with the add-on (**-3.72 ms on D3D11** and **-3.91 ms on D3D12** relative to standalone LS). [See the measurements and their limits](#latency).

## How it reduces latency

Standalone Lossless Scaling captures the game window, generates intermediate frames in a separate process and presents them in a window over the game. Each handoff can leave a frame waiting for the next capture or presentation opportunity.

1. **Read the frame at `Present`.** The add-on copies the game's back buffer on the GPU as the game submits it. The engine can start once the GPU has finished that copy, without waiting for a separate window capture.
2. **Present directly to the game window.** The add-on reads the LSFG shaders from `Lossless.dll` as resources and runs them in the game process. In the default Takeover mode, its output swap chain presents both real and generated frames to the game's own window.
3. **Limit queued work.** With Queue target and GPU queue both at `0`, the game waits for the engine to start processing the current frame. The add-on also schedules the next frame around expected GPU availability. This can save time under load, at the cost of some base FPS.

Interpolation still needs two real frames, and output still has to be paced. The measured difference reflects the entire setup. The experiment does not isolate the cost of each step.

## Latency

![LSFG latency with standalone Lossless Scaling and the ReShade add-on at 57 FPS and under full GPU load, for D3D11 and D3D12 at 2×, 3× and 4×.](docs/benchmarks/lsfg-latency-en.png)

**Version 0.1.0 and standalone Lossless Scaling 3.3** were tested on one RTX 4080 Laptop GPU at 2560×1600 and 240 Hz. Both used LSFG 4, 75% flow scale, sync off, queue target 0 and max frame latency 3. The add-on used Takeover with its default `0/0` queues.

For each real frame, we measured milliseconds from the start of the game frame to the first matching compositor timestamp in Windows Graphics Capture (WGC). The three rounds carry equal weight. Negative values indicate lower latency with the add-on relative to standalone LS. We calculated each difference before rounding.

### 57 FPS cap

WGC observed all 11,592 real frames in this group.

| API | Factor | Standalone LS | Add-on | Latency reduction | Three-round range |
| --- | --- | ---: | ---: | ---: | ---: |
| D3D11 | ×2 | 30.64 | 26.92 | -3.72 | -4.07 … -3.42 |
| D3D11 | ×3 | 38.36 | 30.47 | -7.89 | -15.44 … -1.49 |
| D3D11 | ×4 | 36.26 | 31.30 | -4.95 | -5.00 … -4.92 |
| D3D12 | ×2 | 30.89 | 26.98 | -3.91 | -4.37 … -3.64 |
| D3D12 | ×3 | 32.58 | 30.92 | -1.66 | -2.10 … -1.24 |
| D3D12 | ×4 | 36.99 | 31.66 | -5.33 | -5.79 … -4.84 |

The D3D11 3× result varied the most, ranging from -15.44 to -1.49 ms across three rounds. With standalone max frame latency set to 2 and the add-on left at 3, the 57 FPS ×4 mean latency changes were **-8.96 ms on D3D11** and **-4.80 ms on D3D12**.

### GPU-bound workload (uncapped)

We removed the frame cap, doubled the GPU workload per frame and increased simulated CPU work from about 3 to 6 ms. Across these six settings, base frame rates were 1.72 to 3.39 FPS lower with the add-on than with standalone LS.

| API | Factor | Standalone LS | Add-on | Latency reduction | Three-round range | Real frames seen % (LS / add-on) |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| D3D11 | ×2 | 69.70 | 41.20 | -28.50 | -30.84 … -24.29 | 84.10 / 100.00 |
| D3D11 | ×3 | 73.50 | 46.08 | -27.42 | -28.49 … -26.58 | 50.18 / 100.00 |
| D3D11 | ×4 | 75.18 | 49.49 | -25.69 | -26.88 … -23.61 | 29.39 / 94.57 |
| D3D12 | ×2 | 93.11 | 42.46 | -50.65 | -52.00 … -49.92 | 73.79 / 100.00 |
| D3D12 | ×3 | 96.99 | 47.64 | -49.35 | -53.86 … -40.78 | 49.04 / 100.00 |
| D3D12 | ×4 | 89.90 | 50.80 | -39.10 | -39.85 … -37.83 | 44.95 / 96.42 |

**The means cover only real frames WGC identified.** For example, at D3D11 ×4, WGC identified 29.39% of real frames with standalone LS and 94.57% with the add-on. These percentages cannot tell us the latency of unseen frames or the actual drop rate.

Both synthetic SDR tests exclude mouse hardware, panel scanout and pixel response. The [full report](docs/benchmarks/README.md) covers 186 runs, including baselines, P95, coverage, 40 and 90 FPS caps and GPU-bound workloads. [Download the per-frame data and analysis script](https://raw.githubusercontent.com/JeanueOW/lsfg-reshade/main/docs/benchmarks/lsfg-reshade-0.1.0-latency.zip).

## Features

- LSFG 4 and LSFG 3.1 Balanced and Performance. Choose a fixed multiplier from 1× to 20×, including fractional values, or an adaptive target FPS.
- Direct3D 9, 10, 11 and 12, OpenGL, and Vulkan in 32-bit and 64-bit games.
- HDR10 and scRGB. Real frames retain their original pixels. In engine tests, all 195 generated images matched the reference outputs byte for byte. In a separate HDR10 conversion test, the maximum error was one code value per channel.
- English and Simplified Chinese settings, a toggle hotkey and an optional overlay for compatibility.

## Requirements

- Windows 10 version 1703 or later and a Direct3D 11 GPU. Only NVIDIA GPUs have been tested so far.
- Your own, legitimate copy of [Lossless Scaling](https://store.steampowered.com/app/993090/). The add-on needs the file `Lossless.dll` from it. Tested with version 3.3.
- [ReShade](https://reshade.me) 6.9.1 or a later 6.x version, in the edition **with full add-on support**.

The add-on contains neither `Lossless.dll` nor its shaders. It only reads them from your own copy at run time.

> [!WARNING]
> **Do not use this in online games with anti-cheat.** Both the full add-on edition of ReShade and this add-on modify the game process, which can be taken for cheating and get your account banned.

## Installation

Download and extract [`lsfg-reshade-0.1.0.zip`](https://github.com/JeanueOW/lsfg-reshade/releases/download/v0.1.0/lsfg-reshade-0.1.0.zip). Choose the file that matches the game process, regardless of your Windows architecture.

1. Run the ReShade installer and choose the game and its graphics API. You don't need any effect packages.
2. Put `lsfg.addon64` into the folder that contains ReShade, usually the one with the game's exe. For 32-bit games use `lsfg.addon32`.
3. Install Lossless Scaling through Steam. The add-on finds `Lossless.dll` automatically. You can leave the standalone app closed.
4. Start the game, press Home to open ReShade, and go to the **LSFG** tab. A green status means that frames are being generated. Check **Details** for the DLL path in use.

The add-on first checks for `Lossless.dll` beside `lsfg.addon64` or `lsfg.addon32`. If absent, it checks Steam's installation records, the default library and additional libraries. To pin a version or if discovery fails, place your own copy beside the add-on. Both architectures use the same DLL. The legacy `DllPath` setting is ignored.

A local copy takes precedence even if it is damaged or incompatible. In that case the add-on reports an error. Move that copy out of the add-on folder and restart the game to use the Steam installation again.

The first time you use it in each game, the graphics driver has to compile the shaders. It is normal that there are no generated frames for the first second or two.

## Settings

Hover over a setting for an explanation. Settings are stored in the `[LSFG]` section of `ReShade.ini`.

The interface follows ReShade's language selection. When no language is set, it uses the preferred Windows UI language of the current thread. Chinese locales get Simplified Chinese. Other locales get English. Logs stay in English for troubleshooting.

Saved settings take precedence over new defaults. To apply all defaults after an upgrade, choose **Advanced → Restore defaults**. This preserves your hotkey.

| Setting | Meaning |
|---|---|
| Algorithm | LSFG 4 looks best. LSFG 3.1 Performance is the lightest on the GPU |
| Mode | Fixed: every real frame becomes this many frames. Adaptive: always fill up to a target frame rate |
| Flow scale | Lower values need less GPU time but track motion more coarsely. The automatic value suits most games |
| UI detection | Reduces smearing of crosshairs, health bars and other static UI |
| Output | Takeover uses the game's own window by default. Try Overlay for compatibility. Restart the game after changing modes |
| Sync | Off has the lowest latency and suits G-SYNC and FreeSync displays. Choose Default if you see tearing |
| Auto frame limit | Keeps the generated frame rate within the refresh rate of the display. Off by default |
| Max frame latency | How many frames can queue in the output swap chain. Defaults to 3 |
| Queue target | Defaults to 0. The game waits until the engine starts processing the current frame |
| GPU queue | Defaults to 0. The add-on schedules CPU work closer to when the GPU is expected to be free. This may reduce base FPS |

## Getting the lowest latency

- Start with the default `0/0`. If base FPS drops, especially on D3D9 or D3D10, try Queue target 1 with GPU queue 0. Check both base FPS and frame spacing.
- Turn off all other frame generation: DLSS and FSR frame generation in the game, Smooth Motion in the driver, and Lossless Scaling itself.
- Keep the output within the refresh rate of the display. At 240 Hz and 2x, for example, the game should run at 120 FPS or less. Use the limiter of the game or turn on Auto frame limit.
- Don't limit the frame rate with RTSS or the graphics driver, since they count the generated frames too.
- If the GPU can't keep up, lower the game's graphics settings first and the flow scale second.

## Known limitations

- Rebuilding the output swap chain after device loss can cause a brief pause or skipped images.
- Exclusive full screen is replaced with a borderless window. If the game asks for another resolution than the desktop has, the display mode changes temporarily, as it does in exclusive full screen.
- ReShade effects, the ReShade overlay and the Steam overlay are part of the game's image, so they are interpolated with it.
- Direct3D 9 games run as D3D9Ex, which is needed to share images. A few games may not support that. You can turn off the D3D9Ex upgrade for them, but then there is no frame generation.
- OpenGL 3.0 or later is required.
- UWP apps and protected content are not supported.
- With the overlay, generated frames may stay invisible when an OpenGL or Vulkan game enters real exclusive full screen. Use a borderless window instead.

## Troubleshooting

| Problem | What to do |
|---|---|
| `Lossless.dll` is not found | Right-click Lossless Scaling in Steam and select Manage → Browse local files. Copy the DLL beside the add-on, then restart the game |
| Unknown shaders in `Lossless.dll` | Your version of Lossless Scaling has different shaders. The add-on needs an update |
| Frames are generated, but the picture or the mouse is wrong | Set Output to Overlay under Advanced and restart the game |
| The game doesn't start or crashes | Add `Presentation=none` to the `[LSFG]` section of `ReShade.ini` to see whether this add-on is the cause |
| There is no LSFG tab | Check that ReShade is the full add-on edition, that the add-on has the same bitness as the game, and that it is in the right folder |

`ReShade.log` in the folder of ReShade has more details. Search for `LSFG`.

## Building

You need Visual Studio 2022 with the C++ desktop workload, CMake 3.21 or later, Ninja and the Vulkan SDK. Open a new PowerShell session after installing the SDK and check that `VULKAN_SDK` points to its installation directory.

```powershell
./tools/build.ps1 -Preset x64-release   # or x86-release
./tools/package.ps1                     # builds both and packs them into dist/
```

Tests that require `Lossless.dll` look in `.deps`. Supply your own copy to run them. The byte-for-byte image tests also require private reference captures and will be skipped without them. The [benchmark report](docs/benchmarks/README.md) explains how to reproduce the latency tables offline.

See the [design overview](https://github.com/JeanueOW/lsfg-reshade/blob/v0.1.0/docs/00-overview.md) for more details (in Chinese).

## Notices

This project is not affiliated with or endorsed by the developer of Lossless Scaling. Please buy and use a legitimate copy.

It uses the [ReShade](https://github.com/crosire/reshade) add-on API, [MinHook](https://github.com/TsudaKageyu/minhook), [Dear ImGui](https://github.com/ocornut/imgui), [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) and [Vulkan-Utility-Libraries](https://github.com/KhronosGroup/Vulkan-Utility-Libraries). Their licenses are in `THIRD_PARTY_NOTICES.txt` in the release package.
