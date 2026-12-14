#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/../.."
D=${VDEC_OUT:-$PWD/logs/ufs-apfs-fstree-root-736/build/vdec-1209}
mkdir -p "$D"
ndk=${NDK_BIN:-$HOME/.local/opt/android-sdk/ndk/27.2.12479018/toolchains/llvm/prebuilt/linux-x86_64}
"$ndk/bin/aarch64-linux-android31-clang" -O2 -Wall -Werror tools/tests/xaga-vdec.c -o "$D/capture"
xaga_adb(){ adb -s GAJZ4HIN99AQ69Y9 "$@"; }
test "$(xaga_adb shell getprop ro.product.device | tr -d '\r')" = xaga
test "$(xaga_adb shell cat /sys/class/video4linux/video2/name | tr -d '\r')" = mtk-vcodec-dec
out=$(mktemp -d "$D/run-XXXXXX")
echo "$out"
T=/data/local/tmp/hk_frame_${out##*-}
xaga_adb shell "mkdir $T"
trap 'xaga_adb shell "cd $T && rm -f capture frame.h264 frame.raw && cd .. && rmdir $T"' EXIT
xaga_adb push "$D/capture" "$T/capture"
xaga_adb push "${1:-$D/../vdec-1197/frame.h264}" "$T/frame.h264"
w=${2:-64}
h=${3:-64}
[[ "$w" =~ ^[0-9]+$ && "$h" =~ ^[0-9]+$ ]]
xaga_adb shell "su -c 'cd $T && timeout 15 ./capture frame.h264 $w $h'" |tee "$out/result.log"
grep -Fxq captured "$out/result.log"
xaga_adb pull "$T/frame.raw" "$out/frame.raw"
