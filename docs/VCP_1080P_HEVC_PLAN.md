# VCP 1080p / HEVC 下一阶段 ABI 扩展设计

状态：设计稿（只读调研，不改代码 / 不改设备 / 不改构建树）
基线：`3a1e778`（boot-1398，`STREAM_OPEN_EXT` 720p 动态 SPS/PPS 已合入）
范围：`tree/mtk/mt6895/drivers/vdec/`、`tree/userland/src/` 中 VCP STREAM / VT bridge / `libvcpvt.m` 链路

> 当前设备仍处于 fastboot，本设计不包含也没有触发任何刷写、重启、引导切换或真机
> 写操作。下一阶段所有代码与镜像工作都应在重新安排真机窗口后单独执行，并沿用
> boot-1398 / boot-1397 的回滚路径与既有硬件安全红线。

---

## 1. 现状摘要（代码事实）

### 1.1 内核侧命令入口

`hakios.mt6895_vcp.c` 中现有的持久 STREAM 会话只覆盖 **720p 8-bit H.264**：

- `stream-open-720`（文本命令）：走 `p2a-sps-*` 冷路径里的 `do_sps` 大分支，打开
  persistent codec session（`defer_halt` / `keep_session` 为真），保留 firmware READY，
  后续由 `VCPIOC_STREAM_SUBMIT` / `VCPIOC_STREAM_READ_FRAME` 驱动。
- `VCPIOC_STREAM_OPEN`（`0xC0285601`，40B）：仅接受 320x180/192（`stream-open-320`）与
  1280x720 8-bit H.264（`stream-open-720`），其余返回 `EOPNOTSUPP`。
- `VCPIOC_STREAM_OPEN_EXT`（`0xC0385605`，56B）：在 `vcp_stream_open_ioctl_ext()` 中
  **硬编码** `codec == HK_VCP_CODEC_H264`、`width == 1280`、`height == 720`、
  `bitdepth == 8`，把调用方 extradata 校验后暂存到 `gVcpOpenExtBuf[]`，再内部写
  `stream-open-720`，在 `do_sps` 路径里用 `gVcpOpenExtActive ? gVcpOpenExtBuf :
  kVcpMulti720Au0` 替换 AU0。`gVcpOpenExtBuf` 上限 `VCP_STREAM_EXT_MAX_BYTES ==
  16 pages == 65536 B`。
- `p2b-lat-1080-cold`（1080p H.264）与 `p2b-lat-hevc-720-10b-cold`（720p HEVC Main10）
  只存在**一次性冷 fixture** 路径：它们会进入同一 `do_sps` 分支，但 `do_persist_open`
  为假，不会设置 `keep_session`，结束时走 `vcp_release_buffers_locked()`。它们**不是**
  STREAM 会话入口，也没有任何 ioctl 映射。
- `hk_vt_bridge.c` 的 `k_fixtures[]` 明确记录：320p H.264 之外，1080p H.264、
  720p HEVC 10-bit 均没有可重放 fixture（`fixture_cmd = NULL`），只能走 STREAM；
  且 720p HEVC 10-bit 冷 fixture `p2b-lat-hevc-720-10b-cold` 在 boot-1369 实测中
  "consistently ends QUARANTINED (err=-15)"。

### 1.2 现有 vectors 结构

| 向量 | 大小 | NAL 结构（`起始码长度 + NAL 长度`；NAL 长度含 1B H.264 / 2B HEVC 头，不含起始码） |
|---|---|---|
| `vdec_1080p_au0` | 40465 B | SPS(7)=`4+25B` + PPS(8)=`4+5B` + **SEI(6)=`3+610B`** + IDR(5)=`3+39811B`；4+25+4+5+3+610+3+39811 = 40465 B。SPS 头 `67 4d 40 28`（High profile 77，level 4.0）；au1..3 为单个 slice(1)：`4+27333=27337`、`4+24781=24785`、`4+20995=20999` B |
| `kVcpMulti720Au0` | 17855 B | SPS(7)=`4+23B` + PPS(8)=`4+5B` + IDR(5)=`3+17816B`；4+23+4+5+3+17816 = 17855 B；au1：`4+6230=6234` B slice(1) |
| `vdec_hevc_720p_hdr10_au0` | 22059 B | VPS(32)=`4+24B` + SPS(33)=`4+46B` + PPS(34)=`4+7B` + SEI_PREFIX(39)=`3+10B` + SEI_PREFIX(39)=`3+2302B` + **IDR_W_RADL(20)=`3+19649B`**；4+24+4+46+4+7+3+10+3+2302+3+19649 = 22059 B（x265 Main10 HDR10）；au1：`4+11248=11252` B |
| `kVcpHevc320Au0` | 2824 B | VPS(32)=`4+24B` + SPS(33)=`4+42B` + PPS(34)=`4+7B` + IDR_W_RADL(20)=`3+2736B`；4+24+4+42+4+7+3+2736 = 2824 B；au1：`4+1167=1171` B |

> 边界说明：上述 4 组向量的起始码并非全部 4 字节，而是混用 4B
> (`00 00 00 01`) 与 3B (`00 00 01`)（例如 1080p au0 起始码为 4/4/3/3，
> 合计 14B；HEVC 720p au0 为 4/4/4/3/3/3，合计 21B）。后续 extradata
> 校验器必须按 Annex-B 同时识别 3B/4B 起始码，不能在定位下一个 NAL 时
> 把前一个 NAL 的末字节误算进起始码或反之。按 NAL 实体统计：
> 1080p au0 = 25+5+610+39811 = 40451B，HEVC 720p au0 =
> 24+46+7+10+2302+19649 = 22038B，加上实际起始码长度后分别恰好等于
> 数组长度 40465B / 22059B。

注意：**1080p H.264 au0 在 PPS 与 IDR 之间带 SEI(NAL 6)，而现有
`vcp_stream_ext_validate()` 只允许 NAL 类型 7 / 8 / 5 / 1，且要求 idx==2 必须是
IDR(5)**；HEVC 使用 2 字节 NAL 头与 32/33/34/19~21 类型。因此两种现有校验器都
无法直接放行 1080p 或 HEVC extradata。

---

## 2. 1080p H.264 与 720p 路径的逐项差异

对照点均来自 `hakios.mt6895_vcp.c` 的 `do_sps` 冷路径参数块（约 L2673–L2868）、
`hakios.mt6895_vcp_core.c` 的 `vcp_idr_first_callback()` 校验块（约 L3028–L3060），
以及 `hakios_vt_bridge.c` / `libvcpvt.m` 的用户态 plan 与 detile。

### 2.1 内核参数对比表

