# 电池、充电与电源：从 I²C 采样到状态栏

这份文档记录 xaga 的电池与充电链路在真机上走到了哪一步、每个数字的出处，以及
快充实测拿到的原厂包络。数字来自真机日志与真机实测，推断的地方会写明是推断。

结论先说：**电量计与充电器已能直接采样，`AppleSmartBattery` 已注册，状态栏电量、
充电闪电、电池健康页都已在 iOS 16.5 上出现。充电控制（CCC / 输入挂起 / 温控）目前
只在 sysctl 上做了权限与错误语义，还没有接管硬件——原厂快充包络是靠 Android 侧
实测出来的，是 XNU 侧将来要对齐的目标，不是现在已经做到的事。**

---

## 一、硬件身份

| 部件 | 总线 / 地址 | 说明 |
|---|---|---|
| 电量计 BMS | I²C-7 `0x55` | NFG1000B，bq28z610 兼容。DT 节点 `i2c@11d04000/bq28z610@55` |
| 主充电器 | I²C-5 `0x34` | MT6375。DT 节点 `11280000.i2c:mt6375@34:chg` |
| 电荷泵 master | I²C-9 `0x64` | SC8561 / SC8551 |
| 电荷泵 slave | I²C-7 `0x65` | 同上，从机 |
| 音频功放 | I²C-6 `0x34` / `0x35` | TFA9874（不是 AW88261，见 §七） |

两个易错点：

- **MT6375 的寄存器地址是「bank + 偏移」两层。** Android regmap 写 `0x134`，高字节
  选 bank，实际向 `0x34` 发一个命令字节。XNU 侧直接走 I²C-5 `0x34`，由 `hakios.mt6895_i2c.c`
  的 wrapper 保证时钟门已开。
- **MT6375 节点下的内部电量计是关掉的。** DT 里 `DISABLE_MTKBATTERY=1`，Android 日志
  出现的是 `XMCHG_NFG1000B`。所以 SOC 只能从 I²C-7 `0x55` 拿。

---

## 二、分层

| 层 | 文件 | 职责 |
|---|---|---|
| I²C 传输 | `bsd/dev/hakios.mt6895_i2c.c` | MT6895 的 PIO、时钟门检查、SMBus 读 |
| 采样 | `bsd/dev/hakios.power.c` | 每轮直读 I²C-7 的 NFG1000B 与 I²C-5 的 MT6375，不依赖 LK 共享页 |
| IOKit 发布 | `bsd/dev/hakios.battery.cpp` | `AppleSmartBattery : IOPMPowerSource`，2 秒一轮 |
| 用户态策略 | （未实现） | 计划复用 `xaga_maxcharge` 的 SOC / 电压 / 温度曲线 |

`hakios.battery.cpp` 的工作循环在首次拿到有效样本后注册服务，之后靠 `updateStatus()`
推送属性并通知客户端。**启用时由它独占电池采样**，旧的 10 秒线程只服务原有路径。

---

## 三、`AppleSmartBattery` 发布了什么

powerd 会枚举所有 `IOPMPowerSource`，把第一个叫 `InternalBattery-0`，然后读属性：
是否装电池、`CurrentCapacity` 与 `MaxCapacity`（缺一个就放弃这块电池）、是否接了充电器、
是否在充电、电压、电流、循环数。状态栏电量、锁屏的「正在充电」、电池小组件、
设置里的电池页，全部从这一份属性推出来。

| 属性 | 来源 |
|---|---|
| `CurrentCapacity` | 电量计原始相对 SOC（%） |
| `MaxCapacity` | 固定 100 |
| `AppleRawCurrentCapacity` | 剩余 mAh |
| `AppleRawMaxCapacity` | 电量计学到的满充 mAh |
| `NominalChargeCapacity` | 同上，Apple 命名的另一路 |
| `DesignCapacity` | 设计容量 mAh |
| `CycleCount` | 循环数 |
| `Temperature` | 百分之一摄氏度（Apple 的 iPhone 定标） |
| `HakiosTemperatureDeciKelvin` | 原始 0.1 K，保留原值 |
| `AppleRawExternalConnected` | 外部电源在位 |
| `FullyCharged` | 满充标志 |
| `HakiosChargerState` / `HakiosChargeBlock` / `HakiosChargerErrno` | 诊断用，Android 侧语义 |

