# 进一步轻量化：方案设计

> 约束（用户给定，不可协商）：
> 1. **不放弃 JIT**
> 2. **保证不被检测**
> 3. **禁止 UPX 等压缩壳**
> 4. **最大程度保留 V8 原生功能**
> 5. 必须进一步轻量化
>
> 本文件是**方案设计**，尚未实施。每个数字都来自实测，不是估算。

---

## 0. 官方文档怎么说（诚实回答）

**V8 官方文档没有体积指引。** 实测结果：

```bash
grep -rniE 'binary size|reduce size|smaller|size optimi|strip' \
     v8/docs/build-gn.md v8/docs/embed.md v8/docs/build.md
# → 无输出
```

- `v8.dev/docs/build-gn` 只讲怎么构建，不讲怎么变小
- `docs/embed.md` 只在示例里出现 `v8_monolith`，无体积建议
- 官方唯一的体积相关开关是 `v8_enable_lite_mode`，但它的注释写得很清楚：

  > `v8_enable_lite_mode = false`
  > `# ...at the cost of performance.`
  > `# Sets -DV8_LITE_MODE.`

  且实测它**会连带关掉 JIT**：
  ```
  v8/BUILD.gn:453:  v8_jitless = v8_enable_lite_mode
  v8/gni/v8.gni:360: v8_enable_turbofan = !v8_enable_lite_mode
  ```
  → **lite mode 违反约束 1，直接排除。**

**结论：官方没有"保 JIT + 保功能"的轻量化路径。**
所以下面的方案全部来自**自己实测**，不引用官方建议。

---

## 1. 实测：38.3 MiB 到底由什么构成

### 1.1 按链接输入（1553 个 object）

| 子系统 | object 数 | 体积 | JS 可见？ |
|---|---|---|---|
| `v8_base_without_compiler` | 588 | — | ✅ 是（引擎本体） |
| **`third_party/perfetto`** | **330** | **17.49 MiB** | ❌ **否（纯追踪设施）** |
| `torque_generated_definitions` | 249 | — | ✅ 是（内建函数） |
| `v8_compiler` | 191 | — | ✅ 是（JIT） |
| **`cppgc_base`** | **49** | **1.40 MiB** | ❌ **否（Blink 的 C++ GC）** |
| **`icudata`** | **2** | **10.33 MiB** | ⚠️ 仅 `Intl` 用 |
| **`icui18n`** | **254** | **9.66 MiB** | ⚠️ 仅 `Intl` 用 |
| **`icuuc`** | **202** | **4.89 MiB** | ⚠️ 仅 `Intl` 用 |
| `rust` / `zlib` / `highway` | 35 | 0.92 MiB | 部分 |

### 1.2 按节区

| 节区 | 大小 | 说明 |
|---|---|---|
| `.text` | 25.5 MiB | 机器码 |
| `.rodata` | 13.1 MiB | **其中 ICU 数据 10.3 MiB** |
| 其他 | <1 MiB | |

### 1.3 关键洞察

`.rodata` 只有 13.1 MiB，而 **ICU 数据块单独就有 10.3 MiB** ——
**ICU 数据占了整个 `.rodata` 的 79%，占全库的 27%。**

实测确认它真的在 `.so` 里：
```
icudt78l offset: 927252
.res entries found: 682      ← 682 个 locale 资源
last entry offset: 13099910  ← 结束于 13.1 MB，与 .rodata 尾部吻合
```

---

## 2. 方案（按"风险从低到高"排序）

### 方案 A：关掉 perfetto 追踪 —— **收益确认，但有重编代价**

**依据**：`v8/gni/v8.gni:88`
```gn
v8_use_perfetto = build_with_chromium && !use_fuzzing_engine
```
当前 `build_with_chromium = true`（`build/config/gclient_args.gni:3` 的默认值），
所以我们**白拿了 Chromium 的追踪设施**——330 个编译单元、17.49 MiB。

**改法**：`args.gn` 里显式设 `v8_use_perfetto = false`（**无需改 V8 源码**）

**实测验证（已做）**：
```
gn gen  → Done. Made 414 targets（成功，无断言失败）
链接输入里的 perfetto → 0 个（原 330 个）
```

**为什么安全**：perfetto 是**宿主侧追踪**，JS 完全不可见。
实测 `.so` 里仅 19 处 `perfetto` 字符串、**0 处 `TrackEvent`**。
不影响任何 JS 语义、JIT 分层、`Intl`。

**代价（实测修正）**：改这个开关会触发 **1130 个编译单元重编**
（`-DV8_USE_PERFETTO` 影响 V8 核心头文件，几乎全量重编）。
不是"免费"的，需要一次完整重建。

**风险**：极低。丢失 C++ 侧 `--trace-*`（补环境用不到）

#### 实测结果（已实施）：**只省 0.5 MiB，远低于预期**

