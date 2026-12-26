# LSFG for ReShade 0.1.0 latency measurements

[简体中文](README.zh-CN.md)

We compared standalone Lossless Scaling 3.3 with the add-on in Takeover mode. **The main test measures time from the start of a probe frame to the compositor timestamp of its first matching real image in Windows Graphics Capture (WGC).** Times are in milliseconds. Negative values indicate lower latency with the add-on relative to standalone LS. Mouse hardware, panel scanout and pixel response are outside the measurement.

At 57 FPS ×2, the mean latency changes were **-3.72 ms on D3D11** and **-3.91 ms on D3D12**. Some 3× and 4× settings varied more across runs. Both APIs use the first three completed rounds in forward, reverse and forward order. We excluded the entire unfinished fourth round.

![LSFG latency with standalone Lossless Scaling and the ReShade add-on at 57 FPS and under full GPU load, for D3D11 and D3D12 at 2×, 3× and 4×.](lsfg-latency-en.png)

## Matching max frame latency

The main comparison covers **186 runs** across three rounds each on D3D11 and D3D12. Each round has 31 runs including four baselines, eight with the add-on and nineteen with standalone LS. We matched runs by API, round, multiplier and load. LS settings within a condition share one add-on run, yielding 114 pairs. The tables below use max frame latency 3 for both. We used the add-on's default **Queue target 0 and GPU queue 0**. Standalone LS used WGC and queue target 0.

- At the **57 FPS cap**, we recognized 21,253 of 21,253 real frames. The add-on had lower mean latency in 18 of 18 pairs with max frame latency 3 on both sides.
- **40 and 90 FPS are caps.** GPU-bound runs have no cap. The second table for each API gives the measured base rates and the shared baseline for each workload.
- **Seen %** is the percentage of input frames observed as real images. Both output decisions and WGC sampling affect this number. Means and P95s describe only the observed subset. They cannot establish the delay of missing frames or the actual drop rate.
- We average the three per-round means and nearest-rank P95s with equal weights. We calculate the latency reduction before rounding. The range shows the smallest and largest changes across the three rounds. A range spanning zero indicates a reversal between rounds.

### D3D11

| Load | LS mean | Add-on mean | Latency reduction | Three-round range | P95 LS / add-on | Seen % LS / add-on |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 40 FPS ×4 | 45.58 | 36.93 | -8.65 | -17.77 … -2.06 | 48.05 / 37.86 | 100.00 / 100.00 |
| 57 FPS ×2 | 30.64 | 26.92 | -3.72 | -4.07 … -3.42 | 32.50 / 28.90 | 100.00 / 100.00 |
| 57 FPS ×3 | 38.36 | 30.47 | -7.89 | -15.44 … -1.49 | 40.54 / 32.49 | 100.00 / 100.00 |
| 57 FPS ×4 | 36.26 | 31.30 | -4.95 | -5.00 … -4.92 | 38.23 / 33.42 | 100.00 / 100.00 |
| 90 FPS ×2 | 40.37 | 26.49 | -13.89 | -14.34 … -13.28 | 44.49 / 29.78 | 76.04 / 99.40 |
| GPU bound ×2 | 69.70 | 41.20 | -28.50 | -30.84 … -24.29 | 73.51 / 45.54 | 84.10 / 100.00 |
| GPU bound ×3 | 73.50 | 46.08 | -27.42 | -28.49 … -26.58 | 82.01 / 50.14 | 50.18 / 100.00 |
| GPU bound ×4 | 75.18 | 49.49 | -25.69 | -26.88 … -23.61 | 85.38 / 55.72 | 29.39 / 94.57 |

