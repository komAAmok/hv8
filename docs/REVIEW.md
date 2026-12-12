# REVIEW — Host 层代码评审（第一轮）

> 评审方式：**不靠阅读推断，靠实测**。所有结论都有可复现的证据。
> 基准：**真实 Chrome**（本机 `/usr/bin/google-chrome` headless）的 ground truth。

---

## 0. 评审结论摘要

| 严重度 | 数量 | 状态 |
|---|---|---|
| 🔴 严重（崩溃 / 契约违反） | **2** | 待修 |
| 🟠 高（可被检测的保真度缺陷） | **5** | **已修** |
| 🟡 中（正确性隐患） | **3** | 待修 |

**已修 5 项保真度缺陷，全部用 Chrome ground truth 验证。**
**2 项严重缺陷已定位并用崩溃复现证明，待修。**

---

## 1. 方法论：用真实 Chrome 取 ground truth

之前的测试全部是**我自己写的期望值**——那只能证明"代码符合我的假设"，
**不能证明"符合浏览器"**。这是评审方法的根本缺陷。

本机装了真实 Chrome，于是改为：

```bash
google-chrome --headless --no-sandbox --dump-dom file:///tmp/ground.html
```

把 `Object.getOwnPropertyDescriptor` 的结果写进 DOM 再读出来。

**这个改动立刻暴露了 3 个我原本"以为对了"的错误。**

---

## 2. 🟠 已修的 5 个保真度缺陷

### 2.1 `LegacyUnforgeable` 用了错误的标志（我的理解错了）

| | `window.document` 描述符 |
|---|---|
| **Chrome 实测** | `{enumerable:true, configurable:false}` |
| 我的实现（错误） | `{enumerable:false, configurable:false}` |

我原来写的是 `v8::DontEnum | v8::DontDelete`，**多了 `DontEnum`**。

**依据**：Blink 的 IDL 生成器 `bind_gen/interface.py:4496`：
```python
if "LegacyUnforgeable" in property_.extended_attributes:
    if not isinstance(property_, web_idl.Attribute):
        values.append("v8::ReadOnly")
    values.append("v8::DontDelete")     # ← 只有 DontDelete，没有 DontEnum
```

**修复**：`DontEnum | DontDelete` → `DontDelete`。

### 2.2 document 的成员放在了实例上（应在原型）

| | `Object.keys(document)` |
|---|---|
| **Chrome 实测** | `["location"]` |
| 我的实现（错误） | `["readyState","referrer","cookie","title","body","documentElement","createElement","all"]` |

8 个自有可枚举属性——**一眼假**。

**修复**：改为 `HTMLDocument.prototype` 上的 accessor（复用已有的
`MakePrototyped` 辅助函数）。

### 2.3 `document.all` 是自有属性（应在原型）

Chrome：`Object.getOwnPropertyDescriptor(document,'all')` → `undefined`（在原型上），
且 `getPrototypeOf(document.all).constructor.name` → `"HTMLAllCollection"`。

**修复**：改成原型上的 accessor，返回缓存的 undetectable 对象。

### 2.4 `tagName` 没有大写

| | `createElement("div").tagName` |
|---|---|
| **Chrome 实测** | `"DIV"` |
| 我的实现（错误） | `"div"` |

**修复**：大写化，并保留原传入值供 `localName` 使用。

### 2.5 `Storage` 键序不是插入序

| | `key(0),key(1),key(2)` |
|---|---|
| **Chrome 实测** | `a,b,c`（插入序） |
| 我的实现（错误） | `b,c,a`（`unordered_map` 桶序） |

Web Storage 规范要求 `key(n)` 与枚举按**插入顺序**。

**修复**：`unordered_map` → 自定义 `Items`（`vector` 记序 + `map` 存值）。

### 2.6 附带：`__hv8Timezone` 内部属性泄漏

`Object.getOwnPropertyNames(Navigator.prototype)` 会列出 `__hv8Timezone`——**暴露实现**。

**修复**：直接删除该 leaf（V8 的 `Date` 本来就自己算本地时区，这个 leaf 是多余的）。

---

## 3. 🔴 严重缺陷（已复现，待修）

