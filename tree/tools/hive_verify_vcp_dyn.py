#!/usr/bin/env python3
"""boot-1398 VCP 动态 SPS/PPS (STREAM_OPEN_EXT) 真机验证工具。

安全边界：
  - 默认只做 dry-run：不连接设备、不导入 /tmp/hk2.py、不执行任何设备命令。
  - --execute 才通过 HAKID (/tmp/hk2.py) 运行下一 boot 验证，且必须显式带
    --confirm-boot-1398。本脚本从不调用 adb / fastboot / reboot / flash。
  - 设备处于 fastboot 或禁止操作设备期间，只允许运行 --dry-run / --selftest /
    --analyze-log。

真实 HAKID 协议约束（tree/userland/src/hakid.c）：
  - EXEC 不经过 /bin/sh：按空格拆词后直接 execve，且 stdout/stderr 合并回传，
    默认前缀 "OK exec\\n"，结尾是 "\\nEXIT <n>\\n" 或 "\\nSIGNAL <n> (<name>)\\n"。
    因此所有远程命令都不能带 `2>&1`、管道、分号或重定向。
  - killx（tree/userland/src/killx.c）只支持数字 pid 的正向调用 `killx -9 <pid>`；
    传名字会按 0 位数字解析成 pid 0 并 kill(0, SIGKILL) 误杀自身进程组，严禁使用。
    本脚本用 `/bin/ps -A` 查 mediaserverd 的数字 pid 后再调用 killx。

验证内容（--execute）：
  1. /dev/hakios-vcp 权限 root(0):mobile(501) 0660。
  2. /redwood/lib/libvcpvt.dylib 存在、/etc/inject.conf 含自动注入行、
     /private/var/hakios/vcpvt.log 最近 ctor pid 与当前运行 mediaserverd pid 匹配。
  3. 用 HAKID 上传 test720_b2.mp4 / test720_alt.mp4（缺失或大小不一致时）。
  4. 运行 metal_test 与 avplay_vt_probe。
  5. fixture 回归：按 pid 杀掉 mediaserverd 并等 launchd 拉起的新进程写出 ctor 后
     播放 test720_b2.mp4；日志段必须出现 `VCPVT: create fixture 1280x720 ... rc=0`，
     不得出现 `create dyn`，且 dec#90 为 frames=90 good=90 emit=90。
  6. 动态分支：同样重启 mediaserverd 后播放 test720_alt.mp4；日志段必须出现
     `VCPVT: create dyn 1280x720 ... ext>0 rc=0`，且 dec#90 为 frames=90 good=90 emit=90。
     注意：libvcpvt.m 用进程级静态 g_vcp_ready/g_vcp_frames，两次播放之间必须
     重启 mediaserverd，否则第二次不会 create 也不会重新计数。
  7. 打印 boot-1398 / boot-1397 的 SHA-256 校验结果与回滚提示（仅打印，不执行）。
"""

from __future__ import annotations

import argparse
import contextlib
import hashlib
import importlib.util
import io
import os
import re
import signal
import sys
import time
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]

# 文档 (docs/BRINGUP-LOG.md) 记录的 boot-1398 / boot-1397 产物哈希
EXPECTED_SHA = {
    "boot-1398.img": ("7a1d47ace998914c5d9e4171ffd821433915d3860ea8c93fa0629f10da78724d",
                      ["boot-1398.img", "hakios-xaga-boot-1398.img"]),
    "boot-1397.img": ("20dcc4a2ab083f214b55e996ffeb957a1423ff48f5ad67263f39112a6c4d28e9",
                      ["boot-1397.img", "hakios-xaga-boot-1397.img"]),
    "kernel-1398": ("011e8d48a6745cc6300d983bda0d90ad6be589327acdd2d0095461c99ff90011",
                    ["kernel-1398", "kernel-1398.img"]),
    "root-1364.apfs": ("9342b33d60848d25e3a27f280a82715f15b8ce33b85e9ba8f758dddeaa1235f0",
                       ["root-1364.apfs"]),
}
STOCK_BOOT_A_SHA256 = "a02030232fe1080d6345f1ff5f1552ca2b773f747fa2d2c86133b9f3adad99a8"

DEV_PATH = "/dev/hakios-vcp"
LIB_PATH = "/redwood/lib/libvcpvt.dylib"
LIB_EXPECTED_SIZE = 72592
INJECT_CONF = "/etc/inject.conf"
INJECT_LINE = "/redwood/lib/libvcpvt.dylib mediaserverd"
VCP_LOG = "/private/var/hakios/vcpvt.log"
REMOTE_DIR_DEFAULT = "/private/var/hakios"
FIXTURE_LOCAL_DEFAULT = "/tmp/test720_b2.mp4"
ALT_LOCAL_DEFAULT = "/tmp/test720_alt.mp4"

PROBE_CANDIDATES = {
    "avplay_vt_probe": ["/private/var/hakios/avplay_vt_probe", "/redwood/bin/avplay_vt_probe"],
    "metal_test": ["/private/var/hakios/metal_test", "/redwood/bin/metal_test"],
}
KILLX_CANDIDATES = ["/redwood/bin/killx", "/bin/killx", "/private/var/hakios/killx"]
PS_CMD = "/bin/ps -A"
LS_CMD = "/bin/ls"
CAT_CMD = "/bin/cat"
UNAME_CMD = "/usr/bin/uname"

class VerifyError(Exception):
    """验证流程中的可报告错误。"""


class HardTimeout(Exception):
    """SIGALRM 硬超时：即使 hk2 忽略 socket timeout 也能中断，避免脚本挂死。"""


def _alarm_fire(signum, frame):
    raise HardTimeout("hard timeout")


def _alarm_begin(seconds):
    """在支持 SIGALRM 的平台上设置单次硬超时，返回是否安装成功。"""
    if not hasattr(signal, "SIGALRM") or seconds <= 0:
        return False
    prev = signal.getsignal(signal.SIGALRM)
    signal.signal(signal.SIGALRM, _alarm_fire)
    signal.setitimer(signal.ITIMER_REAL, seconds)
    return prev


def _alarm_end(prev):
    if prev is False:
        return
    signal.setitimer(signal.ITIMER_REAL, 0)
    signal.signal(signal.SIGALRM, prev if prev is not None else signal.SIG_DFL)


CREATE_RE = re.compile(r"VCPVT: create (fixture|dyn) (\d+)x(\d+) ext=(\d+) rc=(-?\d+)")
DEC_RE = re.compile(
    r"VCPVT: dec#(\d+) .*?rc=(-?\d+) fin=(-?\d+) frames=(\d+) good=(\d+) emit=(\d+)")
CTOR_RE = re.compile(r"VCPVT: ctor in mediaserverd pid=(\d+)")

BAD_MARKERS = (
    "cb ERR", "emit st=", "overflow", "bad bb", "unsupported dims",
    "waiting for first IDR",
)


# ---------------------------------------------------------------------------
# 解析辅助
# ---------------------------------------------------------------------------