### 符号约定（最容易踩的坑）

**充电电流在两套接口里符号相反：**

- **IOKit 属性用 Android 原生符号**：`current_ma > 0` 表示充电（电量计前向电流）。
- **`POWER` 日志和 `kern.hakios.power.*` sysctl 用负充电符号**：`-11.08 A` 表示正在充。

`hakios.battery.cpp` 里维护了两种判据：

```c
const bool netCharging  = sample.current_ma > 0;              /* 电量计净电流 */
const bool buckCharging = enabled && state >= ChargerTrickle &&
                          state <= ChargerBackground;          /* MT6375 buck 状态 */
const bool charging     = capable && !full && (buckCharging || netCharging);
```

**用「buck 在充」或「净电流为正」任一条成立就算在充电**，是因为负载重时电量计会测到
净放电，但 buck 确实在给电池灌电。

---

## 四、sysctl 诊断面

前缀 `kern.hakios.power.`。采样错误会让对应节点立即可读为错误码；成功样本超过 30 秒
后报 `ETIMEDOUT`。

| 节点 | 含义 |
|---|---|
| `probe` | 实际生效的 `power_probe` 档位 |
| `gauge_errno` / `mt6375_errno` | 最近状态。`0` 有效，`ENXIO` 表示禁用，`ENODATA` 表示还没采过，`EAGAIN` 表示总线门关着 |
| `capacity` | `0x2c` 原始相对 SOC（%）。Android UI 有软件平滑，瞬时值会有差异 |
| `temp_decic` | `0x06` 原始 0.1 K 减 2730，与 Android 电量计 0.1 °C 定标一致 |
| `voltage_uv` / `current_ua` | `0x08` 的 mV 转 µV；`0x0c` 的有符号 mA 取反转 µA（负=充电） |
| `mt6375_chg_stat` / `_stat0` / `_top1` / `_top2` / `_eoc` | 原始 8 位寄存器，十进制显示 |

**档位：** 省略 `power_probe` 或设 0 —— 原生发布器不启用；档 1 是日常验收；
档 2 每轮额外打印诊断。`power_probe=1` 已并入当前 loader 的 boot-args。

---

## 五、充电控制：现在的状态与将来的边界

三个控制节点（`ccc_ua`、`input_suspend`、`sconfig`）由 sysctl 做 root 写权限检查。
**探测启用时，读与合法写请求都返回 `EOPNOTSUPP`**，负 CCC 与越界 suspend 返回
`EINVAL`，禁用时返回 `ENXIO`。在控制真正生效前，守护进程应留在监控模式。

### 5.1 CCC（恒流充电电流）

`ccc_ua` 是为「电池侧限流请求」预留的。Android 侧的真实写路径是
`mtk-master-charger/constant_charge_current_max`，它改的是充电策略的 thermal current
limit，**不是 MT6375 的 buck `F_CC`**——后者是独立的 300–3150 mA 硬件字段。

**这一点很重要：** 实测把 `constant_charge_current_max` 写成 `8000000` 后读回仍是
`3150000`，但真实电流到了 11.7 A。**这个值是建议值，不是回读值。**

### 5.2 输入挂起

`input_suspend` 接 0 或 1。Android 维护挂起状态并控制 power path。XNU 接管前必须
验证主充、电荷泵、PD 合约以及恢复顺序，并用电池电流和路径状态验证「真的断了充」。
物理插入状态要独立保留，供用户态判断。

### 5.3 温控

