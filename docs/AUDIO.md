# 音频：双扬声器、蓝牙 A2DP、以及卡在哪一层

这份文档记录 xaga 音频链路的当前状态和三条未完的工作。数字和路径来自真机日志与
镜像实查，推断的地方写明是推断。

**结论先说：三条链路卡在同一个地方——`/System/Library/Audio/Plug-Ins/HAL` 这个
挂载点没能被 `init.c` 的 bind 覆盖，所以 `mediaserverd` 一个音频插件都加载不了。
这不是驱动的问题，是镜像构建的问题。修这一处，双扬和蓝牙 A2DP 会同时前进。**

---

## 一、硬件

| 部件 | 总线 / 地址 | 型号 | 状态 |
|---|---|---|---|
| 左声道功放 | I²C-6 `0x35` | NXP TFA9874 | 代码里写成了 TFA9873N1B（`0x0b73`），见 §五 |
| 右声道功放 | I²C-6 `0x34` | NXP TFA9874 | 同上 |
| 听筒功放 | I²C-6 `0x34` | 与右声道共用地址，走 RCV 通路 | — |
| 音频 DSP | ADSP | MTK aurisys | **固件缺失**，见 §四 |

**xaga 是双扬声器**（`ro.vendor.audio.sfx.spk.stereo=true`，来自操作者的音效模块
`system.prop`）。左声道占 MI2S 帧的 slot 0（`0x35`），右声道占 slot 1（`0x34`）。

`tfa_probe=1` 和 `spk_init=1` 都已在 loader 的 boot-args 里。探测是只读的：
读 `SYS(00..04)` 与 `STA(10..13)` 两组寄存器后打印，不写任何东西。

---

## 二、当前的分层，以及断在哪

```
App
 └─ mediaserverd
     └─ HAL 插件（从这里开始断了）
         ├─ HakiosAudio.driver     我们写的，接 /dev/hakios-audio
         └─ BTAudioHALPlugin.driver  Apple 原厂，接 com.apple.BTAudioHALPlugin.xpc
             └─ bluetoothd ── ACL ── 蓝牙耳机
```

### 断点的实证

```
① 我们打包的 /redwood/hal/ 里两个插件都在（设备上实查）：
     dir HakiosAudio.driver
     dir BTAudioHALPlugin.driver

② 但设备上的 HAL 目录（设备上实查）：
     LS /System/Library/Audio/Plug-Ins/HAL
       link 13030 RedwoodAudio.driver

③ 这个链接的目标不存在：
     LS /redwood/lib/RedwoodAudio.driver
       ERR opendir ...: No such file or directory
```

**`mediaserverd` 扫 HAL 目录时唯一那个链接是悬空的，所以它一个插件都没加载。**

### 为什么 bind 失败

`init.c:200`：

```c
check(bind_dir(in_image("/hal"), "/flash/System/Library/Audio/Plug-Ins/HAL"),
    "our audio device, not Apple's plug-ins");
```

`bind_dir()` 实现是 `mount("bindfs", to, MNT_RDONLY, (void *)from)`。

**同一套 `bind_dir` 对别的目录是成功的**（设备上实查：`/System/Library/LaunchDaemons`
有 423 条目，含 6 个我们的 plist）。差别在**目标目录的类型**：

| 挂载点 | `system.apfs` 里的 mode | bind 结果 |
|---|---|---|
| `/System/Library/LaunchDaemons` | `120777`（符号链接） | ✅ 成功 |
| `/System/Library/Audio/Plug-Ins/HAL` | `040775`（真实目录） | ❌ 失败 |

**`select-system.py` 生成 `system.apfs` 时把 `LaunchDaemons` 换成了符号链接**，
这样 `bindfs` 能覆盖它。而 `Audio/Plug-Ins/HAL` 留成了真目录，`bindfs` 挂不上。

`select-system.py:169-170` 的注释印证了这个设计：

```python
# (owner, group and permissions; not the kind: a link this tree has where the manifest
#  says directory -- the system image's LaunchDaemons -- stays a link)
```