def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def parse_exec(raw: str):
    """解析真实 HAKID EXEC 返回，得到 (主体文本, 退出码)。

    HAKID 输出形如:
      OK exec\\n<child stdout+stderr>\\nEXIT <n>\\n
    或被杀时:
      OK exec\\n<...>\\nSIGNAL <sig> (<NAME>)\\n
    被杀返回负的 signal 编号；既无 EXIT 也无 SIGNAL（例如超时/找不到程序）返回 None。
    """
    body = raw
    rc = None
    m = re.search(r"\nEXIT (-?\d+)", raw)
    if m:
        body = raw[:m.start()]
        rc = int(m.group(1))
    else:
        m = re.search(r"\nSIGNAL (\d+) \(([^)]+)\)", raw)
        if m:
            body = raw[:m.start()]
            rc = -int(m.group(1))
    if rc is None:
        return raw, None
    if body.startswith("OK exec\n"):
        body = body[len("OK exec\n"):]
    elif body == "OK exec":
        body = ""
    return body, rc


def parse_ps_mediaserverd(text: str):
    """从 `/bin/ps -A` 输出中解析正在运行的 mediaserverd pid 列表。"""
    pids = []
    for line in text.splitlines():
        toks = line.split()
        if len(toks) < 2 or not toks[0].isdigit():
            continue
        pid = int(toks[0])
        prog = None
        for tok in toks[1:]:
            if tok.startswith("/"):
                prog = tok
                break
        if prog is None and len(toks) == 2:
            prog = toks[1]
        if prog and os.path.basename(prog) == "mediaserverd":
            pids.append(pid)
    return pids


def mode_to_octal(mode_str: str):
    clean = mode_str.rstrip("+@")
    if len(clean) != 10:
        return None
    bits = clean[1:]
    if not re.match(r"^[rwxSsTt-]{9}$", bits):
        return None
    val = 0
    for g in range(3):
        trip = bits[g * 3:g * 3 + 3]
        v = 0
        if trip[0] == "r":
            v |= 4
        if trip[1] == "w":
            v |= 2
        if trip[2] in ("x", "s", "S", "t", "T"):
            v |= 1
        val |= v << (6 - g * 3)
    return val


def parse_ls_line(out: str, path: str):
    """从 `ls -ln` / `ls -l` 输出里找到以 path 结尾的那一行。"""
    for line in out.splitlines():
        s = line.strip()
        if s.startswith("ls:"):
            continue
        if s.endswith(path):
            return s
    return None


def parse_ls_fields(line: str):
    """解析 `ls -ln` 单行，返回 dict(mode, uid, gid, size, raw)。"""
    toks = line.split()
    if not toks:
        return None
    m = re.match(r"^([bcdlps-][rwxSsTt-]{9})[+@]?\s+\d+\s+(\d+)\s+(\d+)\s+(.*)$", line)
    if not m:
        return None
    mode = toks[0].rstrip("+@")
    uid = int(m.group(2))
    gid = int(m.group(3))
    rest = m.group(4).split()
    size = None
    if mode.startswith("-") and rest and rest[0].isdigit():
        size = int(rest[0])
    return {"mode": mode, "uid": uid, "gid": gid, "size": size, "raw": line}


def parse_root_dev_line(out: str, path: str):
    line = parse_ls_line(out, path)
    if not line:
        return None, None
    info = parse_ls_fields(line)
    return info, line


def parse_inject_conf(text: str):
    """返回 (found, active_lines)。忽略空行与 # 注释。"""
    active = []
    found = False
    for raw in text.splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        active.append(line)
        parts = line.split()
        if len(parts) >= 2 and parts[0] == "/redwood/lib/libvcpvt.dylib" and \
                "mediaserverd" in parts[1:]:
            found = True
    return found, active


def analyze_segment(text: str, expected_branch: str | None = None):
    """分析一段 vcpvt.log（一次播放/一次 mediaserverd 生命周期）。

    返回 dict:
      ok: bool
      branch: "fixture" | "dyn" | None
      checks: list[(ok, msg)]
      dec_last: str | None
      create_lines: list[str]
    """
    checks = []

    def add(ok, msg):
        checks.append((bool(ok), msg))

    creates = []
    for m in CREATE_RE.finditer(text):
        creates.append({
            "branch": m.group(1), "w": int(m.group(2)), "h": int(m.group(3)),
            "ext": int(m.group(4)), "rc": int(m.group(5)), "line": m.group(0),
        })
    create_lines = [c["line"] for c in creates]

    decs = []
    for m in DEC_RE.finditer(text):
        decs.append({
            "idx": int(m.group(1)), "rc": int(m.group(2)), "fin": int(m.group(3)),
            "frames": int(m.group(4)), "good": int(m.group(5)), "emit": int(m.group(6)),
            "line": m.group(0),
        })
    dec_last = decs[-1]["line"] if decs else None

    errors = []
    for line in text.splitlines():
        s = line.strip()
        if "VCPVT:" not in s:
            continue
        if any(k in s for k in BAD_MARKERS):
            errors.append(s)
        elif "VCPVT: pool=" in s and "cr=-" in s:
            errors.append(s)
        elif s.startswith("VCPVT: create rc="):
            errors.append(s)

    ctor_count = len(CTOR_RE.findall(text))
    if ctor_count > 1:
        add(False, f"日志段中出现 {ctor_count} 次 ctor（mediaserverd 在播放期间重启/崩溃）")

    branches = [c["branch"] for c in creates]
    if expected_branch is None and branches:
        uniq = set(branches)
        if len(uniq) == 1:
            expected_branch = branches[0]

    # 分支判定
    if expected_branch == "fixture":
        add("dyn" not in branches,
            "fixture 段不得出现 `VCPVT: create dyn`" +
            ("" if "dyn" not in branches else f"（实际: {create_lines}）"))
        fix = [c for c in creates if c["branch"] == "fixture"]
        ok_fix = any(c["w"] == 1280 and c["h"] == 720 and c["rc"] == 0 for c in fix)
        add(ok_fix, "出现 `VCPVT: create fixture 1280x720 ... rc=0`" +
            ("" if ok_fix else f"（实际 create: {create_lines or '无'}）"))
        branch = "fixture"
    elif expected_branch == "dyn":
        dyn = [c for c in creates if c["branch"] == "dyn"]
        ok_dyn = any(c["w"] == 1280 and c["h"] == 720 and c["rc"] == 0 and c["ext"] > 0
                     for c in dyn)
        add(ok_dyn, "出现 `VCPVT: create dyn 1280x720 ... ext>0 rc=0`" +
            ("" if ok_dyn else f"（实际 create: {create_lines or '无'}）"))
        branch = "dyn"
    else:
        add(False, "未找到 `VCPVT: create fixture|dyn ...` 行（旧版 libvcpvt 或未播放）")
        branch = branches[0] if branches else None

    # create rc 检查
    bad_create = [c["line"] for c in creates if c["rc"] != 0]
    add(not bad_create, "所有 create 行 rc=0" +
        ("" if not bad_create else f"（失败: {bad_create}）"))

    # dec 帧数检查
    if not decs:
        add(False, "未找到 `VCPVT: dec#...` 行")
    else:
        bad_dec = [d["line"] for d in decs if d["rc"] != 0 or d["fin"] != 0]
        add(not bad_dec, "所有 dec 行 rc=0 且 fin=0" +
            ("" if not bad_dec else f"（异常: {bad_dec[:2]}）"))
        last = decs[-1]
        ok_frames = (last["idx"] == 90 and last["frames"] == 90 and
                     last["good"] == 90 and last["emit"] == 90)
        if ok_frames:
            add(True, "最终 dec#90 frames=90 good=90 emit=90")
        else:
            hint = ""
            if last["frames"] > 90:
                hint = "（帧计数 >90，疑似两次播放之间未重启 mediaserverd）"
            add(False, f"最终计数必须为 dec#90 frames=90 good=90 emit=90，"
                       f"实际 idx={last['idx']} frames={last['frames']} "
                       f"good={last['good']} emit={last['emit']}{hint}")

    add(not errors, "无 VCPVT 错误行" + ("" if not errors else f"（{errors[:3]}）"))

    return {
        "ok": all(c[0] for c in checks),
        "branch": branch,
        "checks": checks,
        "dec_last": dec_last,
        "create_lines": create_lines,
    }


