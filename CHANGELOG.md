## [Unreleased]

### 定位变更：纯净 V8 + 最小 Web API 面 + 真实计算后端

这一轮把项目从「尽量多的 Web API 形状」改成「只保留会算的东西」。

#### 新增：真实 2D 光栅后端（`core/source/raster.{h,cc}`）

- 扫描线光栅器：水平覆盖精确、垂直 4x 超采样，`nonzero` 与 `evenodd` 两种填充规则。
- 真实描边：dash 算法沿弧长走 pattern，butt/round/square 端帽，miter/round/bevel 连接。
- 线性与径向渐变，逐像素按 stop 插值。
- 直通 alpha 合成：`source-over` / `copy` / `destination-out` / `lighter`。
- `getImageData` / `putImageData` 精确；`drawImage` 支持裁剪与缩放。
- `isPointInPath` / `isPointInStroke` 复用同一个光栅器，因此不会与像素矛盾。
- `toDataURL` 走真 zlib deflate（真 CRC32/Adler-32），PNG 尺寸诚实。

#### 变更：canvas 从桩变成会算

- `fillRect` / `fill` / `stroke` / 渐变 / 变换 / `save`-`restore` 全部真正影响像素。
- 赋值 `canvas.width` / `height` 会重置画面，即使赋的是同一个数（规范语义）。
- `getContext("webgl"|"webgl2")` 返回 `null`；`WebGLRenderingContext` 不再存在。

#### 变更：`matchMedia` 从常量变成求值

- 按真实 viewport 求值 `width`/`height`/`min-`/`max-`/`aspect-ratio`/`orientation`，
  支持 `not` / `and` / `only` / 逗号分隔的备选查询。
- 返回真正的 `MediaQueryList` 实例；未知 feature 返回 `false`（规范定义）。
- `devicePixelRatio` 由真实状态给出，不再是 0。

#### 删除：只回形状、不做计算的表面

- WebIDL 接口从 363 条降到 128 条。
- 整个 SVG 家族、CSS Typed OM、USB/HID/Serial、观察者、CSSOM、
  `performance.getEntries*`、`navigator.{permissions,geolocation,mediaDevices,
  clipboard,storage,locks,wakeLock,serviceWorker}`、`SharedWorker`、
  `RTCPeerConnection`、`ServiceWorkerRegistration`、`navigator.gpu`、
  `getComputedStyle`、`WebAssembly.{compileStreaming,instantiateStreaming}`。
- `js/bootstrap.js` 从 707 KB 降到 572 KB；删掉的每一个都满足不了「会算 / 纯状态 /
  纯结构」三条中的任何一条。

#### 测试

- 新增 `tests/test_canvas_raster.py`（23 项）：像素、渐变、描边、虚线、变换、
  命中测试一致性、PNG 结构与体积、canvas 状态机。
- `TestBomCompleteness` 换成 `TestSurfaceIsMinimal`：断言**缺失**，
  防止以后有人把伪造面加回来。
- 总计 503 行为测试 + 25 门禁，全绿。

# Changelog

All notable changes to hv8 are recorded here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the project
adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

Two conventions shape every entry below:

- **Measured, not assumed.** Chrome 149 is installed on the development host, so
  reference values are read from it with `--headless --dump-dom` rather than
  recalled. Several entries record a change that was *reverted* because the
  measurement contradicted the assumption.
- **Deliberate absence.** An interface that would need a GPU, an audio pipeline,
  a codec, a network stack or a device is left out rather than stubbed with
  fabricated data. A stub returning invented values is a worse tell than a
  missing member, because it can be caught by cross-checking.

---

## [Unreleased]

Tag: none yet. The theme is the difference between *reporting* a browser surface
and *answering the same probes* the surface is measured with. Every value below
was read from Chrome 151 on this machine with `--headless --dump-dom`; several
entries record a fix that contradicted an earlier assumption of this codebase.

### Fixed — instance shapes

Chrome keeps interface state in internal slots, so `Object.getOwnPropertyNames`
on a freshly constructed instance is `[]`. This host wrote the state as own
properties, and the names spelled out the embedding layer.

- `Headers`, `URLSearchParams`, `Request`, `Response`, `XMLHttpRequest`,
  `MediaQueryList`, `TextDecoderStream`, `TextEncoderStream`,
  `TransformStream` and `WebSocket` moved their state to a `WeakMap`. Counts went
  from 1–17 own names to 0.
- `PromiseRejectionEvent` kept `_promise` and `_reason` on the instance; they now
  live beside the event state.
- `DOMException` built itself from `Error.call` and copied `message`, `name` and
  `stack` onto the instance. It now stores its three fields in a `WeakMap` and
  exposes `code`, `name` and `message` as enumerable prototype accessors, with the
  25 legacy constants on the prototype in spec order — 28 enumerable names, as
  Chrome reports.

