# 音频：双扬声器、蓝牙 A2DP、以及卡在哪一层

这份文档记录 xaga 音频链路的当前状态和三条未完的工作。数字和路径来自真机日志与
镜像实查，推断的地方写明是推断。

## 零、现在到哪一步了

**蓝牙 A2DP 已经出声，音量条可以滑动，音量加与音量减都能调音量。**

```
boot-1067  蓝牙耳机（OPPO Enco Free4）放音乐有声音，SBC 编码
           音量条显示蓝牙样式，可拖动
           mediaserverd 的 CPU 从 4.35 s 涨到 19.30 s —— 一直在编码
boot-1069  音量减修好（之前只有音量加能用）
           长按音量减 + 电源能唤出关机菜单
           短按音量加 + 电源能截屏
```

两条链路各自卡在一处，都不是驱动写错：

| 链路 | 卡点 | 状态 |
|---|---|---|
| **蓝牙 A2DP** | `init.c` 的 HAL bind 只在 `flash_root_mode` 分支执行 | ✅ boot-1067 修好 |
| **音量减** | `KP_ENABLE` 写成了 `KP_SEL`（`0x20` vs `0x24`） | ✅ boot-1069 修好 |
| **双扬声器** | TFA9874 驱动没写，ADSP 固件缺失 | ❌ 还在原地 |

§一 到 §十 保留完整的排查记录与实测数据。其中 §二「为什么 bind 失败」的判断
（`bindfs` 覆盖不了真目录）**已被推翻**，真正原因是 `flash_root()` 从未执行，
见下面 §零之一。保留原文是为了说明当时怎么走到的。

---

## 零之一、蓝牙 A2DP 是怎么通的

### 症状

耳机连上、能配对，但放音乐没有声音，音量条也拖不动。

### 我最初的判断（错了一半）

`/System/Library/Audio/Plug-Ins/HAL` 里只有一个悬空链接
`RedwoodAudio.driver -> /redwood/lib/RedwoodAudio.driver`（目标不存在），
而 `userland/build.sh` 明明会生成 `HakiosAudio.driver` 和
`BTAudioHALPlugin.driver` 两个正确的链接。

我以为是 `bindfs` 覆盖不了真目录 —— **这个判断是错的**。`bindfs` 允许 PID 1
挂载到真目录。

### 真正的原因

`init.c` 里那段 bind 写在 `flash_root()` 内部，而 **xaga 启动不带 `root_apfs=`
参数，`flash_root()` 从来没有执行过**。`LaunchDaemons` 之所以是对的，纯粹因为
`system.apfs` 里它本身就是 `symlink -> /redwood/LaunchDaemons`；而
`Audio/Plug-Ins/HAL` 是真目录，没有任何东西去覆盖它。

### 修法

在 `init.c` 的 `!flash_root_mode` 分支补一条，只在目标确实是真目录时 bind：

```c
if (!flash_root_mode) {
    struct stat hal_st;

    check(synthetic_dir("/System/Library/Caches=/System/Cryptexes/OS/System/Library/Caches"),
          "the dyld shared cache reachable as /System/Library/Caches");
    if (base[0] != '\0' && stat(in_image("/hal"), &hal_st) == 0 &&
        lstat("/System/Library/Audio/Plug-Ins/HAL", &hal_st) == 0 &&
        (hal_st.st_mode & S_IFMT) == S_IFDIR) {
        check(bind_dir(in_image("/hal"), "/System/Library/Audio/Plug-Ins/HAL"),
              "our audio HAL plug-ins on /System/Library/Audio/Plug-Ins/HAL");
    }
}
```

将来重建 `system.apfs` 把 HAL 做成符号链接时，`lstat` 不是 `S_IFDIR` 会自动跳过，
两种形态都兼容。

### 验证

```
LS /System/Library/Audio/Plug-Ins/HAL
  dir 2 .                              ← inode 2 = 挂载点，bind 确实生效
  dir 2 ..
  dir 470 HakiosAudio.driver           ← inode 470 = /redwood/hal 里的那个
  dir 465 BTAudioHALPlugin.driver
```

`RedwoodAudio.driver` 彻底消失。

### 为什么 A2DP 需要那个插件

`BTAudioHALPlugin` 通过 `com.apple.BTAudioHALPlugin.xpc` 与 `bluetoothd` 对接，
`bluetoothd` 在它连上之后才注册 AVDTP endpoint。插件不存在 → 没人连 XPC →
没有 endpoint → 耳机发来的 `PSM 0x0019` L2CAP 连接请求石沉大海。

它同时负责接 AVRCP 送来的音量，这也是音量条之前拖不动的原因：

```
"A2DP : Volume received from bluetoothd: volume %f Device %{public}@"
```

---

## 零之二、音量减：两个 bug

### 症状

