# AUDIT — V8 纯净性审计

> 审计对象：M0 的 `libhv8.so` 及其依赖图
> 结论：**V8 源码纯净 ✅，但链接不纯净 ❌ —— 必须整改。**

---

## 1. V8 源码纯净性：通过 ✅

| 检查项 | 命令 | 结果 |
|---|---|---|
| V8 源码零修改 | `git -C v8 status --porcelain` | **空**（无任何改动） |
| V8 内无 hv8 文件 | `find v8 -iname '*hv8*'` | **无** |
| V8 revision | `git -C v8 rev-parse HEAD` | `5fec35e13321988685b75c47a26a76f0462e2ca9` |

**V8 源码完全没有被触碰。** 这条底线 M0 守住了。

---

## 2. 链接纯净性：不通过 ❌

**当前 `libhv8.so` 实际链接了 Chromium 的库，不是纯净 V8：**

| 目标 | 来源 | 是否属于 V8 |
|---|---|---|
| `obj/v8/libv8_libbase.a` | V8 自带 | ✅ 是 |
| `obj/v8/libv8_libplatform.a` | V8 自带 | ✅ 是 |
| `obj/base/libbase.a` | **Chromium `//base`** | ❌ **不是** |
| `obj/gin/libgin.a` | **Chromium `//gin`** | ❌ **不是** |

**编译统计**：`obj/base` 下 **40 个 .o** 被编译进产物。

**依赖链**：
```
//hv8  →  //gin  →  //base        （gin/BUILD.gn:105 public_deps）
              →  //v8
```

**这是违反约束的。** 用户要求"禁止增加其他不属于 v8 的一切东西"，
而 `//base` + `//gin` 正是"不属于 V8 的东西"。

### 2.1 代价（为什么必须整改）

| 问题 | 表现 |
|---|---|
| 体积 | `libhv8.so` = **57 MB**（base + gin 的贡献不可忽视） |
| 稳定性 | 需要手动初始化 CommandLine → FeatureList → ThreadPool，顺序错就崩溃（LESSONS L4，已踩过两次：SIGSEGV + SIGTRAP） |
| 版本耦合 | gin 与本 checkout 的 v8 子模块**不兼容**，需要打 patch（LESSONS L1） |
| 依赖面 | 引入 Chromium 的进程级单例假设，embedder 必须"扮演 Chromium" |

---

## 3. 整改方案：回到 `v8_monolith`

### 3.1 关键澄清：`v8_monolith` 到底包含什么

**它不是"纯净 V8"**——它把 `v8` + `v8_libbase` + `v8_libplatform` 打成一个静态库。
但 `v8_libbase` 和 `v8_libplatform` **都是 V8 仓库自带的**，属于 V8：

```
v8/src/libplatform/          ← V8 自带的默认 Platform 实现
  default-platform.cc
  default-foreground-task-runner.cc
  default-worker-threads-task-runner.cc
  delayed-task-queue.cc
```

V8 的公共 API **本来就要求 embedder 提供 `v8::Platform`**
（`v8::V8::InitializePlatform`），而 libplatform 就是 V8 官方给 embedder 的默认实现。
**用 libplatform 不算引入外部依赖。**

### 3.2 正确的"纯净 V8"定义

> **只链接 V8 仓库自己的代码；不链接 Chromium 的 `//base`、`//gin` 或任何其他 Chromium 目标。**

对应配置：
```gn
v8_monolithic = true                        # v8 + v8_libbase + v8_libplatform 单库
v8_monolithic_for_shared_library = true     # TLS 必须在共享库模式下用 local-dynamic（LESSONS L2）
v8_use_external_startup_data = false        # snapshot 内嵌，单文件部署
```

**注意**：`v8_monolithic` 本身**不影响** V8 源码，只是打包方式；V8 源码保持零修改。

### 3.3 整改后的依赖图

```
//hv8  →  //v8:monolith   （仅此一条，纯净）
```

需要自己补的（都是薄封装，不是"Chromium 复刻"）：
- 线程：`std::thread`（替代 `base::Thread`）
- 任务运行器：libplatform 的 `DefaultPlatform`（V8 自带）
- 同步：`std::mutex` / `std::condition_variable`（替代 `base::WaitableEvent`）
- Host 对象绑定：手写 `v8::ObjectTemplate`（替代 gin）

**预期收益**：体积 57 MB → 约 25–35 MB；去掉全部 Chromium 进程级初始化依赖；
不再需要 gin patch。

---

## 4. 审计结论与行动项

| # | 行动项 | 优先级 |
|---|---|---|
| A1 | `//hv8` 依赖从 `//base`+`//gin` 改为仅 `//v8`（monolith） | 🔴 必须 |
| A2 | 删除 `core/patches/gin-embedder-data-tag.patch` 与 `sync-core.sh` 中的应用逻辑 | 🔴 必须 |
| A3 | 移除 `base::CommandLine`/`FeatureList`/`ThreadPool` 初始化（不再需要） | 🔴 必须 |
| A4 | 用 `std::thread` + libplatform 重写会话线程模型 | 🔴 必须 |
| A5 | 手写 Host 对象绑定层（见 `docs/HOST.md`） | 🔴 必须 |
| A6 | 重测体积与 smoke test，更新 `PROJECT_STATUS.md` | 🟠 高 |
| A7 | 加入体积回归门禁（防止依赖悄悄膨胀） | 🟡 中 |

**A2 会让 hv8 对 Chromium 检出的改动降为 0 个文件。**

---

## 5. 整改结果（已验证）

