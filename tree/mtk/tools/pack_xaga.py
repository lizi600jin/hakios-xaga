#!/usr/bin/env python3
"""
pack_xaga.py: Reproducible xaga (MT6895) boot image packer, inspector, and verifier.

Wraps xnuloader/mkpayload.py and mtk/tools/chainboot.py (--partition-size 64M),
prints and checks the embedded XNU boot-args before flashing, emits a SHA-256
manifest (<out>.manifest.json), and optionally proves byte-for-byte reproducibility.

Subcommands:
  pack     Build payload-<tag>.bin + boot-<tag>.img + boot-<tag>.manifest.json
  inspect  Inspect any xaga boot image (SHA-256, embedded boot-args, XNUP entries)
  verify   Verify a boot image against its .manifest.json
"""
import argparse
import datetime
import gzip
import hashlib
import json
import os
import re
import struct
import subprocess
import sys
import tempfile

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.abspath(os.path.join(SCRIPT_DIR, "..", ".."))
TRIAL_ROOT = os.path.join(REPO_ROOT, "logs", "ufs-apfs-fstree-root-736")

DEFAULT_MKPAYLOAD = os.path.join(REPO_ROOT, "xnuloader", "mkpayload.py")
DEFAULT_CHAINBOOT = os.path.join(SCRIPT_DIR, "chainboot.py")
DEFAULT_KVER_TOOL = os.path.join(REPO_ROOT, "tools", "kernel-version.py")
DEFAULT_ANDROID_BOOT = os.path.join(REPO_ROOT, "backup", "boot_a_stock_real.img")
DEFAULT_ANDROID_BOOT_ALT = os.path.join(REPO_ROOT, "backup", "boot_a_magisk.img")
DEFAULT_LOADER = os.path.join(TRIAL_ROOT, "build", "loader-out", "loader.bin")
DEFAULT_KERNEL = os.path.join(
    TRIAL_ROOT,
    "kernel-src",
    "BUILD",
    "obj",
    "DEVELOPMENT_ARM64_BCM2837",
    "mach.development.bcm2837",
)
DEFAULT_RAMDISK = os.path.join(REPO_ROOT, "userland", "root.apfs")
DEFAULT_OUT_DIR = os.path.join(TRIAL_ROOT, "trial736")
DEFAULT_PARTITION_SIZE = "64M"
CHAIN_OFFSET = 0x40000
V34_PAGE = 4096


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def file_record(path: str) -> dict:
    ap = os.path.abspath(path)
    return {
        "path": ap,
        "size": os.path.getsize(ap),
        "sha256": sha256_file(ap),
    }


def git_head(repo_dir: str) -> str:
    try:
        r = subprocess.run(
            ["git", "-C", repo_dir, "rev-parse", "--short=12", "HEAD"],
            capture_output=True,
            text=True,
            check=True,
        )
        return r.stdout.strip()
    except (OSError, subprocess.CalledProcessError):
        return ""


def parse_xnup(payload: bytes) -> list:
    if len(payload) < 8:
        return []
    magic, body_sz = struct.unpack_from("<II", payload, 0)
    if magic != 0x50554E58:  # "XNUP"
        return []
    entries = []
    off = 8
    limit = min(len(payload), 8 + body_sz)
    while off + 24 <= limit:
        raw_name, esz, _res = struct.unpack_from("<16sII", payload, off)
        name = raw_name.split(b"\x00", 1)[0].decode("ascii", "replace")
        if not name:
            break
        data = payload[off + 24 : off + 24 + esz]
        rec = {
            "name": name,
            "size": esz,
            "sha256": sha256_bytes(data),
        }
        if esz <= 256 and name in ("cmdline", "kernel.ver", "physbase", "rdres", "usb", "checkpoint"):
            rec["text"] = data.rstrip(b"\x00").decode("ascii", "replace")
        entries.append(rec)
        off += 24 + ((esz + 15) & ~15)
    return entries


