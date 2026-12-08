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

### 截至 2026-12-08 真机验证进展

- **8 核 SMP + 4.42 GiB 可用内存**：8 核 ARM64（最高 2.85 GHz）全开；基于实机 `/proc/iomem` 边界将 `XNU_MEM_SIZE` 扩展至 `0x11b000000`（`hw.memsize = 4,747,952,128`，净增 +432 MiB），并同步扩展 `mtkloader` 的 `watcher_l1` 页表（`i < 9`），开机可用内存约 1.15 GiB。
- **UFS HS-G4 闪存与持久化存储**：裸机无 MMU UFS 主机驱动加载 2.32 GiB `system.apfs`；XNU 侧打通 UFS 块设备读写与 `/private/var`（64 GiB）持久化落盘，应用数据、桌面布局与配置跨重启保留。
- **Mali-G610 MC6 CSF GPU 硬件加速**：打通 GPUEB 上电、12 路 MFG 电源域、CSF 固件加载、MMU/CSG/CS 调度与原生 Panthor UAPI：
  - `backboardd` 走 Mesa **Panfrost OpenGL ES** 硬件合成；
  - 第三方应用走 Mesa **PanVK + `HakiosMetal`**（含 4× MSAA resolve、R14 P0 安全账本、D1 **1-queue 单 CSG 共享**，以及 R17 严格 fail-closed 跨进程 `MiniIOSurface` Mali fence 时间线与 `ENOSPC`/`EBUSY` 错误归因）。
- **1080×2460 显示带宽优化、桌面零闪烁与干净 `RETURN` 回退**：冻结 Round 16 实机基线 `dvfsrc=2 dvfsrc_dram=7 dvfsrc_hrt=113 smi_qos=1 fb_dirty=1 ovl_l1_off=2`——拉起 DVFSRC 6400 MHz / 750 mV 与 26 项原厂 SMI QoS、`fb_dirty=1` 跳过 87%～95% 显存写入、在双路 RDMA 帧尾窗口成对关闭冗余 LK OVL0/1 L1 扫描，实现**桌面与设置毛玻璃高速滑动零闪烁**（144 Hz 面板双缓冲亦已实测 126 fps）。2026-12-08 修复 `RETURN` 回退三处根因（保留 BL31 `SW_BW_6=0x3ff` 6400 MHz 引导锁、停核前在 RDMA 帧尾恢复 OVL0/1 L1、停核前无锁排空 UFS `twoblock` 活动租约），真机连续 **3/3 次 `hakid RETURN`（28–29 s）零花屏干净退回原厂 Android 且显示正常**。
- **MT6895 VCP/VDEC 硬件解码地基（P1a → P1b → P2a 真机验证）**：零专有二进制依赖，在纯 C99 核内驱动 [hakios.mt6895_vcp_core.c](tree/mtk/mt6895/drivers/vdec/hakios.mt6895_vcp_core.c) 上完成 GenieZone EL2 hyp 模式 MDP IOMMU（`0xbb00ffa4/ffa5/ffa7` + TLBI）、VCP `READY1 0x40000` 启动、`mbox0` VDEC `QUERY8/QUERY9` 能力枚举（10 种编码含 `H264/H265/VP90/AV10` 4K + 19 种输出含 `NV12/MM21`）、完整 H.264 实例生命周期 `A000 INIT → C005/t6 → C009/D008 → C005/t0 (MDP d8) → B000 VSI → A003 DEINIT → C006/D006 → B003`（4.1 ms 零 IOMMU fault）、独立 `VDE0/VDE1` 电源域安全上下电闭环（`396 us`），以及 `A005/type=1` + `MDP d0 (0x04000000)` `0xbb00ffa7` 首头探针（宿主机 ASan+UBSan **10/10** + Spec-A **9/9** 全部通过）。
- **无线、蓝牙与外设全线跑通**：MT6637 CONNSYS **Wi-Fi (`en1`)** 可连接公网并支持 2.4G ↔ 5G 切换；**蓝牙 A2DP** 可配对耳机正常出声并响应音量加减；**USB CDC-ECM** 网络与 `hakid` 远程维护可用；Novatek NT36672E 多点触控（含看门狗复位自动重载固件）、电源/音量键、背光调光与 `AppleSmartBattery` 电量/VBUS 遥测均已在真机验证。
- **第三方 iOS 应用与中文字体**：完成本地安装注册工具链与 **PingFang 36 字重**（SC/TC/HK，仅 +53 KiB，CoreText 36/36 通过）修复；实机可流畅运行第三方 Flutter/iOS 应用（如 **PiliPlus**，含中文渲染与 `TextureSW` 视频播放）。