### Fixed — prototype members were invisible

Web IDL makes every own member of an interface prototype enumerable; only
`constructor` is not. Four separate helpers in this file defaulted to
`enumerable: false`, so `Object.keys(Ctor.prototype)` under-reported.

- Measured across all 917 interface prototypes Chrome exposes: **zero** report a
  non-enumerable member. This host had 117 such prototypes before the pass.
- The helpers in `js/bootstrap.js` now install enumerable members, and a final
  sweep makes any remaining one enumerable so the class of defect cannot recur.
- `Storage.prototype` key order corrected to `length,clear,getItem,key,
  removeItem,setItem`.

### Fixed — Web Storage named properties

`localStorage` was a method bag: `localStorage.a = 'x'` created an expando that
`getItem` never saw, `'a' in localStorage` was false, and `Object.keys` was
empty. Web Storage is a named-property object, and V8 is the only place that can
express it, so `host.cc` gained a `NamedPropertyHandlerConfiguration`
(getter/setter/query/deleter/enumerator) over the existing `Items` store.

Measured on Chrome, now matched: key order follows insertion, direct assignment
stores an item, `in` answers true, `delete` removes the item, and `for...in`
lists the keys before the interface members.

### Fixed — constructors

- `Object.getPrototypeOf(Element) === Node` and the rest of the constructor
  hierarchy were false: `FunctionTemplate::Inherit()` links instance prototypes
  only. A third bootstrap pass now sets each constructor's `[[Prototype]]`, so
  `Node.ELEMENT_NODE` is visible from every descendant, as in Chrome.
- IDL constants were installed on the **instance** template, which put a dozen
  constants on every element and left the constructor empty — exactly backwards.
  They are now non-writable, enumerable, non-configurable properties of both the
  prototype and the constructor, and numeric values emit as numbers rather than
  strings (`typeof Node.ELEMENT_NODE` was `"string"`).
- `Node` carried 4 of Chrome's 18 constants; the other 14 were added.
- `Object.getPrototypeOf(window)` is now `Window.prototype`, that prototype's own
  members are exactly `TEMPORARY`, `PERSISTENT` and `constructor`, `new Window()`
  throws, and `Window`'s own `[[Prototype]]` is `EventTarget`.
- The live singleton's prototype identity now matches:
  `Object.getPrototypeOf(navigator) === Navigator.prototype` and the same for
  `screen`, `history`, `localStorage`, `performance` and `location`. The repair
  assigns the constructor's `prototype` rather than re-parenting the object,
  because the C++ accessors need the receiver's internal brand field and a plain
  re-parent made `navigator.userAgent` throw `Illegal invocation`.

### Fixed — document

- `document.nodeType` and `document.nodeName` were `undefined`: the live document
  prototype carried neither, and `Node.prototype`'s copies brand-check the
  receiver. They now answer `9` and `"#document"`.
- `document.body` and `document.documentElement` reported `HTMLElement` while
  `createElement` reported `HTMLBodyElement`/`HTMLHtmlElement` — the tree was
  built before the interfaces were installed. Two paths to one fact disagreeing
  is a stronger tell than either being wrong, so the tree is rebuilt with the
  final prototypes.
- The live document's prototype chain is now
  `HTMLDocument > Document > Node > EventTarget > Object`.

### Fixed — viewport

`innerWidth`, `innerHeight`, `outerWidth`, `outerHeight`, `screenX/Y` and
`scrollX/Y` were getter-only numeric constants, so a write vanished.
`Object.getOwnPropertyDescriptor(window,'innerWidth').set` is a function in Chrome
and the write changes the next read; all nine are now writable accessors.

### Fixed — crashes and silent failures

- `AbortSignal.timeout()` contained
  `__hv8EvGet(s, '_aborted') = false`. That parses as a call-expression
  assignment and throws `ReferenceError` only when the function runs, so the
  timer callback died before it could abort the signal and a `fetch` holding it
  could never be cancelled. Both assignments go through the setter now.
- `navigator.__hv8_geolocation` was a real member of
  `Navigator.prototype` — the cheapest possible probe, and it named the layer.
  The hook moved onto the Symbol-keyed host bag.
- The host bag was frozen inside the fetch fragment, so a later fragment's
  `defineProperty` was silently rejected. The seal moved to the end of the file.
- The final `toString` mask pass ran before the fragments that define
  `FormData`, `Blob`, `File`, `FileList`, `BarProp` and the stream classes, so 28
  of their members still rendered their own source. It now runs last: **1** leak
  remains, and it is the probe's own helper.

### Added — measured BOM gaps

Each was a `typeof` mismatch on a global Chrome exposes. They are shape plus an
honest rejection, never fabricated data, per `docs/FINGERPRINT.md`:

- `WebAssembly.compileStreaming` / `instantiateStreaming`
- `SharedWorker`, `ServiceWorkerRegistration`, `RTCPeerConnection`
- `navigator.gpu` (`GPU.prototype`: `wgslLanguageFeatures`,
  `getPreferredCanvasFormat`, `requestAdapter`)
- `@toStringTag` on all fourteen stream interfaces, so
  `Object.prototype.toString.call(new ReadableStream())` answers
  `[object ReadableStream]`.
- `Request`/`Response` now derive the implicit `Content-Type` from a body, per the
  Fetch standard: `text/plain;charset=UTF-8` and
  `application/x-www-form-urlencoded;charset=UTF-8`.
- `crypto.getRandomValues`/`randomUUID`/`subtle` moved from the instance to
  `Crypto.prototype`, with the twelve operations on `SubtleCrypto.prototype`.

### Added — tooling and tests

- `tools/rebuild-linux.sh`: one command to regenerate the embedded bootstrap
  header, sync the core sources, regenerate the ninja files and relink. The full
  `tools/build-core-linux-x86_64.sh` pipeline re-appends its GN block to
  `args.gn` on every run, which duplicates keys and then fails GN validation.
- `tests/test_fidelity.py`: 82 tests pinning every value above, including one
  that walks all 526 interface prototypes this host exposes and asserts the
  enumerability rule holds for all of them.

### Verified

| Gate | Result |
|---|---|
| Tests | 396 passed, 1 skipped (was 314) |
| G2 concurrency | 12 threads × 10k evals, 0 errors |
| G3 memory | plateau over 800 session cycles |
| G4 stability | 5/5 hostile cases catchable, process alive |
| G5 consistency | green |
| C smoke | 149 checks, 0 failures |
| Interface prototypes with a non-enumerable member | 0 (was 117) |
| Instances listing own properties | 0 beyond the two Chrome also reports |
| Members rendering their own source | 0 (was 28) |

### Performance — measured, in the C++ layer

Every number is this machine, one process, warm.

| Operation | Before | After |
|---|---|---|
| `hv8_session_eval("1")` | 400 µs | **150 µs** |
| `navigator.userAgent` ×200k | 48.3 ms | **19.4 ms** |
| `navigator.platform` ×200k | 30.1 ms | **20.1 ms** |
| 120 session create/destroy cycles | +104 KB each, no plateau | **+0 MB after the first 20** |

- **The watchdog thread was per call.** `Watchdog::Start` created a
  `std::thread` and `Stop` joined it, i.e. pthread_create + pthread_join around
  every eval. Measured against `timeout_ms = 0`: 400 µs vs 126 µs. The 275 µs
  difference *was* the thread. It now lives for the session and is driven by a
  generation counter, so a late wake-up cannot terminate a call that already
  returned.
- **Two races this refactor introduced, and both were real.**
  `fired_` was cleared in `Stop()` instead of `Arm()`, so one timeout made every
  later eval report `TimeoutError` without running: measured, and it poisoned the
  session permanently. And `TerminateExecution` was issued after unlocking, so a
  preempted worker could land it in the *next* eval. Issuing it under the lock
  costs nothing — neither `Arm()` nor `Stop()` runs while a script executes.
- **Heap exhaustion claimed to be a timeout**, and left the isolate terminating.
  `NearHeapLimitCallback` now records the reason in the session (isolate data
  slot 2, since slot 0 is the interface registry — writing a session pointer there
  made the bootstrap die with `CanvasRenderingContext2D is not defined` followed by
  SIGTRAP). The eval path reports `HV8_OUT_OF_MEMORY` → Python `MemoryError`, and
  **always** cancels the pending termination on every exit path.
- **Constant strings were rebuilt per read.** They are now a fixed array of
  per-context `Global` handles indexed by an enum. An object keyed by an
  internalized string was tried first and measured *slower* than the original
  (37 ms vs 30 ms) because `Str()` hashes on every read.
- **`-Wexit-time-destructors` is an error** in this build, so the identity
  helpers return literals and a `call_once`-filled `char` buffer rather than a
  function-local `std::string`.

### Performance — tried, measured, reverted: the bootstrap code cache

`new_session()` costs 74 ms, and 630 KB of that is re-parsing and re-compiling
`js/bootstrap.js` for every context. `ScriptCompiler::CachedData` is the API for
exactly this and was implemented in full. It does not work here, in either form:

- `kConsumeCodeCache` with a **null** `CachedData` is not "compile normally".
  V8 dereferences the missing blob inside `CompileUnboundInternal` and the first
  `new_session()` dies with SIGSEGV — and the first context is precisely the one
  with no cache, because producing it is its job. The option must match the state.
