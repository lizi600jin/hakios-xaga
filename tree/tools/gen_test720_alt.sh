#!/usr/bin/env bash
# 生成非 fixture 的 720p 测试片 test720_alt.mp4（供 boot-1398 VCP 动态 SPS/PPS 验证使用）。
#
# 目标：1280x720、8-bit H.264、yuv420p、30fps、90 帧（3 秒）、mp4 (avc1)，
# 且 SPS/PPS 与 tree/userland/src/libvcpvt.m 内置的 720p baseline fixture 头
# (4B start code + SPS 23B 0x67 0x42 0xc0 0x1f ... 0x0c 0xa8
#  + 4B start code + PPS 5B 0x68 0xce 0x09 0x2c 0x80 = 36B) 不同，
# 这样 libvcpvt 才会走 STREAM_OPEN_EXT 动态 extradata（日志出现
# `VCPVT: create dyn 1280x720`）。这里保持 Constrained Baseline，只把 level 提到 4.0，
# 让 SPS 的 level_idc 从 0x1f 变为 0x28，尽量贴近已验证的 baseline 链路。
#
# 用法: tree/tools/gen_test720_alt.sh [输出路径，默认 /tmp/test720_alt.mp4]
# 依赖: ffmpeg(含 libx264)、ffprobe、python3。纯本地离线执行，不接触设备。

set -euo pipefail

OUT="${1:-/tmp/test720_alt.mp4}"
FFMPEG="${FFMPEG:-ffmpeg}"
FFPROBE="${FFPROBE:-ffprobe}"
PYTHON="${PYTHON:-python3}"

W=1280
H=720
FPS=30
FRAMES=90

for bin in "$FFMPEG" "$FFPROBE" "$PYTHON"; do
	if ! command -v "$bin" >/dev/null 2>&1; then
		echo "错误: 缺少命令 $bin" >&2
		exit 1
	fi
done

out_dir=$(dirname -- "$OUT")
mkdir -p -- "$out_dir"
tmp="${OUT}.tmp.$$.mp4"
trap 'rm -f -- "$tmp"' EXIT

"$FFMPEG" -hide_banner -loglevel error -y \
	-f lavfi -i "testsrc2=size=${W}x${H}:rate=${FPS}:duration=3" \
	-frames:v "$FRAMES" -an \
	-c:v libx264 -preset veryfast -profile:v baseline -level:v 4.0 \
	-pix_fmt yuv420p -b:v 2500k -g 30 -keyint_min 30 -sc_threshold 0 -bf 0 \
	-tag:v avc1 -movflags +faststart \
	-fflags +bitexact -flags:v +bitexact \
	"$tmp"

"$PYTHON" - "$tmp" "$FFMPEG" "$FFPROBE" <<'PY'
import hashlib
import subprocess
import sys

path, ffmpeg, ffprobe = sys.argv[1:4]

# libvcpvt.m g_fix_hdr: 4B start code + SPS(23B) + 4B start code + PPS(5B) = 36 B
# 生成流为 SPS(23B, 6742c028...) + PPS(4B, 68ce3c80)；首个 VCL NAL 为 IDR(5)，
# 可选 SEI(6) 会被 libvcpvt 的 AU 提取循环忽略，不影响动态分支判定。
FIX_HDR = bytes([
    0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xc0, 0x1f, 0xda, 0x01, 0x40, 0x16,
    0xec, 0x04, 0x40, 0x00, 0x00, 0x03, 0x00, 0x40, 0x00, 0x00, 0x0f, 0x03,
    0xc6, 0x0c, 0xa8, 0x00, 0x00, 0x00, 0x01, 0x68, 0xce, 0x09, 0x2c, 0x80,
])

meta_out = subprocess.check_output([
    ffprobe, "-v", "error", "-select_streams", "v:0",
    "-show_entries",
    "stream=codec_name,profile,level,width,height,pix_fmt,r_frame_rate,"
    "nb_frames,codec_tag_string,duration",
    "-of", "default=nw=1", path,
], text=True)
meta = {}
for line in meta_out.splitlines():
    if "=" in line:
        k, v = line.split("=", 1)
        meta[k] = v
