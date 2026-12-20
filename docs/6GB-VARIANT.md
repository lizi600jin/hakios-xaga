# 6 GB 版本 xaga 的差异与启动现状

> 记录时间：2026-12-17（Asia/Shanghai）。以下数字全部来自一台 **6 GB RAM** 的 xaga（Redmi Note 11T Pro，MT6895）真机实测；本仓库其它文档里的内存数字（`XNU_MEM_SIZE = 0x11b000000`、`hw.memsize = 4.42 GiB`、开机可用约 1.15 GiB）来自 **8 GB** 机。

6 GB 版本的高位内存窗口只有约 **3.0 GiB**，直接套用 8 GB 的板级参数会在启动后不久耗尽内存，SpringBoard 起不来。给 6 GB 机器打包/刷机前请先读完本文。

## 1. 8 GB 与 6 GB 对比

| 指标 | 8 GB xaga（其它文档的基线） | 6 GB xaga（实测） |
| :--- | :--- | :--- |
| 高位内存窗口 `XNU_MEM_SIZE` | `0x11b000000`（4.42 GiB） | `0xBF000000`（≈ 2.99 GiB，常写 3.0 GiB） |
| `system.apfs` 大小 | ≈ 2.32 GiB（loader 整包读入 RAM） | 同为 ≈ 2.32 GiB |
| 开机可用内存（`vm_stat` Pages free） | 约 1.15 GiB（文档记录） | **约 7 MiB**（450 页 × 16 KiB） |
| 高位窗口差 | — | 约 1.42 GiB |

## 2. 6 GB 配置的实测现象

干净运行 6 GB 配置（`boot-xaga-boot_b-6gb-final.img`）时观察到：

- 内核、USB CDC-ECM（`18d1:d00d`）与 `hakid` 能起来；`launchd`、`backboardd`、`SpringBoard` 进程都存在；
- **没有 `WindowServer`**，屏幕停在 Apple logo / 转圈；
- `vm_stat`：`Pages free ≈ 450`（16 KiB 页，约 7 MiB），wired 约 168,618 页（约 2.57 GiB），`Swapins / Swapouts = 0`；
- 没有捕获到 panic 或 Jetsam；开机约 87 秒后用户态服务崩溃（`ps` 只返回 `OK exec`，`hakid` 的 2222 端口拒绝连接）；
- 原因：3.0 GiB 高位窗口减去 loader 预读进 RAM 的 2.32 GiB `system.apfs` 后所剩无几，用户态进程一启动就耗尽。

## 3. `var_hfs=xnuvar` 尝试（`final-var`）

- 在 `final` 基础上加启动参数 `mtk_ufs_twoblock=1 var_hfs=xnuvar`，尝试用从 `userdata` 切出的 1 GiB `xnuvar` 分区（`/dev/block/sdc89`）作持久化 `/private/var`；
- 实测：HakiOS 6 GB 内核**没有**向用户态暴露 `xnuvar` 对应的块设备，`var_hfs=xnuvar` 没有生效；
- 该版本内核包含 `_hakios_mt6895_ufs_twoblock_init` 等 UFS 符号，但源码树内没有对应实现可重建。

## 4. 给后来者的说明

- 6 GB 配置**不在公开验证范围内**；README 里的 4.42 GiB 参数只适用于 8 GB 机。6 GB 机需要单独调整 `XNU_MEM_SIZE`（例如 `0xBF000000`），并把 `system.apfs` 从"整包读入 RAM"改为按需从闪存读（`root_apfs=ufs_iosroot` 方向），否则约 7 MiB 的余量不足以点亮 SpringBoard。
- 6 GB 的测试镜像（`boot-xaga-boot_b-6gb-final.img`、`boot-xaga-boot_b-6gb-final-var.img`）只在本地保存，未入库。