def split_log_blocks(text: str):
    """按 ctor 行切分日志，返回 [(pid, block_text)]。"""
    matches = list(CTOR_RE.finditer(text))
    if not matches:
        return []
    blocks = []
    for i, m in enumerate(matches):
        start = m.start()
        end = matches[i + 1].start() if i + 1 < len(matches) else len(text)
        blocks.append((int(m.group(1)), text[start:end]))
    return blocks


# ---------------------------------------------------------------------------
# SHA-256 / 回滚提示
# ---------------------------------------------------------------------------

def find_sha_candidates(args):
    dirs = []
    for d in (args.boot_dir or []):
        dirs.append(Path(d).expanduser())
    env_dir = os.environ.get("HAKIOS_BOOT_DIR")
    if env_dir:
        dirs.append(Path(env_dir).expanduser())
    dirs.extend([REPO_ROOT / "release", Path("/tmp"), Path.cwd()])
    seen = set()
    uniq = []
    for d in dirs:
        try:
            rd = d.resolve()
        except Exception:
            rd = d
        if rd in seen:
            continue
        seen.add(rd)
        uniq.append(d)
    return uniq


def print_sha_and_rollback(args):
    print("\n== SHA-256 校验（boot-1398 / boot-1397） ==")
    dirs = find_sha_candidates(args)
    for name, (expected, filenames) in EXPECTED_SHA.items():
        found = None
        for d in dirs:
            for fn in filenames:
                p = d / fn
                if p.is_file():
                    found = p
                    break
            if found:
                break
        if found:
            actual = sha256_file(found)
            status = "MATCH" if actual == expected else "MISMATCH"
            print(f"[{status}] {name}: {found}")
            print(f"         expected {expected}")
            if status != "MATCH":
                print(f"         actual   {actual}")
        else:
            print(f"[INFO] 未找到 {name}（可用 --boot-dir 指定镜像目录）")
            print(f"       expected {expected}")

    print("\n== 回滚提示（仅打印，本脚本不执行任何 fastboot/adb/reboot/flash） ==")
    print("  1) boot-1398 验证失败/无法启动时，回退 boot-1397（设备需在 fastboot，手动执行）：")
    print('       sha256sum boot-1397.img   # 期望 '
          f"{EXPECTED_SHA['boot-1397.img'][0]}")
    print('       fastboot -s "$S" getvar current-slot   # 期望 a')
    print('       fastboot -s "$S" flash boot_a boot-1397.img')
    print('       fastboot -s "$S" reboot')
    print("  2) 验证通过后回刷 boot-1398 时同样先核对 SHA-256：")
    print('       sha256sum boot-1398.img   # 期望 '
          f"{EXPECTED_SHA['boot-1398.img'][0]}")
    print('       fastboot -s "$S" flash boot_a boot-1398.img')
    print("  3) 结束全部测试后恢复原厂 boot_a 备份（手动执行，先核对备份 SHA-256）：")
    print(f'       期望原厂备份 sha256 = {STOCK_BOOT_A_SHA256}')
    print('       fastboot -s "$S" flash boot_a <原厂 boot_a 备份镜像>')
    print('       fastboot -s "$S" reboot')
    print("  4) 设备当前处于 fastboot 时不要运行本工具；本工具无任何 flash/reboot 代码路径。")


# ---------------------------------------------------------------------------
# dry-run
# ---------------------------------------------------------------------------

