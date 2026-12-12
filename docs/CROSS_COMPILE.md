# 八平台交叉编译

在一台 Ubuntu x86_64 主机上，为 8 个目标平台产出 `v8_monolith` 静态库与 `libhv8`。

本文的每个数字都来自本机实测，不是估算。

---

## 0. 隔离：hv8 不再与 chrome_client 共用检出

**这是硬性前提，不是优化。**

hv8 pin 的 Chromium 是 `b75a5a95`，同机的 `chrome_client` pin 的是 `58bcc148`。
两者原先都解析到 `$HOME/chromium/src`，于是谁最后 sync 谁就把 HEAD 挪到对方脚下。
这不是理论问题——`tools/sync-core.sh` 会断言 `HEAD == CHROMIUM_REVISION` 并在不符时退出，
而它当时**正在失败**：

```
sync-core: Chromium revision mismatch: expected b75a5a95..., got 58bcc148...
```

而且这不只是版本号问题：两个 revision 的 V8 子模块相差 **882 个提交**，
V8 版本分别是 **15.3.76** 与 **15.6.75.12**。

现在 hv8 拥有自己的检出：

```sh
tools/bootstrap-isolated-src.sh          # 一次性
```

实现要点（每条都是踩过的坑）：

| 事项 | 做法 | 原因 |
|---|---|---|
| 复制方式 | `cp -a --link`（分条硬链接，排除 `out/`） | 硬链接让复制只花目录项：53,662 个 V8 文件 1.6 秒。**`rsync -aH` 不行**——它的 `-H` 只在传输集内部硬链接，对源已存在的文件会真拷贝，实测把复制变成 41 GB 并把磁盘打到 99% |
| git 元数据 | 每个仓库 `git init` + `objects/info/alternates` 指向**施主**的对象库 | 硬链接复制会共享 `.git`；不隔离元数据，一边的 checkout 会动到另一边的对象库 |
| 嵌套仓库 | 164 个 DEPS 子仓库需要单独 `reset --hard` | 外层 `git checkout` **不会**清理嵌套仓库的未提交改动，实测 `chrome_client` 的 `is_minicronet_build` 补丁曾泄漏进 hv8 的 ICU |
| 工具链包 | clang / rust 也要 pin（见下） | 源码 pin 对了，工具链仍是施主的更新版本，`gn gen` 会硬失败 |

安全性已验证：`cp --link` 之后在副本里 `git checkout`，施主文件的内容与 inode 都不变
（git 用「替换文件」而非「透过共享 inode 写入」）。施主 `chrome_client` 的树全程无损。

---

## 1. 公共 GN 参数（`tools/hv8-args.sh`）

8 个平台共用一份参数，差异只在 `tools/hv8-args.sh` 的 `hv8_emit_target_args()` 里。
单一来源是刻意的：**平台之间的差异必须是刻意的**，8 份手维护的 `args.gn` 会漂移，
而漂移的失败方式最糟——构建成功，产物却和另外 7 个属性不同。

### 规则：不要重述平台感知的默认值

本项目为此付出了**三次**长构建周期的代价，每次都伪装成"加固"：

| 写出来的参数 | 真实后果 |
|---|---|
| `use_icf = true` | Windows 不是 posix，上游本就不开；显式覆盖把 GNU 风格参数塞进 `lld-link`，DLL 链接失败 |
| `v8_enable_pointer_compression = true` | ia32 无法压缩指针（V8 断言 64 位专用），编译期常量表达式直接报错 |
| `v8_enable_maglev = true` | Maglev 没有 32 位移植，ia32 报 `FlagsRegister is not defined` |

三者在 64 位平台上都**恰好等于默认值**，所以看起来无害；
但它们**覆盖了 V8 按架构计算的默认值**，于是 32 位目标直接不可构建。

**规则**：除非要**故意制造**平台差异，否则不要在 `args.gn` 里写任何
平台感知参数的默认值。需要显式时，只为特定目标在 `hv8_emit_target_args()` 里写。

已核实的平台感知参数（**不要**在公共块里写）：

`use_icf`、`v8_enable_pointer_compression`、`v8_enable_pointer_compression_shared_cage`、
`v8_enable_sandbox`、`v8_enable_maglev`、`v8_enable_turbofan`、`v8_enable_webassembly`、
`v8_enable_short_builtin_calls`、`v8_snapshot_toolchain`、`use_thin_lto`（Apple 例外）

**验证方法**：`gn args <out> --list=<arg>` 或在生成的 `.ninja` 里 grep 对应 `‑D` 宏，
确认每个平台解析到的值与预期一致——而不是假设写对了。

### 白名单（反检测生死线，绝不可关）

