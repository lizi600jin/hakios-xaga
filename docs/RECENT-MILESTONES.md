# 近期实机里程碑（2026-12-01 ～ 2026-12-08）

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

## 五、2026-12-08 真机突破：干净 `RETURN` 修复与 VCP/VDEC P1a → P2a 全阶段闭环（Round 17）

### 1. 彻底解决 `hakid RETURN` 花屏、卡死与 Android 黑屏（3/3 真机 PASS）

针对 `RETURN` 回退偶发花屏、`ufs-read guard` 挂死及退回 Android 无画面问题，定位并一次修复三处根因：

- **保留 BL31 DVFSRC 引导锁**：在 [hakios.mt6895_i2c.c](../tree/mtk/mt6895/drivers/i2c/hakios.mt6895_i2c.c) 中当 `mode==2 && target_dram>=7` 时跳过一次性 BL31 `MTK_SIP_DVFSRC_START`，保持 `SW_BW_6=0x3ff`（6400 MHz / 750 mV）跨越 `mtkloader` 与 Android 早期引导，交由 Android `mtk_dvfsrc_start.ko` 在 `late_initcall` 正常释放并动态降频。
- **停核前 RDMA 帧尾恢复 OVL0/1 L1**：新增 `hakios_mt6895_ovl_prepare_return()` 在双路 RDMA 帧尾窗口（`2400 < out_y < 2460`）且停核前成对恢复 OVL L1，消除 `BYPASS_SHADOW=1` 中途改写引发的撕裂花屏。
- **停核前无锁排空 UFS `twoblock` 活动租约**：在 [hakios.mt6895_ufs_twoblock.c](../tree/xnu/files/bsd/dev/ufs_twoblock/hakios.mt6895_ufs_twoblock.c)、[hakios.mt6895_usb.c](../tree/mtk/mt6895/drivers/usb/hakios.mt6895_usb.c) 与 [loader_return.c](../tree/xnu/files/osfmk/arm64/loader_return.c) 中接入 `__ATOMIC_SEQ_CST` 准入拦截与 `hakios_mt6895_ufs_twoblock_stop()`，避免停核打断活动 UFS I/O 触发 `UR_POISONED`。
- **真机验收**（`boot-1169` / `boot-1170` / `boot-1171`）：连续 **3/3 次 `RETURN`（29 s / 28 s / 29 s）零花屏、Android 正常亮屏显示、动态调频恢复正常**。

### 2. Mali-G610 跨进程同步加固（`mali_surf_xwait`）

- 在 [hakios.mali610.cpp](../tree/mtk/mt6895/drivers/gpu/hakios.mali610.cpp) 中实现严格 fail-closed `mali_surf_xwait`（附加微秒分桶直方图遥测，映射 `ENOSPC`/`EBUSY` 避免槽位耗尽误报），宿主机 [test_r17_spec_a.cpp](../tree/tools/tests/test_r17_spec_a.cpp) **9/9 PASS**，真机 `metal_smoke` / `metal_render_smoke` 与长稳运行零回归。

### 3. MT6895 VCP/VDEC 硬件解码驱动 Bring-up（P1a → P1b → P2a 真机验证）

新增纯 C99 核内驱动 [hakios.mt6895_vcp_core.h](../tree/mtk/mt6895/drivers/vdec/hakios.mt6895_vcp_core.h)、[hakios.mt6895_vcp_core.c](../tree/mtk/mt6895/drivers/vdec/hakios.mt6895_vcp_core.c)、[hakios.mt6895_vcp.c](../tree/mtk/mt6895/drivers/vdec/hakios.mt6895_vcp.c)、用户态控制工具 [vcpctl.c](../tree/userland/src/vcpctl.c) 与 **10 套宿主机 ASan+UBSan 故障注入测试** [test_r17_vcp_p1a.c](../tree/tools/tests/test_r17_vcp_p1a.c)（10/10 PASS），在不触碰 `DISP IOMMU (0x1e802000)` 与 `LARB NON_SEC_CON` 红线的前提下完成以下真机里程碑（均采用冷复位隔离，未发 `RETURN`）：

| 阶段 | 真机镜像 | 实测结果（零 MDP IOMMU 故障） |
| :--- | :---: | :--- |
| **P1a-1 EL2 hyp MDP IOMMU** | `boot-1160` | 探测 `0xbb00ffa4=1`（GenieZone hyp 模式），注册 6 条 `type=1` 域规则（`0xbb00ffa5`），完成 8 区 `domain 7` 页表 + `0xbb00ffa7` 同步 + TLBI + 清理恢复 |
| **P1a-2 VCP 启动 `READY1`** | `boot-1165..1167` | 通过 `0xc2000514` 初始化 bank1..4 并关中断，`DAPC_ON` → `mmup_sel 0→5` → `RESET_RELEASE`，稳定在 **~13–16 ms** 收到 `READY1 0x40000` |
| **P1b `QUERY8` / `QUERY9`** | `boot-1170` | 经 `mbox0` 完成 `A006→C005/t6→D005→B006`：`QUERY8`（1536 B / 30 项，含 `NV12/MM21` 等 19 种输出与 `H264/H265/HEIF/VP90/AV10` 等 10 种编码）与 `QUERY9`（4608 B / 9 项，H.264 4K `4096×2176`）均 `rc=0` PASS |
| **P2a 协议生命周期** | `boot-1175` | `A000 INIT → C005/t6 → C009/D008 (×4 命中 H.264) → C005/t0 (×2 / 10 页 MDP d8) → B000 VSI → A003 DEINIT → C006/D006 (仅逻辑释放) → B003`，全链路 11 条 RX **`rc=0`（`4149 us`）** |
| **P2a-power `VDE0/VDE1` 上下电** | `boot-1176` | 严格按 `mtk-scpsys-mt6895` PD21/PD22 表执行 `VDE0→VDE1` 上电（`0x1112 → 0xc000000d`，LARB subsys CG=1，四级 `infracfg` bus-protect 逆序解除）→ 只读校验 → 逆序 `VDE1→VDE0` 下电（回落 `0x1112`，四级 STA 全 ACK），**`396 us` PASS**，共享父域 `MM_INFRA` 无影响 |
| **P2a-header-parse 探针** | `boot-1177` | `A005 SET_PARAM type=1`（`B005 status=0` PASS）+ `MDP d0 (0x04000000)` 1 页 64×64 H.264 `SPS+PPS` 直接 `0xbb00ffa7`（无 `ffa5`，`r0=0` PASS）+ `A001` 续分 4 个 `d8` 工作槽（`c5t0=6/14p`）并采集只读 `vcp_bus_tracker (0x1ec52000)` |

---

## 六、当前进行中工作（Round 17+）

1. **MT6895 硬件视频解码 P2b（单帧像素解码 → VideoToolbox）**：已完成 P1a/P1b/P2a 全部基础门控；下一步需将 `VDE0/VDE1` 上下电与 `A001` 首头解析联调，并收口 `UBE_LAT`（`LARB5 / DISP IOMMU 0x1e802000`）隔离证明与 `hart0`（`pc0=0xb790`）完整停机路径。
2. **系统级 Metal 渐进放行**：结合真机多客户端交互采样 `mali: xwait` 延迟直方图，按 `Preferences → MobileSafari / 单个 UIKit App → SpringBoard → backboardd` 分阶段推进。
3. **音频 PCM 输出路由与快充控制**：蓝牙 A2DP 已可用（见 [AUDIO.md](AUDIO.md)），双扬声器 HAL 绑定与 MIPPS 协议快充（见 [CHARGE.md](CHARGE.md)）仍在持续推进中。