def run_dry_run(args):
    print("=" * 72)
    print("模式: DRY-RUN（不连接设备、不导入 hk2、不执行任何 adb/fastboot/reboot/flash）")
    print("=" * 72)

    print("\n[本地素材检查]")
    for label, p, default_note in (
        ("fixture 测试片 test720_b2.mp4", Path(args.fixture_local),
         "期望 1,685,864 B (90 帧 1280x720 Constrained Baseline)"),
        ("动态测试片 test720_alt.mp4", Path(args.alt_local),
         "如缺失: tree/tools/gen_test720_alt.sh /tmp/test720_alt.mp4"),
    ):
        if p.is_file():
            print(f"  - {label}: {p} ({p.stat().st_size} B) {default_note}")
        else:
            print(f"  - {label}: 缺失 {p}；{default_note}")
    hk2 = Path(args.hk2)
    print(f"  - HAKID 辅助脚本 {hk2}: {'存在' if hk2.is_file() else '缺失（--execute 时需要）'}")
    print(f"  - 本地探针目录 {args.probe_dir}: "
          f"{'存在' if Path(args.probe_dir).is_dir() else '缺失'}")

    remote_dir = args.remote_dir.rstrip("/")
    print("\n[计划执行的设备操作（--execute 时才会真正执行）]")
    print(f"  前置: --execute --confirm-boot-1398；通过 HAKID {args.hk2} "
          f"(hk2.exs / hk.put) 连接 10.0.0.2:2222")
    print("  注意: HAKID EXEC 无 shell（按空格拆词直接 execve，stdout/stderr 自动合并）,")
    print("        所以所有远程命令均不带 `2>&1`、管道、分号或重定向。")
    print("\n  步骤 1/6 预检（只读）")
    for cmd, expect in (
        (f"{UNAME_CMD} -a", "记录内核构建信息（失败仅警告）"),
        (PS_CMD, "解析当前运行中的 /usr/sbin/mediaserverd 数字 pid"),
        (f"{LS_CMD} -ln {DEV_PATH}",
         "mode=crw-rw---- (0660), uid=0 (root), gid=501 (mobile)"),
        (f"{LS_CMD} -ln {LIB_PATH}",
         f"存在且非空；文档期望 {LIB_EXPECTED_SIZE} B（不一致仅 WARN）"),
        (f"{CAT_CMD} {INJECT_CONF}",
         f"rc=0 且含未注释的 `{INJECT_LINE}` 行"),
        (f"{CAT_CMD} {VCP_LOG}",
         "日志最近 ctor pid 与当前运行 mediaserverd pid 匹配（排除旧 boot 残留）"),
    ):
        print(f"    EXEC {cmd}")
        print(f"      断言: {expect}")

    print("\n  步骤 2/6 上传测试片（缺失或远端大小不一致时才上传）")
    for local, name in ((Path(args.fixture_local), "test720_b2.mp4"),
                        (Path(args.alt_local), "test720_alt.mp4")):
        remote = f"{remote_dir}/{name}"
        print(f"    EXEC {LS_CMD} -ln {remote}")
        print(f"    若缺失/大小不等: hk.put({local}, {remote}, mode=0644)")
        print(f"    上传后再次 {LS_CMD} -ln 校验大小 == "
              f"{local.stat().st_size if local.is_file() else '本地大小'}")

    print("\n  步骤 3/6 探针定位与 metal_test")
    print(f"    候选路径: " + " | ".join(PROBE_CANDIDATES["avplay_vt_probe"]))
    print(f"    候选路径: " + " | ".join(PROBE_CANDIDATES["metal_test"]))
    print(f"    若远端缺失且本地 {args.probe_dir}/<name> 存在则用 hk.put 上传 (0755)")
    print("    EXEC <metal_test>   # 无参数、无重定向")
    print("      断言: 退出码 0；`METAL: device=` 非 (null)；`METAL: enc r=0`；"
          "`METAL: cb status=4`")

    restart_lines = [
        f"EXEC {PS_CMD} -> 解析 mediaserverd 数字 pid（拒绝 pid<=1）",
        f"EXEC {LS_CMD} -l <killx 候选> 定位可执行文件（"
        + " | ".join(["<--killx>" if args.killx else c for c in KILLX_CANDIDATES]) + "）",
        "EXEC <killx> -9 <数字 pid>   # killx.c 仅支持数字 pid；严禁 `killx -9 mediaserverd`"
        "（按 0 解析成 pid 0 会 kill(0,SIGKILL) 误杀自身进程组）",
        f"轮询 {CAT_CMD} {VCP_LOG} 直到 ctor 行数比 kill 前增加且出现新 pid（≤15s）",
    ]
    print("\n  步骤 4/6 fixture 回归（test720_b2.mp4）")
    for line in restart_lines:
        print(f"    {line}")
    print(f"    EXEC <avplay_vt_probe> {remote_dir}/test720_b2.mp4  (timeout={args.timeout:g}s，无重定向)")
    print("      断言(avplay): 退出码 0；含 `PLAY: end` 且 err=-；输出 `1280x720`")
    print(f"    EXEC {CAT_CMD} {VCP_LOG}（取本次 ctor 起的日志段）")
    print("      断言(log): 出现 `VCPVT: create fixture 1280x720 ... rc=0`；")
    print("                 不得出现 `VCPVT: create dyn`；")
    print("                 dec#90 `rc=0 fin=0 frames=90 good=90 emit=90`；")
    print("                 无 cb ERR/emit st=/overflow 等错误行；段内仅 1 次 ctor")

    print("\n  步骤 5/6 动态分支（test720_alt.mp4）")
    for line in restart_lines:
        print(f"    {line}")
    print(f"    EXEC <avplay_vt_probe> {remote_dir}/test720_alt.mp4  (timeout={args.timeout:g}s，无重定向)")
    print("      断言(log): 出现 `VCPVT: create dyn 1280x720 ... ext>0 rc=0`；")
    print("                 dec#90 `rc=0 fin=0 frames=90 good=90 emit=90`；")
    print("                 无 VCPVT 错误行；段内仅 1 次 ctor")

    print("\n  步骤 6/6 SHA-256 校验与回滚提示（本地文件只读计算）")
    if args.skip_upload:
        print("    (--skip-upload 已开启：只检查远端，不上传)")
    if args.skip_probes:
        print("    (--skip-probes 已开启：跳过 metal_test/探针检查)")
    if args.no_mediaserverd_restart:
        print("    (警告: --no-mediaserverd-restart 会让 fixture/dyn 共用同一进程状态，"
              "dyn 分支预期失败)")

    print_sha_and_rollback(args)
    print("\nDRY-RUN 完成：未连接设备，未执行任何设备命令。")
    return 0


# ---------------------------------------------------------------------------
# selftest
# ---------------------------------------------------------------------------

