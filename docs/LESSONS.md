# LESSONS — 每条规则是被哪个真实缺陷换来的

本文件记录 M0 期间实测到的失败与修复。**这些不是理论风险，是已经发生过的故障。**

---

## L1. gin 与本 checkout 的 v8 子模块不兼容（编译失败）

**症状**
```
../../gin/per_context_data.cc:25:12: error: no matching member function for call to
    'SetAlignedPointerInEmbedderData'
  note: candidate function not viable: no known conversion from
        'v8::CppHeapPointerTag' to 'EmbedderDataTypeTag' (aka 'unsigned short')
../../gin/per_context_data.cc:43:53: error: 'PerContextData' does not refer to a value
```

**根因**
Chromium `DEPS` 把 v8 钉在 `f343157cebb388bfa416baccb5d35507e6fe8cc7`，
但 checkout 里的 `v8/` 子模块实际是 **`5fec35e1332`（Version 15.3.34）**，
且该 revision 在 v8 仓库中**不存在**（`not a valid commit name`）。

`gin` 是按**更新的** v8 写的：
- 把 embedder-data tag 转型为 `v8::CppHeapPointerTag`
- 使用模板化的 `GetAlignedPointerFromEmbedderData<T>(...)`

而 V8 15.3.34：
- 期望 `v8::EmbedderDataTypeTag`（`using EmbedderDataTypeTag = uint16_t;`）
- **没有**模板化 getter

**为什么以前没暴露**
整个 checkout 里**只有 `//gin` 依赖这个 API**。MiniCronet 的依赖是
`//base` + `//net`，完全不碰 `//gin`，所以这条版本错配一直潜伏着，
直到 hv8 链接 gin 才炸出来。

**修复**
`core/patches/gin-embedder-data-tag.patch`，由 `tools/sync-core.sh` 幂等应用。
三处调用点：两处转型改为 `v8::EmbedderDataTypeTag`，一处去掉模板并显式转型返回值。

**教训**
> 在 Chromium 里引入一条**新的依赖边**（这里是 hv8 → //gin）会激活从未被编译过的代码。
> 依赖边本身就是风险，不能假设"Chromium 的东西肯定能编译"。

---

## L2. V8 的 TLS 模型在共享库里无法重定位（链接失败）

**症状**
```
ld.lld: error: relocation R_X86_64_TPOFF32 against
    v8::internal::g_current_isolate_ cannot be used with -shared
ld.lld: error: relocation R_X86_64_TPOFF32 against
    v8::internal::g_current_local_heap_ cannot be used with -shared
```

**根因**
V8 在非 component 构建下默认用 **`local-exec`** TLS 模型
（`v8/src/common/thread-local-storage.h`）。`local-exec` 在链接期把
线程局部变量解析成固定偏移，**只对可执行文件合法**，在 `.so` 里无法重定位。

**修复**
```gn
v8_monolithic = true
v8_monolithic_for_shared_library = true
```
`v8/BUILD.gn:1296` 据此在 `//v8:features` 里加上 `V8_TLS_USED_IN_LIBRARY`，
把 TLS 模型切到 **`local-dynamic`**，并把 `thread_local` 藏到函数调用后面。

**副作用（GN 断言链）**
打开 `v8_monolithic` 会触发 `assert(!v8_use_external_startup_data)`。
而 `//gin` 引用了 `//v8:external_startup_data`——**看似冲突，实则不是**：
该 config 只在 flag 为 **true** 时才加 define，所以显式设为 `false` 即可同时满足两边。

**教训**
> 把 V8 静态链进共享库，必须走 `v8_monolithic_for_shared_library` 这条路。
> 这是 V8 官方为 embedder 准备的口子，不要试图用链接器参数绕开。

---

## L3. `-fvisibility=hidden` 会吞掉所有导出符号（链接成功但不可用）

**症状**
库链接成功，但：
```
nm -D --defined-only libhv8.so | grep ' T hv8_'   # 0 个
ld.lld: error: undefined symbol: hv8_abi_version
```

**根因**
Chromium 用 `-fvisibility=hidden` 编译。**version script（`.lds`）只能保留
编译后仍然可见的符号**——它对 hidden 符号无能为力。

**修复**
在 ABI 头里显式标注导出，照抄 `minicronet.h` 的做法：
```c
#if defined(_WIN32)
#  define HV8_EXPORT __declspec(dllexport)   // 或 dllimport
#  define HV8_CALL __cdecl
#else
#  define HV8_EXPORT __attribute__((visibility("default")))
#  define HV8_CALL
#endif
```

**结果**
```
0000000000fadb30 T hv8_abi_version@@HV8_1
... 恰好 8 个，全部带 HV8_1 版本标签
```

**教训**
> 导出符号需要**两层**配合：`visibility("default")` 让符号活到链接期，
> version script 决定最终导出哪些。缺任一层都会失败。

---

## L4. `//base` 需要 embedder 先初始化进程级单例（运行时崩溃）

**症状**
第一次 `hv8_session_create` 就 SIGSEGV：
```
Thread "hv8-session" received signal SIGSEGV
#0 base::CommandLine::HasSwitch(...)
#1 base::SysInfo::AmountOfTotalPhysicalMemory()
#2 gin::IsolateHolder::getDefaultIsolateParams()
```

**根因**
`gin::IsolateHolder::getDefaultIsolateParams()` 调
`base::SysInfo::AmountOfTotalPhysicalMemory()` 来配置堆大小，
而它读 `base::CommandLine`——**embedder 没初始化就是空指针**。

**修复（顺序很重要）**
照抄 `minicronet/engine.cc:170` 的既有做法，且必须**在 V8 初始化之前**：
```cpp
if (!base::CommandLine::InitializedForCurrentProcess()) {
  base::CommandLine::Init(0, nullptr);
}
if (!base::FeatureList::GetInstance()) {
  base::FeatureList::InitInstance({}, {});
}
if (!base::ThreadPoolInstance::Get()) {
  base::ThreadPoolInstance::CreateAndStartWithDefaultParams("hv8");
}
```

**顺序错误的症状**
先调 `gin::IsolateHolder::Initialize()` 再初始化 FeatureList，会 SIGTRAP：
```
base::EarlyFeatureAccessTracker::Fail(...)
base::FeatureList::InitInstance(...)
```

**教训**
> `//base` 不是"拿来就能用的库"，它假定 embedder 已完成一套进程级初始化。
> 顺序：CommandLine → FeatureList → ThreadPool → V8。

---

## L5. 构建必须在 600s 内分块（工具链约束，非缺陷）

DSH 的单次工具调用上限约 600s，而 V8 全量编译远超此值。
ninja 是增量的，**分块重复调用即可**，无需特殊处理。

**注意**：`setsid`/`nohup` 脱离进程组的后台构建**会被回收**，不要依赖。
用 `timeout 480 ninja ...` 分块跑是可行且已验证的路径。

---