| 参数 | 值 | 为什么 |
|---|---|---|
| `v8_enable_i18n_support` | `true` | `Intl.DateTimeFormat` / `Collator` / `NumberFormat` 是最高频探针之一 |
| `v8_enable_webassembly` | `true` | Turnstile / Akamai 把检测逻辑编成 Wasm，缺失是致命语法错误 |
| `v8_enable_turbofan` | `true` | 无 JIT 则 PoW 与浮点探针全崩；V8 还断言 Wasm 需要 Turbofan |
| `v8_enable_maglev` | `true` | 属于真实分层阶梯，删掉会改变优化时序（可观测） |
| `v8_enable_temporal_support` | `true` | 现行浏览器都有，特性探测可见 |
| `v8_enable_pointer_compression` | `true` | 决定堆布局与对象大小，官方构建均开启 |

### 黑名单（纯开发期设施，JS 不可观测）

`v8_enable_disassembler` / `v8_enable_gdbjit` / `v8_enable_vtunejit` /
`v8_postmortem_support` / `v8_enable_debug_code` / `v8_enable_object_print` /
`v8_enable_verify_heap` / `v8_enable_runtime_call_stats` / `v8_enable_test_features` /
`v8_enable_handle_zapping` 全部 `false`。

它们只影响开发者能看到什么（反汇编、调试器挂载、验尸元数据），
**不能改变脚本观测到的行为**，所以与上面那组不同，关掉它们没有可被探测的痕迹。

### Profile 与链接

```gn
is_debug = false            is_official_build = true     is_component_build = false
symbol_level = 0            dcheck_always_on = false     chrome_pgo_phase = 0
use_thin_lto = true         use_icf = true               use_clang_modules = false

v8_monolithic = true
v8_monolithic_for_shared_library = true
v8_use_external_startup_data = false
v8_use_perfetto = false
icu_use_data_file = false   icu_use_stub_data = false
```

三个必须解释的点：

- **`v8_monolithic_for_shared_library = true`**：V8 默认 TLS 是 `local-exec`，
  lld 在共享库里拒绝它（`relocation R_X86_64_TPOFF32 cannot be used with -shared`）。
  该参数把 `thread_local` 藏到调用后面。**不加它 `.so` 直接链接失败。**
- **`v8_use_external_startup_data = false`**：`v8_monolithic` 断言快照必须内嵌
  （`v8/BUILD.gn:8245`）。内嵌快照正是毫秒级上下文创建与官方内建初始化时序的来源——
  也就是让内建原型链看起来「没被动过」的那个性质。
- **`v8_use_perfetto = false`**：否则 V8 会链上 Chromium 的追踪后端，
  1553 个链接输入里占 330 个（17.49 MiB），且没有一个能从 JS 到达。

### 已核实**不存在**的参数（写了会硬失败）

`gn gen` 带 `--fail-on-unused-args`，名字写错即报错。以下名字在本检出里**不存在**，
不要在 `args.gn` 里写：

| 不存在的名字 | 现状 |
|---|---|
| `v8_use_snapshot` | 该概念已被内嵌快照取代，参数已移除 |
| `v8_check_microtasks_scopes` | 本检出无此参数 |
| `v8_enable_slow_asserts` | 本检出无此参数 |
| `v8_enable_code_comments` | 实际名字是 `v8_code_comments` |
| `blink_symbol_level` | V8-only 构建没有 blink，该参数不存在 |
| `icu_data_dir_override` | ICU 数据目录由 `third_party/icu/BUILD.gn` 按平台硬编码选择 |
| `v8_enable_turbofan` 的显式赋值 | 合法，但默认已是 `!v8_enable_lite_mode`，写 `true` 是冗余的加固 |

另外 `dcheck_always_on` 在 `build/config/dcheck_always_on.gni`，
`is_official_build` 在 `build/config/BUILDCONFIG.gn` —— 都在，只是不在 `v8/` 下。

---

## 2. 八平台差异矩阵

`target_cpu` 用 GN 拼写，**不是**市场名：32 位 x86 是 `x86`（不是 `ia32`），
x86_64 是 `x64`。

| # | 目标 | `target_os` | `target_cpu` | 专属参数 | 产物 |
|---|---|---|---|---|---|
| 1 | `linux-x86_64` | `linux` | `x64` | `use_sysroot = true` | `libv8_monolith.a` |
| 2 | `linux-x86` | `linux` | `x86` | `use_sysroot = true`；`v8_enable_pointer_compression = false`；`v8_enable_sandbox = false` | `libv8_monolith.a` |
| 3 | `linux-arm64` | `linux` | `arm64` | `use_sysroot = true` | `libv8_monolith.a` |
| 4 | `windows-x86_64` | `win` | `x64` | `use_lld = true` | `v8_monolith.lib` |
| 5 | `windows-x86` | `win` | `x86` | `use_lld = true`；指针压缩/沙箱关闭 | `v8_monolith.lib` |
| 6 | `windows-arm64` | `win` | `arm64` | `use_lld = true` | `v8_monolith.lib` |
| 7 | `macos-x86_64` | `mac` | `x64` | `use_system_xcode = false`；`use_thin_lto = false`；`enable_dsyms = false` | `libv8_monolith.a` |
| 8 | `macos-arm64` | `mac` | `arm64` | 同上 | `libv8_monolith.a` |

