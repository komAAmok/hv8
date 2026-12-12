# Web IDL 表面与 nanobind 绑定（方案 B 实现记录）

> 本文记录一条**被实测数据推翻后重建**的架构决策，以及最终可运行的实现。
> 每个数字都来自本机实测。

---

## 0. 为什么不是「扩展直接建 V8 模板」

任务书要求用 nanobind 导出 `Engine`/`Context`，并在 C++ 里用
`InterfaceTemplateFactory` 批量注册 `v8::FunctionTemplate`。
**这个方案在现有产物上物理不可行**，实测证据：

| 产物 | 导出的 V8 C++ 符号 | 原因 |
|---|---|---|
| `libhv8.so` | **0** | `-fvisibility=hidden` + version script 只放行 `hv8_*` |
| `v8_monolith.a` | **0** 个 `v8::*` | `symbol_level = 0` 剥掉了符号表（2530 个 `T` 全是 `Builtins_*` 汇编） |

按任务书直接写 `interface_factory.cc` 后**编译通过、链接"成功"，但 import 即炸**：

```
ImportError: undefined symbol: _ZN2v816FunctionTemplate9SetLengthEi
```

这不是笔误，是产物形态的限制：`core/abi/hv8.h` 是**唯一 ABI 来源**（AGENTS.md §1）。

## 1. 采用的方案：IDL 工厂下沉进 libhv8

```
Python ──nanobind──> _hv8.so (285 KB) ──C ABI──> libhv8.so (37 MB)
                                                    ├── V8 (模板/品牌检查)
                                                    ├── BoringSSL (SubtleCrypto)
                                                    └── IDL 工厂 (149 接口)
```

扩展**只做类型转换与转发**，不接触 V8 或 BoringSSL 符号。
这样 `<20MB` 与纯净性同时成立：引擎只有一份，扩展 285 KB。

## 2. 元数据驱动：149 个接口，0 个具象类

`core/source/interfaces.cc` 是一张表（729 行），一行一个接口：

```c
{"HTMLDivElement", "HTMLElement", kHtmlElementCommon, std::size(kHtmlElementCommon)},
```

`interface_factory.cc` 的 `Bootstrap()` 两趟遍历把它变成 FunctionTemplate：
第一趟建模板，第二趟按名字解析父接口并 `Inherit`。

**19 大类覆盖**：DOM/HTML(20)/SVG(24)/CSSOM(12)/TypedOM(5)/事件(20)/
网络(8)/Crypto(3)/Worker(3)/几何(6)/观察者(3)/Canvas·Audio(6)/存储(3)/
文件(6)/导航(4)/杂项(13)。

## 3. 品牌检查（反检测核心）

每个实例一个 internal field，存 `InterfaceDesc*`。
`CheckedReceiver()` 严格比对**指针身份**，不是结构猜测：

```
Element.prototype.getAttribute.call({})   ->  TypeError: Illegal invocation
Document.prototype.getElementById.call({}) ->  TypeError: Illegal invocation
```

用 `info.This()` 而非 `Holder()`：后者只适用于属性回调。
先查 `InternalFieldCount()` 再读字段——顺序反了会在外来对象上直接崩溃。

## 4. 踩过的坑（全部实测）

### 4.1 没有 context scope 会段错误

`CreateHostContext` 内部进入 `Context::Scope` 后**在返回前退出**。
从外面调 `Bootstrap()` 时 isolate 没有 current context，
`FunctionTemplate::GetFunction(context)` 直接 SIGSEGV，**无任何诊断信息**。

用 gdb 定位到崩溃指令后在 Bootstrap 内部加 `v8::Context::Scope` 解决。
更稳的做法是把安装挪进 `CreateHostContext` 内部（最终采用）：

```c
InstallBootstrap(isolate, context);
InstallIdlSurface(isolate, context);  // 此处已有 Context::Scope
```

### 4.2 createElement 必须走工厂

原先 `NewElement()` 用独立的手写模板，产出的对象 `instanceof Element === false`，
`constructor.name === ""`——**探针第一眼就能看出问题**。
改为 `IdlNewInstance(isolate, context, InterfaceForTag(tag))` 后：

```
document.createElement('div') instanceof HTMLDivElement  ->  true
document.createElement('a').constructor.name             ->  "HTMLAnchorElement"
```

### 4.3 其他