def extract_boot_args(loader_region: bytes) -> str:
    # mtkloader embeds XNU_BOOT_ARGS as a NUL-terminated string starting with "rd=md0 "
    # (or inside "boot-args: rd=md0 ..."). Prefer the standalone bare boot-args string.
    # boot-args end at NUL *or* a newline (mtkloader's XNU_BOOT_ARGS is followed by "\nframebuffer")
    candidates = re.findall(rb"rd=md0 [ -~\n]{16,1024}", loader_region)
    if not candidates:
        return ""
    # Prefer the longest exact bare string (not prefixed by "boot-args: ")
    bare = []
    for m in re.finditer(rb"\x00(rd=md0 [ -~]{16,1024})\x00", loader_region):
        bare.append(m.group(1).decode("ascii", "replace"))
    if bare:
        return max(bare, key=len)
    return max((c.decode("ascii", "replace") for c in candidates), key=len)


def inspect_boot_image(boot_path: str) -> dict:
    raw = open(boot_path, "rb").read()
    if raw[:8] != b"ANDROID!":
        raise ValueError(f"{boot_path}: missing ANDROID! magic")
    hver = struct.unpack_from("<I", raw, 40)[0]
    hsize = struct.unpack_from("<I", raw, 20)[0]
    if hver not in (3, 4) or hsize not in (1580, 1584):
        raise ValueError(f"{boot_path}: unsupported boot header v{hver} (hsize={hsize})")

    ksize = struct.unpack_from("<I", raw, 8)[0]
    rsize = struct.unpack_from("<I", raw, 12)[0]
    sig_size = struct.unpack_from("<I", raw, 1580)[0] if hver == 4 else 0

    def pages(n: int) -> int:
        return (n + V34_PAGE - 1) // V34_PAGE * V34_PAGE

    off = V34_PAGE
    kernel_gz = raw[off : off + ksize]
    off += pages(ksize)
    ramdisk_android = raw[off : off + rsize]
    off += pages(rsize)
    sig = raw[off : off + sig_size]

    blob = gzip.decompress(kernel_gz) if kernel_gz[:2] == b"\x1f\x8b" else kernel_gz
    if len(blob) < CHAIN_OFFSET + 0x40 or blob[0x38:0x3C] != b"ARM\x64":
        raise ValueError(f"{boot_path}: decompressed kernel is not a chainboot image")

    linux_size = struct.unpack_from("<Q", blob, 0x28)[0]
    payload_off = struct.unpack_from("<Q", blob, 0x30)[0]

    loader_padded = blob[:CHAIN_OFFSET]
    loader_trimmed = loader_padded.rstrip(b"\x00")
    linux_img = blob[CHAIN_OFFSET : CHAIN_OFFSET + linux_size]
    payload = blob[payload_off:] if payload_off and payload_off < len(blob) else b""

    boot_args = extract_boot_args(loader_padded)
    xnup_entries = parse_xnup(payload)

    return {
        "boot_img": {
            "path": os.path.abspath(boot_path),
            "size": len(raw),
            "sha256": sha256_bytes(raw),
            "header_version": hver,
            "kernel_gz_size": ksize,
            "android_ramdisk_size": rsize,
            "android_ramdisk_sha256": sha256_bytes(ramdisk_android),
            "avb_sig_size": sig_size,
            "avb_sig_sha256": sha256_bytes(sig) if sig else "",
        },
        "embedded": {
            "loader_padded_size": len(loader_padded),
            "loader_trimmed_size": len(loader_trimmed),
            "loader_padded_sha256": sha256_bytes(loader_padded),
            "android_image_size": len(linux_img),
            "android_image_sha256": sha256_bytes(linux_img),
            "payload_offset": payload_off,
            "payload_size": len(payload),
            "payload_sha256": sha256_bytes(payload) if payload else "",
            "boot_args": boot_args,
            "boot_args_tokens": boot_args.split() if boot_args else [],
            "payload_entries": xnup_entries,
        },
    }


def resolve_kernel_version(explicit: str) -> str:
    if explicit:
        return explicit
    if os.path.isfile(DEFAULT_KVER_TOOL):
        try:
            r = subprocess.run(
                [sys.executable, DEFAULT_KVER_TOOL],
                capture_output=True,
                text=True,
                check=True,
            )
            return r.stdout.strip()
        except (OSError, subprocess.CalledProcessError):
            pass
    return ""