## L6. `v8_monolith` 是胖归档，直接依赖会重复符号

**症状**
```
ld.lld: error: duplicate symbol: perfetto::internal::CreateTracedValueFromProto(...)
ld.lld: error: duplicate symbol: absl::StatusBuilder::Destroy(...)
ld.lld: error: duplicate symbol: Cr_z_adler32_simd_
```

**根因**
`v8_monolithic` 走的是 `v8_static_library` 模板，它设了
`complete_static_lib = true`——即**胖归档**，已经把自己所有传递依赖
（perfetto / absl / zlib）打包进去了。而 GN 在链接 hv8 时**又**把这些目标
单独链接了一次，于是每个符号出现两遍。

**修复**
依赖真实目标，让 GN 去重：
```gn
deps = [
  "//v8",
  "//v8:v8_headers",
  "//v8:v8_libplatform",
]
```

**重要**：`v8_monolithic = true` **仍必须作为 GN arg 保留**——
它同时是打开 `V8_TLS_USED_IN_LIBRARY` 的开关（见 L2）。
**arg 与 dep 是两件事**：arg 管编译配置，dep 管链接什么。

---

## L7. `MarkAsUndetectable()` 要求对象**可调用**，否则 V8 内部 CHECK 崩溃

**症状**
构造 undetectable 的 `ObjectTemplate` 后 `NewInstance()` 直接 SIGTRAP（exit 133）：
```
#0 v8::internal::ApiNatives::CreateApiFunction(...)
#1 InstantiateFunction
#2 InstantiateObject
#4 v8::ObjectTemplate::NewInstance
```

**根因（V8 源码原文）**
`v8/src/api/api-natives.cc:711-717`：
```cpp
if (obj->undetectable()) {
  // We only allow callable undetectable receivers here, since this whole
  // undetectable business is only to support document.all, which is both
  // undetectable and callable. If we ever see the need to have an object
  // that is undetectable but not callable, we need to update the types.h
  // to allow encoding this.
  CHECK(!IsUndefined(obj->GetInstanceCallHandler()));
  ...
}
```

**即：V8 只支持"既 undetectable 又可调用"的对象**——因为这个机制**就是为
`document.all` 造的**。没有 call handler 就触发 CHECK。

**对照实验（隔离验证）**

| 变体 | 结果 |
|---|---|
| 普通 template | ✅ 正常 |
| 普通 + accessor | ✅ **正常**（accessor 无辜） |
| **仅 undetectable** | 💥 崩溃 |
| undetectable + accessor | 💥 崩溃 |

**修复**
必须先 `SetCallAsFunctionHandler()`，再 `MarkAsUndetectable()`：
```cpp
v8::Local<v8::ObjectTemplate> t = v8::ObjectTemplate::New(isolate);
t->SetCallAsFunctionHandler(CallHandler);   // 必须在前
t->MarkAsUndetectable();
```

**修复后实测（完全符合 HTML 规范）**
```
typeof all                => "undefined"     ← 规范要求
all == null               => true            ← 规范要求
all === null              => false           ← 规范要求（与上一条矛盾，JS 无法表达）
Boolean(all)              => false           ← 规范要求
String(all)               => "[object Object]"
all.length                => 3               ← 属性仍可访问
all instanceof Object     => true
all()                     => undefined       ← 可调用
```

**教训**
> V8 的 undetectable 是**为 `document.all` 专门设计**的机制，不是通用开关。
> 它的约束（必须可调用）正是 `document.all` 本身的语义。

---

## L8. 会话线程自死锁

**症状**
smoke test 挂死（超时），`hv8_session_create` 不返回。

**根因**
在会话线程上把"创建 isolate"作为任务 `Post` 到自己的队列，然后
`RunOnThreadSync` 等它完成——但**此时还没有任何线程在执行 `Run()`**，
而那个唯一能执行它的线程正在等它。

```
session thread:
  Post(task)            ← 投递到自己的队列
  wait(task done)       ← 阻塞
  Run()                 ← 永远到不了，队列没人排空
```

**修复**
在会话线程上**内联**创建 isolate（它本来就在正确的线程上），
用 `condition_variable` 通知主线程创建结果，成功后再进 `Run()` 循环。

**教训**
> "投递到自己的队列再等待"永远是死锁。
> 任务队列的 `Run()` 循环必须在**任何**等待发生之前就已启动。

---

## L8b. window 的属性必须走 **global object template**，不能事后赋值

**症状（两个独立缺陷）**
```
Object.getOwnPropertyDescriptor(window,'window').configurable  => true   ❌ 应为 false
Object.getOwnPropertyDescriptor(window,'top').configurable     => true   ❌ 应为 false
Object.defineProperty(window,'window',{value:1})               => 成功   ❌ 应抛 TypeError
Object.getPrototypeOf(window).navigator                        => undefined
```

**根因**
1. **属性标志被丢弃**：`Context::New()` 之后用 `global->Set()` 或
   原型上的 accessor 赋值，产生的属性一律是 `configurable: true`。
   `LegacyUnforgeable` 要求 `configurable: false`，而**只有 global object template
   能在对象创建时带上正确的标志**。
2. **WebIDL 语义理解错误**：Window 的接口属性（`navigator`、`document`…）
   在浏览器里是 **global object 自身的属性**，不是原型成员。
   Blink 自己的注释就写着这一点（`window.idl:166`，Console 被从原型移到实例）。

**修复**
把环境安装移到**创建 context 时**，用 global template：
```cpp
v8::Local<v8::ObjectTemplate> global_template = v8::ObjectTemplate::New(isolate);
global_template->SetAccessorProperty(
    Str(isolate, "window"), v8::FunctionTemplate::New(isolate, WindowSelf),
    v8::Local<v8::FunctionTemplate>(),
    static_cast<v8::PropertyAttribute>(v8::DontEnum | v8::DontDelete));
v8::Local<v8::Context> context =
    v8::Context::New(isolate, nullptr, global_template);
```

**分层结论（已实测验证）**

| 属性 | 位置 | configurable | 依据 |
|---|---|---|---|
| `window` `self` `top` `parent` `document` `location` | global **own** | **false** | Blink `window.idl:39,41,43,63` LegacyUnforgeable |
| `navigator` `history` `screen` `console` `localStorage` `performance` | global **own** | true | 普通 accessor |
| `navigator.userAgent` 等 | `Navigator.prototype` | true | 接口成员 |

**教训**
> `LegacyUnforgeable` 不是"属性写在哪个对象上"的问题，而是**属性标志**的问题。
> 标志只能在对象构造时给定，所以环境安装必须发生在 `Context::New` 之前。

---

## L9. `getRandomValues` 用 `CopyContents` 会得到全零

**症状**
```
crypto.getRandomValues(new Uint32Array(4)).some(v=>v!==0)   => false   ❌
两次调用的结果完全相同                                      => true    ❌
```

