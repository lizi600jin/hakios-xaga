#!/usr/bin/env python3
"""Validate an xaga V4L2 M21S capture against visible planar 8-bit I420."""
import argparse
from pathlib import Path
import re


def unpack(raw, width, height, pitch, rows):
    """Return the top-left visible rectangle of one uncompressed M21S frame."""
    if not (0 < width <= pitch and 0 < height <= rows and
            pitch % 16 == rows % 32 == width % 2 == height % 2 == 0):
        raise ValueError("invalid visible dimensions or storage alignment")
    if len(raw) != pitch * rows * 3 // 2:
        raise ValueError("storage extent does not match payload")
    linear = bytearray()
    for base, tile_height in ((0, 32), (pitch * rows, 16)):
        for y in range(height * tile_height // 32):
            band, line = divmod(y, tile_height)
            for x in range(0, width, 16):
                offset = base + (band * pitch + x) * tile_height + line * 16
                linear.extend(raw[offset:offset + min(width - x, 16)])
    size = width * height
    return linear[:size] + linear[size::2] + linear[size+1::2]


def verify(capture, reference, width, height):
    log = (capture / "result.log").read_text()
    fmt = re.search(r"^actual M21S (\d+)x(\d+) planes=1 pitch=(\d+),0 bytes=(\d+),0$", log, re.M)
    if not fmt or "captured" not in log.splitlines():
        raise ValueError("expected a successful single-plane M21S capture")
    cols, rows, pitch, size = map(int, fmt.groups())
    if "compose " in log and f"compose x=0 y=0 w={width} h={height}" not in log.splitlines():
        raise ValueError("unexpected visible rectangle")
    raw = (capture / "frame.raw").read_bytes()
    if size != len(raw) or cols != pitch:
        raise ValueError("unexpected storage dimensions")
    data = unpack(raw, width, height, pitch, rows)
    expected = reference.read_bytes()
    if len(data) != len(expected):
        raise ValueError("reference size mismatch")
    different = sum(a != b for a, b in zip(data, expected))
    if different:
        raise ValueError(f"{different} differences in {len(data)} bytes")
    print(f"PASS {capture.name} {width}x{height} storage={pitch}x{rows} visible={len(data)} differences=0")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("capture", type=Path)
    p.add_argument("reference", type=Path)
    p.add_argument("width", type=int)
    p.add_argument("height", type=int)
    args = p.parse_args()
    verify(args.capture, args.reference, args.width, args.height)
