# 快充：从「只有 2.7 W」到读通 VBUS，以及还差什么

这份文档记录 xaga 充电链路的实测状态、寄存器编码、以及通往 MIPPS 满血 67 W 还缺的三层驱动。
数字全部来自真机，推断的地方写明是推断。

**结论先说：iOS 侧现在能做到 5 V / 500 mA（约 2.5 W），瓶颈是 MT6375 的 AICR 停在出厂
默认的 500 mA。安卓同条件能做到 27.5 W，差 11 倍。差距不在采样，在三个都没有的驱动：
TCPC 的 PD 协商、SC8561 电荷泵、MIPPS 验签。**

> 目标定为 **MIPPS 满血 67 W**，不是「够用就行」。这是操作者定的：设备本身是小米的，
> 我们在做开源移植而不是盈利产品，没理由停在 27 W。

---

## 一、硬件与当前实测

| 部件 | 地址 | 当前值 |
|---|---|---|
| 电量计 NFG1000B | I²C-7 `0x55` | SOC、电压、电流、温度、SOH |
| 充电器 MT6375 PMU | I²C-5 `0x34` | AICR `0x12`、ICHG `0x0a`、BC1.2 `0x0d` |
| TCPC MT6375 | I²C-5 `0x4e` | CC `0x1c`、POWER_CTRL `0x28`、VBUS **5125 mV** |
| 电荷泵 SC8561 | I²C-9 `0x64` 主 / I²C-7 `0x65` 从 | **无驱动** |

### 三态对照（boot-1071，`chg_ctrl=0` 只读）

| 属性 | 拔掉 | 插上 67W 原装 |
|---|---|---|
| `HakiosTcpcCcStatus` | 0x10 | **0x1c** |
| `HakiosTcpcPowerStatus` | 0x08 | **0x0c** |
| `HakiosTcpcRoleCtrl` | 0x0a | 0x0a |
| `HakiosChgStat` | 0x00 | **0x04** |
| `HakiosChgStat0` | 0x00 | **0xc1** |
| `HakiosChargerState` | 0 | **4** |
| `HakiosChargeBlock` | 1 | **0** |
| `ExternalConnected` | No | **Yes** |
| `HakiosChgAicr` | 0x12 | **0x12** |
| `HakiosChgIchg` | 0x0a | 0x0a |
| `HakiosChgBc12Stat` | 0x0d | 0x0d |
| `HakiosChgTop1` | 0xb3 | 0xb3 |
| `HakiosChgTop2` | 0x43 | 0x43 |

**六个寄存器拔插完全相同，说明它们是**上电默认值**，没有任何代码写过。**

**这也推翻了早前「CCC 在 CHG_TOP1/TOP2 里」的假设——那两个值拔插不变。**

---

## 二、VBUS 之前读不到的原因：监测是关的

### 症状

```
HakiosChgVbusMv    = 0
HakiosChgVbusValid = No
HakiosTcpcErrno    = 0        ← I²C 明明是成功的
```

### 根因

```
HakiosTcpcPowerCtrl = 0x68 = 0b0110_1000
                              ↑ bit 6 = VBUS_VOLTAGE_MONITOR_OFF
```

**TCPCI 规范要求监测关闭时 `0x70` 报零。所以 `raw = 0x0000` 是**正确行为**，
不是解析错、也不是通信失败。**

早期的 `TcpcErrno = 0` 不能证明读过 `0x70`——那条代码路径在监测关闭时会提前返回。

### 修法：一次 RMW

`boot-arg vbus_mon=1`，在 VID/PID 校验通过、控制寄存器已读之后，清 bit6 并回读：

```c
if (vbus_monitor_wanted && !vbus_monitor_done) {
    uint8_t want = sample->tcpc_power_ctrl & ~TCPC_VBUS_MONITOR_OFF;
    uint8_t got = 0;

    vbus_monitor_done = true;               /* 只试一次，无论结果 */
    werr = hakios_mt6895_i2c_mt6375_write8(MT6375_TCPC_ADDR, 0x1cu, want);
    if (werr == 0 && hakios_mt6895_i2c_mt6375_read8(MT6375_TCPC_ADDR, 0x1cu, &got) == 0) {
        sample->tcpc_power_ctrl = got;
        printf("hakios-power: vbus_mon: POWER_CTRL 0x%02x -> wanted 0x%02x, reads 0x%02x%s\n", ...);
    }
}
```

