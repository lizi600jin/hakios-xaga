# HakiOS on MediaTek — Dimensity 8100 (MT6895)

把 Apple 开源的 XNU 内核和 iOS 16.5 用户态跑在联发科天玑 8100 上。目标机 Redmi Note 11T Pro（`xaga`，MT6895），已点亮桌面。

> 2026-11-30 快照：**蓝牙、Wi-Fi、电池三条链路在真机上跑通**——iOS 16.5 能开蓝牙并配对耳机、Wi-Fi 拿到真公网地址并 2.4G↔5G 双向切换、状态栏电量与电池健康页正常。音频还卡在镜像构建的一处 bind 上（见 [AUDIO.md](docs/AUDIO.md)），电池充电控制尚未接管硬件（见 [POWER.md](docs/POWER.md)）。下文各轮实验保留为历史记录。

<p align="center">
  <img src="docs/hero.png" alt="HakiOS on MT6895：iOS 16.5 桌面真的跑在 Redmi Note 11T Pro 上" width="100%">
</p>

<details>
<summary>开机画面（同一台机，苹果 logo）</summary>

![苹果 logo](screenshots/01-apple-boot.jpg)

</details>

> 实验性的 bring-up 工作，不能日用。触控、电源键、显示已可用：**144 Hz 面板跑到 126 fps**，双缓冲零撕裂，彩色壁纸正常渲染。无线侧已经走到「CONN 电源域上电 + D-die POS Part 3 全部通过 + A-die **MT6637E2** 芯片 ID 读到 `0x66378a01`」，卡在固件还没载入——详见 [WIRELESS.md](docs/WIRELESS.md)。USB、音频还在修，重启后不保存任何设置。
>
> GPU 侧已经走通整条链路：CSF 固件（M1）→ AS1 页表（M2c）→ 六核 shader core 上电（Task 2）→ panthor UAPI（M3）→ Mesa panfrost 画出三角形（M4a）→ 零拷贝稳态 5.77 ms / 173 fps（M4b）→ backboardd 上 GPU（M5）→ PosterBoard 壁纸进程 → 144 Hz 面板跑到 126 fps。细节见 [Mali-G610：CSF 固件与 MCU](#mali-g610csf-固件与-mcu) 与 [docs/headset-wip/raw/gpu-m2c-992](docs/headset-wip/raw/gpu-m2c-992/README.md)。

**只想装上试试**：到 [Releases](../../releases) 下 `hakios-xaga-boot_a.img`，按 [INSTALL.md](INSTALL.md) 五步走。自己编译往下看。

---

## 目录

- [现在到哪一步了](#现在到哪一步了)
- [整体思路](#整体思路)
- [仓库结构](#仓库结构)
- [构建与刷入](#构建与刷入)
- [移植时遇到的一些困难](#移植时遇到的一些困难)
- [正在卡的地方](#正在卡的地方)
- [路线图](#路线图)
- [致谢](#致谢)
- [许可](#许可)

---

## 现在到哪一步了

| 部分 | 状态 | 说明 |
|---|---|---|
| 引导链 | ✅ | LK → `boot_a` 里的 mtkloader → XNU。不经 UEFI |
| 自编译 XNU | ✅ | `Darwin Kernel Version 22.5.0`，`4 of 4 processors are running` |
| UFS 读盘 | ✅ | HS-G4 双通道，2.32 GiB 的 `system.apfs` 读进内存 |
| 分屏与显示 | ✅ | 1080×2460 全屏可写，60 fps；画面右移已修 |
| iOS 用户态 | ✅ | SpringBoard 起来了，状态栏、小组件、Dock 全部渲染 |
| 触控（Novatek NT36672E） | ✅ | 单点/多点、长按、点击图标都对得上，落点误差 < 100 px；芯片看门狗复位后能自动重载固件（`nvt_wdt_fw_recovery`，实测 4/4 成功，每次约 3.3 秒） |
| 按键（keypad + MT6363） | 🟡 | 电源键可用；音量上/下**内核与 HID 都通了**，卡在音频子系统没有输出路由 |
| USB（MTU3） | 🚧 | 控制器配置已与 Android 工作态逐位对齐，PHY 侧 D+ 仍不上拉 |
| GPU（Mali-G610） | ✅ | 全链路跑通：CSF 固件 M1 → AS1 页表 M2c（`boot-991`）→ 六核 shader core M3（`boot-994`，`boot-993` 那次卡在 UAPI 匹配 bug，panthor_test 10/10）→ Mesa panfrost 画出三角形 M4a（`boot-995`）→ 零拷贝 **5.77 ms / 173 fps** M4b（`boot-996`）→ backboardd 上 GPU M5（`boot-997`）；细节见 [WIRELESS.md](docs/WIRELESS.md) 之外的 GPU 里程碑文档 |
| 显示 / 刷新率 | ✅ | **126 fps**（面板 144 Hz 的 88%），滑动中位 110 fps，双缓冲零撕裂；详见 [DISPLAY.md](docs/DISPLAY.md) |
| 壁纸（WallpaperKit） | ✅ | `7400`（WWDC 2022）彩色渲染；`display-scale=3` + 清 `MobileGestalt` 缓存后恢复 |
| 蓝牙（MT6637 / BlueTool） | ✅ | 设置里能开、About 显示 `BC:61:93:B5:10:93`、配对 OPPO Enco Free4；BLE 扫描收到 24 条广播（9 台设备）、60 轮 `Inquiry_Complete`。根因是 BT 5.0 §3.1.1 Extended Advertising 的锁——`hakios_bt_uart_tx()` 本地拦截 `0x204A` 就解开了 |
| Wi-Fi（MT6637 / CONNAC2X） | ✅ | 扫描 → Auth → Assoc → WPA2 4-Way → GTK → DHCP → **真公网**（`en1` 拿 `192.168.31.180`，TCP `rtt 12–61 ms`）。`PrimaryService` 是正牌 `C832A547`，18E 打蓝勾，状态栏 3 格。2.4G ↔ 5G 双向切换正常。详见 [WIRELESS.md](docs/WIRELESS.md) |
| 电池 / 充电 | ✅ | `AppleSmartBattery` 已注册，状态栏电量、充电闪电、电池健康页都在；NFG1000B（I²C-7 `0x55`）与 MT6375（I²C-5 `0x34`）直读。充电**控制**（CCC / 输入挂起 / 温控）还只做了权限与错误语义。实测包络见 [POWER.md](docs/POWER.md) |
| 存储 / 文件系统 | ✅ | `system.apfs` 2.32 GiB 读入内存，`/private/var` 64 GB 可写，Dock 与 App 数据落盘 |
| 音频（双扬 / A2DP） | 🚧 | 卡在 `init.c:200` 的 HAL bind 没生效——`system.apfs` 的 `Audio/Plug-Ins/HAL` 是真目录，`bindfs` 挂不上，`mediaserverd` 加载不到任何插件。见 [AUDIO.md](docs/AUDIO.md) |
| 基带 / 相机 | ⬜ | 未开始 |

画面右移已修（引擎 plane 地址对齐 kernel 写入地址），见[画面右移](#画面右移引擎的-plane-地址比-kernel-写入地址高一页)。

---

## 整体思路

```
LK (bootloader, 未改动)
  └─ boot_a:  Android Image 头 + [mtkloader] + [XNU payload]
                │
                ├─ LK 把 mtkloader 放在 0x40000000 执行（不是 Image 头写的 0x40080000）
                ├─ mtkloader 通过 UFS 把 system.apfs 读进内存，建 boot_args 与设备树
                └─ 跳进 XNU
                     ├─ XNU 以 md0 = system.apfs 为根
                     └─ /sbin/launchd → stage0 → iOS 用户态
```

**MTK 路线完全不经 UEFI**。上游 Qualcomm 机型走 UEFI → loader → XNU，MTK 的 LK 直接从 `boot_a` 起，mtkloader 是裸机程序，跑在 LK 之后、XNU 之前。

`boot_a` 的布局（由 `mtk/tools/chainboot.py` 组装）：

| 偏移 | 内容 |
|---|---|
| `0x000000` | Android Image 头（header v4，1584 字节头 + 4096 字节签名） |
| `0x040000` | 原 Android `Image`（退路用，`chain_android()` 从这里起） |
| 之后 | mtkloader 程序本身 |
| 末尾 | XNU payload（"XNUP" 魔数，装内核 + ramdisk） |

`chainboot.py` 原本 `assert hver == 2`，xaga 是 v4，已改成支持 v2/v3/v4。

---

## 仓库结构

上游 `hakios-xnu-kernel` 已经在那了，这个仓库只装我们在它之上写出来的部分。

```
tree/            直接落到上游 hakios-xnu-kernel mtk 分支上的新文件
  mtk/loader/ufs.h                            UFS 主机驱动（裸机，MMU 关闭）
  mtk/loader/mtkloader.c                      引导链本体（将 XNU 送进 boot_a）
  mtk/mt6895/loader/board.h                   xaga 的全部板级常量
  mtk/mt6895/soc.conf                         SoC 层声明
  mtk/mt6895/configs/mt6895.config            SoC 层配置

  mtk/mt6895/drivers/input/hakios.nvt.c       Novatek NT36672E 触控（含 WDT 热重载）
  mtk/mt6895/drivers/input/hakios.mt6895_keys.c  keypad + MT6363 按键
  mtk/mt6895/drivers/usb/hakios.mt6895_usb.c  MTU3 设备模式 gadget
  mtk/mt6895/drivers/gpu/hakios.mali610.c     Mali-G610：电源、时钟、CSF 固件、csf-* 全链路
  mtk/mt6895/drivers/audio/hakios.mt6895_headset.c  耳机 / 音频开关
  mtk/mt6895/drivers/core/hakios.mt6895_pmif.c      SPMI 通道（PMIC 读写）

  mtk/mt6895/drivers/net/hakios.mt6895_connsys.c    CONNINFRA：上电、POS Part 3、A-die
  mtk/mt6895/drivers/net/hakios.mt6895_bt.c         BTIF 串口与 ROM patch
  mtk/mt6895/drivers/net/hakios.mt6895_cell.c       DPMAIF 与 en1
  mtk/mt6895/drivers/net/hakios.mt6895_wireless.c   三者按序调用一次
  mtk/mt6895/drivers/net/hakios_mt6895_*.h          窗口表、BTIF PIO/plat/WMT、en1
  mtk/mt6895/drivers/net/wlan/                      gen4m KAL 移植与 XNU shim（尚未链接）

  devices/xaga/device.conf                    xaga 设备声明
  devices/xaga/configs/xaga.config            这台手机独有的板级说明

  xnu/files/                                  覆盖上游 XNU 源树的文件
    bsd/dev/hakios.input.c                    驱动启动顺序（29 个调用，顺序有意义）
    bsd/sys/hakios.input.h                    对应的声明
    bsd/sys/hakios.pmif.h                     SPMI 接口
    iokit/Kernel/MiniIOMobileFramebuffer.cpp  叠加层、双缓冲、画面右移
    osfmk/arm/io_map.c                        IO_MAP_SIZE 8 MB → 32 MB

patches/
  0001-upstream-changes.patch                 对上游已有文件的修改
docs/
  BOARD.md                                    板级常量的出处
  DISPLAY.md                                  面板、叠加层、display-scale、帧率
  WIRELESS.md                                 无线：CONN 上电到 MT6637 A-die
  UFS.md                                      UFS 主机驱动的完整过程
  DEBUGGING.md                                没有串口时怎么取日志
screenshots/     真机照片
```

`tree/` 按原路径拷进上游工作树，`patches/0001-upstream-changes.patch` 用 `git apply` 打。当前 patch 覆盖 28 个上游已有文件；新增源码与 xaga 配置放在 `tree/`。

两个厂商固件头都不入库，用脚本从厂商 bin 生成：`drivers/input/hakios.nvt_fw.h`（847 KB，`mtk/tools/mknvtfw.py`）和`drivers/gpu/hakios.mali610_fw.h`（1.3 MB，`mtk/tools/mkmalifw.py`）。

---

## 构建与刷入

### 前置

Linux x86-64、`clang`/`lld`、`ld64`（真正的 cctools，不是 `ld64.lld`）、`gawk`、Python 3、Theos 的 iPhoneOS16.5 SDK。

### 打补丁

```bash
cd hakios-mtk                      # 上游 mtk 分支工作树
git apply /path/to/patches/0001-upstream-changes.patch
cp -a /path/to/tree/. .
make xaga_defconfig
```

### 编译

```bash
cd hakios-mtk && source xnu-env.sh

./xnu/sync-drivers.sh
# xnu/apply.sh creates a fresh tree with xnu/files; update these in an existing build tree:
cp -p xnu/files/bsd/sys/hakios.input.h xnu/files/bsd/sys/hakios.audio.h xnu/files/bsd/sys/hakios.pmif.h xnu-src/xnu-8796.121.2/bsd/sys/
cp -p xnu/files/osfmk/arm64/loader_return.c xnu-src/xnu-8796.121.2/osfmk/arm64/loader_return.c

LC_ALL=C make kernel DEVICE=xaga
make payload DEVICE=xaga

DEVICE=xaga ./mtk/loader/build.sh \
  -DBOARD_NO_UART -DBOARD_NO_OVL -DBOARD_SKIP_MENU -DBOARD_NO_CONNSYS \
  -DXNU_CORES=4 -DXNU_VERBOSE=0 -DXNU_DISPLAY=1 \
  -DXNU_WATCH_SECONDS=0 -DXNU_RETURN_AFTER='"0"' \
  -DBOARD_REPORT_PAGES=0 -DBOARD_REPORT_SYSTEM_IMAGE=0

python3 mtk/loader/build_flashed.py     # → xnu-flashed-slot_a.img（约 22.9 MB）
```

上面这组参数就是 Release 用的。调试时把 `-DXNU_RETURN_AFTER='"0"'` 换成 `'"70"'`，XNU 跑 70 秒后交回 loader，loader 自动 `chain_android()` 回 Android，再用 `sh mtk/tools/xaga-pull-log.sh $S` 取日志。

两个厂商固件头要先生成：

```bash
mtk/tools/mknvtfw.py <厂商触控 bin>        # → drivers/input/hakios.nvt_fw.h
mtk/tools/mkmalifw.py /path/to/mali_csffw.bin  # → drivers/gpu/hakios.mali610_fw.h
```

`mali_csffw.bin` 从手机的 `/vendor/firmware/` 取（`adb pull`，`su`）。它必须是**这颗 SoC 自己的那份**：不同 SoC 的 CSF 构建不可互换，RK3588 的是 274432 字节、sha256 `8e7c821a…`，当前本地内嵌的是 258048 字节、sha256 `de22d2fc…`，其提取来源尚待重新核实；xaga-r54 参考项目还提供 282624 字节的另一版本。文件大小本身不能证明某份固件正确。

GPU 的上电由 loader 做、内核只负责固件与页表，这是有意的分工：

| 宏 | 默认 | 作用 |
|---|---|---|
| `BOARD_MALI_POWER` | `1` | loader 进入 XNU 前给十二个域上电；也守卫 `chain_android()` 里的清理 |
| `BOARD_MALI_PREPOWER` | `1` | 单独关掉「预先上电」，保留清理 |
| `BOARD_MALI_DOMAINS` | `2` | `1` 只上 mfg1，`2` 上 mfg1+mfg2 |

`-DBOARD_MALI_POWER=0` 看起来像"让 loader 完全不管 GPU"，但它**同时会把清理编掉**——域留在开着的状态交给 Android 的 gpufreq，那块板会在 adb 出现之前复位，表现成一遍遍重刷同一个镜像。要做冷启动对照就用 `-DBOARD_MALI_PREPOWER=0`。

### 刷入

```bash
export S=${HAKIOS_SERIAL:?set HAKIOS_SERIAL}     # 换成自己的
adb -s $S reboot bootloader
fastboot -s $S flash boot_a xnu-flashed-slot_a.img
fastboot -s $S reboot
```

刷完停在 iOS。

### 回 Android

```bash
fastboot -s $S flash boot_a backup/boot_a_magisk.img
fastboot -s $S reboot
```

`mtk/tools/xaga-cycle.sh` 会检查备份存在才肯刷。用 KernelSU 版 `boot_a`，换官方 stock 会丢 root。

### 分区

`system.apfs`（2.32 GiB）装不进 64 MiB 的 `boot_a`，从 `userdata` 尾部刻一块 `xnusys`：

```bash
HAKIOS_SERIAL=$S mtk/tools/xaga-carve.sh --gib 2.5   # 只算不写，先看方案
HAKIOS_SERIAL=$S mtk/tools/xaga-carve.sh --gib 2.5 --write
```

`xaga` 的 GPT 用 **4096 字节逻辑块**（header 在 byte 4096，不是 512）。刻完执行 `fastboot erase userdata`，让 Android 按新尺寸重建 f2fs。

---

## 移植时遇到的一些困难

细节单独写在 `docs/` 里：

- [UFS](docs/UFS.md) —— 从读不出一个字节到 HS-G4 双通道，2.32 GiB 读进内存
- [板级常量出处](docs/BOARD.md) —— `board.h` 里每个数字从哪来
- [没有串口怎么取日志](docs/DEBUGGING.md) —— logbook、看门狗快照、像素色带

### UFS

XNU 内核已在 LUN 2 上完成两次双块 READ(10) 实机验证，起始 LBA 分别为 1 和 2。命令回读、逐块 CRC32 和原厂恢复见 [Trial722–723 交付记录](docs/headset-wip/UFS-VARSTART-DELIVERY-20261118.md)。

| 症状 | 根因 |
|---|---|
| `HCS` 恒 `0x0`，写 `HCE` 读不回 1 | 电源域和参考时钟由 TFA 通过 SMC 授予，纯写寄存器无效。`MTK_SIP_UFS_CONTROL = 0xC2000276` |
| `IS` 写宽掩码后门铃彻底死 | `IS` 是写 1 清零，写 `0xffffffff` 会把整个中断状态机打死。只能写单 bit |
| 清 `HCE` 后寄存器块永久读 0 | 不能清 `HCE`。SPM 会把无时钟域断电，之后整块读 0（`IE` 仍可写 ⇒ 不是总线问题） |
| `PWR_FATAL_ERROR`、三个 READY 位全灭 | `UTRLCLR` 只能在列表停止时写（JESD223）。顺序反了控制器判死，`UTRLRSR` 再也置不上 |
| `OCS_PEER_COMM_FAILURE` | 设备 RST_n 被脉冲后对端 UniPro 栈归零，必须 `DME_RESET → DME_ENABLE → LINK_STARTUP` |
| SCSI 命令全返回 `response 0x1` | 缺 `fDeviceInit` 握手：`SET_FLAG(FDeviceInit)` 再轮询 `READ_FLAG` 清零 |
| 读盘 43 分钟 | 链路停在 PWM-G1。跑 `DME_SET(PA_PWRMODE)`，判据是 `HCS` bits 10:8 = `PWR_LOCAL`。通了之后 HS-G4 双通道，2600× |
| 8 MiB 请求超时 | 轮询预算 `UFS_MAX_POLLS` 没按数据量缩放。8 MiB 一次约需 880 万次轮询 |

`mtkloader` 全程 MMU 关闭，所有内存当 device memory：只能 32 位对齐访问、无 SIMD、非对齐宽访问会 fault 而不是读出错值。

### 引导链

LK **忽略 Image 头的 `text_offset`**，把程序固定放在 `0x40000000`。链接脚本写 `0x40080000` 的话，所有 `adrp` 绝对寻址整体偏 512 KiB，`parse_payload()` 读到的魔数是垃圾，然后静默进 `chain_android()` 循环重启。

修法：`link.ld` 改 `. = 0x40000000`，`start.S` 的 `text_offset` 改 0，栈挪到 `+0x30000`，`payload_find()` 用 `adr x0, _start` 拿真实地址。

`chain_android()` 把 `boot_a+0x40000` 的 Android Image 拷到 `0x40080000`，源在 `0x40040000`，目标比源高 —— 正向逐 8 字节拷贝会自我覆盖。改成双向拷贝加尾部逐字节。

### iOS 用户态

**Data Migration 死锁**：`36 checks 0 failed`、`Early boot complete`、SpringBoard 和 backboardd 全部 spawn，但屏幕停在 BootUI overlay 不撤，`Main will unblank` 一次都不出现。

根因是 `datamigrator` 靠 `/private/var/mobile/Library/Preferences/com.apple.migration.plist` 判断要不要迁移。文件在源码树里存在，但 `userland/build.sh` 把它写进 `var.skel` 的那段在 `if [ -d $DARWIN/rootfs/usr/lib ]` 块里，该目录不存在时整块被跳过，`/private/var` 每次启动都是空的，反复迁移。

同一个 `if` 还吞掉过 `cp obj/init root/sbin/launchd`、dyld 缓存别名、`libhakios*.dylib`。现在都挪到 `fi` 之后无条件执行。

**dyld 共享缓存**：iOS 的 `/usr/lib/libSystem.B.dylib` 只存在于 shared cache。缓存实体在 `system.apfs` 的 `/System/Cryptexes/OS/System/Library/Caches/com.apple.dyld/`，dyld 首选 `/System/Library/Caches/com.apple.dyld/`，那个目录不存在。用 APFS 合成目录的 `PATH=TARGET` 别名：

```c
check(synthetic_dir("/System/Library/Caches=/System/Cryptexes/OS/System/Library/Caches"),
      "the dyld shared cache reachable as /System/Library/Caches");
```

**launchd 权限**：`umask 0002` 会让 `root/` 树变成 0775/0664，launchd 要求 plist 只能 root 写，报 error 122。`mkapfs.py` 的 mode 取自主机文件，打镜像前先 `chmod` 一遍。

### 触控

反汇编真机的 `nvt36672c.ko`、对着 `nt36xxx*.c` 逐函数比对，才把这条链走通。踩过的坑按代价从大到小：

1. **所有多字节写的第一个字节必须置 bit7**（`SPI_WRITE_MASK`）。漏了芯片把每块当**读**，139264 字节固件一个都没进去，而 CRC 还会"通过"——读回来的是事件缓冲的填充值 `0x77`。我为此以为固件灌好了，其实一个字节都没写。
2. **`touch_eng_rst` 和 `touch_keep_fw` 不能同时开**。前者把芯片复位进 bootloader ROM，后者拒绝灌镜像，芯片整轮停在"等镜像"，读出来的 FWINFO 是垃圾（`ver c0 xnum 91`）、`reset state` 低于 `0xA0`。我曾把这个状态当成"芯片 flash 里的固件不在跑"，是很贵的误判。现在代码里直接拒绝这个组合。
3. **INT 高有效，且脉冲只有微秒级**。第一版主循环用「连读 256 次 GPIO 再睡 200 ms」，那 256 次只覆盖 25 µs，而 Android 侧 `mtk-eint 135` 大约每 6.5 ms 一个边沿 —— 等于漏掉 99% 的脉冲。改成「等待本身就是采样循环」：每 50 µs 采一次、铺满整个 200 ms 窗口，边沿计数从 0 变成几十。
4. **`bad report` 分支不能 `continue`**。它跳过循环末尾的 `delay(200000)`，把 200 ms 的读节奏变成 2.76 ms（实测 378 次读 / 1.044 s）。注释里我自己写过「读速必须比报告率低两个数量级」，结果坏路径成了最快路径，正好把芯片状态机推过头、读出 `0x77`。
5. **`taken` 要提到 `for` 之外**。原来声明在循环体内每轮重置，`taken < 16` 恒真，逐字节 dump 每轮都打，把 1 MB 内核环缓冲塞满 —— 这是「日志里看不到更早输出」的真凶。
6. `nvt_read()` 不设 page（厂商依赖 probe 时锁存），每个 CRC 读之前必须显式 `nvt_set_page()`。
7. 指纹偏移是 `FINGER_BYTES * i`，不是 `1 + 6*i`。

8. **固件要选 Android 自己加载的那一份，不是身份对得上的那一份**。这条最贵：`novatek_nt36672e_l16_fw01.bin` 的 FWINFO 是 `xnum 16 ynum 36 xmax 1080 ymax 2460`，跟 Android 报的一字不差，看着完美；灌进去基线卡 `a1` 三十秒不动，一个报告都不出。`novatek_ts_fw.bin` 的 FWINFO 是 `xnum 18 ymax 2400`，看着"错"，却能跑——我曾拿它当正确答案，就是它让 y 轴被压成 243 个码值。真相在开机 dmesg 里：

```
nvt_match_fw 1260: start match fw name
nvt_get_panel_type 1240: match panle type, fw is [novatek_nt36672e_l16_fw02.bin]
update_firmware_request 321: filename is novatek_nt36672e_l16_fw02.bin
nvt_bin_header_parser 182: ovly_info = 1, ilm_dlm_num = 2, ovly_sec_num = 2, info_sec_num = 13, partition = 17
nvt_update_firmware 1180: Update firmware success! <83891 us>
nvt_get_fw_info 754: FW type is 0x01, fw_ver=22
```

`nvt_match_fw` 按 lockdown 字节 `0x53 0x42`（CSOT 面板）选了 cfg_1 → **fw02**。也就是说 `fw_ver=22` 不是芯片出厂固件，而是刚写进去的 fw02 报的版本 —— "12 个 bin 里没有 22 号版本"曾被我当成"Android 没灌固件"的证据，其实是版本号藏在固件内部的 info 区，跟 `nvt_get_fw_need_write_size` 取的那个字节不是一回事。

9. **换对固件后，报点格式也变了：4bit 压缩 → 10× 十分之一像素**。旧固件下 `x=(b1<<4)|(b3>>4)`、`y=(b2<<4)|(b3&0xf)`，y 只有 8+4 位所以跨度只剩 243；fw02 下是 `x=(b1<<8)|b2 / 10`、`y=(b3<<8)|b4 / 10`，直接满量程。我曾用 10× 分支解出 x=1568（>1080）而否掉它 —— 那是旧固件下的数值，换了固件就对了。**x 也不需要镜像**：`1080−x` 同样是旧固件的假象。

还有两个框架级的：XNU 的 `delay(int usec)` 收**微秒**，按毫秒写会短 1000 倍；logbook 是**环形缓冲**，判读前必须先按 header 的 `len` 截断，否则会把上一次启动的残留当成这一次的证据（我因此误判过两次）。

打通后的日志：

```
nvt: the image was accepted on attempt 1; the reset state reads a0
nvt: crc flags 04 (done 1 ilm 0 dlm 0); ilm e970fade vs e970fade same; dlm c55414aa vs c55414aa same
nvt: fw info ver 22 (~dd) xnum 16 ynum 36 xmax 1080 ymax 2460 buttons 0; consistent
nvt: slots 1:2/103,2280 all 0a 04 08 59 17 07 ff ff ...
nvt: 400 reports, 42 positions, 400 edges on the line, 0 bad; line idle
```

`0a` = `(1<<3)|2`：手指 1、状态 2（按下/移动）。`04 08 59` → `x=((0x04<<8)|0x08)/10 = 103`、`y=((0x59<<8)|0x17)/10 = 2280`。

五点标定对照（fw02 + 10× 解码）：

| 按的位置 | 驱动解出 | Android 同位置 | 差 |
|---|---|---|---|
| 左下 | (103, 2280) | (91, 2363) | +12, −83 |
| 右下 | (981, 2360) | (1003, 2383) | −22, −23 |
| 左上 | (113, 100) | (91, 157) | +22, −57 |
| 右上 | (965, 134) | (997, 116) | −32, +18 |
| 中心 | (535, 1385) | (573, 1290) | −38, +95 |

最大误差 95 px，约半个指尖。实际点图标能打中。

用户态侧不用改 —— 属性协商本来就是通的：

```
[08:00:26.923] [TouchEvents] digitizer attached
[08:00:26.923] [TouchEvents] *** acquired main display digitizer (after 0.00561577s)
[08:01:09.326] [TouchEvents] create touch stream <BKDigitizerTouchStreamClient: … pid: 6(vD); SpringBoard; system-gestures
   hakios: input: sample type 1 finger 1 at 15670 19268
   hakios: input: sample type 3 finger 1 at 15670 19268
   hakios: input: sample type 1 finger 2 at 39478 6902
```

`sample type 1` = DOWN、`3` = UP。`create touch stream` 且 `pid: 6(vD); SpringBoard` 说明上层消费者已经订阅 —— 有些 MTK 移植停在「`digitizer attached` 之后没有 `create touch stream`」，那是 HID 服务属性（`bundleID`/`pid`/`PrimaryUsagePage`）没补全，让 backboardd 判成「matched 但不可用」。

---

### 画面右移：引擎的 plane 地址比 kernel 写入地址高一页

排错顺序是这样的，每一步都排掉一个嫌疑：

- `MiniIOMobileFramebuffer: swap 7 layer 0: surface 3 (1080x2460 'BGRA') from 0,0 1080x2460 to 0,0 1080x2460` —— 合成器坐标完全恒等
- `dsi size_con 0x99c0168`：`[31:16]=0x99c=2460`、`[15:0]=0x168=360`，而 `360 = 1080/3` 正是 DSC 3:1 压缩后的每行字节数，DSI 侧自洽
- `panel 1080x2460 rowbytes 4352, picture 1080x2460 crop 0 fill 1080` —— XNU 侧几何全对

dump OVL 还有一个坑：`src_con 0x2` 说明在用的是 **layer 1**，第一版只读 layer 0 的寄存器，全是 0、看着像"没配"。按 `src_con` 选层、扫全部 6 块之后才看到真相：

```
ovl4 l0 size 0x99c021c offset 0 pitch 0x1100 addr 0xfe14f000
ovl6 l0 size 0x99c021c offset 0 pitch 0x1100 addr 0xfe14f870
```

`offset` 全 0、`size` 是完整的 2460×1080，但 **addr 是 `0xfe14f000`，而 loader 交给 kernel 的是 `0xfe14e000`** —— 差一页 `0x1000`，在 pitch 4352 下正好每行错开 1024 像素，看起来就是整体右移。

两条从 kernel 侧闭合的路都试过，都不行：

1. **驱动里把 `fBase` 往前挪一页** ⇒ 帧缓冲映射是 `round_page(height * rowbytes)`，没有余量，最后几行写到映射外，`drawRows()` data abort。
2. **把 `LK_FB_BASE` 改成 `0xfe14f000`** ⇒ 写入仍在区域内，但面板打 SError（总线拒绝正在被覆盖的那帧）。

最后反过来做：**把引擎的 plane 地址下移一页，对到 kernel 写入的地方**。不碰任何内存映射，只写一次寄存器，`fb_disp` 下一次 swap 就能验证。

关键是那一次写要**给所有 plane 加同一个 delta**，而不是都设成同一个地址：

| 做法 | 现象 |
|---|---|
| 两层都设成 target | 两层扫同一块内存 ⇒ 分块 + 横向撕裂 |
| 保留相对偏移但参照点取最高层 | delta 差一个 DSC slice（540 px × 4 = `0x870`）⇒ 画面从正中裂开、左右互换 |
| 只移动最低层 | 左半对、右半错 |
| **所有 plane 加同一个 delta** | ✅ 正常 |

`ovl6 - ovl4 = 0x870 = 540 像素 × 4`，而面板的 `DSC_SLICE_WIDTH` 正好是 540 —— 这不是巧合，两层扫的是同一幅画面的两个 slice。

### Mali-G610：CSF 固件与 MCU

这颗 GPU 和 Adreno 完全不是一个结构。Valhall 之后的 Mali 把调度搬到了一颗**片上 Cortex-M7**（CSF 固件）里：AP 侧只负责上电、建页表、把固件映像装进共享内存，然后把 `MCU_CONTROL` 写 `AUTO`，之后所有 job 都靠门铃和共享接口跟它说话。所以「GPU 驱动」在这台机器上是两段完全不同的活：一段是电源与时钟，一段是跟 M7 的握手。

#### 电源：十二个域，缺一个都不行

MT6895 的 MFG 电源域是 **十二个**（`mtk-scpsys-mt6895.c`，`ctl_offs 0xEBC..0xEE8`，步长 4），依赖链是 `mfg1→mfg2→{mfg3..mfg6}`、`mfg3→mfg7→mfg9`、`mfg4→mfg8`、`mfg5→mfg10→mfg12`、`mfg6→mfg11`。`mfg1` 在厂商头文件里就标注着 `/* MPU, CM7 */`——**M7 就在第一个域里**。

踩的第一个坑是「ACK 不可靠」：`.sta_mask = GENMASK(31,30)` 这两位在真机上经常只回 `01` 而不是 `11`，但域其实已经起来了。按 ACK 做 early-return 会留下半开的域，所以改成「写完之后按 `0x1C001F34` 的实际状态统计，ACK 只当参考」。

踩的第二个坑更贵：`0x1C001F3C` 这个偏移在厂商 `gpufreq_mt6895.h` 里叫 `PWR_STATUS_OFS`，但 `clkchk-mt6895.c` 里 `0xF34` 才叫 `PWR_STATUS`、`0xF3C` 是 `XPU_PWR_STATUS`。**照抄厂商那份判定会永远读到 `0x4`。**

踩的第三个坑是 SRAM：十二个域**每个都带 `sram_pdn_bits GENMASK(8,8)` / `sram_pdn_ack_bits GENMASK(12,12)`**，包括 mfg1 和 mfg2。只做「置 `PWR_ON`+`PWR_ON_2ND`、清 `ISO`/`CLK_DIS`、置 `RST_B`」而不清 SRAM 掉电位，域会漂亮地报 `ACK=3`，然后 M7 **一条指令都取不到、也不报 fault**。控制字长这样：

```
0xc000110d   bit8=1 SRAM_PDN  bit12=1 SRAM_ACK   ← M7 的 SRAM 还在掉电
0xc000000d   bit8=0          bit12=0            ← 正常
```

这个坑的样子值得记下来：EPU 状态一切正常、`MCU_STATUS` 停在 `ENABLED`、`AS_FAULTSTATUS` 恒 0、MMU 无页错、写 `DISABLE` 也不回落。看起来像「固件有 bug」，实际是**核没电**。

#### 时钟

两路要分开看：

- `mfg_sel_0`（`CLK_CFG_30` bit16）走 `mfg_ref_ck`（26 MHz 晶振）或 `mfgpll_ck`
- `mfg_sel_1`（`CLK_CFG_30` bit17）走 `mfgsc_ref_ck` 或 `mfgscpll_ck`，而 `mfgsc_ref_sel`（`CLK_CFG_5` bit1:0）又能在 `{26 MHz, univpll_d6, mainpll_d5_d2}` 里选

先切 **26 MHz 晶振**再上 PLL，是个有用的排错顺序：晶振在全 SoC 常开，选它不可能让 GPU 完全没时钟。如果 26 MHz 下 `GPU_ID` 能答（`0xa8670004`），就说明供电一直是对的、只缺时钟；若仍为 0，问题在别处，再怎么调 PLL 也找不到。

MFGPLL 300 MHz 是厂商表里最低的一档：`26M × 0x1713b1 / 2^14 / 8`，VCO 2400 MHz 落在 1500..3800 窗口里。寄存器顺序是 `CON3` 置 `PWR_ON` → 清 `ISO_EN` → `CON1` 写 `PCW_CHG|POSDIV_8|PCW` → `CON0` 置 `PLL_EN` → 最后才 `CLK_CFG_30_SET` 切 `mfg_sel_0`。这样 PLL 失败也还留在晶振上跑。

#### 两段容易漏的厂商代码

`gpufreq/v1` 有、`v2`（mt6895）**没有**的两段，正是最容易漏的：

```c
/* MFG_ASYNC_CON 0x13FBF020：v2 只开 [23]/[25] 的 SLV 侧，master 侧没人开 */
val |= (1 << 22) | (1 << 23) | (1 << 24) | (1 << 25);
/* MFG_QCHANNEL_CON 0x13FBF0B4 [4] QCHANNEL_ENABLE */
/* MFG_ASYNC_CON_1 0x13FBF024 [0] FAXI_CK_SOC_IN_EN */
```

以及一个**观测窗口**，厂商自己在 `__gpufreq_check_bus_idle()` 里用：

```c
writel(0x1,  mfg + 0xB4);    /* MFG_ACTIVE_SEL */
writel(0x3,  mfg + 0x170);   /* MFG_DEBUG_TOP_SEL */
/* 0x13FBF178 bit2: 1 = 总线空闲, 0 = 有事务 */
```

这是判断「MFG 的 AXI 上到底有没有东西在跑」的唯一现成出口，比猜寄存器有用。

#### 页表与地址空间

CSF 的 MMU 和我们熟悉的 ARM SMMU 不是一回事，它是 Mali 自己那套：`AS0` 归 MCU，`AS1..AS7` 给 context。MCU 的地址空间号是 **0**（`mali_kbase_csf_firmware.h` 里 `#define MCU_AS_NR 0`），不是 1。

三个容易写错的地方：

| 项 | 正确值 | 说明 |
|---|---|---|
| 表指针（L0–L2）编码 | `3` | 不是 `1`；`1` 是 L0–L2 的 block 映射 |
| 叶页（L3）编码 | `3` | |
| `AS_TRANSCFG` | `0x42000006` | `ADRMODE_AARCH64_4K(6)` + `PTW_MEMATTR_WB(2<<24)` + `PTW_RA(1<<30)` |
| `AS_MEMATTR` | `0x00084c8d888d8f88` | kbase 的固定索引表，不是 panthor 那套 `mair_to_memattr` |

`AS_COMMAND` 只有 `UPDATE(1)` 会真正触发走查。**每一次 UPDATE 都会抬 `MMU_IRQ_RAWSTAT` 里对应的 `MMU_BUS_ERROR(n)`（bit `n+16`）**——七个地址空间各一位，一个不漏，详见下面「一个被用错了十几轮的前提」。CSF 构建下的 kbase 把 bus-error 的处理全包在 `#if !MALI_USE_CSF` 里，也就是说这个位在 Android 上大概率也一直挂着，只是没人读。**`AS_FAULTSTATUS`/`AS_FAULTADDRESS` 只对页错误有意义，对 bus error 没有**——它们恒 0 不能当作「没有 fault」的证据。

#### 固件容器

`/vendor/firmware/mali_csffw.bin` 是 258048 字节的自描述容器，magic `0xc3f13a6e`。头里两个字段容易混：

```
off 16 = 0x300 = 768   ← entry 表尾（不是文件长度！）
off 20 = 0x2000 = 8192
```

按 768 解析，21 条 entry 干净收尾：10 条 iface（其中 3 条是 protected-mode、2 条 size 0）+ type1×4 + type3×5 + type6×1 + type5×1。

向量表在 section 0，头两个字是 `0x02040000`（初始 MSP）和 `0x010018ed`（Reset_Handler，Thumb 位）。**VTOR 必须是 0，固件自己不设**；而 `MSP = 0x02040000` 落在 section 2 上界 `0x203e000` 之外 0x2000 字节——这条到现在还没修，等 MCU 真能跑起来再说。

#### Google 与 MTK 在这里的分叉

`/proc/gpufreqv2/gpufreq_status` 是很值得翻的东西，它一句话说清了为什么「照抄厂商 gpufreq 的上电九步」是死路：

```
[Common-Status] GPUEB Support: On
```

`gpueb-support = <1>` 意味着 `gpufreq_mt6895.c` 的 probe 直接 `goto register_fp`，**整段跳过 `__gpufreq_power_control()`**——那条九步 POWER_ON 在 xaga 上根本不执行，GPU 的电源和时钟由一颗独立的 GPUEB 协处理器自己管。所以 AP 侧看到的 SPM 十二域状态，不一定是 GPUEB 认的那份。

---

## 正在卡的地方

### USB：PHY 的 D+ 拉不起来

控制器寄存器已经和 Android 工作态逐位对齐（`MISC_CTRL 0x80000003`、`LTSSM_CTRL 0x223`、`U3_CTRL_0P 0x88`、`DEVICE_CONTROL 0x99`、`POWER_MANAGEMENT 0x64e1`），`SOFT_CONN` 也置上了，但：

- `USB20_OPSTATE` 恒 0
- 六个 cable 中断（`CONN`/`DISCONN`/`SOF`/`RESET`/`RESUME`/`SUSPEND`）全部使能，几秒内零触发
- 主机侧 `dmesg` 在整个 iOS 窗口里零 USB 事件

MAC 侧没看到主机，问题在 PHY 的 D+ 比较器。已排除：

| 尝试 | 结果 |
|---|---|
| PHY 全量 bring-up（`ACR0`/`ACR1`/`ACR5`/`ACR6`/`DTM1`，按 `phy-mtk-xsphy.c` 顺序） | 写入生效，`dtm1 0x226`，D+ 仍不拉 |
| 强制 `VBUSVALID`/`AVALID` 到 `DTM1` | 无效 |
| 关 `P2A6_RG_OTG_VBUSCMP_EN` | 无效 |
| `P2A6_RG_BC11_SW_EN` 关掉 | 无效 |
| `U2_CTRL_0P` 加 `OTG_SEL`/`FORCE_IDDIG`/`RG_IDDIG` | 推错角色，`VBUS_VALID` 掉 |
| `IP_PW_CTRL0` 软复位 + 完整冷启动序列 | 干净执行，`DC_SESSION` 丢失 |
| 端口 PDN/DIS 电源循环 | 带走 `LPM_HRWE`、`DC_SESSION`、`VBUS_VALID`（后者软件写不回来） |
| `USB2_TEST_MODE` 的 `FORCE_FS` | 无效 |
| `usb_dp_selector@10005600` 切到 USB | 写进去了（`0x800`），无效 |
| VID/PID 换成 fastboot 的 `18d1:d00d` | 主机仍不枚举（排除 VMware 仲裁器） |

下一步候选：`u2_phy_slew_rate_calibrate()`（`U2FREQ` 那组寄存器全是 0，厂商在 `power_on` 之后必调的那段从未跑过），以及 PHY 的 `ref_clk`（DTS 里 `clock-names = "ref"`，从未使能）。

主机侧是 VMware 环境的 Ubuntu，手机经 USB 透传，`lsusb -t` 走 `xhci_hcd`。

### 按键

xaga 的键分在两处，这点很难从源码看出来：

| 键 | 实际路由 | 说明 |
|---|---|---|
| 音量下 | keypad `1c00e000`（`mediatek,kp`） | `hw-init-map` 只有 key 0 = 114；只在 LK 里能读到 |
| 音量上 | **MT6363** 的 home 键 | `linux,keycodes = <115>` |
| 电源 | **MT6363** 的 power 键 | `linux,keycodes = <116>` |

keypad 的五个 16 位状态寄存器在真机上恒读 `ffff`（Android 里也一样），所以音量上/电源根本不在这块。它们挂在 `/spmi@1c804000/pmic@4/mt6363keys`，要走 SPMI。

#### 先确定寄存器，再确定传输

`/sys/kernel/debug/regmap/0-04/registers` 就是 MT6363 的完整寄存器表（65536 行，需先挂 debugfs），既能看到真实值，也能在按键时抓差分。用它确认了三件事：

- 键状态寄存器是 **`0x001e`**，不是厂商 mt6359 用的 `TOPSTATUS 0x2a`（本机 `0x2a` 恒 `0x88`，按键时不动）。
- **bit 1 = 电源、bit 3 = 音量上**，位清 0 表示按下。
- 按住音量上：`001e: 1e → 16`（异或 `0x08`）；按住电源：`001e: 1e → 1c`（异或 `0x02`）。

先把这个定下来很关键：否则传输修通之后仍然读不到东西，会误以为是传输还没通。

#### SPMI 的四道坎

**一、通道号是数组下标，不是字节偏移。** DTS 的 `swinf_ch_start = 0x0a`，厂商算法是 `PMIF_CHAN_OFFSET(5) × soc_chan(2) = 10`，加在寄存器表的**下标**上。十个下标之后是 `SWINF_2`。第一版把 `0x0a` 直接加在 `SWINF_0` 的地址上（`0x0c0a`），落在 `SWINF_0` 自己的 dword 中间，传输永远等不到完成。

**二、这块板的 PMIF 是 mt8195 那套布局，不是 mt6873 那套。** 用 `pmif_access` 逐个偏移扫出来对照：

| 寄存器 | mt8195 | mt6873 | 实测 |
|---|---|---|---|
| `CMDISSUE_EN` | `0x03B8` | `0x03B4` | `0x3B8` 读得出 `0x1`，`0x3B4` 恒 `0` |
| `TIMER_CTRL` | `0x03E4` | `0x03E0` | `0x3E4` 读得出 `0x3`，`0x3E0` 恒 `0` |
| `SPI_MODE_CTRL` | `0x0408` | `0x0400` | `0x408` 读得出 `0x225d`，`0x400` 恒 `0` |
| `SWINF_2_ACC` | `0x0880` | `0x0C80` | `0x880` 读得出 `0xc50011c4`，`0xC80` 恒 `0` |
| `SWINF_2_STA` | `0x08A8` | `0x0CA8` | `0x8A8` 读得出 `0x8441`，`0xCA8` 恒 `0` |

所以这套是 `SWINF_0: ACC 0x0800 / WDATA 0x0804 / RDATA 0x0814 / VLD_CLR 0x0824 / STA 0x0828`，每通道 `0x40`。

**三、通道数只能开一个。** DTS 里 `pmif` 的窗口只有 `0x8ff` 字节，而 `SWINF_3` 在 `0x8C0`、之后的通道更远——**都在窗口外**。板上访问未映射地址是总线 abort，而且这块板没有异常向量，核心直接停死、看门狗来不及，于是反复重入同一镜像，看起来像"启动循环"。这个坑我踩了两次。改法是只用一个通道，把搜索循环整个去掉。

**四、opcode 不是 SPMI opcode。** 命令字 `(opc << 30) | (sid << 24) | ((len-1) << 16) | addr` 里的 `opc` 是 arbiter 自己的编号，厂商映射是：SPMI `0x60..0x7f` → `PMIF_CMD_REG`（`1`）、SPMI `0x20..0x2f` / `0x38..0x3f` → `PMIF_CMD_EXT_REG_LONG`（`3`）。MT63xx 的 PMIC 是 **16 位扩展寄存器**，必须用 `3`。一直写 `1` 的话，状态机会停在 `4`（错误态）而不是 `WFVLDCLR(6)`，数据寄存器读回 `0`——于是所有位都被当成"按下"，日志里出现两个键同时按住的假象。

#### 修通之后

```
mt6895-keys: 0x1e moved 0x1e 1e -> 16
mt6895-keys: pmic bit 3 down (register 16)      ← 音量上
mt6895-keys: 0x1e moved 0x1e 16 -> 1e
mt6895-keys: pmic bit 3 up (register 1e)
mt6895-keys: 0x1e moved 0x1e 1e -> 1c
mt6895-keys: pmic bit 1 down (register 1c)      ← 电源
```

再到 backboardd：

```
[Button] VolumeIncrement page:0xC usage:0xE9 downEvent:1 down
[Button]  0xC/0xE9/10201AB000002 began: ... destinations:<system; display: builtin; pid: 5
[Button] VolumeIncrement page:0xC usage:0xE9 downEvent:0 up
[Button]  0xC/0xE9/10201AB000002 finished: firstDown:0.142s ago
```

**电源键能熄屏**，说明内核 → HID → backboardd 这条链是完整的。音量键的 HID 事件也一样成对到达 backboardd，但系统音量不变、音量条不弹——backboardd 收到后要把音量转给音频系统，而这台机器的音频只有一个空壳驱动（`HakiosAudio.driver`）和 `/dev/hakios-audio`，没有当前输出路由，没有可调的音量。**所以音量键的剩余工作量属于音频子系统，不属于按键驱动。**

### GPU：判据错了，核一直在跑

2026-11 中旬这里写的是「M7 收到了启动请求，但一个指令都没执行」。那个结论是错的，
错在读错了寄存器：`JOB_INT_STATUS` 的 `GLOBAL_IF(bit31)` 在 Android 上也不升起，
它本来就不是「固件启动成功」的标志。

真正的判据是**固件自己写的那两个字**：

```
mali: version word 0x1010000 (written by the firmware)
mali: the MCU is up; talking to the global interface
mali: global interface config + ping answered (req 0x10e ack 0x10e, job irq 0)
mali: M1 done: the firmware is running and the global interface answered
```

`sentinel` 哨兵 `0xff5aa5f0` 如果原样读回，才说明没跑；读到 `0x1010000` 就是跑了。

沿着这条线继续走，后面的事记在几个里程碑笔记里：

| 里程碑 | 镜像 | 结果 |
|---|---|---|
| M2c | `boot-991` | AS1 页表，三个 PA 全 6.49 GiB |
| Task 2 | `boot-992` | 六核 shader core 上电，16/16 线程写对 |
| M3 | `boot-994` | panthor UAPI，`panthor_test` 10/10 |
| M4a | `boot-995` | Mesa panfrost 画出三角形，error 0 |
| M4b | `boot-996` | 零拷贝 5.77 ms / 173 fps |
| M5 | `boot-997` | backboardd 上 GPU |

排查过程的完整记录，包括那几个用错了的判据和它们是怎么被推翻的，搬到了
[docs/GPU-HISTORY.md](docs/GPU-HISTORY.md)。


## 路线图

### 已经过的

- [x] 引导链：LK → `boot_a` 里的 mtkloader → XNU，不经 UEFI
- [x] 自编译 XNU 起来，`4 of 4 processors are running`
- [x] UFS HS-G4 双通道读到 `system.apfs`；64 GiB 数据卷挂成 `/private/var`
- [x] 显示：1080×2460 全屏、叠加层、双缓冲零撕裂、画面右移修正
- [x] 触控（Novatek NT36672E）：固件选型 + 10× 解码 + WDT 热重载
- [x] 按键：MT6363 `0x001e` + SPMI mt8195 布局 + `EXT_REG_LONG`（电源键可用）
- [x] 壁纸（WallpaperKit）：`display-scale=3` + 清 `MobileGestalt` 缓存后恢复彩色
- [x] 帧率：144 Hz 面板跑到 **126 fps**（双缓冲 + `fb_filter=0`）
- [x] 无线：CONN 电源域上电、POS Part 3 五步、PMIC 双芯、A-die MT6637E2 ID

### GPU（Mali-G610）——整条链路已通

- [x] M0：十二个电源域、26 MHz 晶振 → MFGPLL、两路 mux
- [x] M1：CSF 固件装载、AS0 页表、`MCU_CONTROL=AUTO`、固件写出 `version word 0x1010000`、全局接口 ping 应答
- [x] M2c（`boot-991`）：AS1 页表，三个 PA 全 6.49 GiB
- [x] Task 2（`boot-992`）：六核 shader core 上电，16/16 线程写对
- [x] M3（`boot-994`）：panthor UAPI，`panthor_test` 10/10
- [x] M4a（`boot-995`）：Mesa 25.0.7 panfrost 画出三角形，error 0
- [x] M4b（`boot-996`）：零拷贝 MiniIOSurface，稳态 **5.77 ms / 173 fps**
- [x] M5（`boot-997`）：backboardd 上 GPU
- [x] PosterBoard（`boot-998`）：壁纸进程启动

### 还没做的

- [ ] USB 枚举通过（PHY 侧 D+ 上拉）
- [ ] USB CDC-ECM 网络链路，接上 `sys/hakios.net.h`
- [ ] 无线 Step 2.4：BT 双固件载入 + `bgfsys_power_on()` + BTIF WMT
- [ ] 无线 Step 3：`wfsys_power_on()` + Wi-Fi 固件 + `wlan_drv_gen4m`
- [ ] 音频输出路由（音量键已通，卡在没有输出通路）
- [ ] 相机
- [ ] 帧率余量：126 fps → 144 Hz 的最后 18 帧，瓶颈在 CA/GL 负载而不是显示驱动


## 致谢

- [oosexgang/hakios-xnu-kernel](https://github.com/oosexgang/hakios-xnu-kernel)
- [Apple xnu](https://github.com/apple-oss-distributions/xnu)
- [ios-sweet](https://github.com/dipa-studio/ios-sweet)


---

## 许可

`tree/` 与 `docs/` 下的内容按 MIT 发布，见 [LICENSE](LICENSE)。

内核侧（`drivers/`、`xnu/files/`）是 Apple XNU 的衍生作品，跟随上游按 APSL 2.0 发布。

不包含任何 Apple 的系统镜像、固件或商标，也不包含手机的厂商固件。iOS 用户态需要使用者从自己的固件里准备。
