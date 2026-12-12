# PROJECT STATUS

> 定位：**纯净 V8 + 最小 Web API 面 + 真实计算后端**。
> 文档与代码冲突时，**以代码和门禁为准**，并把文档改对。

## 当前状态

| 项 | 值 |
|---|---|
| 行为测试 | **503 passed** |
| 门禁测试 | **25 passed**（G2 并发 / G3 内存 / G4 稳定性 / G5 一致性）|
| Web IDL 接口 | **128**（原 363）|
| `js/bootstrap.js` | **572 KB**（原 707 KB）|
| `core/source` 自有代码 | host 4044 行 / interfaces 1024 行 / raster 948 行 |
| 计算后端 | BoringSSL · zlib · **自写光栅器** |
| 平台 | linux-x86_64 已构建并验证 |

## 这一轮的变更（定位与代码）

### 1. 新增真实计算后端：canvas 2D 光栅化

`core/source/raster.{h,cc}`，约 950 行，无 Skia、无 ANGLE：

| 能力 | 实现 |
|---|---|
| 填充 | 扫描线，水平覆盖精确 + 垂直 4× 超采样，nonzero/evenodd |
| 描边 | dash 沿弧长走 pattern，三种端帽，三种连接 |
| 渐变 | 线性/径向，逐像素插值 |
| 合成 | source-over / copy / destination-out / lighter |
| 像素 | getImageData / putImageData 精确，drawImage 裁剪+缩放 |
| 命中测试 | 复用同一光栅器，与像素不可能矛盾 |
| PNG | 真 zlib，真 CRC32/Adler-32 |

### 2. 裁剪面：363 → 128 个 IDL 接口

判定标准只有一条：**会算 / 纯状态 / 纯结构**，三者皆非则删除。
删掉的不是「缺口」，而是「形状说能、数字说不能」的壳——它们比缺少该 API 更容易被识破，
而且每个都要维护、要测、要进产物。

完整删除清单与理由见 [FINGERPRINT.md](FINGERPRINT.md) §4。

### 3. 两处从假改成真

| 之前 | 现在 |
|---|---|
| `matchMedia().matches` 恒 false | 按真实 viewport 求值，返回真 `MediaQueryList` |
| canvas 恒全透明 | 真光栅化，像素由路径算出 |

## 面的准入规则（AGENTS.md §1.3）

一个成员留在面上，必须满足其一：

1. **它真的计算** —— 结果由输入决定，可独立核对；
2. **它是纯状态** —— 写入什么就读出什么；
3. **它是纯结构** —— 存在性与形状就是它全部内容。

三条都不满足的**删掉**，不留「能构造、调用即抛」的中间态。

新增成员前先回答它满足哪一条；新增后端必须先证明它属于 §1.4 的四类之一。

## 已知边界（明确，不是缺陷）

| 边界 | 原因 |
|---|---|
| 无 WebGL / WebGPU | 需要驱动；假上下文必然像素恒等 |
| 无文字渲染（`fillText` 不存在） | 需要字形光栅化器 |
| 无图像解码（`Image` 无像素） | 需要解码器 |
| 无 `prefers-*` / `resolution` / `hover` / `pointer` 媒体特性 | 描述设备而非视口，猜测即伪造 |
| 无裁剪、阴影、滤镜 | 需要额外的合成阶段 |

需要完整图形指纹时应当用真实浏览器；hv8 的定位是逻辑与计算的补环境。

---

## 历史里程碑
| # | 里程碑 | 状态 | 出口判据 |
|---|---|---|---|
| **M0** | GN target + linux-x86_64 构建 | ✅ **完成** | hv8.eval(1+1)==2 通过 |
| **A4** | V8 纯净性 + 依赖门禁 | ✅ **完成** | 链接中 0 处 obj/gin、0 处 libbase.a；V8 源码零修改 |
| **A5** | Host 绑定层 | ✅ **完成** | window/document/navigator/location/history/screen/storage/console/crypto/performance |
| **A6** | 反检测核心 | ✅ **完成** | document.all undetectable、window 完整性、LegacyUnforgeable |
| **A7** | C 行为验收测试 | ✅ **完成** | **76 项检查全绿** |
| **M1** | watchdog 超时 + Python 绑定 | ✅ **完成** | **import hv8 可用**，超时抛 TimeoutError |
| **M2** | Worker 作用域 + 跨作用域消息 | ✅ **完成** | 与 Chrome 实测一致；结构化克隆往返成功 |
| **M3** | EventLoop + indexedDB + Notification | ✅ **完成** | 定时器/取消/嵌套钳制经审计后修正并通过（见 docs/AUDIT.md） |
| M4 | Canvas 2D 计算后端 | ✅ **完成** | 扫描线光栅器：真像素、真描边、真渐变、真 PNG；WebGL/音频按决策**不存在** |
| **M5** | 跨平台构建 | ✅ **完成 (6/6)** | 6 平台全部产出，导出符号一致 |
| **M6** | wheel 打包 | ✅ **完成** | **`pip install` 后 `import hv8` 即可用** |
| **M7** | Python 测试套件 | ✅ **完成** | `tools/run-python-tests.sh` |
| **M8** | CI | ✅ **完成** | 结构检查 + 三平台套件，均不构建 V8 |