- Consuming a blob that *was* produced here works for one context and then
  **SIGTRAPs during the next session's teardown**, inside
  `BoundedPageAllocator::FreePages` ← `CodeSpace::~CodeSpace`: the blob describes
  code pages owned by the isolate that produced it, so replaying it in a second
  isolate frees pages it never allocated.

A per-isolate cache would be correct and pointless — one context per isolate is
the common case. Reverted, with the measurement recorded at the call site so the
next attempt starts from it.

### Added — the C++ layer, measured against Chrome

- **24 pure-data interfaces**, each measured on Chrome 151 first. These compute a
  value rather than needing a backend, which is the line `docs/FINGERPRINT.md`
  draws: `NodeFilter`, `TreeWalker`, `NodeIterator`, `XMLSerializer`,
  `XPathEvaluator`, `XPathExpression`, `XPathResult`, `DOMError`,
  `DOMRectReadOnly`, `DOMPointReadOnly`, `DOMQuad`, `DOMMatrixReadOnly`,
  `Path2D`, `Plugin`, `PluginArray`, `MimeType`, `MimeTypeArray`,
  `MediaList`, `ValidityState`, `ResizeObserverSize`, `ResizeObserverEntry`,
  `MutationRecord`, `IntersectionObserverEntry`, `XMLDocument`.
  Member lists and their order are copied from the measurement, not the spec text —
  Chrome lists `XPathResult`'s constants after its attributes.
- `{"XMLDocument", "Document", ...}` was **fatal** and is documented in place:
  `FunctionTemplate::Inherit()` on an already-instantiated template raises
  "FunctionTemplate already instantiated", which is a SIGTRAP. Pass 3 links the
  constructor `[[Prototype]]` instead.

### Added — the extension point for page code

Everything in `js/bootstrap.js` exists to answer the probes a detector runs.
Behaviour specific to one site belongs in a separate script, and that script needs
a supported place to attach. `__hv8hook` / `__hv8patch` / `__hv8install` — reached
through the host bag's `ext` object — are that place.

The contract that makes it useful rather than dangerous: **a replacement installed
through these helpers keeps the original function's `name`, `length` and
`toString` output.** A hand-written wrapper loses all three, and
`Function.prototype.toString` returning source is the single most common
detection in use.

Two design errors were found and fixed while building it:

- The helpers defined an own `toString` on the replacement. **That does nothing on
  this host**: `Function.prototype.toString` is native and consults a registration
  set, so the patched getter still rendered its own source verbatim. It now
  registers through `maskAdd`, the same leaf the L1 layer uses.
- `patch` looked only at the target's own descriptor. Every interface member
  lives on the prototype, so patching `navigator.userAgent` fell through to the
  data-property branch and **turned the getter into an own function on the
  instance** — `userAgent` returned the wrapper, and
  `getOwnPropertyNames(navigator)` stopped being empty. It now searches the chain
  and installs where the member actually lives.
- Three string-keyed `__hv8*` globals was the first shape; the existing
  internal-property test caught it immediately and was right to. The API now lives
  in the host bag's `ext` object, which the host pre-creates because the bag itself
  is frozen — a post-freeze `defineProperty` is silently rejected, which is why the
  feature was briefly unreachable with nothing throwing.

### Fixed — a regression this pass introduced and then removed

Re-parenting the live `document` onto `Document.prototype` produced the right
prototype chain and **broke 21 of 46 members**: the IDL table's C++ accessors
brand-check the receiver through an internal field, and the live document has
none — `characterSet`, `compatMode`, `forms`, `images`, `links`, `activeElement`,
`contentType`, `domain` and 13 more all threw `Illegal invocation`, as did every
brand-checked `Node` method. A member that throws is a louder tell than a missing
one. The chain is now built from shadow prototypes whose members answer from state,
which gives both `HTMLDocument > Document > Node > EventTarget > Object` and
working accessors — verified by a probe that reads every accessor on every live
host object and requires zero throws.

### Verified

| Gate | Result |
|---|---|
| Tests | 435 passed, 1 skipped (was 396) |
| G2/G3/G4/G5 | 8 passed |
| C smoke | 149 checks, 0 failures |
| Interface prototypes with a non-enumerable member | 0 (548 protos audited) |
| Live-object accessors that throw | **0** of 347 |
| Members rendering their own source | 0 |
| Symbols on `window` | 1 (Chrome has 0; unchanged, and the extension API added none) |
| RSS over 120 session cycles | flat at 45 MB |

### Added — the Python binding now has a live object model (ABI v6)

The binding could run a script and read the JSON of its result. That covers a
fraction of what an embedder needs: **a function cannot be expressed in JSON, an
identity cannot be expressed at all, and re-evaluating a string expression per
access re-runs side effects.** The reference for the API shape is PyMiniRacer,
which is what an embedder is likely to have been written against.