### 修法

**在 `sysimage/select-system.py` 里，把 `System/Library/Audio/Plug-Ins/HAL` 也当成
`LaunchDaemons` 那样换成一个符号链接。** 一处改动，两个插件同时就能加载。

改完必须重新生成 `system.apfs`（2.49 GB），需要 `sysimage/rootfs`（当前不存在，
要从 IPSW 重新解包）。

**试过但不管用的绕法**（供后人省时间）：

- **把 `/hal` 里的符号链接改成实体目录** —— 不对症，问题在目标端不是源端。
- **在 `/private/var` 放插件让 `mediaserverd` 从别处加载** —— `mediaserverd` 只扫
  两个固定目录，不认别处。
- **直接改 `system.apfs` 那个悬空链接** —— `apfs-tool` 只能改文件内容（`write` 带
  偏移量），不能增删目录项或改链接目标。

---

## 三、蓝牙 A2DP：协议层走到哪一步

### 已经做到的

耳机（OPPO Enco Free4）连上时，`bt-sk` 抓到了完整的 L2CAP 层动作（设备日志实测）：

```
[254.491] bt-sk tx (9 B): 01 01 04 05 33 8b 9e 04 40     ← HCI Create Connection
[254.491] bt-sk rx (15 B): 02 32 20 0a 00 06 00 01 00 0a 20 02 00 02 00
                            ↑ ACL h=0x2032, PSM 在 L2CAP 头里
[254.493] bt-sk rx (17 B): 02 32 20 0c 00 08 00 01 00 02 21 04 00 01 00 40 10
[254.515] bt-sk rx (17 B): 02 32 20 0c 00 08 00 01 00 02 22 04 00 1f 00 40 6a
```

**这是耳机在探测 AVDTP 的 SEP（Stream End Point），`0x21` / `0x22` / `0x23` 是不同的
SEP 实例编号。**

### 缺的一步

**`bluetoothd` 没有回 L2CAP Connection Response。**

原因链：耳机发 `PSM 0x0019`（AVDTP）的 L2CAP ConnReq → `bluetoothd` 本该应答 →
但它没有可用的 A2DP endpoint → 静默丢弃。

**A2DP endpoint 是谁注册的：`BTAudioHALPlugin`。** 它通过
`com.apple.BTAudioHALPlugin.xpc` 这个 Mach service 与 `bluetoothd` 对接，`bluetoothd`
在它连上之后才注册 AVDTP endpoint。

**插件不存在 → XPC 无人连 → 没有 endpoint → 耳机的 ConnReq 石沉大海。**

### 那个 16 KB 的包不是音频

之前的分析把 `h=0x0202 len=16384/17408` 当成了音频帧，**这是错的**。它们是别的东西
（HCI 层的其它 L2CAP 通道数据）。判据：真正的 A2DP 音频走 RTP，首字节应为 `0x80`
（RTP version 2），而全部 ACL 包里搜不到任何 RTP 头。

**所以「A2DP 已经在传音频」这个结论要撤回。**

### 修好 §二 之后应该看到什么

1. `bt-sk` 出现对 `PSM 0x0019` 的 L2CAP ConnRsp
2. AVDTP `Discover` / `GetCapabilities` / `SetConfiguration` 完整往返
3. `SetConfiguration` 里选中 codec
4. 出现 RTP 包（首字节 `0x80`）

---

## 四、编解码器：SBC 能跑，AAC 缺编码器

`bluetoothd` 支持三种（`strings` 实查）：

```
AVDTP_CODEC_SBC
AVDTP_CODEC_MPEG_AAC
AVDTP_CODEC_APPLE_AACELD

"A2DP configured at %2.1f KHz. Codec: SBC, Bitpool: %d (%d kbps). %d frames * %d bytes = %d per RTP ..."
"A2DP configured at %2.1f KHz. Codec: AAC-LC, VBR max: %d kbps. ..."
"A2DP configured at %2.1f KHz. Codec: AAC-ELD, VBR max: %d kbps. ..."
```