`sconfig` 是 Android 兼容入口。Android 侧写的是热场景 `switch_mode`。**HakiOS 的设计
是让充电所有者直接执行温控约束**：等电池、电荷泵、充电器三处温度可用后，内核按板级
JEITA、电压电流上限、保护状态和遥测新鲜度裁决，**用户态曲线只能收紧这个包络，不能放宽**。

PD/PPS 与双泵控制必须具备故障退出和 5 V 回退，才允许开启快充。

---

## 六、原厂快充包络（真机实测）

### 6.1 测试条件

- 2026-11-29，原装 120 W 充电器，USB_DCP → PPS 升压 9.2–9.3 V
- Stock MIUI + `local_danger` 温控，未刷 `xaga_maxcharge`
- 数据源：Scene App 的 `charge8` 数据库，4,273 条（约每秒一条）

### 6.2 总览

| 指标 | 数值 |
|---|---|
| **6% → 100%** | **57 分 36 秒**（3455 s） |
| **峰值功率** | **53.2 W** @ 15% SOC |
| **最大电流** | **12.38 A** @ 14% SOC / 4.32 V |
| **最高电池温度** | **48.9 °C** @ 26% SOC |
| **温度范围** | 20.5 → 48.9 °C |
| **电压范围** | 3.737 → 4.469 V |

### 6.3 每 5% 采样

| SOC | 电压 | 电流 | 功率 | 温度 | 备注 |
|---|---|---|---|---|---|
| 6% | 3.788 V | 2.14 A | 8.1 W | 38.9 °C | 涓流唤醒 |
| 10% | 4.310 V | 12.20 A | 52.6 W | 43.1 °C | |
| 15% | 4.323 V | 12.30 A | **53.2 W** | 47.0 °C | **峰值** |
| 20% | 4.280 V | 11.21 A | 48.0 W | 46.9 °C | |
| 25% | 4.318 V | 11.52 A | 49.7 W | 47.4 °C | |
| 30% | 4.265 V | 9.98 A | 42.6 W | 47.4 °C | |
| 35% | 4.101 V | 3.96 A | **16.2 W** | 48.6 °C | ⚠ JEITA 降档 |
| 40% | 4.326 V | 9.16 A | 39.6 W | 48.1 °C | 恢复 |
| 45% | 4.225 V | 7.21 A | 30.5 W | 45.6 °C | |
| 50% | 4.458 V | 11.04 A | 49.2 W | 44.8 °C | ⚠ 电荷泵接手 |
| 55% | 4.458 V | 9.92 A | 44.2 W | 43.7 °C | |
| 60% | 4.458 V | 8.69 A | 38.7 W | 41.9 °C | |
| 65% | 4.459 V | 7.26 A | 32.4 W | 39.0 °C | |
| 70% | 4.458 V | 5.71 A | 25.5 W | 35.4 °C | |
| 75% | 4.454 V | 4.08 A | 18.2 W | 31.2 °C | |
| 80% | 4.458 V | 2.73 A | 12.2 W | 26.4 °C | |
| 85% | 4.455 V | 1.51 A | 6.7 W | 21.2 °C | 降温明显 |
| 90% | 4.458 V | 1.27 A | 5.7 W | 27.1 °C | |

### 6.4 曲线里两个值得记的点

**① 35% 处的 JEITA 降档。** 温度摸到 48.6 °C，电流从 9.98 A 掉到 3.96 A，
正好对上 DT 的 `jeita_fcc_cfg`：`48–60 °C → 2150 mA`。这次降档损失约 20 W × 1 分钟
≈ 0.33 Wh。

**② 50% 处电荷泵接手。** 电池电压从直充的 4.225 V 跳到 CV 区的 4.458 V，同时电流
从 7.21 A 回升到 11.04 A——说明 SC8561 从旁路切回 2:1 分压。

### 6.5 xaga DT 的 JEITA 表