| Load | Bare ms | Bare FPS | Base FPS LS / add-on | Observed changes/s LS / add-on | Gap P95 ms LS / add-on |
| --- | ---: | ---: | ---: | ---: | ---: |
| 40 FPS ×4 | 18.64 | 40.00 | 40.00 / 40.00 | 159.84 / 159.94 | 8.34 / 8.33 |
| 57 FPS ×2 | 17.08 | 57.00 | 57.00 / 57.00 | 114.00 / 113.97 | 12.50 / 12.50 |
| 57 FPS ×3 | 17.08 | 57.00 | 57.00 / 57.00 | 171.01 / 171.01 | 8.34 / 8.33 |
| 57 FPS ×4 | 17.08 | 57.00 | 57.00 / 57.00 | 227.60 / 227.95 | 8.33 / 8.33 |
| 90 FPS ×2 | 17.76 | 90.00 | 88.94 / 87.03 | 136.91 / 173.53 | 12.50 / 8.33 |
| GPU bound ×2 | 38.96 | 59.99 | 52.85 / 51.13 | 88.57 / 102.23 | 16.67 / 12.50 |
| GPU bound ×3 | 38.96 | 59.99 | 51.53 / 48.65 | 87.16 / 145.76 | 31.94 / 8.33 |
| GPU bound ×4 | 38.96 | 59.99 | 50.56 / 47.17 | 69.12 / 170.22 | 52.78 / 11.11 |

[Per run](d3d11-rounds.csv) · [Paired results](d3d11-ls-pairs.csv) · [Settings and hashes](d3d11-run.json)

### D3D12

| Load | LS mean | Add-on mean | Latency reduction | Three-round range | P95 LS / add-on | Seen % LS / add-on |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 40 FPS ×4 | 39.38 | 37.89 | -1.50 | -2.16 … -0.48 | 39.62 / 38.72 | 100.00 / 100.00 |
| 57 FPS ×2 | 30.89 | 26.98 | -3.91 | -4.37 … -3.64 | 32.81 / 29.01 | 100.00 / 100.00 |
| 57 FPS ×3 | 32.58 | 30.92 | -1.66 | -2.10 … -1.24 | 34.61 / 32.98 | 100.00 / 100.00 |
| 57 FPS ×4 | 36.99 | 31.66 | -5.33 | -5.79 … -4.84 | 39.05 / 33.82 | 100.00 / 100.00 |
| 90 FPS ×2 | 55.40 | 26.46 | -28.94 | -29.32 … -28.38 | 58.17 / 30.34 | 80.50 / 100.00 |
| GPU bound ×2 | 93.11 | 42.46 | -50.65 | -52.00 … -49.92 | 100.07 / 46.54 | 73.79 / 100.00 |
| GPU bound ×3 | 96.99 | 47.64 | -49.35 | -53.86 … -40.78 | 106.55 / 52.32 | 49.04 / 100.00 |
| GPU bound ×4 | 89.90 | 50.80 | -39.10 | -39.85 … -37.83 | 93.41 / 57.35 | 44.95 / 96.42 |

| Load | Bare ms | Bare FPS | Base FPS LS / add-on | Observed changes/s LS / add-on | Gap P95 ms LS / add-on |
| --- | ---: | ---: | ---: | ---: | ---: |
| 40 FPS ×4 | 17.88 | 40.00 | 40.00 / 40.00 | 159.94 / 159.94 | 8.33 / 8.33 |
| 57 FPS ×2 | 17.25 | 57.00 | 57.00 / 57.00 | 114.00 / 114.00 | 12.50 / 12.50 |
| 57 FPS ×3 | 17.25 | 57.00 | 57.00 / 57.00 | 170.92 / 170.96 | 8.33 / 8.33 |
| 57 FPS ×4 | 17.25 | 57.00 | 57.00 / 57.00 | 227.95 / 227.95 | 8.33 / 8.33 |
| 90 FPS ×2 | 23.47 | 89.08 | 85.92 / 84.13 | 138.47 / 168.23 | 9.72 / 8.33 |
| GPU bound ×2 | 54.57 | 59.97 | 51.52 / 48.96 | 75.60 / 97.99 | 26.39 / 12.51 |
| GPU bound ×3 | 54.57 | 59.97 | 49.33 / 46.73 | 74.76 / 140.23 | 41.67 / 8.33 |
| GPU bound ×4 | 54.57 | 59.97 | 48.34 / 45.23 | 67.81 / 167.94 | 61.11 / 8.33 |

