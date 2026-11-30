#!/bin/bash
# HakiosMetal.bundle 打包模板。只能在有 Xcode / iPhoneOS SDK / clang 的机器上跑；
# 本仓库的云 VM 没有这些，这个脚本没有在该环境执行过。
#
#   HK_SDK      iPhoneOS SDK（老树用 $THEOS/sdks/iPhoneOS16.5.sdk）
#   HK_CC       交叉编译器（老树用 xnu-deps/host/bin/xnu-clang，或 clang-20）
#   HK_ICD      PanVK 产物 libvulkan_panfrost.dylib（tools/mk-panvk.sh 的 OUT）
#   HK_BRIDGE   metal2vulkan 桥静态库 libnative_metal_bridge.a（tools/mk-m2v.sh 的产物）
#   HK_FRONTEND MaliMetal 的 metal-plugin/frontend 目录（native_bridge_metal_open 在这里实现）
#               默认取 $HK_MALIMETAL/metal-plugin/frontend，$HK_MALIMETAL 默认 tools/mk-m2v.sh 的 checkout
#   HK_MALIMETAL
#   HK_OUT      输出目录
#
# 两种模式：
#   有 HK_BRIDGE + HK_FRONTEND：链接真实前端（MIT）+ 桥，插件用 native_bridge_metal_*；
#   都没有：只链接 HakiosMetalBridge_stub.m，bundle 能加载、报 "stub build"、Metal 回落。
#
# 注意签名：bundle 是 .bundle（CFBundlePackageType BNDL），ad-hoc 签名即可；dylib 与可执行各自签。
set -euo pipefail

HK_SDK=${HK_SDK:?}
HK_CC=${HK_CC:?}
HK_ICD=${HK_ICD:?}
HK_OUT=${HK_OUT:-$(pwd)/out}
HK_MALIMETAL=${HK_MALIMETAL:-$HK_OUT/../m2v-ios/src/MaliMetal}
HK_FRONTEND=${HK_FRONTEND:-$HK_MALIMETAL/metal-plugin/frontend}
HK_BRIDGE=${HK_BRIDGE:-}
HERE=$(cd "$(dirname "$0")" && pwd)

B=$HK_OUT/HakiosMetal.bundle
rm -rf "$B"; mkdir -p "$B"

REAL=0
if [ -n "$HK_BRIDGE" ] && [ -f "$HK_BRIDGE" ]; then
	[ -f "$HK_FRONTEND/NativeBridgeMetalFrontend.mm" ] || {
		echo "build-bundle: HK_BRIDGE is set but $HK_FRONTEND has no NativeBridgeMetalFrontend.mm" >&2
		exit 1
	}
	REAL=1
fi

if [ "$REAL" = 1 ]; then
	# 真实：插件外壳 + MaliMetal 前端（MIT）+ 桥（BSD）+ PanVK
	"$HK_CC" -arch arm64e -isysroot "$HK_SDK" -O2 -g -fobjc-arc -std=c++17 -bundle \
		-Wno-deprecated-declarations -Wno-unused-parameter \
		-I "$HERE" -I "$HK_FRONTEND" -I "$HK_FRONTEND/bridge" \
		-x objective-c++ "$HERE/HakiosMetalPlugin.mm" "$HK_FRONTEND/NativeBridgeMetalFrontend.mm" -x none \
		"$HK_BRIDGE" \
		-lobjc -lc++ -framework Foundation -framework Metal -framework IOSurface -framework CoreGraphics \
		-o "$B/HakiosMetal"
else
	echo "build-bundle: stub mode (no HK_BRIDGE): the bundle loads and reports, no device"
	"$HK_CC" -arch arm64e -isysroot "$HK_SDK" -O2 -g -fobjc-arc -bundle \
		-I "$HERE" \
		-x objective-c++ "$HERE/HakiosMetalPlugin.mm" \
		-x objective-c "$HERE/HakiosMetalBridge_stub.m" \
		-lobjc -framework Foundation -framework Metal -framework IOSurface \
		-o "$B/HakiosMetal"
fi

# PanVK（名字固定，插件按 bundle 内路径加载）
[ -f "$HK_ICD" ] && cp "$HK_ICD" "$B/libvulkan_panfrost.dylib"

cp "$HERE/Info.plist.in" "$B/Info.plist"
cp "$HERE/HakiosMetal.clients.example" "$B/HakiosMetal.clients"

codesign -s - -f "$B/libvulkan_panfrost.dylib" 2>/dev/null || true
codesign -s - -f "$B/HakiosMetal" 2>/dev/null || true
codesign -s - -f "$B" 2>/dev/null || true

# 导出符号自检：真实模式下必须有 native_bridge_metal_open，不能有 hk_metal_open
if command -v nm >/dev/null; then
	if nm -gU "$B/HakiosMetal" 2>/dev/null | grep -q "hk_metal_open"; then
		echo "build-bundle: hk_metal_open is still exported -- the plugin and the bridge disagree" >&2
		exit 1
	fi
	if [ "$REAL" = 1 ] && ! nm -gU "$B/HakiosMetal" 2>/dev/null | grep -q "_native_bridge_metal_open"; then
		echo "build-bundle: real mode but native_bridge_metal_open is not in the binary (front end not linked?)" >&2
		exit 1
	fi
fi

cat <<MSG
built $B ($([ "$REAL" = 1 ] && echo "real bridge + front end" || echo "stub"))
装到镜像（不要在每一步重打 system.apfs）：
  把 bundle 实体放 /private/var/hakios/metal/HakiosMetal.bundle
  在 /System/Library/Extensions/HakiosMetal.bundle 建同名软链
  boot-arg 用 metal=1，名单里只放 metal_smoke
MSG
ls -la "$B"