### 3.1 `hv8_runtime_destroy()` 后会话悬垂指针 → **use-after-free 崩溃**

**ABI 原文承诺**（`core/abi/hv8.h:80`）：
> `// Invalidates every session created from this runtime, then releases it.`

**实际实现**：
```cpp
void hv8_runtime_destroy(hv8_runtime* runtime) {
  delete runtime->allocator;   // 会话仍持有这个指针
  delete runtime;
}
```
而 `hv8_session` 里存着 `v8::ArrayBuffer::Allocator* isolate_allocator`（借自 runtime）。

**实测复现**：
```
session created
runtime destroyed (session still alive)
timeout: 被监视的命令已核心转储      ← SIGSEGV
```

**危害**：任何"先销毁 runtime 再清理 session"的正常用法都会崩。
在 Python 侧尤其容易发生（GC 顺序不可控）。

**修复方向**（二选一，需定）：
- **A. 让 runtime 拥有会话**：runtime 记录其所有 session，destroy 时先销毁它们。
  符合 ABI 现有措辞。
- **B. 改 ABI 措辞 + 让 session 自己持有 allocator**：runtime 不再拥有 allocator，
  每个 session 自己 `NewDefaultAllocator()`。改契约但更简单。

**倾向 B**：allocator 本来就是 per-isolate 的东西，挂在 runtime 上没有理由；
且能消除"runtime 必须比 session 活得久"的隐式约束。

### 3.2 `timeout_ms` 完全没有实现（ABI 承诺了 watchdog）

**ABI 原文承诺**（`core/abi/hv8.h:59`）：
> `// Wall-clock budget for a single eval in ms. 0 disables the watchdog.`

**实测**：
```
grep -c TerminateExecution hv8.cc host.cc   →  0
grep -c watchdog hv8.cc                     →  0
timeout_ms 只在 208 行声明、332 行赋值，从未被使用
```

**危害**：`while(true){}` 会**永久挂住**——直接违反"高稳定性"的核心目标，
也违反 PLAN §3 与 AGENTS.md §2 明确写的规则。

**修复方向**：独立 watchdog 线程 + `TerminateExecution()`。
**关键细节（AGENTS.md 已写明）**：watchdog **绝不能**在 isolate 自己的线程上计时，
否则死循环会把它一起阻塞。

---

## 4. 🟡 中等隐患（待修）

### 4.1 `std::thread` lambda 按引用捕获局部变量

```cpp
bool ok = false;
bool created = false;
session->thread = std::thread([&] { ... });   // ← 按引用捕获 ok/created/error
```

线程可能**在 `hv8_session_create` 返回之后**才读写这些栈变量。
当前靠"等待 `created` 信号"避免，属于**隐式时序依赖**，脆弱。

**修复**：把 `ok`/`error` 放进 `hv8_session`，lambda 捕获 `session` 指针。

### 4.2 `ConsoleWrite` 可能交错输出

`std::fprintf(stderr, ...)` 从多线程调用可能交错。**修复**：加互斥或单次 `write()`。

### 4.3 `hv8_session_eval` 未检查会话是否已被 destroy

已释放的 `hv8_session*` 传入即 UAF。**修复**：ABI 文档写明"销毁后句柄不可用"，
或引入句柄代际校验（M1 统一处理）。

---

## 5. 评审方法论的教训

1. **自己写的期望值不是证据。** 76 项测试全绿，但其中 3 项断言的是**我错误的假设**。
   引入真实 Chrome 做 ground truth 后才发现。
2. **"调用成功"不等于"行为正确"。** `getRandomValues` 曾返回全零却"没报错"。
3. **ABI 注释是契约，必须与实现一致。** 本次 2 个严重缺陷都是
   **注释承诺了、实现没做**（destroy 语义、watchdog）。
   → 应加入门禁：**ABI 里每条承诺都要有对应测试**。

---

## 5.1 第二轮评审：对照真实 Chrome 的差分审计（2026-10）

第一轮的结论全部针对 Host 层的**结构**（描述符、原型位置、undocumented 属性）。
第二轮换了一个更严的尺子：拿同一个探针脚本，分别在真实 Chrome 与本实现里跑，
逐项比较输出。方法是 `--headless --dump-dom`，把探针结果写进 DOM 再读出来。

