# LSFG 管线规格

适用版本：Lossless.dll 3.3.0.0（x64），SHA-256 `91BF76C28891DE37B93EBF34C21B4F195DA518A0A6F69E9F5DD642E04BB0D540`。

着色器位于 `RT_RCDATA`（类型 10），资源 ID 即下文编号，内容是未加密的 DXBC `cs_5_0`，可直接传给 `CreateComputeShader`。

- LSFG 4：401–432
- LSFG 3.1 Balanced：254–279；Performance：254、255、256 共用，其余为 280–302

记号：`⌈x⌉` 向上取整，`⌊x⌋` 向下取整。`A → B` 表示 A 按顺序绑到 t0…，B 按顺序绑到 u0…。
"分派尺寸 S/8×8" 表示 `Dispatch(⌈Sx/8⌉, ⌈Sy/8⌉, 1)`。

通用规则：

- 所有纹理：1 个 mip，`DEFAULT`，`SRV | UAV`，创建后内容为 0（首帧会读到上一帧的空特征，必须是 0 才能与原版一致）。
- 每次分派后，把用过的 SRV 与 UAV 槽位全部解绑，避免同一资源同时作为 SRV 和 UAV。
- 表中写"缺省留空"的 SRV 必须是 `nullptr`，不得绑任何替代纹理。
- cbuffer 用 `DYNAMIC` + `Map(DISCARD)` 或 `UpdateSubresource` 均可，值必须一致。

---

## A. LSFG 4

### A.1 尺寸

```
flowW = ⌊w * flowScale⌋      flowH = ⌊h * flowScale⌋        (float 运算)
M = 不大于 10 的最大整数，使 ⌈min(flowW,flowH) / 2^(M+1)⌉ ≥ 2
N = 3
K = max(1, M)
F(k) = (⌈flowW/2^k⌉, ⌈flowH/2^k⌉)
```

若 `M < 1`（画面极小），不启用帧生成。注意 N 可能大于 M，凡是按 `i < N` 判断的循环都要同时满足 `i < M`。

### A.2 采样器（整条管线固定不变）

- s0：线性，BORDER，边框色 (0,0,0,0)
- s1：线性，CLAMP

### A.3 资源

| 名称 | 数量 | 尺寸 | 格式 |
|---|---|---|---|
| color | [2] | w×h | 颜色格式（见 03 文档，SDR 为 RGBA8，HDR 为 RGBA16F） |
| out | [2] | w×h | 同 color |
| pyr[i] | i < M | F(i) | RGBA8_UNORM |
| feat[f][i][j] | f<2, i<M, j<4 | F(i+2) | RGBA8_UNORM |
| half[f][j] | f<2, j<2 | F(1) | RGBA8_UNORM |
| T[L][j] | L < M+2, j<8（L=0 时 j<6） | F(L+1) | RGBA8_UNORM |
| flowA[i], flowB[i] | i < M | F(i+2) | RG16_FLOAT |
| refA[i], refB[i] | i < N | F(i+2) | RG16_FLOAT |
| m1[i], m2[i], m3[i], m4[i] | i < K | F(i+2) | R16_FLOAT |
| q1, q2 | 1 | F(2) | R16_FLOAT |
| uiMask | 1 | F(1) | R8_UNORM |
| uiAcc | 1 | F(1) | R16_FLOAT |

### A.4 cbuffer b0（32 字节）

```
uint2 I;   // @0  输入偏移，恒为 (0,0)
uint  A;   // @8  AdvancedColorKind：0 普通，1 广色域，2 HDR
uint  H;   // @12 HdrSupport：0 / 1
float R;   // @16 1 / flowScale
float T;   // @20 插值时刻 0..1
```

只有 401 读 I/A/H/R，404 读 R/T。

401 对颜色的处理：`color` 是输入的精确拷贝；只有光流金字塔 `pyr` 做亮度适配：
`A==1` 时 `pow(|c|, 1/2.2)`；否则 `H!=0` 时 `pow(|c|/7.5, 1/2.2)`；否则不变。