| 项目 | 720p H.264（stream-open-720 / fixture） | 1080p H.264（p2b-lat-1080-cold 现状） | 720p HEVC Main10 | 320p HEVC 8-bit |
|---|---|---|---|---|
| codec_id | `VCP_VDEC_CODEC_H264` | H264 | `VCP_VDEC_CODEC_H265` | H265 |
| 持久 STREAM | 是（`stream-open-720`） | **否**（仅冷 fixture） | **否**（仅冷 fixture，且历史 QUARANTINED） | 仅 320p H264 持久；HEVC 320 仅冷 |
| `fb_pages_per_buf` (fbp) | 360 页 = 1,474,560 B | **800 页 = 3,276,800 B**（`VCP_IDR_MAX_FB_PAGES` 上限） | 720 页 = 2,949,120 B | 36 页 = 147,456 B |
| `bs_pages`（big_bs） | 16 页 = 65,536 B | 16 页 = 65,536 B | 16 页 = 65,536 B | 1 页（`big_bs` 不含 do_hevc320） |
| `need_d8_p` | `VCP_D8_WORK_PAGES` = 8192 页 | 8192 页 | 8192 页 | 8192 页（hevc320） |
| ready timeout / ipi timeout | 4000 / 4000 ms | 4000 / **6000 ms** | 4000 / **6000 ms** | 4000 / 4000 ms |
| `expect_pic_w` | 1280 | **1920** | 1280 | 320 |
| `expect_pic_h` / `_max` | 720 / 736 | **1080 / 1088** | 720 / 736 | 180 / 192 |
| `expect_buf_w` / `_max` | 1280 / 1280 | **1920 / 1920** | 1280 / 1344 | 320 / 384 |
| `expect_buf_h` / `_max` | 720 / 768 | **1080 / 1152** | 720 / 768 | 184 / 256 |
| `expect_bitdepth` | 8 | 8 | **10** | 8 |
| `expect_y_sz_min` | 1,382,400 (=1280×720×1.5) | **3,110,400** (=1920×1080×1.5) | 1,382,400 | 86,400 |
| `expect_y_sz_max` | fbp×4096 = 1,474,560 | fbp×4096 = 3,276,800 | fbp×4096 = 2,949,120 | fbp×4096 = 147,456 |
| `allow_any_fourcc` | false（只接受 M21S/M2CS 且要求 `vsi_c_sz==0`） | false | **true**（`vsi_y_sz+vsi_c_sz <= ymax`，fourcc 非 0） | false |
| 典型输出 fourcc / 布局 | `M21S`（1280×736，单平面 tiled） | **`M2CS`**（1920×1088，块压缩 tiled，raw 3,146,048 B） | **`MTST`**（1280×768，10-bit tiled，raw 1,843,200 B） | M21S |
| `fb_probe_bytes` 初值 | 0（首个 IDR 后按 `vsi_y_sz` 计算） | 0（首个 IDR 后按 `vsi_y_sz` 计算） | 0 | 0 |
| `fbhash` detile 分支 | `detile=1`（M21S） | `detile=2`（M2CS） | `detile=10`（MTST） | detile=1 |
| vectors 最大 AU0 | 17,855 B | **40,465 B（含 610B SEI）** | 22,059 B | 2,824 B |

### 2.2 关键差异说明

#### (1) fbp（帧缓冲每槽页数）与预算

- 720p：`fbp=360` 页，10 个 FB 槽共 3600 页；`expect_y_sz_max = 1,474,560 B`。
- 1080p：`fbp=800` 页，**正好等于 `VCP_IDR_MAX_FB_PAGES=800` 上限**，10 个 FB 槽
  共 8000 页 + 16 页 BS = 8016 页（`VCP_IDR_MAX_PAGES`）。`expect_y_sz_min =
  3,110,400 B`（1920×1080×1.5），`expect_y_sz_max = 3,276,800 B`，只剩约 5% 余量。
- 这带来两个后果：
  1. 1080p H.264 的 fbp 没有上调空间，任何要求 >800 页的帧格式（例如 1080p
     10-bit 4:2:0 至少 1920×1080×3 = 6,220,800 B ≈ 1519 页；按 1088 对齐约 1530 页）
     **在当前 `VCP_IDR_MAX_FB_PAGES` / `VCP_IDR_MAX_PAGES` / IOMMU 布局下不可行**，
     不能靠改一个常量解决，需要单独改 FB 池与页表映射设计。
  2. 1080p 的 `vsi_y_sz` 可能是 `3,110,400`（理论 YUV 大小）或 `3,146,048`
     （`M2CSBytes` 容器大小，boot-1320 实测 `M2CS` raw=3,146,048），两者都 <= fbp
     字节数。用户态 `plan.raw_bytes` 必须与内核首次 IDR 后实际算出的
     `fb_probe_bytes` 对齐，不能写死成其中一个。
- `vcp_stream_read_frame_ioctl()` 的 `vis_b` 优先取 `fb_probe_bytes`，否则取
  `fb_pages_per_buf×4096`。1080p 每帧 `kalloc_data(vis_b)` + `FlushPoC` + `memcpy` +
  `copyout` 约 3.1 MB，是 720p（1.4 MB）的 2.2 倍，属于后续可观测的性能/内存风险点。

#### (2) big_bs 与 64 KiB AU/Extradata 上限

- 对 720p H.264、1080p H.264、720p HEVC Main10 均置 `big_bs=true`，
  `bs_pages = VCP_IDR_MAX_BS_PAGES = 16` 页，`bs_bytes = 65,536 B`。
- `VCPIOC_STREAM_SUBMIT.au_len`、`VCP_STREAM_EXT_MAX_BYTES` 都是 65,536 B。
  1080p IDR 实测 40,465 B（其中 IDR 本体 39,811 B），已经接近上限；真实高码率
  1080p MP4 的 IDR 很容易超过 64 KiB。设计必须保持**超限即拒绝（`EINVAL` /
  `VCP_ERR_BAD_ARG`），绝不截断**；若后续要支持高码率 1080p，只能把 BS 页数
  与 `VCP_STREAM_MAX_AU_BYTES` 一起提升，这同样是 ABI 变更并受 `VCP_IDR_MAX_PAGES`
  池预算约束（当前池已用满 16+8000=8016 页，无空余 BS 页）。

#### (3) expect_pic / expect_buf / width / height

- `vcp_idr_first_callback()` 对首个 IDR 的 VSI 强校验（约 L3031–L3053）：
  - `vsi_pic_w == expect_pic_w`；
  - `vsi_pic_h ∈ [expect_pic_h, expect_pic_h_max]`；
  - `vsi_buf_w ∈ [expect_buf_w, expect_buf_w_max]`、`vsi_buf_h ∈ [expect_buf_h, expect_buf_h_max]`；
  - `vsi_bitdepth == expect_bitdepth`；
  - `fcc_ok` / `sz_ok`；
  - `vsi_result`：H265 要求 `!= 0`，H264 要求 `== 0x23`；
  - `vsi_dpb ∈ [1, 9]`（multi_au 时）或 `== 9`（普通情况）。
- 1080p 的 `expect_pic_h=1080, max=1088`（允许 1088 编码高度但裁到 1080），
  `expect_buf_h=1080..1152`，`expect_buf_w=1920..1920`。这说明 1080p 解码器实际
  buffer 可能是 1920×1088（M2CS 实测）或 1920×1152（对齐后），plan 必须按
  `buf_w/buf_h` 与 `pic_w/pic_h` 分别处理裁剪，而不能假设 720p 式的
  `buf_h=736` 固定行数。
- 720p HEVC Main10：`expect_buf_w=1280..1344`、`expect_buf_h=720..768`、
  `expect_bitdepth=10`、`allow_any_fourcc=true`（MTST 输出 `vsi_y_sz + vsi_c_sz`
  上限为 fbp 字节数）。1080p HEVC 目前**没有任何 vectors**，其 `expect_*` 全部未知，
  必须在新增 vectors 实机取样后才能定，不能凭 720p 数据外推。

#### (4) bitdepth

- 720p H.264 / 1080p H.264 都是 8-bit，`expect_bitdepth=8`。
- 720p HEVC Main10 是 10-bit（`expect_bitdepth=10`，`allow_any_fourcc=true`），
  输出 `MTST`（10-bit 压缩 tiled），与 8-bit 的 `M21S`/`M2CS` 完全不同。
- 1080p HEVC 10-bit 受 fbp 800 页上限硬阻塞（见 2.2(1)）；1080p HEVC 8-bit
  理论最低 YUV 3,110,400 B = 760 页，勉强落在 800 页内，但需要新 vectors 验证
  firmware 是否支持、输出 fourcc 是 M21S / M2CS / MTST 中哪一种。

#### (5) M21S plan 与用户态 `hk_vt_plan_t`

`hakios_vt_bridge.c` 的 `k_fixtures[]` 已给出各格式的布局（目前被 plan 覆盖）：