**根因**
原实现先填一个临时缓冲再 `view->CopyContents(temp, len)`。
该路径下视图内容仍为 0——**填充没有真正落到视图上**。

**修复**
直接写入视图自己的 backing store 区域：
```cpp
std::shared_ptr<v8::BackingStore> store = view->Buffer()->GetBackingStore();
auto* base = static_cast<uint8_t*>(store->Data());
FillRandom(base + view->ByteOffset(), view->ByteLength());
```

**教训**
> 涉及内存的 API，"调用没报错"不等于"数据写对了"。
> **必须断言可观测结果**（两次取值不同、非零），而不是只断言调用成功。

---

## L10. 跨分配器释放会让宿主进程 abort（ABI v2 的由来）

**症状**
C 的 smoke test 全绿，但同一个库被 CPython 加载后，**第一次超时**就 SIGTRAP：
```
#0 partition_alloc::PartitionRoot::FreeInUnknownRoot(void*)
#1 Session::Eval(...)
```

**根因**
hv8_free() 用 free() 释放 DupString() 用 malloc() 分配的内存。
单独看没问题——**但 libhv8 链接了 V8 的 partition_alloc**，
它的 allocator shim 会在**整个进程范围内**拦截 malloc / free。

- C smoke test：libhv8 静态链进可执行文件，进程里只有一个分配器 -> 正常
- CPython：进程里已有 glibc，shim 与 glibc 的 malloc/free 分属两套 -> abort

**这解释了为什么 C 测试发现不了**：故障只在 libhv8 被加载进一个已有 libc 的宿主时出现。

**修复（ABI v2）**
让堆指针完全不跨 ABI 边界：
```cpp
char* DupString(const std::string& s) {
  // 函数内 thread_local 避免 exit-time destructor（Chromium 视为 error）
  static thread_local std::string* buffer = new std::string();
  buffer->assign(s);
  return buffer->data();
}
```
返回的指针归库所有，**在下一次同线程调用前有效**。hv8_free() 保留为空实现以兼容源码。

**教训**
> 库一旦被加载进别人的进程，就**不能再假设分配器是唯一的**。
> 跨 ABI 边界传堆指针是设计缺陷，不是实现细节。

---

## L11. 绑定层抛异常必须用 C++ throw，不能只调 PyErr_SetString

**症状**
```
SystemError: returned a result with an exception set
```

**根因**
Raise() 调了 PyErr_SetString() 设置 Python 异常，**但没有中断 C++ 函数**。
调用方继续执行并返回了一个值，此时异常仍处于 pending 状态，CPython 因此报错。

**修复**
必须 **throw** 一个 C++ 异常让 nanobind 去翻译：
```cpp
throw nb::value_error(text);          // 内置类型
throw std::runtime_error(text);       // -> RuntimeError
PyErr_SetString(PyExc_TimeoutError, text);
throw nb::python_error();             // nanobind 没有 timeout 类型，用这个
```

**教训**
> 在绑定层，「设置错误」和「中断执行」是两件事，**必须同时做**。

---

## L12. SetAccessorProperty 只给 getter = 只读属性

**症状**
`onmessage = fn` 赋值后，`onmessage` 仍然是 `null`，且**不报错**。

**根因**
`SetAccessorProperty(name, getter)` 省略 setter 时产生的是**只读属性**。
非严格模式下给只读属性赋值**静默失败**（不抛异常），所以问题被掩盖了。

**修复**：必须成对提供 getter 与 setter。

**教训**
> 属性赋值失败在非严格模式下是静默的。
> 测试必须**读回**属性值来验证，不能只断言赋值语句「执行了」。

---

## L13. ValueDeserializer 必须先 ReadHeader

**症状**：跨 isolate 传递结构化克隆数据时报 `Unable to deserialize cloned data`。

**根因**
`ValueSerializer::WriteHeader()` 写入了**线格式版本**，
但接收端**没有调用 `ValueDeserializer::ReadHeader()`** 就直接 `ReadValue()`，
于是整个载荷被判定为格式非法。

**教训**
> 序列化/反序列化是**成对协议**，header 不是可选的元数据而是格式的一部分。

---

## L14. 宿主状态查找必须在进入 context 之后

**症状**
`hv8_session_post_message()` 调用成功，但目标 session 的 `onmessage` 从未触发，
且没有任何错误。

**根因**
host 状态存在 **context 的 embedder data** 里，而 `RunOnThreadSync` 只是把
lambda 丢到会话线程执行，**不会自动进入 isolate 或 context**。
在未进入 context 时调用 `State()` 拿到 `nullptr`，函数就静默返回了。

**修复**：凡是跨线程访问 host 状态的入口，都要显式进入 Isolate::Scope + Context::Scope。

**教训**
> 「把任务投递到线程」和「在该线程上进入 V8 上下文」是两件事。
> 静默返回比崩溃更难查——**关键路径上的 early return 应当有可观测信号**。

---

## L15. JSON.stringify(undefined) 不是合法 JSON

**症状**：`rt.eval()` 抛 `JSONDecodeError: Expecting value`。

**根因**
`postMessage()` 返回 `undefined`。`JSON.stringify(undefined)` 按规范返回
**`undefined`（不是字符串）**。本构建下 V8 返回了一个持有字面量文本
`"undefined"` 的句柄——**既不是合法 JSON，也不是空句柄**，两条分支都没覆盖到。

**修复**：不要假设 V8 用哪种方式表达「无值」，**检查字符串内容**并归一化为 `null`。

**教训**
> ABI 承诺「总是返回可解析的 JSON」，就必须对**所有**取值路径做归一化。

---

## L17. 定时器回调必须自己进入 isolate scope

**症状**：`setTimeout(fn, 0)` 触发时宿主进程直接崩溃（SIGSEGV）。

**根因**
`EventLoop::Run()` 在会话线程上跑，但它**不会进入 isolate**。
回调里第一次调用 V8 API（`Isolate::GetCurrent()` 返回 null）就崩。

**修复**：回调 lambda 捕获 isolate 并显式开 scope：
```cpp
*invoke = [isolate, callback, context, extra]() {
  v8::Isolate::Scope isolate_scope(isolate);
  v8::HandleScope handle_scope(isolate);
  v8::Context::Scope context_scope(context->Get(isolate));
  ...
};
```

**教训**
> 「在会话线程上」不等于「在 V8 上下文里」。
> 凡是 V8 回调入口（timer、消息、watchdog）都必须自己开 scope，
> 不能依赖调用方的 scope 还在。

---

## L18. 一个 eval 的完成值在事件循环排空**之前**就已确定

**症状**
`eval("setTimeout(function(){x=1},0); x")` 返回 `undefined`，
看起来像定时器没跑。

**根因**
脚本的**完成值**（completion value）在 `Script::Run()` 返回时就已固定，
而定时器是之后才被排空的。这与浏览器一致——
`var x; setTimeout(...); x` 在任何环境里都拿不到新值。