### 5.1 链接纯净性：通过 ✅

```
obj/gin/           出现 0 次   ✅ 已完全移除
obj/base/libbase.a 出现 0 次   ✅ 已完全移除
```

剩余的非 `v8/` 链接项**只有 `partition_alloc`**，且它是 **V8 自身强制要求**的：

```
v8/BUILD.gn:7561   deps += [ "//third_party/partition_alloc" ]
v8/BUILD.gn:909    assert(!build_with_chromium || !v8_enable_partition_alloc,
                          "V8 using partition_alloc from Chromium is not implemented at the moment")
```

即：**V8 官方设计就是使用 Chromium 的 partition_alloc**，不属于"额外增加的东西"。
`//base` 本身（`libbase.a`）已不在链接中。

### 5.2 V8 源码纯净性：通过 ✅

```
git -C v8 status --porcelain   →  空
```

### 5.3 依赖图（整改后）

```
//hv8 → //v8, //v8:v8_headers, //v8:v8_libplatform
```

### 5.4 实测数据

| 项 | M0（整改前） | 整改后 |
|---|---|---|
| `libhv8.so` | 57 MB | **56 MB** |
| 链接 `//base` | ✅ 是 | ❌ **否** |
| 链接 `//gin` | ✅ 是 | ❌ **否** |
| Chromium 补丁 | 1 个（gin） | **0 个** |
| 需手动初始化 base 单例 | 是（顺序错就崩） | **否** |
| smoke test | 通过 | **通过** |

**体积没有明显下降**：V8 引擎本体（`.text` 25 MB + `.rodata` 13 MB）才是主要构成，
`//base`/`//gin` 只占很小一部分。**整改的价值主要在纯净性、稳定性与零补丁，而非体积。**

### 5.5 踩到的两个坑

**坑 1：`v8_monolith` 是胖归档（`complete_static_lib`）。**
它已经内含 perfetto / absl / zlib，而 GN 又会把这些目标单独链接一次，
于是报 `duplicate symbol`。**改用真实目标 `//v8` + `//v8:v8_libplatform` 解决**
（GN 能正确去重）。注意：`v8_monolithic` **仍然必须作为 GN arg 保留**，
因为它同时是打开 `V8_TLS_USED_IN_LIBRARY` 的开关（LESSONS L2）。

**坑 2：会话线程自死锁。**
在会话线程上 `Post` 一个任务再 `wait` 它——但此时还没有任何人在 `Run()` 队列，
等待者正是那个该去执行它的线程。改为**在会话线程上内联创建 isolate**。

---

## 5. BoringSSL 依赖审计（例外条目）

> 对应 AGENTS.md §1.1 的**唯一已知例外**。
> 全部数字来自本机实测，可用文中命令复现。

### 5.1 为什么必须引入

`crypto.subtle` 的 `digest` / `sign` / `encrypt` 输出是**可直接观测**的探针：
一个脚本把 `SHA-256("abc")` 与标准值比对即可判定环境真伪。
自实现 AES-GCM（含 GHASH）去赌边缘正确性，等于把可检测性引入自己。

### 5.2 纯净性：不引入 `//base` 代码

`third_party/boringssl/BUILD.gn` 的唯一 dep：

```
//third_party/boringssl/src/third_party/fiat:fiat_license
```

那是许可证头，不是 `//base`。**已核实，非推测。**

### 5.3 体积：实测 +148 KB

| 时间点 | `libhv8.so` 字节 |
|---|---|
| 引入前 | 37,370,880 |
| 引入 149 接口 + BoringSSL + 12 个 C 入口后 | 37,510,664 |
| 修复轮之后 | 37,518,856 |

增量 **147,976 字节**。`--gc-sections` 只拉入实际引用的目标
（`EVP_sha256` / `EVP_aes_*_gcm` / `RAND_bytes`），
远小于最初假设的 2–4 MB。

### 5.4 符号不外泄

```
$ nm -D --defined-only libhv8.so | grep -c hv8_     -> 24
$ nm -D --defined-only libhv8.so | grep -ci "bssl|EVP_|SSL_"  -> 0
```

### 5.5 运行时不依赖外部 crypto 库

```
$ readelf -d libhv8.so | grep NEEDED
  libpthread.so.0 / libm.so.6 / libgcc_s.so.1 / libc.so.6 / ld-linux-x86-64.so.2
```

没有 `libcrypto.so`。BoringSSL 的代码是**静态**进 `libhv8.so` 的。
`nm -D --undefined-only` 仅有两个 weak 符号 `OPENSSL_memory_alloc/free`，
这是 BoringSSL 故意留给 embedder 覆盖的内存钩子，属正常形态。

### 5.6 thin archive 说明

```
$ head -c 8 obj/third_party/boringssl/libboringssl.a
!<thin>
$ stat -c %s obj/third_party/boringssl/libboringssl.a
26192
```

Chromium 产出的 `libboringssl.a` 是 **thin archive**（26 KB，只存对
`obj/third_party/boringssl/*.o` 的相对路径引用）。
这正是"archive has no index"报错的来源——**不是缺陷**，
而是 thin archive 的形态：它必须由 GN 在构建树内消费，独立的 `g++ -l` 无法使用。

### 5.7 复现命令

```bash
cd chromium-src/out/Hv8-linux-x86_64
nm -D --defined-only libhv8.so | grep -c hv8_          # 24
nm -D --defined-only libhv8.so | grep -ci bssl         # 0
readelf -d libhv8.so | grep NEEDED                     # 无 libcrypto
```