**按 Sol 的要求：身份校验后、只改 bit6、回读确认、保持监测到诊断结束、不每轮开关。**

### 实测结果（boot-1072）

```
[20.135156] hakios-power: vbus_mon: POWER_CTRL 0x68 -> wanted 0x28, reads 0x28

HakiosTcpcPowerCtrl = 0x28
HakiosTcpcVbusRaw   = 205 (0x00cd)
HakiosChgVbusMv     = 5125 mV
HakiosChgVbusValid  = Yes
```

**解码验证：**
```
raw   = 0x00cd
scale = (0xcd >> 10) & 3 = 0
code  = 0xcd & 0x3ff = 205
mv    = 205 × (25 << 0) = 5125 mV   ✅ 与 chg_vbus_mv 完全一致
```

**连续性（3 次，每 5 秒）：5125 / 5150 / 5125 mV，稳定。**

---

## 三、寄存器编码（全部核对过）

### AICR —— I²C-5 `0x34` 命令 `0x22`（Android regmap `0x122`）

```
mA = 100 + 25 × (code − 2)        掩码 0x7f，bit7 保留

0x12 = 18  → 500 mA    ← 当前值
0x22 = 34  → 900 mA
0x3a = 58  → 1500 mA
0x4e = 78  → 2000 mA
0x76 = 118 → 3000 mA
```

### ICHG —— 同从地址命令 `0x26`（`0x126`），低 6 位

```
mA = 300 + 50 × (code − 6)

0x0a = 10 → 500 mA    ← 当前值
0x1e = 30 → 1500 mA
```

### TCPC POWER_CTRL（`0x4e:0x1c`）

```
bit 6 = VBUS_VOLTAGE_MONITOR_OFF   （当前已清）
bit 5 = 关闭高低电压告警
bit 3 = 开启弱泄放
bit 4 = 自动放电
bit 2 = 强制放电
```

### CC_STATUS（`0x4e:0x1d`）

```
0x10 = 无连接
0x1c = CC1 空、CC2 检出 Rp 3A；bit4 终端类型、bit5 寻连标志
```

**ROLE_CTRL = `0x0a` 是两脚 Rd（受电方）。**

### BC1.2（`0x34:0x51`）

```
0x0d = SDP（Standard Downstream Port，500 mA）
0x0f = DCP（Dedicated Charging Port，1.5 A+）
```

**PMU 的 BC1.2 用 VBUS 在位 / attach 触发、D+/D− PHY 路由、`0x34:0x50` bit7 使能
与 `fl_bc12_dn` 完成事件。它不依赖 TCPC `0x4e:0x70` 的电压读数。**

**xaga DT 的 `bc12_sel = 0`，Android 走内部 PMU 检测。**

### CHG_TOP1 / TOP2

```
TOP1 = 0xb3  含 CHG_EN、BUCK_EN 等使能位
TOP2 = 0x43  低两位 3 = 14.5 V OVP 选择码
```

---

## 四、🔴 当前的核心矛盾

```
VBUS    = 5.125 V         ← 5V 档，没有 PD 协商
BC1.2   = 0x0d = SDP      ← 500 mA 档
CC      = 0x1c = Rp 3A    ← 充电器 Type-C 声明支持 3A
AICR    = 0x12 = 500 mA
电池    = 4160 mV / 602 mA = 2.5 W
```

**CC 说 Rp 3A，BC1.2 说 SDP。两个信号矛盾。**

**三种可能：**
1. **BC1.2 的 `0x0d` 是真的检测结果** → 充电器确实只按 SDP 供电，AICR 提到 3A 也没用
2. **BC1.2 检测没真正跑过** → `0x0d` 是未检测的默认值
3. **两者都对** → Type-C 层声明 3A 能力，但 BC1.2 层按 SDP，实际以 SDP 为准

**实测电流 602 mA 与 AICR 500 mA 吻合，所以 AICR 确实是当前的限制源。**

**但能不能提上去，取决于 BC1.2 是不是真的 SDP。**

---

## 五、安卓侧对照（同充电器同时刻）

### PDO 列表