**正确的测试写法**：先排队，**下一次 eval** 再读：
```python
s.eval('globalThis.n=0; setInterval(function(){n++},1)')
s.eval('n')   # 这里才能读到
```

**教训**
> 这不是实现缺陷而是语义。**测试写法错误会伪装成实现缺陷**，
> 排查前先确认「这个断言在浏览器里成立吗」。

---

## L19. Runtime.eval 用临时 session，状态不会保留

**症状**：连续两次 `rt.eval()`，第二次读不到第一次的变量。

**根因**
`Runtime.eval` 每次新建一个 session，用完即弃。
这是刻意的（无状态调用最省内存），但**名字没有表达出来**，是个陷阱。

**修复**：重命名为 `eval_once`，文档写明「状态不跨调用保留，
需要保留请用 `new_session()`」。

**教训**
> 语义与直觉不符的 API，**名字就要说出来**。
> 否则用户会把「设计选择」当成「bug」反复排查。

---

## L21. xwin 的 CRT 会引用微软构建机的 PDB，导致 LNK4099

**症状**：链接 hv8.dll 时报 87 个 `LNK4099` 错误。

**根因**
Windows 的 CRT 与 SDK 来自 **xwin**（重定位的 winsysroot），不是本机安装的 Visual Studio。
这些 .obj 内嵌的调试信息指向**微软构建它们那台机器**的 PDB 路径，本地不存在。
`/DEBUG` 会尝试加载这些 PDB，于是每个 CRT 对象都报 4099 并最终超限停止。

**这与代码无关**：`/DEBUG` 只影响调试信息，而所有目标的 `symbol_level = 0`。

**修复**：对重定位 winsysroot 的交叉链接忽略 4099，库和可执行文件都要加。
```gn
if (is_win) {
  ldflags = [ "/ignore:4099" ]
}
```

**教训**
> 交叉编译时，错误信息里出现自己从没写过的路径，
> 几乎总意味着依赖把**别人机器的状态**一起打包了进来。

---

## L22. GN 生成通过不等于能编译通过

6 个目标 `gn gen` 全绿，但真正编译时 windows 在**链接**阶段失败。

**根因**：`gn gen` 只校验 GN 逻辑与工具链能否被**找到**，
不校验编译器与链接器**实际能否工作**。

**修复**：把「快速校验」与「完整构建」分开，但**共用同一条代码路径**。
`tools/check-targets.sh` 用 `HV8_GN_ONLY=1` 驱动真正的构建脚本，在 `gn gen` 后停下。

**教训**
> 「配置成功」和「构建成功」是两个独立结论，必须分别验证。
> 校验脚本若用另一套逻辑，它验证的就只是自己。

---

## L23. 单个大文件会主导整个交叉编译的时间

windows-x86_64 每 9 分钟只推进约 200 个边上，看起来像卡住。

**根因**：统计 `.ninja_log` 每条边的耗时发现：
maglev 系列单文件约 **210 秒**，而中位数只有 **23 秒**。
几十个这样的文件就主导了总时长。

**不要**为此关掉 maglev。JIT 分层本身是可观测的，
`v8_enable_maglev=false` 会让执行时序与真实环境不同，
这与「补环境不被发现」的目标直接冲突。

**教训**
> 构建慢时先量**每条边的耗时分布**，不要凭感觉猜。
> 为省构建时间而改变运行时行为，是把成本从开发期转嫁到正确性上。

---

## L25. macOS 上 ThinLTO 会让 vtable 无人发出，链接报 undefined symbol

**症状**：macOS 链接 `libhv8.dylib` 失败，只有两个符号：
```
ld64.lld: error: undefined symbol:
  vtable for v8::internal::OwningExternalStringResourceImpl<char, char, ...>
ld64.lld: error: undefined symbol:
  vtable for v8::internal::OwningExternalStringResourceImpl<unsigned short, char16_t, ...>
```
**同一个库在 Linux 和 Windows 上都链接成功。**

**根因链**
1. Chromium 为 ThinLTO 开启 `-fwhole-program-vtables`
   （`build/config/compiler/BUILD.gn:879`），编译器因此认为
   「链接期能通过 LTO 元数据看到所有 vtable」，**跳过发出**部分 vtable。
2. 但默认链接配置是 `-Wl,--lto-O0` —— 链接期**完全不做跨模块分析**。
3. 于是该 vtable 只剩 `W`（weak）定义，**没有任何强引用**。
4. macOS 用 `-dead_strip`（Linux 用 `--gc-sections`），
   `-dead_strip` 会丢弃无强引用的 weak 符号 → 符号消失，引用还在。

**为什么 Linux/Windows 没事**：`--gc-sections` 保留仍被引用的 weak 符号。

**诊断方法（决定性）**：把 `use_thin_lto` 设为 false 重新生成，
`-fwhole-program-vtables` 会**同时消失**（两者绑定），链接随即成功。

**修复**：macOS 目标关闭 ThinLTO（`use_thin_lto = false`）。

**尝试过但无效的方案**（记下来避免重复）

| 尝试 | 结果 |
| --- | --- |
| `-Wl,-no_dead_strip` | ld64.lld 无此参数 |
| `-Wl,-keep_private_externs` | lld 未实现（not yet implemented）|
| `-fno-whole-program-vtables` 放在自己的 target | V8 自己的 .o 仍带该 flag，无效 |
| `-Wl,-u,<mangled vtable>` | 该 vtable 从未进入 LTO 输出，无从保留 |

**教训**
> 「编译期假设」和「链接期实际行为」不一致时，症状只在**特定平台**出现。
> `-fwhole-program-vtables` 假设链接器能看到全程序，
> 而 `--lto-O0` 恰好让它看不到——这个矛盾在 Linux 上被 `--gc-sections` 掩盖了。

---

## L27. Chromium sysroot 里是「桩」动态库，不能用来运行程序

**症状**：用 qemu-aarch64 运行动态链接的 arm64 程序，
在 loader 里 SIGSEGV。崩溃地址落在 `0x4000...` 高位，
看起来像 V8 的指针压缩 cage 出了问题。

**实际根因**：`build/linux/debian_bullseye_arm64-sysroot` 里
**根本没有可运行的 libc**。实测：

| 文件 | sysroot 里的大小 | 正常大小 |
| --- | --- | --- |
| `ld-2.31.so` | **8 784 B** | ~200 KB |
| `libgcc_s.so.1` | **12 896 B** | ~134 KB |

用 `strings` 检查 `ld-2.31.so`：
`_dl_start` / `dl_main` **一个都没有** → 它是链接用的桩，不是运行时库。

**为什么会有桩**：Chromium 的 sysroot 只为**交叉编译**服务——
让链接器能解析符号。它不需要能运行，所以库里是空壳。

**修复**：从 `ports.ubuntu.com` 下载**真实**的 arm64 包，
`dpkg-deb -x` 解包成 rootfs。关键点：