**这一轮找到 20+ 个第一轮看不见的缺陷**，因为它们在"接口存在、调用不报错"的前提下
依然可被一行探测识破：

| 类别 | 实测差距 | 根因 |
|---|---|---|
| 实例自有属性 | Chrome `[]`；本实现 1–17 个 `_xxx` | 状态写成 own property，JS 用 WeakMap 重写 |
| 原型成员可枚举性 | Chrome 917/917 全可枚举；本实现 117 个原型有不可枚举成员 | 四个 helper 各自默认 `enumerable: false` |
| 常量位置 | Chrome 在原型+构造器；本实现全在实例 | `kValue` 写在 InstanceTemplate |
| 常量类型 | Chrome `typeof === "number"`；本实现 `"string"` | 表里以字符串存值 |
| 构造器继承 | `Object.getPrototypeOf(Element) === Node` 为 false | `FunctionTemplate::Inherit()` 只链原型不链构造器 |
| window 原型 | `getPrototypeOf(window) === Window.prototype` 为 false | global template 的匿名原型 |
| 单例原型同一性 | `getPrototypeOf(navigator) === Navigator.prototype` 为 false | 同上，且 `instanceof` 已被 Symbol.hasInstance 掩盖 |
| Storage 命名属性 | `localStorage.a` 不落库、`'a' in localStorage` 为 false | 只有方法，没有 interceptor |
| document 节点类型 | `document.nodeType` 为 undefined | 活跃文档原型上既无该成员，`Node.prototype` 的又做 brand check |
| 文档树与 createElement 不一致 | body 报 HTMLElement，createElement 报 HTMLBodyElement | 树在接口安装前构建 |
| 视口可写性 | Chrome 有 setter 且写入生效；本实现 getter-only | 常量式安装 |
| `AbortSignal.timeout` | 调用即 ReferenceError | `__hv8EvGet(s,x) = v` 是调用表达式赋值 |
| `navigator.__hv8_geolocation` | Navigator.prototype 上的真实成员 | hook 直接用字符串键 |
| 源码泄漏 | 28 个成员 `toString()` 返回自身源码 | mask 批次在定义它们的片段之前执行 |
| host bag 冻结时机 | 后续片段的 defineProperty 被静默拒绝 | 冻结在 fetch 片段里 |
| BOM 缺失全局 | `RTCPeerConnection` 等 6 个 `typeof` 不符 | 未安装 |

### 这一轮的教训

```
第一轮问的是「描述符对不对」
第二轮问的是「同一个事实，从两条途径读出的是不是同一个答案」
```

第二类问题更致命：检测方拿不到"你是假的"的直接证据，它找的是**自相矛盾**。
`document.body.constructor.name` 与 `document.createElement('body').constructor.name`
不一致，比两者都错更可疑。

**修复后的门禁**：`tests/test_fidelity.py` 把上述每一项都钉成断言，其中一条遍历
全部 526 个接口原型验证可枚举性规则，一条遍历所有全局构造器验证没有成员渲染源码。

### 一个被推翻的修复方案（记录在案）

给单例做原型重挂（`Object.setPrototypeOf(navigator, Navigator.prototype)`）在结构上
是对的，但**实测让 `navigator.userAgent` 抛 `Illegal invocation`**：C++ accessor 读接收者的
internal field 做 brand check，而 registry 的原型不能携带该字段。

改用反向赋值——把活跃原型赋给构造器的 `.prototype`——同一性成立且所有 getter 原地不动。
**这是"看起来等价的两种实现，只有一种能工作"的实例**，如果只按结构推理就会选错。

---

## 5.2 第三轮评审：C++ 层与性能（2026-10）

前两轮问的是"页面看到什么"。这一轮问的是"服务端付了什么"：每次 eval、每次读常量、
每个 session 的真实成本，以及扩展点是否配得上它的风险。

### 性能：三处实测修正

| 操作 | 修复前 | 修复后 |
|---|---|---|
| `eval("1")` | 400 µs | **150 µs** |
| `navigator.userAgent` ×200k | 48.3 ms | **19.4 ms** |
| 120 次 session 创建/销毁 | 每次 +104 KB，无平台期 | **首 20 次后 +0** |

