# hv8 总体规划与约束 v0.3

> 状态：**规划定稿，待批准实施**
> 本文是强制约束，不是建议。与代码冲突时以代码和门禁为准，并把文档改对。
> 参考基线：同一 Chromium revision 的已验证工程 chrome_client（同机同级目录）。

---

## 0. 事实基线（全部实测，非推测）

### 0.1 设计来源
`V8嵌入框架设计.pdf`（26 页，24 节，ChatGPT 设计对话）。其核心结论全部采纳：
V8 Standalone Embedder 路线、IsolatePool、HostRuntime（非 Browser）、nanobind、极简 EventLoop、精选 Host API。

### 0.2 本地环境

| 资源 | 路径 | 版本 |
|---|---|---|
| Chromium 源码 | `$CHROMIUM_SRC`（默认 `~/chromium/src`） | 153.0.8010.37 |
| Chromium revision | — | `b75a5a95ea1a1b55bdbfd6d9f42d47be7507fb8b` |
| V8 源码 | `$CHROMIUM_SRC/v8` | **15.3.34**（2.8 GB） |
| depot_tools | `$DEPOT_TOOLS` | gn 2517 / ninja 1.12.1 |
| gn（构建用） | `$CHROMIUM_SRC/buildtools/linux64/gn` | 2517 |
| ninja（构建用） | `$CHROMIUM_SRC/third_party/ninja/ninja` | 1.12.1 |
| clang | `third_party/llvm-build/Release+Asserts/bin/clang` | — |
| Windows 交叉 | `xwin-sdk` / `xwin-winsysroot` | CRT + SDK + VC |
| macOS 交叉 | `toolchains/osxcross` + `macos-sdk` | MacOSX26.5.sdk |
| 磁盘 | `/` | 196 GB 总 / **55 GB 可用** |

### 0.3 已验证的 8 平台交叉编译链

`chrome_client` 的 MiniCronet 已在**同一台机器**产出全部 8 平台二进制，每个 out 目录仅 1.1–1.2 GB：

| 目标 | out 目录 | 产物 |
|---|---|---|
| linux-x86_64 | MiniCronet-linux-x86_64 | `libminicronet.so` (8.7 MB) |
| linux-arm64 / linux-x86 | 同名 | `.so` |
| windows-x86_64 | MiniCronet-win-x86_64 | `minicronet.dll` (10.2 MB) |
| windows-arm64 / windows-x86 | 同名 | `.dll` |
| macos-x86_64 / macos-arm64 | 同名 | `.dylib` |

**这推翻了 v0.1 的悲观假设**：V8 不需要在 GitHub CI 构建（runner 仅 14 GB SSD），也不需要外部预编译库。

### 0.4 参考实现位置（用户要求"参考 chromium 实现"）

> ⚠️ **v0.4 修正**：下表区分"可依赖"与"仅参考"。`参考 ≠ 依赖`（R15）。

### 可依赖（都在 `v8/` 仓库内）

| 需求 | 对象 |
|---|---|
| 事件循环 / Platform | `v8/src/libplatform/`：`DefaultPlatform`、`DelayedTaskQueue`、`DefaultForegroundTaskRunner` |
| 线程/同步 | C++ 标准库 `std::thread` / `std::mutex` / `std::condition_variable` |
| V8 绑定原语 | `v8::ObjectTemplate`、`SetAccessorProperty`、`MarkAsUndetectable`、`SetHandler` |

### 仅参考（禁止链接）

| 需求 | 参考对象 | 我们怎么做 |
|---|---|---|
| C++↔JS 绑定写法 | `gin/` | 手写 `v8::ObjectTemplate` |
| 时间/时钟 | `base/time/` | `std::chrono` |
| 随机数 | `base/rand_util.h` | 平台 CSPRNG（`getrandom`/BCrypt/arc4random） |
| 平台身份 | `base/system/sys_info.h` | 直接读 OS（`sysconf`/`GetSystemInfo`/`sysctl`） |
| Host 语义 | `third_party/blink/renderer/core/` | 照 IDL 语义用 V8 原生 API 重写 |
| 网络（compat） | `net/` | 见 `docs/HOST.md` §4 禁止清单 |