1. **整个包解包**，不要只挑几个文件。libc 不只有 `libc.so.6`，
   还有 nss 模块、gconv 表、locale 配置；缺了会在 loader 里崩。
2. `/lib/ld-linux-aarch64.so.1` 必须是**真实文件**，不能是
   指向 `/usr/lib/` 的**绝对符号链接**——qemu 自己解析解释器路径，
   绝对链接会逃出 `-L` 前缀。
3. 现代 Ubuntu 把运行时库放在 `/usr/lib/aarch64-linux-gnu`，
   老布局在 `/lib/aarch64-linux-gnu`，两处都要找。

**教训**
> 交叉编译用的 sysroot 是**编译期产物**，不是**运行期环境**。
> 「能链接」和「能运行」需要两套完全不同的东西。
> 崩溃位置（loader 内部）与被测程序（V8）无关，
> 我一开始把它误判成 V8 的 cage 问题，绕了很久。

**验证方式**：先用一个 `printf("hello")` 的最小动态程序试，
能跑通再上真实目标。这一步能省掉大量误判。

---

## L29. 无 root 跑 wine：四个坑，每个都伪装成别的问题

**目标**：在 x86_64 Linux 上运行 `hv8_smoke.exe`（windows-x86_64 产物）。
**结果**：134 项全绿。全程无需 root。

wine 的包**全部**硬编码 `/usr/lib/wine/`，所以解包到任意目录后
必须自己接管路径解析。四个坑依次是：

| # | 现象 | 真正原因 |
| --- | --- | --- |
| 1 | `unable to find wineserver executable` | `wineserver` 是个 shell 脚本，内部硬编码 `/usr/lib/wine/wineserver64`。它**不接受重定位**，必须改写脚本内容。|
| 2 | `could not load kernel32.dll` | unix 侧的 `ntdll.so`/`win32u.so` 是 **dlopen** 加载的，`WINEDLLPATH` 只覆盖 PE 侧，还需要 `LD_LIBRARY_PATH` 指向 `x86_64-unix`。|
| 3 | `CreateDialogParamW` 报「unimplemented」| **最有误导性**的一个。真实原因是 wine 的 `user32.dll` 和 `dbghelp.dll` 依赖 `zlib1.dll`，而它不在 wine 包里（由 `libz-mingw-w64` 提供）。缺一个依赖会让标准 API 报「未实现」，看起来像 wine 构建损坏。|
| 4 | 加了 zlib1.dll 仍报缺失 | 它必须放进 **prefix 的 system32**。prefix 一旦创建，只放在 wine 树里不再生效。|

**教训**
> 「未实现」不等于「不存在」。一个缺失的**依赖**会让上层的
> 标准 API 报出完全无关的错误信息。
> 定位这类问题要开 `WINEDEBUG=err+all` 看 `import_dll` 行，
> 而不是相信 API 名字给出的暗示。

---

## L30. windows-arm64 无法在 qemu+wine 下运行

**尝试**：qemu-aarch64 跑 aarch64 版 wine，再跑 ARM64 PE。

**卡住的位置**：wine 启动 loader 时报 `could not exec the wine loader`。

**根因**：路径前缀被加两次。
wine 用 `/proc/self/exe` 拿到**宿主绝对路径**
（如 `/tmp/arm64root/rootfs/usr/lib/wine/wine64`），
而 qemu 的 `-L` 又会给这个路径**再加一次 rootfs 前缀**，
于是它去找 `<rootfs>/tmp/arm64root/rootfs/usr/lib/wine/wine64`。

手工建立「双重前缀」符号链接后错误会改变（说明假设正确），
但 `ntdll.so` 走的是同一套路径计算，需要把整棵树镜像过去，
最终仍未跑通。

**结论**：windows-arm64 的运行时验证需要真正的 aarch64 主机，
或 qemu 的 system 模式（需要 root 与内核支持）。
**这一项记为「未验证」，不记为「通过」。**

---

## L32. 打包成 wheel 暴露的四个问题

**目标**：`pip install hv8-*.whl` 后直接 `import hv8` 可用。

### 1. RUNPATH 里有开发者机器路径

构建脚本同时写了 `-rpath,$ORIGIN` 和 `-rpath,<构建目录>`。
后果：**本机能用，换台机器 import 就失败**——wheel 装得上，跑不起来。

修复：把 `libhv8.so` 复制进包内，只保留 `$ORIGIN`，
并在构建脚本里**加了断言**：RUNPATH 含 `/home`、`/Users`、`/tmp` 就报错退出。

> 这类问题最危险的地方是「本机测不出来」。
> 所以修复之后要**主动复制到别的目录再测一次**，而不是就地验证。

### 2. 版本号不是合法的 PEP 440

原值是 `0.0.0-generated`，setuptools 直接拒绝：
```
InvalidVersion: Invalid version: '0.0.0-generated'
```
而且这个值写在一个声称「由 sync-core.sh 生成」的头文件里，
**但 sync-core.sh 根本不生成它** —— 注释是假的，没有单一来源。

修复：新增 `VERSION` 文件作为**唯一来源**，
`tools/generate-version-header.sh` 生成 C 头并**校验 PEP 440**，
`pyproject.toml` 用 `dynamic.version` 读同一个文件。

### 3. wheel 里没有二进制

setuptools **默认只打包 .py 文件**。第一次构建出的 wheel 是
`py3-none-any`、4 KB、只有 `__init__.py` ——
**装得上，import 时报 ModuleNotFoundError**。

修复：声明 `[tool.setuptools.package-data]` 把 `_hv8*.so` 与 `libhv8.so` 收进去。

### 4. wheel 标签错误，pip 直接拒绝

wheel 标签是**三段**：python、abi、platform。
我写成 `cp312-linux_x86_64`（两段），pip 报：
```
ERROR: hv8-0.1.0-cp312-linux_x86_64.whl is not a valid wheel filename.
```
CPython 扩展是 ABI 相关的，abi 段必须重复解释器标签：
`cp312-cp312-linux_x86_64`。

**教训**
> 打包的每一步「看起来成功了」都可能是假象：
> wheel 能构建 ≠ 里面有文件；能安装 ≠ 能导入；能导入 ≠ 换机器能用。
> **唯一可信的验证是在全新 venv、全新目录里真装一次并跑功能测试。**

---

## L34. 把临时验证脚本固化成测试，立刻暴露了 7 个问题

之前所有 Python 验证都是我写在 `/tmp` 里的一次性脚本，跑完就没了。
固化成 `tests/` 下的 pytest 后，**第一次运行就有 7 项失败**。

分类如下——**关键是先查 Chrome 实测值，再判断谁错了**：

