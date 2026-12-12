# ICU 数据（生成物，不入库）

本目录存放 `tools/icu-build.sh` 产出的裁剪版 `icudtl.dat`，它被编入 `libhv8`。
文件本身被 `.gitignore` 忽略（8.2 MB 二进制，只在过滤器或 ICU 版本变化时才变），
但目录与这份说明保留，让「这里本该有个文件、它怎么来」有据可查。

## 怎么生成

```sh
tools/icu-build.sh --src "$HV8_CHROMIUM_SRC"
```

脚本会把产物同时写到两处：

| 位置 | 用途 |
|---|---|
| `$HV8_CHROMIUM_SRC/third_party/icu/common/icudtl.dat` | 构建实际读取的那份 |
| `core/icu/icudtl.dat`（本目录） | 仓库内的可复现副本 |

## 为什么替换 `common/icudtl.dat` 而不打补丁

`third_party/icu/BUILD.gn` 按平台硬编码 `data_dir`，非 Android/iOS/ChromeOS/minicronet 时
`data_dir = "common"`，读的正是这个文件。所以**替换文件即可，无需改任何源码**。

版本控制状态（实测）：`common/icudtl.dat` 在**嵌套的 icu 仓库里是受控文件**，
所以替换它会让那个嵌套仓库变脏。零补丁路线的优势**不是**「不弄脏仓库」——
打补丁同样会弄脏——而是**不改构建逻辑**：数据文件的替换不依赖任何分支继续存在，
`BUILD.gn` 选择数据集的代码路径与上游逐字一致。

AGENTS.md 1.1 保护的是 **v8**，而 v8 始终零修改，由 `tools/check-isolation.sh` 每次验证。

原文件会备份为 `common/icudtl.dat.hv8-pristine`，写入前先断开硬链接
（检出是硬链接克隆的，不先断开会改到别的树）。

## 过滤器是 Chromium 的，不是自写的

`tools/icu/filter-intl.json` 是 `third_party/icu/filters/common.json`
（Chromium 为这份数据集提供的**生产用**过滤器）的逐字副本，只加了一处实测增量：
去掉断行词典（2.49 MB，只被 `Intl.Segmenter` 的 CJK word/sentence 粒度触达）。

**自写过滤器实测更差**：11.1 MiB vs Chromium 的 10.8 MiB（当时还没有这份说明）。
自写要重新推导 14 个 feature 类别与 112 条 resource filter，推错一条就更差；
而沿用 Chromium 的选择还有一个好处——那正是真实浏览器的选择。

## 实测体积

| 数据集 | 大小 |
|---|---|
| 上游 ICU 原始 | ~26 MB |
| Chromium `common/icudtl.dat` | 10,822,000 |
| 自写过滤器（已废弃） | 11,666,416 |
| **hv8（当前）** | **8,525,168** |

裁剪后仍保留全部 Intl 可观测数据：排序 99 个 locale + `ucadata.icu`、
货币 312 个 locale、完整 tz 数据库、语言/地区/单位名、断行规则。

**不能再小了**：剩下的 8.1 MiB 几乎全是探针可见的 Intl 数据，
再切就会改变 `Intl.Collator` / `NumberFormat` / `DateTimeFormat` / `DisplayNames`
的返回值。详见 `docs/CROSS_COMPILE.md` 第 4 节。