```
pdo1 = 0a01912c → Fixed    5.00 V × 3.00 A = 15.0 W
pdo2 = 0002d12c → Fixed    9.00 V × 3.00 A = 27.0 W
pdo3 = 0004b12c → Fixed   15.00 V × 3.00 A = 45.0 W
pdo4 = 00064145 → Fixed   20.00 V × 3.25 A = 65.0 W
pdo5 = c8c8217c → PPS    3.30–10.00 V × 6.20 A = 62.0 W
pdo6 = c8dc217a → PPS    3.30–11.00 V × 6.10 A = 67.1 W   ← 安卓实际用
pdo7 = c9902141 → PPS    3.30– 7.20 V × 3.25 A = 23.4 W
```

**位域（USB PD 3.0）：**
```
Fixed: [31:30]=00, [29:20]=电压(50mV/step), [19:10]=电流(10mA/step)
APDO : [31:30]=11, [29:28]=00(PPS), [27:17]=Vmax(100mV), [16:8]=Vmin(100mV), [7:0]=Imax(50mA)
```

### 协商状态

```
/sys/class/typec/port0/
  power_operation_mode = usb_power_delivery
  power_role           = source [sink]
  usb_power_delivery_revision = 3.0

/sys/devices/platform/pd_adapter/Charging_Adapter/pd_adapter/
  adapter_svid   = 2717        ← Xiaomi USB-IF VID
  current_state  = SNK_Ready
  usbpd_verifed  = 1           ← MIPPS 验签通过
  request_vdm_cmd = 9,Null     ← MIPPS 走 VDM
```

### 实际工作点

```
pmic_vbus = 9150 mV
cp_vbus   = 9180 mV / cp_ibus 1748 mA
battery   = 4431 mV / 6203 mA  → 27.5 W
cp_tdie   = 50 °C
```

**链路：PD 协商 9.18 V → SC8561 电荷泵 2:1 分压 → 4.5 V / 6.2 A 进电池。**

### MIPPS 每秒重谈

```
[XMCHG_PDM] tune PDO vbus=9650, ibus=6100
[XMCHG_PDM] pdm_bypass_check apdo_max_ibus=6100 target_fcc=12400
[XMCHG_PDM] pdm_bypass_check [0, 0, 400, 600] [450, 9322, 6100]
[XMCHG_PDM] pdm_tune_pdo vbus_limit=11000 ibus_limit=6100, ibus_limit_thr=200
```

**PD 状态机循环（`TCPC-PE`）：**
```
TCPC-PE-EVT: good_crc
TCPC-PE-EVT: accept          ← MessageType 3
TCPC-PE: PD-> SNK_TRANS_SINK
TCPC-PE-EVT: ps_rdy          ← MessageType 6
TCPC-PE: PD-> SNK_READY
```

**MT6375 TCPC 的 alert mask 平时 `0x8e7f`，读消息前临时清 `0x0000`。**

### 加载的驱动（`lsmod`）

```
pda_drv_mt6895        90 KB    PD adapter
pd_cp_manager         36 KB    电荷泵管理
ln8000_charger        49 KB
sc8561                45 KB    电荷泵
sc8551                32 KB
rt_pd_manager         20 KB
mtk_pd_charging       40 KB
tcpci_late_sync       16 KB
mtk_pd_adapter        28 KB
tcpc_mt6375           45 KB    ★ MT6375 TCPC
mt6375_charger        69 KB
mtk_charger_framework 200 KB
charger_class         78 KB
tcpc_class           413 KB
pd_dbg_info         1069 KB
```

**⚠️ `tcpc_mt6375.ko` 和 `sc8561.ko` 不在文件系统里（`find / -name` 为空），
编进 boot.img 内核。已提取内核 `kernel_stock.bin`（41 MB，ARM64 Image）备用。**

---

## 六、通往 67 W 还差三层

| 层 | 缺什么 | 能到多少 |
|---|---|---|
| **AICR 提流** | 只需写 `0x22` 寄存器 | 5 V × 1.5 A = **7.5 W** |
| **TCPC PD 协商** | 完整 PD 状态机（`SNK_SEL_CAP` → `Request` → `Accept` → `PS_RDY`） | 9 V × 3 A = **27 W** |
| **SC8561 电荷泵** | I²C 驱动 + 2:1 分压初始化 + 双泵并联 + PPS | **40–56 W** |
| **MIPPS 验签** | 逆向小米 VDM（`request_vdm_cmd = 9`） | **67 W** |

### 建议顺序