**watchdog 线程是每次调用一个。** `Start()` 里 `std::thread`、`Stop()` 里 join —— 即每次
eval 一次 pthread_create + pthread_join。与 `timeout_ms = 0` 对比实测：400 µs 对 126 µs，
**那 275 µs 差值就是线程本身**。改成随 session 存活的单线程 + 代数计数器。

**这个重构引入了两个竞态，都是真的。** `fired_` 清在 `Stop()` 而不是 `Arm()`，导致一次
超时之后**每次 eval 都报 TimeoutError 且不执行** —— session 被永久毒化，实测复现。
`TerminateExecution` 在解锁之后发出，被抢占的 worker 会把它打进**下一次** eval；改为持锁
发出，代价为零（脚本执行期间 `Arm()`/`Stop()` 都不会跑）。

**堆耗尽被谎报成超时，并且泄漏了 termination。** `NearHeapLimitCallback` 现在把原因记在
session 上（isolate data slot 2 —— slot 0 是接口 registry，把 session 指针写进去会让
bootstrap 死于 `CanvasRenderingContext2D is not defined` 紧跟 SIGTRAP）。eval 路径报
`HV8_OUT_OF_MEMORY`，且**每条退出路径都必须 cancel**。

**常量字符串每次读都重建。** 改为按枚举索引的 per-context `Global` 数组。先试过用
internalized string 做 key 的对象，实测**比原来更慢**（37 ms 对 30 ms），因为 `Str()` 每次
都要哈希。

### 试了、量了、撤了：bootstrap code cache

`new_session()` 74 ms，其中 630 KB 的 `js/bootstrap.js` 每个 context 都要重新解析编译。
`ScriptCompiler::CachedData` 正是为此设计的 API，完整实现了，两种形态都不行：

- `kConsumeCodeCache` 配 **null** `CachedData` 不是"照常编译"：V8 在
  `CompileUnboundInternal` 里解引用缺失的 blob，第一个 `new_session()` 直接 SIGSEGV ——
  而第一个 context 恰恰就是没有 cache 的那个。
- 消费**确实**产出的 blob，第一个 context 正常，**第二个 session 析构时 SIGTRAP**：
  `BoundedPageAllocator::FreePages` ← `CodeSpace::~CodeSpace`。blob 描述的是产出它的
  isolate 拥有的代码页，在第二个 isolate 里回放等于释放从未分配的页。

per-isolate 缓存正确但无意义（一个 isolate 一个 context 就是常态）。已撤回，
**测量结论写在调用点**，下一次尝试不用重走。

### 扩展点：让顶层 JS 有发挥空间

`js/bootstrap.js` 存在的意义是回答检测探针；**针对具体站点的行为不该写进这里**。
`__hv8hook` / `__hv8patch` / `__hv8install`（挂在 host bag 的 `ext` 对象上）就是这个位置。

使它安全而非危险的那条契约：**通过这些 helper 装的替换函数，保留原函数的 `name`、
`length` 和 `toString` 输出**。手写 wrapper 三样全丢，而 `Function.prototype.toString`
返回源码是当前最常用的检测手段。

建的过程中自己踩了三个坑：

1. helper 给替换函数定义 own `toString` —— **在本宿主上完全无效**：
   `Function.prototype.toString` 是原生的，查的是注册集合。实测打完补丁的 getter
   仍然原样渲染自己的源码。改为走 `maskAdd`。
2. `patch` 只看目标自身描述符。接口成员都在原型上，于是 patch
   `navigator.userAgent` 落到 data-property 分支，**把 getter 变成实例上的 own 函数** ——
   `userAgent` 返回的是 wrapper 本身，且 `getOwnPropertyNames(navigator)` 不再为空。
   改为沿链查找、就地安装。
3. 三个 `__hv8*` 字符串全局是初版形态，既有的内部属性泄漏测试立刻抓到，抓得对。
   改为挂进 host bag 的 `ext` 对象 —— 该对象由 host 预建，因为 bag 本身是 frozen 的，
   冻结后的 `defineProperty` 会被静默拒绝（这就是该功能一度"不报错但不可达"的原因）。

### 本轮自己引入又移除的回归