def run_pack_once(
    android_boot: str,
    loader: str,
    kernel: str,
    ramdisk: str,
    payload_out: str,
    boot_out: str,
    kernel_version: str,
    partition_size: str,
    cmdline: str = "",
) -> None:
    mk_cmd = [
        sys.executable,
        DEFAULT_MKPAYLOAD,
        "-o",
        payload_out,
        f"kernel={kernel}",
        f"ramdisk={ramdisk}",
    ]
    if cmdline:
        mk_cmd += ["--cmdline", cmdline]
    if kernel_version:
        mk_cmd += ["--kernel-version", kernel_version]
    else:
        mk_cmd += ["--no-version"]
    subprocess.run(mk_cmd, check=True)

    cb_cmd = [
        sys.executable,
        DEFAULT_CHAINBOOT,
        android_boot,
        loader,
        boot_out,
        payload_out,
        "--partition-size",
        partition_size,
    ]
    subprocess.run(cb_cmd, check=True)


def print_inspection(info: dict) -> None:
    bi = info["boot_img"]
    em = info["embedded"]
    print(f"boot_img   : {bi['path']}")
    print(f"  size     : {bi['size']} bytes ({bi['size'] / (1 << 20):.2f} MiB), header v{bi['header_version']}")
    print(f"  sha256   : {bi['sha256']}")
    print(f"  ramdisk  : {bi['android_ramdisk_size']} bytes (sha256 {bi['android_ramdisk_sha256'][:16]}...)")
    print(f"embedded   :")
    print(f"  loader   : {em['loader_trimmed_size']} bytes trimmed (padded sha256 {em['loader_padded_sha256'][:16]}...)")
    print(f"  Image    : {em['android_image_size']} bytes (sha256 {em['android_image_sha256'][:16]}...)")
    print(f"  payload  : {em['payload_size']} bytes @ {em['payload_offset']:#x} (sha256 {em['payload_sha256'][:16]}...)")
    for ent in em["payload_entries"]:
        txt = f" = {ent['text']!r}" if "text" in ent else ""
        print(f"    - {ent['name']:12s} {ent['size']:10d} bytes  sha256={ent['sha256'][:16]}...{txt}")
    print(f"  boot-args: {em['boot_args'] or '<NOT FOUND>'}")


