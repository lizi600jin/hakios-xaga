# HAKIOS-XAGA 存储骨架 + USB 传输（Stage 2–2.3）独立交接包（顶端 `63fad73`）

面向本地 AI：本包聚焦 **“打通 `/private/var` 存储骨架 + USB CDC-ECM (`en0`) 传软件安装包/视频文件”**，仅包含对应 4 个提交补丁、关联文件快照与现有 UFS 存储状态参考文档，不含快充 / GPU / 音频支线改动。

## 1. 包内结构

- `patches/`：4 个 `git format-patch`（重编为 `0001`–`0004`，对应 `eaef771` → `63fad73`），可直接 `git am patches/*.patch`
- `files/`：这 4 个提交涉及的全部文件快照 + `docs/UFS.md` / `docs/headset-wip/STATUS-STORAGE-2026-11-22b.md`（共 28 个文件）
- `STORAGE_USB_HANDOFF.md`：本说明

## 2. 提交链（4 个提交）

| Commit | 内容 |
| --- | --- |
| `eaef771` | usb: CDC-ECM Stage 2 framing core and the /private/var media skeleton |
| `94da5cb` | usb: Gen2 QMU layer for the ECM bulk pair (Stage 2.1) |
| `8a1e45c` | usb: en0 data plane over the Gen2 QMU (Stage 2.2) |
| `63fad73` | usb: measured xaga FIFO defaults, separate TX/RX allocators (Stage 2.3) |

## 3. 宿主门禁复跑结果

| 门禁脚本 | 复跑结果 |
| --- | --- |
| `sh tools/check-usb-ecm.sh` | 通过（退出码 0） |
| `sh tools/check-mtu3-qmu.sh` | 通过（退出码 0） |
| `sh tools/check-usb-net.sh` | 通过（退出码 0） |

覆盖内容：
- **`/private/var` 媒体与文件骨架**（`userland/src/init.c` `ensure_media_skeleton()`）：在 `var.skel` 之后幂等创建 `Media`、`DCIM/100APPLE`、`Recordings`、`Library/FileProvider Storage/Downloads`（全部 `501:501`）；目录存在只重申 mode/owner，遇同名文件仅报告、绝不 `unlink`/`rmdir`。
- **CDC-ECM 帧层**（`hakios_mt6895_usb_ecm.{h,c}`，44 项断言）：控制状态机（configured + alt1 才 link up）、512 B 分段与整倍数补 ZLP、RX 重组与 13/1518 边界保护。
- **MTU3 Gen2 QMU 层**（`hakios_mt6895_mtu3_qmu.{h,c}`，117 项断言）：16 B Gen2 GPD、64 槽环、独立 TX/RX FIFO 位图分配器。
- **en0 数据面与实测默认 FIFO**（`hakios_mt6895_usb_net.{h,c}`，11 层门禁）：单页 16 KiB `kmem_alloc` + `kvtophys` 切片；按 xaga 801 实测固化 TX `0x200+15`（`CSR2 0x90020`）、RX `0x000+16`（`CSR2 0x90000`）、`slot=0` 与双独立 `g_tx_fifo`/`g_rx_fifo`。

## 4. 涉及文件清单

- `docs/UFS.md`
- `docs/USB-ECM-STAGE2.md`
- `docs/USB-QMU-STAGE2.1.md`
- `docs/USB-STAGE2.2.md`
- `docs/headset-wip/STATUS-STORAGE-2026-11-22b.md`
- `tools/check-mtu3-qmu.sh`
- `tools/check-usb-ecm.sh`
- `tools/check-usb-net.sh`
- `tools/usb-net-stub/base.h`
- `tools/usb-net-stub/kern/locks.h`
- `tools/usb-net-stub/libkern/libkern.h`
- `tools/usb-net-stub/mach/mach_types.h`
- `tools/usb-net-stub/mach/vm_param.h`
- `tools/usb-net-stub/pexpert/pexpert.h`
- `tools/usb-net-stub/sys/hakios.net.h`
- `tools/usb-net-stub/sys/mbuf.h`
- `tools/usb-net-stub/sys/systm.h`
- `tools/usb-net-stub/vm/vm_kern.h`
- `tools/xaga_mtu3_qmu_host_test.c`
- `tools/xaga_usb_ecm_host_test.c`
- `tree/mtk/mt6895/drivers/usb/hakios.mt6895_usb.c`
- `tree/mtk/mt6895/drivers/usb/hakios_mt6895_mtu3_qmu.c`
- `tree/mtk/mt6895/drivers/usb/hakios_mt6895_mtu3_qmu.h`
- `tree/mtk/mt6895/drivers/usb/hakios_mt6895_usb_ecm.c`
- `tree/mtk/mt6895/drivers/usb/hakios_mt6895_usb_ecm.h`
- `tree/mtk/mt6895/drivers/usb/hakios_mt6895_usb_net.c`
- `tree/mtk/mt6895/drivers/usb/hakios_mt6895_usb_net.h`
- `userland/src/init.c`

## 5. 本地合入与编译注意

1. 建议先切独立分支应用：
   ```bash
   git checkout -b storage-usb-2.3
   git am patches/*.patch
   ```
   若 `userland/src/init.c` 或 `tree/mtk/mt6895/drivers/usb/hakios.mt6895_usb.c` 与本地改动有冲突，保留本地已验证的基线逻辑，仅合入 `ensure_media_skeleton()` 与 `usb_net` 接线点。
2. `hakios_mt6895_usb_net.c` 依赖 `kmem_alloc`、`kvtophys`、`flush_dcache`、`hakios_net_*`、`lck_*`、`mbuf_copydata`。首次真机编译若报错，优先核对这几处 XNU 头文件与函数签名（尤其是 `flush_dcache` 参数类型），核心状态机与 QMU 逻辑均已过宿主单测。

## 6. 真机上机验证顺序（存储 + 传包日用）

1. **先确认 `/private/var` 持久化卷状态**：
   参考包内 `files/docs/headset-wip/STATUS-STORAGE-2026-11-22b.md` 与 `files/docs/UFS.md`。若本地尚未打通真实闪存 `/dev/xnusys_var` 读路径，按 `STATUS-STORAGE-2026-11-22b.md` 评估路 B（`hakios.ufs.c` 共享页通道）或沿用已有 `var_hfs=<dev>` 方案；挂载后确认 `/private/var/Media`、`DCIM/100APPLE`、`Recordings`、`Library/FileProvider Storage/Downloads` 已生成且属主 `501:501`。
   > 注：目录存在只保证路径可导航，“文件” App 侧边栏若要挂载本地目录，仍需确认 `com.apple.fileproviderd.plist` 域注册状态。
2. **拉起 USB `en0` 传包通道**：
   ```
   usb=2 usb_net=1
   ```
   串口首看：
   - `FIFO tx 0x200+15 units (measured default) rx 0x0+16 units (measured default)`
   - `ep2 IN ... csr1 0x0 csr2 0x90020`
   - `ep2 OUT ... csr1 0x0 csr2 0x90000`
   - `interface 1 alternate 1; ecm link up`
3. **验证传输与传软件安装包**：
   主机侧看到新 USB 网卡后，先手工配同网段 IP 并 `ping` / ARP 验通（若出现“首包正常、复用 RX 槽位读到旧数据”，优先检查 arm64 `flush_dcache()` 是否缺 invalidate）；通道稳定后即可往 `/private/var` 传 `.ipa` 或视频文件测试安装与播放。
   > 注：当前 Stage 2.3 为 50 ms 轮询模式（先求稳通），大文件高速传输可在确认收发无误后再补 GIC 中断注册。