**第一步：AICR 单变量试验（500 → 900 → 1500 mA）**
- 保持 ICHG = 500 mA 不变，否则区分不了瓶颈
- 每档等 30 秒，记录电流 / 温度 / `CHG_STAT`（看是否进 FAULT）
- 如果电流不涨 → 瓶颈不在 AICR（可能 VBUS 塌陷保护或 BC1.2 真的是 SDP）
- **收益 3 倍，风险最低，不依赖 PD**

**第二步：TCPC PD 协商到 pdo2（9 V / 3 A）**
- **`pdo2` 是标准 Fixed PDO，不需要 MIPPS 验签**
- 需要 MT6375 TCPC 的 PD TX/RX FIFO 和完整状态机
- 收益到 27 W

**第三步：SC8561 电荷泵**
- 双泵并联，2:1 分压
- 需要 PPS APDO 协商（每秒 micro-tune）

**第四步：MIPPS**
- `adapter_svid = 2717` 已识破，`usbpd_verifed = 1` 是验签结果
- 需要逆向 VDM 认证流程

---

## 七、为什么 VBUS 监测要单独开

**`POWER_CTRL` 的 bit6 = 1 是**芯片复位默认值**，TCPCI 规范要求此时 `0x70` 报零。**

**这意味着：**

**任何依赖 VBUS 电压的判断（包括 PD 的 `Source_Capabilities` 校验、BC1.2 的
attach 检测）在监测关闭时都拿不到真实电压。**

**但 Sol 确认 BC1.2 不依赖 `0x4e:0x70`——它用 PMU 自己的 VBUS 在位和 D+/D− PHY 路由。**

**所以打开 VBUS 监测只影响我们能看到什么，不改充电行为。**

---

## 八、`ArbReasons` 与裁决器

**`ArbReasons = 3` = 「硬顶」和「JEITA」两个 bit。**

**实测 `ArbTargetMa` 会随温度变化：**
```
插着时：37.05°C → ArbTargetMa = 1500
拔掉后：42.95°C → ArbTargetMa =  800
```

**说明裁决器在实时计算，只是执行层（AICR）从未被驱动——因为 `chg_ctrl=0`。**

**`chg_ctrl=1` 的 C1.1 版本只降档，执行器未接。**

---

## 九、文件与构建

### 改动

| 文件 | 改动 |
|---|---|
| `bsd/dev/hakios.power.c` | `vbus_mon` boot-arg、POWER_CTRL RMW、11 个诊断属性 |
| `bsd/dev/hakios.battery.cpp` | 把诊断属性发到 IOKit |
| `bsd/dev/hakios.mt6895_i2c.c` | 新增 `hakios_mt6895_i2c_mt6375_write8()` |
| `bsd/sys/hakios.power.h` | `write8` 声明 |

### boot-args

```
power_probe=1    电量计与 MT6375 采样
vbus_mon=1       清 POWER_CTRL bit6，读 VBUS
chg_ctrl=0       省略即 0（只读，除 vbus_mon 的 RMW 外不写任何寄存器）
```

### 编译

```sh
cd /home/lizi/IOS/hakios-mtk
src=logs/ufs-apfs-fstree-root-736/kernel-src
cmp -s "$src/bsd/dev/hakios.power.c"          mtk/mt6895/drivers/net/hakios.power.c &&
cmp -s "$src/bsd/dev/hakios.battery.cpp"      mtk/mt6895/drivers/net/hakios.battery.cpp &&
cmp -s "$src/bsd/dev/hakios.mt6895_i2c.c"     mtk/mt6895/drivers/i2c/hakios.mt6895_i2c.c &&
cmp -s "$src/bsd/sys/hakios.power.h"          xnu/files/bsd/sys/hakios.power.h &&
XNU_SRC="$src" bash tools/make-kernel.sh -j6
```

### 读数据（不需要 USB 线）

```
hakid 监听 INADDR_ANY:2222，手机连 Wi-Fi 后宿主可直接连：
  nc 192.168.31.180 2222

iored 是最有用的工具（iOS 16.5 已没有 sysctl）：
  EXEC /usr/sbin/ioreg -r -c AppleSmartBattery -l
```

**注意 `EXEC` 不经过 shell（直接 `execve`，按空格切词），且只在 `/redwood/bin`
和 `/bin` 里找程序——但完整路径可以跑。**

---

## 十、数据文件

`docs/charge-c1/RESULTS-20261130.md` 是本次三态实测的完整记录，
含拔插对照表、寄存器编码、Android PDO 与协商状态。