### 32 位为何关指针压缩与沙箱

指针压缩要求 4 GB 可预留地址空间，在 ia32 上不可行；V8 自己的默认值里
`v8_enable_pointer_compression` 只对 `x64/arm64/loong64` 为真。显式写出是为了
让 32 位目标的选择出现在 `args.gn` 里，而不是依赖默认值恰好正确。

> **注意（反检测）**：开启指针压缩的 64 位构建与关闭它的 32 位构建在堆布局上不同，
> 这是官方 V8 本身就有的平台差异（32 位官方构建同样没有指针压缩），因此不构成异常特征。

### macOS 为何 `use_thin_lto = false`

不是取舍，是**链接器的确凿缺陷**。Chromium 在
`build/config/compiler/BUILD.gn:879` 附近把 `-fwhole-program-vtables` 与 ThinLTO 一起开启，
于是编译器认为链接期能看到全部 vtable，某些 vtable 只发弱定义；
而默认链接跑在 `-Wl,--lto-O0`（无跨模块分析），`ld64` 的 `-dead_strip` 又把弱定义丢掉：

```
ld64.lld: error: undefined symbol:
  vtable for v8::internal::OwningExternalStringResourceImpl<...>
```

Linux/Windows 不受影响，因为 `--gc-sections` 会保留仍被引用的弱符号。
已验证：关掉 ThinLTO 后该错误消失，链接成功，产物是正常的 Mach-O dylib。

### macOS SDK 版本是发现的，不是写死的

脚本用 `ls -d $OSXCROSS_TARGET/SDK/MacOSX*.sdk | sort -V | tail -1` 选最新，
并把版本写给 GN（`mac_sdk_path` / `mac_sdk_official_version`）。
写死 `26.5` 会在工具链刷新后立刻失效。

---

## 3. 工具链：源码 pin 之外还要 pin 工具链包

Chromium 的工具链不是一次下载，而是**多个 GCS 包**，且 Linux 的 clang 包
**只含宿主 runtime**。交叉到 Windows/macOS 需要单独的 compiler-rt 包：

```sh
third_party/llvm-build/Release+Asserts/lib/clang/24/lib/windows/   # 来自 clang-win-runtime-library
third_party/llvm-build/Release+Asserts/lib/clang/24/lib/darwin/    # 来自 clang-mac-runtime-library
```

`update.py` 只在看到 `.gclient` 里的 `target_os` 时才抓它们。所以 hv8 在自己的
检出旁放了一份 `.gclient`：

```python
target_os = ["win", "mac"]
```

这是官方机制，不是 hack——比起打补丁到 GN 或工具链，它能扛住下次工具链刷新。

### 两个必须 pin 的工具链包

| 包 | 命令 | 不 pin 的后果 |
|---|---|---|
| clang | `python3 tools/clang/scripts/update.py --package=clang` | `gn gen` 硬失败：`clang_revision="..." but update.py expected "..."` |
| rust | `python3 tools/rust/update_rust.py` | 同样的断言，换成 `rustc_revision` |

因为检出是硬链接克隆的，这两个包也会带着施主的**更新**版本过来。
`tools/setup-toolchain.sh` 会比对 stamp 并自动抓取正确版本。

### `cl.exe` 交叉构建补丁

`build/toolchain/win/setup_toolchain.py` 断言 `cl.exe` 在 `PATH` 里，
用它定位 MSVC 的 bin 目录。**xwin 根本不带 `cl.exe`**（它是 clang-cl SDK，只有头与导入库）：

```
AssertionError: cl.exe is not found in PATH: None
```

`tools/prepare-xwin-toolchain.py` 幂等地把这次查找改成非 Windows 宿主可选。
**这是可证明安全的，不是绕过**：`vc_bin_dir` 的唯一消费方是
`build/toolchain/win/toolchain.gni` 里 `msvc_toolchain(...)` 的若干实例，
而它们全都被 `if (host_os == "win")` 包着。在 Linux 宿主上那个块根本不存在，
空 `vc_bin_dir` 永不会被解引用。Chromium 自己的注释也写明它「exclusively uses the
win_clang_ toolchain」，MSVC 那个只为 Windows 宿主上的 V8/WebRTC 保留。

这是 hv8 **唯一**会写受版本控制 Chromium 文件的地方，所以它带标记、检查锚点、
重复执行不会二次应用，且锚点找不到时会明确报错而不是静默跳过。

---

## 4. ICU 数据裁剪

**目标：保留全部 `Intl`，只裁数据，绝不动代码。**

`v8_enable_i18n_support = false` 省得更多，但 `Intl` 是探针高频面，
所以代码保留，只让**数据**变小。

### 结论先说：不要自己写过滤器