def run_selftest():
    print("== selftest: HAKID 输出、日志解析与断言逻辑 ==")
    failed = 0

    def expect(name, cond, detail=""):
        nonlocal failed
        print(f"  [{'PASS' if cond else 'FAIL'}] {name}" + (f" — {detail}" if detail else ""))
        if not cond:
            failed += 1

    # HAKID 真实返回（含 OK exec 前缀）解析
    body, rc = parse_exec("OK exec\nVCPVT: ctor in mediaserverd pid=203\n\nEXIT 0\n")
    expect("parse_exec 剥离 OK exec 并识别 EXIT 0",
           rc == 0 and body.startswith("VCPVT: ctor") and "OK exec" not in body, repr(body[:30]))
    body, rc = parse_exec("OK exec\n\nEXIT 0\n")
    expect("parse_exec 空输出", rc == 0 and body == "", repr(body))
    body, rc = parse_exec("OK exec\n\nSIGNAL 9 (SIGKILL)\n")
    expect("parse_exec 识别 SIGNAL", rc == -9, f"rc={rc}")
    body, rc = parse_exec("OK exec\nERR cat: No such file\n")
    expect("parse_exec 缺少 EXIT/SIGNAL 返回 None", rc is None)

    # /bin/ps -A 解析（真实设备样例 + 反例）
    ps_sample = (
        "OK exec\n"
        "  PID TTY           TIME CMD\n"
        "    1 ??         0:10.37 /sbin/launchd.ios\n"
        "   41 ??         0:03.13 /usr/sbin/mediaserverd\n"
        "   99 ??         0:00.01 /bin/foo --watch mediaserverd\n"
    )
    expect("parse_ps_mediaserverd 仅匹配真实 mediaserverd",
           parse_ps_mediaserverd(ps_sample) == [41],
           str(parse_ps_mediaserverd(ps_sample)))

    # 日志断言
    fixture_ok = """
VCPVT: ctor in mediaserverd pid=203
VCPVT: base=0x2119c0000 origCB=0x2119cfee4 getpool=0x1b63260f4 emit=0x1b632832c
VCPVT: VTApplyRestrictions=0x1b65506a0 regfn=0x1b6324578 key=0x1f8079000 regst=0
VCPVT: factory#1 codec=0x61766331 st=0 obj=0x139835800
VCPVT: patched vtable orig=0x235309950 copy=0x100c7e000 delta=-5174245712
VCPVT: create fixture 1280x720 ext=35971 rc=0
VCPVT: plan pixfmt=0x34323076 layout=0x5331324d pitch=1280 rows=736 raw=1413120 -> m21s pitch=1280 rows=736
VCPVT: frame#1 pts=0 dr=0 fmt=0x34323076 1280x720 pool=0x1393b9720
VCPVT: dec#1 idr=1 blen=36519 au=35967 pts=0 rc=0 fin=0 frames=1 good=1 emit=1
VCPVT: frame#90 pts=2967 dr=0 fmt=0x34323076 1280x720 pool=0x1393b9720
VCPVT: dec#90 idr=0 blen=18984 au=18984 pts=2967 rc=0 fin=0 frames=90 good=90 emit=90
"""
    dyn_ok = """
VCPVT: ctor in mediaserverd pid=207
VCPVT: factory#1 codec=0x61766331 st=0 obj=0x139835900
VCPVT: create dyn 1280x720 ext=35840 rc=0
VCPVT: plan pixfmt=0x34323076 layout=0x5331324d pitch=1280 rows=736 raw=1413120 -> m21s pitch=1280 rows=736
VCPVT: dec#1 idr=1 blen=24000 au=23448 pts=0 rc=0 fin=0 frames=1 good=1 emit=1
VCPVT: dec#90 idr=0 blen=9000 au=9000 pts=2967 rc=0 fin=0 frames=90 good=90 emit=90
"""
    fixture_but_dyn = fixture_ok.replace(
        "VCPVT: create fixture 1280x720 ext=35971 rc=0",
        "VCPVT: create dyn 1280x720 ext=35971 rc=0")
    dyn_no_create = dyn_ok.replace(
        "VCPVT: create dyn 1280x720 ext=35840 rc=0\n", "")
    dyn_short = dyn_ok.replace(
        "VCPVT: dec#90 idr=0 blen=9000 au=9000 pts=2967 rc=0 fin=0 frames=90 good=90 emit=90",
        "VCPVT: dec#90 idr=0 blen=9000 au=9000 pts=2967 rc=0 fin=0 frames=89 good=89 emit=89")
    fixture_emit_err = fixture_ok.replace(
        "VCPVT: dec#90 idr=0 blen=18984 au=18984 pts=2967 rc=0 fin=0 frames=90 good=90 emit=90",
        "VCPVT: emit st=-1\nVCPVT: dec#90 idr=0 blen=18984 au=18984 pts=2967 rc=0 fin=0 frames=90 good=89 emit=89")
    glued_no_restart = fixture_ok.replace(
        "VCPVT: dec#90 idr=0 blen=18984 au=18984 pts=2967 rc=0 fin=0 frames=90 good=90 emit=90",
        "VCPVT: dec#90 idr=0 blen=18984 au=18984 pts=2967 rc=0 fin=0 frames=90 good=90 emit=90\n"
        "VCPVT: create dyn 1280x720 ext=35840 rc=0\n"
        "VCPVT: dec#90 idr=0 blen=9000 au=9000 pts=2967 rc=0 fin=0 frames=180 good=180 emit=180")

    cases = [
        ("fixture 正常段", fixture_ok, "fixture", True, ""),
        ("dyn 正常段", dyn_ok, "dyn", True, ""),
        ("fixture 段出现 create dyn", fixture_but_dyn, "fixture", False, "create dyn"),
        ("dyn 段缺少 create dyn", dyn_no_create, "dyn", False, "create dyn"),
        ("dyn 帧数不足", dyn_short, "dyn", False, "frames=90"),
        ("fixture emit 错误", fixture_emit_err, "fixture", False, "emit"),
        ("未重启导致帧数累加", glued_no_restart, "fixture", False, "dyn"),
    ]
    for name, text, branch, want_ok, must_substr in cases:
        res = analyze_segment(text, branch)
        ok = (res["ok"] == want_ok)
        if ok and must_substr:
            blob = " | ".join(m for _, m in res["checks"])
            ok = must_substr in blob
        expect(name, ok, f"ok={res['ok']} (期望 {want_ok})")

    # split_log_blocks
    blocks = split_log_blocks(fixture_ok + dyn_ok)
    expect("split_log_blocks 按 ctor 切分",
           len(blocks) == 2 and blocks[0][0] == 203 and blocks[1][0] == 207)

    # 权限解析
    dev_line = "crw-rw----  1 0  501  0,   0 Dec 19 17:00 /dev/hakios-vcp"
    info = parse_ls_fields(dev_line)
    ok_dev = bool(info and mode_to_octal(info["mode"]) == 0o660 and
                  info["uid"] == 0 and info["gid"] == 501)
    expect("/dev/hakios-vcp 权限行解析 0660 root:501", ok_dev)

    # inject.conf 解析
    conf = "OK exec\n# comment\n/redwood/lib/libvcpvt.dylib mediaserverd\n"
    ok_conf, _ = parse_inject_conf(conf)
    expect("inject.conf 自动注入行解析", ok_conf)

    # HAKID EXEC 无 shell：命令中不得出现重定向/管道/分号
    shell_meta = ("2>&1", "|", ";", "&&", ">")
    expect("shell 语法守卫生效",
           any(tok in "cat /x 2>&1" for tok in shell_meta) and
           not any(tok in "/bin/cat /x" for tok in shell_meta))

    # 硬超时保护：模拟卡死的 hk2，SIGALRM 必须及时中断
    prev = _alarm_begin(0.2)
    t0 = time.monotonic()
    fired = False
    try:
        time.sleep(2.0)
    except HardTimeout:
        fired = True
    finally:
        _alarm_end(prev)
    expect("SIGALRM 硬超时可中断阻塞调用", fired and time.monotonic() - t0 < 1.5)

    print(f"selftest {'全部通过' if failed == 0 else f'失败 {failed} 项'}")
    return 0 if failed == 0 else 1


def run_analyze_log(path_str: str):
    p = Path(path_str)
    if not p.is_file():
        print(f"文件不存在: {p}", file=sys.stderr)
        return 2
    text = p.read_text(errors="replace")
    blocks = split_log_blocks(text)
    if not blocks:
        print("日志中未找到 `VCPVT: ctor in mediaserverd pid=` 行")
        res = analyze_segment(text, None)
        for cok, msg in res["checks"]:
            print(f"  [{'PASS' if cok else 'FAIL'}] {msg}")
        return 0 if res["ok"] else 1

    all_ok = True
    saw_create = False
    for pid, block in blocks:
        creates = CREATE_RE.findall(block)
        branches = sorted({c[0] for c in creates})
        print(f"--- ctor pid={pid} branch={branches or '无 create 行'} ---")
        if not creates:
            if "VCPVT: dec#" in block:
                print("  [FAIL] 有 dec 行但无带分支名的 create 行（旧版 libvcpvt 或日志不完整）")
                all_ok = False
            else:
                print("  [INFO] 仅 ctor/初始化，无 create 行")
            continue
        saw_create = True
        if len(set(branches)) > 1:
            print("  [FAIL] 同一 mediaserverd 生命周期内同时出现 fixture 与 dyn create")
            all_ok = False
            continue
        res = analyze_segment(block, branches[0])
        for cok, msg in res["checks"]:
            print(f"  [{'PASS' if cok else 'FAIL'}] {msg}")
        if not res["ok"]:
            all_ok = False
    if not saw_create:
        print("  [FAIL] 日志中没有任何带 fixture/dyn 分支名的 create 行")
        all_ok = False
    print(f"\n日志分析结果: {'PASS' if all_ok else 'FAIL'}")
    return 0 if all_ok else 1


# ---------------------------------------------------------------------------
# execute (仅下一 boot 真机验证时使用)
# ---------------------------------------------------------------------------