**C ABI v6: value handles.** `hv8_session_eval_value` returns a handle to the
completion value; `hv8_value_get/set/delete/call/length/push/splice/await` drive
it. A scalar is read out immediately through `hv8_value_as_*` and released; an
object, array, function, promise or symbol is held open by the handle. Lifetime
rules the binding depends on, all enforced:

- A handle belongs to one session. Using it with another is
  `HV8_INVALID_ARGUMENT`, not a dereference — a stale handle is a
  use-after-free on a `v8::Global`, i.e. a crash inside V8 with no useful stack.
- Every handle is freed exactly once. Sessions track theirs, so teardown frees
  what a caller leaked instead of leaving a pointer into a dead isolate.
- `hv8_value_free` after the session is closed is safe: the isolate check
  precedes the post, because posting to a queue whose thread has stopped is a
  hang or a crash.

**Threading, and the trap in it.** Every entry point funnels through
`RunOnThreadSync`. But a host callback *also* runs on that thread, and one that
called `hv8_value_get` would post a task and wait for the thread waiting for it:
an instant deadlock with no error. `CallOnSession` checks
`OnSessionThread` first and runs inline. PyMiniRacer draws the same distinction
(`are_we_running_on_the_mini_racer_event_loop`) for the same reason.

**A watchdog bug this exposed.** The watchdog is a per-session thread but a
per-*call* budget, and only `hv8_session_eval` armed it. Every script run
through `eval_value` — the whole live-proxy path — was **unbounded**: measured,
`MiniRacer.eval("while(true){}")` with a 200 ms budget never returned at all.
`eval_value` now brackets itself with `ArmWatchdog`/`DisarmWatchdog` and
honours `WatchdogFired` even when the script finished on its own.

**The Python surface**, in PyMiniRacer's shape so an embedder can move by
changing the import:

```python
mr = hv8.MiniRacer(heap_limit_mb=128, timeout_ms=5000)
mr.eval("1+1")                      # 2, a Python scalar
mr.execute("({x:1, y:[1,2,3]})")    # {'x': 1, 'y': [1, 2, 3]}, detached
mr.call("(function(a,b){return a+b})", 2, 3)   # 5

obj = mr.eval("({a:1, f:function(x){return x*2}, self:null})")
obj["a"]                            # 1, live
obj["a"] = 2                        # writes into the object the page holds
obj["f"](21)                        # 42, the closure survives
obj.keys()                          # own keys only
"a" in obj                          # presence, not a read
```

- `JSUndefined` is a distinct singleton from `None`: conflating them is the
  most common source of wrong answers in a JS bridge, and a page branching on
  `x === undefined` must not be handed a value Python then treats as null.
- A container comes back as a **live proxy**, never a copy, so identity and
  mutation are preserved: `o.self = o` round-trips, and `arr.append(x)` is
  observed by the page. `execute()` is the snapshot path for callers who want
  a detached graph.
- `JSArray` is a mutable sequence; `JSFunction` is callable and accepts
  `this=`; `JSPromise.get()` blocks until settlement.
- `heap_stats()`, `low_memory_notification()`, `set_hard/soft_memory_limit()`,
  `was_hard/soft_memory_limit_reached()`, `value_count()`, `v8_version()`.

**Where this deliberately differs from PyMiniRacer**, with the reason recorded at
each site: no asyncio event-loop thread, because hv8 gives every session its own
thread and isolate and a call from Python can block safely, so a timeout is the
session watchdog rather than `asyncio.wait_for`. `eval_cancelable` and
`wrap_py_function` are therefore absent; the former has no cancellation to
delegate to and the latter needs the callback surface the ABI now has but the
Python layer does not yet expose.

**A stale-tree trap worth naming.** `build/python/hv8/__init__.py` was three
months old while the extension beside it was current — nothing ever refreshed the
package's Python files. A stale `__init__` is worse than a missing one: it
imports cleanly and then lacks whatever the new extension exports, which reads as
"the binding is broken". The build script now syncs them.