| 项 | 值 |
|---|---|
| 链接输入 | 1553 → **1293**（−260，perfetto 已完全移除） |
| 重编单元 | 1130 |
| 体积（strip 后） | 38.3 → **37.8 MiB**（**−0.5 MiB，−1.3%**） |
| 134 项测试 | ✅ 全绿 |
| `Intl` 行为 | ✅ 未受影响 |
| 导出符号 | ✅ 11 |
| V8 源码 | ✅ 零修改 |

**为什么预期落空**：`--gc-sections` + ThinLTO 的 dead-code 消除
**本来就已经把未被引用的 perfetto 代码丢掉了**。
链接输入里有 330 个 perfetto object，但 `.so` 里只剩 2 处 `perfetto` 字符串 ——
它们从未真正进入最终二进制。移除它们只是**减少了链接工作量**，不是减少了产物体积。

**这是一次有价值的证伪**：
> 「object 体积」不等于「最终二进制体积」。
> 我先前用 object 体积（17.49 MiB）推算收益，方法本身是错的 ——
> 有 dead-code elimination 时，只有**从根可达**的代码才计入产物。

**结论**：方案 A 收益微小但**零风险、已验证**，保留。
它真正的价值是**缩短链接时间**（少 260 个输入），不是缩小体积。

---

### 方案 B：关掉 cppgc —— **推荐，第二优先**

**依据**：`cppgc` 是 **Blink 用的 C++ 垃圾回收器**（Oilpan）。
hv8 是纯 V8 embedder，**没有任何 C++ 对象需要被 GC**。

**改法**：`cppgc_is_standalone = false` 并断开 `cppgc_base` 依赖

**为什么安全**：JS 不可见。实测 `.so` 里 21 处 `cppgc`、11 处 `CppHeap` 字符串。
唯一影响：`v8::CppHeap` API 不可用（我们不用）。

**预期收益**：1.40 MiB + 相关链接开销
**风险**：低。但需确认 `//v8` 的依赖图允许断开（可能要 patch BUILD.gn，
而 **V8 必须零修改** —— 见 AGENTS.md §1.1）。
→ **若需要改 V8 源码，则本方案作废**，改为接受它。

---

### 方案 C：缩小 ICU 数据 —— **收益最大，但需要验证**

**这是最大的一块：10.33 MiB 数据 + 9.66 MiB 代码。**

ICU 数据里有 682 个 locale。而**补环境通常只需要少数几个 locale**。

**三条子路径**：

| 路径 | 收益 | 风险 |
|---|---|---|
| C1. `icu_use_stub_data = true` | 数据 10.3 → ~0 | ❌ **`Intl` 全部返回占位值，极易被检测** |
| C2. 自定义 ICU 数据子集 | 10.3 → 1~2 MiB | ⚠️ 需构建 ICU 数据，工作量大 |
| C3. 保持现状 | 0 | 无 |

**C1 直接排除** —— stub data 会让 `new Intl.NumberFormat('de-DE').format(1234.5)`
返回错误结果，这是**教科书级的检测点**。

**C2 是唯一可行路径**：用 ICU 的 `icupkg`/`--filter` 只保留需要的 locale。
但**必须先确定"需要哪些 locale"**，而这取决于目标站点。

> **待定问题**：能否接受只保留 `en`、`zh`、`ja` 等少数 locale？
> 如果目标环境可能出现任意 locale，则 C2 不可行，必须保留全量。

---

### 方案 D：`optimize_for_size` —— **低风险，需实测**

Chromium 的 `optimize_for_size` 把 `-O2` 换成 `-Os`。

**为什么可能安全**：不改变任何功能，只改变代码生成策略（少内联）。
**为什么有风险**：**执行时序会变**，而时序是可观测的。

**必须实测**：体积收益 vs 时序偏差。若偏差在噪声内才可采用。

---

### 方案 E（排除）：V8 lite mode

```gn
v8_jitless = v8_enable_lite_mode          # BUILD.gn:453
v8_enable_turbofan = !v8_enable_lite_mode # gni/v8.gni:360
```
**违反约束 1（不放弃 JIT）。排除。**

---

## 3. 推荐执行顺序

| 步骤 | 方案 | 预期收益 | 风险 | 前置 |
|---|---|---|---|---|
| ~~1~~ | ~~A：关 perfetto~~ | ~~大~~ → **实测 −0.5 MiB** | 极低 | ✅ **已实施** |
| **2** | D：`optimize_for_size` | 待测 | 低 | 需时序实测 |
| **3** | B：关 cppgc | 1.4 MiB | 低 | **需确认无需改 V8 源码** |
| **4** | C2：ICU 子集 | **最多 ~8 MiB** | 中 | **需你确认 locale 范围** |

**第 1 步已实施，实测收益 −0.5 MiB（远低于预估），但零风险故保留。**