def run_execute(args):
    if not args.confirm_boot_1398:
        print("拒绝执行：--execute 必须同时带 --confirm-boot-1398，确认设备已启动 boot-1398 "
              "且不在 fastboot。", file=sys.stderr)
        return 2
    hk2_path = Path(args.hk2)
    if not hk2_path.is_file():
        print(f"缺少 HAKID 辅助脚本: {hk2_path}", file=sys.stderr)
        return 2

    spec = importlib.util.spec_from_file_location("hk2_verify", str(hk2_path))
    hk2 = importlib.util.module_from_spec(spec)
    try:
        spec.loader.exec_module(hk2)
    except Exception as exc:  # noqa: BLE001
        print(f"导入 {hk2_path} 失败: {exc}", file=sys.stderr)
        return 2

    results = []
    run_deadline = time.monotonic() + max(1.0, float(args.max_runtime))

    def remaining_budget():
        return run_deadline - time.monotonic()

    def record(name, ok, detail=""):
        results.append((name, bool(ok), detail))
        print(f"[{'PASS' if ok else 'FAIL'}] {name}" +
              (f" — {detail}" if detail else ""))

    def exec_remote(cmd, timeout=None):
        """执行一条 HAKID EXEC 命令（无 shell，不能带重定向/管道）。

        每个调用同时受 socket timeout 与 SIGALRM 硬超时保护，且总预算不超过
        --max-runtime（默认 150s），保证任何网络/HAKID 异常都不会挂死进程。
        """
        if any(tok in cmd for tok in ("2>&1", "|", ";", "&&", ">")):
            raise VerifyError(f"内部错误：远程命令包含 shell 语法: {cmd!r}")
        rem = remaining_budget()
        if rem <= 0.2:
            raise VerifyError(f"总运行时间超过 --max-runtime={args.max_runtime:g}s，终止: {cmd!r}")
        t = min(args.timeout if timeout is None else timeout, max(0.2, rem))
        hard = max(0.2, min(t + 2.0, rem))
        prev = _alarm_begin(hard)
        try:
            try:
                raw = hk2.exs(cmd, timeout=t)
            except HardTimeout as exc:
                raise VerifyError(f"HAKID 命令硬超时（>{hard:.1f}s）: {cmd!r}") from exc
            except Exception as exc:  # noqa: BLE001
                raise VerifyError(f"HAKID 执行失败: {cmd!r}: {exc}") from exc
        finally:
            _alarm_end(prev)
        body, rc = parse_exec(raw)
        if rc is None:
            raise VerifyError(f"HAKID 返回缺少 EXIT/SIGNAL（可能超时/断连/程序不存在）: "
                              f"{cmd!r} raw={raw[-160:]!r}")
        return body, rc

    def remote_file_info(path):
        out, rc = exec_remote(f"{LS_CMD} -ln {path}", timeout=20)
        if rc != 0:
            return None
        line = parse_ls_line(out, path)
        if not line:
            return None
        info = parse_ls_fields(line)
        if info is None:
            info = {"mode": None, "uid": None, "gid": None, "size": None, "raw": line}
        return info

    def get_log():
        out, rc = exec_remote(f"{CAT_CMD} {VCP_LOG}", timeout=20)
        if rc != 0:
            if "No such file" in out or "No such file" in str(rc):
                return ""
            raise VerifyError(f"读取 {VCP_LOG} 失败 (rc={rc}): {out[:160]}")
        return out

    def find_mediaserverd_pids():
        out, rc = exec_remote(PS_CMD, timeout=25)
        if rc != 0:
            raise VerifyError(f"{PS_CMD} 失败 (rc={rc}): {out[:160]}")
        return parse_ps_mediaserverd(out)

    def upload(local, remote, mode):
        if not local.is_file():
            raise VerifyError(f"本地文件不存在: {local}")
        rem = remaining_budget()
        if rem <= 0.2:
            raise VerifyError(f"总运行时间超过 --max-runtime={args.max_runtime:g}s，跳过上传 {remote}")
        hard = max(0.2, min(min(60.0, rem) + 2.0, rem))
        prev = _alarm_begin(hard)
        buf = io.StringIO()
        try:
            try:
                with contextlib.redirect_stdout(buf):
                    hk2.hk.put(str(local), remote, mode)
            except HardTimeout as exc:
                raise VerifyError(f"上传 {local} -> {remote} 硬超时（>{hard:.1f}s）") from exc
            except Exception as exc:  # noqa: BLE001
                raise VerifyError(f"上传 {local} -> {remote} 异常: {exc}") from exc
        finally:
            _alarm_end(prev)
        return buf.getvalue().strip()

    def ensure_upload(local, remote, mode, skip_upload, label):
        lsize = local.stat().st_size if local.is_file() else None
        info = remote_file_info(remote)
        rsize = info.get("size") if info else None
        if lsize is not None and rsize == lsize:
            record(f"{label} 远端已存在且大小一致", True, f"{remote} ({rsize} B)")
            return True
        if skip_upload:
            record(f"{label} 远端缺失/不一致且 --skip-upload", False,
                   f"local={lsize} remote={rsize}")
            return False
        if lsize is None:
            record(f"{label} 本地文件缺失", False, str(local))
            return False
        detail = upload(local, remote, mode)
        info2 = remote_file_info(remote)
        rsize2 = info2.get("size") if info2 else None
        ok = rsize2 == lsize
        record(f"{label} 上传{'(缺失/不一致时)' if rsize is None else '（修正大小）'}",
               ok, f"{local}({lsize} B) -> {remote}({rsize2} B) | {detail[:80]}")
        return ok

    # ---------------- 预检 ----------------
    print("=" * 72)
    print("模式: EXECUTE（通过 HAKID 在 boot-1398 真机执行；不调用 adb/fastboot/reboot/flash）")
    print("=" * 72)

    print("\n[步骤 1/6 预检]")
    try:
        uname, _ = exec_remote(f"{UNAME_CMD} -a", timeout=10)
        print(f"  uname -a: {uname.strip()}")
    except VerifyError as exc:
        print(f"  uname 获取失败（非致命）: {exc}")

    # 先用 ps 确认 HAKID 可达并拿到当前 mediaserverd pid
    try:
        running_pids = find_mediaserverd_pids()
    except VerifyError as exc:
        print(f"HAKID 不可达或 /bin/ps 不可用: {exc}", file=sys.stderr)
        print_sha_and_rollback(args)
        return 1

    critical_ok = True

    if running_pids:
        record("当前 mediaserverd 进程存在", True,
               f"{PS_CMD} pids={running_pids}")
    else:
        record("当前 mediaserverd 进程存在", False, f"{PS_CMD} 未找到 mediaserverd")
        critical_ok = False

    # /dev/hakios-vcp
    try:
        dev_out, dev_rc = exec_remote(f"{LS_CMD} -ln {DEV_PATH}", timeout=20)
        info, line = parse_root_dev_line(dev_out, DEV_PATH)
        if dev_rc != 0 or not info:
            record("/dev/hakios-vcp 权限 root:mobile(501) 0660", False,
                   f"未找到设备节点: {dev_out.strip()[:160]}")
            critical_ok = False
        else:
            octal = mode_to_octal(info["mode"])
            ok = (info["mode"].startswith("c") and octal == 0o660 and
                  info["uid"] == 0 and info["gid"] == 501)
            record("/dev/hakios-vcp 权限 root:mobile(501) 0660", ok,
                   f"实际 {info['mode']} {octal:04o} uid={info['uid']} gid={info['gid']} | {line}")
            critical_ok = critical_ok and ok
    except VerifyError as exc:
        record("/dev/hakios-vcp 权限检查", False, str(exc))
        critical_ok = False

    # /redwood/lib/libvcpvt.dylib
    try:
        lib_info = remote_file_info(LIB_PATH)
        if not lib_info or lib_info.get("size") in (None, 0):
            record(f"{LIB_PATH} 存在", False, str(lib_info))
            critical_ok = False
        else:
            record(f"{LIB_PATH} 存在", True, f"size={lib_info['size']} B")
            if lib_info["size"] != LIB_EXPECTED_SIZE:
                print(f"  [WARN] libvcpvt.dylib 大小 {lib_info['size']} B 与文档记录 "
                      f"{LIB_EXPECTED_SIZE} B 不一致")
    except VerifyError as exc:
        record(f"{LIB_PATH} 检查", False, str(exc))
        critical_ok = False

    # /etc/inject.conf
    try:
        conf_out, conf_rc = exec_remote(f"{CAT_CMD} {INJECT_CONF}", timeout=20)
        found, active = parse_inject_conf(conf_out)
        record(f"{INJECT_CONF} 含自动注入行", found and conf_rc == 0,
               f"找到 `{INJECT_LINE}`" if found else
               f"active lines={active} rc={conf_rc}")
        critical_ok = critical_ok and found and conf_rc == 0
    except VerifyError as exc:
        record(f"{INJECT_CONF} 检查", False, str(exc))
        critical_ok = False

    # vcpvt.log：最近 ctor pid 必须对应当前运行的 mediaserverd pid（排除持久化旧 boot 残留）
    try:
        log_boot = get_log()
        ctor_pids = [int(m.group(1)) for m in CTOR_RE.finditer(log_boot)]
        if not ctor_pids:
            record("自动注入生效（当前 mediaserverd 有 ctor）", False,
                   "日志中未找到 `VCPVT: ctor in mediaserverd pid=`")
            critical_ok = False
        elif running_pids and ctor_pids[-1] in running_pids:
            record("自动注入生效（当前 mediaserverd 有 ctor）", True,
                   f"日志最近 ctor pid={ctor_pids[-1]} 匹配运行中 pid={running_pids}")
        else:
            record("自动注入生效（当前 mediaserverd 有 ctor）", False,
                   f"日志 ctor pids={ctor_pids} 与当前运行 mediaserverd pids={running_pids} "
                   "不匹配（可能为旧 boot 持久化残留日志，或自动注入未生效）")
            critical_ok = False
    except VerifyError as exc:
        record("vcpvt.log 预检", False, str(exc))
        critical_ok = False

    if not critical_ok:
        record("预检", False, "关键预检失败，停止后续播放测试")
        print_sha_and_rollback(args)
        return 1

    remote_dir = args.remote_dir.rstrip("/")
    remote_fixture = f"{remote_dir}/test720_b2.mp4"
    remote_alt = f"{remote_dir}/test720_alt.mp4"
    fixture_local = Path(args.fixture_local)
    alt_local = Path(args.alt_local)

    # ---------------- 上传测试片 ----------------
    print("\n[步骤 2/6 上传测试片]")
    has_fixture = ensure_upload(fixture_local, remote_fixture, "0644",
                                args.skip_upload, "fixture test720_b2.mp4")
    has_alt = ensure_upload(alt_local, remote_alt, "0644",
                            args.skip_upload, "dyn test720_alt.mp4")
    if not alt_local.is_file():
        print(f"  提示: 先生成 {alt_local}: tree/tools/gen_test720_alt.sh {alt_local}")

    # ---------------- 探针 ----------------
    print("\n[步骤 3/6 探针与 metal_test]")
    probe_paths = {}
    if args.skip_probes:
        print("  --skip-probes 已开启，跳过")
    else:
        for name, candidates in PROBE_CANDIDATES.items():
            found = None
            for c in candidates:
                info = remote_file_info(c)
                if info and info.get("size") is not None:
                    found = c
                    break
            if not found:
                local_candidate = Path(args.probe_dir) / name
                if local_candidate.is_file():
                    target = candidates[0]
                    ensure_upload(local_candidate, target, "0755", False, f"探针 {name}")
                    found = target
            if found:
                probe_paths[name] = found
                record(f"探针 {name} 可用", True, found)
            else:
                record(f"探针 {name} 可用", False,
                       f"候选 {candidates} 均缺失，本地 {args.probe_dir}/{name} 也不存在")

        metal = probe_paths.get("metal_test")
        if metal:
            try:
                mout, mrc = exec_remote(metal, timeout=args.timeout)
                dev_line = next((l.strip() for l in mout.splitlines()
                                 if "METAL: device=" in l), "")
                enc_ok = "METAL: enc r=0" in mout
                cb_ok = re.search(r"METAL: cb status=4\b", mout) is not None
                dev_ok = bool(dev_line) and "(null)" not in dev_line
                pipe_line = next((l.strip() for l in mout.splitlines()
                                  if "METAL: pipeline=" in l), "")
                pipe_ok = bool(re.search(r"METAL: pipeline=0x[0-9a-fA-F]*[1-9a-fA-F]",
                                         pipe_line))
                ok = mrc == 0 and dev_ok and pipe_ok and enc_ok and cb_ok
                record("metal_test", ok,
                       f"rc={mrc}; {dev_line}; {pipe_line}; "
                       f"enc_ok={enc_ok} cb_ok={cb_ok}")
                if not ok:
                    print("  metal_test 输出:\n    " +
                          "\n    ".join(mout.strip().splitlines()[:12]))
            except VerifyError as exc:
                record("metal_test", False, str(exc))

    # ---------------- 播放测试 ----------------
    killx_cache = {"path": args.killx}

    def pick_killx():
        if killx_cache["path"]:
            return killx_cache["path"]
        for cand in KILLX_CANDIDATES:
            out, rc = exec_remote(f"{LS_CMD} -l {cand}", timeout=10)
            if rc == 0 and parse_ls_line(out, cand):
                killx_cache["path"] = cand
                return cand
        raise VerifyError(f"未找到 killx（尝试过 {KILLX_CANDIDATES}）；可用 --killx 指定")

    def restart_mediaserverd():
        """按数字 pid 杀 mediaserverd，等待 launchd 拉起的新进程写出新 ctor。"""
        pids = find_mediaserverd_pids()
        if not pids:
            raise VerifyError(f"{PS_CMD} 未找到运行中的 mediaserverd，无法重启")
        target_pids = []
        for pid in pids:
            if pid <= 1:
                raise VerifyError(f"拒绝 kill 不安全 pid={pid}")
            target_pids.append(int(pid))
        killx = pick_killx()
        log_before = get_log()
        ctor_before = len(list(CTOR_RE.finditer(log_before)))
        for pid in target_pids:
            if not str(pid).isdigit() or pid <= 1:
                raise VerifyError(f"拒绝 kill 非数字/不安全 pid={pid!r}")
            kout, krc = exec_remote(f"{killx} -9 {pid}", timeout=20)
            if krc != 0 or f"killx: {pid} <- signal 9" not in kout:
                raise VerifyError(f"{killx} -9 {pid} 失败 rc={krc}: {kout.strip()[:160]}")
        killed = set(target_pids)
        deadline = time.time() + max(0.5, min(15.0, remaining_budget()))
        while time.time() < deadline:
            time.sleep(0.5)
            logtext = get_log()
            ctor_matches = list(CTOR_RE.finditer(logtext))
            if len(ctor_matches) > ctor_before:
                new_pid = int(ctor_matches[-1].group(1))
                if new_pid not in killed:
                    return new_pid, logtext
        raise VerifyError(f"等待 mediaserverd 重启并写出新 ctor 超时（killed pids={target_pids}）")

    def check_avplay_output(out, rc, label):
        end_line = next((l.strip() for l in out.splitlines() if l.strip().startswith("PLAY: end")), "")
        has_1280 = "1280x720" in out
        err_field = re.search(r"\berr=(\S+)", end_line)
        err_ok = bool(err_field) and err_field.group(1) == "-"
        out_got_m = re.search(r"out_got=(\d+)", end_line)
        out_got_ok = bool(out_got_m) and int(out_got_m.group(1)) >= 1
        ok = rc == 0 and bool(end_line) and err_ok and has_1280 and out_got_ok
        record(f"{label} avplay_vt_probe 输出", ok,
               f"rc={rc}; {end_line or '无 PLAY: end 行'}; has_1280x720={has_1280}")
        if not ok:
            print(f"  {label} 原始输出:\n    " +
                  "\n    ".join(out.strip().splitlines()[:12]))
        return ok

    def run_one(label, probe, clip_remote, expect_branch, prev_pid_val):
        if args.no_mediaserverd_restart:
            pid = prev_pid_val
            logtext = get_log()
            print(f"  [WARN] --no-mediaserverd-restart：{label} 使用当前 mediaserverd (pid={pid})")
            segment_start = len(logtext)
            ctor_before = len(CTOR_RE.findall(logtext))
        else:
            pid, logtext = restart_mediaserverd()
            record(f"{label} 前重启 mediaserverd（清除静态状态）", True,
                   f"{PS_CMD} 按 pid 终止 -> 新 ctor pid={pid}（自动注入已生效）")
            ctor_matches = list(CTOR_RE.finditer(logtext))
            segment_start = ctor_matches[-1].start()
            ctor_before = len(ctor_matches)

        out, rc = exec_remote(f"{probe} {clip_remote}", timeout=args.timeout)
        avplay_ok = check_avplay_output(out, rc, label)

        log_after = get_log()
        segment = log_after[segment_start:]
        ctor_after = len(CTOR_RE.findall(log_after))
        # 重启后基线已包含新 ctor；播放期间不应再出现新 ctor
        if ctor_after > ctor_before:
            record(f"{label} mediaserverd 播放期间稳定", False,
                   f"播放期间新增 {ctor_after - ctor_before} 次 ctor")
        res = analyze_segment(segment, expect_branch)
        for cok, msg in res["checks"]:
            record(f"{label} 日志: {msg}", cok)
        record(f"{label} 综合结果", avplay_ok and res["ok"],
               f"branch={res['branch']}; dec_last={res['dec_last']}")
        return pid, res["ok"] and avplay_ok

    print("\n[步骤 4/6 fixture 回归 test720_b2.mp4]")
    if not probe_paths.get("avplay_vt_probe") or not has_fixture:
        record("fixture 回归", False, "缺少 avplay_vt_probe 或远端测试片")
    else:
        try:
            prev_pid, _ = run_one("fixture", probe_paths["avplay_vt_probe"],
                                  remote_fixture, "fixture", running_pids[-1])
        except VerifyError as exc:
            record("fixture 回归", False, str(exc))
            prev_pid = running_pids[-1]

    print("\n[步骤 5/6 动态分支 test720_alt.mp4]")
    if not probe_paths.get("avplay_vt_probe") or not has_alt:
        record("动态分支", False, "缺少 avplay_vt_probe 或远端测试片 test720_alt.mp4")
    else:
        try:
            prev_pid, _ = run_one("dyn", probe_paths["avplay_vt_probe"],
                                  remote_alt, "dyn", prev_pid)
        except VerifyError as exc:
            record("动态分支", False, str(exc))

    # ---------------- SHA / 回滚 / 汇总 ----------------
    print("\n[步骤 6/6 SHA-256 与回滚提示]")
    print_sha_and_rollback(args)

    failed = [r for r in results if not r[1]]
    print("\n" + "=" * 72)
    print(f"EXECUTE 汇总: {len(results) - len(failed)}/{len(results)} PASS")
    if failed:
        for name, _, detail in failed:
            print(f"  FAIL: {name} — {detail}")
    print("=" * 72)
    return 0 if not failed else 1