## M8 完成：CI

AGENTS.md §4 规定 **V8 只在本机 GN 构建，绝不在 CI 构建**，
所以 CI 把 core 当**输入**，不编译它。

### 产物分发：GitHub Release asset

PLAN §6.3 原写「提交进 `core/binaries/`」，但：

| | |
| --- | --- |
| 单平台产物 | 38–43 MB |
| 六平台合计 | **234 MB** |
| 每次重建新增 git 历史 | **~234 MB** |
| GitHub 仓库推荐上限 | 1 GB |
| → 约几次重建后爆 | **约 4 次** |

参考项目能这么做是因为它的产物只有 8.4 MB。**改用 release asset**：
不进 git 历史，压缩后每平台约 15 MB，下载时校验 SHA-256。

### 两个 workflow

| workflow | 触发 | 内容 |
| --- | --- | --- |
| `ci.yml` | 每次 push | **8 项结构检查**，不需要产物 |
| `core.yml` | push / tag | 下载产物 → 跑套件 → 打 wheel → 发布 |

**结构检查**（全部纯静态）：

1. ABI 头与三份导出表一致（12 个符号）
2. 生成的头文件是最新的（版本头 + L1 bootstrap 头）
3. `VERSION` 是 PEP 440 且与头文件一致
4. 各平台构建脚本与其模板一致
5. 无绝对开发者路径
6. 导出门禁不用字面量，从导出表推导
7. 工具脚本可解析
8. CI 调用的工具有可用的 `--help`

**套件任务**（都在 ubuntu runner 上跑）：

| 任务 | 方式 |
| --- | --- |
| linux-x86_64 | 原生 |
| windows-x86_64 | **wine** |
| linux-arm64 | **qemu** |

### 新增工具

| 工具 | 作用 |
| --- | --- |
| `install-core-binaries.py` | 收产物 + 写 manifest（SHA-256/size/ABI/revision/DT_NEEDED）|
| `publish-core-binaries.py` | 打**确定性归档**并上传 release |
| `fetch-core-binaries.py` | 下载并**校验 SHA-256** |

### 实测

**8 项结构检查本地全过**；arm64 与 Windows 从**收集后的产物**（而非构建目录）
跑出 **134 项检查、0 失败**。
## T0 补完：L1 JavaScript 宿主层

PLAN §4 把宿主层分成两层：L2 是 C++，只放 JS 无法表达的东西；
L1 是 `js/bootstrap.js`，放其余全部。

§4.1 的准入规则很严，Event / EventTarget / TextEncoder / URL / AbortSignal
**没有一条满足**：没有熵、没有 IO、没有与 Isolate 绑定的资源，
全是纯算法。所以它们一行 C++ 都不该写。

**实测：55 项对照 Chrome，53 项一致**（另 2 项是我的测试期望写错）。

| 接口 | 覆盖 |
| --- | --- |
| `Event` / `CustomEvent` | 全部原型键、阶段常量、`preventDefault` 语义、`isTrusted` |
| `EventTarget` | 注册/移除/去重/`once`、`dispatchEvent` 返回值、监听器抛异常不阻断后续 |
| `AbortController` / `AbortSignal` | `aborted`、`reason`、`throwIfAborted`、幂等 |
| `TextEncoder` / `TextDecoder` | UTF-8 编解码、代理对、BOM、`fatal` |
| `URL` | 全部组件、默认端口省略、相对解析、`toJSON` |
| `URLSearchParams` | 全部 13 个原型方法、重复键、`size` |
| `atob` / `btoa` | 往返、Latin1 拒绝、非法输入拒绝 |