| 格式 | pixfmt | layout | metal 路径 | rows | raw_bytes | fixture_cmd |
|---|---|---|---|---|---|---|
| H264 320×180 8 | `420v` | `M21S` | `M21S_TO_NV12` | 192 | 92,160 | `p2b-lat-320-cold` |
| H264 1280×720 8 | `420v` | `M21S` | `M21S_TO_NV12` | 736 | 1,413,120 | NULL（仅 STREAM） |
| H264 1920×1080 8 | `420v` | **`M2CS`** | **`M2CS_M21S_TO_NV12`** | 1088 | **3,146,048** | NULL（仅 STREAM） |
| HEVC 320×180 8 | `420v` | `M21S` | `M21S_TO_NV12` | 192 | 92,160 | NULL |
| HEVC 1280×720 10 | `x420` | **`MTST`** | **`MTST_TO_P010`** | 768 | 1,843,200 | NULL（仅 STREAM） |

问题点：

1. `hk_vt_plan_for_format()` 仅按 `codec/width/height/bitdepth` 匹配 `k_fixtures`；
   若 1080p 动态流实际输出与 fixture 不同的 `fourcc`（例如 M21S 而非 M2CS），
   纯静态 plan 会给出错误的 `layout/metal/rows/raw_bytes`。STREAM 模式必须由
   `VCPIOC_STREAM_OPEN_V2` 在返回前回填内核精确的
   `fourcc/pic_w/pic_h/buf_w/buf_h/raw_bytes`，桥接层在**创建 surface 之前**
   用它覆盖 plan（并在每帧 `READ_FRAME` 的元数据中复核），不能等到 surface
   已按静态 plan 分配后再“校准”；同时 `libvcpvt` 应按 fourcc 分派而不是盲信
   静态 plan。
2. `hk_vt_vt_create()` 按 `plan.raw_bytes` 分配 IOSurface，并把
   `cap = plan.raw_bytes` 交给 `hk_vt_decode_au()`；`hk_vt_decode_au()` 当前
   逻辑是校验 `got >= plan.raw_bytes`，而内核 `READ_FRAME` 返回的
   `got = vis_b`（首个 IDR 后内核必已设置 `fb_probe_bytes`，此时
   `vis_b = fb_probe_bytes`，boot-1320 实测 M2CS 为 3,146,048）。
   **因此 `plan.raw_bytes` 必须与内核实际返回的 `vis_b` 精确相等，不能取
   3,276,800（800×4096）之类的“保守上限”**：若 plan 取 3,276,800 而内核
   返回 3,146,048，则每帧都 `got < plan.raw_bytes`，必然触发
   `HK_VT_ERR_SHORT_FRAME`。正确做法：
   - `VCPIOC_STREAM_OPEN_V2` 在持久 open 内部完成 AU0（SPS/PPS/IDR）解码并
     通过 VSI 校验后，直接从 `gVcpCtx.p2a.vsi_*` 与 `gVcpCtx.fb_probe_bytes`
     回填精确的 `fourcc/pic_w/pic_h/buf_w/buf_h/raw_bytes`；这些字段成功时
     必须非零，拿不到就 fail-closed 返回错误，不能返回 0 留给后续猜；
   - `hk_vt_vt_create()` 调整顺序：**先 open_v2 获取精确元数据 → 用返回值
     设置 plan.raw_bytes/layout/pitch/rows → 再按该精确值分配并 attach
     IOSurface**；
   - 首个 `READ_FRAME` 通过扩展后的元数据出参（见 3.5）再核对
     `meta.bytes == plan.raw_bytes == got` 且 `meta.pic_w/h/buf_w/h/fourcc`
     与 plan 一致；任何不等立即 fail-closed 失效会话，不做放大、截断或
     静默改 buffer；
   - 旧 `STREAM_OPEN`/`STREAM_OPEN_EXT`（720p/320p）没有元数据出参，但其
     `plan.raw_bytes` 是已验证的精确值（720p=1,413,120、320p=92,160），同样
     在首帧用扩展后的 meta 做精确比对；若未来某格式需到首帧才知元数据，
     应先读入临时缓冲再创建 surface，不能先按上限分配。
3. `make_surface()` 对 `x420`（10-bit）与 raw layout 的 IOSurface 属性只是
   "能建就建、建不了退回 raw 1×raw_bytes"；MTST/P010 需要专门的单平面/双平面
   布局描述，否则 `IOSurfaceGetBaseAddress`/Metal 导入语义不一致。
4. `hk_vt_bridge.c` 的 `hk_vt_decode_au()` 调 `stream_read_frame()` 后只做
   `got >= plan.raw_bytes` 下界检查，且当前 `stream_read_frame` 回调签名
   `long (*)(void *ctx, uint8_t *dst, size_t cap)` **没有元数据出参**，
   `hk_vt_vcpdev_stream_read_frame()` 也只保留 `fb_index`，把
   `fourcc/pic_w/pic_h/buf_w/buf_h/bytes/fb_display` 全部丢弃；校准后应把
   检查改为精确相等并传递元数据（见 3.5 显式改动项）。`HK_VT_MAX_SURFACES=10`、
   `HK_VT_MAX_REORDER=3` 未随分辨率变化；1080p 单帧数据更大，但队列深度逻辑不变。

#### (6) `libvcpvt.m` detile 泛化

当前 `libvcpvt.m`（注入 `mediaserverd` 的 dylib）只有 **一个** `detile_m21s()`：

- 只接受目标像素格式 `420v` / `420f` 且 `PlaneCount==2`；
- 按 M21S 16×32 Y tile（512B / tile）+ 16×16 UV tile（256B / tile）展开；
- 输入尺寸由 `vcp_init_once()` 里 `g_pitch = (pl->raw_bytes / 3u * 2u) / pl->rows;`
  这个**启发式**推导。该式仅对未压缩 4:2:0 单平面 M21S 成立：
  - 720p：1,413,120/3×2/736 = 1280（碰巧正确）；
  - 1080p M2CS：3,146,048/3×2/1088 = **1927**（整数截断），且 M2CS 本身不是
    行主序 M21S，直接按 M21S 偏移读会解出乱码。
- `my_decode80()` 解复用段只把 NAL 类型 1 / 5 转 Annex-B，且首帧只允许
  `dim == 1280×720`，否则 `VCPVT: unsupported dims %dx%d` 直接返回 `-12911`。
- `build_ext()` 只用 `CMVideoFormatDescriptionGetH264ParameterSetAtIndex()` 取
  SPS/PPS，无法处理 HEVC 的 VPS/SPS/PPS（3 个参数集，HEVC 专用 API）。
- `g_extbuf[65536]` 与 `raw[262144]`：1080p 若 SPS(25B)+PPS(5B)+SEI(610B)+IDR(39811B)
  加上起始码约 40.5 KiB 尚可；但真实 1080p IDR 若 >65 KiB 会在 `build_ext` 处
  overflow 拒绝。
- 静态状态 `g_vcp_ready/g_vcp_failed` 使会话只能初始化一次；同 boot 重开受内核
  一次性冷门控限制（见风险）。

**泛化方向**：