| # | 现象 | 判定 | 依据 |
| --- | --- | --- | --- |
| 1 | `Math.sin(1).toPrecision(17)` | **我的测试写错** | Chrome 返回 `...89650`，我写成 `...8965`（漏了末尾 0）|
| 2 | `fr-FR` 数字分组 | **我的测试写错** | Chrome 用的是 U+202F（窄不换行空格），我写成普通空格 |
| 3 | 嵌套定时器耗时 | **我的断言无意义** | 虚拟时间下不可比；改成断言深度，耗时交给 C 测试 |
| 4 | `set_on_message(None)` 被拒 | **契约与文档不符** | 绑定不接受 None，但 docstring 说可以 |
| 5 | 未安装时 import 失败 | **测试写错** | 源码树本就不该能 import，加了 skip |
| 6 | `Object.keys(document)` 返回 0 | **真实产品缺口** | Chrome 返回 `[location]` |
| 7 | `document.getElementById` 不存在 | **真实产品缺口** | Chrome 里是 function，检测方调用会拿到 TypeError |

**教训**
> 一次性脚本「跑通了」不代表测试是对的。
> 固化成正式测试时，**每一条断言都要先拿真实 Chrome 的值对照**——
> 否则测的是我自己的记忆，而不是产品的行为。

> 对**真实缺口**不要删测试，用 `xfail` 标注并写明原因：
> 删掉等于假装问题不存在，`xfail` 会一直在报告里出现。

**关于 `--installed` 模式**

对**已安装的 wheel** 跑测试，是唯一能发现打包缺陷的方式。
四个打包缺陷（RUNPATH、版本号、空 wheel、标签）在源码树下**全部测不出来**，
因为那时库是通过 `PYTHONPATH` 找到的。

所以 `--installed` 现在**必须**显式给出解释器（`HV8_TEST_PYTHON`），
拿不到就报错退出——**不能悄悄退回源码树然后报告成功**。

---

## L36. 我把 G5 的名字挂在了一个不是 G5 的测试上

**症状**：AGENTS.md 写「G5 一致性：指纹自检套件全绿」，
我实现了 `TestG5FingerprintConsistency` —— 但它只测了
「worker 与主作用域在 5 个值上一致」。

**真正的定义在 `docs/PLAN.md §4.4`**，AGENTS.md 那一行只是引用。
§4.4 要求 7 个面：

1. 原型链与描述符
2. `Object.keys` 顺序
3. **时间源一致性**（`performance.now` / `Date.now` / `timeOrigin`）
4. timer 嵌套 clamp
5. Promise/microtask 时序
6. **`Error` 消息与栈格式**
7. **locale/timezone 交叉一致**

实测覆盖情况：1/2/4 散落在 G1 与 event_loop 里，
**3/6/7 完全没测**，而我加的那条 §4.4 里根本没有。

**教训**
> 门禁表里的一行**只是索引**，定义在别处。
> 实现前必须找到**定义**，否则会把名字挂在一个碰巧相关的测试上，
> 而报告会显示「G5 全绿」——**一个不覆盖任何要求项的全绿**。

> G5 要防的不是「API 不存在」，而是**同一事实从两条途径读出矛盾**。
> 检测方通常拿不到「你是假的」这个直接证据，它找的是自相矛盾：
> 比如 `Intl` 说时区是 `Asia/Shanghai`，而 `getTimezoneOffset()` 返回 0。

---

## L37. nb::object 不接受 None，导致「清空回调」的分支不可达

**症状**：`set_on_message(None)` 抛
`incompatible function arguments`，而 docstring 明写「pass None to clear」。

**根因**：C++ 函数体里**已经有** `if (callback.is_none())` 分支，逻辑是对的。
但 nanobind 在**类型转换阶段**就拒绝了 None —— `nb::object` 不接受它，
函数根本没被调用，那个分支**永远不可达**。

**修复**：把参数声明为 optional：
```cpp
.def("set_on_message", &Session::SetOnMessage, nb::arg("callback").none(), ...)
```

**教训**
> 「代码里有这个分支」不等于「这个分支能被执行」。
> 绑定层的类型转换是一道**在函数体之前**的关卡，
> 它拒绝的值，函数内的处理逻辑再完整也没用。

**发现方式**：把临时脚本固化成 pytest 时，这条断言失败了。
一次性脚本从没测过 `None` —— 这正是固化测试的价值。

---

## L39. 旧测试断言的是「猜测」，不是「实测」

补 DOM 桩时，C 测试报了一处失败：
```
FAIL  document.body === null   expected=true got=false
```

**但错的是测试，不是实现。** 实测 Chrome：
```
document.body.tagName   = "BODY"
document.body.nodeType  = 1
```
`document.body` 在 Chrome 里**永远是真实元素，不是 null**。
旧断言把「我当时的实现」写成了「应有的行为」。

**教训**
> 写断言时问自己：**这个期望值是量出来的，还是猜的？**
> 把实现现状抄进断言，测试就从「验证」退化成「记录」，
> 而且会**阻止正确的修复**——因为修复会让测试变红。

同类问题在本项目已出现三次：
`document.body === null`、`Object.keys(document)` 期望 0、
`Math.sin(1)` 少写末尾 0。**三次都是我没查 Chrome。**

---

## L40. ObjectTemplate 的两个硬约束

给 `document` 加自有属性时踩到两个，都是 **fatal abort 而非异常**：

### 1. 必须先 SetInternalFieldCount
```
Fatal error in v8::Object::SetInternalField()
Internal field out of bounds
```
`ObjectTemplate` 默认**没有内部字段**。要用 `SetInternalField` 存东西
（比如元素的 tagName），必须先 `SetInternalFieldCount(1)`。

### 2. 读字段前要先查 InternalFieldCount
```cpp
if (self->InternalFieldCount() > 0) {          // 必须先查
  v8::Local<v8::Data> f = self->GetInternalField(0);
  if (!f.IsEmpty()) { ... f.As<v8::Value>() ... }  // Data 不是 Value
}
```
顺序反了会 abort；`GetInternalField` 返回的是 `Local<Data>`，
不能直接当 `Local<Value>` 用。

### 3. ObjectTemplate 不能被枚举
本想「建一个模板、把它的属性拷到另一个模板」，但 `ObjectTemplate`
**没有** `GetOwnPropertyNames` / `Get`。改成传回调：调用方自己知道
要加哪些自有属性。

**教训**
> V8 的 fatal error **不能 try/catch**，直接终止进程。
> 涉及内部字段的代码必须**先查再读**，顺序不能靠运气。

---

## L42. 原型方法在 Chrome 里是可枚举的

**症状**：`Object.keys(EventTarget.prototype)` 返回 `[]`，
而 Chrome 返回 `[addEventListener, dispatchEvent, removeEventListener]`。

**根因**：我写的 `define()` 辅助函数统一用 `enumerable: false`。
这对**全局对象**是对的，因为 `for...in window` 不应列出 `Event`；
但对**原型方法**是错的 —— Web IDL 把接口操作定义为
原型上的**可枚举自有属性**。

**修复**：拆成两个辅助函数
```js
define(obj, name, value)     // enumerable: true  —— 原型方法
defineGlobal(name, value)    // enumerable: false —— 全局
```