def cmd_pack(args: argparse.Namespace) -> int:
    android_boot = args.android_boot
    if not android_boot:
        android_boot = (
            DEFAULT_ANDROID_BOOT
            if os.path.isfile(DEFAULT_ANDROID_BOOT)
            else DEFAULT_ANDROID_BOOT_ALT
        )
    for label, path in [
        ("android_boot", android_boot),
        ("loader", args.loader),
        ("kernel", args.kernel),
        ("ramdisk", args.ramdisk),
    ]:
        if not os.path.isfile(path):
            print(f"ERROR: missing {label}: {path}", file=sys.stderr)
            return 2

    os.makedirs(args.out_dir, exist_ok=True)
    payload_out = args.payload_out or os.path.join(args.out_dir, f"payload-{args.tag}.bin")
    boot_out = args.out or os.path.join(args.out_dir, f"boot-{args.tag}.img")
    manifest_out = args.manifest or (os.path.splitext(boot_out)[0] + ".manifest.json")

    pinned_kver = args.kernel_version
    if args.from_manifest:
        with open(args.from_manifest, "r", encoding="utf-8") as f:
            ref_m = json.load(f)
        if not pinned_kver:
            pinned_kver = ref_m.get("kernel_version", "")
            if not pinned_kver:
                for ent in ref_m.get("embedded", {}).get("payload_entries", []):
                    if ent.get("name") == "kernel.ver" and ent.get("text"):
                        pinned_kver = ent["text"]
                        break
        if pinned_kver:
            print(f"pack_xaga: pinned kernel_version from {args.from_manifest}: {pinned_kver}")

    kver = "" if args.no_version else resolve_kernel_version(pinned_kver)

    if os.path.isfile(manifest_out):
        try:
            old_m = json.load(open(manifest_out, "r", encoding="utf-8"))
            old_kver = old_m.get("kernel_version", "")
            if not old_kver:
                for ent in old_m.get("embedded", {}).get("payload_entries", []):
                    if ent.get("name") == "kernel.ver" and ent.get("text"):
                        old_kver = ent["text"]
                        break
            if old_kver and kver and old_kver != kver:
                print(
                    f"NOTE: existing manifest had kernel_version={old_kver!r}, current is {kver!r}.\n"
                    f"      To reproduce the old image bit-for-bit, pass:\n"
                    f"      --kernel-version {old_kver!r}  (or --from-manifest {manifest_out})",
                    file=sys.stderr,
                )
        except (OSError, ValueError):
            pass

    run_pack_once(
        android_boot=android_boot,
        loader=args.loader,
        kernel=args.kernel,
        ramdisk=args.ramdisk,
        payload_out=payload_out,
        boot_out=boot_out,
        kernel_version=kver,
        partition_size=args.partition_size,
        cmdline=args.cmdline,
    )

    info = inspect_boot_image(boot_out)
    tokens = set(info["embedded"]["boot_args_tokens"])

    # Check forbidden / required boot-args
    errors = []
    for bad in args.forbid_arg:
        if bad in tokens:
            errors.append(f"forbidden boot-arg present: {bad!r}")
    for req in args.require_arg:
        if req not in tokens:
            errors.append(f"required boot-arg missing: {req!r}")
    if "bl=1" in tokens and "bl=1" not in args.forbid_arg:
        print("WARNING: deprecated 'bl=1' found in embedded boot-args (blocks ktz8863a /dev/hakios-backlight)!",
              file=sys.stderr)

    repro_ok = None
    if args.check_repro:
        with tempfile.TemporaryDirectory(prefix="pack_xaga_repro_") as td:
            p2 = os.path.join(td, "payload2.bin")
            b2 = os.path.join(td, "boot2.img")
            run_pack_once(
                android_boot=android_boot,
                loader=args.loader,
                kernel=args.kernel,
                ramdisk=args.ramdisk,
                payload_out=p2,
                boot_out=b2,
                kernel_version=kver,
                partition_size=args.partition_size,
                cmdline=args.cmdline,
            )
            h1 = info["boot_img"]["sha256"]
            h2 = sha256_file(b2)
            p1h = sha256_file(payload_out)
            p2h = sha256_file(p2)
            repro_ok = (h1 == h2) and (p1h == p2h)
            if not repro_ok:
                errors.append(
                    f"reproducibility check FAILED: boot {h1} != {h2} or payload {p1h} != {p2h}"
                )

    manifest = {
        "schema": "hakios-xaga-manifest/v1",
        "tag": args.tag,
        "created_utc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "git_head": git_head(REPO_ROOT),
        "partition_size": args.partition_size,
        "kernel_version": kver,
        "reproducible_verified": repro_ok,
        "inputs": {
            "android_boot": file_record(android_boot),
            "loader": file_record(args.loader),
            "kernel": file_record(args.kernel),
            "ramdisk": file_record(args.ramdisk),
        },
        "outputs": {
            "boot_img": info["boot_img"],
            "payload_bin": file_record(payload_out),
        },
        "embedded": info["embedded"],
    }

    with open(manifest_out, "w", encoding="utf-8") as f:
        json.dump(manifest, f, indent=2, sort_keys=True)
        f.write("\n")

    print("\n=== pack_xaga summary ===")
    print_inspection(info)
    print(f"manifest   : {os.path.abspath(manifest_out)}")
    if repro_ok is not None:
        print(f"repro      : {'PASS (byte-for-byte identical)' if repro_ok else 'FAIL'}")

    if errors:
        for e in errors:
            print(f"ERROR: {e}", file=sys.stderr)
        return 1
    return 0


def cmd_inspect(args: argparse.Namespace) -> int:
    info = inspect_boot_image(args.boot_img)
    print_inspection(info)
    if args.write_manifest:
        manifest = {
            "schema": "hakios-xaga-manifest/v1",
            "tag": os.path.splitext(os.path.basename(args.boot_img))[0],
            "created_utc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
            "git_head": git_head(REPO_ROOT),
            "reproducible_verified": None,
            "outputs": {
                "boot_img": info["boot_img"],
            },
            "embedded": info["embedded"],
        }
        with open(args.write_manifest, "w", encoding="utf-8") as f:
            json.dump(manifest, f, indent=2, sort_keys=True)
            f.write("\n")
        print(f"wrote manifest: {os.path.abspath(args.write_manifest)}")
    return 0