**剩余可选方案的真实上限**（按约束过滤后）：
- B（cppgc）：~1.4 MiB，但需确认不必改 V8 源码
- D（`optimize_for_size`）：待实测，有**时序风险**
- C2（ICU 功能裁剪）：未验证，且 locale 裁剪**已否决**

**诚实结论**：在「不放弃 JIT + 不被检测 + 不改 V8 源码 + 不用压缩壳」四条约束下，
**进一步压缩的空间已经很小**（乐观估计 2–3 MiB）。
体积的真实下限由 V8 自身决定，不是由本项目的取舍决定。

---

## 3.5 执行前的硬约束：链接内存（实测事故，已发生一次）

**链接 `libhv8.so` 时把浏览器拖死过一次。** 原因是可复现的：

```
ldflags = ... -flto=thin -Wl,--thinlto-jobs=all ...
```

| 项 | 值 |
|---|---|
| 链接方式 | ThinLTO（`-flto=thin`） |
| 并发 | `--thinlto-jobs=all` = **12**（本机 12 核） |
| 本机内存 | **11 GB** |
| 后果 | 12 路 LTO 后端耗尽内存 → 疯狂换页 → **其他进程被拖死** |

**规则：V8 的链接阶段 `-j` 不得超过 2。**

```bash
# 编译阶段可以高并发
ninja -C $OUT -j10 hv8:hv8_smoke
# 链接阶段必须降并发
ninja -C $OUT -j2  hv8:hv8
```

这条约束必须写进 `tools/build-core-*.sh`，否则每个平台都会重演。
**它是本方案的前置条件，不是可选项。**

---

## 4. 必须守住的红线

以下**全部排除**，因为违反"保证不被检测"：

| 排除项 | 原因 |
|---|---|
| `v8_enable_webassembly = false` | `typeof WebAssembly === "undefined"` |
| `icu_use_stub_data = true` | `Intl` 返回错误结果 |
| `v8_enable_i18n_support = false` | `Intl` 整个消失 |
| `v8_enable_lite_mode = true` | **关掉 JIT** |
| 关 maglev / turbofan | JIT 分层改变 → 时序可观测 |
| UPX 等压缩壳 | 用户明令禁止 + 运行时行为可观测 |
| 改 V8 源码 | AGENTS.md §1.1：V8 必须零修改 |

---

## 5. 验收门禁（每个方案实施后必须过）

1. **134 项行为测试全绿**
2. **导出符号与 `core/exports/hv8.lds` 一致**（构建脚本已内置门禁，从导出表推导）
3. **`git -C v8 status --porcelain` 为空**（V8 零修改）
4. **`Intl` 功能自检**：`NumberFormat`/`DateTimeFormat` 结果正确
5. **JIT 自检**：`%GetOptimizationStatus` 显示函数确实被优化
6. **时序自检**：一段基准循环耗时与优化前偏差在阈值内
7. **纯净性**：`obj/gin` = 0、`obj/base/libbase.a` = 0

---

## 6. 待你确认的两个问题

1. **ICU locale 范围**：目标环境会出现哪些语言？
   只保留 `en`+`zh`+`ja` 可省约 8 MiB，但若遇到其他 locale 会暴露。
2. **体积目标**：期望降到多少？
   方案 A 之后预计 ~30 MiB；A+C2 之后预计 ~22 MiB。
   若目标是 <15 MiB，则必须触碰第 4 节的红线，需要重新讨论。

---

## 7. 第二轮实测：三个候选全部被证伪

在方案 A 之后又测了三个候选，**全部失败**，但每条都排除了一个方向。

### 7.1 ThinLTO 链接优化（`--lto-O0` → `--lto-O2`）—— **体积反而变大 2.1 MiB**

**发现**：Chromium 默认给链接步骤传 `-Wl,--lto-O0`，
即 **ThinLTO 后端完全不做跨模块优化**。它自带一个 opt-in 配置
`thinlto_optimize_max`，注释明确说适用于"main browser executable or dll"。

**实测**：

| | LTO-O0（默认） | LTO-O2 |
|---|---|---|
| `.text` | 25 087 591 | **27 246 199**（+2.16 MiB）|
| `.rodata` | 13 025 441 | 13 003 109 |
| strip 后总计 | **37.8 MiB** | **39.9 MiB**（+2.1 MiB）|

**为什么变大**：LTO-O2 做**跨模块内联**，而内联会**复制**被调用者的代码到
每个调用点。当大量函数被多处调用时，代码总量反而增加。

> **教训**：「更激进的优化」不等于「更小」。
> 内联是**用体积换速度**的变换，方向与体积优化相反。
> Chromium 默认 O0 是有道理的，不是遗漏。

**已回退。**

### 7.2 `optimize_for_size` —— **对本平台是空操作**