[Per run](d3d12-rounds.csv) · [Paired results](d3d12-ls-pairs.csv) · [Settings and hashes](d3d12-run.json)

## Changing max frame latency in standalone LS

The add-on stays at its default of 3. Standalone LS uses settings 1 and 3, plus 2 at 4×. The table shows mean latency, with standalone coverage in the final column in 1 / 2 / 3 order. A dash here means untested. Each setting shares the same add-on result within a round.

The existing LS profile used 4×, queue target 0, max frame latency 2 and flow scale 75%. With those settings at 57 FPS ×4, the mean latency changes were **-8.96 ms on D3D11** (-16.57 … -5.14) and **-4.80 ms on D3D12** (-5.22 … -4.23).

| API | Load | LS 1 | LS 2 | LS 3 | Add-on 3 | LS seen % 1 / 2 / 3 |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| D3D11 | 40 FPS ×4 | 41.30 | 41.98 | 45.58 | 36.93 | 100.00 / 100.00 / 100.00 |
| D3D11 | 57 FPS ×2 | 30.39 | — | 30.64 | 26.92 | 100.00 / — / 100.00 |
| D3D11 | 57 FPS ×3 | 39.18 | — | 38.36 | 30.47 | 100.00 / — / 100.00 |
| D3D11 | 57 FPS ×4 | 41.93 | 40.27 | 36.26 | 31.30 | 100.00 / 100.00 / 100.00 |
| D3D11 | 90 FPS ×2 | 43.37 | — | 40.37 | 26.49 | 87.45 / — / 76.04 |
| D3D11 | GPU bound ×2 | 70.90 | — | 69.70 | 41.20 | 83.38 / — / 84.10 |
| D3D11 | GPU bound ×3 | 77.96 | — | 73.50 | 46.08 | 50.18 / — / 50.18 |
| D3D11 | GPU bound ×4 | 78.00 | 76.58 | 75.18 | 49.49 | 29.22 / 27.19 / 29.39 |
| D3D12 | 40 FPS ×4 | 40.09 | 42.43 | 39.38 | 37.89 | 100.00 / 100.00 / 100.00 |
| D3D12 | 57 FPS ×2 | 31.50 | — | 30.89 | 26.98 | 100.00 / — / 100.00 |
| D3D12 | 57 FPS ×3 | 35.52 | — | 32.58 | 30.92 | 100.00 / — / 100.00 |
| D3D12 | 57 FPS ×4 | 42.71 | 36.47 | 36.99 | 31.66 | 100.00 / 100.00 / 100.00 |
| D3D12 | 90 FPS ×2 | 56.86 | — | 55.40 | 26.46 | 88.34 / — / 80.50 |
| D3D12 | GPU bound ×2 | 87.22 | — | 93.11 | 42.46 | 87.75 / — / 73.79 |
| D3D12 | GPU bound ×3 | 97.73 | — | 96.99 | 47.64 | 55.84 / — / 49.04 |
| D3D12 | GPU bound ×4 | 98.69 | 94.82 | 89.90 | 50.80 | 43.73 / 34.36 / 44.95 |

## Appendix · Single-round pilot with the existing installation

The existing installation included an additional `dxgi.dll` from RTX HDR Unlock. The process loaded that module during the 62 preliminary runs, one round per API. This table shows 57 FPS and max frame latency 3 only. The pilot build predates the fix for malformed UTF-8 library paths and has a different binary hash. All measured runs read the same local shader DLL. The pilot is kept separate. Run variability, test order and the environment prevent attributing the difference between the two series to a single module.

