#!/bin/sh
# xaga-switch.sh — 在 HakiOS / Android / fastboot 之间切换设备，不依赖物理按键。
#
# 这台手机（xaga，GAJZ4HIN99AQ69Y9）没有 recovery，`lk_a` 也不注册 `boot:`，
# 所以每一步都必须走真实存在的接口。实测可用的只有下面这条链：
#
#   HakiOS  ──(HAKID 2222 发 RETURN)──▶  回到 loader  ──▶  Android（adb 在线）
#   Android ──(adb reboot bootloader)──▶ fastboot
#   fastboot ──(fastboot reboot)──────▶ HakiOS（当前 boot_a = boot-1449）
#
# 为什么不是别的方式：
#   * `vcpctl reboot-bootloader`（写 RGU 0x1c004000+0x24 boot-mode=3 后 PSCI 复位）
#     在本机实际落在 recovery，不是 fastboot —— LK 的 mode-bootloader 常量与
#     vendor DTS 里的 0x03 对不上，不要再用它来“进 fastboot”。
#   * 硬按键「音量下 3 秒」是 LK 的 fastboot 入口（LK 字符串：
#     "Please Press VolumeDown more than 3s to FastbootMode"），但 XNU 跑起来后
#     没人在 LK 里了，要重启才行；脚本不依赖它。
#   * HAKID 的 EXEC 没有 /bin/sh，只能跑 /redwood/bin 或 /private/var/hakios
#     下的完整路径程序；RETURN 是 HAKID 自己对 /dev/hakios-return 的写。
#
# 用法：
#   tools/xaga-switch.sh fastboot    # 任意状态 → fastboot
#   tools/xaga-switch.sh android     # 任意状态 → Android
#   tools/xaga-switch.sh hakios      # fastboot → 当前 boot_a (HakiOS)
#   tools/xaga-switch.sh status      # 打印当前状态
#
# 序列号默认 GAJZ4HIN99AQ69Y9，可用 HAKIOS_SERIAL 覆盖。
set -e

S=${HAKIOS_SERIAL:-GAJZ4HIN99AQ69Y9}
HAKID_IP=${HAKID_IP:-10.0.0.2}
HAKID_PORT=${HAKID_PORT:-2222}
HAKID_TIMEOUT=${HAKID_TIMEOUT:-25}

say() { printf 'xaga-switch: %s\n' "$*" >&2; }

state() {
	if timeout 3 adb -s "$S" get-state 2>/dev/null | grep -q device; then
		echo android
	elif timeout 4 fastboot devices 2>/dev/null | grep -q "$S"; then
		echo fastboot
	elif timeout 3 python3 - "$HAKID_IP" "$HAKID_PORT" <<'PY' 2>/dev/null
import socket, sys
try:
    s = socket.create_connection((sys.argv[1], int(sys.argv[2])), timeout=3)
    s.settimeout(3)
    s.sendall(b"PING\n")
    ok = b"HAKID" in s.recv(256)
    s.close()
    sys.exit(0 if ok else 1)
except Exception:
    sys.exit(1)
PY
	then
		echo hakios
	else
		echo none
	fi
}

wait_for() { # wait_for <state> <seconds>
	want=$1; secs=${2:-60}; i=0
	while [ "$i" -lt "$secs" ]; do
		[ "$(state)" = "$want" ] && return 0
		sleep 1; i=$((i + 1))
	done
	return 1
}

to_android() {
	st=$(state)
	case "$st" in
	android) say "already Android"; return 0 ;;
	fastboot)
		say "fastboot -> reboot (boot_a)"
		timeout 10 fastboot -s "$S" reboot >/dev/null
		;;
	hakios)
		say "HakiOS -> HAKID RETURN"
		timeout "$HAKID_TIMEOUT" python3 - "$HAKID_IP" "$HAKID_PORT" <<'PY'
import socket, sys
s = socket.create_connection((sys.argv[1], int(sys.argv[2])), timeout=5)
s.settimeout(5)
s.recv(4096)
s.sendall(b"RETURN\n")
try:
    print(s.recv(200).decode(errors="replace").strip())
except Exception:
    pass
s.close()
PY
		# RETURN 会先回 OK returning，然后设备停止 USB 再回到 loader
		sleep 5
		;;
	*) say "no xaga device found"; return 1 ;;
	esac
	wait_for android 90 || { say "did not reach Android"; return 1; }
	say "Android is up"
}

to_fastboot() {
	st=$(state)
	case "$st" in
	fastboot) say "already fastboot"; return 0 ;;
	android)
		say "Android -> adb reboot bootloader"
		timeout 10 adb -s "$S" reboot bootloader >/dev/null 2>&1 || true
		;;
	hakios)
		say "HakiOS -> RETURN -> Android -> fastboot"
		to_android || return 1
		say "Android -> adb reboot bootloader"
		timeout 10 adb -s "$S" reboot bootloader >/dev/null 2>&1 || true
		;;
	*) say "no xaga device found"; return 1 ;;
	esac
	wait_for fastboot 60 || { say "did not reach fastboot"; return 1; }
	say "fastboot is up"
}

to_hakios() {
	st=$(state)
	case "$st" in
	hakios) say "already HakiOS (HAKID reachable)"; return 0 ;;
	fastboot)
		say "fastboot -> boot_a reboot"
		timeout 10 fastboot -s "$S" reboot >/dev/null
		;;
	android)
		say "Android -> adb reboot (boot_a)"
		timeout 10 adb -s "$S" reboot >/dev/null 2>&1 || true
		;;
	*) say "no xaga device found"; return 1 ;;
	esac
	wait_for hakios 90 || { say "did not reach HakiOS/HAKID"; return 1; }
	say "HakiOS is up (HAKID $HAKID_IP:$HAKID_PORT)"
}

case "${1:-status}" in
	status) echo "$(state)" ;;
	android) to_android ;;
	fastboot) to_fastboot ;;
	hakios) to_hakios ;;
	*) echo "usage: $0 status|android|fastboot|hakios" >&2; exit 2 ;;
esac