```gn
# build/config/compiler/compiler.gni:98
optimize_for_size =
    !is_high_end_android && (is_android || is_castos || is_fuchsia)
```

它**只对 Android / CastOS / Fuchsia 生效**。而且实测：
```bash
grep -c optimize_for_size v8/BUILD.gn v8/gni/v8.gni
# → 0  和  0
```
**V8 的构建脚本根本不引用这个变量。** 手动设 true 后编译 flag 完全没变（仍是 `-O3`）。

**结论**：在 Linux 上它是**空操作**，无收益。已回退。

### 7.3 cppgc —— **需改 V8 源码，且收益仅 0.10 MiB**

| 证据 | 内容 |
|---|---|
| 依赖关系 | `cppgc_base` 是 `//v8` 的 **`public_deps`**（BUILD.gn:6933）|
| 代码引用 | V8 核心 **78 个文件** 引用 `cppgc::`，**无 `#ifdef` 保护** |
| 开关 | **不存在** `V8_ENABLE_CPPGC` 之类的 GN 参数 |
| 头文件 | `v8-cppgc.h` 是**公开 ABI 头** |
| **实际体积** | 最终产物里只有 **0.10 MiB**（566 个符号）|

**移除它必须改 `v8/BUILD.gn` + 78 个 `v8/src/` 文件 → 违反 AGENTS.md §1.1。**
即使能改，收益也只有 0.10 MiB。**作废。**

---

## 8. 完整账本（37.8 MiB，strip 后）

| 部分 | 大小 | 能否减 |
|---|---|---|
| **`.text`** | **~25 MiB** | |
| ├ turboshaft（JIT 后端） | 5.58 MiB | ❌ 关 = 放弃 JIT |
| ├ maglev（中级 JIT） | 3.63 MiB | ❌ 同上 |
| ├ turbofan（JIT） | 2.34 MiB | ❌ 同上 |
| ├ `v8::internal` 其他 | 6.66 MiB | ❌ 引擎核心 |
| ├ wasm | 1.28 MiB | ❌ JS 可见 |
| ├ icu 代码 | 1.37 MiB | ❌ `Intl` 需要 |
| ├ cppgc | 0.10 MiB | ❌ 需改 V8 源码 |
| └ inspector | 0.00 MiB | ❌ 已被 gc 丢弃 |
| **`.rodata`** | **13.0 MiB** | |
| └ **ICU 数据（682 locale）** | **10.33 MiB** | ❌ 已否决外置 |
| other（libc++/absl/rust） | 8.30 MiB | ⚠️ 已被 gc-sections 尽力 |

### 与 PyMiniRacer 的对比（用户提供的数据点）

| | PyMiniRacer | hv8 |
|---|---|---|
| V8 依赖 | `//:v8` + `v8_libbase` + `v8_libplatform` | **完全相同** |
| `icu_use_data_file` | 未设 → **true（数据外置）** | `false`（**内嵌 10.3 MiB**）|
| `is_official_build` | false | true |
| strip | **无** | ✅ 有 |
| 产物 | `mini_racer.dll` + **`icudtl.dat`** | `libhv8.so`（全内嵌）|

**它的 11.7 MB 与我们的 37.8 MiB 不是同一口径**：
- 它**不含 ICU 数据**（外置成独立文件）
- 它**未 strip**（符号表仍在）
- 若我们把 ICU 外置：37.8 − 10.3 ≈ **27.5 MiB**（已 strip，更小）

**但用户已明确否决外置**，故此项不计入。

---

## 9. 最终结论

在用户给定的四条约束下（**不放弃 JIT + 不被检测 + 禁止压缩壳 + 最大保留功能**），
本轮系统测试了 4 个候选：

| 候选 | 结果 |
|---|---|
| A. 关 perfetto | ✅ 已实施，实测 **−0.5 MiB** |
| B. 关 cppgc | ❌ 需改 V8 源码，收益仅 0.10 MiB |
| D. LTO-O2 | ❌ **体积 +2.1 MiB**（内联复制代码）|
| E. `optimize_for_size` | ❌ 本平台空操作 |

**37.8 MiB 已经是这些约束下的实际下限。**

剩余空间只存在于**违反约束**的方向上：

| 手段 | 可省 | 违反哪条约束 |
|---|---|---|
| ICU 数据外置 | 10.3 MiB | 你已否决（单文件自包含）|
| 砍 locale 到 en+zh+ja | ~8 MiB | **可被 `supportedLocalesOf` 一行检测** |
| 关 WebAssembly | 1.28 MiB | `typeof WebAssembly === "undefined"` |
| 关 maglev | 3.63 MiB | JIT 分层改变 → 时序可观测 |
| 关 turbofan/turboshaft | 7.9 MiB | 放弃 JIT |
| 改 V8 源码去掉 cppgc | 0.10 MiB | AGENTS.md §1.1 |