音量加能调，音量减完全没反应。`keylog=1` 下按音量减，日志一条都不出。

### 实测数据（在原厂 Android 上抓的对照）

```
$ getevent -lt /dev/input/event1          # event1 = mtk-kpd
[233.509904] EV_KEY  KEY_VOLUMEDOWN  DOWN
[235.405897] EV_KEY  KEY_VOLUMEDOWN  UP
[238.533638] EV_KEY  KEY_VOLUMEDOWN  DOWN
[240.424566] EV_KEY  KEY_VOLUMEDOWN  UP
```

音量减确实走 `mtk-kpd`（keypad `0x1c00e000`），报的是 `KEY_VOLUMEDOWN`（114）。
KEY bitmap 精确解码也印证：

```
mtk-pmic-keys:  bit 115(KEY_VOLUMEUP) + 116(KEY_POWER)
mtk-kpd:        bit 114(KEY_VOLUMEDOWN) 仅此一个
```

### Bug 1：`0x20` 是 `KP_SEL`，不是 `KP_EN`

```c
/* 旧（错） */
#define KP_ENABLE  0x20
wr16(KP_ENABLE, rd16(KP_ENABLE) | 0x1);
```

`0x20` 的 bit 0 是 **double/extend-key 模式**，而 xaga 的 DTBO 写的是
`mediatek,use-extend-type = <0x00>`（单键模式）。这一行把 LK 配好的 `0x1c70`
改成了 `0x1c71`，直接破坏单键扫描，还扫出 `7fd7 affd` 这种假位。

真正的使能寄存器是 `0x24`（`KP_EN`）——`mtk-kpd.ko` 在 suspend/resume 里写
`strh #1, [base+0x24]`，UEFI 的 `KeypadDeviceLib.c` 也是写 `0x24 = 1`。

```c
/* 新（对） */
#define KP_SEL  0x20    /* bit 0 = double/extend-key mode，xaga 是 0 */
#define KP_EN   0x24    /* bit 0 = 1 才真正使能扫描 */
```

### Bug 2：把正常空闲态误判成「keypad 没运行」

```c
/* 旧（错） */
have_keypad = !(state 全 0xffff || state 全 0);
```

`KP_MEM1..5` 是**低有效**，没按键时正常就是 `ffff ffff ffff ffff ffff`。
一开机只要干净空闲，`have_keypad` 立刻变 false，音量减的上报循环整段被跳过。

```c
/* 新（对）：改查控制寄存器 */
have_keypad = !((sel == 0xffff && en == 0xffff && deb == 0xffff) ||
                (sel == 0 && en == 0 && deb == 0));
```

第二个 bug 尤其隐蔽：**`ffff` 是正常值，不是坏值。**

### 顺带补的内存屏障

`rd16`/`wr16`/`rd32` 加了 `dmb oshld` / `dmb oshst` / `dsb osh`。MMIO 读写没有屏障时，
编译器或 CPU 可能重排，读到上一次的旧值。

### 验证

修复后正常空闲态是 `ffff ffff ffff ffff 00ff`（不再是 `7fd7 affd`），按音量减：

```
[ 79.390685] mt6895-keys: line 0 up
[ 94.693446] mt6895-keys: line 0 down        ← 音量减按下
[ 94.736081] mt6895-keys: pmic bit 1 down (register 1c)   ← 同时按了电源
[ 96.518814] mt6895-keys: line 0 up
[103.031875] mt6895-keys: 20 changes so far
```

`changes` 正常递增，长按音量减 + 电源能唤出关机菜单。

---

## 零之三、编解码器：现在是 SBC

`bluetoothd` 支持三种（`strings` 实查）：

```
AVDTP_CODEC_SBC
AVDTP_CODEC_MPEG_AAC
AVDTP_CODEC_APPLE_AACELD
```

`BTAudioHALPlugin` 里两种编码器都在：

```
10SBCEncoder
#-10AACEncoder      ← C++ 修饰符号，AAC 编码器确实在里面
10AACDecoder
15A2DPAudioDevice
```

**当前实际用的是 SBC。** 这与 Android 侧一致——xaga 的 A2DP offload 本来就是关的
（`ro.bluetooth.a2dp_offload.supported=false`），所以软件 SBC 编码不是降级。

**AAC 能不能开起来还没试。** 障碍是 `system.apfs` 里 `AudioToolbox` 只见资源文件
（`*.loctable` / `nib`），主二进制不在；而 AAC 编码走 `AudioConverter`。
但 `BTAudioHALPlugin` 自带 `AACEncoder`，所以也可能不需要 `AudioToolbox`——
要等实测。AAC 音质优于 SBC，值得后续单独排一次。

---

**结论：蓝牙 A2DP 已出声；双扬声器还卡在驱动与 ADSP 固件。下面 §一 起是完整的
排查记录与实测数据。**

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