**Also fixed:** the extension build needed the Chromium toolchain's `clang++`
(`cc1plus` is absent from this machine's `g++`), and the smoke binary had to be
relinked against ABI v6.

### Verified

| Gate | Result |
|---|---|
| Tests | 463 passed, 1 skipped (was 435) |
| G2–G5 | 8 passed |
| C smoke | 149 checks, 0 failures |
| ABI | v6, 29 exported `hv8_*` symbols in all three tables |

### Added — concurrency: thread pool, process pool, coroutines

A session is not cheap and not shareable for throughput. Both facts decide the
design, and both were measured rather than assumed:

| Measurement | Value |
|---|---|
| Session create | 54–77 ms, ~5 MB |
| — of which bootstrap **compile** | 15 ms |
| — of which bootstrap **execute** | 35–42 ms |
| A tiny eval | ~150 µs |
| Parallel speedup, 4 sessions on 8 cores | 2.0–2.3× |

So the create-to-task ratio is roughly 400:1 for a small task. **Reuse is not an
optimisation here, it is the difference between usable and not**: a 40-task
workload costs 2800 ms with per-task sessions and **12 ms** through the pool —
226×.

- `ThreadPool` — N sessions on N threads, one process. Tasks take a `Session`
  and may pass live values, because everything is in one interpreter. The GIL is
  not the limit it looks like: the binding releases it around every eval, so
  JavaScript really runs in parallel. Sessions are created lazily, so a pool
  configured for 32 workers that sees 4 concurrent tasks pays for 4, and they are
  recycled after `recycle_after` uses or when the heap passes `max_heap_mb` —
  a pool that never recycles is a leak with extra steps.
- `CoroutineRunner` — asyncio-friendly. Every eval is offloaded to a pool
  thread, so a 30 ms script does not stall the loop; a test asserts that a ticker
  coroutine keeps making progress *while* a script runs. It deliberately does not
  make one session concurrent — one session serialises by design.
- `ProcessPool` — N interpreters, for isolation or to escape the GIL. A task is
  a string, not a closure: a live handle cannot cross a process boundary.

**Why `ProcessPool` uses spawn, not fork.** V8 builds a platform with a worker
thread pool at first use, and `fork()` copies the process *without* those
threads. A child that then touches V8 dies: measured as `BrokenProcessPool` on
the first task. A bare `multiprocessing.Process` survived in a minimal probe
because the parent had not yet started V8's pool — a timing accident, not a
guarantee. `spawn` costs a per-task runtime build, which is why the docs say to
prefer `map` and to use this backend only when isolation is worth it.

### Performance — one traversal instead of three

The bootstrap ran **three separate sweeps over every global constructor's
prototype chain**: two mask passes and one enumerability pass. Measured on a
94-fragment split of `js/bootstrap.js`, the two mask passes alone were 10.7 ms
and 9.8 ms of a 72 ms bootstrap.

They ask two questions of the same descriptors, so one traversal now answers
both. This is not only faster: it makes the two answers impossible to drift,
because a member seen by one pass is seen by the other by construction rather
than by a later sweep remembering to revisit it.

**A measurement correction worth recording.** The first instrumentation put the
"bootstrap" timer in the wrong place and reported the phase as 3–7 ms. It is
actually **50–67 ms**, and the split inside it is compile 15 ms / execute 35–42 ms.
That changes the conclusion: a code cache could recover at most 15 ms, so the
earlier decision to abandon it was right for a better reason than the one
recorded. The instrumentation was removed after measuring; none of it ships.

### Audited — memory, with plateau as the criterion

A leak test that checks "the process did not crash" passes on a real leak. Each
path below is measured over batches after a warmup, and the criterion is a
**plateau**: a leak is monotone growth, allocator noise is not.

| Path | Steady-state |
|---|---|
| Session create/destroy | +1.16 KiB/cycle (noise) |
| Handle create + release | **+0.00 KiB/cycle** |
| Handle dropped to the GC | +0.08 KiB/cycle |
| MiniRacer proxy create/mutate/drop | +0.04 KiB/cycle |
| Throwing eval | **+0.00 KiB/cycle** |
| Timed-out eval | negative (no growth) |
| Threads across 40 sessions | flat at 8 |

Two numbers that looked like leaks were not, and both are now recorded so the
next reader does not re-litigate them: the first 20 sessions cost 27 KiB/cycle
(one-time V8 platform and ICU allocation), and the thread count rose 8 → 9 once
(V8's pool starts lazily). Neither is monotone.

### Verified

| Gate | Result |
|---|---|
| Tests | 463 passed, 1 skipped |
| Gates (G2–G5 + concurrency + leak) | **25 passed** (was 8) |
| C smoke | 149 checks, 0 failures |
| Pool throughput vs per-task | 226× |
| 400 pooled tasks, 4 workers | +14 MB, flat |

### Fixed — member ORDER, which a set comparison misses

`getOwnPropertyNames` is insertion-ordered, so the sequence in which members are
defined IS the sequence a probe reads. Two surfaces had the right names in the
wrong order and one was missing two names entirely.

- `XMLHttpRequest.prototype`: 24 names against Chrome's 26, wrong order,
  `setAttributionReporting` and `setPrivateToken` absent. Grouping by kind — all
  accessors, then all constants, then all operations — is what produced that;
  Chrome interleaves them and puts the constants in the middle. **Reordering in
  place does not work**: a Web IDL constant is non-configurable, so
  `delete xhrProto.UNSENT` throws `Cannot delete property 'UNSENT'`. The
  prototype is rebuilt from saved descriptors into a fresh object, which is the
  only way to place a non-configurable member anywhere other than last. Members
  this file defines that Chrome does not have are appended rather than dropped:
  losing one silently would trade a fidelity bug for a different one.
- `Crypto.prototype`: the block that relocated `getRandomValues` and
  `randomUUID` off the instance installed both operations and then `subtle`,
  giving `getRandomValues,randomUUID,subtle` where Chrome reports
  `getRandomValues,subtle,randomUUID`. Same set, different sequence.

Both are now byte-identical to Chrome including order, and the constants check
asserts the descriptor flags survived the rebuild — a rebuilt constant that lost
its flags would be a worse bug than the order it fixed.

### Known gaps, unchanged and deliberate

434 interfaces still need a real backend (WebGPU, WebXR, WebRTC, USB, HID,
MIDI, Payment, Speech, WebCodecs, Web Audio) and stay absent or shape-only. The
exceptions now present (`RTCPeerConnection`, `SharedWorker`,
`ServiceWorkerRegistration`) refuse honestly rather than inventing a connection.

---

## [0.1.1] — 2026-10-25

Tag: `v0.1.1` at commit `09f48d3`.

Sixteen commits since `v0.1.0` (52b0f2c). The theme is the difference between
*having* a Web API and *being indistinguishable* from a browser that has it. The
global surface grew from 331 interfaces to 621, and every probe a fingerprinting
script can run in one line was driven to zero.

### Added

**The Web IDL surface (149 → 621 global interfaces)**

The C++ IDL table became the primary implementation path, because a table row is
a `FunctionTemplate`: it renders as `[native code]` and its instances carry no
own properties, with no masking layer involved.

- 70 SVG interfaces with **writable attributes**. Two kinds were added to the
  table to make that possible: `PropKind::kAttribute` (a prototype accessor with
  a setter) and `RetKind::kStored` (a value in a per-instance side table). The
  side table is a V8 `Private`, not an own property and not a `Global` map — an
  own property would appear in `getOwnPropertyNames(instance)`, and a Global map
  keyed by the object would keep it alive.
- 47 HTML element interfaces as a data table, then the tag→interface map
  completed so all 119 tags report the same `constructor.name` as Chrome.
- 27 CSS Typed OM classes, the remaining CSSOM rule types, and the `Animation`
  hierarchy that `CSSAnimation` and `CSSTransition` extend.
- 33 event types whose payload is an init dictionary, plus 25 more that carry
  only an event-init struct.
- 14 Performance timing interfaces, all derived from `PerformanceEntry`.
- 40 device, credential and sensor interfaces, plus the five `navigator` entry
  points that were still `undefined` (`credentials`, `storageBuckets`, `usb`,
  `serial`, `hid`).
- The WHATWG Streams classes, with a deliberate split: **shape in C++, state
  machine in JavaScript**. `interface_factory` gained a per-interface
  constructor hook so the native constructor stays native while the L1 layer
  attaches the queue, the lock and the close state.

**Window surface**

- 122 `on*` handler slots, 10 metrics and 26 functions declared on the global
  template, in window scope only. `scrollTo` writes `HostState` and `scrollX`
  reads it back, so the pair round-trips instead of returning a constant.
- `atob` and `btoa` implemented rather than stubbed: their output is checkable
  byte for byte.

**Tooling**

- `docs/` records the CI milestones, the artifact distribution plan and the L1
  host layer.
- The throwaway verification scripts became a real test suite.

### Changed

- **`document.createElement` maps every tag.** The table carried 17 entries, so
  106 of 123 tags fell back to `HTMLElement`. The replacement was measured, and
  the measurement corrected the assumption: 41 of those tags *do* resolve to
  `HTMLElement` in Chrome, so the table was 61 short, not 106.
- **Singleton shapes aligned with Chrome.** `document instanceof Document` was
  false; `Object.prototype.toString.call(document)` answered
  `[object Object]`; `localStorage`, `sessionStorage` and `performance`
  carried 6, 6 and 14 own properties where Chrome reports none.
- **`location` was deliberately *not* relocated** to a prototype: Chrome lists
  16 own members on the instance, so moving them would have moved the surface
  away from the reference. They were pulled back down onto the instance instead,
  which also closed the `port`/`username`/`password`/`ancestorOrigins` gap.
- **`setTimeout` was deliberately left enumerable**: Chrome reports it
  `enumerable: true`, so the template default was already correct.
- Interface constructors are installed `DontEnum`, as Chrome reports them. They
  had been installed with `Set()`, which defaults to enumerable and put all 340
  names into `for (var k in window)`.

### Fixed

**Detectability**

- `Function.prototype.toString` is replaced by a C++ `FunctionTemplate`, so its
  own `toString()` is `[native code]` too — a JS patch would have hidden 105
  globals and introduced one louder tell. The mask set is a V8 `Set` in the
  context embedder data, and unmasked functions fall through to the builtin, so
  a page's own functions still stringify normally.
- A whitelist is always one snippet behind: measured across the whole prototype
  graph, **789 distinct `interface.member` pairs** still rendered their source,
  including every accessor a snippet installed on an interface it did not own.
  Two mechanisms closed it — a source-marker backstop in `host.cc`, and a final
  pass in `bootstrap.js` that walks every window constructor's prototype chain.
- Host hooks and L1 helpers live in **one** object reachable only through a
  single Symbol with an empty description, frozen so a page cannot swap a leaf
  for its own function. The global object carries exactly one Symbol, not three:
  `getOwnPropertySymbols(window)` is itself a probe.
- Instance state for the Event family, `Range`, the three observers,
  `AbortSignal`, `XMLHttpRequest` and `WebSocket` moved to `WeakMap`. 13 classes
  carrying ~100 `_xxx` own fields became 0.

**G3 — memory plateau**

- Creating and destroying sessions grew RSS without bound: 20 MB at start,
  104 MB after 800 sessions, about 104 KB each, no plateau. The cause was a
  function that existed and was never called — `DestroyRegistryForIsolate` had a
  complete implementation and a header declaration, and nothing in the teardown
  path invoked it. Each session's registry holds one `v8::Global` per interface,
  so every closed session leaked all of them. RSS now plateaus at ~41 MB.
- Confirmed as pre-existing rather than introduced here: the same measurement
  was run against `01bd6d0` with the changes reverted, and it grew 21 MB → 104 MB
  in the same shape.

**G4 — heap exhaustion**

- `var a=[]; for(var i=0;i<1e7;i++) a.push({x:i})` reached
  `Fatal JavaScript out of memory: CALL_AND_RETRY_LAST` and **aborted the whole
  process**, taking every other session with it. The watchdog cannot help — an
  OOM is not an exception and never returns to the embedder — and
  `SetOOMErrorHandler` runs too late. `NearHeapLimitCallback` is the hook that
  fires while there is still room; two details were found by measurement:
  returning the unchanged limit lets V8 continue into its last-resort GC and
  abort anyway, and the callback must be a named function because
  `RemoveNearHeapLimitCallback` matches on the pointer.
- All five hostile cases now fail as catchable errors with the process alive:
  infinite loop and heap spray as `TimeoutError`, allocation storm as
  `TimeoutError` in 1.05 s, deep recursion and stack overflow as
  `RuntimeError`.

**Crashes found by the new surface**

- Every `new_session(worker=True)` aborted with SIGTRAP once the window surface
  was added: the handlers write through `info.This()` and a worker global does
  not have the names they expect. The surface is now window-scope only.
- `__hv8MakeDOMStringList` and `__hv8CtorHooks` were reachable as own properties
  of window — exactly the probe the same release had removed. The hooks registry
  now travels under a V8 `Private`, read by `interface_factory` through
  `Private::ForApi` with the same key.

### Verified

| Gate | Result |
|---|---|
| Tests | 321 passed, 1 skipped |
| G2 concurrency | 12 threads × 10k = 120,000 evals, 0 errors, 8,489 eval/s |
| G3 memory | plateau at ~41 MB over 800 session cycles |
| G4 stability | 5/5 hostile cases catchable, process alive |
| Leaky prototypes | 0 |
| Instances with `_`-props | 0 |
| Members rendering source | 0 (was 789) |
| `for (var k in window)` | 224 of Chrome's 241 |

### Known gaps

- 434 interfaces need a real backend (WebGPU, WebXR, WebRTC, USB, HID, MIDI,
  Payment, Speech, WebCodecs, Web Audio) and are absent by design.
- `navigator.gpu` is the only remaining `undefined` BOM item.
- 17 window members are deliberately absent: Chromium-only extensions
  (`chrome`, `crashReport`, `fence`, `launchQueue`, `sharedStorage`,
  `documentPictureInPicture`, `viewport`, `when`, `styleMedia`) whose presence
  would be a fingerprint in the other direction, three file pickers that need a
  dialog, and four that need a backend.

### Tests corrected

One test asserted the opposite of the reference:
`test_globals_are_not_enumerable` required `fetch` to be absent from
`Object.keys(window)`, which Chrome contradicts. It is replaced by two tests
that assert what Chrome actually reports.

---

## [0.1.0] — 2026-10-04

Tag: `v0.1.0` at commit `52b0f2c`.

The first packaged release. Python (nanobind) → `libhv8` (C ABI) → hv8 C++ Core
→ a pristine V8 monolith, with a portable wheel and a CI pipeline that packages
and tests prebuilt Cores. Also the L1 JavaScript host layer, the T1 minimal DOM
stub, the T2 pluggable transport, and the G5 rewrite.