| 问题 | 修复 |
|---|---|
| V8 头要求 C++20 | 构建脚本 `-std=c++17` → `-std=c++20` |
| `strcmp` 被 chromium-style 禁止 | 改 `std::string_view` 比较 |
| `static std::vector` 需 exit-time 析构 | 改静态数组 + `InterfacesData()` |
| TLS `std::string` 同样问题 | 改 `thread_local TlsScratch*`（有意泄漏） |
| unsafe-buffer 插件（C ABI 必然裸指针） | `configs -= ["//build/config/clang:unsafe_buffers"]`，与 Chromium 对 `-v8/` 的豁免同理 |
| `hv8_session_eval` 声明被拼接截断 | 恢复两行参数 |

## 5. 新增 C ABI（12 个入口，三平台导出表已同步）

```c
hv8_session_install_idl / hv8_idl_interface_count
hv8_session_add_resource / hv8_session_remove_resource / hv8_session_resource_count
hv8_session_inject_profile / hv8_session_pump_message_loop / hv8_session_has_pending_tasks
hv8_sha256_hex / hv8_aes_gcm_encrypt / hv8_aes_gcm_decrypt / hv8_random_bytes
```

`libhv8.so` 导出符号：12 → **24**，全部 `hv8_*`，V8/BoringSSL 仍完全隐藏。

## 6. 验收（实测输出）

```
IDL count:       149
sha256("abc"):   ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad  ✓ 与参考一致
aes-gcm 往返:    True
div instanceof:  True
Illegal invocation: TypeError  ✓ Element 与 Document 双验证
resources:       1（add_resource 生效）
[object 检查]:   String(Element.prototype.getAttribute) 含 [native code]  ✓
```

## 7. 体积

| 产物 | 大小 |
|---|---|
| `_hv8.cpython-312-*.so` | **284,560 字节** |
| `libhv8.so` | 37,514,760 字节 |

扩展只导出 `PyInit__hv8`，`ldd` 仅见 `libhv8.so`/libc/libstdc++，
**没有** V8 或 BoringSSL 的直接依赖。

## 8. 后续修复的真实缺陷（第二轮）

接通 `add_resource` → `fetch()` 的过程中，暴露出 4 个真实缺陷，全部已修复并验证。

### 8.1 IDL 覆盖了 JS 层已实现的全局（严重回归，我自己引入）

`interfaces.cc` 里有空的 `{"URL", nullptr, nullptr, 0}` 行，其安装覆盖了
`js/bootstrap.js` 里真正实现了 URL 解析的 `URL`：

```
new URL('https://x/api','http://localhost/').href   ->  undefined
new Request('https://x/api').url                     ->  undefined
fetch('https://x/api')                               ->  查不到资源池
```

修复：`Bootstrap()` 安装前先检查全局是否已存在，存在则跳过。
**已实现的 JS 全局优先于 IDL 桩。**

### 8.2 品牌字段被 tagName 覆盖

`NewElement()` 末尾 `element->SetInternalField(0, Str(tag))` 把品牌指针覆盖成了字符串，
导致 `CheckedReceiver` 读到 `brand=(nil)`，所有访问器抛 `Illegal invocation`。

修复：**两个内部字段**——字段 0 是品牌，字段 1 是 tagName。

### 8.3 构造函数不写品牌

`new HTMLDivElement()` 走构造函数，而品牌只在 `NewInstance()` 里写，
所以构造出来的对象没有任何访问器可用。探针只要调一次构造函数就能看出差异。

修复：品牌改在 `FunctionTemplate` 的构造回调里写，两条路径都覆盖。

### 8.4 进程级 registry 跨 isolate 复用（use-after-free）

`static InterfaceRegistry* registry` 是进程单例，但持有 `v8::Global`——
第二个 `new_session()` 时这些 Global 属于**已销毁的第一个 isolate**：

```
iter 0 DIV
EXIT=133   # 崩溃
```

修复：registry 改为**按 isolate 存储**（`unordered_map<Isolate*, Registry*>`），
并在 `ReleaseHost` 中于 `Dispose()` 之前销毁。

### 8.5 nb::object 成员形成跨语言循环

`on_message_` / `transport_` 持有 Python 可调用对象，而回调通常闭包捕获 Session，
形成 nanobind 无法收集的环（实测泄漏 3 个 Session）。

修复：`Close()` 中显式 `ReleaseCallbacks()`。

## 9. 第二轮验收

```
hv8_smoke:            149 checks, 0 failure(s)
pytest tests/:        268 passed, 1 skipped, 0 leaked instances
导出符号:             24 (all hv8_*)
_hv8.so:              284,848 字节
libhv8.so:            37,518,856 字节
```