print("ffprobe:", " ".join(f"{k}={meta[k]}" for k in sorted(meta)))

checks = [
    (meta.get("codec_name") == "h264", "codec_name=h264"),
    (meta.get("width") == "1280", "width=1280"),
    (meta.get("height") == "720", "height=720"),
    (meta.get("pix_fmt") == "yuv420p", "pix_fmt=yuv420p"),
    (meta.get("nb_frames") == "90", "nb_frames=90"),
    (meta.get("codec_tag_string") == "avc1", "codec_tag=avc1"),
    ("baseline" in meta.get("profile", "").lower(), "baseline profile"),
]
for ok, msg in checks:
    if not ok:
        raise SystemExit(f"校验失败: {msg} (meta={meta})")

# 完整解码一遍确认码流可解
subprocess.check_call([ffmpeg, "-v", "error", "-i", path,
                       "-f", "null", "-"])

# 抽 Annex-B 流，解析 SPS/PPS 与首个 VCL NAL
data = subprocess.check_output([
    ffmpeg, "-v", "error", "-i", path, "-c", "copy",
    "-bsf:v", "h264_mp4toannexb", "-f", "h264", "-",
])
nals = []
i, n = 0, len(data)
while i < n - 2:
    if data[i:i + 4] == b"\x00\x00\x00\x01":
        sc, j = 4, i + 4
    elif data[i:i + 3] == b"\x00\x00\x01":
        sc, j = 3, i + 3
    else:
        i += 1
        continue
    while j < n - 2:
        if data[j:j + 4] == b"\x00\x00\x00\x01" or data[j:j + 3] == b"\x00\x00\x01":
            break
        j += 1
    else:
        j = n
    nals.append(data[i + sc:j])
    i = j

sps = next((x for x in nals if x and (x[0] & 0x1f) == 7), None)
pps = next((x for x in nals if x and (x[0] & 0x1f) == 8), None)
first_vcl = next((x for x in nals if x and (x[0] & 0x1f) in (1, 5)), None)
if not sps or not pps:
    raise SystemExit("校验失败: 码流缺少 SPS/PPS")
if not first_vcl or (first_vcl[0] & 0x1f) != 5:
    raise SystemExit("校验失败: 首个 VCL NAL 不是 IDR (5)，libvcpvt 会等待首个 IDR")

# 模拟 libvcpvt.m 的 g_extbuf 前缀：00000001+SPS+00000001+PPS+00000001+首个 AU 的 IDR
ext_prefix = (b"\x00\x00\x00\x01" + sps + b"\x00\x00\x00\x01" + pps +
              b"\x00\x00\x00\x01" + first_vcl)
if len(ext_prefix) < 36:
    raise SystemExit(f"校验失败: SPS/PPS/AU 前缀过短 {len(ext_prefix)} B")
if ext_prefix[:36] == FIX_HDR:
    raise SystemExit("校验失败: 生成的 SPS/PPS 与内置 fixture 完全相同，无法触发 create dyn")
if not ext_prefix.startswith(b"\x00\x00\x00\x01\x67"):
    raise SystemExit("校验失败: SPS Annex-B 排列异常")

h = hashlib.sha256(sps + pps).hexdigest()
print(f"GENERATED_OK sps={len(sps)}B pps={len(pps)}B "
      f"sps_pps_sha256={h[:16]} fixture_diff=YES")
print("alt ext_prefix[0:12] =", ext_prefix[:12].hex(" "))
print("fix hdr[0:12]        =", FIX_HDR[:12].hex(" "))
PY

mv -f -- "$tmp" "$OUT"
trap - EXIT
size=$(wc -c < "$OUT" | tr -d ' ')
echo "生成完成: $OUT (${size} B)"
if command -v sha256sum >/dev/null 2>&1; then
	echo "sha256: $(sha256sum "$OUT" | awk '{print $1}')"
fi
echo "下一步（不接触当前设备）:"
echo "  python3 tree/tools/hive_verify_vcp_dyn.py --dry-run"
echo "  boot-1398 真机启动后再运行: python3 tree/tools/hive_verify_vcp_dyn.py --execute --confirm-boot-1398"