Chromium 已经为这份数据集提供了**生产用过滤器**：
`third_party/icu/filters/common.json`，而 `third_party/icu/common/icudtl.dat`
就是它的产物。

**手写过滤器是错的，本项目实测过**：自己从零写的过滤器产出 **11.1 MiB**，
比 Chromium 的 **10.8 MiB 更大**。原因很直接——自写过滤器要重新推导
哪些 feature 类别与 112 条 resource filter 有用，即使 13 条推对、1 条推错，
结果仍然更差。

所以 `tools/icu/filter-intl.json` 是 **`common.json` 的逐字副本 + 一处实测增量**。
其余全部（排序、货币、时区、复数、断行规则、153 个 locale 集合、
`implicithan` 排序数据）都沿用 Chromium 的选择——
这也正是真实浏览器的选择，而「和探针预期的引擎一致」比省下的字节更重要。

### 唯一的增量：断行词典

实测从解包数据集量出，断行词典占 11.1 MB 中的 **2.49 MB**：

| 文件 | 大小 |
|---|---|
| `brkitr/cjdict.dict` | 1960 KB |
| `brkitr/burmesedict.dict` | 248 KB |
| `brkitr/thaidict.dict` | 124 KB |
| `brkitr/khmerdict.dict` | 96 KB |

它们只能经 `Intl.Segmenter` 的 `word`/`sentence` 粒度触达（CJK 与东南亚文字）。
`Intl.Collator` / `DateTimeFormat` / `NumberFormat` / `PluralRules` / `ListFormat`
都不读它们；词典缺失时分词会退化到基于规则的路径，**而不是抛异常**。

### 实测结果

| 数据集 | 大小 | 说明 |
|---|---|---|
| ICU 上游原始 | ~26 MB | 未过滤 |
| Chromium `common/icudtl.dat` | 10,822,000 | 已过滤，656 locale，`implicithan` |
| 自写过滤器（已废弃） | 11,666,416 | **比基线更大**，见上 |
| **hv8（当前）** | **8,525,168 (8.1 MiB)** | Chromium 过滤器 + 去断行词典，**−21.2%** |

裁剪后仍保留（已用 `icupkg` 解包核对）：

- `coll/` 99 个 locale + `ucadata.icu`（`Intl.Collator` 必需）
- `curr/` 312 个 locale（`Intl.NumberFormat` 货币）
- `zone/` + `zoneinfo64.res`（完整 tz 数据库，`Intl.DateTimeFormat` 时区）
- `lang/` `region/` `unit/`（`Intl.DisplayNames`）
- `brkitr/` 28 个规则文件（词典之外的断行规则保留）

### 为什么不能更小

剩下的 8.1 MiB **几乎全是探针可见的 Intl 数据**：
排序 2.0、货币 1.9、语言名 1.9、时区 1.9、地区名 1.3、单位 1.3 MiB。
再切就会改变 `Intl.Collator` / `NumberFormat` / `DateTimeFormat` / `DisplayNames`
的返回值——这正是本项目明确拒绝的取舍（见 `docs/SIZE.md` §3）。

因此 `tools/icu-build.sh` 的体积门禁是**相对基线**而不是绝对值：
只要求「比 Chromium 那份小」，因为绝对值无法表达真正的不变量
（基线会随 Chromium 升级 ICU 而移动）。

### 两个会静默失败的坑（都踩过）

**1. 键名是 `localeFilter`（单数）。** 写成 `localeFilters` **不报错**：
ICU 会用 `filtration_schema.json` 校验过滤器，但违规只作为 **warning** 输出，
未知键被直接丢弃。实测后果是构建出 **959 个 locale 而不是要求的 76 个**，
数据集 **25 MB —— 比要替换掉的 10.8 MB 还大**。

`tools/icu-build.sh` 现在在构建前用 ICU 自己的 schema 校验过滤器，
不通过就直接失败，因为「构建成功但数据集是错的」正是这类失败的样子。

**2. 注释必须顶格。** ICU 的 `CommentStripper` **只剥离行首** `//`。
缩进的注释会存活下来，文件随即 JSON 解析失败：

```
JSONDecodeError: Expecting property name enclosed in double quotes
```

**3. `includeChildren` 默认为 true**，所以列基础语言标签即可，子 locale 会自动保留。

### 无需打补丁的安装路径

`third_party/icu/BUILD.gn` 按平台硬编码 `data_dir`，非 Android/iOS/ChromeOS/minicronet 时
`data_dir = "common"`，读的正是 `third_party/icu/common/icudtl.dat`。
**替换该文件即可，不需要改任何源码文件。**

这一点比隔壁仓的路线更省风险：隔壁仓新建了 `minicronet/` 目录并打补丁选它，
那是因为两个项目共用一棵检出。hv8 现在独占检出，所以能用零补丁路线。

### 版本控制状态（实测，且纠正一处早期误述）