1. 以 `READ_FRAME` 返回（或首帧格式描述）的 `fourcc` 作为唯一分派键，新增
   `detile_dispatch(raw, buf_w, buf_h, pic_w, pic_h, fourcc, dst)`：
   - `M21S`（0x5331324d）：保留现有 16×32/16×16 tile 公式，但输入尺寸改为内核
     回报的 `buf_w/buf_h/pic_w/pic_h`，不再用 `raw_bytes/3*2/rows` 反推 pitch；
     目标 `420v`/`420f`，按 `pic_w×pic_h` 裁剪输出（支持 1080p 下
     `buf_h=1088/1152 → pic_h=1080`）。
   - `M2CS`（0x5343324d，1080p H.264 实测输出，1920×1088 容器 3,146,048 B）：
     需要先做 M2CS 块解码再转 420v。可选两条路线：
     - CPU：把内核 `vcp_m2cs_expand_blk()` + `vcp_m2cs_comp()` 的块展开逻辑移植到
       用户态（内核侧只用于 CRC 诊断，`gM2csStrip[120×64]` 是 120 列 64B 条带），
       按 1920 宽展开 Y/UV 后再输出；优点是无需 Metal、mediaserverd 中可用；
       缺点是 CPU 开销大，需基准测试确认 1080p30 余量。
     - Metal：在 `mediaserverd` 内创建 MTLDevice 调 `HKEncodeM2CSToM21S` +
       `HKEncodeM21SToNV12`（已有 `avplay_vt_probe` 验证路径）；但要确认
       `mediaserverd` 有 GPU 访问权限与 Metal 可用性。
     建议 Phase 2 先做 CPU 正确性路径，性能不达标再评估 Metal。
   - `MTST`（0x5453544d，10-bit）：输出应是 `x420`（10-bit biplanar / P010）而
     非 420v；现有 `detile_m21s()` 会因格式检查直接返回 `-1`。需要新增
     `detile_mtst_to_p010()`（16×32 Y 640B / 16×16 UV 320B，16×4 子块 80B，
     LSB 2-bit 列主序 + MSB 8-bit → 左移 6 位成 P010），并处理 VT pool 的 10-bit
     像素格式与 HDR10 色彩/EDR 传递；这属于 Phase 3。
2. `build_ext()` 泛化：
   - H.264：SPS(7)+PPS(8)+[可选 SEI(6)]+首个 IDR(5)+后续 VCL(1/5)，保持现有
     720p fixture 字节一致时仍走旧 `stream-open-720` 分支（零回归）；
   - HEVC：`CMVideoFormatDescriptionGetHEVCParameterSetAtIndex()` 取 VPS/SPS/PPS
     （0/1/2），拼 Annex-B VPS+SPS+PPS+首个 IRAP(19/20/21)，后续 AU 只保留
     VCL NAL（type < 32，去掉 VPS/SPS/PPS/SEI/AUD），避免内核 0xc005 parser trap；
   - 大小检查：extradata <= 65536，AU <= 65536；超限记录日志并拒绝。
3. `my_decode80()`：
   - 去掉 `dim.width != 1280 || dim.height != 720` 硬拒绝，改为按 `fmt` 查询
     plan / 动态创建会话（1080p 应请求 1920×1080 8-bit H.264，HEVC 请求
     1280×720 10-bit / 待定 1080p HEVC 8-bit）；
   - HEVC 样本的 `CMBlockBuffer` 长度前缀解析按 2 字节 NAL 头判断 VCL/IRAP，
     不再用 `& 0x1f`（会把 HEVC 类型 32..40 误判成 H.264 的 0..8）；
   - `detile_dispatch` 返回目标像素格式后，VT pool 若给 `420v` 但源是 10-bit，
     则需要 `x420` pool 或显式拒绝（Phase 3 再决定 HDR10 策略）。

#### (7) AVPlayer / mediaserverd 的 1280×720 限制

当前 "AVPlayer 1280x720 限制" 并非 AVFoundation 框架本身限制，而是本移植链路里
多处**写死 720p** 叠加的结果：

1. `libvcpvt.m` `my_decode80()`：首帧 `CMVideoFormatDescriptionGetDimensions()`
   不是 1280×720 就返回 `-12911`（日志 `VCPVT: unsupported dims`）。
2. `libvcpvt.m` `vcp_init_once()`：`f.width=w, f.height=h` 随后
   `hk_vt_vt_create()` 会按 720p fixture 校验/打开；内核 `STREAM_OPEN` /
   `STREAM_OPEN_EXT` 也只放行 1280×720。
3. `libvcpvt.m` 只注册 `'avc1'`（`0x61766331`）一个 decoder，
   `VTRegisterVideoDecoderWithInfo('avc1', ...)`；`hvc1`/`hev1` 的 HEVC 轨道
   根本不会进入 VCP 注入 decoder。
4. `libvcpvt.m` 的 `detile_m21s()` 只支持 8-bit 420v/420f 双平面，且依赖
   `g_pitch=(raw/3*2)/rows` 的 720p 适配公式；1080p M2CS 会算错 pitch。
5. 探针 `avplay_vt_probe.m` 的 `CVPixelBufferCreate` 固定 1280×720 420v，
   `hk_vt_format_t` 固定 `{H264,1280,720,8,65536}`；`avf_vcp_probe.m` 同样固定
   1280×720；`avf_play_probe.m` 只统计 `1280×720` 输出。AVPlayer 本身与系统
   软件 VideoToolbox 在 boot-1396 已能在 720p 上 readyToPlay/播放 90 帧，但是
   探测脚本没有 1080p/HEVC 用例，也没有验证 mediaserverd 在 1080p 轨道下
   提供的 `CVPixelBufferPool` 尺寸/像素格式。
6. `mediaserverd` 运行在 uid 501（`mobile`），`/dev/hakios-vcp` 已从 0600 改为
   `root:501 0660`（boot-1397/1398），1080p 单帧 3 MB copyout 与 CPU detile
   对 mediaserverd 的延迟/锁持有时间影响需要实测。

结论：**AVPlayer 1080p/HEVC 需要同时改内核 ABI、`hakios_vt_bridge`、`libvcpvt`、
并新增 1080p/HEVC 测试 MP4 与探针；只改 `my_decode80` 尺寸检查不够。**

---

## 3. 下一阶段 ABI 扩展设计

### 3.1 兼容性原则

1. 现有 `VCPIOC_STREAM_OPEN`（0xC0285601）与 `VCPIOC_STREAM_OPEN_EXT`
   （0xC0385605，56B）**冻结不变**，保证 boot-1398 的 720p fixture/动态路径零回归。
2. 新能力使用**新 ioctl 号 + 新结构体**，旧用户态不识别时由
   `-ENOTTY/-EOPNOTSUPP` 回退到旧路径。
3. 新 ABI 只增加字段与格式白名单，不改变 `SUBMIT` / `READ_FRAME` / `CLOSE`
   的 56B/56B/32B 布局；会话标识仍为 `session_id==1`。
4. 所有新格式必须 express `codec/width/height/bitdepth` 与 extradata，内核
   严格校验后映射到内部的持久命令；任何未识别组合 fail-closed 返回
   `EOPNOTSUPP`，绝不回退到 fixture 冷路径。

### 3.2 提议的新 ABI：`VCPIOC_STREAM_OPEN_V2`

`struct hakios_vcp_stream_open_v2`（72 字节，建议编号 `VCPIOC_STREAM_OPEN_V2 =
0xC0485606`，dir=3, magic='V', size=72, nr=6；固定编码，不依赖 libc `_IOWR`）：

```c
#define HAKIOS_VCP_STREAM_OPEN_V2_ABI  1u

struct hakios_vcp_stream_open_v2 {
    uint32_t abi_version;    /* HAKIOS_VCP_STREAM_OPEN_V2_ABI */
    uint32_t codec;          /* HK_VCP_CODEC_H264=0, HK_VCP_CODEC_HEVC=1 */
    uint32_t width;          /* pic width: 1280/1920/320 ... */
    uint32_t height;         /* pic height: 720/1080/180 ... */
    uint32_t bitdepth;       /* 8 or 10 */
    uint32_t flags;          /* must be 0 */
    uint64_t extradata_ptr;  /* user VA: Annex-B parameter sets + first IRAP/AU */
    uint32_t extradata_len;  /* 12..65536 */
    uint32_t session_id;     /* out: 1 on success */
    uint32_t state;          /* out: HK_VCP_STREAM_STATE_* */
    int32_t  status;         /* out: 0 or negative VCP_ERR_* */
    uint32_t fourcc;         /* out: decoder output fourcc (from VSI) */
    uint32_t pic_w;          /* out */
    uint32_t pic_h;          /* out */
    uint32_t buf_w;          /* out */
    uint32_t buf_h;          /* out */
    uint32_t raw_bytes;      /* out: fb_probe_bytes / visible FB bytes */
};
_Static_assert(sizeof(struct hakios_vcp_stream_open_v2) == 72u, "open_v2 ABI size");
```