`window` 也是 `EventTarget`：有 `addEventListener` 且 `window instanceof EventTarget` 为真。

### 嵌入方式

`js/bootstrap.js` 由 `tools/generate-bootstrap-header.sh` 转成 C++ 原始字符串常量，
在 `CreateHostContext` 末尾、任何用户脚本之前求值一次。

**嵌入而非运行时读文件**：wheel 只发一个 `.so`，
缺 `bootstrap.js` 会静默产生没有 `Event` 的环境，那比构建失败危险得多。
## M4 补完：T1 最小 DOM 桩

PLAN §5 的 T1 层要求 `document.{cookie,referrer,readyState,createElement,documentElement}`
与 `Element` 骨架，**不做布局**。现已实现，20 项对照 Chrome 全部一致：

| 项 | Chrome 实测值 |
| --- | --- |
| `Object.keys(document)` | `["location"]` |
| `document.location` 描述符 | `{enumerable:true, configurable:false}` |
| `documentElement` / `body` | `HTML` / `BODY`，`nodeType` 均为 1 |
| `getElementById` 无匹配 | `null`（**不是 TypeError**）|
| `createElement("div")` | `tagName` `DIV`、`nodeType` 1、有 `appendChild` |

**仍是桩，不是浏览器**：没有节点树，`children` 恒为空、查询恒无匹配。
这是刻意的——实现真树等于重写浏览器，违反 AGENTS.md §1。
### G5 一致性自检套件（PLAN §4.4）

G5 防的不是「API 不存在」，而是**同一事实从两条途径读出矛盾**。
检测方通常拿不到「你是假的」这个直接证据，它找的是自相矛盾。

| §4.4 要求的面 | 测试类 |
| --- | --- |
| 1 原型链与描述符 | `TestPrototypeChainConsistency` |
| 2 Object.keys 顺序 | 同上 |
| 3 时间源一致性 | `TestTimeSourceConsistency` |
| 4 timer 嵌套 clamp | `TestTimerNestingClamp` |
| 5 Promise/microtask 时序 | `TestPromiseAndMicrotaskOrdering` |
| 6 Error 消息与栈格式 | `TestErrorFormat` |
| 7 locale/timezone 交叉一致 | `TestLocaleTimezoneConsistency` |

时区断言**不硬编码**：时区是机器相关的，断言的是两条途径互相自洽。
## M7 完成：Python 测试套件

```bash
tools/run-python-tests.sh                 # 行为测试，秒级
tools/run-python-tests.sh --gates         # 加 G2-G5 门禁
HV8_TEST_PYTHON=<venv>/bin/python \
  tools/run-python-tests.sh --installed   # 对已安装 wheel
```

| 文件 | 覆盖 |
| --- | --- |
| `tests/test_host_objects.py` | G1：window 完整性、LegacyUnforgeable、document.all、原型位置、Storage、原生叶子、Math、Intl、indexedDB、Notification |
| `tests/test_worker.py` | Worker 作用域、跨作用域结构化克隆 |
| `tests/test_event_loop.py` | 定时器表面、顺序、取消、嵌套、超时看门狗、生命周期 |
| `tests/test_gates.py` | G2 并发、G3 内存平台期、G4 稳定性 |
| `tests/test_g5_consistency.py` | **G5 一致性自检套件**（PLAN §4.4 的 7 个面，27 项）|
| `tests/test_packaging.py` | G6：扩展与库在包内、RUNPATH 无绝对路径、版本合规、任意目录可导入 |

**实测**：行为测试 210 passed / 0 xfailed；带门禁 210 passed；
对已安装 wheel 211 passed。

**2 个 xfail 已全部关闭**（补完 T1 最小 DOM 桩）：

1. ✅ `Object.keys(document)` 现在返回 `["location"]`，描述符与 Chrome 一致
2. ✅ `document.getElementById` 等查询方法已实现，缺失元素返回 `null` 而非 TypeError

**`build-wheel.sh` 现在会自动验证自己的产物**：
建临时 venv → 装 wheel → 跑完整套件 → 失败则构建失败。
这一步是必要的：四个打包缺陷在源码树下**全部测不出来**。
## M6 完成：wheel 可用

