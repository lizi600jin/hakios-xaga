# 近期实机里程碑（2026-12-01 ～ 2026-12-07）

本文汇总 `xaga`（Redmi Note 11T Pro / POCO X4 GT，MT6895）在 2026 年 12 月上旬完成并经真机验收的核心工程进展，作为主页 [README.md](../README.md) 与专题文档的补充索引。

---

## 一、8 核 SMP 与 4.42 GiB 物理内存扩容（Round 11）

此前 XNU 仅映射 4 GiB 以上的首个 4 GiB 窗口（`0x100000000..0x200000000`，`hw.memsize = 4,294,967,296`），在多进程 + Metal/Flutter 应用下极易触发 `memorystatus` 压缩与 Jetsam。

- **内存窗口扩展**：依据真机 `/proc/iomem` 边界，4 GiB 之上连续可用区间延伸至 `0x21bb77fff`；在 [tree/mtk/mt6895/loader/board.h](../tree/mtk/mt6895/loader/board.h) 中将 `XNU_MEM_SIZE` 调整为 `0x11b000000ULL`（终止于 `0x21b000000`，保留 **11.47 MiB** 安全余量），净增 **+432 MiB** 可用内存。
- **Watchdog 页表同步**：`mtkloader` 的 `watcher_main()` 原来仅映射 `i < 8`（0–7 GiB）；在 [tree/mtk/loader/mtkloader.c](../tree/mtk/loader/mtkloader.c) 扩展为 `i < 9` 覆盖 `0x200000000..0x23fffffff`，保证异常回收与日志转储可正常访问新增高址 RAM。
- **真机验收**（`boot-1133` 600 s 自动 `RETURN` 回 Android & `boot-1134` 长稳镜像）：`hw.memsize = 4,747,952,128`（**4.42 GiB**），开机可用内存约 1.15 GiB，无压缩器压力。
- **对应源码与补丁**：[tree/mtk/mt6895/loader/board.h](../tree/mtk/mt6895/loader/board.h)、[tree/mtk/loader/mtkloader.c](../tree/mtk/loader/mtkloader.c)、[patches/rounds/round11-loader-a1-442g.patch](../patches/rounds/round11-loader-a1-442g.patch)。

---

## 二、第三方 iOS 应用运行与 PingFang 36 字重中文字体（Rounds 1–10）

- **应用安装与签名工具链**：新增 [installapp.m](../tree/userland/src/installapp.m)、[installipa.m](../tree/userland/src/installipa.m)、[appreg.m](../tree/userland/src/appreg.m)、[inject_app.c](../tree/userland/src/inject_app.c)、[inject_installd.c](../tree/userland/src/inject_installd.c) 与 [installd_adhoc.h](../tree/userland/src/installd_adhoc.h)，支持在真机安装并注册第三方 iOS 应用（实测运行 Flutter 应用 **PiliPlus**）。
- **PingFang 36 字重完整修复**：瘦身系统镜像后原仅保留少量 PingFang 字重，导致第三方应用中文回退或缺字。在 [tree/tools/font_trim.py](../tree/tools/font_trim.py)（`pingfang-aliases` 子命令，接入 [tree/sysimage/unpack.sh](../tree/sysimage/unpack.sh)）通过共享字形表生成 SC / TC / HK 共 **36 个** PingFang / `.PingFang*` PostScript 名称别名（正确重写 `name ID 3`、`OS/2 usWeightClass` 与 `head` 校验和），总增重仅 **53 KiB**。真机 [font_alias_check.c](../tree/userland/src/font_alias_check.c) 通过 CoreText 逐一验证 `36/36 faces, 0 errors`。
- **视频播放路径**：通过 [round8-media-kit-sw.patch](../patches/rounds/round8-media-kit-sw.patch) 切换 `TextureSW` 软件帧路径，绕过缺失的旧版 OpenGL 上下文，PiliPlus 实机完整实现画面渲染、中文文本与视频播放。

---

## 三、显示带宽优化与桌面零闪烁基线（Round 16）

此前在设置页毛玻璃高速滑动与视频播放时，MT6895 显示管线（DISP OVL）容易出现带宽欠载与画面闪烁。Round 16 在真机完成了系统性排查与基线冻结：

### 胜出显示基线（已实机全项验收 + `hakid RETURN` 35 s 干净退回 Android）

```text
dvfsrc=2 dvfsrc_dram=7 dvfsrc_hrt=113 smi_qos=1 fb_dirty=1 ovl_l1_off=2
```

| 措施 | 实机效果 |
| :--- | :--- |
| **DVFSRC 6400 MHz / 750 mV + HRT=113** (`dvfsrc=2`, `boot-1139/1140`) | LK 移交时 DVFSRC 默认关闭（`BASIC_CONTROL=0x8`）；拉起后**桌面与设置页（含毛玻璃高速滑动）100% 消除闪烁**，视频帧率由 ~20 fps 提升至 ~52 fps |
| **SMI QoS 26 项非路由原厂寄存器** (`smi_qos=1`, `boot-1143`) | 显著减轻 OVL 欠载（四路 OVL 欠载计数在视频后可归零 `0x007fc003`） |
| **帧缓冲脏区差量写入** (`fb_dirty=1`, `boot-1147`) | 跳过 **87%～95%** CPU WC 显存写入，呈现帧率锁稳 **60 fps**，并证伪「CPU 写 `0xfe14e000` 主导闪烁」 |
| **成对关闭冗余 LK OVL0/1 L1 扫描** (`ovl_l1_off=2`, `boot-1149`) | 保留继承的 `MUTEX0/1 REQ=3`，在双路 RDMA 帧尾窗口（`2403→2404`）完成 4-store OFF，先短脉冲恢复再长保持；视频播放闪烁频率肉眼可见改善，退出经 `ovl_l1_off_quiesce` 干净恢复 Android |

