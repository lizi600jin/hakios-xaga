#!/usr/bin/env python3
"""Prepare fixed-width loader copies for the LocalStorage ramfs A/B."""

import argparse
import hashlib
import json
import re
from pathlib import Path


def prepare(manifest_path, output_dir):
    manifest = json.loads(manifest_path.read_text())
    record = manifest["inputs"]["loader"]
    loader = Path(record["path"]).read_bytes()
    if hashlib.sha256(loader).hexdigest() != record["sha256"]:
        raise ValueError("loader SHA256 differs from the manifest")

    old_args = manifest["embedded"]["boot_args"].encode("ascii")
    tokens = old_args.split()
    if tokens[:1] != [b"rd=md0"] or tokens.count(b"mtk_ufs_twoblock=1") != 1:
        raise ValueError("manifest does not describe the expected rd=md0 boot")
    if any(token.startswith(b"localstorage_bindfs=") for token in tokens):
        raise ValueError("use an unmodified manifest as the baseline")

    arg_slots = [match.start() for match in re.finditer(re.escape(old_args), loader)]
    if len(arg_slots) != 2:
        raise ValueError(f"expected two exact boot-args copies, found {len(arg_slots)}")
    bare = [
        offset for offset in arg_slots
        if offset > 0 and loader[offset - 1] == 0 and loader[offset + len(old_args):][:1] == b"\0"
    ]
    if len(bare) != 1:
        raise ValueError("could not identify the NUL-terminated runtime boot-args copy")

    common = [
        b"mtk_ufs_twoblock=0" if token == b"mtk_ufs_twoblock=1" else token
        for token in tokens if not token.startswith((b"var_hfs=", b"var_store="))
    ]
    results = []
    for arm, value in (("A", b"0"), ("B", b"1")):
        new_args = b" ".join(common + [b"localstorage_bindfs=" + value])
        if len(new_args) > len(old_args):
            raise ValueError("new boot-args exceed the existing string slots")
        patched = bytearray(loader)
        for offset in arg_slots:
            patched[offset:offset + len(old_args)] = new_args.ljust(len(old_args), b" ")
        results.append((arm, bytes(patched)))

    output_dir.mkdir(parents=True)
    for arm, data in results:
        path = output_dir / f"loader-{arm}.bin"
        path.write_bytes(data)
        print(f"{hashlib.sha256(data).hexdigest()}  {path}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("manifest", type=Path, help="unmodified boot-ab.manifest.json")
    parser.add_argument("output_dir", type=Path, help="new directory for loader-A.bin and loader-B.bin")
    args = parser.parse_args()
    try:
        prepare(args.manifest, args.output_dir)
    except (OSError, KeyError, ValueError) as exc:
        parser.exit(1, f"{parser.prog}: {exc}\n")


if __name__ == "__main__":
    main()