`fetch` 端到端（无 transport，纯离线）：

```
add_resource("https://x/api", 201, {"content-type":"application/json"}, {"ok":true})
await fetch("https://x/api")  ->  OK 201 {"ok":true}
fetch("https://x/missing")    ->  REJECTED(hv8: no transport is registered)
```

## 10. 第三轮：crypto.subtle、构建配置、规则一致性

### 10.1 crypto.subtle 已接通（此前是功能缺口）

第一轮交付时 `hv8_sha256_hex` / `hv8_aes_gcm_*` 只到 C ABI，**从未接到 JS**。
实测当时：

```
typeof crypto.subtle        ->  "undefined"
Object.keys(crypto)         ->  getRandomValues, randomUUID
```

现在补齐，且所有原语仍由 BoringSSL 提供（JS 层通过 `__hv8_sha256` /
`__hv8_hmac` / `__hv8_aes_gcm_*` 四个非枚举原生叶子调用）：

```
crypto.subtle.digest       SHA-256            RFC/NIST 向量一致
crypto.subtle.sign/verify  HMAC-SHA256        RFC 4231 TC1 一致
crypto.subtle.encrypt/decrypt  AES-GCM        roundtrip 一致，tag 追加在密文后
crypto.subtle.importKey/exportKey/generateKey
```

失败语义也对齐规范：

| 情况 | 返回 |
|---|---|
| 不支持的算法名 | `TypeError` |
| IV 长度不是 12 | `TypeError` |
| GCM tag 校验失败 | `OperationError`（不是空明文） |

### 10.2 三个被修掉的「可检测性」细节

**(a) `String(crypto.subtle.digest)` 暴露 JS 源码**

这是**一行探针**就能发现的差异。已加 `toString` 掩码：

```
function digest() { [native code] }
```

**(b) `Function.length` 不匹配**

`digest.length` / `verify.length` 等按 Chrome 的实际值设置
（2 / 3 / 4 / 3 / 3 / 5 / 2 / 3）。

**(c) `key instanceof CryptoKey` 为 false**

`crypto.subtle` 里建 key 用的是 `Object.create(CryptoKey.prototype)`，
但 IDL 在 bootstrap **之后**才安装 `CryptoKey`，于是 bootstrap 落到了
`CryptoKeyFallback`：

```
Object.getPrototypeOf(k).constructor.name  ->  "CryptoKeyFallback"   # tell
k instanceof CryptoKey                     ->  false                 # tell
```

根因是**安装顺序**。把 `InstallIdlSurface` 提到 `InstallBootstrap` **之前**即解决。
顺序调整是安全的：IDL 安装时若全局已存在就跳过，不会覆盖 bootstrap 定义的类。

### 10.3 CMakeLists.txt 重写

旧版三处错误，任一处都会让按它构建的人失败，且**从未被验证过**（本机无 cmake）：

- 编译 `interface_factory.cc` / `interfaces.cc` / `resource_pool.cc` / `webcrypto.cc`
  —— 这些**已移到 `core/`**，绑定不该碰
- `find_package(OpenSSL REQUIRED)` 并链 `OpenSSL::Crypto` —— 绑定只调 `hv8_*` C 入口
- 源列表与 `tools/build-python-extension.sh` 不一致

新版只编译 `module.cpp` + `extras.cc`，只链 `libhv8.so`，并在文件头写清**为什么不能**
直接链 V8 或 BoringSSL（符号不可见 / thin archive）。

### 10.4 AGENTS.md §1.1 与 AUDIT.md 已修订

此前代码依赖 `//third_party/boringssl`，但规则文本与审计文档都没有记录——
**规则与代码不一致比依赖本身更危险**，下一个人会以为合规。
现已补充：

- `AGENTS.md` §1.1 增加「唯一例外：`//third_party/boringssl`」，含 4 条边界
  （不引入 `//base` 代码、实测 +148 KB、符号不外泄、无运行时 crypto 依赖）
- `docs/AUDIT.md` 第 5 节完整审计，含复现命令

### 10.5 第三轮验收

```
hv8_smoke:          149 checks, 0 failure(s)
pytest tests/:      292 passed, 1 skipped, 0 leaked instances
                     （新增 24 项 crypto.subtle 专项）
导出符号:           25（新增 hv8_hmac_sha256）
```

crypto.subtle 对拍结果：