### A.5 Prep：每个真实帧一次

```
colorIdx ^= 1                       // 初值 0
401: input → color[colorIdx], pyr[0..6]        Dispatch(⌈w/64⌉, ⌈h/64⌉)   // w,h 为全分辨率
     （UAV：u0=color，u1..u7=pyr[0..6]；M<7 时多出的 UAV 为 nullptr）
若 M > 7:
402: pyr[6] → pyr[7..M-1]                       Dispatch(⌈flowW/512⌉, ⌈flowH/512⌉)
```

### A.6 Flow：每个真实帧一次，紧跟 Prep

```
flowIdx ^= 1;  cur = flowIdx;  prev = cur ^ 1          // 初值 0
```

**第一段 特征提取**，i 从 M-1 递减到 0。S1 = F(i+1)，S2 = F(i+2)，全部 8×8。
X = (i == 0) ? half[cur][0..1] : T[i][4..5]

| 着色器 | 输入 → 输出 | 分派尺寸 |
|---|---|---|
| 416 | pyr[i] → T[i][0..1] | S1 |
| 417 | T[i][0..1] → T[i][2..3] | S1 |
| 418 | T[i][0..3] → X | S1 |
| 419 | X → T[i+1][0..3] | S2 |
| 420 | X, T[i+1][0..3] → T[i+1][4..7] | S2 |
| 421 | T[i+1][4..7] → feat[cur][i][0..3] | S2 |

**第二段 UI 检测**（开关打开时），全部 8×8：

| 着色器 | 输入 → 输出 | 分派尺寸 |
|---|---|---|
| 427 | half[prev][0..1], half[cur][0..1] → T[0][0..1] | F(1) |
| 428 | T[0][0..1], uiAcc → T[1][2..3] | F(2) |
| 429 | T[1][2..3] → T[1][0..1] | F(2) |
| 430 | T[1][0..1] → T[1][2..3] | F(2) |
| 431 | T[1][2..3] → uiMask, uiAcc | F(1) |

**第三段 光流、细化、遮罩**，i 从 M-1 递减到 0。Sa = F(i+2)，Sb = F(i+3)。
线程组是 8×4，因此 `Dispatch(⌈Sx/8⌉, ⌈Sy/4⌉)`。每一小段先做方向 A，再做方向 B：

- 方向 A：t0–t3 = feat[prev][i]，t4–t7 = feat[cur][i]，读写 A 组纹理
- 方向 B：t0–t3 = feat[cur][i]，t4–t7 = feat[prev][i]，读写 B 组纹理

光流（对所有 i）：

| 着色器 | 输入 → 输出 | 分派尺寸 |
|---|---|---|
| 405 | feat×8, t8 = flow[i+1]（i==M-1 时留空） → T[i+1][0..2] | Sa |
| 406 | T[i+1][0..2] → T[i+2][0..3] | Sb |
| 407 | T[i+2][0..3] → T[i+2][4..7] | Sb |
| 408 | T[i+2][4..7] → T[i+2][0..3] | Sb |
| 409 | T[i+2][0..3] → T[i+2][4..7] | Sb |
| 432 | T[i+2][4..7] → T[i+1][0..3] | Sa |
| 410 | T[i+1][0..3], t4 = flow[i+1]（i==M-1 时留空） → flow[i] | Sa |

细化（仅 i < N）：

| 着色器 | 输入 → 输出 | 分派尺寸 |
|---|---|---|
| 411 | feat×8, t8 = ref[i+1]（i ≥ N-1 时留空） → T[i+1][0..3] | Sa |
| 412 | T[i+1][0..3] → T[i+2][0..3] | Sb |
| 413 | T[i+2][0..3] → T[i+2][4..7] | Sb |
| 414 | T[i+2][4..7] → T[i+2][0..3] | Sb |
| 432 | T[i+2][0..3] → T[i+1][0..3] | Sa |
| 415 | T[i+1][0..3], t4 = ref[i+1]（i ≥ N-1 时留空） → ref[i] | Sa |