def cmd_verify(args: argparse.Namespace) -> int:
    with open(args.manifest, "r", encoding="utf-8") as f:
        m = json.load(f)
    boot_path = args.boot_img or m["outputs"]["boot_img"]["path"]
    if not os.path.isfile(boot_path):
        print(f"FAIL: boot image not found: {boot_path}", file=sys.stderr)
        return 1
    live = inspect_boot_image(boot_path)

    mismatches = []
    want_bi = m["outputs"]["boot_img"]
    got_bi = live["boot_img"]
    for k in ("size", "sha256", "header_version", "android_ramdisk_sha256"):
        if want_bi.get(k) != got_bi.get(k):
            mismatches.append(f"boot_img.{k}: expected {want_bi.get(k)!r}, got {got_bi.get(k)!r}")

    want_em = m["embedded"]
    got_em = live["embedded"]
    for k in ("boot_args", "loader_padded_sha256", "android_image_sha256", "payload_sha256"):
        if want_em.get(k) != got_em.get(k):
            mismatches.append(f"embedded.{k}: expected {want_em.get(k)!r}, got {got_em.get(k)!r}")

    if "payload_bin" in m.get("outputs", {}) and os.path.isfile(m["outputs"]["payload_bin"]["path"]):
        pb = m["outputs"]["payload_bin"]
        got_pb_sha = sha256_file(pb["path"])
        if got_pb_sha != pb["sha256"]:
            mismatches.append(f"payload_bin.sha256: expected {pb['sha256']}, got {got_pb_sha}")

    if mismatches:
        print("VERIFY FAIL:")
        for mm in mismatches:
            print(f"  - {mm}")
        return 1

    print(f"VERIFY PASS: {boot_path}")
    print(f"  sha256   : {got_bi['sha256']}")
    print(f"  boot-args: {got_em['boot_args']}")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Reproducible xaga boot image packer & verifier")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_pack = sub.add_parser("pack", help="Pack payload + boot.img + manifest.json")
    p_pack.add_argument("--tag", required=True, help="Build tag, e.g. 978b or 979")
    p_pack.add_argument("--android-boot", default="", help="Stock/base Android boot_a.img")
    p_pack.add_argument("--loader", default=DEFAULT_LOADER, help="Compiled loader.bin")
    p_pack.add_argument("--kernel", default=DEFAULT_KERNEL, help="Compiled XNU kernel Mach-O")
    p_pack.add_argument("--ramdisk", default=DEFAULT_RAMDISK, help="Root APFS ramdisk image")
    p_pack.add_argument("--out-dir", default=DEFAULT_OUT_DIR, help="Output directory")
    p_pack.add_argument("--out", default="", help="Override output boot.img path")
    p_pack.add_argument("--payload-out", default="", help="Override output payload.bin path")
    p_pack.add_argument("--manifest", default="", help="Override output manifest.json path")
    p_pack.add_argument("--partition-size", default=DEFAULT_PARTITION_SIZE, help="Boot partition size (default 64M)")
    p_pack.add_argument("--kernel-version", default="", help="Explicit kernel.ver string")
    p_pack.add_argument("--from-manifest", default="", help="Pin kernel.ver from an existing .manifest.json for cross-time reproduction")
    p_pack.add_argument("--no-version", action="store_true", help="Omit kernel.ver entry")
    p_pack.add_argument("--cmdline", default="", help="Optional XNUP cmdline override")
    p_pack.add_argument("--forbid-arg", action="append", default=[], help="Fail if this boot-arg token is present (repeatable)")
    p_pack.add_argument("--require-arg", action="append", default=[], help="Fail if this boot-arg token is absent (repeatable)")
    p_pack.add_argument("--check-repro", action="store_true", help="Pack twice and assert identical SHA-256")
    p_pack.set_defaults(func=cmd_pack)

    p_insp = sub.add_parser("inspect", help="Inspect an existing xaga boot.img")
    p_insp.add_argument("boot_img", help="Path to boot-*.img")
    p_insp.add_argument("--write-manifest", default="", help="Optionally write a manifest.json for this image")
    p_insp.set_defaults(func=cmd_inspect)

    p_ver = sub.add_parser("verify", help="Verify boot.img against a manifest.json")
    p_ver.add_argument("manifest", help="Path to .manifest.json")
    p_ver.add_argument("--boot-img", default="", help="Override boot.img path (default: path in manifest)")
    p_ver.set_defaults(func=cmd_verify)

    args = ap.parse_args()
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
