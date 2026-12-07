# `tree/` 源码清单与上游 HakiOS 对接说明

本目录按上游 [hakios-xnu-kernel](https://github.com/oosexgang/hackios-xnu-kernel)（`mtk` 分支，基线提交 `db08f63`）的**精确相对路径**组织，完整收录截至 **2026-12-07** 的 `xaga`（Redmi Note 11T Pro / MT6895）开源移植源码（不含任何 Apple / MediaTek / Xiaomi 专有二进制或固件头文件）。

---

## 一、如何叠加到上游 HakiOS 源码树

```bash
# 1. 获取上游 hakios-xnu-kernel (mtk 分支)
git clone -b mtk https://github.com/oosexgang/hackios-xnu-kernel.git hakios-mtk
cd hakios-mtk

# 2. 叠加对上游既有文件的基础修改补丁（可选：tree/ 中同名文件已包含截至 2026-12-07 的最新版本）
git apply /path/to/hakios-xaga/patches/0001-upstream-changes.patch

# 3. 将本仓库 tree/ 覆盖到上游工作区（与上游目录结构 1:1 对应）
cp -a /path/to/hakios-xaga/tree/. ./
```

> **注意**：`tree/userland/gpu/` 属于独立的 Darwin DRM / Vulkan / Metal 用户态组件，不直接参与 `userland/build.sh`，请按 [docs/GPU-PORT-GUIDE.md](../docs/GPU-PORT-GUIDE.md) 与 [tree/userland/gpu/metal/README.md](userland/gpu/metal/README.md) 单独构建。

---

## 二、目录分层与核心文件索引

### 1. 设备与 SoC 配置 (`devices/`, `configs/`, `mtk/mt6895/`)

| 路径 | 职责 |
| :--- | :--- |
| `tree/devices/xaga/device.conf` | `xaga` 设备元数据 |
| `tree/devices/xaga/configs/xaga.config` | `xaga` 设备层配置与默认 `CONFIG_BOOTARGS` |
| `tree/devices/xaga/configs/xaga_defconfig` | `xaga` 完整 defconfig |
| `tree/mtk/mt6895/soc.conf` | MT6895 SoC 声明 |
| `tree/mtk/mt6895/configs/mt6895.config` | MT6895 平台驱动开关与内核编译选项 |
| `tree/configs/boot-args.lst` | HakiOS / xaga 支持的 boot-args 注册表 |

### 2. 裸机引导程序 (`mtk/loader/`, `mtk/mt6895/loader/`)

| 路径 | 职责 |
| :--- | :--- |
| `tree/mtk/loader/mtkloader.c` | 裸机加载器主体（UFS 读盘、设备树构造、4.42 GiB `watcher_l1` `i < 9`、logbook 持久化、安全回退 Android） |
| `tree/mtk/loader/ufs.h` | 裸机无 MMU UFS 主机驱动（HS-G4 双通道） |
| `tree/mtk/loader/ufs_loader_guard.h` / `ufs_read_contract.h` / `ufs_return_audit.h` | UFS 读租约保护与回退审计契约 |
| `tree/mtk/loader/start.S` / `link.ld` / `build.sh` | 入口汇编、链接脚本与独立构建脚本 |
| `tree/mtk/loader/mtkdbg.h` / `mtkmali.h` | Loader 级屏幕调试输出与早期 Mali 诊断头 |
| `tree/mtk/mt6895/loader/board.h` | `xaga` 全部板级常量（含 `XNU_MEM_SIZE = 0x11b000000ULL` 4.42 GiB、`BOARD_BT_*`） |

### 3. MT6895 平台内核驱动 (`mtk/mt6895/drivers/`)

| 子系统 | 关键文件 | 职责 |
| :--- | :--- | :--- |
| **GPU / 显示带宽** | `drivers/gpu/{conf, hakios.mali610.c, hakios.mali610.cpp}` | Mali-G610 MC6 CSF 固件加载、GPUEB 上电、MMU/CSG/CS、Panthor UAPI、R14 安全账本、DVFSRC/SMI QoS/OVL 控制、只读 MMIO 白名单 |
| **显示背光** | `drivers/display/{conf, hakios.mt6895_backlight.c}` | MT6895 面板背光调光与 `backboardd` 亮度接口 |
| **输入（触控/按键）** | `drivers/input/{conf, hakios.nvt.c, hakios.mt6895_keys.c}` | Novatek NT36672E 多点触控（含 WDT 自动恢复）+ keypad / MT6363 电源/音量键 |
| **无线 / 电源 / 电池** | `drivers/net/hakios.mt6895_connsys.c`, `hakios.mt6895_bt.c`, `hakios.mt6895_wireless.c`, `hakios.mt6895_cell.c`, `hakios.power.c`, `hakios.battery.cpp`, `hakios.mt6895_chg_arbiter.c`, `nx_kpipe_uart.c`, `wlan/**` | CONNSYS MT6637 Wi-Fi & 蓝牙（含 `wlan/os/xnu/` 适配层与 `xnu-shim/`）、`AppleSmartBattery`（NFG1000B + MT6375）、充电仲裁器 |
| **USB Gadget** | `drivers/usb/{conf, hakios.mt6895_usb.c}` | MTU3 设备模式与 CDC-ECM 网络 |
| **I²C / PMIF** | `drivers/i2c/{conf, hakios.mt6895_i2c.c}`, `drivers/core/{conf, hakios.mt6895_pmif.c}` | MT6895 I²C 总线与共享串行化 SPMI/PMIF |
| **音频/耳机检测** | `drivers/audio/{conf, hakios.mt6895_headset.c}` | MT6368 ACCDET 耳机插拔检测与宿主模型测试 |

### 4. 通用 HakiOS 驱动与 XNU 内核适配 (`drivers/`, `xnu/`)

| 路径 | 职责 |
| :--- | :--- |
| `tree/drivers/map` | 驱动模块注册映射表 |
| `tree/drivers/core/hakios.stubs.{c,cpp}` | 未启用驱动的桩函数 |
| `tree/drivers/gpu/hakios.gpueb-ipi.h` | MT6895 GPUEB mailbox / IPI 协议常量与内联原语 |
| `tree/drivers/input/hakios.input.c` | 通用输入分发与各板级驱动初始化钩子 |
| `tree/drivers/wifi/hakios.apple80211.c` | Apple80211 IOCTL 与 Wi-Fi 状态机桥接 |
| `tree/xnu/hakios.patch` | 对 Apple XNU 22.5.0 上游树的核心内核补丁 |
| `tree/xnu/files/iokit/Kernel/MiniIOMobileFramebuffer.cpp` | 显示合成器、144 Hz / 60 fps swap 队列、`fb_dirty=1` 差量写、`ovl_l1_off=2`、GPU 超时保持旧帧 |
| `tree/xnu/files/iokit/Kernel/MiniIOSurface.{h,cpp}` | IOSurface 内存管理与 R17 跨进程 Mali `maliPending[4][4]` fence 时间线 |
| `tree/xnu/files/osfmk/arm64/loader_return.c` | 定时或按需（`hakid RETURN`）安全停核并退回 Android |
| `tree/xnu/files/osfmk/arm/io_map.c` | ARM64 I/O 映射扩展 |
| `tree/xnu/files/bsd/sys/hakios.*.h` & `hakios_mt6895_chg_arbiter.h` | 音频/输入/PMIF/电源/充电仲裁器内核头文件 |

### 5. 用户态守护进程、GPU 栈与工具 (`userland/`, `tools/`, `mtk/tools/`, `sysimage/`)

| 路径 | 职责 |
| :--- | :--- |
| `tree/userland/src/eagl.c` | CoreAnimation / OpenGLES 桥接层（含 R15 scissor 修复与 R17 mirror blit 同步） |
| `tree/userland/src/hakid.c` & `com.hakios.hakid.plist` | 远程维护守护进程（TCP `:2222`：命令执行、文件收发、`/dev/hlog` 读取、`RETURN` 退出） |
| `tree/userland/src/init.c` & `rc.launchd` & `build.sh` | iOS 用户态初始化（`/private/var` 挂载、服务启动与用户态构建脚本） |
| `tree/userland/src/inject*.c`, `installapp.m`, `installipa.m`, `appreg.m`, `installd_adhoc.h` | 进程注入与第三方 IPA/App 本地安装注册工具 |
| `tree/userland/src/net_test.m`, `com.hakios.usbecm.plist` | Wi-Fi / USB-ECM 网络配置与联调工具 |
| `tree/userland/src/{gl_test,gl_blur_test,panthor_test,backlightctl,gpuebctl,font_alias_check,...}` | GPU、背光、字体、存储与系统诊断实用工具 |
| `tree/userland/libmini/mini.{c,h}` | 用户态极简系统调用与公共辅助库 |
| `tree/userland/gpu/` | **Vulkan / Metal 用户态栈**：`darwin-drm/drm_darwin.c`、`vulkan/vk_test.c`、`metal/HakiosMetalPlugin.mm` + `build-bundle.sh` + 测试集、`kernel-headers/MiniIOSurface.h`、`vendor/` 参考源码快照 |
| `tree/tools/mesa/hakios-drm/{hakios.drm.c,xf86drm.h}` & `panfrost-darwin.patch` & `mk-mesa.sh` | Mesa Panfrost / PanVK 面向 Darwin/XNU 的交叉编译与 DRM 适配 |
| `tree/tools/font_trim.py` & `tests/test_pingfang_aliases.py` | PingFang 36 字重中文字体别名生成器与单测 |
| `tree/tools/make-kernel.sh` & `apfs/{mkapfs,apfs-unpack}.py` | 内核构建包装器与 APFS 镜像打包工具 |
| `tree/mtk/tools/pack_xaga.py`, `chainboot.py`, `gpt-carve.py`, `xaga-*.sh`, `mk*fw.py` | 可复现 `boot_a` 打包/验签、分区切分、刷机循环、日志抓取与固件转头文件工具 |
| `tree/sysimage/{select-system.py, unpack.sh}` | iOS 16.5（`20F66`）用户态精简提取与字体处理脚本 |

---

## 三、需用户自行从真机提取的专有固件头（不包含在本仓库）

出于版权合规要求，本仓库**不包含**任何从设备 `/vendor/firmware` 或厂商镜像提取的二进制固件及生成的 C 数组头文件（已写入 `.gitignore` 规则 `hakios.*_fw.h`）。自行编译内核前，请从自己的 `xaga` 设备提取原始固件并使用对应脚本生成：

| 目标路径（上游树内） | 原始固件来源（本机 `/vendor/firmware/`） | 生成脚本 |
| :--- | :--- | :--- |
| `drivers/input/hakios.nvt_fw.h` | Novatek NT36672E 触控固件（`.bin`） | `tree/mtk/tools/mknvtfw.py` |
| `drivers/gpu/hakios.mali610_fw.h` | Mali-G610 CSF 固件（`mali_csffw.bin`，258,048 B） | `tree/mtk/tools/mkmalifw.py` |
| `mtk/mt6895/drivers/net/hakios.mt6895_bt_fw.h` | MT6637 蓝牙 ROM patch / RAM 固件 | 从真机固件转 C 数组 |
| `mtk/mt6895/drivers/net/hakios.mt6895_wf_rom_fw.h` | MT6637 Wi-Fi ROM patch | 从真机固件转 C 数组 |
| `mtk/mt6895/drivers/net/hakios.mt6895_wf_ram_fw.h` | MT6637 Wi-Fi RAM 固件 | 从真机固件转 C 数组 |