把活跃 `document` 重挂到 `Document.prototype` 上，原型链对了，**46 个成员里 21 个坏掉**：
IDL 表的 C++ accessor 通过 internal field 对接收者做 brand check，而活跃 document 没有该字段。
`characterSet`、`compatMode`、`forms`、`images`、`links`、`activeElement`、`contentType`、
`domain` 等 13 个，加上每个 brand-checked 的 `Node` 方法，全部抛 `Illegal invocation`。
**抛异常的成员比缺失的成员更响**。

改为用影子原型建链、成员从状态回答：既得到
`HTMLDocument > Document > Node > EventTarget > Object`，accessor 也全部可用。验证方式是
遍历每个活跃宿主对象上的每个 accessor，要求零异常 —— 现为 347/347。

---

## 5.3 第四轮：Python 绑定对齐 PyMiniRacer（2026-10）

前三轮问的是"页面看到什么"和"服务端付了什么"。这一轮问的是"**嵌入方能不能用**"。

### 问题的本质

原来的绑定只有一条路：跑一段脚本，读它结果的 JSON。这覆盖不了嵌入方真正需要的事：

```
函数无法用 JSON 表达
对象身份（o.self === o）根本无法表达
每次访问都重新 eval 一个字符串表达式 = 重复执行副作用
```

PyMiniRacer 的答案是**值句柄**：`mr_*` 返回 `RawValueHandle`，宿主语言对 JS 对象做活代理。
这是它与"只有 JSON 的绑定"最大的结构差异，也是这一轮补齐的东西。

### ABI v6：值句柄

| 能力 | 入口 |
|---|---|
| 求值得到句柄 | `hv8_session_eval_value` |
| 标量读取 | `hv8_value_as_bool/int/double/string/date_ms/bytes/error` |
| 对象 | `get / set / delete / own_property_names / identity_hash` |
| 数组 | `length / array_push / array_splice` |
| 调用与等待 | `value_call / value_await` |
| 宿主值入 | `new_undefined/null/bool/int/double/string/date/bytes / from_json` |
| 回调 | `set_host_callback / value_new_callback` |
| 内存 | `heap_stats / low_memory_notification / set_hard|soft_memory_limit / heap_snapshot` |

### 三条生命周期规则，都是强制的

1. **句柄属于一个 session。** 拿到另一个 session 用是 `HV8_INVALID_ARGUMENT`，不是解引用。
   陈旧句柄是 `v8::Global` 的 use-after-free —— V8 内部崩溃，没有可用栈。
2. **每个句柄恰好释放一次。** session 跟踪自己发出去的，teardown 时释放调用方漏掉的，
   而不是留一个指向死 isolate 的指针。
3. **session 关闭后 `hv8_value_free` 仍安全。** isolate 检查在投递之前 ——
   往一个线程已停的队列投任务是挂死或崩溃。

### 线程：那个陷阱

所有入口都过 `RunOnThreadSync`。但**宿主回调也跑在那个线程上**，如果它在里面调
`hv8_value_get`，就会投一个任务并等待"正在等它返回"的那个线程 —— 瞬间死锁，无报错无栈。
`CallOnSession` 先查 `OnSessionThread` 再决定内联还是投递。PyMiniRacer 出于同样原因
画了同一条线（`are_we_running_on_the_mini_racer_event_loop`）。

### 这一轮暴露的一个 watchdog bug

watchdog 是**每 session 一个线程、但每次调用一个预算**，而只有 `hv8_session_eval` 会武装它。
所有走 `eval_value` 的脚本 —— 也就是整条活代理路径 —— **完全无界**：
实测 `MiniRacer.eval("while(true){}")` 配 200 ms 预算，永不返回。

`eval_value` 现在用 `ArmWatchdog`/`DisarmWatchdog` 包住自己，并在脚本自己跑完时也检查
`WatchdogFired` —— 预算超了就是超了，返回一个值会把这件事藏起来。

### Python 层：按 PyMiniRacer 的形状

```python
mr = hv8.MiniRacer(heap_limit_mb=128, timeout_ms=5000)
obj = mr.eval("({a:1, f:function(x){return x*2}})")
obj["a"] = 2          # 写进页面持有的那个对象
obj["f"](21)          # 42，闭包还在
```