> 下面的 `0.1.0` 是 M6 当时的实际产物，保留原样以记录历史。
> 当前版本见仓库根目录的 `VERSION`（现为 `0.1.1`），
> 0.1.0 到 0.1.1 的全部变更见 `CHANGELOG.md`。

```bash
tools/build-wheel.sh
pip install dist/hv8-0.1.0-cp312-cp312-linux_x86_64.whl
python -c "import hv8; print(hv8.VERSION)"   # 0.1.0
```

**验证方式**：全新 venv + 任意目录 + 不设 `PYTHONPATH`，
14 项功能检查全绿（含 worker 往返、EventLoop 顺序、超时、Intl）。

| 项 | 值 |
| --- | --- |
| wheel | `hv8-0.1.0-cp312-cp312-linux_x86_64.whl` |
| 大小 | 14 MB（内含 `libhv8.so`）|
| RUNPATH | 只有 `$ORIGIN`，无绝对路径 |
| 版本来源 | `VERSION` 文件（C 头与 Python 包共用）|

**打包过程暴露了 4 个真实缺陷**（详见 LESSONS L32）：
RUNPATH 含开发者路径、版本号非 PEP 440、wheel 里没有二进制、
wheel 标签段数错误。每个都「看起来构建成功」。
## M5 完成：6 平台全部构建成功

| 平台 | 产物 | 大小 | 架构 | 导出 |
| --- | --- | --- | --- | --- |
| linux-x86_64 | `libhv8.so` | 37.7 M | x86-64 | 11 |
| linux-arm64 | `libhv8.so` | 37.3 M | AArch64 | 11 |
| windows-x86_64 | `hv8.dll` | 42.8 M | AMD64 | 11 |
| windows-arm64 | `hv8.dll` | 38.2 M | ARM64 | 11 |
| macos-x86_64 | `libhv8.dylib` | 39.5 M | x86-64 | 11 |
| macos-arm64 | `libhv8.dylib` | 37.9 M | arm64 | 11 |

**六个平台的导出符号表完全一致**（同一组 11 个 `hv8_*`），
且参数除 target triple 外完全相同，所以平台间行为差异只可能来自平台本身。

### 关键约束：macOS 必须关闭 ThinLTO

Chromium 为 ThinLTO 开启 `-fwhole-program-vtables`，
但默认链接级别是 `--lto-O0`（不做跨模块分析），
导致 `OwningExternalStringResourceImpl` 的 vtable 只以 weak 定义存在；
macOS 的 `-dead_strip` 会丢弃它，链接报 undefined symbol。
Linux/Windows 因 `--gc-sections` 保留 weak 符号而不受影响。
详见 LESSONS L25。

### 运行时验证（3/6 已跑通全部 134 项行为测试）

| 平台 | 方式 | 结果 |
| --- | --- | --- |
| linux-x86_64 | 本机原生 | ✅ **134 项全绿** |
| linux-arm64 | qemu-aarch64 | ✅ **134 项全绿** |
| windows-x86_64 | wine | ✅ **134 项全绿** |

```bash
tools/run-arm64-tests.sh          # qemu，全程无需 root
tools/run-windows-tests.sh        # wine，全程无需 root
```

两个脚本都**不需要 root**：`apt-get download` + `dpkg-deb -x` 取工具，
从 `ports.ubuntu.com` 取真实运行时库。

**两个关键坑（详见 LESSONS L27 / L29）**

1. **Chromium sysroot 里的动态库是「桩」**：`ld-2.31.so` 只有 8 784 字节，
   `libgcc_s.so.1` 只有 12 896 字节，只能用于链接，**不能运行**。
2. **wine 的包全部硬编码 `/usr/lib/wine/`**，解包后必须自己接管路径解析；
   其中 `zlib1.dll` 缺失会让标准 API 报「未实现」，**看起来像 wine 损坏**。

### 仍未验证的部分（3/6）

| 平台 | 状态 | 原因 |
| --- | --- | --- |
| windows-arm64 | ⬜ 未验证 | 需 aarch64 wine + qemu，路径前缀被加两次（LESSONS L30）|
| macos-x86_64 | ⬜ 未验证 | 本机无 macOS |
| macos-arm64 | ⬜ 未验证 | 本机无 macOS |

这三项只验证了**架构、导出表、纯净性**。
这是明确的「已验证 / 未验证」边界，不应被当作「已通过」。
## M5 实测（跨平台构建）

### 已构建并验证（3/6）