```
SHA-256("abc")          = ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad
HMAC-SHA256 RFC4231 TC1 = b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7
AES-GCM roundtrip       = hello
[object SubtleCrypto]   = 正确
subtle.digest.length    = 2
```

## 11. 档 A：crypto.subtle 算法覆盖扩展到 9 个

### 11.1 为什么补：不是「用不用 BoringSSL」，而是「用了多少」

Chrome 的 `components/webcrypto/algorithms/` 有 **26 个算法模块**。
此前 hv8 只实现 3 个（SHA-256 / HMAC-SHA256 / AES-GCM），
**能力面只有 Chrome 的约 1/9**——这比 `toString` 泄漏更严重：

```js
await crypto.subtle.digest("SHA-512", data)          // 之前: TypeError（Chrome 正常）
await crypto.subtle.generateKey({name:"AES-CBC"}, …) // 之前: TypeError
```

两行探针即可判定。

### 11.2 已实现（档 A）

| 类别 | 算法 | 对拍来源 |
|---|---|---|
| 摘要 | SHA-1 / SHA-256 / SHA-384 / SHA-512 | NIST FIPS 180-4 |
| HMAC | 上述四种摘要任意组合 | RFC 4231 |
| 分组加密 | AES-CBC（PKCS#7 填充）、AES-CTR | 往返 + 长度 |
| 已有 | AES-GCM（含 tag 认证） | 往返 + 篡改拒绝 |
| KDF | PBKDF2、HKDF | RFC 7914 / RFC 5869 |
| 派生 | `deriveKey` 产出可用的 AES 密钥 | 端到端 |

实测向量（全部与公开标准一致）：

```
SHA-1("abc")    = a9993e364706816aba3e25717850c26c9cd0d89d
SHA-384("abc")  = cb00753f45a35e8b…34c825a7
SHA-512("abc")  = ddaf35a193617aba…54ca49f
HMAC-SHA512 TC1 = 87aa7cdea5ef619d…203a126854
PBKDF2(password,salt,1,SHA-256,256) = 120fb6cffcf8b32c…70be17b
HKDF RFC5869 TC1 (42 bytes)         = abbafb13f5c1bc48…23df620dd394
```

### 11.3 成本：实测 +72 KB

```
档 A 之前: 37,518,856
档 A 之后: 37,592,584
增量:          73,728 字节（72 KB）
```

远低于预估的 30 KB–100 KB 区间上限。原因：BoringSSL 的 317 个对象
（共 6.7 MB）**早已在构建树里**，`--gc-sections` 只按需拉入，
`sha1.o`(5 KB) / `sha512.o`(7 KB) 这类小对象边际成本几乎为零。

### 11.4 踩到的一个真实陷阱：HKDF 静默失效

BoringSSL 导出 `HKDF`，但它在 **EVP provider 层**（`p_hkdf.o`），
且 `libboringssl.a` 是 thin archive，`nm` 无法穿透：

```
$ nm --defined-only obj/third_party/boringssl/libboringssl.a | grep -c HKDF
0                       # 但符号其实存在
```

更隐蔽的是：**链接期符号能解析，运行时却返回 0**，导致 `deriveBits` 静默返回空串。
这类失败没有编译错误、没有异常，只有一个空结果。

修复：**按 RFC 5869 用 HMAC 直接构造 HKDF**（Extract 再 Expand），
不再依赖那个符号。HKDF 本身就是 HMAC 的组合，实现即规范，不是近似。

同时修掉一个参数计数 bug：叶子要求 6 个参数但 JS 只传 5 个，
导致每次调用都提前返回空串。

### 11.5 保持可检测性对齐的细节

- `importKey({name:"HMAC"})` 省略 hash 时**默认 SHA-256**（Chrome 行为），
  而不是报错——否则最常用的调用形式会失败
- `importKey({name:"PBKDF2"})` 同样允许省略 hash，由 `deriveBits` 决定
- 支持 `"SHA256"` 这种旧式拼写（WebCrypto 接受）
- `deriveBits` 的 `length` 必须是 8 的倍数，否则 `TypeError`
- `deriveKey` 产出的密钥 `algorithm.length` 正确（256），可立即使用

### 11.6 验收

```
hv8_smoke:     149 checks, 0 failure(s)
pytest tests/: 315 passed, 1 skipped
               （新增 23 项档 A 专项）
导出符号:      25
libhv8.so:     37,592,584 字节
运行时 crypto 依赖: 无（readelf -d 无 libcrypto）
```
