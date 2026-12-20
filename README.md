<div align="center">

# HakiOS on MediaTek Dimensity 8100 (`xaga`)

**把 Apple 开源 XNU 内核与 iOS 16.5 (`20F66`) 用户态运行在联发科天玑 8100（MT6895）真机上**

[![Device](https://img.shields.io/badge/Device-Redmi%20Note%2011T%20Pro%20%2F%20POCO%20X4%20GT%20(xaga)-blue)](#硬件支持矩阵)
[![SoC](https://img.shields.io/badge/SoC-MediaTek%20Dimensity%208100%20(MT6895)-orange)](#硬件支持矩阵)
[![Kernel](https://img.shields.io/badge/Kernel-XNU%2022.5.0%20(ARM64)-lightgrey)](#架构亮点与引导链)
[![Userland](https://img.shields.io/badge/Userland-iOS%2016.5%20(20F66)-black)](#项目简介与当前里程碑)
[![Status](https://img.shields.io/badge/Status-Experimental%20Bring--up-yellow)](#已知局限与进行中工作)
[![License](https://img.shields.io/badge/License-MIT%20%2F%20APSL%202.0-green)](LICENSE)

**简体中文** | [English](README_EN.md)

</div>

---

<p align="center">
  <img src="docs/hero.png" alt="HakiOS on MT6895：iOS 16.5 桌面运行在 Redmi Note 11T Pro (xaga) 真机上" width="100%">
</p>

<details>
<summary>查看更多真机截图（Apple Logo 启动画面与 SpringBoard 桌面）</summary>

| 开机进度条 | SpringBoard 桌面 |
| :---: | :---: |
| <img src="screenshots/01-apple-boot.jpg" alt="Apple Logo 启动画面" width="100%"> | <img src="screenshots/02-springboard.jpg" alt="iOS 16.5 SpringBoard 桌面" width="100%"> |

</details>

> **免责声明与版权合规**：本项目为开源系统移植与内核研究仓库，**不分发任何 Apple 版权文件（IPSW / `system.apfs` / dyld cache / 框架）或 MediaTek / Xiaomi 专有固件二进制与 `.ko` 模块**。开发者需自行准备合法获取的系统镜像并从本人设备提取硬件固件。本项目尚属实验阶段，**不可作为主力机日常使用**。

---

## 目录

- [项目简介与当前里程碑](#项目简介与当前里程碑)
- [已知局限与进行中工作](#已知局限与进行中工作)
- [硬件支持矩阵](#硬件支持矩阵)
- [架构亮点与引导链](#架构亮点与引导链)
- [仓库结构与完整源码索引](#仓库结构与完整源码索引)
- [快速开始：刷入与源码构建](#快速开始刷入与源码构建)
- [深度技术文档导航](#深度技术文档导航)
- [致谢与开源协议](#致谢与开源协议)

---

## 项目简介与当前里程碑

本仓库面向 **Redmi Note 11T Pro / POCO X4 GT**（代号 `xaga`，**MediaTek Dimensity 8100 / MT6895 + Mali-G610 MC6**），基于上游 [HakiOS (`hakios-xnu-kernel`)](https://github.com/oosexgang/hackios-xnu-kernel) 构建了一套**不经过 UEFI** 的裸机 `mtkloader` → XNU 22.5.0 → iOS 16.5（`20F66`）完整移植方案，并支持从运行中的 iOS 通过 `hakid RETURN` 安全链式退回原厂 Android。

### 截至 2026-12-15 真机验证进展

- **8 核 SMP + 4.42 GiB 可用内存**：8 核 ARM64（最高 2.85 GHz）全开；基于实机 `/proc/iomem` 边界将 `XNU_MEM_SIZE` 扩展至 `0x11b000000`（`hw.memsize = 4,747,952,128`，净增 +432 MiB），并同步扩展 `mtkloader` 的 `watcher_l1` 页表（`i < 9`），开机可用内存约 1.15 GiB。
- **UFS HS-G4 闪存与持久化存储**：裸机无 MMU UFS 主机驱动加载 2.32 GiB `system.apfs`；XNU 侧打通 UFS 块设备读写与 `/private/var`（64 GiB）持久化落盘，应用数据、桌面布局与配置跨重启保留。
- **Mali-G610 MC6 CSF GPU 硬件加速**：打通 GPUEB 上电、12 路 MFG 电源域、CSF 固件加载、MMU/CSG/CS 调度与原生 Panthor UAPI：
  - `backboardd` 走 Mesa **Panfrost OpenGL ES** 硬件合成；
  - 第三方应用走 Mesa **PanVK + `HakiosMetal`**（含 4× MSAA resolve、R14 P0 安全账本、D1 **1-queue 单 CSG 共享**，以及 R17 严格 fail-closed 跨进程 `MiniIOSurface` Mali fence 时间线与 `ENOSPC`/`EBUSY` 错误归因）。
- **1080×2460 零闪烁显示 + CSOT 60/90/120/144 Hz 动态刷新率与原生设置 UI**：在 Round 16 基线（`dvfsrc=2 dvfsrc_dram=7 dvfsrc_hrt=113 smi_qos=1 fb_dirty=1 ovl_l1_off=2`）之上，`boot-1318c` 根治左上角局部闪烁（`ghost_hi=960` + `ovl4_int`/`rdma0` 欠载）；`boot-1321b` 针对真机 **CSOT 华星光电**（`csot_l16_42_02_0a`，`panel_opt=0x53`）打通 **60 / 90 / 120 / 144 Hz 动态切换**（`sw=8 rb=0` 零回滚，实测 `60.6 / 93.6 / 120 / 145.1 Hz`，144 Hz CoreAnimation/Metal 120 帧 `diff=0`，85 °C 自动高温降频至 60 Hz）及原生 iOS「设置」刷新率面板（`HakiOSDisplayHz.bundle` + `hakios_hz_helper` 持久化）。同时保持连续 **3/3 次 `hakid RETURN`（28–29 s）零花屏干净退回原厂 Android**。
- **MT6895 1080p H.264 & 720p HEVC Main10 HDR10 硬件解码 + Mali-G610 Metal 渲染（`boot-1320` 实机 PASS）**：零专有二进制依赖，在纯 C99 核内驱动 [hakios.mt6895_vcp_core.c](tree/mtk/mt6895/drivers/vdec/hakios.mt6895_vcp_core.c) 与 Metal 视频管线 [hakios_video_metal.m](tree/userland/src/hakios_video_metal.m) 上打通真机端到端硬件解码与 GPU 呈现：
  - **1080p H.264 (`M2CS`, `1920×1080`)**：4/4 帧 I420 CRC32 比特精确（`err=0`），Metal `M2CS→M21S→NV12→BT709`（`meanGpu=145.91ms`，`maxBGRAErr=1`，`badBGRA=0`）+ `kHakiosShow` 呈现 PASS；
  - **720p HEVC Main10 HDR10 (`MTST`, 10-bit `1280×720`)**：`P010` 比特精确，Metal `MTST→P010→P3+EDR`（`meanGpu=116.98ms`，`maxBGRAErr=1`，`maxEDRErr=0.0168`，`peakEDR=25.438x`，`nan=0`）+ `kHakiosShow` 呈现 PASS。
- **无线、蓝牙与外设全线跑通**：MT6637 CONNSYS **Wi-Fi (`en1`)** 可连接公网并支持 2.4G ↔ 5G 切换；**蓝牙 A2DP** 可配对耳机正常出声并响应音量加减；**USB CDC-ECM** 网络与 `hakid` 远程维护可用；Novatek NT36672E 多点触控（含看门狗复位自动重载固件）、电源/音量键、背光调光与 `AppleSmartBattery` 电量/VBUS 遥测均已在真机验证。
- **第三方 iOS 应用与中文字体**：完成本地安装注册工具链与 **PingFang 36 字重**（SC/TC/HK，仅 +53 KiB，CoreText 36/36 通过）修复；实机可流畅运行第三方 Flutter/iOS 应用（如 **PiliPlus**，含中文渲染与 `TextureSW` 视频播放）。

> 2026-12-01 ～ 12-15 各轮实机数据与详细记录见 [`docs/RECENT-MILESTONES.md`](docs/RECENT-MILESTONES.md)；2026-12-20 ～ 12-21 的 Wi-Fi 5 处协议修复、VCP EOF drain 与“脏 VCP 拒绝 RETURN”安全线见 [`docs/handoff-20261221.md`](docs/handoff-20261221.md)。

### 2026-12-20 ～ 12-21 真机更新

- **Wi-Fi STA 修复（可连 WPA2 / 可扫 5G）**：对照 MTK gen4m 修掉 5 处协议 bug——管理帧队列 `MCU_Q0→MCU_Q1`（Auth 帧不再 `TX_DONE status=3 MPDU_ER`）、国家码 `"NC"→"CN"`（0x4E43，5G 子带进监管域）、BSS RLM 字段偏移（short slot 82 / TxNss 88 / RxNss 89）、STA record `u2PfmuId` 96→94。真机 `JOIN COMPLETE! en1 LINK UP (wpa2=1)` 并跑通 TLS 流量。
- **EOF DRAIN 补齐尾帧**：新 `VCPIOC_STREAM_DRAIN` 发 A004 DRAIN 等 B004 ACK，drain 模式放行 `READ_FRAME` 连续弹 FIFO，`hk_vt_drain()` 轮询取尾帧；`regen_feed.bin` 真机 emit 90/90（`ff=90/90/0`）。
- **设备不再“开机 10 分钟后卡死”**：`loader_return_after=600` 定时 RETURN 与手动 `RETURN` 在停其他 CPU/停机动作**之前**先做 `hakios_vcp_can_return()` 预检，VCP 脏态直接拒绝返回、系统继续在线（日志 `hlog: return refused before teardown; system stays up`）。

---

## 已知局限与进行中工作

| 项目 | 当前进展与说明 |
| :--- | :--- |
| **硬件视频解码（VCP/VDEC → VideoToolbox）** | 🟡 **1080p H.264 & 720p HDR10 硬解 + Metal 呈现已实机 PASS，应用层接入推进中**：`boot-1320` 已在真机验收 1080p H.264（`M2CS` 4/4 bit-exact）与 720p HEVC Main10 HDR10（`MTST→P010→P3+EDR`）硬件解码及 Mali-G610 Metal 呈现；下一步推进 `VideoToolbox` / 第三方播放器默认硬解挂载与更高规格（1080p/4K HEVC）验证。 |
| **系统级 Metal 渐进放行** | 🚧 **分阶段推进中**：当前采用 `metal=1` 白名单模式（第三方 App 走 Metal/PanVK，`backboardd` 走 Panfrost GLES）；正在收口跨进程 host IOSurface fence 与 `boSync` 一致性，随后按 `Preferences → 单个 UIKit App → SpringBoard → backboardd` 放行。 |
| **内置双扬声器输出** | ✅ **双扬声器 PCM 已正常出声**：AFE I2S3 → 双 TFA9873 功放与音频路由/限幅驱动已接通，PiliPlus 视频声音与 USB 充电提示音效实机验证正常（见 [`docs/AUDIO.md`](docs/AUDIO.md)）。 |
| **快充协议控制** | 🟡 **遥测已通，控制待补**：当前按 MT6375 默认 5 V / 500 mA 充电；TCPC PD 协商、SC8561 电荷泵与 MIPPS 67 W 协议控制尚在规划中（见 [`docs/CHARGE.md`](docs/CHARGE.md)）。 |
| **蜂窝基带与相机** | 🚧 **ISP 探针首通，采集与基带未实现**：`boot-1317b` 已完成 Wave 17 `camera_isp` 核内探针实机验证；尚无完整相机成像流，无蜂窝通话/移动数据。 |

---

## 硬件支持矩阵

| 模块 | 芯片 / 接口 | 状态 | 对应源码 |
| :--- | :--- | :---: | :--- |
| **裸机引导与回退** | LK → `mtkloader` → XNU（无 UEFI），`hakid RETURN` 回 Android（VCP 脏态拒绝返回保系统在线） | ✅ | [`mtkloader.c`](tree/mtk/loader/mtkloader.c) · [`board.h`](tree/mtk/mt6895/loader/board.h) · [`loader_return.c`](tree/xnu/files/osfmk/arm64/loader_return.c) |
| **CPU / 内存** | 8 核 ARM64 SMP（2.85 GHz）+ 4.42 GiB RAM | ✅ | [`board.h`](tree/mtk/mt6895/loader/board.h) · [`mtkloader.c`](tree/mtk/loader/mtkloader.c) · [`round11-loader-a1-442g.patch`](patches/rounds/round11-loader-a1-442g.patch) |
| **UFS 存储与持久化** | UFS HS-G4 双通道，`xnusys` 系统盘 + `/private/var` 读写落盘 | ✅ | [`ufs.h`](tree/mtk/loader/ufs.h) · [`ufs_loader_guard.h`](tree/mtk/loader/ufs_loader_guard.h) · [`init.c`](tree/userland/src/init.c) |
| **显示与高刷控制** | CSOT 1080×2460 零闪烁 + **60/90/120/144 Hz 动态切换** + 温控钳位 + 原生 iOS 设置 UI | ✅ | [`hakios.mt6895_disp_hz.c`](tree/mtk/mt6895/drivers/display/hakios.mt6895_disp_hz.c) · [`MiniIOMobileFramebuffer.cpp`](tree/xnu/files/iokit/Kernel/MiniIOMobileFramebuffer.cpp) · [`disp_hz/`](tree/userland/src/disp_hz/hakios_hz_helper.c) · [`hakios.mt6895_backlight.c`](tree/mtk/mt6895/drivers/display/hakios.mt6895_backlight.c) |
| **GPU（GLES / Vulkan / Metal）** | Mali-G610 MC6 CSF（Panthor UAPI + Panfrost GLES + PanVK 1-queue + `HakiosMetal`） | 🟡 | [`hakios.mali610.c`](tree/mtk/mt6895/drivers/gpu/hakios.mali610.c) · [`hakios.mali610.cpp`](tree/mtk/mt6895/drivers/gpu/hakios.mali610.cpp) · [`eagl.c`](tree/userland/src/eagl.c) · [`userland/gpu/`](tree/userland/gpu/metal/HakiosMetalPlugin.mm) |
| **触控屏** | Novatek NT36672E SPI（多点触控 + WDT 自动重载固件） | ✅ | [`hakios.nvt.c`](tree/mtk/mt6895/drivers/input/hakios.nvt.c) · [`mknvtfw.py`](tree/mtk/tools/mknvtfw.py) |
| **物理按键与 PMIF** | MT6895 Keypad + MT6363 SPMI/PMIF（电源键、音量上下） | ✅ | [`hakios.mt6895_keys.c`](tree/mtk/mt6895/drivers/input/hakios.mt6895_keys.c) · [`hakios.mt6895_pmif.c`](tree/mtk/mt6895/drivers/core/hakios.mt6895_pmif.c) · [`hakios.input.c`](tree/drivers/input/hakios.input.c) |
| **Wi-Fi** | MT6637 CONNSYS / CONNAC2X（`en1` 公网 + 2.4G/5G 切换） | ✅ | [`hakios.mt6895_connsys.c`](tree/mtk/mt6895/drivers/net/hakios.mt6895_connsys.c) · [`hakios.apple80211.c`](tree/drivers/wifi/hakios.apple80211.c) · [`wlan/os/xnu/`](tree/mtk/mt6895/drivers/net/wlan/os/xnu/os_xnu/hakios_gen4m_kal_xnu.c) |
| **蓝牙与 A2DP 音频** | MT6637 BTIF + Skywalk HCI 桥接（A2DP 耳机出声与音量调节） | ✅ | [`hakios.mt6895_bt.c`](tree/mtk/mt6895/drivers/net/hakios.mt6895_bt.c) · [`hakios_mt6895_bt_wmt.h`](tree/mtk/mt6895/drivers/net/hakios_mt6895_bt_wmt.h) |
| **USB Gadget & 维护守护** | MTU3 USB CDC-ECM（`en0`）+ `hakid`（TCP `:2222`） | ✅ | [`hakios.mt6895_usb.c`](tree/mtk/mt6895/drivers/usb/hakios.mt6895_usb.c) · [`hakid.c`](tree/userland/src/hakid.c) · [`net_test.m`](tree/userland/src/net_test.m) |
| **电池与电源管理** | NFG1000B 电量计（I²C-7）+ MT6375（I²C-5）+ `AppleSmartBattery` | 🟡 | [`hakios.power.c`](tree/mtk/mt6895/drivers/net/hakios.power.c) · [`hakios.battery.cpp`](tree/mtk/mt6895/drivers/net/hakios.battery.cpp) · [`hakios.mt6895_chg_arbiter.c`](tree/mtk/mt6895/drivers/net/hakios.mt6895_chg_arbiter.c) · [`hakios.mt6895_i2c.c`](tree/mtk/mt6895/drivers/i2c/hakios.mt6895_i2c.c) |
| **耳机插拔 / 扬声器音频** | MT6368 ACCDET + AFE I2S3 / 双 TFA9873（PCM 播放、视频声音、USB 提示音实机正常） | ✅ | [`hakios.mt6895_headset.c`](tree/mtk/mt6895/drivers/audio/hakios.mt6895_headset.c) · [`test-headset.py`](tree/mtk/tools/test-headset.py) |
| **视频硬解（VCP/VDEC + Metal）** | **1080p H.264 (`M2CS`) + 720p HEVC Main10 HDR10 (`MTST→P3+EDR`) 实机 PASS**（VideoToolbox 接入中） | 🟡 | [`hakios.mt6895_vcp_core.c`](tree/mtk/mt6895/drivers/vdec/hakios.mt6895_vcp_core.c) · [`hakios.mt6895_vcp.c`](tree/mtk/mt6895/drivers/vdec/hakios.mt6895_vcp.c) · [`hakios_video_metal.m`](tree/userland/src/hakios_video_metal.m) · [`metal_nv12.m`](tree/tools/tests/metal_nv12.m) |
| **基带 / 相机** | DPMAIF 基带（未实现）/ `camera_isp` 探针实机 PASS（成像流待开发） | 🚧 | [`hakios.mt6895_cell.c`](tree/mtk/mt6895/drivers/net/hakios.mt6895_cell.c) · [`hakios.mt6895_camera_isp.c`](tree/mtk/mt6895/drivers/core/hakios.mt6895_camera_isp.c) |

> 图例：✅ 实机验证可用 · 🟡 核心可用，进阶特性推进中 · 🚧 开发中 · ⬜ 未开始

---

## 架构亮点与引导链

与上游高通机型（走 UEFI → `xnuloader` → XNU）不同，MT6895 平台**完全绕过 UEFI**：原厂 LK 直接将 `boot_a` 内的裸机 `mtkloader` 加载到 `0x40000000` 执行，同时在镜像前部保留原厂 Android 内核作为安全退路。

```text
Stock LK (未修改的 Bootloader)
  └─ boot_a (Android Boot Image v4, 由 pack_xaga.py / chainboot.py 组装)
       ├─ [0x040000] 原厂 Android Image ──◄── chain_android()（超时或 hakid RETURN 安全回退）
       ├─ mtkloader (裸机 ARM64, MMU 关闭)
       │    ├─ UFS HS-G4 双通道加载 system.apfs + 8 MiB logbook 持久化区
       │    ├─ 映射 4.42 GiB DRAM (0x100000000..0x21b000000) 与 watcher_l1 (i < 9)
       │    └─ 构造 Apple DeviceTree + boot_args → 跳入 XNU
       └─ XNU 22.5.0 (Darwin ARM64, 8 核 SMP)
            ├─ 平台驱动：Mali-G610 / CONNSYS Wi-Fi & BT / NT36672E / MTU3 / I2C / PMIF / Power
            ├─ MiniIOMobileFramebuffer + MiniIOSurface (DVFSRC / SMI QoS / fb_dirty / Mali fence)
            └─ /sbin/launchd → init → iOS 16.5 (20F66) 用户态
                 ├─ backboardd (Mesa Panfrost OpenGL ES via eagl.c)
                 ├─ 第三方 App (Mesa PanVK 1-queue + HakiosMetal.bundle)
                 └─ hakid (TCP :2222 调试/日志/安全 RETURN)
```

---

## 仓库结构与完整源码索引

本仓库将全部移植源码按上游 `hakios-xnu-kernel`（`mtk` 分支）的 **1:1 目录结构** 组织在 [`tree/`](tree/MANIFEST.md)，独立补丁归档于 [`patches/`](patches/README.md)：

```text
hakios-xaga/
├── README.md / README_EN.md        # 中/英双语主页
├── INSTALL.md                      # 刷机五步走 + 源码构建与救砖指南
├── tree/                           # 截至 2026-12-15 完整可复现源码覆盖树（详见 tree/MANIFEST.md）
│   ├── devices/xaga/               # xaga 设备配置与默认 boot-args
│   ├── configs/                    # boot-args.lst 参数注册表
│   ├── mtk/
│   │   ├── loader/                 # 裸机 mtkloader（4.42 GiB / UFS HS-G4 / 租约保护 / logbook）
│   │   ├── mt6895/
│   │   │   ├── configs/ & loader/  # mt6895.config、soc.conf、board.h
│   │   │   └── drivers/            # gpu / vdec / display / input / net(+wlan) / usb / i2c / core / audio
│   │   └── tools/                  # pack_xaga.py、chainboot.py、gpt-carve.py、mk*fw.py、单测
│   ├── drivers/                    # 通用 HakiOS 驱动改动（apple80211 / input / stubs / gpueb-ipi）
│   ├── xnu/                        # XNU 补丁与内核文件（MiniIOSurface / MiniIOMobileFramebuffer / loader_return）
│   ├── userland/                   # eagl.c / hakid.c / init.c / inject* / installapp / gpu(darwin-drm+Metal+Vulkan)
│   ├── tools/                      # Mesa Panfrost/PanVK 适配、hakios-drm、font_trim.py、make-kernel.sh、APFS 工具
│   └── sysimage/                   # iOS 16.5 (20F66) 用户态提取与 36 字重 PingFang 处理脚本
├── patches/                        # 补丁集合（详见 patches/README.md）
│   ├── 0001-upstream-changes.patch # 对上游既有文件的基础修改补丁
│   └── rounds/                     # Round 1–15 独立增量补丁（含 PanVK 1-queue / MSAA / PingFang / 4.42G / R14-15）
├── tools/                          # 本仓库宿主机 CI 与设备探针（check-wireless.sh、xaga_wireless_host_test.c 等）
├── docs/                           # 深度技术文档与历史归档
├── screenshots/                    # 真机实拍图
└── release/                        # Release 镜像 SHA-256 校验文件
```

- 完整文件清单与固件提取指引：[`tree/MANIFEST.md`](tree/MANIFEST.md)
- 全部 17 份 Round 增量补丁索引：[`patches/README.md`](patches/README.md)

---

## 快速开始：刷入与源码构建

### 方式一：快速刷入体验（五步走）

从 [Releases](../../releases) 获取 `hakios-xaga-boot_a.img`，自备 iOS 16.5（`20F66`）`system.apfs`，按 **[`INSTALL.md`](INSTALL.md)** 执行：
**备份 `boot_a` → 备份 GPT → 切分 `xnusys` → 写入 `system.apfs` → `fastboot flash boot_a`**。

### 方式二：从源码编译与宿主机验证

```bash
# 1. 克隆上游 HakiOS (mtk 分支) 并叠加本仓库源码
git clone -b mtk https://github.com/oosexgang/hackios-xnu-kernel.git hakios-mtk
cd hakios-mtk
git apply /path/to/hakios-xaga/patches/0001-upstream-changes.patch
cp -a /path/to/hakios-xaga/tree/. ./

# 2. 从本机 /vendor/firmware/ 提取触控/Mali/CONNSYS 固件头（详见 tree/MANIFEST.md）
python3 mtk/tools/mknvtfw.py  <novatek_ts_fw.bin> drivers/input/hakios.nvt_fw.h
python3 mtk/tools/mkmalifw.py <mali_csffw.bin>    drivers/gpu/hakios.mali610_fw.h

# 3. 编译 4.42 GiB loader、XNU 内核与用户态，并用 pack_xaga.py 打包
DEVICE=xaga ./mtk/loader/build.sh
LC_ALL=C XNU_SRC=/path/to/xnu-src bash tools/make-kernel.sh -j"$(nproc)"
./userland/build.sh
```

在本仓库根目录可直接运行**无手机宿主机无线驱动自检**（含 `-Werror` 头文件/驱动语法检查与 EMI/NVDATA/BT/DHCP/ARP 协议单测）：

```bash
sh tools/check-wireless.sh
```

完整构建、Vulkan/Metal 编译与救砖步骤请阅读 **[`INSTALL.md`](INSTALL.md)** 与 **[`docs/GPU-PORT-GUIDE.md`](docs/GPU-PORT-GUIDE.md)**。

---

## 深度技术文档导航

| 主题 | 文档 | 内容概要 |
| :--- | :--- | :--- |
| **近期总览** | [`docs/RECENT-MILESTONES.md`](docs/RECENT-MILESTONES.md) | 2026-12-01 ～ 12-08：4.42 GiB 内存、PingFang 36 字重、干净 `RETURN`、R14–17 GPU 与 VCP/VDEC P1a–P2a 真机里程碑 |
| **GPU 硬件加速** | [`docs/GPU.md`](docs/GPU.md) · [`docs/GPU-PORT-GUIDE.md`](docs/GPU-PORT-GUIDE.md) · [`docs/GPU-REFERENCE-MATERIALS.md`](docs/GPU-REFERENCE-MATERIALS.md) | Mali-G610 MC6 Vulkan & Metal 闭环、Panthor UAPI 接口与跨 SoC 移植指南 |
| **显示与刷新率** | [`docs/DISPLAY.md`](docs/DISPLAY.md) · [`docs/display/XAGA-SCANOUT-PLAN.md`](docs/display/XAGA-SCANOUT-PLAN.md) · [`docs/display/STATUSBAR-PROVIDER.md`](docs/display/STATUSBAR-PROVIDER.md) | 144 Hz / 126 fps 双缓冲、彩色壁纸与 scanout 架构规划 |
| **无线与蓝牙** | [`docs/WIRELESS.md`](docs/WIRELESS.md) | MT6895 CONNSYS 电源域、POS Part 3 与 MT6637 A-die Bring-up |
| **电源、电池与快充** | [`docs/POWER.md`](docs/POWER.md) · [`docs/CHARGE.md`](docs/CHARGE.md) | I²C 电量/充电采样、`AppleSmartBattery` 与通往 67 W MIPPS 快充路线 |
| **音频链路** | [`docs/AUDIO.md`](docs/AUDIO.md) | 蓝牙 A2DP 出声验证与双扬声器 TFA9873 / HAL 绑定分析 |
| **存储与文件系统** | [`docs/UFS.md`](docs/UFS.md) · [`docs/localstorage-ab/README.md`](docs/localstorage-ab/README.md) · [`docs/headset-wip/STORAGE-CAPACITY-2026-11-21.md`](docs/headset-wip/STORAGE-CAPACITY-2026-11-21.md) | 裸机 UFS HS-G4 驱动、`/private/var` 持久化与 Files LocalStorage 排查 |
| **板级常量与调试** | [`docs/BOARD.md`](docs/BOARD.md) · [`docs/DEBUGGING.md`](docs/DEBUGGING.md) · [`docs/speedup/README.md`](docs/speedup/README.md) | 板级地址出处、无串口 `logbook` / `/dev/hlog` 取证与启动提速 |
| **近两轮交接与状态** | [`docs/handoff-20261220.md`](docs/handoff-20261220.md) · [`docs/handoff-20261221.md`](docs/handoff-20261221.md) | 2026-12-20 设备交接与 12-21 实测结论：Wi-Fi 修复、VCP EOF drain、脏态拒绝 RETURN、镜像/回滚/设备切换脚本 |
| **早期归档与踩坑** | [`docs/BRINGUP-LOG.md`](docs/BRINGUP-LOG.md) · [`docs/GPU-HISTORY.md`](docs/GPU-HISTORY.md) · [`docs/BREAKTHROUGH-16K-PAGE-BUG.md`](docs/BREAKTHROUGH-16K-PAGE-BUG.md) | 2026-11 早期完整 bring-up 历程、16K/4K 页表步进 Bug 与早期 MCU 排查记录 |

---

## 致谢与开源协议

### 致谢

- **[HakiOS (`hakios-xnu-kernel`)](https://github.com/oosexgang/hackios-xnu-kernel)**：提供上游 XNU 22.5.0 ARM64 移植基座、`mtk` 分支框架、`MiniIOMobileFramebuffer` / `MiniIOSurface` 与用户态引导基础设施。
- **Mesa（Panfrost / PanVK）**、**[MaliMetal](https://github.com/Ken-u/MaliMetal)** 与 **[metal2vulkan](https://github.com/steelbrain/metal2vulkan)**：支撑 Mali-G610 MC6 上的 OpenGL ES、Vulkan 与 Metal 渲染栈。
- **MediaTek Linux 主线社区与 `xaga` 开源内核维护者**：提供 MT6895 电源域、时钟、CONNSYS、GPUEB 与显示管线参考依据。

### 开源协议

- 本仓库原创代码（MT6895 平台驱动、裸机 UFS 驱动、工具脚本与文档）采用 **[MIT License](LICENSE)** 开源。
- 衍生自 Apple 开源 XNU 的文件保留其原 **APSL 2.0** 协议；衍生自上游 `hakios-xnu-kernel` 及第三方参考源码的文件各自保留原始协议头，详见对应源码注释与 [`LICENSE`](LICENSE)。