说明：

- 上述 `fourcc/pic_w/pic_h/buf_w/buf_h/raw_bytes` 是**精确元数据而非建议值**：
  持久 open（`stream-open-720` / `stream-open-1080` / HEVC 等）在内部已解码
  AU0 并完成 `vcp_idr_first_callback()` 的 VSI 校验，此时 `gVcpCtx.p2a.vsi_*`
  与 `fb_probe_bytes` 已就绪，内核必须在 open 返回前填充它们；若任一关键字段
  为 0 或越界，则本次 open 失败（`session_id=0`、`state=ERROR/CLOSED`、
  `status=负 VCP_ERR_*`），不得返回成功让用户态猜尺寸。之后每个
  `READ_FRAME` 返回的 `bytes/pic/buf/fourcc` 应与 open 值一致，并在桥接层
  做精确校验（元数据出参见 3.5）。
- 旧结构体 `hakios_vcp_stream_open_ext` 不扩展字段；旧 ioctl 仍只接受
  1280×720 8-bit H.264，避免旧调用方行为漂移。
- 也可以把 `open_v2` 的 `extradata` 拆成 VPS/SPS/PPS 独立指针，但单块 Annex-B
  更贴近现有 `vcp_stream_ext_validate` 与 firmware 投喂方式，也减少多次 copyin
  的 TOCTOU 面；保持单块 + 长度上限。

### 3.3 内核侧格式 profile 表（建议抽表，替换嵌套三元）

目前 `do_sps` 分支是 `if (do_1080) ... else if (do_hevc720_10b) ... else if
(do_720) ...` 的硬编码嵌套。建议新增只读表 `vcp_stream_profile_t`：

```c
struct vcp_stream_profile {
    const char *cmd;          /* "stream-open-720", "stream-open-1080", ... */
    uint32_t codec_id;        /* VCP_VDEC_CODEC_H264 / H265 */
    uint32_t width, height;   /* ABI 请求尺寸 */
    uint32_t bitdepth;        /* 8/10 */
    uint32_t fbp;             /* fb_pages_per_buf */
    uint32_t bs_pages;        /* 16 for big_bs */
    uint32_t need_d8_p;
    uint32_t sps_ipi_ms;      /* 4000 / 6000 */
    uint32_t pic_w, pic_h, pic_h_max;
    uint32_t buf_w, buf_w_max, buf_h, buf_h_max;
    uint32_t y_sz_min, y_sz_max;
    uint32_t bitdepth_expect;
    bool     allow_any_fourcc;
};
```

首批条目：

| profile | codec | w×h | bd | fbp | pic/buf 校验 | fourcc 规则 | 状态 |
|---|---|---|---|---|---|---|---|
| 720p H264 | H264 | 1280×720 | 8 | 360 | 1280 / 720..736 / 1280..1280 / 720..768 / y>=1,382,400 | M21S 或 M2CS 且 c_sz==0 | 既有，冻结 |
| 1080p H264 | H264 | 1920×1080 | 8 | 800 | 1920 / 1080..1088 / 1920..1920 / 1080..1152 / y>=3,110,400 | M21S 或 M2CS 且 c_sz==0 | Phase 1 新增 |
| HEVC 720p Main10 | H265 | 1280×720 | 10 | 720 | 1280 / 720..736 / 1280..1344 / 720..768 / y>=1,382,400 | allow_any_fourcc（MTST） | Phase 3 |
| HEVC 1080p 8-bit | H265 | 1920×1080 | 8 | 800 | 待新 vectors 确认 | 待确认（预计 M21S/M2CS） | Phase 4（先取证） |
| HEVC 1080p 10-bit | H265 | 1920×1080 | 10 | **无法容纳** | — | — | 阻塞：需改 FB 池/IOMMU 布局，不在本计划 |

内部命令建议命名为 `stream-open-1080`（H264 1080p）、
`stream-open-hevc-720-10b`（HEVC 720p10）、`stream-open-hevc-1080`
（HEVC 1080p 8-bit，待定），并统一：
- `do_persist_open_*` 进入链路，触发 `do_multi/do_disp/.../do_ube`；
- `keep_session=true`、`defer_halt=true`；
- `gVcpOpenExtActive` 存在时用扩展数据替换 AU0（对 720p H264 保留字节匹配
  fixture 的判断，见 3.4）；
- persistent 打开结束后显式清 `multi_au_count=0`（现有代码已做），保留
  `expect_*`、`fb_pages_per_buf`、`codec_id`、`allow_any_fourcc` 等状态供后续
  submit/read 使用；
- 关闭仍走 `vcp_stream_close_locked()`（`vcp_p2a_deinit_live` +
  `vcp_p1a_stop_persistent_cold`），失败时状态 `HK_VCP_STREAM_STATE_ERROR` 且
  `status` 不得吞掉 `deinit_rc/stop_rc`。

### 3.4 extradata 校验扩展

`vcp_stream_ext_validate()` 拆成 `vcp_stream_ext_validate_h264()` 与
`vcp_stream_ext_validate_hevc()`，共同约束：

1. `len ∈ [12, 65536]`；起始必须是 00 00 01 或 00 00 00 01；不得有尾部垃圾字节；
2. 每个 NAL 长度 > 0，总长不越界；
3. H.264：
   - 顺序：SPS(7) → PPS(8) → 可选 SEI(6)/AUD(9) → 首个 IDR(5) → 可选后续
     VCL(1/5)/SEI(6)；
   - 首个参数集之后（IDR 之前）最多一个 SPS/PPS；**IDR 之后禁止任何 SPS(7)/
     PPS(8)**（硬性防 0xc005 parser trap）；
   - 至少 1 个 IDR；禁止类型不属于 {1,5,6,7,8,9} 的 NAL。
   - 这样 1080p `vdec_1080p_au0` 的 `7,8,6,5` 顺序可通过；纯 720p
     `7,8,5` 同样通过，旧 720p 校验行为不变。
4. HEVC：
   - NAL 头 2 字节，`type = (b0 >> 1) & 0x3f`；
   - 顺序：VPS(32) → SPS(33) → PPS(34) → 可选 AUD(35)/SEI_PREFIX(39) →
     首个 IRAP(16..23，常见 19/20/21) → 可选 VCL(0..31)/SEI_SUFFIX(40)；
   - 首个 IRAP 之后**禁止 VPS/SPS/PPS**；至少 1 个 IRAP；禁止未知类型；
   - 与 `vdec_hevc_720p_hdr10_au0` 的 `32,33,34,39,39,20` 一致；
5. 校验失败的 `req->extradata` 不进入 `gVcpOpenExtBuf`，绝不以局部/半残数据
   启动 firmware；
6. `SUBMIT` 侧（可选加固，Phase 1 一并做）：非首 AU 若包含参数集 NAL
   （H264 7/8、HEVC 32/33/34）直接返回 `VCP_ERR_BAD_ARG`，不做截断——防止
   AVAssetReader/ffmpeg 把带内 SPS/PPS 重复塞进 AU 触发 0xc005。

另（并发与 TOCTOU 澄清）：
- `vcp_stream_open_ioctl_ext()` 的 `busy` 检查与 `gVcpOpenExtActive = true`
  置位都在**同一个 `gVcpLock` 临界区内**完成（约 L3013–L3026），因此两个并发
  `OPEN_EXT` 中第二个会观察到 `gVcpOpenExtActive` 已置位并直接收到 `EBUSY`，
  不会互相覆盖 extradata；`OPEN_EXT` 在解锁后调 `vcp_cdev_write()` 期间由
  `gVcpOpenExtActive` 本身作为忙标志保护。
- 真正的竞态窗口在旧的 `vcp_stream_open_ioctl()`：它在 `gVcpLock` 内检查
  `busy = gVcpCtx.persistent_open || gVcpOpenExtActive` 后**解锁**（约
  L3081–L3087），随后才调用 `vcp_cdev_write()`（约 L3094）。若另一线程在这个
  解锁窗口内进入 `OPEN_EXT`，后者会看到 `persistent_open==false` 且
  `gVcpOpenExtActive==false` 而通过检查并置位，两个 open 窗口重叠。