> 2026-12-01 ～ 12-08 各轮实机数据与详细记录见 [`docs/RECENT-MILESTONES.md`](docs/RECENT-MILESTONES.md)。

---

## 已知局限与进行中工作

| 项目 | 当前进展与说明 |
| :--- | :--- |
| **硬件视频解码（VCP/VDEC → VideoToolbox）** | 🚧 **P2a 实机闭环，P2b 像素解码门控中**：已完成真机 P1a（EL2 hyp MDP IOMMU + `READY1 0x40000`）、P1b（`QUERY8/9` 全量解码能力）、P2a 协议生命周期（`A000→B000→A003→B003`，含 MDP `d8` 工作区）、P2a-power（`VDE0/VDE1` 安全上下电 `396 us`）及 `A005/t1` + `MDP d0` 映射；待收口 P2b（`UBE_LAT`/DISP 隔离、`VDE0/1` 联调单帧像素解码与 `hart0` 完整 halt），当前应用视频仍走软解。 |
| **系统级 Metal 渐进放行** | 🚧 **分阶段推进中**：当前采用 `metal=1` 白名单模式（第三方 App 走 Metal/PanVK，`backboardd` 走 Panfrost GLES）；正在收口跨进程 host IOSurface fence 与 `boSync` 一致性，随后按 `Preferences → 单个 UIKit App → SpringBoard → backboardd` 放行。 |
| **内置双扬声器输出** | 🟡 **蓝牙 A2DP 已出声**：硬件侧 AFE I2S3 → 双 TFA9873 功放已实测发声，但 iOS 用户态 `Audio/Plug-Ins/HAL` 镜像绑定仍在完善（见 [`docs/AUDIO.md`](docs/AUDIO.md)）。 |
| **快充协议控制** | 🟡 **遥测已通，控制待补**：当前按 MT6375 默认 5 V / 500 mA 充电；TCPC PD 协商、SC8561 电荷泵与 MIPPS 67 W 协议控制尚在规划中（见 [`docs/CHARGE.md`](docs/CHARGE.md)）。 |
| **蜂窝基带与相机** | ⬜ **未实现**：无通话/移动数据，无相机支持。 |

---

## 硬件支持矩阵