### 已证伪退役的假说（避免重复踩坑）

- `smi_qos=2`（`L1ARB=0x1fff`）：开启软限流反而恶化 OVL 欠载（`boot-1144`）。
- `mmsys_sodi=1`（`MMSYS0/1 0xf4=0xf500, 0x400=0x7`）：无改善（`boot-1145`）。
- `larb_ostd=1`（`LARB0/20 p7=0x40, p9=0x26`）：硬件镜像读回 `4040/2626`，略恶化 OVL（`boot-1146`）。
- `ovl_208=2`（四 OVL `+0x208=0x00ffffff`）：对视频闪烁无改善（`boot-1148b`）。

---

## 四、Mali-G610 MC6 PanVK / Metal 安全加固与跨进程同步（Rounds 14–15 & 17）

- **MSAA 4x Resolve 与 Metal 稳定性**：[gpu-panvk-round5-panvk-msaa-resolve.patch](../patches/rounds/gpu-panvk-round5-panvk-msaa-resolve.patch) 打通 PanVK 4× MSAA resolve；[gpu-panvk-round7-drm-close.patch](../patches/rounds/gpu-panvk-round7-drm-close.patch) 与 [gpu-panvk-round7-kernel-bo-release.patch](../patches/rounds/gpu-panvk-round7-kernel-bo-release.patch) 修复 DRM fd 关闭与内核 BO 生命周期泄漏。
- **R14 安全账本与 1-Queue 单 CSG 共享**：
  - [round14-mali-p0-safety-ledger.patch](../patches/rounds/round14-mali-p0-safety-ledger.patch)（已合入 `tree/mtk/mt6895/drivers/gpu/`）：为 CSG 槽位共享建立 P0 安全账本与引用保护。
  - [round14-metal-frontend-once.patch](../patches/rounds/round14-metal-frontend-once.patch)：Metal 前端一次性初始化保护。
  - [round14-panvk-1queue.patch](../patches/rounds/round14-panvk-1queue.patch)：将 PanVK 队列数收束为 1-queue（单 CSG），解决 Mali-G610 仅 4 个硬件 CSG 槽在多 Metal 客户端并发下耗尽的问题。
- **R15 修复项**（均已合入 `tree/`）：
  - `eagl.c` 帧尾 `glBlitFramebuffer` 临时关闭 CoreAnimation 遗留 `GL_SCISSOR_TEST` 并延后至 finish 后统一更新 IOSurface seed（消除半屏时钟残影与竞态花屏）。
  - `hakios.mali610.cpp` 白名单只读 MMIO 探测改用 `ml_io_map_unmappable(..., VM_WIMG_IO)`（修复 `ml_io_map` + `ml_io_unmap` 在 DEVELOPMENT 内核 panic）。
  - `MiniIOMobileFramebuffer.cpp` 跳过 `enabled=0` 空裁剪图层，并在 GPU 等待超时时保持上一帧而非直接呈现半渲染缓冲。
- **R17 跨进程 Mali Fence 时间线**（`boot-1152` 实机已引导通过）：
  - 在 [MiniIOSurface.h](../tree/xnu/files/iokit/Kernel/MiniIOSurface.h) 与 [MiniIOSurface.cpp](../tree/xnu/files/iokit/Kernel/MiniIOSurface.cpp) 新增 `maliPending[4][4]` 多槽位多队列 fence 追踪与 `MiniIOSurfaceCopyUniqueNativeForPreparedMemory()`（按 4 KiB 物理页精确匹配原生 IOSurface），配合 `hakios.mali610.cpp` 补齐 host IOSurface 导入的内核级同步。

---

## 五、当前进行中工作（Round 17+）

1. **系统级 Metal 渐进放行**：当前 `backboardd` 走 Panfrost OpenGL ES、第三方 App 走 PanVK / `HakiosMetal`（`metal=1` 白名单模式）；在完成跨进程 IOSurface fence 与 `boSync` 验收后，计划按 `Preferences → 单个 UIKit App → SpringBoard → backboardd` 分阶段推进。
2. **MT6895 硬件视频解码（VCP/VDEC → VideoToolbox）**：已完成 P0 只读 MMIO 勘测，确认 LK 移交后 VCP 电源域与 SRAM 保持上电，且 20F66 dyld cache 具备 `VTRegisterVideoDecoderWithInfo`；当前正在准备 VCP/VDEC 驱动原型与安全退出路径（不含任何专有固件二进制）。
3. **音频 PCM 输出路由与快充控制**：蓝牙 A2DP 已可用（见 [AUDIO.md](AUDIO.md)），双扬声器 HAL 绑定与 MIPPS 协议快充（见 [CHARGE.md](CHARGE.md)）仍在持续推进中。