- v2 硬化应把“open 进行中”标志在锁内预留并覆盖整个 `vcp_cdev_write()` 窗口，
  让 `OPEN` / `OPEN_EXT` / `OPEN_V2` 共用同一串行门，并在所有错误/成功返回
  路径清除（与 worker-vcp 后续在 legacy/ext open 引入的
  `gVcpStreamOpenInProgress` 方向一致）；不要按“OPEN_EXT 互相丢 extradata”
  描述该问题。

### 3.5 用户态接口扩展

1. `hakios.mt6895_vcp_ioctl.h`（内核与 userland 两份必须保持逐字节一致）：
   增加 `VCPIOC_STREAM_OPEN_V2` 与 `struct hakios_vcp_stream_open_v2` 及
   `_Static_assert(sizeof == 72)`。
2. `hakios_vt_vcpdev.{h,c}`：
   - 新增 `hk_vt_vcpdev_stream_open_v2(ctx, codec, w, h, bitdepth, ext, ext_len, info_out)`，
     封装 72B ioctl，`info_out` 返回 `fourcc/pic_w/pic_h/buf_w/buf_h/raw_bytes`；
     旧 `stream_open_ext` 保留。
   - **显式签名扩展**：现有
     `long hk_vt_vcpdev_stream_read_frame(void *ctx, uint8_t *dst, size_t cap, uint32_t *fb_index)`
     把 `struct hakios_vcp_stream_read_frame` 中的
     `fourcc/pic_w/pic_h/buf_w/buf_h/bytes/fb_display` 丢弃，只保留 `fb_index`。
     改为增加 `hk_vt_frame_meta_t *meta` 出参（定义在双方共享头中：
     `{uint32_t bytes, fb_index, fb_display, fourcc, pic_w, pic_h, buf_w, buf_h}`），
     在 `ioctl` 返回前完整填给调用方；保留旧 4 参数兼容包装或在所有调用点
     同步更新。
3. `hakios_vt_bridge.{h,c}`：
   - `hk_vt_ops_t.stream_read_frame` 当前签名为
     `long (*)(void *ctx, uint8_t *dst, size_t cap)`，同样无元数据出参；必须扩展为
     `long (*)(void *ctx, uint8_t *dst, size_t cap, hk_vt_frame_meta_t *meta)`，
     并同步更新 `hakios_vt_bridge_vt.m` 的 `vcpdev_ops_stream_read_frame`
     适配器、`hk_vt_decode_au()` 调用点以及 `test_hakios_vt_bridge.c` 的 mock。
   - `hk_vt_format_t` 已含 `codec/width/height/bitdepth/extradata/extradata_len`，
     新增可选 `stream_open_v2` 回调到 `hk_vt_ops_t`（带 open 元数据出参）。
   - `hk_vt_plan_for_format()` 对 1080p H264 提供 `M2CS/M2CS_M21S_TO_NV12/1088`
     的静态元数据仅作 open 前的规划提示；**STREAM 会话必须以 `open_v2` 回调返回的
     精确 `raw_bytes/fourcc/pic/buf` 覆盖并校验 plan**（1080p M2CS 实测
     `raw_bytes=3,146,048`，必须与内核 `fb_probe_bytes` 精确相等；不得设为
     3,276,800 等上限）。若实际 `fourcc` 或尺寸与静态表不同，以 open_v2 返回值为准
     重建 plan/layout，不匹配即失败。HEVC 720p10 同理以 open_v2 返回的
     `MTST/x420/1,843,200` 为准。
   - **会话创建顺序调整**：`hk_vt_session_create()` 先调用 `stream_open_v2` 拿精确
     元数据并写入 plan，再由 `hk_vt_vt_create()` 用精确 `plan.raw_bytes` 分配并
     attach 10 个 IOSurface；不得先用 800×4096 上限分配后再缩。
   - `hk_vt_decode_au()` 改为精确校验：
     `got == meta.bytes == plan.raw_bytes` 且 `meta.bytes <= surface cap`，
     `meta.pic_w/h/buf_w/h/fourcc` 与 plan 一致；**首帧后对 surface cap 与 plan 做
     重校验**（`x->cap >= meta.bytes`，且精确字节数与 plan 一致），任何不匹配立即
     `vt_error()` + `hk_vt_session_invalidate()` fail-closed，不做静默重分配或
     接受 `got > plan.raw_bytes`。旧接口回退路径（无 open 元数据）同样在首帧用
     扩展后的 meta 校验 plan.raw_bytes 是否精确一致。
   - `hk_vt_session_create()` 优先对需要动态格式的请求调 `stream_open_v2`，
     收到 `-EOPNOTSUPP/-ENOTTY` 时回退旧 `stream_open_ext/stream_open`。
4. `libvcpvt.m`：按 2.2(6)/(7) 泛化；保留 720p fixture 字节匹配分支，
   其余走 v2 动态 open；新增 1080p/HEVC 日志字段（fourcc/dims/bytes）。
5. 探针与测试：
   - 新增 `vcp_stream_1080_probe.c`（open_v2 1920×1080，校验 open 返回的
     `fourcc/pic/buf/raw_bytes` 后提交 4 帧，校验 READ_FRAME 元数据与 CRC）；
   - 新增 1080p H.264 High Profile MP4（x264 High、level 4.0、无 B 帧或小 DPB，
     控制单 AU <= 64 KiB），以及 720p HEVC Main10 MP4；
   - 主机单测 `test_hakios_vt_bridge.c` 增加 1080p/HEVC plan、open_v2 回退、
     `READ_FRAME` 元数据透传、`meta.bytes` 与 `plan.raw_bytes`/surface cap
     不一致时 fail-closed 的用例（并更新 mock `stream_read_frame` 新签名）；
     新增 extradata 校验器主机单测（覆盖
     `vdec_1080p_au0` / `vdec_hevc_720p_hdr10_au0` / 非法内联 SPS/PPS / 截断 NAL
     / HEVC 2 字节头）。

---

## 4. 分期实施步骤（每期均可在 fastboot 限制下离线推进）

> 约束：在真机仍处于 fastboot 且禁止刷写/重启/引导切换期间，只做**离线代码与
> 主机测试**；需要真机的步骤明确标注"待真机窗口"，不在当前阶段执行。

### Phase 0：设计冻结（本期，仅本文件）

- 产出：本设计文档；确认 ABI 编号、结构体布局、profile 表与校验规则。
- 自检：文档评审；不修改任何代码、设备或构建树。
- 回滚：无代码改动。

### Phase 1：内核 ABI + 1080p H.264 持久 STREAM（离线）

改动范围（后续单独任务执行，当前未动）：
- `hakios.mt6895_vcp_ioctl.h`（两份副本同步）：新增 OPEN_V2 结构体/ioctl。
- `hakios.mt6895_vcp.c`：
  1. 抽 `vcp_stream_profile_t` 表，`do_1080` 系列接入 `stream-open-1080` 持久入口，
     保留原 `p2b-lat-1080-cold` 冷 fixture 行为不变；`stream-open-720` 语义完全
     不变（720p fixture 与 OPEN_EXT 走原分支）。
  2. 实现 `vcp_stream_open_ioctl_v2()`：白名单第一版仅放行
     `{H264, 1920,1080, 8}`（后续 Phase 3/4 再追加），严格校验参数与
     `extradata`，内部调用 `vcp_cdev_write("stream-open-1080")` 并回填
     `session_id/state/status`，同时从 `gVcpCtx.p2a.vsi_*` 与
     `gVcpCtx.fb_probe_bytes` 读取并回填精确的
     `fourcc/pic_w/pic_h/buf_w/buf_h/raw_bytes`；任一必需字段缺失则
     fail-closed 返回错误，不返回全 0 成功。
  3. `vcp_stream_ext_validate` 拆分 H264/HEVC（HEVC 校验器先落地并被 Phase 1
     的单测覆盖，但 ioctl 白名单暂不放行 HEVC，避免误触 firmware）；校验器
     同时支持 3B/4B 起始码。
  4. `SUBMIT` 拒绝带内参数集 NAL（可选但建议）。
  5. 串行化 open 窗口：在锁内预留“open 进行中”标志覆盖整个
     `vcp_cdev_write()` 调用，修复 legacy `vcp_stream_open_ioctl()` 解锁后到
     write 前的 TOCTOU 窗口（OPEN_EXT 自身 busy 检查与置位已在同一临界区）。
