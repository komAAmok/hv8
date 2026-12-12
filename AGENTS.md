# AGENTS.md — 在这个仓库里工作的约束

本文件是**强制规则**，不是建议。开始改动前先读本文件与
[docs/LESSONS.md](docs/LESSONS.md)——后者解释了每条规则是被哪个真实缺陷换来的。

---

## 0. 先确认自己在改什么

1. `git status --porcelain` 必须是干净的，或有你明确知道的改动。
2. 读 `docs/PROJECT_STATUS.md`（当前状态与门禁表）与 `docs/PLAN.md`（总体规划与约束）。
   文档与代码冲突时，**以代码和门禁为准**，并把文档改对。

## 1. 架构边界（不得跨越）

```
Python (nanobind) ─> libhv8 (C ABI) ─> hv8 C++ Core ─> v8 (monolith, 纯净)
```

- `core/abi/hv8.h` 是**唯一** ABI 来源。结构体变更必须同时更新：头文件、
  导出表（`core/exports/hv8.{def,exports,lds}`）、以及 `HV8_ABI_VERSION`。
- 绑定层（Python）**只做**类型、参数、错误、生命周期转换。
  禁止在绑定里实现 JS 语义或环境行为。
- **C++ 层只解决 JS 无法模拟的情况**（见 PLAN §4.1 的四条准入规则）。
  能用 JS 表达的 Web API 算法，一律写在 `js/` 层。
- 禁止重新实现 ECMAScript 语义——那是 V8 的职责。


### 1.0 反检测面是 C++ 准入的第五条规则

§4.1 的四条准入规则（熵、真实 IO、与 isolate 绑定的资源、V8 内部原语）是从「能否用 JS 表达」出发的。
但**能被 JS 表达**和**JS 表达后不可检测**是两件事。实测证明：JS 实现的 Web API 有三类
固定破绽，而它们只能由 C++ 消除：

| 破绽 | JS 实现 | C++ 实现 |
|---|---|---|
| `Function.prototype.toString.call(fn)` | 返回源码 | `[native code]` |
| `Object.getOwnPropertyNames(instance)` | 列出 `_xxx` 内部字段 | 空 |
| 宿主钩子 | 挂在 `window` 上可枚举 | Symbol 键，不可枚举 |

因此**反检测面**构成第五条例外：当某个 JS 实现的可检测性高于其实现成本时，允许下沉到 C++。
判断标准是「一行探测能否识破」，不是「能不能用 JS 写」。

已按此规则落地的：
- `Function.prototype.toString` 的 native 掩码（`host.cc` `NativeFunctionToString`）
- 宿主叶子的 Symbol 键载体（`host.cc`，全局对象上**恰好一个** Symbol）
- Event 家族 / Range / Observer / AbortSignal / XHR / WebSocket 的字段用 WeakMap 而非自有属性

注意：**不是所有实现都要 C++ 化**。纯算法（URL 解析、TextEncoder、crypto 的 JS 封装）
只要不泄漏源码和内部字段，留在 JS 层是对的。掩码机制已经覆盖了它们的源码泄漏。
### 1.1 V8 纯净性（硬性）

**只链接 V8 仓库自己的代码。禁止链接 Chromium 的 `//base`、`//gin` 或任何其他 Chromium 目标。**

- 允许：`v8` + `v8_libbase` + `v8_libplatform`（后两者都在 `v8/` 仓库内）。
- 禁止：`//base`、`//gin`、`//net`、`//ui`、`//third_party/blink`。
- V8 源码必须保持**零修改**（`git -C v8 status --porcelain` 必须为空）。
- 参考 Chromium 源码是**允许且鼓励**的；**依赖**它则禁止。
  `参考 ≠ 依赖`——照它的 IDL 语义用 V8 原生 API 重新表达。
- 任何新增依赖都必须先过 `docs/AUDIT.md` 的体积与纯净性门禁。

#### 唯一例外：`//third_party/boringssl`

`crypto.subtle` 的哈希与对称加密**必须与真实浏览器逐字节一致**。
哈希输出是可直接观测的探针（一行 `digest()` 就能比对），
自实现的 AES-GCM（含 GHASH）去赌边缘正确性不划算——那是把可检测性引入自己。

因此 hv8 链接 `//third_party/boringssl`，这是本节规则的**唯一**已知例外，理由与边界：

- **它不引入任何 `//base` 代码**。`third_party/boringssl/BUILD.gn` 的唯一 dep 是
  `//third_party/boringssl/src/third_party/fiat:fiat_license`（许可证头）。
  已核实，非推测。
- **实测成本可忽略**：整轮（149 个 IDL 接口 + SHA-256/HMAC/AES-GCM + 12 个 C 入口）
  使 `libhv8.so` 增长 **148 KB**（37,370,880 → 37,518,856 字节）。
  `--gc-sections` 只拉入实际引用的目标。
- **符号不外泄**：`libhv8.so` 的动态导出仍是 24 个 `hv8_*`，
  `nm -D` 中 BoringSSL 符号为 0。
- **运行时不依赖外部 crypto 库**：`readelf -d` 的 `NEEDED` 只有
  `libpthread/libm/libgcc_s/libc/ld-linux`，没有任何 `libcrypto.so`。
  代码是**静态**进 `libhv8.so` 的。