**教训**
> 可枚举性有两个相反的正确答案，取决于属性挂在**哪里**：
> 原型方法可枚举，全局属性不可枚举。
> 用一个辅助函数同时处理两者，必然错一半。

> 验证方式：把 `Object.keys(X.prototype)` 与 Chrome 的列表**逐字对比**。
> 这是最容易被忽略、又极易被检测的一类差异。

---

## L43. 内部记录与对外访问器的字段名不能混用

**症状**：`new URL("/p", "https://a.com/base/")` 抛
`Cannot read properties of undefined`（读 `slice`）。

**根因**：`parseURL()` 返回的内部记录用 `{scheme, hostname, port}`，
而相对路径分支里写的是 `b.protocol` 和 `b.host` ——
**那是 URL 对外访问器的名字，不是内部记录的字段**。
读到 `undefined`，再 `.slice()` 就崩了。

**修复**：内部记录用内部名，需要拼接时显式重建：
```js
const authority = b.hostname + (b.port ? ":" + b.port : "");
```

**教训**
> 同一个概念有**两套名字**（内部字段 vs 对外访问器）时，
> 混用不会报错，只会在某条分支上返回 `undefined`。
> 相对路径这条分支平时不常走，所以问题藏得深。

---

## L45. Python 异常必须在持有 GIL 时清除，否则进程 abort

**症状**：宿主 transport 抛 Python 异常时，**整个进程段错误**，
而不是让 fetch 的 Promise reject。

**根因**：`PyErr_Clear()` 写在了 `gil_scoped_acquire` 的**作用域之外**。
```cpp
try {
  nb::gil_scoped_acquire acquire;
  ... 调用 Python ...
} catch (const std::exception&) {
  PyErr_Clear();   // ← 此时 GIL 已经释放，清不掉
  return nullptr;
}
```
catch 块执行时，`acquire` 的析构已经释放了 GIL，
于是那个 pending 异常**留在了 Python 状态里**。
V8 继续执行，下一次调 Python API 时就 abort。

**修复**：把 try/catch 放进 GIL 作用域**内部**：
```cpp
{
  nb::gil_scoped_acquire acquire;
  try { ... } catch (...) { PyErr_Clear(); return nullptr; }
}
```

**教训**
> 「清理 Python 错误状态」这个动作**本身需要 GIL**。
> 把 catch 放在 RAII 作用域外面，等于在最需要 GIL 的时候把它放掉了。

> 这类问题的表现是**段错误而非异常**，所以很容易误判成内存问题。

---

## L46. dispatchEvent 已经会调用 on<type> 属性

**症状**：XHR 的 `readystatechange` 每次状态变化**触发两次**，
`readyState` 序列是 `1,1,2,2,3,3,4,4` 而不是 Chrome 的 `1,2,3,4`。

**根因**：我的 `_fireReadyStateChange` 同时做了两件事：
```js
if (typeof this.onreadystatechange === "function") this.onreadystatechange(...)
this.dispatchEvent(new Event("readystatechange"))   // ← 这个也会调 on<type>
```
而 `EventTarget.dispatchEvent` 的语义里**本来就包含**调用 `on<type>` 属性。

**修复**：只调 `dispatchEvent`。

**教训**
> 自己实现事件模型时，容易忘记 `dispatchEvent` 已经把
> 「属性处理器」和「addEventListener 监听器」两条路径都覆盖了。
> 验证方式：数**事件次数**，不是看有没有触发。

---

## L48. 提交产物进 git 的策略有体积上限

PLAN §6.3 写的是「core 二进制提交进 `core/binaries/`」，
这个做法在参考项目里成立，在这里不成立：

| 项目 | 单平台产物 | 六平台合计 |
| --- | --- | --- |
| 参考项目（minicronet）| 8.4 MB | — |
| **hv8** | **38–43 MB** | **234 MB** |

git 历史**不可变**：每次重建都新增一份，
按 234 MB/次计算，约 **4 次重建**就撞上 GitHub 的 1 GB 仓库上限。

**修复**：改用 **GitHub Release asset** ——
不在 git 历史里，单文件上限 2 GB，压缩后每平台约 15 MB。
CI 用 `tools/fetch-core-binaries.py` 下载并**校验 SHA-256**。

**教训**
> 照抄参考项目的策略时，要**先核对前提是否仍然成立**。
> 「提交产物」在 8 MB 时是便利，在 234 MB 时是负债。

> 校验和不是可选项：release asset 是**远程输入**，
> 截断或替换的下载必须在**下载时**失败，
> 而不是几步之后变成一个难以解释的加载错误。

---

## L49. 产物只收了库，CI 无东西可跑

**症状**：CI 里 arm64 与 Windows 任务**没有任何输出**。

**根因**：`install-core-binaries.py` 只收集了 `libhv8.so` / `hv8.dll`，
**没收 `hv8_smoke`** —— 而测试脚本要执行的是它。

**修复**：把验收程序纳入产物，并让它成为**必需项**：
缺了直接报错退出，而不是产出一个不完整的 release。

顺带发现 **macos-arm64 从来没构建过 smoke 测试** ——
之前所有 macOS 验证都只做了「库能链接」，没跑过行为测试。
收集脚本的必需项检查正好把这个问题暴露了出来。

**教训**
> 产物的定义应该来自**消费方需要什么**，而不是生产方产出什么。
> 一个「成功」的打包如果漏了消费方要用的文件，
> 会在最远的地方失败——CI 里，而不是打包时。

---

## L50. 其他实测细节

- `-Wunsafe-buffer-usage` 是 **error**，且该 Clang 插件对本构建**始终启用**。
  不链接 `//base` 时拿不到 `UNSAFE_BUFFERS()` 宏，可直接用底层 pragma：
  ```cpp
  #define HV8_UNSAFE_BUFFERS(...)               \
    _Pragma("clang unsafe_buffer_usage begin")  \
    __VA_ARGS__                                 \
    _Pragma("clang unsafe_buffer_usage end")
  ```
  能用有界 API 时优先，pragma 只作最后手段。已实测可用的替代写法：
  - `std::string::copy` 代替 `memcpy`
  - `std::array::at` / `std::string_view::at` 代替 C 数组下标
  - `std::string::operator[]` 代替裸指针索引
- `v8::Isolate::Dispose()` 在 isolate **仍处于 entered 状态**时会 fatal abort：
  `Fatal error in v8::Isolate::Dispose(): Disposing the isolate that is entered by a thread`。
  `Isolate::Scope` 必须先析构，再 `Dispose()`。
- `v8::FunctionTemplate::New` 的第 4 个参数是 `Local<Signature>`，**不是** 属性标志；
  `data` 是第 3 个参数。传错会报 `no viable conversion from 'v8::PropertyAttribute' to 'Local<Signature>'`。