### 0.5 备选路线已验证（降级为 fallback）

后台 spike 实测：`rusty_v8` v152.2.0 预编译静态库 + V8 头文件，**plain g++ 13.3 链接成功**，
`V8 15.2.124.1-rusty | 1+1 = 2`，仅依赖 `-lpthread -ldl -lm`，229 MB 磁盘，~1 分钟。

**但不作为主线**，原因：V8 版本与本地 Chromium 不一致（15.2 vs 15.3.34）；需 258 个
`temporal_rs_*` 空桩（Temporal 调用即 abort）；libc++(`std::__Cr`) ABI 需 asm shim；
且**无法复用 gin/base**，与"参考 chromium 实现"冲突。保留作为轻量 fallback 与交叉验证。

---

## 1. 目标与可验收判据

| 维度 | 判据（基线机：12 核 / 10 GB） |
|---|---|
| 冷启动 | 新建 Context ≤ **3 ms**（snapshot 后）；新建 Isolate ≤ 30 ms |
| 内存 | 单 Isolate 空载 RSS ≤ **15 MB**；32 MB heap 档稳态 RSS ≤ 60 MB |
| 并发 | 12 worker 下 300 并发 JS 任务吞吐 ≥ **8×** 单 worker |
| 稳定性 | 死循环 / 栈溢出 / 无限分配 / heap spray **100%** 被终止，宿主存活率 100% |
| 产物 | 8 平台二进制；wheel 除系统库外零外部依赖 |

---

## 2. 范围与硬约束

### 2.1 范围外（宪法级"不做"）
- 不做 Blink / DOM 引擎 / 渲染
- 不重新实现任何 ECMAScript 语义
- 不基于 Node / Electron / CEF / D8 改
- 不支持 32 位以外的额外平台扩展

### 2.2 硬约束

| # | 约束 | 依据 |
|---|---|---|
| R1 | V8 冻结在 **15.3.34 / Chromium `b75a5a95ea`**，只打自有 patch | 与 chrome_client 同 revision，长期稳定 |
| R2 | **V8 在本机 GN 构建，绝不在 GitHub CI 构建** | runner 仅 14 GB SSD |
| R3 | **依赖只有一条：`//v8`（monolith）**，且必须设 `v8_monolithic_for_shared_library = true` | **v0.4 修正**：原设计链 `//base`+`//gin`，违反 V8 纯净性（见 `docs/AUDIT.md`） |
| R4 | 保留 JIT（Sparkplug + Maglev + TurboFan），**不开 jitless** | jitless 会连带关闭三者 |
| R5 | 默认 pointer compression + shared cage + sandbox（三者自动跟随），**不搞多 IsolateGroup** | 已从 `v8/BUILD.gn` 确认 |
| R6 | Isolate 线程绑定 + 任务队列；禁止大锁串行化 | V8 并发模型 |
| R7 | **Python ≥ 3.10 + nanobind** | nanobind 3.1.0 `requires_python >= 3.10`（PyPI 实测） |
| R8 | Host 属性必须是**原型 accessor**，不是实例 own property | 补环境成败关键；gin 天然满足 |
| R9 | **CI 只做装配与发布**，8 平台二进制由本机产出 | 同 chrome_client |
| R10 | ~~C++ 层优先复用 `base/` + `gin/`~~ → **只允许 V8 自带（`v8` + `v8_libbase` + `v8_libplatform`）**；线程/同步用 C++ 标准库 | **v0.4 修正**：`//base`、`//gin` 不属于 V8，禁止链接 |
| **R13** | **V8 源码零修改**（`git -C v8 status --porcelain` 必须为空） | 用户硬性要求 |
| **R14** | Host 对象**只**用 V8 引擎内部原语（undetectable / unforgeable / interceptor），其余留 JS | 见 `docs/HOST.md` |
| **R15** | **参考 ≠ 依赖**：可读 Chromium 源码，禁止链接其目标 | 防滑向"小浏览器" |
| R11 | **禁止绝对路径入库**；Chromium 位置用 `CHROMIUM_SRC` 覆盖 | chrome_client AGENTS.md §4 |
| R12 | 随机数只能来自 Chromium/BoringSSL CSPRNG，禁止固定种子 | chrome_client AGENTS.md §3 |

