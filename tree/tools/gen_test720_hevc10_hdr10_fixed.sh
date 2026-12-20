#!/usr/bin/env bash
# Regenerate a VCP-friendly copy of test720_hevc10_hdr10.mp4 (90f/30fps/3s,
# 1280x720 Main10 HDR10, open-GOP B-frames) from the decoded source frames.
# The original file's POC32 slice makes the MT6895 VCP firmware time out at
# START_ACK; a re-encode with the same x265 build215 ultrafast options decodes
# 90/90 AUs with rc=0 on boot-1447.
#
# Usage: tree/tools/gen_test720_hevc10_hdr10_fixed.sh <input.mp4> [output.mp4]
set -euo pipefail
IN="${1:?usage: $0 <input.mp4> [output.mp4]}"
OUT="${2:-/tmp/test720_hevc10_hdr10_fixed.mp4}"
TMPYUV="${OUT}.yuv.$$"
trap 'rm -f -- "$TMPYUV"' EXIT

ffmpeg -hide_banner -v error -y -i "$IN" -pix_fmt yuv420p10le -f rawvideo "$TMPYUV"
ffmpeg -hide_banner -v error -y \
  -f rawvideo -pix_fmt yuv420p10le -s 1280x720 -r 30 -i "$TMPYUV" \
  -c:v libx265 -preset ultrafast -crf 28 -tag:v hvc1 \
  -x265-params "log-level=2:open-gop=1:keyint=30:min-keyint=30:scenecut=0:bframes=3:b-adapt=0:b-pyramid=1:ref=1:rc-lookahead=5:lookahead-slices=4:aq-mode=1:aq-strength=0:no-weightp:no-weightb:no-sao:no-signhide:no-tskip:no-amp:no-rect:max-merge=2:strong-intra-smoothing=1:temporal-mvp=1:ctu=32:min-cu-size=16:max-tu-size=32:tu-inter-depth=1:tu-intra-depth=1:deblock=0,0:repeat-headers=1:colorprim=bt2020:transfer=smpte2084:colormatrix=bt2020nc:range=limited:hdr10=1:master-display=G(13250,34500)B(7500,3000)R(34000,16000)WP(15635,16450)L(10000000,1):max-cll=1000,400" \
  -color_range tv -colorspace bt2020nc -color_primaries bt2020 -color_trc smpte2084 \
  "$OUT"
ffprobe -v error -select_streams v:0 -count_frames \
  -show_entries stream=codec_name,profile,width,height,pix_fmt,r_frame_rate,nb_read_frames,has_b_frames \
  -of default=nw=1 "$OUT"
