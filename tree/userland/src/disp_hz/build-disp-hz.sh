#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../../.."
out=${1:?specify output dir}
mkdir -p "$out/HakiOSDisplayHz.bundle"
sdk=${HK_SDK:-"$HOME/theos/sdks/iPhoneOS16.5.sdk"}
ldid=${HK_LDID:-"$HOME/theos/toolchain/linux/iphone/bin/ldid"}
cc=( "${HK_CLANG:-/usr/lib/llvm-21/bin/clang}" -target arm64-apple-ios16.5
     --ld-path="${HK_LD:-$PWD/xnu-deps/host/bin/ld64}" -isysroot "$sdk" )
kinc="$PWD/logs/ufs-apfs-fstree-root-736/kernel-src/bsd/dev"

# 1. hakios_hz_helper CLI binary
"${cc[@]}" -Wall -O2 -I"$kinc" \
    userland/src/disp_hz/hakios_hz_helper.c \
    "$kinc/hakios.mt6895_disp_hz.c" \
    -o "$out/hakios_hz_helper"
"$ldid" -S "$out/hakios_hz_helper"

# 2. HakiOSDisplayHz.bundle PreferenceBundle
"${cc[@]}" -Wall -O2 -bundle -fobjc-arc \
    -F"$sdk/System/Library/PrivateFrameworks" \
    -framework Foundation -framework UIKit -framework Preferences -lobjc \
    userland/src/disp_hz/HakiOSDisplayHzController.m \
    -o "$out/HakiOSDisplayHz.bundle/HakiOSDisplayHz"
"$ldid" -S "$out/HakiOSDisplayHz.bundle/HakiOSDisplayHz"
cp userland/src/disp_hz/Info.plist "$out/HakiOSDisplayHz.bundle/Info.plist"
cp userland/src/disp_hz/HakiOSDisplayHz.plist "$out/HakiOSDisplayHz.bundle/HakiOSDisplayHz.plist"

# 3. HakiOSDisplayHzPrefs.dylib tweak for Preferences.app (loaded via libhakios.tweaks.dylib)
"${cc[@]}" -Wall -O2 -dynamiclib -fobjc-arc \
    -install_name /var/jb/usr/lib/TweakInject/HakiOSDisplayHzPrefs.dylib \
    -F"$sdk/System/Library/PrivateFrameworks" \
    -framework Foundation -framework UIKit -framework Preferences -lobjc \
    userland/src/disp_hz/HakiOSDisplayHzPrefs.m \
    -o "$out/HakiOSDisplayHzPrefs.dylib"
"$ldid" -S "$out/HakiOSDisplayHzPrefs.dylib"
cp userland/src/disp_hz/HakiOSDisplayHzPrefs.plist "$out/HakiOSDisplayHzPrefs.plist"

# 4. Also build a quick on-device dlopen/ObjC loader smoke test for HakiOSDisplayHz.bundle
file "$out/hakios_hz_helper" "$out/HakiOSDisplayHz.bundle/HakiOSDisplayHz" "$out/HakiOSDisplayHzPrefs.dylib"
ls -lh "$out/hakios_hz_helper" "$out/HakiOSDisplayHz.bundle/HakiOSDisplayHz" "$out/HakiOSDisplayHzPrefs.dylib"
