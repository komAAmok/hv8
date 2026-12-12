# HOST — C++ Host 对象设计

> 约束：**只实现 JS 无法模拟的部分**；不做小浏览器；一切能用 JS 表达的都放 JS 层。
> 参考实现：`third_party/blink/renderer/core/`

---

## 1. 核心判据：什么必须用 C++

一个特性进 C++，当且仅当它需要 **V8 引擎内部原语**，而这些原语**无法从 JS 表达**：

| V8 原语 | 用途 | JS 能否模拟 |
|---|---|---|
| `ObjectTemplate::MarkAsUndetectable()` | `document.all` | ❌ **完全不能** |
| `SetAccessorProperty` + `DONT_DELETE` | LegacyUnforgeable 属性 | ❌ 不能（JS 无法阻止 configurable） |
| `NamedPropertyHandlerConfiguration` | window 的命名属性可见性 | ❌ 不能 |
| `IndexedPropertyHandlerConfiguration` | `window[i]`、`window.length` | ❌ 不能 |
| `SetLazyDataProperty` | 惰性原型属性 | ⚠️ 勉强能，但描述符会露馅 |
| global object template | `window === self === globalThis` | ❌ 不能（JS 改不了 global 自身） |

**其余全部留在 JS 层。**

---

## 2. 反检测重点（用户点名）

### 2.1 `document.all` —— 必须 undetectable

HTML 规范要求 `document.all` 满足**互相矛盾**的一组行为：

```js
document.all == null          // true
document.all === null         // false   ← 矛盾
typeof document.all           // "undefined"
Boolean(document.all)         // false
if (document.all) {}          // 不进入
document.all.length           // 数字
document.all[0]               // 元素
```

**这在 JS 层不可能实现**——`typeof` 和 `==` 的结果互相冲突，
必须由引擎在**内部类型标记**层面支持。

V8 提供的确切原语（已核实 `v8/include/v8-template.h:1150`）：
```cpp
void MarkAsUndetectable();
```
文档原文：
> Mark object instances of the template as undetectable.
> In many ways, undetectable objects behave as though they are not there.
> They behave like 'undefined' in conditionals and when printed.
> However, properties can be accessed and called as on normal objects.

**这正是 `document.all` 的语义。** Blink 的 `html_all_collection.idl` 用的就是同一机制。

配套还需：
- `v8::Object::IsUndetectable()`（`v8-object.h:870`）用于自检
- 命名/索引 interceptor 提供 `length`、`[i]`、`namedItem()`

### 2.2 window 的完整性

```js
window.window === window          // true
window.self === window            // true
window.top === window             // true
window.parent === window          // true
window.globalThis === window      // true
window.frames === window          // true
```

**JS 无法模拟**：这些是 **global object 对自身的引用**。
在 JS 里写 `globalThis.self = globalThis` 会产生一个**普通属性**，
而真实浏览器的这些属性有特定的描述符形状。

C++ 手段：在 **global object template** 上用 `SetAccessorProperty` 定义，
并加 `v8::DontDelete`（对应 IDL 的 `LegacyUnforgeable`）。

**依据**（已核实 `third_party/blink/renderer/core/frame/window.idl`）：
```idl
[LegacyUnforgeable, CrossOrigin, CachedAccessor=kWindowProxy] readonly attribute Window window;
[LegacyUnforgeable, CachedAccessor=kWindowDocument]         readonly attribute Document document;
[PutForwards=href, LegacyUnforgeable, ...]                  readonly attribute Location location;
[LegacyUnforgeable, CrossOrigin, Measure]                   readonly attribute Window? top;
```

`LegacyUnforgeable` 的语义 = **own + non-configurable**（且不可被 `Object.defineProperty` 替换）。
这是检测点：`Object.getOwnPropertyDescriptor(window,'window').configurable === false`。

### 2.3 `document.body` / `documentElement` 的完整性

`document.body` 必须是 **accessor 且可返回 null**（文档无 body 时），
`document.documentElement` 恒为非 null 的 `<html>`。
两者都是 `LegacyUnforgeable` 风格的原型 accessor，不是实例 own property。

**检测点**：`Object.keys(document).length === 0`（全部在原型上）。

### 2.4 window 的命名属性可见性

真实浏览器：`window.foo` 对未定义的名字返回 `undefined`，
但 **`'foo' in window`** 对具名元素/iframe 返回 true；
`window.length` 是 iframe 数量。
这需要 `NamedPropertyHandlerConfiguration`（`v8-template.h:1119 SetHandler`）。

---

## 3. 用户点名对象的分层归属

| 对象 | C++（V8 原语） | JS（算法） |
|---|---|---|
| **window** | global template、自引用完整性、LegacyUnforgeable、named/indexed interceptor | `addEventListener` 分派、`on*` 处理 |
| **document** | `document.all`（undetectable）、`body`/`documentElement` accessor | `createElement`、`cookie` 解析、`readyState` 状态机 |
| **navigator** | 原型 accessor 骨架、真实系统值（CPU/内存/locale） | `userAgent` 组装、`languages` 逻辑 |
| **location** | LegacyUnforgeable accessor（`window.location` 不可覆盖） | `href` 解析、`assign/replace/reload` 语义 |
| **history** | 原型 accessor 骨架 | `pushState/replaceState/back/forward/go` 栈 |
| **screen** | 原型 accessor 骨架 | — （值直接来自 C++ 系统信息） |
| **localStorage / sessionStorage** | 原型 accessor 骨架 | `Storage` 算法（getItem/setItem/长度/枚举顺序） |
| **console** | 原型 accessor 骨架 | 格式化、分组、计时 |