| 温度区间 | 限流 |
|---|---|
| −10 – 0 °C | 0 mA |
| 0 – 5 °C | 2150 mA |
| 5 – 10 °C | 3010 mA |
| 10 – 15 °C | 5160 mA |
| **15 – 48 °C** | **21,500 mA** |
| 48 – 60 °C | 2150 mA |
| > 60 °C | 停止 |

其他相关：`fv_ffc = 4500 mV`，`max_charger_voltage = 12 V`，`apdo_max_ibus = 6100 mA`。

### 6.6 与 `xaga_maxcharge` v4.2 的差距

| 项 | `xaga_maxcharge` v4.2 | 本次原厂 |
|---|---|---|
| 6% → 100% | **44:29** | 57:36 |
| 峰值功率 | **55 W** | 53.2 W |
| 温墙 | 49.5 °C | 48 °C（JEITA 硬限） |

差距三个来源：原厂 48 °C 就降档；85–90% 段长时间低功率（6.7 W / 5.7 W）；
用户模块有 `soc_table` 分级整形、末端更激进。

**模块的关键参数**（供 XNU 侧对齐）：`ccc_target_uA = 14,000,000`，
`soc_table = "0:100 70:90 80:55"`，`temp_wall_01C = 495`，`safety_floor_01C = 515`；
真温度源是 `thermal_zone55/54/41/49`（cp_master / cp_slave / charger_therm /
mtk-master-charger），`zone53`（battery）只作兜底。

### 6.7 dtbo 没有改任何充电参数

对照 `dtbo_10_plus.img`（33,554,432 B）与 `xaga_v10_plus_FINAL.dtbo`（84,960 B），
两者含**同一个** 81,193 字节 DTBO（`sha1 d36db762…`）。slot_a 是 v10_plus，
slot_b 是 stock（79,219 B，`sha1 a5589cb6…`）。

**v10_plus 没有改动任何充电参数**——只新增了 `fragment@83/84/85`（SIM1/SIM2 热插拔
EINT、按键消抖）。四个电荷泵节点逐字节相同，`xagapro_charger` 在 `fragment@52`，
也没动。**所以「刷 dtbo 能加速充电」这个说法不成立。**

---

## 七、降级路径

MT6375 的 `PWR_RDY` 提供输入在位；充电时还要看电量计的净电流。

- **MT6375 读失败** → 电量计仍能发布 SOC，只有「实测净充电电流」作为外部电源依据。
- **电量计核心遥测失败** → 保留上次 SOC，标 `HakiosDataValid=false`，清充电标志。
- **ADC 能给电压或温度**，但独立 SOC 后备路径还需要经验证的库仑计和持久化基准。

---

## 八、battguard：没人看的一轮不能把电池放空

`bsd/dev/hakios.battguard.c`，boot-arg `battery_stop=<percent>`。连续三次读到电量
小于等于该值就把控制权交回 bootloader，做法与 `hakios.thermal.c` 的过热保护一致。

它只认电池驱动自己的数字（`kern.hakios.battery_soc` / `..._present` /
`..._charger_present`），**不读任何硬件**。读数未知（−1）、没有电池、或者接了充电器，
都不构成停机理由。

`battery_stop_poll=<s>` 控制轮询间隔（5–600，默认 20）。

**状态：只编译过，没在真机上跑过。** 第一次设 `battery_stop` 的那轮会打出
`battguard:` 行，届时能知道它读到的数字是否有效。

---

## 九、xaga 与 redwood 的两套电池驱动不要混

| | redwood（POCO X5 Pro） | xaga（Redmi Note 11T Pro） |
|---|---|---|
| 文件 | `drivers/power/hakios.battery.c` | `mtk/mt6895/drivers/net/hakios.power.c` |
| 数据源 | PM7325B + `qcom,battery-charger`，经 PMIC GLINK / ADSP | 直读 I²C-7 `0x55` + I²C-5 `0x34` |
| 谁拥有充电限值 | 常驻 UEFI 固件 | XNU（将来） |
| 做法 | xnuloader 轮询、发布只读缓存，XNU 只消费 | XNU 自己走 I²C |