- V8 的 `DontEnum` 只影响 `for...in`，**不**影响 `Object.keys`。
- `v8::Message::GetStackTrace()` 返回 `Local<StackTrace>`，
  **不能**喂给 `Utf8Value`；要用 `TryCatch::StackTrace(context)` 取 `Value`。
- 运行 smoke test 需要 `LD_LIBRARY_PATH=.`（或用 rpath）。
- Chromium 把 **exit-time destructor 视为 error**：命名空间作用域的 thread_local std::string 会被拒。改用**函数内** static thread_local 指针。
- **nanobind 无法在 Chromium 内编译**：Chromium 的 clang 内置 find-bad-constructs 插件，对第三方代码**始终报 error**，且该诊断**无法用 -Wno-error 降级**。可行做法：nanobind 后端用**系统编译器**单独编成静态库（纯 CPython C API，不跨 libc++）。
- 若 hv8.h 是**纯 C ABI**，扩展本身也可以完全用系统编译器构建——没有 libc++ 类型跨边界，运行时能 dlopen 到 libhv8.so 即可。
- gn gen --args 会**整体覆盖** args.gn；要追加参数应写文件。
- v8::Isolate::Dispose() 在 isolate 仍 entered 时会 fatal abort：Scope 必须先析构。
- nb::bytes **没有** (const char*, size_t) 构造函数；用 PyBytes_FromStringAndSize + nb::steal<nb::bytes>()。
- nanobind 的 leaked-instances 警告只出现在**解释器退出时对象仍存活**的情况；显式 close() + del + gc.collect() 后不报，属正常行为而非泄漏。
- `ObjectTemplate::Set` 只接受**原始值或 Template**，不能放已实例化的对象；
  实例要装到 `context->Global()->Set()` 上。
- `global_template->Set()` 只在 `Context::New()` 时生效。
  **在 Context::New 之后再调它不会有任何效果**，而且不报错。
- `v8::Promise::Resolve` **不存在**；要用 `Promise::Resolver::New()` + `Resolve()`。
- Chromium 的 chromium-style 插件要求复杂类提供**显式 out-of-line 构造函数**。
- macOS 交叉编译必须显式 `use_system_xcode = false` 并给出 `mac_sdk_path`：
  Chromium 断言**非 mac 宿主不得使用系统 Xcode**，默认探测在 Linux 上会得出相反结论。
- 判断 macOS dylib 的导出符号要用 `llvm-objdump --macho --exports-trie`；
  `nm -gU` 在 strip 后的 dylib 上返回 0，**会造成「导出丢失」的误判**。
- 无 root 也能装 qemu：`apt-get download qemu-user-static` 后用
  `dpkg-deb -x` 解包，二进制直接在 `usr/bin/qemu-aarch64-static`。
- wine 是 **Windows API 实现**，不是 CPU 模拟器：
  它能跑 x86_64 PE，但**不能**跑 ARM64 PE。
- `pytest` 用 `-m "not gate"` 区分快慢：行为测试秒级，
  G2-G5 门禁（并发/内存/稳定性）十几秒，作为发布前检查。
- `document.location` 是 document **唯一**的自有可枚举属性，
  且 `configurable: false`。它必须在 **instance template** 上加，
  构造后再加会变成 configurable，描述符检查能看出来。
- `js/bootstrap.js` 用 `R"DELIM(...)DELIM"` 原始字符串嵌入。
  **开闭定界符必须一致**：`R"X(` 配 `)X"`；我最初写成 `)"`，
  报 raw string missing terminating delimiter。
- 匿名命名空间内的**前向声明**与命名空间外的**定义**不能配对，
  clang 报 `has internal linkage but is not defined`。
- L1 函数必须覆盖 `toString` 返回 `function x() { [native code] }`。
  JS 实现的函数默认 stringify 出**自己的源码**，这是最直接的检测点。
- `Uint8Array` 经 JSON 会变成 `{"0":104,"1":105}`，
  宿主无法使用。在 C++ 叶子层解码成文本再传。
- 测试脚本要能接受**预构建目录**（如 `HV8_ARM64_CORE`），
  否则它们只能在有 Chromium 检出的机器上跑，CI 用不了。
- 只对**真正有 `--help`** 的工具断言 `--help`。
  工具链准备脚本取位置参数，`--help` 对它们是错误而非帮助。
- 打包用**确定性归档**（排序、固定 mtime、清零 uid/gid），
  否则同样的字节每次打包得到不同的校验和，asset 校验失去意义。
- nanobind 的类**不接受任意属性赋值**，测试里要把附加状态放在
  包装对象上，不能挂在 Session 上。
- L1 层**嵌入**而非运行时读文件：
  wheel 只发一个 `.so`，缺文件会静默产生没有 `Event` 的环境。
- Chrome 里 `documentElement` 是 `HTML`、`body` 是 `BODY`，
  两者 `nodeType` 都是 1；`documentElement` **永不为 null**。
- G5 的时区断言**不能硬编码**：时区是机器相关的，
  要断言的是「两条途径互相自洽」，而不是等于某个常量。
- `Error.stack` 的帧格式用正则钉住：`^\s+at .+:\d+:\d+$`。
  这是 PLAN §4.3 说的「选 V8 而非 QuickJS 的最大红利」，值得固定。
- 未安装的包在源码树下 `import` 会失败，这不是缺陷；
  相关测试要 skip 而不是 xfail——skip 表示「此处不适用」。
- `pip install` 一个内容为空的 wheel **不会报错**，只在 import 时失败。
  构建脚本现在会把 wheel 内容列出来，而不是只说「构建成功」。
- 非 manylinux 的 wheel 标签是 `cp312-cp312-linux_x86_64`；
  要发 manylinux 必须对旧 glibc 构建，是另一个工程。
- `wineboot --init` 会因缺 syswow64 报一行错，但 prefix 仍可用；
  这是 32 位支持缺失，不影响 64 位程序。
- 无 root 装 arm64 运行时：从 `ports.ubuntu.com` 取 `.deb`，
  同样 `dpkg-deb -x`。全程不需要 sudo。
- 交叉编译 macOS 时 `use_thin_lto` 必须关闭，见 L25。
- 链接 V8 是 ThinLTO，峰值内存约 10 GB；本机 11 GB，
  `--thinlto-jobs=all` 会拖死整机。构建脚本已固定链接阶段 `-j2`。
- 校验多平台工具链用 `HV8_GN_ONLY=1`，让真实构建脚本在 `gn gen` 后退出；
  几秒钟就能发现 sysroot / SDK 路径错误，而不是等一小时。
- 生成脚本不要靠外部 `sed` 注入参数：占位符一旦被 shell 替换掉就**静默失效**，
  而症状只是「某个平台的参数丢了」。
- 无捕获默认值的 lambda 里**不能隐式捕获**变量；自引用 lambda 还会造成引用环，
  重复定时器应交由 EventLoop 自己重排，不要用自捕获回调。