**`BTAudioHALPlugin` 里两种编码器都在**（`strings` 实查）：

```
10SBCEncoder
#-10AACEncoder      ← C++ 修饰符号，AAC 编码器确实在里面
10AACDecoder
15A2DPAudioDevice
"A2DP : Volume received from bluetoothd: volume %f Device %@{public}@"
```

**注意最后那一行：音量是从 `bluetoothd` 通过 A2DP 设备对象送进来的。**
这就是「音量条不能滑」的另一半——负责接音量的那个组件没加载。

### AAC 要不要额外补东西

| 需求 | 状态 |
|---|---|
| `bluetoothd` 的 AAC 信令与 RTP 打包 | ✅ 代码在 |
| `BTAudioHALPlugin` 的 AAC 编码器 | ✅ 符号在 |
| `AudioToolbox` 主二进制 | ⚠️ `system.apfs` 里只见资源文件（`*.loctable` / `nib`），未见主二进制 |
| AAC 编码器插件（`AudioCodecs`） | ⚠️ 未确认 |

**目前判断：SBC 是基线，先把 SBC 打通再谈 AAC。** 如果 `BTAudioHALPlugin` 自带
AAC 编码器，那 AAC 可能不需要额外组件——但这要等 HAL 加载起来才能实测。

**xaga 的 A2DP offload 本来就是关的**（`ro.bluetooth.a2dp_offload.supported=false`，
`persist.bluetooth.a2dp_offload.disabled=true`），所以走软件 SBC 编码与 Android 行为一致，
不是降级。

---

## 五、双扬声器驱动：写错了型号

`drivers/audio/hakios.speaker.c`（43,467 B）是给 **POCO X5 Pro（redwood）的 Awinic
AW88261** 写的：

```c
* Each speaker has an amplifier of its own, an Awinic AW88261 (chip ID 0x2113, a "smart PA"),
#define AW_ID_AW88261           0x2113
case 0x2113: return "AW88261";
if (id != AW_ID_AW88261) { ... }
if (kind != ACF_DATA_REGISTERS || profile != ACF_PROFILE_MUSIC || strcmp(name, "aw88261") != 0)
```

**xaga 的功放是 NXP TFA9874**，证据是操作者的音效模块里
`vendor_etc_aurisys_config_hifi3.xml` 出现 `tfa9874`（6 次）/ `TFA9874`（1 次）。

`mtk/mt6895/drivers/i2c/hakios.mt6895_i2c.c` 里的只读探测则写的是
**TFA9873N1B（`0x0b73`）**：

```c
#define TFA9873_REV_EXPECT      0x0b73u
* Stage 2b-2 probe for dual Goodix/NXP TFA9873N1B (0x0b73) amps on i2c-6 (0x34 RCV/Left,
```

**型号这里有一处三选一的不一致：模块说 9874、i2c 探测说 9873、speaker 驱动说 AW88261。**
需要一次上机实读 `SYS` 寄存器确认（TFA98xx 的 revision ID 就在 `SYS[3]`）。

### 双扬驱动要写什么

| 项 | 状态 |
|---|---|
| 两个功放的 I²C 寻址（`0x34` / `0x35`） | ✅ i2c 驱动里已知 |
| MI2S 帧的 slot 分配（`0x35`→slot 0 左，`0x34`→slot 1 右） | ✅ 注释里有 |
| 芯片 ID 确认 | ⚠️ 三个型号说法不一，需实读 |
| TFA98xx 初始化序列 | ❌ 未提取（模块只给参数，不含 `.ko`） |
| ACF / DRC / HCF 参数下发 | ❌ 未实现 |
| `/dev/hakios-speaker` 接口 | 🟡 注释提到 `Stage 2b-2`，`CONFIG_HAKIOS_SPEAKER` 仍是 not set |

---

## 六、ADSP：没有固件，这条路走不通