### 2.3 已定决策

- **D1 ✅ 新增独立的 `is_hv8_build`**。
  M0 进一步把它做成**自包含**的：该标志只被 `//hv8:BUILD.gn` 读取，
  所以在该文件内 `declare_args()` 声明，**完全不需要改 Chromium**。
  这避免了与 chrome_client 争抢 `build/config/cronet/config.gni`。
- **D2 ✅ 独立 C ABI `libhv8.{so,dll,dylib}` + 薄 nanobind 绑定层**（沿用 minicronet 模式）。

### 2.4 M0 实测对规划的修正

| 原假设 | 实测结论 |
|---|---|
| 需要 `v8_monolith` target | ⚠️ **不准确**。Chromium 内构建时 `//v8` 就是静态库；但**必须**同时设 `v8_monolithic = true` + `v8_monolithic_for_shared_library = true`，否则 V8 的 `local-exec` TLS 无法在 `.so` 中重定位（见 LESSONS L2） |
| gin 拿来即用 | ❌ **错误**。检出里的 gin 与本 v8 子模块不兼容，需 patch（见 LESSONS L1） |
| 导出符号靠 version script 即可 | ❌ **错误**。`-fvisibility=hidden` 会先吞掉符号，必须加 `HV8_EXPORT`（见 LESSONS L3） |
| `//base` 可直接用 | ❌ **错误**。必须先初始化 CommandLine → FeatureList → ThreadPool（见 LESSONS L4） |
| `libhv8` 目标体积 | 实测 **57 MB**（含 ICU + libc++ + V8 全部静态内含），out 目录 1.6 GB |

---

## 3. 并发模型

| 方案 | 隔离性 | 内存 | 复用 | 结论 |
|---|---|---|---|---|
| A. Isolate 与线程绑定 | 强 | 低 | 差 | 限制大 |
| B. 每 Isolate 一把锁 | 强 | 低 | 好 | **有死锁风险** |
| C. 线程绑定 + 任务队列 + session 固定归属线程 | 强 | 低 | 好 | ✅ **采用** |

```
Python 线程池 ──submit──► 全局 TaskQueue ──► N × WorkerThread
                                              └── Isolate ── Context(session) ── HostRuntime ── EventLoop
```

- **无状态任务**：Context 用后即焚
- **有状态 session**：Context 常驻，固定在归属 worker，路由层保证同 session 必达同线程
- Python 侧 `gil_scoped_release` 后只投递任务，**绝不直接进 isolate**
- 超时：独立 watchdog 线程调 `TerminateExecution()`（**绝不在被阻塞的 isolate 线程上计时**）
- 兜底：可选 process pool（用户已选：同进程 IsolatePool 为默认，进程池兜底）

---

## 4. 补环境三层模型（本项目宪法）

- **L0** ECMAScript 原生语义 → 全交给 V8，一行不写
- **L1** Host 语义的算法与对象图 → **JS 实现**（`js/bootstrap.js`）
- **L2** Native 叶子能力 → C++，经 `__host.*` 暴露给 L1
- **L3** 隔离兜底 → 子进程池

### 4.1 L2 准入规则
一个能力 F 进 C++，当且仅当满足至少一条：
1. **不可观测性**：JS 无法产生真实熵/时间/OS 身份
2. **不可执行性**：JS 无法发起真实 IO
3. **真实代价**：JS 模拟成本远超 native
4. **生命周期**：必须与 Isolate 绑定的资源（external backing store、终结器）

