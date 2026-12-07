# `patches/` 补丁索引

本目录收录两类纯源码补丁：

1. **`patches/0001-upstream-changes.patch`**：针对上游 `hakios-xnu-kernel`（`mtk` 分支基线 `db08f63`）既有文件的早期基础改动合集（Makefile、configs、chainboot、userland 构建适配等）。若直接覆盖最新的 [`tree/`](../tree/MANIFEST.md)，请以 `tree/` 中对应文件为准。
2. **`patches/rounds/`**：2026 年 12 月上旬在 PanVK / Metal / 字体 / 4.42 GiB 扩容 / R14–R15 安全加固阶段产出的独立增量补丁（便于逐项审阅、复现或移植到其他分支/外部仓如 Mesa 与 `MaliMetal`）。

---

## `patches/rounds/` 清单

| 补丁文件 | 目标组件 | 用途说明 | 与 `tree/` 的关系 |
| :--- | :--- | :--- | :--- |
| [gpu-panvk-round1-cache.patch](rounds/gpu-panvk-round1-cache.patch) | Metal / `HakiosMetal` | GPU 缓存与编译产物路径修复 | 参考/外部仓补丁 |
| [gpu-panvk-round2-mtlb.patch](rounds/gpu-panvk-round2-mtlb.patch) | Metal / `metal2vulkan` | `.metallib` 解析与加载修复 | 外部仓补丁 |
| [gpu-panvk-round3-air20.patch](rounds/gpu-panvk-round3-air20.patch) | Metal / `metal2vulkan` | AIR 2.0 着色器翻译扩展 | 外部仓补丁 |
| [gpu-panvk-round4-hostbo.patch](rounds/gpu-panvk-round4-hostbo.patch) | `darwin-drm` / Mali 内核 | Host BO 导入映射支持 | 已合入 `tree/` |
| [gpu-panvk-round5-panvk-msaa-resolve.patch](rounds/gpu-panvk-round5-panvk-msaa-resolve.patch) | Mesa PanVK | 修复 4× MSAA render pass resolve 至表面（让 PiliPlus 正常出图） | 外部 Mesa 补丁 |
| [gpu-panvk-round7-drm-close.patch](rounds/gpu-panvk-round7-drm-close.patch) | `darwin-drm` | 修复 DRM fd 关闭清理逻辑 | 已合入 `tree/` |
| [gpu-panvk-round7-kernel-bo-release.patch](rounds/gpu-panvk-round7-kernel-bo-release.patch) | `hakios.mali610.{c,cpp}` | 修复内核侧 BO 释放泄漏 | 已合入 `tree/` |
| [round8-media-kit-sw.patch](rounds/round8-media-kit-sw.patch) | 第三方应用 / `inject_app` | 视频渲染切换 `TextureSW` 路径 | 已合入 `tree/` |
| [round10-pingfang-f1.patch](rounds/round10-pingfang-f1.patch) | `tools/font_trim.py` | 初版 4 字重 PingFang 别名 | 已被 `f2` 取代 |
| [round10-pingfang-f2.patch](rounds/round10-pingfang-f2.patch) | `tools/font_trim.py` / `sysimage/unpack.sh` | 完整 36 字重 PingFang SC/TC/HK 别名（+53 KiB，CoreText 36/36 通过） | 已合入 `tree/` |
| [round11-loader-a1-442g.patch](rounds/round11-loader-a1-442g.patch) | `mtkloader.c` / `board.h` | `XNU_MEM_SIZE = 0x11b000000`（4.42 GiB）+ `watcher_l1` `i < 9` | 已合入 `tree/` |
| [round14-mali-p0-safety-ledger.patch](rounds/round14-mali-p0-safety-ledger.patch) | `hakios.mali610.{c,cpp}` | R14 Mali P0 CSG 共享安全账本与生命周期防护 | 已合入 `tree/` |
| [round14-metal-frontend-once.patch](rounds/round14-metal-frontend-once.patch) | `MaliMetal` 前端 | Metal 前端一次性初始化保护 | 外部仓补丁 |
| [round14-panvk-1queue.patch](rounds/round14-panvk-1queue.patch) | Mesa PanVK | 将队列数收束为 1-queue（单 CSG，支撑多客户端并发 Metal） | 外部 Mesa 补丁 |
| [round15-eagl-blit-scissor.patch](rounds/round15-eagl-blit-scissor.patch) | `userland/src/eagl.c` | `glBlitFramebuffer` 期间临时禁用遗留 `GL_SCISSOR_TEST` | 已合入 `tree/` |
| [round15-mali-mmio-unmappable.patch](rounds/round15-mali-mmio-unmappable.patch) | `hakios.mali610.cpp` | 改用 `ml_io_map_unmappable` 修复只读 MMIO 探测内核 panic | 已合入 `tree/` |
| [round15-minifb-swap-enabled.patch](rounds/round15-minifb-swap-enabled.patch) | `MiniIOMobileFramebuffer.cpp` | 跳过 `enabled=0` 空裁剪图层，消除全屏误重绘 | 已合入 `tree/` |
