# 计算后端与面边界

> 本文件替代旧的「指纹能力边界」。定位变了：hv8 不再追求「表面尽量像浏览器」，
> 而是**只保留真正会算的东西**。每条边界都写明它为什么在、为什么不在。

---

## 1. 定位（一句话）

**纯净 V8 + 最小 Web API 面 + 真实计算后端。**

三层，各管一件事：

| 层 | 是什么 | 在哪 |
|---|---|---|
| ECMAScript | 语言语义、JIT、栈格式、`Intl` | V8 本体，一行不写、一行不改 |
| 计算后端 | 唯一允许「算」的地方：密码学、压缩、光栅化、时钟、熵 | C++，`core/source/{webcrypto,zlib_stream,raster}.*` |
| Web API 面 | 对象图、描述符、状态机、调度 | JS，`js/bootstrap.js` |

禁止的是**第四层**：不计算、只回一个形状的壳。

---

## 2. 判定规则（唯一的准入标准）

一个成员留在 Web API 面上，必须满足其一：

1. **它真的计算。** 结果由输入决定，且能被独立算出来核对（`getImageData` 的像素、`digest()` 的哈希、`getLineDash()` 的回读）。
2. **它是纯状态。** 写入什么就读出什么，没有隐藏的决定（`fillStyle`、`localStorage`、`history.state`、`scrollY`）。
3. **它是纯结构。** 存在性和形状本身就是它全部的内容（`Node.ELEMENT_NODE`、`instanceof` 链、`Symbol.toStringTag`）。

三条都不满足的，**删掉**，而不是留一个「能构造、调用即抛」的壳。

### 2.1 为什么删壳而不留壳

旧实现保留了 149 个 IDL 接口，其中大量是「形状对、行为空」：观察者不观察、权限不查询、性能条目不测量、CSSOM 不解析。它们的问题不是「不完美」，而是：

- **形状说能，数字说不能。** 一次 `getImageData` 比对就拆穿，比缺少该 API 更可疑；
- **每个壳都要维护、要测、要进产出。** 707 KB 的 `bootstrap.js` 里大半是这个；
- **它们诱导错误的判断。** 看见 `typeof IntersectionObserver` 是 `function` 就以为这块能用。

**缺少一个全局是零成本的诚实事实；伪造一个全局是负成本的谎言。**

---

## 3. 当前面（会算的部分）

| 能力 | 实现 | 可核对的事实 |
|---|---|---|
| `crypto.subtle` | BoringSSL（静态链入） | `digest`/`sign`/`encrypt` 与 Chrome 逐字节相同 |
| `CompressionStream` | zlib（静态链入） | gzip/deflate 输出逐字节相同 |
| canvas 2D | **自写扫描线光栅器** | 像素由路径算出；`toDataURL` 是真 zlib 真 PNG |
| 时间 | 单调时钟 | `performance.now()` 单调、`timeOrigin` 一致 |
| 熵 | 平台 CSPRNG | `getRandomValues` 不可预测 |
| 定时器 | 真实时钟 + 4 ms 嵌套钳制 | 一串 `setTimeout(0)` 的总耗时可测 |
| fetch / XHR | 可插拔 transport（宿主提供 IO） | 未注册 transport 时明确 reject |
| URL / TextEncoder / atob | 纯算法 | 编解码往返 |
| Event / EventTarget | 纯状态机 | 监听器顺序、去重、`once` |
| structuredClone | V8 `ValueSerializer` | 循环引用、`Map`/`Set` 往返 |

### 3.1 canvas 光栅后端

`core/source/raster.cc`，约 950 行，**没有引入 Skia、没有引入 ANGLE**：

| 已实现 | 说明 |
|---|---|
| 填充 | `nonzero` / `evenodd`；水平覆盖精确、垂直 4× 超采样 |
| 描边 | 真实 dash 算法（沿弧长走 pattern）、butt/round/square 端帽、miter/round/bevel 连接 |
| 路径 | `moveTo/lineTo/rect/arc/ellipse/bezierCurveTo/quadraticCurveTo/arcTo/closePath` |
| 渐变 | 线性、径向，逐像素按 stop 插值 |
| 合成 | `source-over` / `copy` / `destination-out` / `lighter`，直通 alpha |
| 变换 | CTM 在 JS 侧展开为设备坐标，矩形会变成四边形而不是被当成矩形 |
| 像素读写 | `getImageData` / `putImageData` 精确；`drawImage` 最近邻 + 裁剪 |
| 命中测试 | `isPointInPath` / `isPointInStroke` 走**同一个光栅器**，与像素不会互相矛盾 |
| PNG | 真 zlib deflate，真 CRC32/Adler-32，IHDR 尺寸诚实 |

**刻意没有**（因此成员不存在，而不是抛错）：文字（需要字形光栅化器）、图像解码（`Image` 不带解码像素）、图像平滑、裁剪、阴影与滤镜、WebGL。

`getContext('webgl')` 返回 `null`，`WebGLRenderingContext` 不存在。在没有驱动的环境里返回一个满是常量与 no-op 的上下文，意味着每次绘制都产生相同的像素，那是最容易被识破的一种假。

---

## 4. 已删除的面（不再是缺口，是决策）

| 删除项 | 原因 |
|---|---|
| `WebGLRenderingContext` / `WebGL2RenderingContext` | 需要驱动；假上下文必然像素恒等 |
| `IntersectionObserver` / `ResizeObserver` / `PerformanceObserver` | 不观察任何东西 |
| `getComputedStyle` / `CSSStyleDeclaration` / CSSOM 家族 | 不做样式解析与层叠 |
| `performance.getEntries*` / `PerformanceEntry` | 没有资源加载，条目不可能是真的 |
| `navigator.permissions/geolocation/mediaDevices/clipboard/storage/locks` | 设备与用户授权，无法自算 |
| `RTCPeerConnection` / `SharedWorker` / `ServiceWorker` / WebGPU | 需要独立后端 |
| SVG 全家族（约 160 个接口）、CSS Typed OM、USB/HID/Serial | 纯壳，且各需独立解析器 |

---

## 5. 从假改成真的两处

| 之前 | 现在 |
|---|---|
| `matchMedia().matches` 恒为 `false` | 按真实 viewport 求值 `width/height/min-/max-/aspect-ratio/orientation/not/and/only`；返回真 `MediaQueryList` 实例 |
| canvas 全透明 | 真光栅化（§3.1） |

`matchMedia` 仍**不建模** `device-width`、`resolution`、`prefers-*`、`hover`、`pointer`、`scripting`：这些描述的是设备而不是视口，用猜测回答就是又一次伪造。未知 feature 返回 `false`，这是规范对未知 feature 的定义。

---

## 6. 检测方会看到什么

**不会矛盾的部分**（这是设计目标）：

- 任何**留下来的** API，两条途径给出同一答案：`isPointInPath` 与 `getImageData`、`hash` 与 `crypto.subtle`、`getLineDash` 与 `setLineDash`。
- 没有「存在但恒为常量」的成员。

**会看到缺失的部分**（这是接受的代价）：

- `typeof WebGLRenderingContext` 是 `undefined`。用 WebGL 渲染器字符串做风控的站点，会直接判定环境不足——这是**明确的能力边界**，不是缺陷。
- 无字体光栅化，`fillText` 不存在。
- 无真实 GPU，所以 canvas 哈希不会匹配某块特定显卡。

需要完整图形指纹时，正确做法是用真实浏览器；hv8 的定位是**逻辑与计算的补环境**。