**`drivers/power/hakios.battery.c` 的头注释明写是 redwood 的。** xaga 编译的是
`mtk/` 树下的那一套，登记在 `mtk/mt6895/drivers/net/conf` 的 `MT6895_POWER` 驱动里
（`requires I2C`，`default n`）。

---

## 十、编译与验收

```sh
cd /home/lizi/IOS/hakios-mtk
src=logs/ufs-apfs-fstree-root-736/kernel-src
cmp -s "$src/bsd/dev/hakios.power.c"      mtk/mt6895/drivers/net/hakios.power.c &&
cmp -s "$src/bsd/dev/hakios.battery.cpp"  mtk/mt6895/drivers/net/hakios.battery.cpp &&
XNU_SRC="$src" bash tools/make-kernel.sh -j6
```

`make-kernel.sh` 会区分已知的 kext symbolset 检查错误（`exit 2`）与真正的编译/链接错误。

启动后：

```sh
sysctl -n kern.bootargs
ioreg -r -c AppleSmartBattery -l
sysctl kern.hakios.power.probe kern.hakios.power.gauge_errno kern.hakios.power.mt6375_errno
sysctl kern.hakios.power.capacity kern.hakios.power.temp_decic
sysctl kern.hakios.power.voltage_uv kern.hakios.power.current_ua
```

`mt6375_errno` 非 0 时保留错误码、`POWER` 日志和插拔现象，用来核对 I²C-5 的时钟与引脚。

---

## 十之一、快充：实测与差距

**这一节是 2026-11-30 之后补的。电池采样与 IOKit 发布已经完整，但充电控制
只做到了「读」——`chg_ctrl=0` 是只读，写路径还在设计。**

**详见单独的 [CHARGE.md](CHARGE.md)：**

```
现在的极限：5 V / 500 mA ≈ 2.5 W（AICR 停在出厂默认 0x12）
安卓同条件：9.18 V × 1.75 A → 电荷泵 2:1 → 4.43 V / 6.2 A = 27.5 W
目标：      MIPPS 满血 67 W
```

**已经打通的：**
- **VBUS 读到了（`vbus_mon=1` 清 POWER_CTRL bit6，`0x70` 从 0 变成 5125 mV）**
- **AICR / ICHG 的寄存器编码全部核对（`0x34:0x22` 与 `0x34:0x26`）**
- **CC 与 BC1.2 的状态解码（`0x1c` = Rp 3A，`0x0d` = SDP，两者矛盾待解）**
- **安卓侧 7 个 PDO、PD 协商状态、MIPPS 验签结果全部抓齐**

**还缺三层驱动：TCPC 的 PD 状态机、SC8561 电荷泵、MIPPS 验签。**

---

## 十一、已知未完成

| 项 | 状态 |
|---|---|
| `MaximumCapacityPercent` | **未实现**。iOS 16 的电池健康页需要它。可从 `soh` 或 `full_mah * 100 / design_mah` 推 |
| 充电控制接管 | 三个 sysctl 节点只做了权限与错误语义，硬件未接管 |
| 输入挂起验证 | 未验证主充/电荷泵/PD 合约/恢复顺序 |
| 温控裁决 | 设计已定，等三处温度可用 |
| 快充回退 | PD/PPS 与双泵的 5 V 回退路径未实现 |
| `battguard` | 只编译过，未上机 |

---

## 十二、数据文件

`docs/battery-data/` 下：

| 文件 | 内容 |
|---|---|
| `scene-charge8-20261129.db` | 原始 SQLite，320 KB，4,254 条记录 |
| `scene-charge-full-20261129.csv` | 全量 CSV，4,255 行（`time,session,current,voltage,capacity,temperature,adapter_temp`） |
| `scene-analysis-20261129.md` | 分析结论（含与用户模块对比） |
| `charging-curve-20261129.txt` | 50%→65% 段 30 秒粒度曲线 |