遮罩（仅 i < K）：

| 着色器 | 输入 → 输出 | 分派尺寸 |
|---|---|---|
| 422 | feat×8, t8 = flow[i], t9 = ref[i]（i ≥ N 时留空） → T[i+1][0..1] | Sa |
| 423 | T[i+1][0..1] → T[i+2][0..1] | Sb |
| 424 | T[i+2][0..1] → T[i+2][2..3] | Sb |
| 425 | T[i+2][2..3] → T[i+2][0..1] | Sb |
| 432 | T[i+2][0..1] → T[i+1][0..1]（只绑 2 个输入、2 个输出） | Sa |
| 426 | T[i+1][0..1], t2/t3 = 上一级遮罩[i+1]（i ≥ K-1 时留空） → 遮罩[i] | Sa |

遮罩对：方向 A 用 (m1, m3)，方向 B 用 (m2, m4)。

当 M < N 时，`ref[i+1]` 在 i = M-1 处指向从未写过的纹理。按上表条件绑定即可（内容是 0），不要改成留空。

**第四段**

```
403: refA[0], refB[0], m3[0], m4[0] → q1, q2     Dispatch(⌈w/64⌉, ⌈h/64⌉)
```

原版这里用全分辨率 w,h；按 ⌈flow/64⌉ 分派结果相同且更省，允许优化。

### A.7 Generate(t, tolerance)：每个输出帧一次

```
t ≤ tolerance       → 返回 color[colorIdx ^ 1]        不分派
t ≥ 1 - tolerance   → 返回 color[colorIdx]            不分派
否则:
  cb.T = t;  outIdx ^= 1
  404: t0 color[colorIdx^1], t1 color[colorIdx], t2 flowA[0], t3 flowB[0],
       t4 refA[0], t5 refB[0], t6 m1[0], t7 m2[0], t8 m3[0], t9 m4[0],
       t10 q1, t11 q2, t12 uiMask（UI 检测关闭时留空）
       → out[outIdx]          Dispatch(⌈w/16⌉, ⌈h/16⌉)
  返回 out[outIdx]
```

404 会输出 alpha = 1，并在左下角 44×44 像素写入肉眼不可见的亮度水印。原样保留，不修改着色器。

代价特征：光流只在每个真实帧算一次，倍率越高越划算。

---

## B. LSFG 3.1

Balanced 与 Performance 共用流程，编号写作"Balanced/Performance"。

### B.1 尺寸

```
C = 4/2     D = 8/5     N = 3
L = (h * flowScale > 512) ? 7 : 6
flowW = ⌊w*flowScale⌋   flowH = ⌊h*flowScale⌋
若 ⌈⌈flowW/2⌉/2⌉/32（整数除）== 0，或 H 方向同样为 0：
    flowScale = ⌈max(128/w, 128/h) * 100⌉ / 100
    重新计算 flowW、flowH（L 不变）
P(i) = ⌊flow / 2^i⌋      h(i) = ⌈P(i)/2⌉      q(i) = ⌈h(i)/2⌉
```

### B.2 采样器

- `black`：线性 BORDER (0,0,0,0)；`white`：线性 BORDER (1,1,1,1)；`clamp`：线性 CLAMP
- s1 恒为 `clamp`；s0 按下文切换

### B.3 资源

| 名称 | 数量 | 尺寸 | 格式 |
|---|---|---|---|
| color, out | 各 [2] | w×h | 颜色格式 |
| pyr[i] | 7 | P(i) | R8_UNORM |
| feat[f][j][i] | f<3, j<C, i<L | q(i) | RGBA8_UNORM |
| tA[j][i] | j<C, i<L | h(i) | RGBA8_UNORM |
| tB[j][i] | j<D, i<L | q(i) | RGBA8_UNORM |
| ui[k] | 6（UI 检测开时） | ui[0]=q(0)，ui[k]=⌊ui[0]/2^k⌋（不小于 1） | R8_UNORM |
| flow[i] | i<L | q(i) | RGBA16_FLOAT |
| flowS[i] | i<N | q(i) | RGBA16_FLOAT |
| mask[i] | i<N | q(i) | RGBA16_FLOAT |

