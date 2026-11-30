# xaga 显示 scanout：双缓冲的地址与时序方案

Sol 于 2026-11-30 给出的方案。**这一版没有源码改动**，是地址与时序的核实结论。

## 一、LK 槽位与当前 scanout

```
Linux iomem 保留区        [0xfe14e000, 0xfffff000)
LK mblock framebuffer    [0xfe14f000, 0xfffff000)
LK 槽大小                 align_up(1080,32)*align_up(2460,32)*4 = 0xa3a000
slot 0                   [0xfe14f000, 0xfeb89000)
slot 1                   [0xfeb89000, 0xff5c3000)
slot 2                   [0xff5c3000, 0xffffd000)
XNU 当前 A 有效像素范围  [0xfe14e000, 0xfeb83c00)  pitch 4352 × 2460
```

LK 原始基址和保留长度见 xaga-live.dts 的 `atag,videolfb-fb_base_l`、`atag,videolfb-vramSize` 和 `mblock-12-framebuffer`。本地 `dump/lk_a.img` 的 SHA-256 以 `4f41b28b631d` 开头。文件偏移 `0x4d3b8` 处计算槽大小，宽高对齐分别见 `0x4e974`、`0x4eafc`。偏移 `0x4d5bc` 把 base 加一个槽交给附加图层配置。偏移 `0x4d4e4` 和 `0x4d7fc` 表明 LK 的启动画面更新也使用了 base 加两个槽的位置。

XNU 启动搬移使原始 `0xfeb89000` 的 OVL0/1 组变成 `0xfeb88000`。两路 L1 已启用，pitch `0x10e0` 描述各自当前的取数布局。验证级联时读 `MMSYS_OVL_CON`（`0x14000f08` 和 `0x14400f08`）bit 5、OVL0/1 `DATAPATH_CON + 0x024` bit 2、`RDMA_CTRL(1) + 0x0e0` bit 0。bit 5 和 bit 2 一起支持 OVL4→OVL0、OVL6→OVL1 的混合链。保留这组图层和 pitch。

早期估算的 `0xff5ac000` 侵入 LK slot 1 的分配范围。slot 2 完成交接后，16 KiB 对齐的 B 候选为 **`[0xff5c4000, 0xffffc000)`**，长度 `0xa38000`，右半起点 `0xff5c4870`。基址以 LK 原始 mblock 计算；验证两路设备地址和整个区间后才使用。交接证据包括 LK 路径已退出、当前及会重新启用的显示 DMA 均无重叠、XNU 独占该区间。全零只说明读出的内容。每块 A/B 要记录 CPU VA、DMA 地址、长度和所有者。

## 二、IOMMU 前置检查（必须先做）

```
只读 LARB0/20 port9 NONSEC_CON:
  0x140213a4
  0x144213a4
  bit0 = MMU_EN

header port4 用于压缩
```

**任一路翻译开启，就要检查 display IOMMU 的两 port/domain 及整个 B 范围。
不能沿用 Mali VM。**

**XNU 内存从 4 GiB 起，MSB 不能截断。**

## 三、地址绑定（只绑已核实的）

```
OVL4 L0   0x14004f40
OVL6 L0   0x14404f40

写同一个 B DMA + {0, 0x870}
```

**各 +0xf4c absolute（`0x14004f4c` / `0x14404f4c`）低 4 位为 DMA 高位，**
**masked RMW 保留其他字段。**

### ⚠️ `ovlPointAt` 不能每帧用

**它是**启动一次的 relocation**，会平移所有匹配层（包括 OVL0/1）、截断 64 位/裁剪越界，且无同步。**

### ⚠️ 原厂 OVL 配置

```
mt6895_ovl_data support_shadow = false
                need_bypass_shadow = false

EN +0x00c bit20 = READ_WRK_REG
        bit22 = BYPASS_SHADOW
        ↑ 这两个不能当"提交"用
```

## 四、时序（先证明，再动手）

### 寄存器

```
OVL +0x008  bit0  register commit
            bit1  frame done
            bit2  underflow

OVL +0x240  & 0x3ff == 2   WAIT_SOF
            8              REG_UPDATE
            0x20           active

DSI0 0x14017000
  +0x014[1:0]   确认 video mode
  +0x164[12]    VFP_PERIOD，只读抓 0→1 并同时采两 OVL WAIT_SOF
  +0x00c        bit4 FRAME_DONE
                bit12 UNDERRUN
```