注意：Chromium 的 `libboringssl.a` 是 **thin archive**（`head -c8` 为 `!<thin>`，
仅 26 KB，存的是对 `obj/third_party/boringssl/*.o` 的相对引用）。
独立的 `g++ -l` 无法消费它，必须经 GN 构建。这不是缺陷，是 thin archive 的形态。

**再引入任何新的 Chromium 目标都必须先更新本节与 `docs/AUDIT.md`。**

### 1.2 Host 对象归属

必须用 C++ 的，**只有 V8 引擎内部原语**（JS 无法表达的那些）：

- `MarkAsUndetectable()` → `document.all`
- `SetAccessorProperty` + `DontDelete` → LegacyUnforgeable（`window.window`、`window.document`、`window.location`）
- `Named/IndexedPropertyHandlerConfiguration` → window 的命名/索引可见性
- global object template → `window === self === globalThis`

**其余全部留在 JS 层。** 详见 `docs/HOST.md`。

### 1.3 面的准入：不留「形状对、行为空」的壳

定位是 **纯净 V8 + 最小 Web API 面 + 真实计算后端**。一个成员留在面上，必须满足其一：

1. **它真的计算。** 结果由输入决定，可以被独立算出来核对。
2. **它是纯状态。** 写入什么就读出什么。
3. **它是纯结构。** 存在性和形状就是它全部的内容。

三条都不满足的**删掉**。禁止的中间态是「能构造、调用即抛」的壳——它的形状声明能力、
它的数字否认能力，比缺少该 API 更容易被识破，而且每个壳都要维护、要测、要进产物。

这条规则推翻了旧 §1.0 的一个推论：旧做法把「一行探测识破 JS 实现」的成员下沉到 C++，
但下沉之后仍然只是壳的，现在一律删除而不是换个语言实现。反检测面本身仍然成立
（native 掩码、Symbol 载体、WeakMap 字段），只是它保护的是**留下来的**成员。

删除清单和理由见 `docs/FINGERPRINT.md` §4。新增任何成员前先回答它满足哪一条。

### 1.4 计算后端是唯一允许「算」的地方

| 后端 | 文件 | 为什么在 C++ |
|---|---|---|
| BoringSSL | `core/source/webcrypto.cc` | 输出可直接观测，必须逐字节与浏览器一致 |
| zlib | `core/source/zlib_stream.cc` | 同上，压缩字节可直接比对 |
| 光栅化 | `core/source/raster.cc` | 像素是计算，JS 模拟成本远超 native |
| 时钟/熵/OS 身份 | `core/source/host.cc` | JS 无法产生真实熵与时钟 |

新增后端必须先证明它属于上表之一，并在 `docs/AUDIT.md` 记录体积与纯净性影响。

### 1.5 同一事实只有一条计算路径

`isPointInPath` 与 `getImageData`、`hash()` 与 `crypto.subtle.digest()`、`getLineDash()`
与 `setLineDash()` 必须由同一份代码回答。两条路径各算一次就会有分歧，而分歧正是检测方
要找的东西。`tests/test_canvas_raster.py` 把这条规则固化成断言。
## 2. 并发规则

- 一个 Isolate 在任一时刻**只能被一个线程进入**。
- Session 与线程**绑定**；Python 侧释放 GIL 后只投递任务，**绝不直接进 isolate**。
- 超时用独立 watchdog 线程调 `TerminateExecution()`，
  **绝不在被阻塞的 isolate 线程上计时**。

## 3. 绝对路径

- 禁止把开发者本机绝对路径写进任何提交的文件。
- Chromium 检出位置通过 `CHROMIUM_SRC` 覆盖，默认值由 `tools/core-paths.sh` 解析
  （`source` 它，不要执行）。
- 工具链位置用 `CHROMIUM_TOOLCHAIN` / `OSXCROSS_TARGET` / `XWIN_ROOT`。

## 4. 构建

- V8 **只在本机 GN 构建**，绝不在 GitHub CI 构建（runner 仅 14 GB SSD）。
- 链接配置**必须**包含：
  ```gn
  v8_monolithic = true
  v8_monolithic_for_shared_library = true   # 否则 TLS 无法在 .so 中重定位（L2）
  v8_use_external_startup_data = false
  ```
- 新增导出函数**必须**同时加 `HV8_EXPORT` 宏，否则会被 `-fvisibility=hidden` 吞掉（L3）。
- 构建分块执行（单次工具调用上限约 600s）；ninja 增量，重复调用即可（L5）。

## 5. 门禁（提交前必须全绿）

| 门 | 内容 |
|---|---|
| G1 | 每个 Host API 有 JS 侧**行为**测试（不是"能调用"，是"行为对"） |
| G2 | 并发：12 worker × 10k 任务，无泄漏、无 crash、吞吐达标 |
| G3 | 内存：10k 次 session 创建/销毁，RSS 进入平台期 |
| G4 | 稳定性：死循环/深递归/无限分配/heap spray 全部被终止且进程存活 |
| G5 | 一致性：指纹自检套件全绿 |
| G6 | 跨平台：8 平台构建全绿，wheel 装完即用 |

## 6. 注释与文档

- 注释解释 **why**，不解释 what。
- 每条"反直觉的"约束都应指向 `docs/LESSONS.md` 里的具体缺陷。