### B.4 cbuffer b0（48 字节），每级一份 cb[i]

```
uint2 InputOffset;         // @0  (0,0)
uint  FirstIter;           // @8  i == L-1
uint  FirstIterS;          // @12 i == N-1
uint  AdvancedColorKind;   // @16
uint  HdrSupport;          // @20
float ResolutionInvScale;  // @24 1 / flowScale（用修正后的值）
float Timestamp;           // @28 t
float UiThreshold;         // @32 默认 0.5
```

### B.5 Prep：每个真实帧一次

```
colorIdx ^= 1;  s0 = black;  b0 = cb[0]
254: input → color[colorIdx]                         Dispatch(⌈w/8⌉, ⌈h/8⌉)
255: color[colorIdx] → pyr[0..6]                     Dispatch(⌈flowW/64⌉, ⌈flowH/64⌉)
featIdx = (featIdx + 1) % 3
i 从 L-1 递减到 0，b0 = cb[i]:
  267/290: pyr[min(i,6)] → tA[0..1] / tA[0]           h(i)/8×8
  268/291: tA[0..1] / tA[0] → tA[2..3] / tA[1]        h(i)/8×8
  269/292: tA[2..3] / tA[1] → tB[0..3] / tB[0..1]     q(i)/8×8
  270/293: tB[0..3] / tB[0..1] → feat[featIdx][0..3] / [0..1]   q(i)/8×8
```

（循环内的 tA/tB/feat 都取第 i 级。）

### B.6 UI 检测：每个真实帧一次，在 Prep 之后，仅第 0 级，b0 = cb[0]

```
s0 = white
275/298: feat[(featIdx+1)%3], feat[(featIdx+2)%3], feat[featIdx]（各 C 张） → tB[0..1]
s0 = black
276/299: tB[0..1] → tB[2..3]
277/300: tB[2..3] → tB[0..1]
278/301: tB[0..1] → tB[2..3]                          以上均为 q(0)/8×8
279/302: tB[2..3] → ui[0..5]                          Dispatch(⌈q(0).x/32⌉, ⌈q(0).y/32⌉)
```

### B.7 Generate(t, tolerance)：每个输出帧一次

端点处理与 LSFG 4 相同。否则 `prev = (featIdx+2)%3`，`cur = featIdx`，i 从 L-1 递减到 0，`cb[i].Timestamp = t`，全部 q(i)/8×8：

```
s0 = white
257/280: feat[prev], feat[cur]（t0–7 / t0–3）, flow[i+1] 在 t8/t4（i==L-1 时留空） → tB[0..2]
s0 = black
259/282: tB[0..2]                → tB[4..7] / tB[3..4]
260/283: tB[4..7] / tB[3..4]     → tB[0..3] / tB[0..1]
261/284: tB[0..3] / tB[0..1]     → tB[4..7] / tB[3..4]
262/285: tB[4..7] / tB[3..4], flow[i+1] 在 t4/t2（i==L-1 时留空）,
         ui[min(i,5)] 在 t5/t3（UI 检测关时留空）  → flow[i]

仅 i < N：
s0 = white
257/280: 同上，但 t8/t4 = flowS[i+1]（i==N-1 时留空） → tB[0..2]
s0 = black
263/286、264/287、265/288: 路由与 259、260、261 相同
266/289: 与 262 相同，但 t4/t2 = flowS[i+1]（i==N-1 时留空） → flowS[i]

s0 = white
258/281: feat[prev], feat[cur], t8/t4 = flow[i+1], t9/t5 = flowS[i+1]（i==N-1 时留空） → tB[0..1] / tB[0]
s0 = black
271/294: tB[0..1] / tB[0] → tB[2..3] / tB[1]
272/295: tB[2..3] / tB[1] → tB[0..1] / tB[0]
273/296: tB[0..1] / tB[0] → tB[2..3] / tB[1]
274/297: tB[2..3] / tB[1], t2/t1 = mask[i+1]（i==N-1 时留空） → mask[i]
```