| 目标 | 产物 | 大小 | 架构 | 导出符号 | 纯净性 |
|---|---|---|---|---|---|
| linux-x86_64 | `libhv8.so` | 56M | ELF64 x86-64 | 11 | 0 gin / 0 base |
| linux-arm64 | `libhv8.so` | 57M | ELF64 **AArch64** | 11（与 x86_64 逐一相同） | 0 gin / 0 base |
| windows-x86_64 | `hv8.dll` | 43M | PE **COFF-x86-64** | 11（同名） | 0 gin / 0 base |

linux-x86_64 行为测试 **134 项全绿**。

### 工具链校验（6/6）

六个目标的 `gn gen` 全部通过，且参数除 target triple 外**完全一致**，
所以平台间行为差异只可能来自平台本身。

### 尚未构建（3/6）

windows-arm64、macos-x86_64、macos-arm64 三者参数就绪但未跑完整构建。
macos-arm64 已编译 2733 个对象，停在链接前。

**原因是时间而非缺陷**：每个目标都需要一次完整的 V8 交叉编译，
单目标约 3000–6000 个编译单元；V8 的 maglev 系列单文件约 210 秒
（中位数 23 秒），几十个这样的文件主导了总时长（见 LESSONS L23）。
`tools/build-core-<target>.sh` 可直接重复执行：ninja 是增量的，中断后从断点继续。

### 无法在本机验证的部分

本机**没有 qemu-aarch64，也没有 wine**，因此 arm64 与 Windows 产物
只验证了**架构、符号表、纯净性**，未验证运行时行为。
这是**已验证 / 未验证**的明确边界，不应被当作「已通过」。
## M3 实测（EventLoop / indexedDB / Notification）

Chrome 实测值与本实现对照：

| 项 | Chrome | hv8 |
|---|---|---|
| 执行顺序 | `sync > microtask > macrotask` | 同 |
| `setTimeout.length` / `.name` | `1` / `"setTimeout"` | 同 |
| 嵌套 12 层 `setTimeout(0)` | 全部触发，受 4ms 钳制 | 同（深度 12） |
| `clearTimeout` 取消 | 生效 | 生效 |
| `setInterval` 重复 | 生效 | 生效（3 次后 clear 停止） |
| 定时器参数转发 | 支持 | 支持（`p:q`） |
| `Object.keys(indexedDB)` | `0` | `0` |
| `indexedDB` 原型构造名 | `IDBFactory` | 同 |
| `indexedDB.open.toString()` | native | `function open() { [native code] }` |
| `Notification.permission` | `"default"` | 同 |
| `requestPermission()` | 返回 Promise | 返回 Promise |

**实现边界（重要）**：`indexedDB` 与 `Notification` 只提供**结构**，
不提供可用行为——`open()` 返回永不触发的 request，
`requestPermission()` 恒为 `default`。这是刻意的：
在 C++ 里伪造一个能用的数据库等于**重新实现一个 Web API**，
违反 AGENTS.md §1。真正的行为属于 JS 层。

**4ms 嵌套钳制**是补环境的高频检测点：检测方会测一串
`setTimeout(0)` 的总耗时，未实现钳制的环境会快得可疑。
## M2 实测（Worker 作用域）

Chrome 实测（headless）确认 worker 与 window 的差异，并据此实现：

| 特性 | Worker | Window |
|---|---|---|
| `typeof window` / `typeof document` | `"undefined"` | `"object"` |
| `typeof localStorage` | `"undefined"` | `"object"` |
| `postMessage` / `importScripts` / `close` | `"function"` | 无 |
| `typeof onmessage` | `"object"`（初始为 null） | 同 |
| `self === globalThis` | true | true |
| `navigator` / `crypto` / `performance` / `location` | 有 | 有 |

**关键点**：`navigator`、`crypto`、`performance` 由**同一份 native 代码**产生，
所以 worker 与主线程的值不可能不一致——检测方交叉验证时不会发现矛盾。

跨作用域消息用 V8 自己的 `ValueSerializer`（结构化克隆），
因此 `Map`/`Set`/`Date`/`ArrayBuffer`/循环引用都能正确传递，JSON 做不到这点。

```python
w = rt.new_session(worker=True)          # 无 window / document / localStorage
w.eval('postMessage({n: 42, arr: [1,2,3]})')
main.post_message(payload)               # 主作用域触发 onmessage
```
## M1 实测（Python 绑定）