- `tree/userland/src/hakios.mt6895_vcp_ioctl.h`：同步 ABI。
- 离线门禁：
  - 主机单测：extradata 校验器覆盖 `vdec_1080p_au0`、`vdec_hevc_720p_hdr10_au0`、
    内联 SPS/PPS 拒绝、SEI 允许、截断拒绝；profile 表/ioctl 尺寸静态断言；
  - `test_hakios_vt_bridge` PASS；
  - 既有 `run_all_staging_tests.sh` 47/47 保持 PASS；
  - 编译器跨平台检查（host cc `-std=c11 -Wall -Wextra -Werror` 对头文件与校验函数）。
- 真机验证（待真机窗口）：boot-1398 或下一 boot 上先跑 720p fixture 回归（`test720_b2.mp4`
  走 fixture 分支），再跑 `vcp_stream_1080_probe`：确认 `readf fourcc=0x5343324d
  pic=1920x1080 buf=1920x1088 bytes=3,146,048`（或内核 `fb_probe_bytes` 实报值）
  且 4 帧 CRC 与 boot-1320 记录 `cfcc130e/2608b214/4532b37f/61f9ed87` 一致，
  close 返回 `deinit=0 stop=0`。

### Phase 2：用户态桥接 + `libvcpvt` 1080p H.264（离线为主，真机窗口验收）

- `hakios_vt_vcpdev.{h,c}`：open_v2 封装 + `stream_read_frame` 增加
  `hk_vt_frame_meta_t *meta` 出参并完整回填 `bytes/fb_index/fb_display/fourcc/
  pic_w/pic_h/buf_w/buf_h`。
- `hakios_vt_bridge.{h,c}`：
  - `hk_vt_ops_t.stream_read_frame` 扩展为新签名（带 meta 出参），同步更新
    `hakios_vt_bridge_vt.m` 适配器与 `test_hakios_vt_bridge.c` mock；
  - 会话创建顺序：open_v2 返回精确 `raw_bytes/fourcc/pic/buf` → 写入/校验
    plan（`raw_bytes` 必须与内核 `fb_probe_bytes` 精确一致，**不使用上限值**）
    → 按该精确值分配并 attach IOSurface；
  - 首帧及每帧用 meta 重校验 `got == meta.bytes == plan.raw_bytes`、
    `surface cap >= meta.bytes` 与 `pic/buf/fourcc` 一致，不匹配 fail-closed
    失效会话；
  - 新增 `stream_open_v2` 回调与旧接口回退链（旧接口回退时同样做首帧 meta
    精确校验）。
- `libvcpvt.m`：
  - 移除首帧 1280×720 硬拒绝，改为按 `CMVideoFormatDescriptionGetDimensions`
    与 `CMVideoFormatDescriptionGetH264ParameterSetAtIndex` 动态构造 format；
  - `build_ext()` 允许 H264 SEI（NAL 6）在 SPS/PPS 与 IDR 之间，保留参数集剥离；
  - 新增 `detile_dispatch()`：`M21S` 按内核回报的 `buf_w/buf_h/pic_w/pic_h` 泛化；
    `M2CS` 先实现 CPU 版 `vcp_m2cs_expand_blk` 展开 → 420v 输出（性能不达标时
    再评估 mediaserverd 内 Metal `M2CS→M21S→NV12`）；
  - **AVPlayer 1280×720 限制解除点**：`my_decode80` 接受 1920×1080、去掉
    `1280×720` 拒绝、`avplay_vt_probe` 的 CVPixelBuffer 尺寸按 track/format 动态
    创建（不再硬编码 1280×720）、`avf_vcp_probe` 的 `hk_vt_format_t` 按 track
    尺寸填写、`avf_play_probe` 统计 1920×1080；`vcpvt.log` 增加
    `fourcc/dims/bytes` 字段。
- 离线门禁：`test_hakios_vt_bridge` 新用例 PASS；`libvcpvt.m` 主机可编译部分
  （用 stub 头做语法/逻辑单测或至少 `clang -fsyntax-only` 交叉检查，以现有构建
  方式为准）；旧 720p `test720_b2.mp4` 的 fixture 分支逻辑保持字节不变。
- 真机验证（待真机窗口）：boot 上先 720p `test720_b2.mp4` 回归（应继续
  `dec#1..dec#90 rc=0 good=90 emit=90`），再播 1080p H.264 MP4，确认
  `vcpvt.log` 出现 `create dyn 1920x1080`、`fourcc=0x5343324d`、`good=emit=帧数`，
  `avplay_vt_probe` 输出 1920×1080 帧；若失败回退 boot-1398/1397。

### Phase 3：HEVC 720p Main10 持久 STREAM + P010/HDR10（离线先行，真机高风险）

- 内核：profile 表加入 `{H265,1280,720,10}`，内部命令
  `stream-open-hevc-720-10b`，`allow_any_fourcc=true`、`fbp=720`、timeout 6000；
  HEVC extradata 校验接入 OPEN_V2；保留 `p2b-lat-hevc-720-10b-cold` 现状。
- 用户态：
  - `build_ext` 走 `CMVideoFormatDescriptionGetHEVCParameterSetAtIndex`；
  - `my_decode80` 按 2 字节 NAL 头过滤 VCL（只保留 type<32，滤掉 32/33/34/39）；
  - `detile_dispatch` 增加 `MTST→P010`；
  - `libvcpvt` 注册 `hvc1`/`hev1` decoder（需先探明 HakiOS 上 HEVC 软件的
    decoder 名称/工厂/ vtable 偏移，参考现有 `VCPHEVC.videocodec` 可 dlopen 的
    线索，但不得假设 H264SW 的 `-0xffc0`/`+0xfee4` 偏移通用）；
  - VT pool 像素格式若为 420v 8-bit，10-bit 源需要 `x420` pool 或先降位输出
    （HDR10 完整链路建议保留 P010 + 色彩/EDR 附件，先做连通性再做 HDR）。
- 离线门禁：HEVC 校验/分派单测；bridge plan 测试；`libvcpvt` 编译检查。
- 真机验证（待真机窗口，单独安排）：由于历史 `p2b-lat-hevc-720-10b-cold`
  曾稳定 QUARANTINED，首次验证只做单会话 `stream-open-hevc-720-10b` + 4 帧
  `READ_FRAME`（核对 `fourcc=0x5453544d pic=1280x720 buf=1280x768 bytes=1,843,200`
  与 boot-1320 的 P010 CRC `c2b4b15c`），不直接接入 AVPlayer；会话结束立即
  `close` 检查 `deinit/stop` 与 `vcpctl status` 状态，出现 QUARANTINED 即停止
  并回退镜像。

### Phase 4：1080p HEVC（先取证，后决定是否支持）

- 1080p HEVC 8-bit：
  - 先离线准备 x265 1920×1080 8-bit（Main profile）4 帧 Annex-B vectors，
    新增 `vdec_hevc_1080p_8.h` 与冷 fixture 探针，真机取样确认 firmware 是否
    支持、实际 `pic_w/h`、`buf_w/h`、`y_sz`、fourcc（预计可能 M21S 或 M2CS）；
  - 若实测 `y_sz <= 800×4096` 且 fourcc 为 M21S/M2CS，再把
    `{H265,1920,1080,8, fbp=800}` 加入 profile 表与 OPEN_V2 白名单；
  - 若输出 MTST/双平面或超过 800 页，则 fail-closed 不支持，不扩大本计划范围。