早先本文写过「`common/icudtl.dat` 是非受控文件，替换它不影响 `git status`」。
**这是错的**：`git -C third_party/icu ls-files` 显示它在**嵌套的 icu 仓库里受控**，
替换它会让那个嵌套仓库变脏。

准确的事实是：

| 文件 | 归属 | 替换/修改的后果 |
|---|---|---|
| `third_party/icu/BUILD.gn` | 嵌套 icu 仓库（受控） | 嵌套仓库变脏 |
| `third_party/icu/common/icudtl.dat` | 嵌套 icu 仓库（受控） | 嵌套仓库变脏 |
| `v8/**` | v8 仓库 | **始终 pristine** |

所以零补丁路线的优势**不是**「不弄脏任何仓库」——两条路都会弄脏嵌套 icu 仓库。
真正的优势是**不改构建逻辑**：替换数据文件后，`BUILD.gn` 选择数据集的代码路径
与上游逐字一致；而打补丁去新建并选择 `minicronet/` 分支，则依赖那个分支继续存在。

另外两点值得记录：

- 嵌套 icu 仓库**本来就与上层 gitlink 不符**（记录 `8cc91d9b`，实际 `5aa52620`），
  这在施主树里也一样，是既有状态，不是 hv8 引入的。
- AGENTS.md 1.1 保护的是 **v8**，而 v8 在两条路线下都保持零修改。
  这一点由 `tools/check-isolation.sh` 每次验证，不靠人工确认。


### 用法

```sh
tools/icu-build.sh --src "$HV8_CHROMIUM_SRC"
```

流程：真实复制 ICU 源码到 `/tmp/hv8-icu-build`（**必须真复制**，因为构建会写它），
第一趟构建 ICU 工具，第二趟带 `ICU_DATA_FILTER_FILE` 重建数据。
产物同时落到检出与仓库的 `core/icu/icudtl.dat`。
原文件备份为 `icudtl.dat.hv8-pristine`，写入前先断开硬链接。

## 4.5 为什么 pin 老 revision 对反检测反而是对的

隔离把 hv8 固定在 Chromium `b75a5a95`（V8 **15.3.76**），
而 `chrome_client` 在 `58bcc148`（V8 **15.6.75**）。这不是「落后」，是**一致性**：

| | Chromium | V8 | hv8 声明的 UA |
|---|---|---|---|
| hv8 | 153.0.8010.37 | **15.3.76** | `Chrome/153.0.0.0` |
| chrome_client | 58bcc148 | 15.6.75 | — |

V8 的版本号与 Chrome 主版本是绑定的（Chrome 15X ↔ V8 15.X）。
`Chrome/153` 配 `V8 15.3.76` 是**自洽的一对**；而 V8 的版本串会从
`Error.stack`、`process.versions`（若暴露）等路径被读到。

**风险点是反过来的**：如果 hv8 声明的 UA 用 153、而引擎链的是更新的 V8，
探针把 UA 与 `Error.stack` 里的 V8 版本对照就会发现不一致。
所以「跟 `chrome_client` 用同一棵树」不只是工程耦合问题，
它还可能把 hv8 推进一个**自身版本组合互相矛盾**的状态。

`tools/check-isolation.sh` 每次构建前验证 v8 revision 与 Chromium pin 匹配，
这条性质因此是被机器守住的，而不是靠记忆。

## 5. 流水线

```sh
tools/setup-toolchain.sh                  # 一次性环境准备（幂等）
tools/build-all.sh                        # 8 目标串行：build → strip → audit → package
tools/build-all.sh --targets linux-x86_64 # 只做一个
tools/build-all.sh --gn-only              # 只跑 gn gen（秒级，验证参数）
tools/build-all.sh --force                # 已存在的产物也重编
```

### 为什么串行，以及为什么不能并行

每个 ThinLTO 后端任务峰值数 GB。本机 8 核但**只有约 4 GB 空闲**，
并发两个平台不会快一倍——内核开始回收，全机所有进程一起卡住。
所以目标是**一个一个编**，链接阶段另外限到 `HV8_LINK_JOBS`（默认 2）。

### 单目标失败不中断整轮

矩阵构建的意义就是知道哪些平台坏了，第一个失败就 abort 会把其余信息全藏掉。
退出码在有任何失败时非零。

### 可续跑

产物已存在就跳过（`--force` 覆盖）。判断依据是**归档文件是否存在**而不是标记文件，
因为标记文件会对一个从未完成的链接谎报成功。

### 产物审计（`tools/check-artifacts.sh`）

每项都对应一个「构建成功也看不出来」的缺陷：