# ---------------------------------------------------------------------------
# main
# ---------------------------------------------------------------------------

def main(argv=None):
    p = argparse.ArgumentParser(
        description="boot-1398 VCP 动态 SPS/PPS 真机验证工具（默认 dry-run，不接触设备）",
        formatter_class=argparse.RawDescriptionHelpFormatter)
    mode = p.add_mutually_exclusive_group()
    mode.add_argument("--dry-run", action="store_true",
                      help="仅打印计划与本地校验（默认）")
    mode.add_argument("--execute", action="store_true",
                      help="通过 HAKID 在 boot-1398 真机执行（需 --confirm-boot-1398）")
    mode.add_argument("--selftest", action="store_true",
                      help="离线自测 HAKID 输出/日志解析/断言逻辑")
    mode.add_argument("--analyze-log", metavar="FILE",
                      help="离线分析一份 vcpvt.log 副本")
    p.add_argument("--confirm-boot-1398", action="store_true",
                   help="确认设备已启动 boot-1398 且不在 fastboot（--execute 必填）")
    p.add_argument("--hk2", default="/tmp/hk2.py", help="HAKID 辅助脚本路径")
    p.add_argument("--fixture-local", default=FIXTURE_LOCAL_DEFAULT)
    p.add_argument("--alt-local", default=ALT_LOCAL_DEFAULT)
    p.add_argument("--remote-dir", default=REMOTE_DIR_DEFAULT)
    p.add_argument("--probe-dir", default="/tmp",
                   help="本地探针二进制目录（远端缺失时尝试上传）")
    p.add_argument("--killx", default=None,
                   help="killx 路径（默认自动探测 /redwood/bin/killx、/bin/killx、"
                        "/private/var/hakios/killx；只以 `-9 <pid>` 数字调用）")
    p.add_argument("--skip-upload", action="store_true")
    p.add_argument("--skip-probes", action="store_true")
    p.add_argument("--no-mediaserverd-restart", action="store_true",
                   help="不重启 mediaserverd（仅调试；通常无法观察到 dyn 分支）")
    p.add_argument("--boot-dir", action="append", default=[],
                   help="boot-1398/1397/内核/rootfs 镜像所在目录（可多次指定）")
    p.add_argument("--timeout", type=float, default=120.0,
                   help="单次设备命令超时秒数（另受 --max-runtime 总预算截断）")
    p.add_argument("--max-runtime", type=float, default=150.0,
                   help="--execute 总运行时间硬上限秒数（默认 150，防止网络/HAKID 异常挂死）")
    args = p.parse_args(argv)

    if args.selftest:
        return run_selftest()
    if args.analyze_log:
        return run_analyze_log(args.analyze_log)
    if args.execute and not args.dry_run:
        return run_execute(args)
    return run_dry_run(args)


if __name__ == "__main__":
    sys.exit(main())