不满足 → **一律留在 L1（JS）**。

### 4.2 L2 禁止清单
- 禁止实现任何 ECMAScript 语义
- 禁止实现任何能用 JS 表达的 Web API 算法
- 禁止长期持有 JS 强引用（必须 `v8::Global` + 显式 Reset）
- 禁止在 C++ accessor 中阻塞（网络/磁盘必须异步回调）

### 4.3 原型正确性（R8）
```
❌ navigator 实例上 Set("userAgent", ...)  → Object.keys(navigator) 非空，一眼假
✅ 原型上 SetAccessor，getter 调 __host.user_agent()
```
要求：`Object.keys(navigator)` 为 `[]`；描述符 `configurable === true`；`Symbol.toStringTag` 正确；
`Error.stack` 用 V8 原生格式（**这是选 V8 而非 QuickJS 的最大红利**）。

### 4.4 一致性可检测面（内置自检套件）
原型链与描述符、`Object.keys` 顺序、时间源一致性（`performance.now()` 单调 vs `Date.now()` 墙钟 vs `timeOrigin`）、
**timer 嵌套 clamp（嵌套 ≥5 层后最小 4 ms）**、Promise/microtask 时序、`Error` 消息与栈格式、
locale/timezone 交叉一致（`Intl` 与 `Date.getTimezoneOffset()` 必须自洽）。

---

## 5. Host Surface v1

用户已选：**T0 全量 + 最小 DOM 桩**。

| 级 | 内容 | 实现层 |
|---|---|---|
| T0 时间/随机 | `performance.now/timeOrigin/mark`、`crypto.getRandomValues/randomUUID` | `base::TimeTicks` / `base::RandBytes` |
| T0 平台身份 | `navigator.{userAgent,platform,language,languages,hardwareConcurrency,deviceMemory}`、locale、timezone | `base::CPU` / `base::SysInfo` |
| T0 调度 | `setTimeout/clearTimeout/setInterval/clearInterval/queueMicrotask` | L1 + `v8::Platform` |
| T0 事件 | `Event`/`EventTarget`/`addEventListener`/`dispatchEvent`/`AbortSignal` | L1（参考 blink `event_target`） |
| T0 编码/URL | `TextEncoder/Decoder`、`URL/URLSearchParams`、`atob/btoa` | L1 + L2 |
| T0 环境桩 | `globalThis`/`window`/`self`/`global`、`location` | L1 |
| **T1 最小 DOM 桩** | `document.{cookie,referrer,readyState,createElement,documentElement}`、`Element` 骨架 | L1 为主，**不做布局** |
| T2（compat） | `fetch/XHR`（可插拔 transport）、`WebSocket`、`localStorage`、`Intl`、`WebAssembly` | **L1（JS）+ 宿主 transport** |

**build profile**：
- `core`：仅 V8，无 net，最小最快
- `compat`：+ ICU + Wasm

**T2 的实现方式（2026 修订）**

原计划把 T2 的实现层写成 `net/`，即链接 Chromium 的网络栈。这与
AGENTS.md §1.1 直接冲突：**禁止链接 `//net`、`//base`、`//gin` 或任何
Chromium 目标**。AGENTS.md 是后定的硬约束，PLAN 这一行没有跟上，属于规划
残留而非有意取舍。

修订后的做法：

- **接口与状态机留在 L1（JS）**：`fetch`、`XMLHttpRequest`、`WebSocket`
  的对象图、事件、Promise 时序、错误类型，全部是 JS 能表达的算法，
  按 §4.1 的准入规则**一条都不满足进 C++ 的条件**。
- **真实 IO 走可插拔 transport**：L1 通过一个宿主提供的回调发起请求，
  由宿主（Python 侧）决定用什么发。这样 IO 既真实又**不属于 V8 的依赖**，
  纯净性约束不受影响。
- **未注册 transport 时**：接口存在、描述符正确，调用会 reject 一个明确的
  `TypeError`，而不是静默假装成功——静默假装会让检测方更容易识破。