| 检查 | 为什么它必须是门禁 |
|---|---|
| 构建主机路径泄漏（`$HOME`、`$HV8_CHROMIUM_SRC`、`chromium/src`、`/out/Hv8-`） | `.comment`/DWARF 里的绝对路径会把开发机名字带进发布产物 |
| 调试/断言串（`Check failed:`、`DCHECK failed` 等） | 只存在于插桩构建，等于告诉探针「这不是原版引擎」 |
| `Intl.DateTimeFormat` / `NumberFormat` / `Collator` / `WebAssembly` / `TurboFan` **必须存在** | 白名单的回归门禁：把 Intl 或 Wasm 关掉的改动**不会让构建失败**，会一路静默通过 |
| strip 后导出表仍在 | 符号表是 ABI 唯一来源时，strip 会静默产出空导出表，在消费方才炸 |
| `--static` 时检查 `v8_monolith` 归档存在且体积合理 | 归档小得离谱说明根本没链上 V8 |

`strip` 用 `--strip-unneeded`：符号表约占未 strip 产物的三分之一且对发布无用，
而导出的 ABI 由 version script / `.def` / `exported_symbols_list` 声明，
住在动态符号表里，strip 动不了它——这一点是**验证**的，不是假设的。

### 打包

`zstd -19` 而非 gzip：同压缩率下解压快数倍，而归档在每次安装时都要解。

---

## 5.5 三个只在真机上才暴露的构建缺陷

三个平台各踩中一个，**都不是参数写错，而是"缺东西"**，
所以 `gn gen` 全部通过、编译也全部通过，直到最后一步才炸。
这也是为什么 `gn gen` 绿了不等于平台可用。

| 平台 | 症状 | 真因 |
|---|---|---|
| Windows | `lld-link: error: ignoring unknown argument '-Wl,--icf=all'` | 我在 args.gn 里显式写了 `use_icf = true`，而上游默认是 `(is_posix \|\| is_fuchsia) && ...`——Windows 不是 posix，上游本就不开。显式覆盖把 GNU 风格参数塞进了 lld-link |
| macOS | `FileNotFoundError: .../bin/llvm-otool` | clang 包**不含** `llvm-objdump`；Chromium 单独发一个 `objdump` 包（`update.py --package=objdump` → `llvmobjdump`）。`build/toolchain/apple/linker_driver.py` 用 `llvm-otool`（`llvm-objdump` 的符号链接）生成 dylib 的 `.TOC` |
| 全部 | `check-isolation` 报 `build/win_toolchain.json` 仍与施主共享 inode | 硬链接克隆的固有后果；构建会写它，所以必须先用 `unshare-tree.sh` 断开 |

三条都已在脚本里修掉并加了防回归：

- `use_icf` **不再写进 args.gn**，改为继承上游的平台感知默认值。
  这是一条通用教训：**重述一个已经平台感知的默认值，等于凭空制造平台差异。**
- `setup-toolchain.sh` 会检查 `llvm-objdump` 并在缺失时抓 `objdump` 包。
  macOS 的这个失败尤其具有迷惑性——dylib **已经链接成功**了，
  失败的只是链接后生成 TOC 的那一步，看起来像链接错误，其实是缺工具。
- `check-isolation.sh` 每次构建前验证构建会写的文件都有私有 inode，
  已接进 `build-all.sh` 作为前置门禁（不是警告）。

## 5.55 三个环境缺陷：脚本假设了"干净"环境

这三个都不是平台问题，而是**脚本假设了某个环境变量一定存在**。
它们在本机开发时从不出现，因为本机什么都有；一进容器、CI、systemd unit
就全部暴露。验证方式是：把 `HOME` 和 `PATH` 都清空再跑 `check-targets.sh`。

| 症状 | 真因 | 修法 |
|---|---|---|
| `build-core-linux-x86.sh: line 145: HOME: unbound variable` | `set -u` 下直接引用 `$HOME` 拼 32 位运行时目录 | 运行时目录改为 `/tmp/hv8i`，可用 `HV8_I386_RUNTIME_DIR` 覆盖。**它本来就不该在 home 里**——那是构建产物 |
| `resolve_chromium_toolchain` 返回 `/chromium` | HOME 未设时拼接成 `${HOME:-}/chromium` | 顺序改为 `$HOME/chromium` → 源码树的兄弟目录 → 空串；空串让调用方用自己的消息失败，而不是继承一个谁都没建过的路径 |
| Windows 配置阶段 `KeyError: 'PATH'` | `build/vs_toolchain.py` 直接索引 `os.environ['PATH']`，没有默认值 | `gn gen` 调用时显式传 `PATH`。只在脚本里 `export` 不够：`exec_script()` 起的子进程拿到的是 **gn 进程**的环境 |

第三个尤其值得记：错误信息读起来像"Visual Studio 装坏了"，
而真实原因是一个环境变量不在。**一个缺失的变量伪装成一套损坏的 SDK**，
这就是为什么失败消息必须由脚本自己给出——现在它是：

```
build-core: windows-x86_64: no Chromium toolchain root found.
build-core: set CHROMIUM_TOOLCHAIN to the directory holding xwin-winsysroot,
build-core: or XWIN_ROOT to the winsysroot itself.
```

### 一个让门禁假绿的 shell 陷阱