- 1080p HEVC 10-bit：**明确阻塞**——10-bit 4:2:0 1080p 至少 6,220,800 B ≈ 1519 页，
  超出 `VCP_IDR_MAX_FB_PAGES=800` 与 `VCP_IDR_MAX_PAGES=8016`；需要单独重设计
  FB 池/IOMMU 页表（可能扩大 `gIdrPas[]`、`VCP_IDR_MAX_PAGES`、L2 映射与内存
  占用），属于独立任务，本计划只记录限制并保持 fail-closed。

### Phase 5：性能与加固（可选）

- `vcp_stream_read_frame_ioctl()` 每帧 3 MB `kalloc_data` + copyout 的开销评估；
  可评估共享页/mmap 或复用 bounce buffer（需独立安全评审，禁止暴露物理地址）。
- 一次性冷门控（`READY_SEEN_AND_STOPPED_COLD err=-6`）在 close 后不重置的问题：
  若下一 boot 只有一次会话窗口，需要验证 1080p/HEVC 每 boot 只能测一次；是否
  允许 close 后重置 `p1a2_attempted/vde_pwr.attempted` 需要单独评估 hyp/冷启动
  一次性约束，本计划不擅自修改。

---

## 5. 风险清单与缓解

| 风险 | 触发条件 | 影响 | 缓解 |
|---|---|---|---|
| firmware `0xc005` parser trap | 内联 SPS/PPS 进入非首 AU；extradata 顺序错误/截断；HEVC 参数集未剥离 | 会话永久坏掉，同 boot 无法恢复，需要冷重启 | 严格 H264/HEVC 校验；`SUBMIT` 拒绝参数集；`libvcpvt` 只提交 VCL；失败 fail-closed |
| 720p 既有链路回归 | 改动 `stream-open-720`/fixture 分支/plan | boot-1398 已验证的 AVPlayer 90 帧或 fixture 播放失败 | 旧 ioctl/结构体冻结；720p fixture 字节匹配优先；每期先跑 720p 回归 |
| 1080p fbp 顶格 800 页 | 实际 `vsi_y_sz` 或对齐超过 3,276,800 B；10-bit 1080p | `VCP_ERR_BAD_PAYLOAD` 或缓冲溢出风险 | 不改上限硬塞；超限直接拒绝；10-bit 1080p 明确不支持 |
| `plan.raw_bytes` 与内核 `vis_b` 不一致 | 1080p `fb_probe_bytes` 为 3,110,400 / 3,146,048 / 3,276,800 之一，而 plan 取错或取上限 | `EOVERFLOW` / `SHORT_FRAME`，AVPlayer 无帧 | open_v2 回填精确 `raw_bytes` 并据此建 surface；每帧精确核对 `got == meta.bytes == plan.raw_bytes`；不匹配 fail-closed |
| M2CS detile 性能/正确性 | CPU 移植 `vcp_m2cs_expand_blk` 有误或太慢 | 花屏或 1080p30 掉帧 | 先用 boot-1320 已知 CRC 用例做主机/真机逐帧比对；不达标再切 Metal |
| HEVC 冷路径 QUARANTINED | 首次 boot 实测 `stream-open-hevc-720-10b` 时 firmware 超时/状态异常 | VCP 状态 QUARANTINED，`err=-15`，后续不可用 | Phase 3 单独真机窗口、单会话、先 4 帧探针；失败立即停止并回退 boot-1398/1397 |
| 同 boot 二次打开失败 | close 后 `READY_SEEN_AND_STOPPED_COLD`，`p1a2_attempted` 未重置 | 同 boot 只能做一次 STREAM 验证 | 验证脚本把每次 open 放在独立 boot；文档明确记录；不擅自绕过一次性门控 |
| open 窗口竞态 | 旧 `STREAM_OPEN` 在解锁后调 `vcp_cdev_write()` 的窗口内与 `OPEN_EXT/OPEN_V2` 并发 | 两个 open 流程重叠，状态/会话竞争（OPEN_EXT 之间已有 `gVcpOpenExtActive` 保护，第二个会 `EBUSY`） | 新增覆盖整个 open 窗口的锁内 in-progress 门，OPEN/OPEN_EXT/OPEN_V2 共用，所有返回路径清理 |
| 大 AU 超 64 KiB | 高码率 1080p IDR > 65536 B | 提交被拒绝（不截断） | 测试流控制 <=64 KiB；真实高码率需求走 BS 页/ABI 独立扩容任务 |
| `mediaserverd` CPU 压力 | 1080p 3 MB copyout + CPU M2CS 展开 | 播放卡顿/掉帧 | 先测 1080p30 余量；必要时评估 Metal 路径与共享缓冲 |
| HEVC AVPlayer 注入失败 | `hvc1` decoder 工厂/vtable 偏移与 H264SW 不同 | HEVC 轨道仍走软件或不播放 | 先做独立探针确认 `VCPHEVC.videocodec` 符号与 vtable，再注册；失败保持仅 H264 |
| 设备安全边界 | 任何本任务外操作 | 违反 fastboot 禁写红线 | 本计划全程离线；真机步骤全部标注"待真机窗口"，不包含刷写/重启命令 |

---

## 6. 回滚方案

1. **文档阶段（当前）**：只新增 `docs/VCP_1080P_HEVC_PLAN.md`，无代码/镜像/设备
   改动；回滚即删除该文档。
2. **代码阶段（Phase 1/2/3/4 各自独立 commit）**：
   - ABI 完全增量：旧 `VCPIOC_STREAM_OPEN/EXT` 与 720p fixture 路径不动；回退单一
     commit 即可恢复 boot-1398 行为。
   - 内核/用户态改动分 commit：内核 ABI、bridge/libvcpvt、探针与文档可分别 revert；
     任一阶段失败无需回滚已验证的 720p 子集。
3. **镜像回滚（仅在重新获准真机窗口后由对应任务执行，本计划不执行）**：
   - 已验证基线：boot-1398（`boot-1398.img` sha256
     `7a1d47ace998914c5d9e4171ffd821433915d3860ea8c93fa0629f10da78724d`，
     kernel-1398 sha256 `011e8d48a6745cc6300d983bda0d90ad6be589327acdd2d0095461c99ff90011`，
     root-1364 sha256 `9342b33d60848d25e3a27f280a82715f15b8ce33b85e9ba8f758dddeaa1235f0`）；
   - 若 boot-1398 出现回归，回退 boot-1397；最终回收路径仍是 fastboot 刷回原厂
     `boot_a` 并校验 SHA-256
     `a02030232fe1080d6345f1ff5f1552ca2b773f747fa2d2c86133b9f3adad99a8`（与既有
     硬件安全红线一致）。
4. **功能级 fail-closed**：1080p/HEVC 任一格式实测不符预期时，OPEN_V2 返回
   `EOPNOTSUPP/EINVAL`，`libvcpvt` 保持旧 720p 路径；不把未知 fourcc 送入 detile，
   不把未验证的 profile 暴露给用户态。

---

## 7. 验收/自检清单

- [ ] 本文件仅新增于 `docs/VCP_1080P_HEVC_PLAN.md`，未触碰
      `tree/mtk`、`tree/userland`、`.hive`、`/home/lizi/IOS`。
- [ ] 差异表覆盖 fbp / big_bs / expect_pic / width / height / bitdepth /
      M21S plan / libvcpvt detile 泛化 / AVPlayer 1280×720 限制。
- [ ] 明确分期步骤、离线门禁、真机前提前提、风险与回滚。
- [ ] 后续每期代码改动需另立任务并遵守 owned_paths 与真机验证红线；本设计不
      包含任何设备命令。