---

## 6. 构建与产物策略

### 6.1 双仓结构（沿用 chrome_client 模式）

```
$CHROMIUM_SRC/hv8/          ← 同步进去的构建目标（由 sync 脚本生成，不直接编辑）
<repo>/              ← git 仓库 komAAmok/hv8（唯一真源）
├── core/source/                    # hv8 C++ 源（扁平化同步到 $CHROMIUM_SRC/hv8/）
├── core/abi/hv8.h                  # 唯一 ABI 来源
├── core/exports/hv8.{def,exports,lds}
├── core/patches/                   # Chromium 补丁
├── core/binaries/ + manifest.json  # 8 平台产物 + SHA256/size/ABI
├── tools/core-paths.sh             # resolve_chromium_src（CHROMIUM_SRC 覆盖）
├── tools/sync-core.sh              # 校验 revision + 应用 patch + 同步源
├── tools/build-core-<platform>.sh  # 8 个：写 args.gn → gn gen → ninja
├── tools/audit-core-<platform>.sh  # 验证无泄漏依赖
├── tools/install-core-binaries.py  # 收产物 + 刷新 manifest
├── bindings/python/                # nanobind
├── js/ bootstrap.js + host/*.js    # L1 层（主战场）
├── tests/  docs/  pyproject.toml
└── CHROMIUM_REVISION               # b75a5a95ea1a1b55bdbfd6d9f42d47be7507fb8b
```

### 6.2 构建流程
1. `tools/sync-core.sh` — 校验 revision、应用 patch、同步源到 `$CHROMIUM_SRC/hv8/`
2. `tools/build-core-<platform>.sh` — 写 `args.gn`、`gn gen --root-target=//hv8`、`ninja`
3. `tools/audit-core-<platform>.sh` — 校验无 Android/Java/JNI 等泄漏依赖
4. `tools/install-core-binaries.py` — 收产物、更新 manifest

### 6.3 CI 形状（2026 修订）

原计划把 core 二进制**提交进** `core/binaries/`。参考项目这样做可行，因为
它的单平台产物只有 8.4 MB；**hv8 的单平台产物是 38–43 MB，六平台合计
234 MB**，而 git 历史不可变，约四次重建就会撞上 GitHub 的 1 GB 仓库上限。

修订后的做法：

- **产物走 GitHub Release asset**，不进 git 历史（单文件上限 2 GB，
  压缩后每平台约 15 MB）。
- `tools/install-core-binaries.py` 收产物并写 manifest
  （SHA-256 / size / ABI / Chromium revision / DT_NEEDED）。
- `tools/publish-core-binaries.py` 打成**确定性归档**并上传。
- `tools/fetch-core-binaries.py` 下载并**校验 SHA-256**。
- CI 只做：下载 core → 编译 nanobind 绑定 → 跑测试 → 打 wheel → 发布。
- tag `v*` 触发发布。

**产物内容**：库 + 验收程序（`hv8_smoke`）。只发库会让 CI 无东西可执行，
这一点在接入 CI 时被实测暴露（LESSONS L49）。

### 6.4 已知链接坑（M0 实测项）
- 静态链入共享库的 TLS 与符号可见性（`V8_TLS_USED_IN_LIBRARY`）
- Linux：`-Wl,--version-script`（照抄 `minicronet.lds`）
- Windows：`.def` 导出表（照抄 `minicronet.def`）
- macOS：符号可见性 + `install_name`
- ICU 数据：`icu_use_data_file=false` + `icu_use_stub_data=false`（照抄 minicronet）

---

## 7. 门禁（提交前必须全绿）

| 门 | 内容 |
|---|---|
| G1 行为 | 每个 Host API 有 JS 侧行为测试（不是"能调用"，是"行为对"） |
| G2 并发 | 12 worker × 10k 任务，无泄漏、无 crash、吞吐达标 |
| G3 内存 | 10k 次 session 创建/销毁，RSS 进入平台期（无单调增长） |
| G4 稳定性 | 死循环 / 深递归 / 无限分配 / heap spray 全部被终止且进程存活 |
| G5 一致性 | 指纹自检套件全绿（§4.4） |
| G6 跨平台 | 8 平台构建全绿，wheel 装完即用（无外部依赖） |