`check-artifacts.sh` 的五项反检测检查（Intl.DateTimeFormat / NumberFormat /
Collator / WebAssembly / TurboFan）**一直是假通过**：

```bash
set -Eeuo pipefail
strings -a "$lib" | grep -qF -- "DateTimeFormat"
```

`grep -q` 命中第一条就退出，`strings` 收到 SIGPIPE 返回 141，
而 `pipefail` 让**整个管道**以 141 失败。于是"存在"被读成"缺失"。

实测：那个库里 `DateTimeFormat` 出现 **126 次**，检查却报它不存在。

同一模式还在另外三处（`build-python-extension.sh` 的 RUNPATH 检查、
`build-wheel.sh`、CI 的 `ldd` 检查），全部改成 `grep -c` 再在 shell 里比数字。
`grep -c` 会读完整个输入，不发信号，`pipefail` 看到的是干净管道。

**这类 bug 的危险在于它让门禁静默失效**：门禁存在、CI 绿、日志里全是 ok，
而它检查的东西从来没被检查过。发现它靠的是"手动 grep 有 126 处，脚本说没有"
这个矛盾——不是靠读代码。

### 32 位运行时的路径长度是硬约束

`PT_INTERP` 在 i386 sysroot 里是按 `/lib/ld-linux.so.2` 分配的，
**19 字节含结尾 NUL**，且这个段在文件里是定长的，改不长。
第一版把运行时放在 `$OUT_DIR/i386-runtime`，实测：

```
WARNING bytecode_builtins_list_generator: new interpreter
  ".../out/Hv8-linux-x86/i386-runtime/ld.so" needs 70 bytes but only 19 are
  available; use a shorter runtime path
```

补丁被跳过，然后生成器在构建的**很后面**才以 FileNotFoundError 失败。
改成 `/tmp/hv8i`（`/tmp/hv8i/ld.so` = 15 字节）后警告消失，验证通过。

### `check-targets.sh` 曾只覆盖 6/8

列表是手写的，漏了 `linux-x86` 和 `windows-x86`——而这两个恰好是 32 位路径
有问题的那两个。**一个静默覆盖 6/8 的检查比没有检查更糟**，因为它读起来像"全绿"。
现在列表从实际存在的脚本派生，生成器加目标就不可能被检查漏掉。

## 5.6 32 位 x86：无需 root 的解法（已解决）

`linux-x86` 与 `windows-x86` 曾长时间卡住。**根因**：V8 的启动快照是预编译机器码，
所以产出它的工具必须在目标指令集上运行；对 x86 目标，V8 把生成器
（`bytecode_builtins_list_generator`、`gen-regexp-special-case`、`torque`、`mksnapshot`）
编成 **32 位**并在构建宿主上执行。宿主没有 32 位运行时就会失败：

```
FileNotFoundError: [Errno 2] No such file or directory: './clang_x86/bytecode_builtins_list_generator'
```

**报错极具误导性**：文件存在，且是合法 ELF 32-bit（两个目标都实测），
只是 kernel 找不到 `/lib/ld-linux.so.2` 来启动它。

### 官方解法（需要 root）

```sh
sudo apt-get install libc6-i386 lib32stdc++6
```

### 本项目采用的解法（无需 root）

排查中发现两件事，使得无 root 方案可行：

1. **本机内核本来就支持 32 位**：`CONFIG_IA32_EMULATION=y`，
   且一个手写的裸 i386 ELF 能正常执行（`exit=0`）。
   缺的只是一个**标准路径上的 loader**。
2. **旧 loader 不可用，新的可用**：Chromium sysroot 自带的 glibc 2.31 loader
   在本机 7.0 内核上 **SIGSEGV**（`strace` 确认，exec 后立即崩）；
   而系统里 snap 附带的 glibc 2.39 loader **能正常运行真实的 32 位 C++ 生成器**。

于是 `tools/hv8-i386-runtime.py`：

1. 从 snap 里取一个可用的 32 位 loader，连同所需的 32 位库
   （`libc`/`libm`/`libpthread`/`libgcc_s`/`libstdc++` 等）装到 `~/rt`；
2. 把每个 32 位工具的 **ELF interpreter 改成 `~/rt/ld.so`**（原地改写 PT_INTERP）。

改写 interpreter 比其它方案都干净：**不碰构建图**，
gn/ninja 仍然照常 `./bytecode_builtins_list_generator` 调用，kernel 自己去找私有 loader。

**路径必须短**：ELF 的 interp 字段空间有限，所以运行时放在 `~/rt`（17 字符）。

### 一个必须记录的构建顺序陷阱

链接生成器与执行它的是 **两条独立的 ninja 边**，会被并发调度，
所以「先构建工具、再打补丁」并不成立——工具刚出现就可能已被执行：

```
[462/463] LINK clang_x86/gen-regexp-special-case
[463/463] ACTION //v8:run_gen-regexp-special-case
FAILED: gen/v8/src/regexp/special-case.cc
```