- `JSUndefined` 与 `None` **不同**。把两者混为一谈是 JS 桥最常见的错误来源，
  而页面里 `x === undefined` 的分支不能拿到一个 Python 当成 null 的值。
- 容器返回**活代理**，不是副本 —— 身份和变更都保住了。要快照的用 `execute()`。
- `JSArray` 是可变序列，`JSFunction` 可调用且支持 `this=`，`JSPromise.get()` 阻塞到 settle。

### 与 PyMiniRacer 的刻意差异

**没有 asyncio 事件循环线程。** hv8 每个 session 自带线程和 isolate，从 Python 调用本来就能
安全阻塞，所以超时由 session watchdog 承担，而不是 `asyncio.wait_for`。
因此 `eval_cancelable` 和 `wrap_py_function` 不在 —— 前者没有可委托的取消机制，
后者需要回调面（ABI 已有，Python 层尚未暴露）。

### 一个值得命名的陈旧陷阱

`build/python/hv8/__init__.py` 陈旧了三个月，而旁边的扩展是新的 —— 没有任何东西同步包的
Python 文件。**陈旧的 `__init__` 比缺失的更糟**：它 import 成功，然后缺掉新扩展导出的名字，
读起来像"绑定坏了"而不是"树过期了"。构建脚本现在会同步它们。

---

## 5.4 第五轮：并发、吞吐与内存审计（2026-10）

前四轮问"页面看到什么""服务端付了什么""嵌入方能不能用"。这一轮问"**能不能扛并发**"。

### 先量清楚，再决定

| 测量 | 值 |
|---|---|
| session 创建 | 54–77 ms，~5 MB |
| 其中 bootstrap **编译** | 15 ms |
| 其中 bootstrap **执行** | 35–42 ms |
| 一次小 eval | ~150 µs |
| 4 session 8 核并行加速 | 2.0–2.3× |

小任务下创建/执行比约 **400:1**。所以**复用不是优化，是可用与不可用的分界**：
40 个任务用 per-task session 要 2800 ms，走池子 **12 ms**——226 倍。

### 三个后端，因为并发模型取决于负载

- **ThreadPool** — 一进程 N session。任务拿 `Session`，可以传活值。
  GIL 没有看起来那么致命：绑定在每次 eval 外围释放它，JS 真并行。
  session 懒创建（配 32 worker 但只有 4 并发就只付 4 个），
  用满 `recycle_after` 或堆超过 `max_heap_mb` 就回收——
  **不回收的池子就是加了步骤的内存泄漏**。
- **CoroutineRunner** — asyncio 友好。每次 eval 卸载到池线程，
  30 ms 的脚本不会卡住事件循环；有测试断言一个 ticker 协程在脚本运行**期间**
  仍在推进。它刻意不让单 session 并发——单 session 串行是设计。
- **ProcessPool** — N 解释器，买隔离或逃 GIL。任务是一段字符串不是闭包：
  活句柄过不了进程边界。

### ProcessPool 为什么用 spawn 不用 fork

V8 首次使用时建 platform 和 worker 线程池，而 `fork()` 复制进程**不复制这些线程**。
子进程一碰 V8 就死：实测第一个任务就 `BrokenProcessPool`。
裸 `multiprocessing.Process` 在最小探针里活下来了，因为父进程那时还没启动 V8 的池——
**那是时序巧合，不是保证**。spawn 的代价是每任务重建 runtime，所以文档写明了
优先用 `map`、只有隔离值这个价时才用这个后端。

### 性能：一次遍历代替三次

bootstrap 里跑了**三遍**全全局构造器原型链扫描：两遍 mask、一遍枚举性。
在 94 片段切分下实测，光两遍 mask 就是 72 ms 里的 10.7 + 9.8 ms。

它们问的是同一批描述符的两个问题，所以现在一次遍历回答两个。
这不只是快：**它让两个答案不可能漂移**——一个 pass 看见的成员，另一个按构造也看见，
而不是靠后来某个 sweep 记得回来补。

### 一处测量修正，值得记下来

