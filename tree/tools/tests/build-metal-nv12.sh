#!/usr/bin/env bash
# Build the on-device pixel verifier. The bundle client list must include metal_nv12.
set -euo pipefail
cd "$(dirname "$0")/../.."
output=${1:?specify the output directory}
mkdir -p "$output"
sdk=${HK_SDK:-"$HOME/theos/sdks/iPhoneOS16.5.sdk"}
ldid=${HK_LDID:-"$HOME/theos/toolchain/linux/iphone/bin/ldid"}
cc=( "${HK_CLANG:-/usr/lib/llvm-21/bin/clang}" -target arm64-apple-ios16.5
     --ld-path="${HK_LD:-$PWD/xnu-deps/host/bin/ld64}" -isysroot "$sdk" )
"${cc[@]}" -Wall -O2 -fobjc-arc -framework Foundation -framework IOSurface \
    -framework Metal -framework CoreVideo -framework CoreMedia -framework VideoToolbox \
    -framework IOKit -fblocks -framework CoreFoundation -lobjc -lm \
    tools/tests/metal_nv12.m userland/src/hakios_video_metal.m userland/src/hakios_m2cs_cpu.cpp -o "$output/metal_nv12"
"$ldid" -S "$output/metal_nv12"