---

## 8. 里程碑

| # | 目标 | 出口 |
|---|---|---|
| **M0** | 在 `src/hv8/` 建 GN target，链 `//v8`+`//base`+`//gin`，跑通 linux-x86_64 | `hv8.eval("1+1")==2`；记录 out 体积与链接坑 |
| **M1** | IsolatePool + 线程模型 + watchdog 超时 + nanobind 绑定 | 本机 `import hv8` 可用 |
| **M2** | 交叉编译扩展到 8 平台（复用 xwin / osxcross） | 8 个平台二进制 + manifest |
| **M3** | HostRuntime T0 全量（gin 绑定 + L1 JS）+ snapshot | 过 G1/G5 |
| **M4** | EventLoop + timer + T1 最小 DOM 桩 | 时序一致性过 |
| **M5** | wheel 装配 + CI 发布 + core/compat 双 profile | PyPI 可装 |

---

## 9. 风险登记

| 风险 | 等级 | 应对 |
|---|---|---|
| ~~gin + base 链入共享库的符号/TLS 问题~~ | ✅ **已解决** | M0 实测并修复：`v8_monolithic_for_shared_library`（TLS）+ `HV8_EXPORT`（可见性）。见 LESSONS L2/L3 |
| ~~`base/` 依赖收敛不足导致体积超预期~~ | ✅ **已测量** | `libhv8.so` = 57 MB；若需更小，compat/core 双 profile 在 M5 处理 |
| **gin 与本 v8 子模块版本错配** | 🟠 中 | 已 patch（LESSONS L1）。换机器/更新检出时**必须重新验证** |
| `TerminateExecution` 无法中断 native 调用 | 🟠 中 | L2 叶子必须短小；重活走子进程 |
| 跨线程进入 isolate 的死锁 | 🟠 中 | 强制方案 C（线程绑定） |
| EventLoop 时序与浏览器不一致 | 🟡 低 | 4 ms clamp 等规范细节 + 一致性套件 |
| V8 15.3 API 变动 | 🟡 低 | 冻结 revision + 自有 patch |
| 磁盘（55 GB 可用） | 🟡 低 | 每个 out ~1.2 GB；复用已有 out，及时清理 |

---

## 10. 附录：设计稿采纳对照

| PDF 节 | 内容 | 处置 |
|---|---|---|
| 一–三 | 架构 / Isolate 并发 / Context 分离 | ✅ 采纳 |
| 四–七 | HostRuntime 命名 / C++与JS分工 / L2 准入 / Host 语义 | ✅ 采纳并形式化为 §4 |
| 八–十 | v8_monolith / GN 配置 / 双 profile | ⚠️ **修正 R3**：Chromium 内构建不需要 `v8_monolith` target |
| 十一 | 不要 jitless | ✅ 采纳（R4） |
| 十二 | Snapshot 是核心优化 | ✅ 采纳（M3） |
| 十三 | C++ Host 用 V8 Template | ✅ 采纳，且改用 **gin**（更贴近 Chromium） |
| 十四 | 内存控制用 ResourceConstraints | ✅ 采纳 |
| 十五 | 低内存与高稳定不能只靠 V8 | ✅ 采纳（进程池兜底） |
| 十六 | 极简 Event Loop | ✅ 采纳（M4） |
| 十七–十九 | nanobind / 不要 Python 控线程 / Python 版本 | ✅ 采纳（R7） |
| 二十–二十二 | 目录 / 跨平台 / 平台矩阵 | ⚠️ **修正**：改为 chrome_client 双仓模式 + 8 平台 |
| 二十三 | 不跟随 main | ✅ 采纳（R1） |
| 二十四 | 最终形态 | ✅ 采纳 |
