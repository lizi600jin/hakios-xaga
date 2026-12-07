#!/bin/bash
# Build mtkloader.bin. MMU off means device memory: no SIMD, strict alignment, no builtins.
# Extra arguments go to the compiler (e.g. -DXNU_WDT_SECONDS=0).
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"     # the top of the tree (mtk/loader/ is two below it)

# the linker: ld.lld on the PATH, else zig's (xnu-deps/host/zig), or LLD="..." given
if [ -z "${LLD:-}" ]; then
	if command -v ld.lld >/dev/null; then LLD=ld.lld
	elif [ -x "$ROOT/xnu-deps/host/zig/zig" ]; then LLD="$ROOT/xnu-deps/host/zig/zig ld.lld"
	else echo "mtkloader: no ld.lld (on the PATH, or zig in xnu-deps/host/zig); give LLD=..." >&2; exit 1; fi
fi
[ -f "$ROOT/xnuloader/identity.h" ] || { echo "mtkloader: no xnuloader/identity.h -- xnuloader/mkidentity.sh makes it from your IPSW" >&2; exit 1; }
CFLAGS="--target=aarch64-linux-gnu -ffreestanding -nostdlib -fno-builtin -mgeneral-regs-only -mstrict-align -Os -Wall -Wextra"

# The board this is for: mtk/<soc>/loader/board.h, if that SoC has one. The loader is one program
# for every MediaTek phone; a board is a header of constants (see the top of mtkloader.c), and the
# SoC is the one devices/$DEVICE/device.conf names.
#
# DEVICE=xaga, BOARD=... overrides either. No header is not an error: the MT6768 was written first
# and its values are the defaults in mtkloader.c, so an SoC without a loader/ directory builds the
# MT6768's loader.
if [ -z "${BOARD+x}" ]; then
	if [ -n "${DEVICE:-}" ]; then
		SOC=$(awk '$1 == "soc" { print $2; exit }' "$ROOT/devices/$DEVICE/device.conf" 2>/dev/null)
		if [ -n "$SOC" ] && [ -f "$ROOT/mtk/$SOC/loader/board.h" ]; then
			BOARD="$ROOT/mtk/$SOC/loader/board.h"
		fi
	fi
fi
if [ -n "${BOARD:-}" ]; then
	[ -f "$BOARD" ] || { echo "mtkloader: no board header at $BOARD" >&2; exit 1; }
	CFLAGS="$CFLAGS -DBOARD_HEADER=\"$BOARD\""
	echo "mtkloader: board $BOARD"
fi

# Two headers are made here and never kept in git (.gitignore):
#  touchfw.h   the touch controller's firmware, out of YOUR phone's hdl_firmware.img (pull-firmware.sh puts it
#              in fw-touch/): it is the vendor's, and the controller loses it at every reset, so the loader
#              carries it (tcm.h)
#  font8x16.h  the loader's 8x16 text font, rasterized on a Mac by tools/mkfont8x16.swift (from a system font,
#              which is why the bitmap is not in the repository either)
TOUCH_IMG="${TOUCH_IMG:-$ROOT/fw-touch/hdl_firmware.img}"
if [ ! -f "$HERE/touchfw.h" ]; then
	[ -f "$TOUCH_IMG" ] || { echo "mtkloader: no $TOUCH_IMG -- run pull-firmware.sh first" >&2; exit 1; }
	python3 "$HERE/../tools/mktouchfw.py" "$TOUCH_IMG" ROMBOOT_APP_CODE "$HERE/touchfw.h"
fi
[ -f "$HERE/font8x16.h" ] || swift "$HERE/../tools/mkfont8x16.swift" > "$HERE/font8x16.h"

clang $CFLAGS "$@" -c "$HERE/start.S" -o "$HERE/start.o"
clang $CFLAGS "$@" -c "$HERE/mtkloader.c" -o "$HERE/mtkloader.o"
$LLD -T "$HERE/link.ld" --oformat binary "$HERE/start.o" "$HERE/mtkloader.o" -o "$HERE/mtkloader.bin"
ls -la "$HERE/mtkloader.bin"