```python
import hv8
rt = hv8.Runtime(heap_limit_mb=64, timeout_ms=1000)
rt.eval('1+1')                        # 2
rt.eval('typeof window')              # object
rt.eval('window === self')            # True
rt.eval('typeof document.all')        # undefined
rt.eval('document.createElement("div").tagName')   # DIV
rt.eval('Object.keys(navigator).length')            # 0
rt.eval('while(true){}')              # raises TimeoutError, host survives
```

| 项 | 值 |
|---|---|
| ABI 版本 | **2**（返回字符串归库所有，不跨 ABI 传堆指针） |
| 扩展体积 | 236 KB |
| 扩展编译器 | 系统 g++（hv8.h 是纯 C ABI，无 libc++ 类型跨边界） |
| nanobind 后端 | 系统编译器预编成静态库（Chromium 的 clang 拒绝第三方代码） |

## 实测数据（整改后）

| 项 | 值 |
|---|---|
| V8 版本 | **15.3.34**（Chromium `b75a5a95ea`） |
| V8 源码 | **零修改**（`git -C v8 status --porcelain` 为空） |
| `libhv8.so` | **56 MB**（`is_official_build`、`symbol_level=0`） |
| out 目录 | 1.6 GB |
| 导出符号 | **恰好 8 个**，全部 `@@HV8_1` |
| 运行期依赖 | 仅 `libc`（ICU / libc++ / V8 全部静态内含） |
| smoke test | **全部通过** |

### 依赖图（纯净）

```
//hv8 → //v8, //v8:v8_headers, //v8:v8_libplatform
```

- `obj/gin/` 在链接中出现 **0 次**
- `obj/base/libbase.a` 在链接中出现 **0 次**
- 唯一的非 `v8/` 链接项是 `partition_alloc`，而它由 **V8 自身**
  `BUILD.gn:7561` 强制依赖（`BUILD.gn:909` 有对应 assert），不属于"额外增加"

### smoke test 输出（实测）

```
hv8 abi=1 version=0.0.0-generated
ok    runtime created
ok    session created
ok    1+1                                        => 2
ok    'a'+'b'                                    => "ab"
ok    [1,2,3].map(x=>x*2)                        => [2,4,6]
ok    typeof Promise                             => "function"
ok    typeof navigator                           => "undefined"
ok    Object.keys({b:1,a:2}).join()              => "b,a"
ok    JSON.stringify({x:[1,{y:2}]})              => "{\"x\":[1,{\"y\":2}]}"
ok    throw new Error('boom')                    => error: Error: boom
                                                          at <anonymous>:1:7
ok    nosuchidentifier                           => error: ReferenceError: ...
All hv8 smoke checks passed.
```

**注意**：`Error.stack` 输出的是 **V8 原生格式**（`at <anonymous>:1:7`），
这正是选 V8 而非其他引擎的核心红利（见 PLAN §4.3）。

## 已验证的构建流程

```bash
tools/bootstrap-isolated-src.sh          # 一次性：建立 hv8 私有检出（不再与 chrome_client 共用）
tools/setup-toolchain.sh                 # 一次性：环境自检与工具链 pin（幂等）
tools/icu-build.sh                       # 裁 ICU 数据 10.8 MB -> 8.1 MiB
tools/sync-core.sh                       # 校验 revision + 同步源
tools/build-all.sh                       # 8 目标串行：build -> strip -> audit -> package
tools/build-all.sh --targets linux-x86_64
LD_LIBRARY_PATH=out/Hv8-linux-x86_64 out/Hv8-linux-x86_64/hv8_smoke
```

## 与 chrome_client 的隔离（2026-10 变更）

**hv8 不再与 `chrome_client` 共用 Chromium 检出。** 原因是一个真实缺陷：
hv8 pin `b75a5a95`，`chrome_client` pin `58bcc148`，两者原先都解析到
`$HOME/chromium/src`，谁最后 sync 谁就把 HEAD 挪到对方脚下。
`tools/sync-core.sh` 的 revision 断言因此**正在失败**。

现在 hv8 拥有 `../chromium-src`（相对仓库根的兄弟目录），由
`tools/bootstrap-isolated-src.sh` 用硬链接建立。`tools/core-paths.sh` 已移除
`$HOME/chromium/src` 回退——缺失时明确报错并指向 bootstrap 脚本，
因为「静默借用共享检出」正是要消灭的缺陷。