`hakios.adsp.c`（123,950 B）需要 `/fw/adsp.mdt`。**这个文件不存在**，所以：

```
mtk/mt6895/configs/mt6895.config:
  # CONFIG_HAKIOS_ADSP is not set
  # CONFIG_HAKIOS_SPEAKER is not set
  # CONFIG_HAKIOS_SOUND is not set
```

**缺的 ADSP 固件必须从 Android `/vendor` 提取**：`adsp.mdt` + `adsp.b0[2-9]` +
`adsp.b1[0-9]`，2–5 MB。

**没有 ADSP，MTK 的 aurisys 框架跑不起来，那些 `PlaybackACF/DRC/HCF_AudioParam.xml`
也就没人读。**

---

## 七、操作者的音效模块：参考了，但还没接上

操作者给的模块（`xaga＆rubens音效 Final version.zip`，酷安 @mly墨临渊 / @是Ray酱呀，
2025-01-26，758 KB）已完整归档在 `fw-audio/tfa9874/`，572 KB。**它只含调音参数，
不含 ADSP 固件。**

### 已归档内容

| 文件 | 大小 | 用途 |
|---|---|---|
| `vendor_etc_smartpa_param_tfa98xx_device.bin` | 612 B | TFA container，设备级参数 |
| `vendor_etc_smartpa_param_tfa98xx_ringtone.bin` | 1,512 B | 铃声场景 |
| `vendor_etc_smartpa_param_tfa98xx_voice.bin` | 1,512 B | 通话场景 |
| `vendor_etc_audio_param_PlaybackACF_AudioParam.xml` | 8,286 B | 自适应控制滤波 |
| `vendor_etc_audio_param_PlaybackDRC_AudioParam.xml` | 13,700 B | 动态范围压缩 |
| `vendor_etc_audio_param_PlaybackHCF_AudioParam.xml` | 5,520 B | 谐波补偿 |
| `vendor_etc_audio_param_HpImpedance_AudioParam.xml` | 3,486 B | 耳机阻抗检测 |
| `vendor_etc_audio_policy_configuration.xml` | 24,394 B | 完整路由策略 |
| `vendor_etc_a2dp_audio_policy_configuration.xml` | 3,313 B | A2DP 配置 |
| `vendor_etc_bluetooth_audio_policy_configuration.xml` | 5,118 B | 蓝牙音频策略 |
| `vendor_etc_aurisys_config.xml` / `_hifi3.xml` | 15,688 / 25,605 B | DSP 拓扑 |
| `vendor_etc_default_volume_tables.xml` | 5,133 B | 音量曲线 |
| `vendor_etc_audio_param_AudioParamOptions_vext.xml` / `_mgvi.xml` | 5,174 / 4,284 B | 参数选项 |

### 这些参数被代码引用了吗

**没有，一个都没有。**

```
PlaybackACF            被引用文件数: 0
PlaybackDRC            被引用文件数: 0
PlaybackHCF            被引用文件数: 0
HpImpedance            被引用文件数: 0
tfa98xx_device         被引用文件数: 0
default_volume_tables  被引用文件数: 0
aurisys                被引用文件数: 0
```

**现存的 `hakios.speaker.c` 读的是 `/vendor/etc/aw882xx_acf.bin`——那是 redwood 的
AW88261 的 profile，与 xaga 无关。**

### 这些参数在什么条件下才能生效

**它们全是 ADSP 侧的（MTK 的 `aurisys` 框架在 DSP 上跑）。** 所以：

- 走 ADSP 路径 → 需要 `adsp.mdt` 固件，然后把 XML 喂给 DSP
- 绕开 ADSP → **这些 XML 用不上**，得自己在 XNU 侧实现等效的 DRC / ACF 逻辑

**换句话说：模块给了「Android 上的最终声音长什么样」这个参照，但 iOS 侧要复刻它，
要么有 DSP 帮我们跑这些参数，要么用 C 代码重新实现一遍。**

### 模块里两条对 iOS 有用的信息

