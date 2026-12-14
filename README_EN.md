<div align="center">

# HakiOS on MediaTek Dimensity 8100 (`xaga`)

**Running Apple's open-source XNU kernel and iOS 16.5 (`20F66`) userland on real MediaTek Dimensity 8100 (MT6895) hardware**

[![Device](https://img.shields.io/badge/Device-Redmi%20Note%2011T%20Pro%20%2F%20POCO%20X4%20GT%20(xaga)-blue)](#hardware-support-matrix)
[![SoC](https://img.shields.io/badge/SoC-MediaTek%20Dimensity%208100%20(MT6895)-orange)](#hardware-support-matrix)
[![Kernel](https://img.shields.io/badge/Kernel-XNU%2022.5.0%20(ARM64)-lightgrey)](#architecture--boot-chain)
[![Userland](https://img.shields.io/badge/Userland-iOS%2016.5%20(20F66)-black)](#overview--current-milestones)
[![Status](https://img.shields.io/badge/Status-Experimental%20Bring--up-yellow)](#known-limitations--work-in-progress)
[![License](https://img.shields.io/badge/License-MIT%20%2F%20APSL%202.0-green)](LICENSE)

[简体中文](README.md) | **English**

</div>

---

<p align="center">
  <img src="docs/hero.png" alt="HakiOS on MT6895: iOS 16.5 SpringBoard running on a Redmi Note 11T Pro (xaga)" width="100%">
</p>

<details>
<summary>More on-device photos (Apple boot logo & SpringBoard home screen)</summary>

| Apple Boot Progress | SpringBoard Home Screen |
| :---: | :---: |
| <img src="screenshots/01-apple-boot.jpg" alt="Apple boot logo on xaga" width="100%"> | <img src="screenshots/02-springboard.jpg" alt="iOS 16.5 SpringBoard on xaga" width="100%"> |

</details>

> **Disclaimer & Licensing Compliance**: This repository contains open-source porting code, patches, and engineering documentation only. It **does NOT distribute any Apple copyrighted artifacts (IPSW / `system.apfs` / dyld shared cache / frameworks) or proprietary MediaTek / Xiaomi firmware binaries or `.ko` kernel modules**. You must supply your own legitimately obtained iOS image and extract hardware firmware from your own device. This is an experimental bring-up project and is **not daily-driver ready**.

---

## Table of Contents

- [Overview & Current Milestones](#overview--current-milestones)
- [Known Limitations & Work in Progress](#known-limitations--work-in-progress)
- [Hardware Support Matrix](#hardware-support-matrix)
- [Architecture & Boot Chain](#architecture--boot-chain)
- [Repository Layout & Source Index](#repository-layout--source-index)
- [Quick Start: Flashing & Building from Source](#quick-start-flashing--building-from-source)
- [Technical Documentation Index](#technical-documentation-index)
- [Acknowledgements & License](#acknowledgements--license)

---

## Overview & Current Milestones

This project ports **XNU 22.5.0** and **iOS 16.5 (`20F66`) userland** to the **Redmi Note 11T Pro / POCO X4 GT** (`xaga`, **MediaTek Dimensity 8100 / MT6895 + Mali-G610 MC6**), built on top of upstream [HakiOS (`hakios-xnu-kernel`)](https://github.com/oosexgang/hackios-xnu-kernel). Instead of relying on UEFI, a bare-metal **`mtkloader`** boots directly from stock LK, loads XNU and the system volume over UFS, and supports safely chain-returning to stock Android via `hakid RETURN`.

### Verified On-Device Status (as of 2026-12-15)

- **8-Core SMP + 4.42 GiB Usable RAM**: Full 8-core ARM64 bring-up (up to 2.85 GHz). Based on live `/proc/iomem` boundaries, `XNU_MEM_SIZE` is expanded to `0x11b000000` (`hw.memsize = 4,747,952,128`, +432 MiB headroom) together with `mtkloader`'s `watcher_l1` page table (`i < 9`), yielding ~1.15 GiB free at boot.
- **UFS HS-G4 Storage & Persistent `/private/var`**: Bare-metal, MMU-off UFS host driver reads the 2.32 GiB `system.apfs` image; XNU storage drivers mount persistent read/write `/private/var` (64 GiB), preserving app data, Dock layout, and settings across reboots.
- **Mali-G610 MC6 CSF GPU Acceleration**: Full hardware stack through GPUEB power-on, all 12 MFG power domains, CSF firmware loading, MMU/CSG/CS scheduling, and native Panthor UAPI:
  - `backboardd` renders via Mesa **Panfrost OpenGL ES**;
  - Third-party apps run on Mesa **PanVK + `HakiosMetal`** (with 4× MSAA resolve, Round 14 P0 safety ledger, D1 **1-queue single-CSG sharing**, and Round 17 fail-closed cross-process `MiniIOSurface` Mali fence timelines with `ENOSPC`/`EBUSY` attribution).
- **Zero-Flicker 1080×2460 Display + CSOT 60/90/120/144 Hz Dynamic Refresh & Native Settings UI**: Building on the Round 16 baseline (`dvfsrc=2 dvfsrc_dram=7 dvfsrc_hrt=113 smi_qos=1 fb_dirty=1 ovl_l1_off=2`), `boot-1318c` resolved the remaining top-left flicker root cause (`ghost_hi=960` + `ovl4_int`/`rdma0` underflow), and `boot-1321b` brought up **60 / 90 / 120 / 144 Hz dynamic refresh switching** calibrated for the real **CSOT** (`csot_l16_42_02_0a`, `panel_opt=0x53`) panel (`sw=8 rb=0`, measured `60.6 / 93.6 / 120 / 145.1 Hz`, 144 Hz CoreAnimation/Metal 120-frame stress `diff=0`, automatic 85 °C thermal clamp to 60 Hz) together with a native iOS Settings UI (`HakiOSDisplayHz.bundle` + persistent `hakios_hz_helper`). Also verified **3/3 clean 28–29 s zero-garble `hakid RETURN` transitions** back to stock Android.
- **MT6895 1080p H.264 & 720p HEVC Main10 HDR10 Hardware Decode + Mali-G610 Metal Presentation (`boot-1320` Silicon PASS)**: Pure-C99 kernel driver ([hakios.mt6895_vcp_core.c](tree/mtk/mt6895/drivers/vdec/hakios.mt6895_vcp_core.c), zero proprietary blobs) and Metal video pipeline ([hakios_video_metal.m](tree/userland/src/hakios_video_metal.m)) verified end-to-end on real silicon:
  - **1080p H.264 (`M2CS`, `1920×1080`)**: 4/4 I420 frames CRC32 bit-exact (`err=0`), Metal `M2CS→M21S→NV12→BT709` (`meanGpu=145.91ms`, `maxBGRAErr=1`, `badBGRA=0`) + `kHakiosShow` display presentation PASS;
  - **720p HEVC Main10 HDR10 (`MTST`, 10-bit `1280×720`)**: `P010` bit-exact, Metal `MTST→P010→P3+EDR` (`meanGpu=116.98ms`, `maxBGRAErr=1`, `maxEDRErr=0.0168`, `peakEDR=25.438x`, `nan=0`) + `kHakiosShow` display presentation PASS.
- **Wi-Fi, Bluetooth, USB & Peripherals**: MT6637 CONNSYS **Wi-Fi (`en1`)** connects to the real internet with 2.4 GHz ↔ 5 GHz roaming; **Bluetooth A2DP** pairs headsets with working audio playback and volume control; **USB CDC-ECM** networking and the `hakid` maintenance daemon work reliably; Novatek NT36672E multitouch (with watchdog firmware auto-recovery), power/volume keys, backlight dimming, and `AppleSmartBattery` / VBUS telemetry are verified on hardware.
- **Third-Party iOS Apps & Chinese Typography**: Local app installation/registration tooling plus full **36-weight PingFang** (SC/TC/HK, +53 KiB total, 36/36 verified via CoreText) support enable real third-party iOS/Flutter apps (e.g., **PiliPlus**, complete with Chinese text rendering and `TextureSW` video playback).

> Detailed Dec 1–15 engineering notes and test metrics are documented in [`docs/RECENT-MILESTONES.md`](docs/RECENT-MILESTONES.md).

---

## Known Limitations & Work in Progress

| Area | Current Status & Details |
| :--- | :--- |
| **Hardware Video Decode (VCP/VDEC → VideoToolbox)** | 🟡 **1080p H.264 & 720p HDR10 Decode + Metal Render Silicon PASS, App Wiring In Progress**: `boot-1320` verified 1080p H.264 (`M2CS` 4/4 bit-exact) and 720p HEVC Main10 HDR10 (`MTST→P010→P3+EDR`) hardware decode with Mali-G610 Metal presentation on silicon. Next steps: wiring default `VideoToolbox` / third-party player integration and higher-tier (1080p/4K HEVC) validation. |
| **System-Wide Metal Rollout** | 🚧 **Staged Rollout**: Currently running in `metal=1` whitelist mode (third-party apps on Metal/PanVK, `backboardd` on Panfrost GLES). Cross-process host IOSurface fencing and `boSync` coherency are being finalized ahead of staged rollout (`Preferences → UIKit App → SpringBoard → backboardd`). |
| **Onboard Dual Speakers** | 🟡 **Bluetooth A2DP Works**: Hardware path (AFE I2S3 → dual TFA9873 amps) has produced audio, while iOS userland `Audio/Plug-Ins/HAL` binding is still being resolved (see [`docs/AUDIO.md`](docs/AUDIO.md)). |
| **Fast-Charge Control** | 🟡 **Telemetry Working, Control Pending**: Charging currently stays at stock MT6375 5 V / 500 mA; TCPC PD negotiation, SC8561 charge pump, and MIPPS 67 W control are planned (see [`docs/CHARGE.md`](docs/CHARGE.md)). |
| **Cellular Baseband & Camera** | 🚧 **Camera ISP Probe Verified, Capture & Cellular Pending**: `boot-1317b` verified Wave 17 `camera_isp` kernel probe on silicon; full camera capture pipeline and cellular voice/data remain unimplemented. |

---

## Hardware Support Matrix

| Subsystem | Hardware / Interface | Status | Source Code |
| :--- | :--- | :---: | :--- |
| **Bare-Metal Boot & Fallback** | LK → `mtkloader` → XNU (no UEFI), `hakid RETURN` to Android | ✅ | [`mtkloader.c`](tree/mtk/loader/mtkloader.c) · [`board.h`](tree/mtk/mt6895/loader/board.h) · [`loader_return.c`](tree/xnu/files/osfmk/arm64/loader_return.c) |
| **CPU & Memory** | 8-core ARM64 SMP (2.85 GHz) + 4.42 GiB RAM | ✅ | [`board.h`](tree/mtk/mt6895/loader/board.h) · [`mtkloader.c`](tree/mtk/loader/mtkloader.c) · [`round11-loader-a1-442g.patch`](patches/rounds/round11-loader-a1-442g.patch) |
| **UFS Storage & Persistence** | UFS HS-G4 dual-lane, `xnusys` root + R/W `/private/var` | ✅ | [`ufs.h`](tree/mtk/loader/ufs.h) · [`ufs_loader_guard.h`](tree/mtk/loader/ufs_loader_guard.h) · [`init.c`](tree/userland/src/init.c) |
| **Display & High-Refresh** | CSOT 1080×2460 zero-flicker + **60/90/120/144 Hz dynamic switching** + thermal clamp + native Settings UI | ✅ | [`hakios.mt6895_disp_hz.c`](tree/mtk/mt6895/drivers/display/hakios.mt6895_disp_hz.c) · [`MiniIOMobileFramebuffer.cpp`](tree/xnu/files/iokit/Kernel/MiniIOMobileFramebuffer.cpp) · [`disp_hz/`](tree/userland/src/disp_hz/hakios_hz_helper.c) · [`hakios.mt6895_backlight.c`](tree/mtk/mt6895/drivers/display/hakios.mt6895_backlight.c) |
| **GPU (GLES / Vulkan / Metal)** | Mali-G610 MC6 CSF (Panthor UAPI + Panfrost GLES + PanVK 1-queue + `HakiosMetal`) | 🟡 | [`hakios.mali610.c`](tree/mtk/mt6895/drivers/gpu/hakios.mali610.c) · [`hakios.mali610.cpp`](tree/mtk/mt6895/drivers/gpu/hakios.mali610.cpp) · [`eagl.c`](tree/userland/src/eagl.c) · [`userland/gpu/`](tree/userland/gpu/metal/HakiosMetalPlugin.mm) |
| **Touchscreen** | Novatek NT36672E SPI (multitouch + WDT firmware recovery) | ✅ | [`hakios.nvt.c`](tree/mtk/mt6895/drivers/input/hakios.nvt.c) · [`mknvtfw.py`](tree/mtk/tools/mknvtfw.py) |
| **Buttons & PMIF** | MT6895 Keypad + MT6363 SPMI/PMIF (Power & Volume +/-) | ✅ | [`hakios.mt6895_keys.c`](tree/mtk/mt6895/drivers/input/hakios.mt6895_keys.c) · [`hakios.mt6895_pmif.c`](tree/mtk/mt6895/drivers/core/hakios.mt6895_pmif.c) · [`hakios.input.c`](tree/drivers/input/hakios.input.c) |
| **Wi-Fi** | MT6637 CONNSYS / CONNAC2X (`en1` real internet, 2.4G/5G) | ✅ | [`hakios.mt6895_connsys.c`](tree/mtk/mt6895/drivers/net/hakios.mt6895_connsys.c) · [`hakios.apple80211.c`](tree/drivers/wifi/hakios.apple80211.c) · [`wlan/os/xnu/`](tree/mtk/mt6895/drivers/net/wlan/os/xnu/os_xnu/hakios_gen4m_kal_xnu.c) |
| **Bluetooth & A2DP Audio** | MT6637 BTIF + Skywalk HCI bridge (A2DP playback & volume) | ✅ | [`hakios.mt6895_bt.c`](tree/mtk/mt6895/drivers/net/hakios.mt6895_bt.c) · [`hakios_mt6895_bt_wmt.h`](tree/mtk/mt6895/drivers/net/hakios_mt6895_bt_wmt.h) |
| **USB Gadget & Daemon** | MTU3 USB CDC-ECM (`en0`) + `hakid` (TCP `:2222`) | ✅ | [`hakios.mt6895_usb.c`](tree/mtk/mt6895/drivers/usb/hakios.mt6895_usb.c) · [`hakid.c`](tree/userland/src/hakid.c) · [`net_test.m`](tree/userland/src/net_test.m) |
| **Battery & Power** | NFG1000B fuel gauge (I²C-7) + MT6375 (I²C-5) + `AppleSmartBattery` | 🟡 | [`hakios.power.c`](tree/mtk/mt6895/drivers/net/hakios.power.c) · [`hakios.battery.cpp`](tree/mtk/mt6895/drivers/net/hakios.battery.cpp) · [`hakios.mt6895_chg_arbiter.c`](tree/mtk/mt6895/drivers/net/hakios.mt6895_chg_arbiter.c) · [`hakios.mt6895_i2c.c`](tree/mtk/mt6895/drivers/i2c/hakios.mt6895_i2c.c) |
| **Headset / Speaker Audio** | MT6368 ACCDET + AFE I2S3 / dual TFA9873 (HAL bind pending) | 🚧 | [`hakios.mt6895_headset.c`](tree/mtk/mt6895/drivers/audio/hakios.mt6895_headset.c) · [`test-headset.py`](tree/mtk/tools/test-headset.py) |
| **HW Video Decode (VCP/VDEC + Metal)** | **1080p H.264 (`M2CS`) + 720p HEVC Main10 HDR10 (`MTST→P3+EDR`) silicon PASS** (`VideoToolbox` wiring WIP) | 🟡 | [`hakios.mt6895_vcp_core.c`](tree/mtk/mt6895/drivers/vdec/hakios.mt6895_vcp_core.c) · [`hakios.mt6895_vcp.c`](tree/mtk/mt6895/drivers/vdec/hakios.mt6895_vcp.c) · [`hakios_video_metal.m`](tree/userland/src/hakios_video_metal.m) · [`metal_nv12.m`](tree/tools/tests/metal_nv12.m) |
| **Modem / Camera** | DPMAIF cellular (unimplemented) / `camera_isp` probe silicon PASS (capture pipeline WIP) | 🚧 | [`hakios.mt6895_cell.c`](tree/mtk/mt6895/drivers/net/hakios.mt6895_cell.c) · [`hakios.mt6895_camera_isp.c`](tree/mtk/mt6895/drivers/core/hakios.mt6895_camera_isp.c) |

> Legend: ✅ Verified on device · 🟡 Core working, advanced features in progress · 🚧 Work in progress · ⬜ Not started

---

## Architecture & Boot Chain

Unlike upstream Qualcomm targets (UEFI → `xnuloader` → XNU), the MT6895 port **bypasses UEFI completely**. Stock LK loads the bare-metal `mtkloader` directly from `boot_a` at `0x40000000`, while keeping the stock Android kernel image embedded at offset `0x040000` for instant fallback.

```text
Stock LK (unmodified vendor bootloader)
  └─ boot_a (Android Boot Image v4, packed by pack_xaga.py / chainboot.py)
       ├─ [0x040000] Stock Android Image ──◄── chain_android() (timeout or hakid RETURN fallback)
       ├─ mtkloader (bare-metal ARM64, MMU off)
       │    ├─ UFS HS-G4 dual-lane reader for system.apfs + 8 MiB logbook ring
       │    ├─ Maps 4.42 GiB DRAM (0x100000000..0x21b000000) & watcher_l1 (i < 9)
       │    └─ Builds Apple DeviceTree + boot_args → jumps into XNU
       └─ XNU 22.5.0 (Darwin ARM64, 8-core SMP)
            ├─ Platform drivers: Mali-G610 / CONNSYS Wi-Fi & BT / NT36672E / MTU3 / I2C / PMIF / Power
            ├─ MiniIOMobileFramebuffer + MiniIOSurface (DVFSRC / SMI QoS / fb_dirty / Mali fence)
            └─ /sbin/launchd → init → iOS 16.5 (20F66) userland
                 ├─ backboardd (Mesa Panfrost OpenGL ES via eagl.c)
                 ├─ Third-party Apps (Mesa PanVK 1-queue + HakiosMetal.bundle)
                 └─ hakid (TCP :2222 remote exec, log streaming, safe RETURN)
```

---

## Repository Layout & Source Index

All port sources mirror upstream `hakios-xnu-kernel` (`mtk` branch) **1:1** inside [`tree/`](tree/MANIFEST.md), with standalone incremental patches organized in [`patches/`](patches/README.md):

```text
hakios-xaga/
├── README.md / README_EN.md        # Bilingual homepage (Chinese / English)
├── INSTALL.md                      # Step-by-step flashing, source build & recovery guide
├── tree/                           # Complete 2026-12-15 reproducible source overlay (see tree/MANIFEST.md)
│   ├── devices/xaga/               # xaga device configs & default boot-args
│   ├── configs/                    # boot-args.lst registry
│   ├── mtk/
│   │   ├── loader/                 # Bare-metal mtkloader (4.42 GiB, UFS HS-G4, lease guard, logbook)
│   │   ├── mt6895/
│   │   │   ├── configs/ & loader/  # mt6895.config, soc.conf, board.h
│   │   │   └── drivers/            # gpu, vdec, display, input, net(+wlan), usb, i2c, core, audio
│   │   └── tools/                  # pack_xaga.py, chainboot.py, gpt-carve.py, mk*fw.py, host tests
│   ├── drivers/                    # Shared HakiOS driver changes (apple80211, input, stubs, gpueb-ipi)
│   ├── xnu/                        # XNU patch & kernel overlays (MiniIOSurface, MiniIOMobileFramebuffer, loader_return)
│   ├── userland/                   # eagl.c, hakid.c, init.c, inject*, installapp, gpu/(darwin-drm, Metal, Vulkan)
│   ├── tools/                      # Mesa Panfrost/PanVK glue, hakios-drm, font_trim.py, make-kernel.sh, APFS tools
│   └── sysimage/                   # iOS 16.5 (20F66) rootfs trimming & 36-face PingFang alias hook
├── patches/                        # Pure-source patch set (see patches/README.md)
│   ├── 0001-upstream-changes.patch # Baseline diff against upstream mtk files
│   └── rounds/                     # 17 standalone Round 1–15 patches (PanVK 1-queue, MSAA, PingFang, 4.42G, R14–15)
├── tools/                          # Host-side CI checks & device probes (check-wireless.sh, xaga_wireless_host_test.c)
├── docs/                           # Deep-dive subsystem documentation & historical archives
├── screenshots/                    # Real-device photos
└── release/                        # Release image SHA-256 checksums
```

- Complete file manifest & device firmware extraction guide: [`tree/MANIFEST.md`](tree/MANIFEST.md)
- Index of all 17 standalone Round patches: [`patches/README.md`](patches/README.md)

---

## Quick Start: Flashing & Building from Source

### Option 1: Flash a Prebuilt Boot Image

Download `hakios-xaga-boot_a.img` from [Releases](../../releases), prepare your own iOS 16.5 (`20F66`) `system.apfs`, and follow **[`INSTALL.md`](INSTALL.md)**:
**Back up `boot_a` → Back up GPT → Carve `xnusys` → Write `system.apfs` → `fastboot flash boot_a`**.

### Option 2: Build from Source Against Upstream HakiOS

```bash
# 1. Clone upstream HakiOS (mtk branch) and overlay this repository's tree/
git clone -b mtk https://github.com/oosexgang/hackios-xnu-kernel.git hakios-mtk
cd hakios-mtk
git apply /path/to/hakios-xaga/patches/0001-upstream-changes.patch
cp -a /path/to/hakios-xaga/tree/. ./

# 2. Extract device-owned firmware headers from your phone's /vendor/firmware/ (see tree/MANIFEST.md)
python3 mtk/tools/mknvtfw.py  <novatek_ts_fw.bin> drivers/input/hakios.nvt_fw.h
python3 mtk/tools/mkmalifw.py <mali_csffw.bin>    drivers/gpu/hakios.mali610_fw.h

# 3. Build 4.42 GiB mtkloader, XNU kernel, and userland, then pack boot_a with pack_xaga.py
DEVICE=xaga ./mtk/loader/build.sh
LC_ALL=C XNU_SRC=/path/to/xnu-src bash tools/make-kernel.sh -j"$(nproc)"
./userland/build.sh
```

You can also run the **phone-free host wireless check suite** directly from this repository root (`-Werror` header/driver syntax checks + EMI/NVDATA/BT/DHCP/ARP unit tests):

```bash
sh tools/check-wireless.sh
```

See **[`INSTALL.md`](INSTALL.md)** and **[`docs/GPU-PORT-GUIDE.md`](docs/GPU-PORT-GUIDE.md)** for full build, Metal/PanVK bundling, and unbrick instructions.

---

## Technical Documentation Index

| Topic | Documentation | Summary |
| :--- | :--- | :--- |
| **Recent Milestones** | [`docs/RECENT-MILESTONES.md`](docs/RECENT-MILESTONES.md) | Dec 1–8, 2026: 4.42 GiB RAM, 36 PingFang faces, clean `RETURN`, R14–17 GPU & VCP/VDEC P1a–P2a silicon milestones |
| **GPU Acceleration** | [`docs/GPU.md`](docs/GPU.md) · [`docs/GPU-PORT-GUIDE.md`](docs/GPU-PORT-GUIDE.md) · [`docs/GPU-REFERENCE-MATERIALS.md`](docs/GPU-REFERENCE-MATERIALS.md) | Mali-G610 MC6 Vulkan & Metal bring-up, Panthor UAPI contract, cross-SoC porting guide |
| **Display & Refresh Rate** | [`docs/DISPLAY.md`](docs/DISPLAY.md) · [`docs/display/XAGA-SCANOUT-PLAN.md`](docs/display/XAGA-SCANOUT-PLAN.md) · [`docs/display/STATUSBAR-PROVIDER.md`](docs/display/STATUSBAR-PROVIDER.md) | 144 Hz / 126 fps double buffering, color wallpaper, scanout architecture plan |
| **Wireless & Bluetooth** | [`docs/WIRELESS.md`](docs/WIRELESS.md) | MT6895 CONNSYS power domain, POS Part 3, and MT6637 A-die bring-up |
| **Battery & Charging** | [`docs/POWER.md`](docs/POWER.md) · [`docs/CHARGE.md`](docs/CHARGE.md) | I²C fuel gauge & charger sampling, `AppleSmartBattery`, roadmap to 67 W MIPPS |
| **Audio** | [`docs/AUDIO.md`](docs/AUDIO.md) | Bluetooth A2DP verification & dual-TFA9873 speaker / HAL binding analysis |
| **Storage & Filesystems** | [`docs/UFS.md`](docs/UFS.md) · [`docs/localstorage-ab/README.md`](docs/localstorage-ab/README.md) · [`docs/headset-wip/STORAGE-CAPACITY-2026-11-21.md`](docs/headset-wip/STORAGE-CAPACITY-2026-11-21.md) | Bare-metal UFS HS-G4 driver, persistent `/private/var`, Files LocalStorage investigation |
| **Board & Debugging** | [`docs/BOARD.md`](docs/BOARD.md) · [`docs/DEBUGGING.md`](docs/DEBUGGING.md) · [`docs/speedup/README.md`](docs/speedup/README.md) | Hardware address provenance, serial-less `logbook` / `/dev/hlog` capture, boot speedup |
| **Early Bring-up Archive** | [`docs/BRINGUP-LOG.md`](docs/BRINGUP-LOG.md) · [`docs/GPU-HISTORY.md`](docs/GPU-HISTORY.md) · [`docs/BREAKTHROUGH-16K-PAGE-BUG.md`](docs/BREAKTHROUGH-16K-PAGE-BUG.md) | Nov 2026 bring-up log, 16K/4K page-table stride bug, early CSF MCU forensics |

---

## Acknowledgements & License

### Acknowledgements

- **[HakiOS (`hakios-xnu-kernel`)](https://github.com/oosexgang/hackios-xnu-kernel)** — upstream XNU 22.5.0 ARM64 base, `mtk` branch scaffolding, `MiniIOMobileFramebuffer` / `MiniIOSurface`, and userland bootstrap infrastructure.
- **Mesa (Panfrost / PanVK)**, **[MaliMetal](https://github.com/Ken-u/MaliMetal)**, and **[metal2vulkan](https://github.com/steelbrain/metal2vulkan)** — powering OpenGL ES, Vulkan, and Metal rendering on Mali-G610 MC6.
- **Mainline MediaTek Linux & `xaga` kernel contributors** — hardware documentation and reference for MT6895 power domains, clocks, CONNSYS, GPUEB, and display pipelines.

### License

- Original code in this repository (MT6895 platform drivers, bare-metal UFS driver, scripts, and documentation) is released under the **[MIT License](LICENSE)**.
- Files derived from Apple's open-source XNU remain under **APSL 2.0**; files derived from upstream `hakios-xnu-kernel` and third-party open-source projects retain their respective licenses (see file headers and [`LICENSE`](LICENSE)).