### IRQ

**live DT SPI specifier `0x143`。**
**vendor W0C ACK，且应只处理自己拥有的位。**

## 五、分阶段验证

1. **只读一轮。** 记录两路 port 9 NONSEC_CON（`0x140213a4`、`0x144213a4`），OVL4/6 L0 地址低位和 MSB、两路 pitch、OVL0/1 的 L1 地址及上节级联寄存器。预期现有 L0 对为 `0xfe14e000/0xfe14e870`，pitch 都是 `0x1100`，两 MSB 低四位为零。两路 MMU_EN 都为零时继续查直接 DMA 可达范围。任一路置位就先核实该端口的 display IOMMU 映射。
2. **只读测窗。** 一次采集至少 32 个 DSI0 VFP 上升沿，记录真实周期、VFP 宽度，以及该沿附近两路 `FLOW_CTRL_DBG` 进入和退出 `WAIT_SOF` 的时间。读状态位基线，保持 IRQ 归属和 ACK 不变。没有测到稳定的共同窗口时，先走 GCE 帧事件取证。
3. **验证 slot 2 的交接。** 对照 LK mblock、当前启用图层的完整区间、工作中的 RDMA 和 WDMA/UFBC 目标区间。只在时钟可访问且路径有效的块做读探测。确认画面恢复、息屏唤醒或 bootloader 返回路径不会抢占 B，或者先实现归还。归属不明时保留 B 的原数据，下一选择是 XNU 自己分配并明确映射给两路 OVL。
4. **静态 A→B→A。** 用同一个显示锁冻结两个生产者，保留 A 当前画面和四个地址寄存器的原值。B 写入左右可辨且带同一帧号的图案，完成 DMA 可见性同步。仅在已测的共同窗口连写两路地址，期间不睡眠、不打日志。B 的左/右低地址为 `0xff5c4000/0xff5c4870`（已确认 identity DMA 时）。高位保持经验证的零值。验收两半在同一个新帧出现同一帧号、无新 FIFO underrun 或 IOMMU fault，并能通过同一窗口回到 A。错过窗口时保留 A。提交后状态不明时保留两块，停止提交，通过后续已验证窗口还原 A。
5. **再接桌面。** 静态验收后才让 presenter 和 `kHakiosShow` 写后台缓冲。用下一节的同一 CMDQ 提交更新两路，由帧同步确认后再回收旧 front。记录提交、确认、超时和 underflow，先跑同帧号动画，再跑桌面滑动。

## 六、长期方案：GCE-D

```
GCE-D @ 0x1e980000

DSI0 EOF    313 (0x139)，live DT disp_dsi0_eof
SOF         278 (0x116)，确认后继扫描
mutex0 EOF  342，非 stock 主 DSI commit 的默认事件

同一 CMDQ packet 更新两个地址
0x1440 不在 gce-subsys 表 → 右侧用 vendor cmdq_pkt_write 的 absolute fallback
```

**要验证：GCE thread/事件归属、命令 DMA、直播时序。**
**独占事件才能 clear/wait；现存 owner 用同步协议。**

## 七、状态机

**保持 front/pending。**
**ACK + 新 SOF / 两侧确认后才重用老 front。**
**超时未知时留住两块并停止提交。**

**两条 producer 共用现有 framebuffer `fLock` / 提交入口。**

## 八、单缓冲期间的缓解

`fb_queue=1` 调节积压和延时。 `fb_beat=0` 改变写入相位，两者都无法保证撕裂变轻。原厂 144 Hz 模式的 60 行 VFP 约 164 µs，总 80 行垂直消隐约 219 µs，XNU 的实际扫描周期要实测。

单缓冲可以先在普通 RAM 合成完整帧，然后从实测帧边界开始，以单个顺序 blit 从顶往下写 A。只要各行写完早于对应的 OVL DMA 取行，复制可以延续到 active period。先测最坏启动延迟与逐段复制时间、两路 OVL 取行相位和低速核抖动。当前按条带分工的桌面合成和 1249 µs 的平均驱动耗时无法证明这个条件。正式方案使用双缓冲。