```
ro.bluetooth.a2dp_offload.supported=false     ← 佐证 A2DP 走软件编码是对的
persist.bluetooth.a2dp_offload.disabled=true
ro.vendor.audio.sfx.spk.stereo=true           ← 确认双扬声器
persist.audio.format.24bit=true               ← 支持 24 bit 播放
persist.audio.format.32bit=true
persist.audio.format.float=true
```

---

## 八、三条链路各差多少

### 蓝牙 A2DP（最短）

| 步骤 | 状态 |
|---|---|
| HCI 连接、L2CAP 通道 | ✅ |
| 耳机发起 AVDTP 探测 | ✅（抓到） |
| `BTAudioHALPlugin` 加载 | ❌ **HAL 目录 bind 失败** |
| `bluetoothd` 注册 AVDTP endpoint | ⬜ 依赖上一条 |
| AVDTP 协商 + 选 codec | ⬜ 依赖上一条 |
| RTP 音频流 | ⬜ 依赖上一条 |
| 音量（AVRCP） | ⬜ 依赖上一条 |

**只差一处镜像构建改动（`select-system.py` 加符号链接），不需要写新驱动。**

### 双扬声器

| 步骤 | 状态 |
|---|---|
| 功放 I²C 寻址 | ✅ |
| 芯片型号确认 | ⚠️ 三处说法不一，需实读 |
| TFA98xx 初始化序列 | ❌ 需从 Android `.ko` 提取 |
| ACF / DRC / HCF 下发 | ❌ 需 ADSP 或 C 重写 |
| 音频 sink（`/dev/hakios-audio` → 功放） | ❌ sink 未实现，`CONFIG_HAKIOS_SOUND` not set |
| ADSP 固件 | ❌ `adsp.mdt` 缺失 |

**这条最长。** 而且**它和 A2DP 相互独立**——A2DP 通了不代表扬声器会响。

### 听筒 / 扬声器音量条

**同 A2DP，卡在 HAL 目录。** 音量对象由 `HakiosAudio.driver` 的
`OBJECT_SPEAKER_VOLUME` 提供，插件没加载就没有这个对象，控制中心自然滑不动。

---

## 九、建议的推进顺序

1. **改 `select-system.py`，重新生成 `system.apfs`** —— 这一步同时解锁 A2DP 与音量条，
   是投入产出比最高的一个。
2. **A2DP 出声** —— 验证 RTP 流，测 SBC 音质，再决定要不要折腾 AAC。
3. **确认功放型号** —— 实读 `SYS[3]` 的 revision ID，把三处说法统一。
4. **提取 TFA98xx 初始化序列** —— 从 Android 的 `snd-soc-tfa98xx.ko`。
5. **ADSP 固件** —— 有它才有 aurisys、才有模块里那些调音参数。
6. **sink 实现** —— `/dev/hakios-audio` 到 I²S/功放的最后一公里。

---

## 十、文件清单

| 路径 | 内容 |
|---|---|
| `drivers/audio/hakios.audio.c` | `/dev/hakios-audio`，PCM 写入与统计 |
| `drivers/audio/hakios.speaker.c` | **AW88261**（redwood 的芯片，错了） |
| `drivers/audio/hakios.adsp.c` | ADSP 客户端（需 `/fw/adsp.mdt`） |
| `drivers/audio/hakios.sound.c` | 声卡接口 |
| `drivers/audio/hakios.mic.c` | 麦克风 |
| `mtk/mt6895/drivers/i2c/hakios.mt6895_i2c.c` | TFA 只读探测（写的是 TFA9873N1B） |
| `userland/src/audio_plugin.c` | `HakiosAudio.driver`，AudioServerPlugIn |
| `userland/root/lib/BTAudioHALPlugin.driver/` | Apple 原厂 A2DP HAL（562,992 B） |
| `fw-audio/tfa9874/` | 操作者的音效模块，572 KB |
| `userland/src/init.c:200` | **bind 失败的那一行** |
| `sysimage/select-system.py` | **要改的地方** |
