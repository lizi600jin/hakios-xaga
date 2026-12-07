# 安装与构建指南：在 Redmi Note 11T Pro (`xaga`) 上运行 HakiOS

> 返回主页：[简体中文 README](README.md) | [English README](README_EN.md)

本文说明如何在 **Redmi Note 11T Pro / POCO X4 GT**（代号 `xaga`，SoC 为 **MediaTek Dimensity 8100 / MT6895**）上从源码构建或刷入 HakiOS（XNU 22.5.0 + iOS 16.5 `20F66` 用户态），并安全回到 Android。

> **风险提示**：本项目属于实验性系统移植研究，尚不可作为主力机日常使用。分区切分与刷写 `boot_a` 存在数据清空风险，操作前请务必完整备份重要资料与原厂分区。

---

## 目录

- [一、前置确认与文件清单](#一前置确认与文件清单)
- [二、刷机部署五步走](#二刷机部署五步走)
  - [1. 备份原厂 `boot_a` 与 `vendor_boot_a`](#1-备份原厂-boot_a-与-vendor_boot_a)
  - [2. 备份 GPT 分区表](#2-备份-gpt-分区表)
  - [3. 切分 `xnusys`（与可选持久化 `xnuvar`）分区](#3-切分-xnusys与可选持久化-xnuvar分区)
  - [4. 写入 `system.apfs` 系统镜像](#4-写入-systemapfs-系统镜像)
  - [5. 刷入 `boot_a` 并首次启动](#5-刷入-boot_a-并首次启动)
- [三、从源码构建（对接上游 HakiOS）](#三从源码构建对接上游-hakios)
- [四、当前可用与已知局限（2026-12-07）](#四当前可用与已知局限2026-12-07)
- [五、安全回到 Android 与救砖](#五安全回到-android-与救砖)
- [六、常见问题（FAQ）](#六常见问题faq)

---

## 一、前置确认与文件清单

### 确认设备

仅适用于 **Redmi Note 11T Pro / POCO X4 GT (`xaga`, MT6895)**，营销名相近但不同 SoC 的机型不通用：

```bash
adb shell getprop ro.boot.hardware     # 必须输出 mt6895
adb shell getprop ro.product.device    # 必须输出 xaga
```

### 必要条件

- **Bootloader 已解锁**（解锁会清空数据，请提前备份）。
- **Android 侧已获 Root 权限**（KernelSU 或 Magisk），用于 `dd` 读写块设备与 GPT 分区。
- 宿主机已安装 `platform-tools`（`adb` / `fastboot`）与 Python 3。
- `userdata` 预留足够空间（`xnusys` 约需 **2.5 GiB**；若启用独立持久化 `/private/var` 数据分区，请按需预留更大空间）。

### 所需文件

| 文件 | 来源 | 说明 |
| :--- | :--- | :--- |
| `hakios-xaga-boot_a.img` | [Releases](../../releases) 或按[第三节](#三从源码构建对接上游-hakios)自编译 | 包含原 Android `Image`（用于回退）+ `mtkloader` + `XNUP`（内核与 ramdisk） |
| `system.apfs`（~2.32 GiB） | **用户自行准备**（本仓库不分发 Apple 版权文件） | 基于 iOS 16.5（`20F66`）IPSW 通过 `sysimage/unpack.sh` 与 `tools/apfs/mkapfs.py` 生成 |
| 原厂 `boot_a.img` 备份（64 MiB） | 第一步从本机提取 | 恢复 Android 与打包 `boot_a` 必备 |

---

## 二、刷机部署五步走

### 1. 备份原厂 `boot_a` 与 `vendor_boot_a`

```bash
export S=$(adb devices | awk 'NR==2{print $1}')
echo "Target device: $S"

mkdir -p backup
adb -s "$S" shell 'su -c "dd if=/dev/block/by-name/boot_a of=/data/local/tmp/boot_a.img"'
adb -s "$S" pull /data/local/tmp/boot_a.img backup/boot_a.img
adb -s "$S" shell 'rm -f /data/local/tmp/boot_a.img'
sha256sum backup/boot_a.img

adb -s "$S" shell 'su -c "dd if=/dev/block/by-name/vendor_boot_a of=/data/local/tmp/vb.img"'
adb -s "$S" pull /data/local/tmp/vb.img backup/vendor_boot_a.img
adb -s "$S" shell 'rm -f /data/local/tmp/vb.img'
```

> 请始终先写到 `/data/local/tmp` 再 `adb pull`，不要使用 `adb shell dd ... > file`（会破坏二进制流）。

### 2. 备份 GPT 分区表

```bash
adb -s "$S" shell 'su -c "dd if=/dev/block/sdc bs=4096 count=64 of=/data/local/tmp/gpt-head.bin"'
adb -s "$S" pull /data/local/tmp/gpt-head.bin backup/gpt-head.bin
adb -s "$S" shell 'rm -f /data/local/tmp/gpt-head.bin'
```

`xaga` 的 UFS 主磁盘（`/dev/block/sdc`）使用 **4096 字节逻辑扇区**，GPT 头位于偏移 4096 字节处。

### 3. 切分 `xnusys`（与可选持久化 `xnuvar`）分区

`boot_a` 仅 64 MiB，无法容纳 2.32 GiB 的 `system.apfs`，需从 `userdata` 尾部划出 `xnusys`。

先试算（不写入）：

```bash
HAKIOS_SERIAL="$S" tree/mtk/tools/xaga-carve.sh --gib 2.5
```

核对起止 LBA 无误后再写入（脚本会自动备份原 GPT 到 `backup/gpt/`）：

```bash
HAKIOS_SERIAL="$S" tree/mtk/tools/xaga-carve.sh --gib 2.5 --write
```

缩小 `userdata` 后必须重建 f2fs 文件系统（**此步会清空 Android `/data` 用户数据，并需重新配置 Root**）：

```bash
adb -s "$S" reboot bootloader
fastboot -s "$S" erase userdata
fastboot -s "$S" reboot
```

重启回 Android 并确认分区节点就位：

```bash
adb -s "$S" shell 'su -c "ls -l /dev/block/by-name/xnusys"'
```

### 4. 写入 `system.apfs` 系统镜像

```bash
adb -s "$S" push system.apfs /data/local/tmp/system.apfs
timeout 1800 adb -s "$S" shell "su -c 'dd if=/data/local/tmp/system.apfs of=/dev/block/by-name/xnusys bs=4M'"
timeout 60 adb -s "$S" shell "su -c 'sync'"
adb -s "$S" shell 'rm -f /data/local/tmp/system.apfs'
```

校验 APFS 容器魔数（偏移 32 字节应输出 `NXSB`）：

```bash
adb -s "$S" shell 'su -c "dd if=/dev/block/by-name/xnusys bs=512 count=1 2>/dev/null" | xxd -s 32 -l 4'
```

### 5. 刷入 `boot_a` 并首次启动

确认当前槽位为 `a` 后刷写 `boot_a`：

```bash
adb -s "$S" reboot bootloader
fastboot -s "$S" getvar current-slot     # 应输出 a
fastboot -s "$S" flash boot_a hakios-xaga-boot_a.img
fastboot -s "$S" reboot
```

启动现象：
1. 小米/LK 画面闪过后黑屏（`mtkloader` 通过 UFS HS-G4 双通道加载内核与 `system.apfs`）。
2. 约 15～20 秒后出现 **Apple logo 与进度条**。
3. 约 45～60 秒后进入 **iOS 16.5 桌面（SpringBoard）**，显示壁纸、状态栏、小组件与 Dock（首次启动会执行数据初始化，请勿断电）。

---

## 三、从源码构建（对接上游 HakiOS）

本仓库保存完整的 `xaga` / MT6895 移植源码与补丁，按以下步骤对接上游 [hakios-xnu-kernel](https://github.com/oosexgang/hackios-xnu-kernel)（`mtk` 分支，基线 `db08f63`）：

### 1. 合并源码树

```bash
git clone -b mtk https://github.com/oosexgang/hackios-xnu-kernel.git hakios-mtk
cd hakios-mtk

# 应用上游既有文件基础补丁，再以本仓库最新的 tree/ 覆盖
git apply /path/to/hakios-xaga/patches/0001-upstream-changes.patch
cp -a /path/to/hakios-xaga/tree/. ./
```

详细文件分层映射与独立补丁说明见 [`tree/MANIFEST.md`](tree/MANIFEST.md) 与 [`patches/README.md`](patches/README.md)。

### 2. 提取本机专有固件头（版权合规，不随仓库分发）

从你自己的 `xaga` Android `/vendor/firmware/` 提取对应固件并用 `tree/mtk/tools/` 下的工具转换为 C 头文件：

```bash
# Novatek NT36672E 触控固件 -> drivers/input/hakios.nvt_fw.h
python3 mtk/tools/mknvtfw.py <novatek_ts_fw.bin> drivers/input/hakios.nvt_fw.h

# Mali-G610 CSF 固件 (258,048 B) -> drivers/gpu/hakios.mali610_fw.h
python3 mtk/tools/mkmalifw.py <mali_csffw.bin> drivers/gpu/hakios.mali610_fw.h

# MT6637 蓝牙 / Wi-Fi 固件头（如需开启 CONNSYS 无线）
# 放到 mtk/mt6895/drivers/net/hakios.mt6895_{bt,wf_rom,wf_ram}_fw.h
```

### 3. 准备 iOS 16.5 (`20F66`) 系统镜像（含 PingFang 36 字重中文字体）

```bash
# 解包精简用户态并自动生成 36 字重 PingFang SC/TC/HK 别名（CoreText 36/36 验证通过）
./sysimage/unpack.sh /path/to/iPhone_20F66.ipsw
python3 tools/apfs/mkapfs.py ...
```

### 4. 编译 `mtkloader`、XNU 内核与用户态，并可复现打包

```bash
# 1) 编译 4.42 GiB 裸机 mtkloader
DEVICE=xaga ./mtk/loader/build.sh

# 2) 编译 XNU 22.5.0 内核（LC_ALL=C 避免中文 locale 干扰错误检测）
LC_ALL=C XNU_SRC=/path/to/xnu-src bash tools/make-kernel.sh -j"$(nproc)"

# 3) 编译用户态工具与守护进程（eagl / hakid / init / inject / installapp 等）
./userland/build.sh

# 4) 如需构建 Vulkan (PanVK) + HakiosMetal.bundle，请参考 docs/GPU-PORT-GUIDE.md
#    以及 patches/rounds/ 下的 Mesa/PanVK 补丁（含 round14-panvk-1queue.patch）

# 5) 使用 pack_xaga.py 生成带 SHA-256 清单的可复现 boot_a 镜像
python3 mtk/tools/pack_xaga.py pack --tag xaga-custom \
  --android-boot backup/boot_a.img \
  --loader build/loader-out/loader.bin \
  --kernel /path/to/mach.development.t8015 \
  --boot-args "cpus=8 ... dvfsrc=2 dvfsrc_dram=7 dvfsrc_hrt=113 smi_qos=1 fb_dirty=1 ovl_l1_off=2"
```

### 5. 宿主机无手机自检（推荐）

在刷机前，可在 Linux 宿主机直接运行无线驱动编译与协议逻辑自测：

```bash
sh tools/check-wireless.sh
```

---

## 四、当前可用与已知局限（2026-12-07）

### 已实机验证可用

- **CPU / 内存**：8 核 SMP（最高 2.85 GHz）+ **4.42 GiB RAM**（`hw.memsize = 4,747,952,128`）。
- **显示与触控**：1080×2460 @ 60 fps（DVFSRC 6400 MHz + SMI QoS + `fb_dirty=1` + `ovl_l1_off=2`，桌面与设置毛玻璃高速滑动零闪烁；画面右移已修复）；支持 144 Hz 面板（双缓冲实测 126 fps）；Novatek NT36672E 多点触控与背光调光可用。
- **GPU 硬件加速**：Mali-G610 MC6 CSF 固件与 Panthor UAPI 全线跑通；`backboardd` 走 Mesa Panfrost OpenGL ES；第三方 App 走 PanVK + `HakiosMetal`（支持 MSAA resolve、R14 P0 安全账本与 D1 1-queue 单 CSG 共享）。
- **存储与第三方应用**：UFS HS-G4 双通道读盘 + `/private/var` 持久化落盘；支持安装运行第三方 iOS App（实测 PiliPlus，含 PingFang 36 字重中文与 `TextureSW` 软解视频）。
- **网络与外设**：MT6637 CONNSYS Wi-Fi（`en1` 真公网 2.4G/5G 切换）、蓝牙 A2DP 耳机音频与音量调节、USB CDC-ECM 网络、`hakid` 远程维护与 `RETURN` 自动安全回 Android、电源/音量键、电量与 VBUS 监控。

### 已知局限与进行中工作

- **系统级 Metal 扩展**：目前 `SpringBoard` 与系统进程尚未全面放行 Metal（处于 `metal=1` 白名单分阶段推进中，正在收口跨进程 host IOSurface fence 与缓存一致性）。
- **硬件视频解码（VCP/VDEC）**：正在开发中（P0 实测 VCP 电源域与 SRAM 已由 LK 保持上电，尚未接入 `VideoToolbox`）。
- **内置扬声器、快充控制、蜂窝基带与相机**：双扬声器 HAL 绑定与 MIPPS 67 W 快充协议控制仍在推进中（当前充电走默认 5 V / 500 mA）；蜂窝基带与相机尚未实现。

---

## 五、安全回到 Android 与救砖

### 1. 运行期通过 `hakid` 安全退回 Android

连入手机 USB-ECM 或 Wi-Fi 的 `hakid`（TCP `2222`）发送 `RETURN` 命令，内核会在停核并恢复显示/外设状态后经 `mtkloader` 链式启动原厂 Android（约 35 秒回到 Android）。

### 2. 通过 fastboot 恢复原厂 `boot_a`

```bash
fastboot devices
fastboot -s "$S" flash boot_a backup/boot_a.img
fastboot -s "$S" reboot
```

`xnusys` 分区保留在闪存上不影响 Android 正常使用；如需彻底还原分区表，写回 `backup/gpt/` 中的原厂 GPT 后执行 `fastboot erase userdata`。

### 3. 无法进入 fastboot 时的救砖方式

- 长按 **电源键 15 秒**强制断电，再按 **电源 + 音量下** 进入 fastboot。
- 若仍无法进入 fastboot，可通过 MTK BROM 模式（关机按住音量上下插 USB，`lsusb` 显示 `0e8d:2000 MT65xx Preloader`）使用 SP Flash Tool 配合官方线刷包恢复 `boot.img`。

---

## 六、常见问题（FAQ）

**为什么不能用 `fastboot boot` 临时启动？**  
`xaga` 原厂 `lk_a.img` 的命令表中不包含 `boot:` 命令，因此所有启动测试均通过 `fastboot flash boot_a` 写入；同时 `mtkloader` 内嵌原厂 Android 内核镜像并支持超时/命令自动回退，确保试验安全。

**为什么没有串口还能看内核日志？**  
`mtkloader` 在 `xnusys` 分区尾部预留了 8 MiB `logbook`，退出或 panic 时自动落盘；系统启动后也可通过 `/dev/hlog` 与 `hakid` 远程抓取实时日志，详见 [`docs/DEBUGGING.md`](docs/DEBUGGING.md)。

**如何进一步了解各子系统移植原理？**  
请阅读 [`docs/GPU-PORT-GUIDE.md`](docs/GPU-PORT-GUIDE.md)、[`docs/DISPLAY.md`](docs/DISPLAY.md)、[`docs/WIRELESS.md`](docs/WIRELESS.md)、[`docs/UFS.md`](docs/UFS.md) 与 [`docs/RECENT-MILESTONES.md`](docs/RECENT-MILESTONES.md)。