因此 `build-core-*.sh` 对 x86 目标采用**收敛式循环**：
先把四个生成器按名字链接（ninja 链接具名目标后会停下），
打补丁，再跑正常构建；每次失败后重新打补丁并重试，
ninja 的增量特性保证每轮都有进展，很快收敛。

生成器目标名各平台不同（`tool` vs `clang_x86/tool`），所以名字是**查出来的**而不是写死的。

### 三条走不通的路（全部实测，别再试）

| # | 尝试 | 结果 |
|---|---|---|
| 1 | `v8_snapshot_toolchain = "//build/toolchain/linux:clang_x64"` | 生成器可运行，但推进到快照汇编即失败：`error: register %rbp is only available in 64-bit mode`（x64 mksnapshot 产出了 x64 代码） |
| 2 | 同上 + 关指针压缩以对齐 `TAGGED_SIZE_8_BYTES` | 仍失败：快照指令集问题与堆布局无关 |
| 3 | 全局强制 `v8_enable_maglev = true` / `v8_enable_pointer_compression = true` | 各自单独就打挂 ia32：Maglev 无 32 位移植；指针压缩被断言 64 位专用 |

第 1 条的失败恰好解释了**为什么 V8 没有 `clang_x64_v8_x86`**：
V8 为 `clang_x64_v8_arm64`（x64 上运行、产出 ARM64 代码）提供了工具链，
但 x86 的代码发射路径无法这样选择。

## 6. 体积：实测数字（8/8 平台全部完成）

8 个目标全部走完 `gn gen` → 编译 → `v8_monolith` → strip → 审计 → 打包，
每种二进制格式都覆盖到（ELF32/ELF64、COFF i386/AMD64/ARM64、Mach-O x86_64/arm64）。

| 目标 | 格式（实测） | 共享库 | 压缩包 | 静态库 `v8_monolith` |
|---|---|---|---|---|
| linux-x86_64 | `elf64-x86-64` | 35.6 MiB | **9.1 MB** | 174.4 MiB |
| linux-x86 | `elf32-i386` | 34.2 MiB | **9.2 MB** | 249.9 MiB |
| linux-arm64 | `elf64-littleaarch64` | 34.8 MiB | **8.7 MB** | 174.7 MiB |
| windows-x86_64 | `COFF-x86-64` | 38.6 MiB | **10.1 MB** | 494.1 MiB |
| windows-x86 | `COFF-i386` | 33.5 MiB | **9.4 MB** | 458.2 MiB |
| windows-arm64 | `COFF-ARM64` | 36.2 MiB | **9.4 MB** | 465.7 MiB |
| macos-x86_64 | `Mach-O x86-64` | 37.4 MiB | **9.5 MB** | 108.7 MiB |
| macos-arm64 | `Mach-O arm64` | 35.9 MiB | **8.7 MB** | 103.3 MiB |

**全部 8 个压缩包落在 8.7–10.1 MB**，命中 10–12 MB 目标区间。

架构是从**发布包本身**解出来核对的（`llvm-readobj --file-headers`），不是从构建日志推断的：

```
linux-x86      Format: elf32-i386        Machine: EM_386 (0x3)
windows-x86    Format: COFF-i386         Machine: IMAGE_FILE_MACHINE_I386 (0x14C)
windows-arm64  Format: COFF-ARM64        Machine: IMAGE_FILE_MACHINE_ARM64 (0xAA64)
macos-arm64    Format: Mach-O arm64
```

### 关于静态库的诚实结论

**「压缩后 10–12 MB」对 `v8_monolith` 不成立。** 静态库尚未链接、未做死代码消除：
103–494 MiB。让它落到 10 MB 只能靠关掉 Intl 或 WebAssembly，那是明文禁止的方向
（`docs/SIZE.md` §3）。两类产物面向不同消费者，因此分开打包：

```sh
tools/build-all.sh                      # hv8-core-<target>      ~9 MB  可加载库
tools/build-all.sh --with-monolith      # hv8-monolith-<target>  大     静态库
```

把静态库塞进默认包**试过且是错的**：分布包从 9 MB 涨到 53–73 MB，与体积目标相反。

### ICU 裁剪的实际贡献

| 数据集 | 大小 |
|---|---|
| 上游 ICU 原始 | ~26 MB |
| Chromium `common/icudtl.dat` | 10,822,000 |
| **hv8 裁剪后** | **8,525,168** |

即 **−2.3 MB（−21.2%）**，且保留全部 Intl 可观测功能（第 4 节有 `icupkg` 核对）。

### 复现全部 8 个目标

```sh
tools/setup-toolchain.sh        # 幂等环境准备 + 自检
tools/build-all.sh              # 串行构建 8 平台并打包
```

单机（8 核 / 7 GB）全部串行完成；每个平台约 1–2 小时，PhinLTO 链接显式限流。