| 模块 | 芯片 / 接口 | 状态 | 对应源码 |
| :--- | :--- | :---: | :--- |
| **裸机引导与回退** | LK → `mtkloader` → XNU（无 UEFI），`hakid RETURN` 回 Android | ✅ | [`mtkloader.c`](tree/mtk/loader/mtkloader.c) · [`board.h`](tree/mtk/mt6895/loader/board.h) · [`loader_return.c`](tree/xnu/files/osfmk/arm64/loader_return.c) |
| **CPU / 内存** | 8 核 ARM64 SMP（2.85 GHz）+ 4.42 GiB RAM | ✅ | [`board.h`](tree/mtk/mt6895/loader/board.h) · [`mtkloader.c`](tree/mtk/loader/mtkloader.c) · [`round11-loader-a1-442g.patch`](patches/rounds/round11-loader-a1-442g.patch) |
| **UFS 存储与持久化** | UFS HS-G4 双通道，`xnusys` 系统盘 + `/private/var` 读写落盘 | ✅ | [`ufs.h`](tree/mtk/loader/ufs.h) · [`ufs_loader_guard.h`](tree/mtk/loader/ufs_loader_guard.h) · [`init.c`](tree/userland/src/init.c) |
| **显示与带宽优化** | 1080×2460 @ 60 fps 零闪烁（DVFSRC/SMI QoS/`fb_dirty`/`ovl_l1_off=2`）；144 Hz 面板支持 126 fps | ✅ | [`MiniIOMobileFramebuffer.cpp`](tree/xnu/files/iokit/Kernel/MiniIOMobileFramebuffer.cpp) · [`MiniIOSurface.cpp`](tree/xnu/files/iokit/Kernel/MiniIOSurface.cpp) · [`hakios.mt6895_backlight.c`](tree/mtk/mt6895/drivers/display/hakios.mt6895_backlight.c) |
| **GPU（GLES / Vulkan / Metal）** | Mali-G610 MC6 CSF（Panthor UAPI + Panfrost GLES + PanVK 1-queue + `HakiosMetal`） | 🟡 | [`hakios.mali610.c`](tree/mtk/mt6895/drivers/gpu/hakios.mali610.c) · [`hakios.mali610.cpp`](tree/mtk/mt6895/drivers/gpu/hakios.mali610.cpp) · [`eagl.c`](tree/userland/src/eagl.c) · [`userland/gpu/`](tree/userland/gpu/metal/HakiosMetalPlugin.mm) |
| **触控屏** | Novatek NT36672E SPI（多点触控 + WDT 自动重载固件） | ✅ | [`hakios.nvt.c`](tree/mtk/mt6895/drivers/input/hakios.nvt.c) · [`mknvtfw.py`](tree/mtk/tools/mknvtfw.py) |
| **物理按键与 PMIF** | MT6895 Keypad + MT6363 SPMI/PMIF（电源键、音量上下） | ✅ | [`hakios.mt6895_keys.c`](tree/mtk/mt6895/drivers/input/hakios.mt6895_keys.c) · [`hakios.mt6895_pmif.c`](tree/mtk/mt6895/drivers/core/hakios.mt6895_pmif.c) · [`hakios.input.c`](tree/drivers/input/hakios.input.c) |
| **Wi-Fi** | MT6637 CONNSYS / CONNAC2X（`en1` 公网 + 2.4G/5G 切换） | ✅ | [`hakios.mt6895_connsys.c`](tree/mtk/mt6895/drivers/net/hakios.mt6895_connsys.c) · [`hakios.apple80211.c`](tree/drivers/wifi/hakios.apple80211.c) · [`wlan/os/xnu/`](tree/mtk/mt6895/drivers/net/wlan/os/xnu/os_xnu/hakios_gen4m_kal_xnu.c) |
| **蓝牙与 A2DP 音频** | MT6637 BTIF + Skywalk HCI 桥接（A2DP 耳机出声与音量调节） | ✅ | [`hakios.mt6895_bt.c`](tree/mtk/mt6895/drivers/net/hakios.mt6895_bt.c) · [`hakios_mt6895_bt_wmt.h`](tree/mtk/mt6895/drivers/net/hakios_mt6895_bt_wmt.h) |
| **USB Gadget & 维护守护** | MTU3 USB CDC-ECM（`en0`）+ `hakid`（TCP `:2222`） | ✅ | [`hakios.mt6895_usb.c`](tree/mtk/mt6895/drivers/usb/hakios.mt6895_usb.c) · [`hakid.c`](tree/userland/src/hakid.c) · [`net_test.m`](tree/userland/src/net_test.m) |
| **电池与电源管理** | NFG1000B 电量计（I²C-7）+ MT6375（I²C-5）+ `AppleSmartBattery` | 🟡 | [`hakios.power.c`](tree/mtk/mt6895/drivers/net/hakios.power.c) · [`hakios.battery.cpp`](tree/mtk/mt6895/drivers/net/hakios.battery.cpp) · [`hakios.mt6895_chg_arbiter.c`](tree/mtk/mt6895/drivers/net/hakios.mt6895_chg_arbiter.c) · [`hakios.mt6895_i2c.c`](tree/mtk/mt6895/drivers/i2c/hakios.mt6895_i2c.c) |
| **耳机插拔 / 扬声器音频** | MT6368 ACCDET + AFE I2S3 / 双 TFA9873（HAL 绑定待补） | 🚧 | [`hakios.mt6895_headset.c`](tree/mtk/mt6895/drivers/audio/hakios.mt6895_headset.c) · [`test-headset.py`](tree/mtk/tools/test-headset.py) |
| **视频硬解（VCP/VDEC）** | MT6895 VCP + MDP IOMMU hyp + VDE0/1 PD（P1a/P1b/P2a 实机 PASS；P2b 像素解码开发中） | 🚧 | [`hakios.mt6895_vcp_core.c`](tree/mtk/mt6895/drivers/vdec/hakios.mt6895_vcp_core.c) · [`hakios.mt6895_vcp.c`](tree/mtk/mt6895/drivers/vdec/hakios.mt6895_vcp.c) · [`vcpctl.c`](tree/userland/src/vcpctl.c) · [`test_r17_vcp_p1a.c`](tree/tools/tests/test_r17_vcp_p1a.c) |
| **基带 / 相机** | DPMAIF 基带 / 相机 | ⬜ | [`hakios.mt6895_cell.c`](tree/mtk/mt6895/drivers/net/hakios.mt6895_cell.c) |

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
├── tree/                           # 截至 2026-12-07 完整可复现源码覆盖树（详见 tree/MANIFEST.md）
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