| API | Factor | Standalone | Add-on | Latency reduction | Seen % LS / add-on |
| --- | --- | ---: | ---: | ---: | ---: |
| D3D11 | ×2 | 30.70 | 26.69 | -4.01 | 100.00 / 100.00 |
| D3D11 | ×3 | 37.07 | 30.44 | -6.63 | 100.00 / 100.00 |
| D3D11 | ×4 | 36.22 | 31.46 | -4.76 | 100.00 / 100.00 |
| D3D12 | ×2 | 30.68 | 26.98 | -3.69 | 100.00 / 100.00 |
| D3D12 | ×3 | 45.53 | 30.81 | -14.72 | 100.00 / 100.00 |
| D3D12 | ×4 | 42.69 | 31.61 | -11.07 | 100.00 / 100.00 |

D3D11 · [Per run](installed-d3d11-rounds.csv) · [Paired results](installed-d3d11-ls-pairs.csv) · [Settings and hashes](installed-d3d11-run.json)

D3D12 · [Per run](installed-d3d12-rounds.csv) · [Paired results](installed-d3d12-ls-pairs.csv) · [Settings and hashes](installed-d3d12-run.json)

## Test system and reproduction

- Windows 11 10.0.26300, hardware-accelerated GPU scheduling on, Intel Core i9-13980HX, GeForce RTX 4080 Laptop GPU, driver 621.72. Primary display at 2560×1600, 240 Hz. RTSS and NVIDIA overlays left as installed. This is a synthetic SDR workload on one machine. Games and HDR latency were outside the test.
- LS 3.3.0.0 ran from a temporary copy of the same binaries, excluding the extra `dxgi.dll`, its settings and log. The process loaded system DXGI. Standalone LS captured the probe window. The x64 add-on took over presentation inside the probe using ReShade 6.9.1 with full add-on support. Both used LSFG 4 with fixed multipliers, sync off and flow scale fixed at 75%. Auto frame limit was off. Flow scale normally defaults to automatic.
- `Lossless.dll` SHA-256 was `91BF76C28891DE37B93EBF34C21B4F195DA518A0A6F69E9F5DD642E04BB0D540`. Each `run.json` has the parameters and binary hashes. The DLL discovery checks ran separately from timing.
- All three frame caps used about 3 ms of simulated CPU work and the lighter GPU workload per frame. GPU-bound runs used about 6 ms of CPU work with double the GPU workload and no cap. We calibrated for roughly 60 FPS without generation. Coefficients were 122.3153 and 126.3390 on D3D11 and D3D12. Each frame used four draws with 244/489 shader loops per draw on D3D11 and 252/505 on D3D12 for lighter/heavier loads. Clocks and contention affect GPU time.
- Each run had a 5.3 s warm-up and 6 s of sampling, excluding the first and last 10 inputs. Odd rounds ran forward and even rounds in reverse, alternating D3D11 and D3D12. The start was recorded with QPC before simulated CPU work. WGC observed only the probe or LS output window. A valid barcode and stripe phase within 0.02 frame of the same ID identified a real frame. Its first [SystemRelativeTime](https://learn.microsoft.com/en-us/uwp/api/windows.graphics.capture.direct3d11captureframe.systemrelativetime) provided the endpoint.
- Across the main test, WGC identified 51,942 of 58,484 real inputs. Changing the phase tolerance to 0.01 or 0.04 frames preserved all identified real frames and their first timestamps across 186 runs. Capture adds GPU work. Changes in stripe position measure observed output. WGC may miss frames or assign equal timestamps to different images. The gaps and P95s describe observed samples only.

See `tests/apps/README.md` in the source for commands and section 9 of `docs/04-testing.md` for the definitions. The separate archive [`lsfg-reshade-0.1.0-latency.zip`](https://raw.githubusercontent.com/JeanueOW/lsfg-reshade/main/docs/benchmarks/lsfg-reshade-0.1.0-latency.zip) contains filtered numeric records and test parameters. It excludes images, user settings and DLLs. Recompute the tables with Python 3.9 or later from the extracted folder.

```sh
python -I -B latency_summary.py d3d11 d3d12 installed-d3d11 installed-d3d12
```

Latency archive SHA-256 is `77876f00fc9d0e1e09dbabdc1e57546c236a75aeae71d2a6c2b4e79c2fcf7920`.