**注意**：`Storage` 的完整算法（含 `Object.keys(localStorage)` 顺序）是 JS 可表达的 → **留在 JS**。
C++ 只提供"这个对象是 window 的 unforgeable 属性"这一结构事实。

---

## 4. 禁止清单（防止滑向"小浏览器"）

- ❌ 禁止实现 CSS / 布局 / 渲染
- ❌ 禁止实现 HTML 解析器（`createElement` 只造空壳）
- ❌ 禁止实现网络栈
- ❌ 禁止实现事件循环之外的调度器
- ❌ 禁止在 C++ 里写能用 JS 表达的算法
- ❌ 禁止长期持有 JS 强引用（必须 `v8::Global` + 显式 Reset）

---

## 5. 用户点名的检测项：实测结论

| 检测项 | 结论 | 依据 |
|---|---|---|
| **Math 精度差异** | ✅ **V8 已解决，无需 C++** | V8 自带 fdlibm（`src/base/ieee754.cc`），`Math.cos/pow/log/exp` 等**不调用系统 libm**。实测 `Math.cos(13*Math.E).toPrecision(17)` = `-0.71081185010643322`，`Math.pow(Math.PI,-100)` = `1.9275814160560206e-50` |
| **原生函数 toString** | ✅ **V8 已解决，无需 C++** | 用 `FunctionTemplate` 生成的函数自动渲染为 `function log() { [native code] }`。实测 `console.log.toString()` 完全正确 |
| **描述符一致性** | ✅ **已实现** | LegacyUnforgeable 6 个（window/self/top/parent/document/location）`configurable:false`；接口成员在原型上，`Object.keys(navigator)` 为空 |
| **crypto** | ✅ **已实现** | 真实 CSPRNG（`getrandom`/`BCryptGenRandom`/`arc4random_buf`），实测两次取值不同、UUID 符合 v4 正则 |
| **performance** | ✅ **已实现** | `steady_clock` 保证单调，`timeOrigin` 与墙钟一致 |
| **console** | ✅ **已实现** | V8 bootstrapper 的内建 console；23 个方法与 Chrome 一致。**无输出 sink**（C++ 侧 ConsoleWrite 未生效，实测 stderr 0 字节），纯 JS 侧不可观测 |
| **document.all** | ✅ **已实现** | `MarkAsUndetectable` + call handler，7 项语义全部符合规范 |
| **Worker** | ✅ **已实现** | 独立 isolate，`postMessage` 走结构化克隆 |
| **Canvas 2D** | ✅ **已实现** | 自写扫描线光栅器，真像素、真 PNG（见 FINGERPRINT.md §3.1）|
| **indexedDB** | ⬜ **M3 规划** | 异步 API，JS 层可实现大部分 |
| **Notification** | ⬜ **M3 规划** | `permission` 状态机 + 权限请求 |

### 5.1 Worker / SharedWorker（M2）

设计：**一个 Worker = 一个独立 isolate**，通过既有的 `CreateHostContext()` 安装
**同一套** Host 环境。这天然保证主线程与 Worker 的 `navigator` 等取值一致
（同一个 C++ native leaf 实现），不会出现交叉验证失败。

- `new Worker(url)`：M2 先从内存中的脚本创建；网络加载留给 M5
- `postMessage`：结构化克隆走 V8 的 `ValueSerializer`/值拷贝
- `SharedWorker`：同一 isolate 被多个「连接」引用
- **不做**：真实线程模型（那是 V8 的 isolate，不是我们的职责）

### 5.2 反检测设计原则（重要）

**不要伪造，要复用真实来源。** 例：

- ❌ 在 JS 里写死 `navigator.hardwareConcurrency = 8`
- ✅ C++ 读真实 `hardware_concurrency()`

因为交叉验证会暴露伪造：`navigator.hardwareConcurrency` 若与
`navigator.deviceMemory`、实际并发性能、`Date`/时区不自洽，就会被判定为环境异常。
**同一份 C++ native leaf 同时服务主线程与 Worker**，一致性自动成立。

---

## 6. 参考实现对照表

| 本设计 | Chromium 参考 |
|---|---|
| `document.all` undetectable | `third_party/blink/renderer/core/html/html_all_collection.{h,cc,idl}` |
| window LegacyUnforgeable | `third_party/blink/renderer/core/frame/window.idl` |
| location unforgeable | `third_party/blink/renderer/core/frame/location.idl` |
| navigator 属性 | `third_party/blink/renderer/core/frame/navigator.idl` |
| V8 绑定方式 | `third_party/blink/renderer/platform/bindings/`（**参考思路，不复制代码**） |
| Platform 实现 | `v8/src/libplatform/default-platform.cc`（V8 自带，直接用） |

> ⚠️ **参考 ≠ 依赖**。Blink 是浏览器引擎，依赖它等于复刻浏览器。
> 我们只参考它的 **IDL 语义与属性形状**，用 V8 原生 API 重新表达。