第一版埋点把 "bootstrap" 计时器放错了位置，报出来是 3–7 ms。真实值是 **50–67 ms**，
内部切分是编译 15 ms / 执行 35–42 ms。**这改变了结论**：code cache 最多只能省 15 ms，
所以之前放弃它的决定是对的，但理由比当初记录的更硬。埋点在量完后全部移除，一行没留。

### 内存审计：判据是平台期

"进程没崩"这种泄漏测试在真泄漏上也会过。下面每条都在预热后按批次测，
判据是**平台期**：泄漏是单调增长，分配器噪声不是。

| 路径 | 稳态 |
|---|---|
| session 创建/销毁 | +1.16 KiB/cycle（噪声） |
| 句柄创建 + 释放 | **+0.00 KiB/cycle** |
| 句柄交给 GC | +0.08 KiB/cycle |
| MiniRacer 代理创建/变更/丢弃 | +0.04 KiB/cycle |
| 抛异常的 eval | **+0.00 KiB/cycle** |
| 超时的 eval | 负值（无增长） |
| 40 个 session 后的线程数 | 稳定在 8 |

**两个看起来像泄漏其实不是的数字**，都记下来免得下一个读者重新吵一遍：
前 20 个 session 是 27 KiB/cycle（V8 platform 和 ICU 的一次性分配），
线程数涨过一次 8→9（V8 池懒启动）。两者都不是单调的。

---

## 5.5 剩余差距：量过的，不是猜的

每一轮结束时重新对 Chrome 跑一遍探针，而不是凭记忆列待办。当前四项差异，
按"能不能修"排序：

| 项 | Chrome | 本实现 | 判断 |
|---|---|---|---|
| `Object.getOwnPropertySymbols(window).length` | 0 | 1 | **架构代价** |
| 全局构造器数 | 953 | 553 | **后端缺失** |
| `XMLHttpRequest.prototype` 成员 | 26 | 26 | 已修（顺序也一致） |
| `Crypto.prototype` 顺序 | subtle 居中 | 同 | 已修 |

### 那一个 Symbol 是架构选择，不是缺陷

L1 层需要一条从 JS 到 C++ leaf 的通道（`maskAdd`、`hostFetch`、crypto、
扩展点）。通道要么是一个描述为空的 Symbol，要么是字符串键——而字符串键就是
`__hv8_geolocation` 那种最廉价的探针。选 Symbol 是**在两种可探测性之间选较轻的**，
不是漏掉了。

要真正消掉它，得让 L1 层完全不需要回调 C++：把 crypto、fetch、compress 全部搬进 JS。
那会让 `crypto.subtle.digest` 的输出变成 JS 实现，而输出字节是可观测的——
用 JS 重写 SHA-256 去匹配 BoringSSL 是纯粹的倒退。**所以这一个 Symbol 是有意的**。

### 400 个缺失的构造器里，大部分不该补

实测 953 vs 553。差集里是 WebGL、WebXR、Web Audio、WebRTC、WebGPU、Payment、
Speech、WebCodecs、MIDI、USB/HID/Serial 的完整类族。它们的共同点：**每一个都需要
真正的后端**。

这一轮的取舍是：纯数据、纯计算的接口照实测补（NodeFilter、TreeWalker、
XPathResult、DOMMatrixReadOnly、Path2D、ValidityState 等 24 个），
需要后端的保持缺席或只给形状 + 诚实拒绝。理由写在 `FINGERPRINT.md`：
一个返回编造数据的 stub 会被交叉验证抓住，而缺席的成员只是缺席。

`typeof RTCPeerConnection` 现在返回 `function` 且 `new` 抛 TypeError——
这是有意的边界，不是没做完。

---

## 6. 待办

| # | 项 | 严重度 |
|---|---|---|
| R1 | 修 `hv8_runtime_destroy` 的 UAF（方案 A 或 B） | 🔴 |
| R2 | 实现 `timeout_ms` watchdog + `TerminateExecution` | 🔴 |
| R3 | lambda 捕获改为捕获 `session` | 🟡 |
| R4 | `ConsoleWrite` 输出加锁 | 🟡 |
| R5 | 增加 ABI 契约测试门禁 | 🟡 |
| R6 | 清理临时探针（rv.cc / life.cc / BUILD.gn） | — |