最后 b0 = cb[0]：

```
outIdx ^= 1
256: t0 color[colorIdx^1], t1 color[colorIdx], t2 flow[0], t3 flowS[0], t4 mask[0]
     → out[outIdx]          Dispatch(⌈w/16⌉, ⌈h/16⌉)
```

代价特征：光流每个输出帧都要重算，高倍率下比 LSFG 4 贵。

---

## C. 着色器校验表

加载时用 `D3DReflect` 核对线程组尺寸与绑定数量。不匹配说明 DLL 版本变了：停用帧生成并提示，绝不带病运行。

| 着色器 | 线程组 | SRV | UAV | cb |
|---|---|---|---|---|
| 401 | 32,32 | t0 | u0–7 | 是 |
| 402 | 8,8 | t0 | u0–2 | |
| 403 | 16,16 | t0–3 | u0–1 | |
| 404 | 16,16 | t0–12 | u0 | 是 |
| 405 | 8,4 | t0–8 | u0–2 | |
| 406 | 8,4 | t0–2 | u0–3 | |
| 407 408 409 412 413 414 432 | 8,4 | t0–3 | u0–3 | |
| 410 415 | 8,4 | t0–4 | u0 | |
| 411 | 8,4 | t0–8 | u0–3 | |
| 416 | 8,8 | t0 | u0–1 | |
| 417 429 430 431 | 8,8 | t0–1 | u0–1 | |
| 418 427 | 8,8 | t0–3 | u0–1 | |
| 419 | 8,8 | t0–1 | u0–3 | |
| 420 | 8,8 | t0–5 | u0–3 | |
| 421 | 8,8 | t0–3 | u0–3 | |
| 422 | 8,4 | t0–9 | u0–1 | |
| 423 424 425 | 8,4 | t0–1 | u0–1 | |
| 426 | 8,4 | t0–3 | u0–1 | |
| 428 | 8,8 | t0–2 | u0–1 | |
| 254 | 8,8 | t0 | u0 | 是 |
| 255 | 32,32 | t0 | u0–6 | 是 |
| 256 | 16,16 | t0–4 | u0 | 是 |
| 257 / 280 | 8,8 | t0–8 / t0–4 | u0–2 | 是 |
| 258 / 281 | 8,8 | t0–9 / t0–5 | u0–1 / u0 | 是 |
| 259 263 / 282 286 | 8,8 | t0–2 | u0–3 / u0–1 | |
| 260 261 264 265 / 283 284 287 288 | 8,8 | t0–3 / t0–1 | u0–3 / u0–1 | |
| 262 266 / 285 289 | 8,8 | t0–5 / t0–3 | u0 | 是 |
| 267 / 290 | 8,8 | t0 | u0–1 / u0 | |
| 268 / 291 | 8,8 | t0–1 / t0 | u0–1 / u0 | |
| 269 / 292 | 8,8 | t0–1 / t0 | u0–3 / u0–1 | |
| 270 / 293 | 8,8 | t0–3 / t0–1 | u0–3 / u0–1 | |
| 271 272 273 / 294 295 296 | 8,8 | t0–1 / t0 | u0–1 / u0 | |
| 274 / 297 | 8,8 | t0–2 / t0–1 | u0 | 是 |
| 275 / 298 | 8,8 | t0–11 / t0–5 | u0–1 | |
| 276 277 278 / 299 300 301 | 8,8 | t0–1 | u0–1 | |
| 279 / 302 | 32,32 | t0–1 | u0–5 | 是 |

401 与 255 的线程组是 32×32，但每组覆盖 64×64 像素，所以按 64 分派。