| 事项 | 结果 |
|---|---|
| Chromium revision | `b75a5a95`（与 `CHROMIUM_REVISION` 一致） |
| V8 子模块 | `f343157c`（由该 revision 的 gitlink 解析，**不是**施主的 `f0ddb169`） |
| V8 版本 | 15.3.76（施主是 15.6.75.12，相差 882 个提交） |
| 施主 `chrome_client` | 全程无损，仍在 `58bcc148` |
| 额外磁盘占用 | 复制本身约 2 GB（硬链接）；跨 revision checkout 约 3 GB |

## 对 Chromium 检出做的改动

**只剩一处**，且幂等、带标记、可自检：

| 文件 | 改动 | 原因 |
|---|---|---|
| `build/toolchain/win/setup_toolchain.py` | `cl.exe` 查找在非 Windows 宿主上可选 | xwin 不带 `cl.exe`（它是 clang-cl SDK）。**可证明安全**：`vc_bin_dir` 的唯一消费方是被 `if (host_os == "win")` 包住的 `msvc_toolchain`，Linux 宿主上根本不存在 |

**曾经的 `gin/per_context_data.cc` 补丁与 `is_hv8_build` 说明已过时**：
`is_hv8_build` 一直在 `//hv8/BUILD.gn` 内 `declare_args()` 自声明，无需改 Chromium；
而独立检出后，Chromium 侧的 `is_minicronet_build`（chrome_client 的改动）
不再泄漏进 hv8。

另外**替换**了一个数据文件（不改任何构建逻辑）：

| 文件 | 说明 |
|---|---|
| `third_party/icu/common/icudtl.dat` | 替换为裁剪版（10.8 MB → 8.1 MiB）。原文件备份为 `.hv8-pristine` |

注意：该文件在**嵌套的 icu 仓库**里受控，所以替换会让嵌套仓库变脏——
但 `v8` 仓库始终 pristine，而 AGENTS.md 1.1 保护的是 v8，
这一点由 `tools/check-isolation.sh` 每次验证。

## 8 平台状态：全部完成 ✅

`gn gen` 与**完整编译**都已对 8 个目标验证通过，产物均已打包：

| 目标 | 格式（从发布包实测） | 共享库 | 压缩包 |
|---|---|---|---|
| linux-x86_64 | `elf64-x86-64` | 35.6 MiB | 9.1 MB |
| linux-x86 | `elf32-i386` | 34.2 MiB | 9.2 MB |
| linux-arm64 | `elf64-littleaarch64` | 34.8 MiB | 8.7 MB |
| windows-x86_64 | `COFF-x86-64` | 38.6 MiB | 10.1 MB |
| windows-x86 | `COFF-i386` | 33.5 MiB | 9.4 MB |
| windows-arm64 | `COFF-ARM64` | 36.2 MiB | 9.4 MB |
| macos-x86_64 | `Mach-O x86-64` | 37.4 MiB | 9.5 MB |
| macos-arm64 | `Mach-O arm64` | 35.9 MiB | 8.7 MB |

8 个包均在 **8.7–10.1 MB**，命中 10–12 MB 目标区间。

```sh
tools/setup-toolchain.sh    # 幂等环境准备（含 32 位运行时自检）
tools/build-all.sh          # 串行构建 8 平台 → strip → 审计 → 打包
```

## 完整流水线（8 平台）

```sh
tools/bootstrap-isolated-src.sh   # 一次性：hv8 私有检出（与 chrome_client 隔离）
tools/setup-toolchain.sh          # 一次性：工具链 pin + 自检
tools/icu-build.sh                # ICU 裁剪 10.8 MB → 8.1 MiB
tools/build-all.sh                # 全部 8 平台
tools/check-isolation.sh          # 隔离门禁（build-all 已内置）
tools/check-artifacts.sh          # 体积/指纹/导出表门禁
```

## 已知问题 / 待办

1. `timeout_ms` 与 `heap_limit_mb` 在 ABI 里已存在但 **M0 未接线**（M1 实现）。
2. `workers` / `profile` 字段已预留，M1/M5 实现。
3. 其余 7 个平台的构建脚本尚未编写（M2）。
4. M0 未做：snapshot 定制、EventLoop、任何 Host API（都属 M3/M4）。
5. 检出里的 `v8` 子模块 revision 与 `DEPS` 不符（见 L1），
   **换机器重建时需重新确认**，否则 gin 补丁可能不再适用。
