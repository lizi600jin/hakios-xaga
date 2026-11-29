# xaga 音频硬件档案（来自酷安模块 + 待补的 ADSP 固件）

来源：`xaga＆rubens音效 Final version.zip`（酷安@mly墨临渊、@是Ray酱呀，Magisk 模块，
2025-01-26，758 KB）。**只含调音参数，不含 ADSP 固件。**

## 功放：NXP TFA9874

证据：`vendor_etc_aurisys_config_hifi3.xml` 里出现 `tfa9874` / `TFA9874`。

**这否定了 `hakios.speaker.c` 现有实现**——那份代码是给 POCO X5 Pro (redwood) 的
Awinic AW88261（chip ID 0x2113，I2C 0x34/0x35）写的，与 xaga 无关。

## TFA98xx 配置文件（3 个，smartpa_param/）

| 文件 | 大小 | 用途 |
|---|---|---|
| `tfa98xx_device.bin` | 612 B | 设备级参数（.bin 为 TFA 的 container 格式） |
| `tfa98xx_ringtone.bin` | 1512 B | 铃声场景预设 |
| `tfa98xx_voice.bin` | 1512 B | 通话场景预设 |

`tfa98xx_device.bin` 开头：`00 80 15 00 00 04 00 80 06 ff 01 01 ...`
（TFA container：每条记录 `len_hdr + cmd + data`；`0x80` 起头的 cmd 表示立体声）

## ADSP 音频参数（vendor/etc/audio_param/）

| 文件 | 大小 | 内容 |
|---|---|---|
| `PlaybackACF_AudioParam.xml` | 8,286 B | 功放 ACF（Adaptive Control Filter） |
| `PlaybackDRC_AudioParam.xml` | 13,700 B | 动态范围压缩 |
| `PlaybackHCF_AudioParam.xml` | 5,520 B | 谐波补偿 |
| `HpImpedance_AudioParam.xml` | 3,486 B | 耳机阻抗检测 |
| `AudioParamOptions_vext.xml` | 5,174 B | 参数选项（vendor ext） |
| `AudioParamOptions_mgvi.xml` | 4,284 B | 参数选项（mgvi） |

这些是 **ADSP 侧** 的参数，MTK 的 `aurisys` 框架在 DSP 上跑；iOS 侧不需要它们，
但如果要复刻 Android 的声音，需要知道 DSP 会怎么处理。

## 音频路由（vendor/etc/）

- `audio_policy_configuration.xml` (24 KB) — 完整策略
- `a2dp_audio_policy_configuration.xml` (3.3 KB) — **A2DP 配置**
- `bluetooth_audio_policy_configuration.xml` (5.1 KB) — 蓝牙音频
- `aurisys_config.xml` (15.7 KB) / `aurisys_config_hifi3.xml` (25.6 KB) — DSP 拓扑
- `default_volume_tables.xml` (5.1 KB) — 音量曲线

## 关键 prop（原模块 system.prop）

```
ro.bluetooth.a2dp_offload.supported=false       ← xaga 关闭 A2DP 硬件 offload
persist.bluetooth.a2dp_offload.disabled=true    ← A2DP 走软件 SBC 编码
ro.audio.hifi=true
ro.vendor.audio.hifi=true
persist.audio.format.24bit=true
persist.vendor.audio.format.32bit=true
ro.vendor.audio.sfx.spk.stereo=true
```

**A2DP offload 关闭这一点很重要**：说明 xaga 的蓝牙链路只负责传编码后的 SBC，
编码在 AP 侧（`bluetoothd` 或 `audioserver`）做。对 iOS 移植是有利的——
我们不需要 MT6637 的硬件编码器，只要把 `/dev/hakios-audio` 的 PCM 交给
`bluetoothd` 的 A2DP 通路即可。

## 仍缺的（必须从 Android `/vendor` 提取）

| 文件 | 通常大小 | 用途 |
|---|---|---|
| `adsp.mdt` + `adsp.b0[2-9]` + `adsp.b1[0-9]` | 2–5 MB | ADSP 固件（音频 DSP 本体） |
| TFA9874 驱动 .ko | — | 逆向寄存器序列用 |
| `mixer_paths*.xml` | — | 具体路由（TDM/I2S 通道映射） |

**没有 ADSP 固件，`hakios.adsp.c` 无法工作**（它要 `/fw/adsp.mdt`）。
`CONFIG_HAKIOS_ADSP` 因此一直是 not set。

## 两条可选路径

### A. 走 ADSP（Android 原路）
1. 提取 `adsp.mdt` + `adsp.b0*` → `fw-audio/`
2. 打开 `CONFIG_HAKIOS_ADSP` + `CONFIG_HAKIOS_SOUND`
3. 写 TFA9874 驱动（替换 `hakios.speaker.c` 的 AW88261）
4. 接 `hakios.audio.c` 的 sink

工作量大，但扬声器、耳机、蓝牙全都能出声。

### B. 绕开 ADSP，只做蓝牙 A2DP
1. `hakios.audio.c` 的 sink 直接接 Skywalk HCI ACL 的 A2DP 通道
2. 不碰 ADSP、不碰 TFA9874
3. 只需要 `bluetoothd` 的 A2DP 通路（mediaserverd → BTAudioHALPlugin → bluetoothd）

**因为 xaga 的 A2DP offload 本来就是关的，这条路径与 Android 的行为一致。**
工作量小得多，但只有蓝牙耳机出声，扬声器仍然静音。

