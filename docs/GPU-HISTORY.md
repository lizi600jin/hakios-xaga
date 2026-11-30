# GPU 排查过程：从「一个指令都没执行」到 M1

这篇是从 README 里搬出来的历史记录。它在正文里占了 369 行，而且开头的结论
（「M7 收到了启动请求，但一个指令都没执行」）已经被推翻了。搬出来是因为排查过程
本身有参考价值——尤其是那几个「看着像 A、实际是 B」的判据。

**今天的结论在 [README 的 GPU 段落](../../README.md#mali-g610csf-固件与-mcu) 和
[gpu-m2c-992](gpu-m2c-992/README.md) 起的那几篇里程碑笔记里。**

读这篇时请记住两件事：

1. 下面所有「没执行」「没升起」「不回落」都是**当时的读数**，不是今天的结论。
2. 那个最终被证明用错了的判据是 `JOB_INT_STATUS` 的 `GLOBAL_IF(bit31)`——它在
   Android 上也不升，本来就不是启动成功的标志。

---

## GPU：M7 收到了启动请求，但一个指令都没执行

> **这一段是历史记录**（2026-11 中旬）。当时的结论「一个指令都没执行」后来被推翻了：
> MCU 确实在跑，只是宿主的判据选错了。今天的状态是 M1 走通（固件写了 `version word
> 0x1010000`、全局接口 ping 应答 `req 0x10e ack 0x10e`），并且已经继续推进到
> M2c → M4b → M5。保留这一段是因为排查过程本身有价值。

上电、时钟、识别都通了：

```
mali: mfg1  MPU on: 0xc000000d
mali: mfg2  L2 on: 0xc000000d
mali: gpu_id 0xa8670004 l2 0x7130306 shader 0x130013
mali: pll: con0 0x15445 con1 0x31713b1 con3 0x80000001 cfg5 0x1010182 cfg30 0xff010000
mali: this is GPU 0xa8670004, CSF 0x40a0412
mali: mmu 0x2830 (va 48 bits, pa 40 bits) address spaces 0xff
mali: power settle: found 0x600 (all 1 single 1)
```

固件装载、页表走查、AS0 使能也是干净的：

```
mali: firmware 258048 bytes, header 0.1, entry table ends at 768
mali: 7 sections, 8 page tables
mali: walk 0:        L0 0x50008403 L1 0x5000c403 L2 0x50010403 L3 0x40000050004fc3 page
mali: walk 0x1000000: ... page
mali: AS0 readback: transtab 0x50000000 memattr 0x84c8d888d8f88 transcfg 0x42000006
```

然后就没有然后了。判据是一个**哨兵**：把 `0xff5aa5f0` 写进共享页的 `version` 字（CSF 固件启动后第一件事就是把版本号写在那儿），启动 MCU，等一秒，再读回来：

```
mali: sentinel 0xff5aa5f0 written to the version word
mali: MCU status 0 before the start request
mali: spin 0: status 1 job 0 mmu 0 fault 0 at 0 top 0x1b
...
mali: the start loop ended after 1000000 spins (halt seen 0, fatal seen 0)
mali: MCU status 1 (enabled and running), job irq 0
mali: version word 0xff5aa5f0 (untouched, so no instruction ran)
```

**（当时的结论）核一个指令都没执行。** 后来发现判据有误——见本章开头的历史标注；今天的日志里 `version word` 是 `0x1010000`（固件写的，不是哨兵 `0xff5aa5f0`），`MCU is up` 与全局接口 ping 也都应答了。**当时**的观察是：

- `AS_FAULTSTATUS`/`AS_FAULTADDRESS` 恒 0 ⇒ 不是取指 fault
- `JOB_INT_STATUS` 的 `GLOBAL_IF(bit31)` 从未升起
- 百万次自旋里 `MCU_STATUS` 从未变成 `2`（HALT）或 `3`（FATAL）——而 Android 每一轮都能读到 `2`
- 写 `MCU_CONTROL = DISABLE` 之后状态仍停在 `1`，状态机出不来
- MFG 的 AXI 从启动那一刻起就 `0x1b`（非空闲），一直不回落，且**关掉核也不回落**

为了排除「是不是固件有问题」，做过一个决定性实验：**把固件入口换成自己写的 32 字节 Thumb 桩**（按 Cortex-M 的假设写的；G610 的 CSF 核到底是哪一颗 ARM 核，公开资料里查不到，这也是这个实验的一个弱点）——三条 `str` 到共享页，分别是 `0x11`、`0x22`、`0xdeadbeef`，不需要栈、不碰共享接口、不碰 `0x40000000` 那组内部寄存器：

```asm
movw r0, #0x0000 ; movt r0, #0x0400   ; r0 = 0x04000000
movw r1, #0x0011 ; str  r1, [r0]
movw r1, #0x0022 ; str  r1, [r0, #4]
movw r1, #0xbeef ; movt r1, #0xdead
str  r1, [r0]     ; b .
```

结果一样：`version word 0xff5aa5f0 untouched`。**换成自己写的桩都不跑，所以问题不在固件。**

已排除的（每条都有真机读数或源码对照，不是推测）：

| 假设 | 排除依据 |
|---|---|
| 固件与 Android 不同 | `sha256` 逐字节相同（`de22d2fc…`） |
| 固件段载入有缺口 | 10 段全部映射成功（含三节 `.bss`），叶描述符低两位 `11` |
| 页表编码错 | 表指针 `3` / 叶页 `3` / block `1`，与 kbase 一致 |
| `ASN_HASH` 未配 | G610（arch 10）根本没有这组寄存器，回读全 0 |
| 硬件 issue 寄存器非零 | 上电默认就是 `shader 0 tiler 0 l2mmu 0 csf 0` |
| MFG1 的 AXI 总线保护 | 四条全部释放，释放前后结果相同 |
| `PWR_ACTIVE` 未升起 | panthor 有这个位但全树零使用，kbase 无定义 |
| MFG0 域没开 | mt6895 域表里没有 MFG0（只有 mfg1..mfg12） |
| `0x40000000` 未映射 | 那是 GPU 内部固定译码窗口，本来就不该映射 |
| 页表落在 8.5 GiB 超范围 | 搬到 1.25 GiB 后结果不变 |
| AS 配置写不进 | 三份配置回读逐字正确 |
| 电源没 settle | `POWER_CHANGED_ALL` 已在，`found 0x600` |
| `mfg_sel_1` 时钟 | `cfg5 0x1010182` = `mainpll_d5_d2`，与 Android 一致 |
| VSTACK 没开 | 已打开（`status 0x6e enabled 1`） |
| master 侧 AXI 门没开 | 六项寄存器读时就已经是目标值 |
| 冷路径 vs 热路径 | 两条路径结果完全一样 |
| AS0 使能在 L2 上电之前/之后 | 顺序换过，`0x10000` 照旧 |
| 页表内容 | `transtab=0`、`transcfg=0x42000001`（UNMAPPED）也报同样的错 |
| 固件 `.bss` 未映射 | 三节 `flags & PROTECTED` 改成普通页映射后（10 段 / 9 张表）结果不变 |
| `MFG_I2M_PROTECTOR` 未编程 | 补上 vendor 四条 + arm 位，回读 `0x20300317 0x1800000c 0x1010802 0x227f3`，结果不变 |
| `g3d_mpu` 未初始化 | 读通，64 字里五个非零且不随状态变化，从未被软件编程 |
| 时钟/计数器死了 | `cycle` 与 `timestamp` 在长轮询期间都在涨（约 340M tick/s） |

## 一个被用错了十几轮的前提：那一位根本不是 bus error

很长一段时间里，所有分析都建立在两句话上：*AS0 的 `AS_COMMAND=UPDATE` 会报 `MMU_BUS_ERROR(0)`*，而且*这个错误是 AS0 特有的，因为 AS2 到 AS7 用一模一样的写法从不报错*。

第一句来自 `mali_kbase_gpu_regmap.h:248`：`#define MMU_BUS_ERROR(n) (1UL << ((n) + MMU_PAGE_FAULT_FLAGS))`，`MMU_PAGE_FAULT_FLAGS = 16`。按这个定义，bit16 就是 `MMU_BUS_ERROR(0)`，看起来完全对得上。

**两句话都是错的。**

先说第二句：它从来没有被测量过。`as_park_unused()` 的循环写完就进下一轮，既不清中断锁存也不读回，只有 AS0 的锁存被真正读过。补上测量之后（每个空间 `clear → write → read`），七个空间各占一位、一一对应：

```
mali: AS2 parked, mmu irq 0x40000      bit18
mali: AS3 parked, mmu irq 0x80000      bit19
mali: AS4 parked, mmu irq 0x100000     bit20
mali: AS5 parked, mmu irq 0x200000     bit21
mali: AS6 parked, mmu irq 0x400000     bit22
mali: AS7 parked, mmu irq 0x800000     bit23
mali: AS0 step update    mmu irq 0x10000    bit16
```

第一句错得更彻底。同一批位在 arch 10 上有另一套含义，panthor 写得很直白：

```c
/* drivers/gpu/drm/panthor/panthor_mmu.c:655 */
static u32 panthor_mmu_fault_mask(struct panthor_device *ptdev, u32 value)
{
	/* Bits 16 to 31 mean REQ_COMPLETE. */
	return value & GENMASK(15, 0);
}
```

**bit16..31 是 `REQ_COMPLETE`——每个地址空间的命令完成回执，不是错误。** panthor 全树 `grep BUS_ERROR` 是 0 命中；kbase 那份定义则整体包在 `#if !MALI_USE_CSF` 里（`mali_kbase_mmu_hw_direct.c:229`、`:261`），CSF 构建下从来不用它，也从来不清它——所以它只增不减、看着像"永不回落"，只是因为没人清。

于是七次 UPDATE 全部**成功**了，七位是七张回执。连 `transtab=0`、`transcfg=0x42000001`（UNMAPPED，物理上根本不走表）也报一位，正是回执该有的样子。`AS_FAULTSTATUS` 恒 0 也不是"bus error 不留痕"，而是**真的没有 fault**。

这条错误归因把工作带偏了很久：它让「GPU 的 AXI 读不到 DRAM」变成一个看似已被证实的结论，于是所有精力都花在总线上。真实情况简单得多——**固件一条指令都没跑**。哨兵 `0xff5aa5f0` 原样读回就是最直接的证据：什么都没写过。

## 现在的判断：`MCU_CONTROL=AUTO` 之后，核一次都没取指

真正的判据只有一个，panthor 的实现写得最清楚（`panthor_fw.c:1104-1125`）：

```c
if (!ptdev->fw->booted && (status & JOB_INT_GLOBAL_IF))
	ptdev->fw->booted = true;
```

**`JOB_INT_STATUS` 的 bit31。** 不是 `MCU_STATUS`。Android 冷启动的 2460 条寄存器轨迹里，`MCU_CONTROL=2` 之后 27 条记录内 bit31 就升起来了；这台机器上自旋一百万次也见不到。

失败时的全套读数（每轮都一样）：

```
mali: MCU status 0 before the start request
mali: spin 0: status 1 job 0 mmu 0 fault 0 at 0 top 0x1b
mali: the start loop ended after 1000000 spins (halt seen 0, fatal seen 0)
mali: MCU status 1 (enabled and running), job irq 0, gpu irq 0
mali: clock check: cycle 0x99f31ca0 -> 0x99f850de, timestamp 0x207a50df -> 0x207a8a98
mali: version word 0xff5aa5f0 (untouched, so no instruction ran)
mali: bus idle after the failed start: ... debug_top 0x1b (still busy after 100000 spins)
mali: MCU control written 0, status now 1, control reads 0
```

三条值得注意的：

- **时钟是活的。** `cycle` 和 `timestamp` 两个计数器在长轮询期间都在涨（约 340M tick/s），所以"没时钟"解释不了一切。
- **`MCU_STATUS` 对控制寄存器完全不响应。** 写 `MCU_CONTROL=0`（DISABLE）之后状态仍读 1，控制字回读 0。这不是"核起来后停等"，是更早的一层。
- **`debug_top` 从 0x4（idle）变成 0x1b 并永不回落。** MT6895 的 v2 语义是 `bit0 = 1 → bus busy`（旧平台 v1 用 bit2 且相反，抄错平台会得出反向结论）。

## 一条刚补上的、vendor 从不省略的步骤：`MFG_I2M_PROTECTOR`

厂商九步上电的第九步是 `__gpufreq_gpm_control()`，而它是**无条件**执行的：

```c
/* gpufreq_mt6895.c:5195 */
/* default enable GPM 1.0, before power control */
g_gpm_enable = true;
...
/* gpufreq_mt6895.c:3347-3367 */
writel(0x20300316, g_mfg_top_base + 0xF60);   /* MFG_I2M_PROTECTOR_CFG_00 */
writel(0x1800000C, g_mfg_top_base + 0xF64);
writel(0x01010802, g_mfg_top_base + 0xF68);
writel(0x000227F3, g_mfg_top_base + 0xFA8);
udelay(1);
writel(0x20300317, g_mfg_top_base + 0xF60);   /* bit0 置上 = arm */
```

这是 vendor 九步里本驱动唯一完全没有落地的一步：一个 `initiator-to-memory` 保护器，名字取自动机 di/dt 整形，但从未编程的门就是一个答案未定义的门。同一段里还有一处顺序错：vendor 是 `acp`(:806) → `hwdcm`(:810) → `gpm`(:815)，本驱动原来是 `dcm` → `acp`，且从来没有 `gpm`——那个顺序是累积出来的，不是论证出来的。

补上之后，四条全部可写可读：

```
mali: i2m protector before the firmware: 0x20300317 0x1800000c 0x1010802 0x227f3
```

**这证明 `0x13FBFF60` 那一页在裸机上是完全可写、且 arm 位确实置上的**——但 MCU 依然一条指令都没跑。所以这个保护器不是卡点，它可以被划掉了。

## 顺手确认的两件小事

- **固件里三节 `flags & PROTECTED` 的 `.bss`（VA `0x3000000`–`0x3040000`，256 KB）此前被直接跳过、在 AS0 里完全没有映射。** kbase 的做法不是跳过而是走 protected memory allocator 分配并建映射（`mali_kbase_csf_firmware.c:521-537`），所以在裸机上改成用普通页映射。验证到了：`10 sections, 9 page tables`（原为 7 / 8），三节各自打印 `is protected-mode, mapped with ordinary memory`。**这也不是卡点。**
- **`g3d_mpu@13bff000` 可读**，64 个字里只有五个非零：`0x1c:0x11f00`、`0x48:0x1000`、`0x4c:0xff020f00`、`0x60:0x21800000`、`0xc0:0x30`，且不随 GPU 状态变化——没有被任何软件编程过。**`g3d_brisket@13bfee00` 一读就挂死总线**（整轮日志停在那里），这是第三个"未译码窗口读取永不返回"的实例，前两个是 GPUEB `0x13c40000` 和 `0x13F91034`。

## 试过并划掉的：`GLB_REQ.HALT`

共享接口页里的 `GLB_REQ` 有一位 `HALT`（`mali_gpu_csf_registers.h:1105-1106`，`GLB_REQ_HALT_MASK = 1<<0`）。2025 版 kbase 在启动 MCU 之前会先清它，注释写得很硬：

> Clear the HALT bit before triggering the boot of MCU firmware, regardless of FW I/O status.

而 r32p1（这台机器对应的版本）没有这一步——`GLB_REQ_HALT_MASK` 全树只在停机方向出现一次（`mali_kbase_csf_firmware.c:2084`），`kbase_csf_firmware_enable_mcu()` 只有一行写 `MCU_CONTROL=AUTO`（`mali_kbase_csf_firmware.h:479`）。

于是在裸机里、写 `MCU_CONTROL=AUTO` 之前，直接打开共享接口页清这一位：

```
mali: glb req 0 -> 0 (halt was already clear)
```

**它本来就是 0。** 固件映像里 `GLB_REQ` 这个字初值就是 0，从来没人置过它——这条假设当场被否掉，其余读数与上一轮逐字相同（`MCU status 0` → `spin 0: status 1 job 0 mmu 0 fault 0 at 0 top 0x1b` → `version word 0xff5aa5f0 (untouched, so no instruction ran)`）。

## 现在的唯一假设：GPU 的 AXI 事务在 SoC 侧被挡住

到这一步，MCU 启动**之前**的寄存器状态已经和 Android 冷启动轨迹逐条对齐了：

| 项 | Android 冷启动 | 本机 |
|---|---|---|
| `GPU_IRQ_MASK` (0x028) | `0x00080503` | `0x00080503` |
| `JOB_IRQ_MASK` (0x1008) | `0xffffffff`（**未解开**，但 `0x100c` 仍能读到 bit31） | `0xffffffff` |
| `MMU_IRQ_MASK` (0x2008) | `0x0000ffff` | `0x0000ffff` |
| `L2_READY` (0x160) | 1 | 1 |
| `SHADER_READY` (0x140) | 0 | 0 |
| `GPU_ID` (0x000) | `0xa8670004` | `0xa8670004` |
| IPA 序列 | `0x40010=20181004` → `0x40014..2c=0` → `0x40000=1` → `=3` → `0x40008=0` | 逐条相同 |
| AS0 编程 | `TRANSCFG=0x42000006`, `TRANSTAB=0x44b49000`, UPDATE 前后 `AS_STATUS=0` | 相同（`0x42000006` / `0x50000000`） |
| `MD_MFGSYS_PROTECT_EN_STA_0`(0x10001CAC) bit0..3 | 未采 | **`0xffffffef` → 四位全 1（保护仍在？）** |
| 写 `MCU_CONTROL` 前的其它写 | 无（不写 `0x030`/`0x050`/`0x048`/`0x304`） | 冷路径也不写 |
| 写 `MCU_CONTROL=2` 之后 | **12～27 条记录内 `0x100c` 读到 `0x80000000`** | 百万次自旋 0 |

（`Android` 那 2879 条 reset 轨迹里，`0x700=2` 出现在记录 648，`0x100c=0x80000000` 出现在 660；2460 条冷启动轨迹里分别是 136 和 163。）

所以差异不在 GPU 内部，而在**GPU 发出的 AXI 读请求有没有被 SoC 侧放行**。剩下的候选都在 SoC 侧，按"拒绝时不会产生 AXI error、只会挂住"这个特征排序：

1. **EMI MPU**（`emimpu@10226000`）。`emi_mpu_v2` 在 Android 上是活的（`dmesg` 里三条加载记录），但没有任何 debugfs/proc 出口，`/tmp/xagaoss` 与 `/tmp/mtkpd` 都不含它的源码。GPU 固件页现在放在 `0x50000000`——这是 loader 保留区之外的一个空洞，**未必落在任何 EMI MPU region 里**。
2. **`me_GPUmputab_PMA` 保护区**（`0x78800000` 页表块 4 MiB + `0x78c00000` 保护区 16 MiB，`GPR[6]` 存 PFN）。这三个地址（`0x13bff000`/`0x13bfee00`/`0x78c00000`）在 GPUEB 固件、LK、所有 `.ko` 里都是 0 命中，谁都没编程过——但"没编程"也可能意味着"用默认"，而默认未必是放行。
3. `g3d_mpu@13bff000` 的 `0x4c=0xff020f00` / `0x60=0x21800000` 这两个字看起来像地址窗口/权限位，但布局公开渠道 0 命中。

两条可执行的验证路线，都不改 GPU 侧：

- **A（只读，最快）**：裸机读 EMI MPU region 表。基址 `0x10226000`（Android `/proc/iomem` 的 `emimpu@10226000`），看 `0x50000000` 落在哪个 region、权限向量里 GPU 那一位是什么。风险：和 `0x13bfee00` 一样，未译码窗口可能挂死总线，所以要放在失败路径尾部只读一次。
- **B（改配置）**：把 MCU 页表与固件页整体从 `0x50000000` 挪进 `me_GPUmputab_PMA` 那 20 MiB（`0x78800000` 起）。如果 GMPU/EMI MPU 只放行这一块，那么搬过去就能起来。

先做 A：一次读就能定方向，而且不改任何布局。


## 本轮三个新读数（都来自真机，且都在同一份日志里）

**一、`bus protect` 的四个状态位，第一次真正读到了。** 之前的 `bus_protect_release()` 在 bring-up 最顶端，ring buffer 只留尾部，那几行每次都被冲掉；把读取挪到 `MCU_CONTROL` 写入之前再读一次，拿到了：

```
mali: bus protect sta before the start request: md0 en 0 sta 0xffffffef,
      emisys0 en 0 sta 0xff000020, emisys1 en 0 sta 0xff002020
```

把掩码对上去看：

| 组 | en | sta | 掩码 | 掩码内的 sta 位 |
|---|---|---|---|---|
| md0 (`0x0CA0`/`0x0CAC`) | `0` | `0xffffffef` | `0xf` (bit0..3) | **全是 1** |
| emisys0 (`0x0C60`/`0x0C6C`) | `0` | `0xff000020` | `0xc0000` (bit18,19) | 0 |
| emisys1 (`0x0C70`/`0x0C7C`) | `0` | `0xff002020` | `0xc0000` (bit18,19) | 0 |

按 MTK 的语义，`sta` 位为 1 表示该端口**正处于保护中**。所以 `emisys0`/`emisys1` 是真的撤掉了（bit18/19 读 0），而 **`md0` 的四个位在 `CLR` 写完之后几十毫秒仍然读回全 1**。

这条不能简单归给 `BUS_PROT_IGN`。mt6895 的四个元组确实全是 `ignore_clr_ack = true`（`scpsys.h` 的 `BUS_PROT_IGN`），`clear_bus_protection()` 写完 `CLR` 就直接 `return 0`，从不等 ack —— 但"没等"和"没生效"是两件事，而现在手里这个读数是唯一能区分它们的东西，且它指向后者。

**这个读数是误读，已经划掉。** `clkchk-mt6895.c:178` 把这个偏移的名字写得很清楚：

```c
REGNAME(infracfg, 0x0CAC, MD_MFGSYS_PROTECT_RDY_STA_0),
```

它是 **RDY_STA**（ready status），不是 `EN_STA`。而且 `gpufreq_mt6895.c:1350-1351` 是把它和 `EN_STA_0` 分开列的（`0x0CA0` 是 EN，`0x0CAC` 是 RDY）。所以：

- 原厂 Android：`ca0 = 0`（保护没开）、`cac = 0xffffffe0`（低 4 位 = 0）
- 本机：`ca0 = 0`（保护也没开）、`cac = 0xffffffef`（低 4 位 = 1）

两侧的 `EN` 都是 0 —— **保护在两边都没有开启**。`cac` 低 4 位的差异只是"mfg1 那颗域有没有上电、通路 ready 没 ready"的反映：本机把它开起来了，所以 ready 位置位。**这是结果，不是原因。**

顺带把 `bus_protect_release()` 挪到了 `power_on()` 之后（vendor 的 `scpsys_power_on()` 也是最后一步才 `bus_protect_disable()`），刷入后结果完全一致 —— 这条线彻底关掉。

**二、`mfg5..mfg12` 确实没有上电，而且现在会明说。** `domain_on()` 的判定改成三值（`(sta & GENMASK(31,30)) == GENMASK(31,30)` 且 `SRAM_PDN`/`SRAM_ACK` 都清零）之后：

```
mfg1..mfg4  on: 0xc000000d          （bit31:30 = 11 = ack ✅）
mfg5        did NOT come up: 0xd    （sta 0）❌
mfg6        did NOT come up: 0x4000000d （sta 1）❌
mfg7..mfg12 did NOT come up: 0xd    ❌
mali: 7 of twelve domains answered
mali: pwr status 0x1fc / 0x1fc (F34/F38), gpufreq 0x4 (F3C); want 0x3ffc
```

**三、Android 在 genpd 全 off 时照样能启动 MCU —— 所以这 12 个域不是 GPU 的真实供电开关。**
同一份原厂机器上连采 12 次 `pm_genpd_summary`，覆盖 `echo 1 > mali0/reset` 全程，`mfg1..mfg12` 全部停在 `off-0`，一个都没变；而同一段 reset 的寄存器轨迹里 `MCU_CONTROL=2` 之后 12 条记录内就升起了 `JOB_INT_STATUS bit31`。

→ 结论：**在 EB 模式（`gpueb-support = <1>`）下，这 12 个 genpd 只是给软件看的 view，真实供电由 GPUEB 固件接管。** 我们驱动 `power_on()` 手工去写这 12 个域的控制字，既不是 Android 做的事，也不是必需的 —— 但它也**不是**卡点（mfg1..mfg4 的 ack 是拿到的，GPU 寄存器块整块可读、`gpu_id 0xa8670004` 十七个识别字全对、`cycle counter` 一直在跑）。

## 本轮第三个坑：`mali_cold=0` 也不回 Android

补上 `bus_protect_release()` 之后 MCU 仍不启动（`spin 0..500000` 全是 `status 1 job 0`，`version word 0xff5aa5f0`），于是想换个角度：既然本机 `GPU_STATUS` 恒 `0x1`（`GPU_STATUS_ACTIVE`）而 Android 四条轨迹里全是 `0`，那可能是冷路径**没写 `GPU_COMMAND=0x101`（SOFT_RESET）**造成的。`mali_cold=0` 走的正是 reset 路径，会执行 `gpu_soft_reset()` + `gpu_hw_issues()` + `PWR_KEY` + `COHERENCY=0x1f`。

结果：**刷入后设备停在 fastboot（`idProduct=d00d`），不回 Android。** 也就是说 `mali_cold=0` 这条路本身是死的 —— 它写的那一整套（`0x030`/`0x050`/`0x304`/`0xf00-f0c`）正是 2460 条冷启动轨迹里**一条都不出现**的东西。这反过来强化了"冷路径不写这些是对的"这个判断，但也说明 `GPU_STATUS=0x1` 这个差异**不能靠切成 reset 路径来消除**。

（顺带确认：`mali_cold` 这个 boot-arg 在 `mtkloader.bin` 里能查到 3 处命中，`-DXNU_EXTRA_ARGS` 的透传是有效的 —— 不是参数没送到。）

## 本轮踩掉的两个坑（都花了刷机周期）

1. **`mali_low=0` 会让设备死在 preloader 循环里。** 把 GPU 的所有内存从 `0x50000000` 的低窗口改成 `mem_alloc_high()`（内核普通 DRAM），构建成功、boot-arg 用 `strings` 核验确实进了 commandLine（`rd=md0 -v cpus=1 mali_low=0 loader_return_after=150`），刷入后两次都是同一个结果：`idProduct=2000`（MT65xx Preloader）每 2~3 秒枚举又断开，adb/fastboot 都不出现。**原因未明，先记下来：这条路上有东西在 XNU 还没跑到 GPU 之前就挂了。**

2. **把 `mali_vstack_rail()` / `clock_26m()` 提到 `power_on()` 之前，设备根本不回 Android。** `clock_26m()` 写的是 `mfgcfg`（`0x13FBF000`），物理上在 mfg1 域内；mfg1 没上电就写它 → 总线故障、无异常向量、核心停在原地 → 看门狗复位循环。`scpsys_power_on()` 里"先 clk 后 PWR_ON"的那一步，对 MFG 是空操作（十二个域的 `basic_clk_name` 全为空），不能拿来当顺序依据。

## Codex round-1：冷启动写操作对账，先纠正证据错位

完整分析与逐条差分见 [GPU round-1](docs/GPU-ROUND-1.md)。缺失的 2460 条冷轨迹从手机已有
`/data/local/tmp/hist_before.txt` 恢复，rec136 的 AUTO 与 rec163 的 GLOBAL_IF 均对上。前文
“启动前已经逐条对齐、只可能是 SoC 侧”的结论需要收回：rec0..135 有 67 次写，所给 logbook
对应源码路径重建出 94 次写，其中 61 次同值、6 次值不同、27 次附加写。

四个真实漏对齐的字是 AS2/AS3 MEMATTR：`0x2488/0x24c8=0x888d8f88`、
`0x248c/0x24cc=0x00084c8d`，本机全写 0。另两个差异是 AS0 根表 PA 的高低字，属于各自
实际内存分配，不能直接抄 Android 地址。轨迹跳过 AS1；rec9 是 AS2，不是 AS1。AS4..AS7
MEMATTR 原本就是 0。四字出现于冷路径，但 parked AS 是 UNMAPPED，因此因果必要性仍待独立对照。

所给 logbook 的原始 boot-args 明确含 `mali_cold=0`，其 reset、PWR_KEY、ASN、cache flush
打印也互相印证。不能拿这份日志作为纯冷路径失败证据。冷轨迹从未读取 GPU_STATUS，三份
reset 轨迹的 0 都在启动前；本机 reset 后也读 0。启动失败后的 ACTIVE=1 不能直接当作启动前置障碍。

`0x3090/0x3098` 的偏移与 GPU cycle/timestamp 相同，两次 dump 的增量分别对应约 300 MHz、
13 MHz；`0x3020=0x600` 又与电源变化 IRQ 位吻合。现阶段更像 MCU 侧的硬件寄存器视图，
还需与 AP 侧计数器包围读取对照，不能据其跳动推断 MCU 已运行。后续先固定显式 cold=1 的
真机基线，再单独验证 free-run 与 AS2/AS3 属性；不重试已知不能回 Android 的 cold=0/low=0。

## Codex round-2：五次真机对照均回 Android，MCU 仍未启动

完整日志、镜像 MD5 与差分见 [GPU round-2](docs/GPU-ROUND-2.md)。五次分别是 mali=3 基线、
完整 cold=1、仅 free-run、仅 AS2/AS3 MEMATTR、两项组合，全部确认回到 Android。
完整启动四轮均无 GLOBAL_IF、哨兵未改、debug_top 保持 0x1b。free-run 目标
`GLOBAL_CON=0x030e7701` 已回读；属性实验的实录恰好只改四字，两项单开/组合均不足以修复。

新冷路径实录 82 次启动前 GPU 写，与 round-1 的 94 次模型逐项相比恰好少 12 次 reset 分支操作。
当前比 Android 多 13 次诊断 MMU clear、2 次 power IRQ clear，AS0 仍在 IRQ/IPA 后，不能称作
整条 prologue 相同。下一步应分别验证 AS0 放置顺序和两组附加 clear。

GPU_STATUS 已直接采到 AUTO 前 0、失败后 1，因此本轮没有“启动前 ACTIVE=1”这一障碍。
MCU 尚未启动时 0x3090/0x3098 就与 AP cycle/timestamp 同步，不能将其跳动当固件运行证据。
AP raw 已清 0 而 0x3020 保持 0x600，支持独立目的端锁存解释。

五轮全部带 AUTO 前 trace 打印，部分轮次增加 0.1～0.37 秒启动间隔。当前提交已将 trace 移到
启动尝试后打印，trace=0 还关闭新增包围采样；这个低干扰版本仅完成本地构建，**用户结束本轮，
尚未刷入**。不能把它写成已验证通过，也不能把带诊断开销的结论扩大为所有启动时序均已排除。

## GPU round-4：AS0-first 已实测，仍无 GLOBAL_IF

trial246低干扰trace=0已于round-3刷入并返回Android，仍未启动MCU。随后本轮加入默认0的
`mali_as0first`，只移动完整AS0块；trial400开启该开关及trace=1，返回Android且boot_completed=1。
实录82 stores，相对236精确只有13条AS0块位置变化，offset/value多重集不变。GPU_STATUS为
AUTO前0、后1；四个spin节点均top=0x1b，哨兵0xff5aa5f0未改，仍无GLOBAL_IF。
用户额度限制取消本轮as0first=0重刷。206仅作历史参考，内核及free-run/MEMATTR配置不同；
不称同内核单变量对照。详见 [round-4报告及完整文本证据](docs/GPU-ROUND-4.md)。本轮结束，等待指令。

## 卡顿：软件渲染压在 4 个 999 MHz 核上

```
hakios: no accelerated renderer; the software one will draw
CoreAnimation: Software renderer! Simulating crash!
CoreAnimation: Failed to initialize Metal or OpenGLES contexts!
[ 83.7] 46 frames in 5016 ms (9 a second), 1485 us each in the driver, after 0 us waiting for the GPU
[130.7] 20 frames in 5083 ms (3 a second)
```

驱动本身只花 **1.5 ms/帧**、`0 us waiting for the GPU`，所以瓶颈不在 framebuffer 路径，在 CPU 光栅化。而 CPU 报的是 **999 MHz**、还被 `cpus=4` 限成 4 个核。

两条低成本的改善：`cpus=4` → `cpus=8`；`XNU_BIG_CLOCK` 打开（`ARMPLL_CON1` 现在是 LK 留下的 1176 MHz 档，但内核报 999 MHz，这个不一致本身要查）。中长期是 Mesa 软件 GL（`tools/mk-mesa.sh`）——现在 `inject.c` 的 `opengl_es()` 因 `access(HAKIOS_GL, R_OK) != 0` 直接返回，连软件 GL 都没有。

---
