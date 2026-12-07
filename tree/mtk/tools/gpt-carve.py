#!/usr/bin/env python3
"""
Take space off the end of a partition and put a new one in its place, in a GPT read from the
phone:

  tools/gpt-carve.py <gpt-primary.bin> <gpt-secondary.bin> <total-lba>
                     [--shrink userdata] [--name xnusys] [--gib 4] [--lba-size N]

Writes the new primary and secondary images beside the originals (`<path>.new`); nothing touches
the phone. Everything else -- every other entry, the disk GUID, the entry order -- is left
exactly as it was.

The new partition is where userland/system.apfs lives, so that mtkloader can read it straight off
the flash (mtk/loader/ufs.h on the MT6895, mtk/loader/msdc.h on the MT6768) and hand it to XNU as
/dev/md0. How much to take depends on the phone: the X6826B had 4 GiB to give, the XAGA's userdata
is 106 GiB, so --gib 2.5 leaves room for the 2.3 GiB image and keeps the rest usable.

The logical block size is NOT assumed. A disk's GPT is addressed in the disk's own logical blocks,
and those are not always 512 bytes: on the XAGA they are 4096, which is why a 512-byte read of
LBA 1 comes back zeros (the header is at offset 4096, sector 8). Getting this wrong reads the
entry array from the wrong place and writes a header that describes nothing, so the size is
detected from where the header actually sits and cross-checked against the disk's total -- and the
tool refuses to run when the two disagree.
"""
import argparse
import binascii
import struct
import sys
import uuid

# Fallbacks only; the real value is detected (see detect_lba) or given with --lba-size.
SECTOR = 512
NEW_TYPE = uuid.UUID("0fc63daf-8483-4772-8e79-3d69d8477de4")   # Linux filesystem data
ALIGN_BYTES = 1 << 20                   # 1 MiB, in bytes; turned into blocks once the size is known

# Defaults: the X6826B's own carve, so an existing invocation keeps making the same image.
SHRINK = "userdata"
NEW_NAME = "xnusys"
NEW_GIB = 4

GPT_SIGNATURE = b"EFI PART"
GPT_HEADER_MIN = 92                     # revision 1.0's header length


def crc32(b):
    return binascii.crc32(b) & 0xffffffff


def die(why):
    """A problem with the arguments or with this phone's GPT, not a bug in the tool."""
    print(f"gpt-carve: {why}", file=sys.stderr)
    raise SystemExit(1)


def name_of(entry):
    return entry[56:128].decode("utf-16-le").rstrip("\0")


def parse(hdr):
    sig, rev, hsize, hcrc, _, mylba, altlba, first, last = struct.unpack_from("<8sIIIIQQQQ", hdr, 0)
    guid = hdr[56:72]
    entlba, nent, entsize, entcrc = struct.unpack_from("<QIII", hdr, 72)
    if sig != GPT_SIGNATURE:
        die("not a GPT header")
    return dict(rev=rev, hsize=hsize, mylba=mylba, altlba=altlba, first=first, last=last,
                guid=guid, entlba=entlba, nent=nent, entsize=entsize, hcrc=hcrc, entcrc=entcrc)


def header_crc_ok(hdr, h):
    body = bytearray(hdr[:h["hsize"]])
    struct.pack_into("<I", body, 16, 0)
    return crc32(bytes(body)) == h["hcrc"]


def detect_lba(pri, total_lba):
    """
    The header is at LBA 1, so its offset in the dump IS the block size -- once it is found.
    A dump can legitimately contain other copies of the string (unused entries do not, but a
    protective MBR's boot code could), so every candidate is checked: the header has to parse,
    its CRC has to hold, it has to say it is LBA 1 itself, and the disk size it reports has to
    match the total it was given. Exactly one candidate survives.
    """
    found = []
    at = pri.find(GPT_SIGNATURE)
    while at >= 0:
        if at >= GPT_HEADER_MIN:
            try:
                h = parse(pri[at:at + GPT_HEADER_MIN])
            except (struct.error, SystemExit):
                h = None
            if h and header_crc_ok(pri[at:at + h["hsize"]], h):
                found.append((at, h))
        at = pri.find(GPT_SIGNATURE, at + 1)

    good = [(off, h) for off, h in found if h["mylba"] == 1 and h["altlba"] + 1 == total_lba]
    if len(good) == 1:
        return good[0][0], good[0][1]
    if not good:
        if not found:
            die("no GPT header with a valid CRC in the primary dump: it was not read at the "
                "right offset, or it is a dump of something that is not a GPT disk")
        off, h = found[0]
        die(f"the header at offset {off} says the disk ends at LBA {h['altlba'] + 1}, "
            f"but it was given {total_lba}: the wrong total, or the wrong disk")
    die(f"{len(good)} headers fit (offsets {[o for o, _ in good]}): "
        f"pass --lba-size to say which one this disk uses")


def build_header(h, entries, mylba, altlba, entlba, lba):
    out = bytearray(h["hsize"])
    struct.pack_into("<8sIIII", out, 0, GPT_SIGNATURE, h["rev"], h["hsize"], 0, 0)
    struct.pack_into("<QQQQ", out, 24, mylba, altlba, h["first"], h["last"])
    out[56:72] = h["guid"]
    struct.pack_into("<QIII", out, 72, entlba, h["nent"], h["entsize"], crc32(entries))
    struct.pack_into("<I", out, 16, crc32(bytes(out)))
    # The rest of LBA 1 is reserved and stays zero; the caller writes this back at its offset.
    return bytes(out)


def main():
    ap = argparse.ArgumentParser(description="carve a partition for the system image out of another")
    ap.add_argument("primary", help="the GPT's primary header+entries as read off the phone")
    ap.add_argument("secondary", help="the GPT's backup copy, ditto")
    ap.add_argument("total", type=int, help="how many logical blocks the disk has")
    ap.add_argument("--shrink", default=SHRINK, help=f"the partition to take the space from (default {SHRINK})")
    ap.add_argument("--name", default=NEW_NAME, help=f"what to call the new partition (default {NEW_NAME})")
    ap.add_argument("--gib", type=float, default=NEW_GIB, help=f"how large it should be (default {NEW_GIB})")
    ap.add_argument("--lba-size", type=int, default=0,
                    help="bytes per logical block; detected from the dump when omitted")
    args = ap.parse_args()
    pri_path, sec_path, total = args.primary, args.secondary, args.total

    pri = bytearray(open(pri_path, "rb").read())
    sec = bytearray(open(sec_path, "rb").read())

    # ---- the block size, and the header that defines the rest ----
    if args.lba_size:
        lba = args.lba_size
        hoff = lba
        if pri[hoff:hoff + 8] != GPT_SIGNATURE:
            die(f"no GPT header at offset {hoff}, which --lba-size {lba} says LBA 1 is")
        h = parse(pri[hoff:hoff + GPT_HEADER_MIN])
        if h["mylba"] != 1 or h["altlba"] + 1 != total:
            die(f"the header at offset {hoff} describes a disk of {h['altlba'] + 1} blocks, "
                f"not {total}: --lba-size or the total is wrong")
    else:
        lba, h = detect_lba(pri, total)
        hoff = lba
    print(f"logical block {lba} bytes, {total} blocks = {total * lba / 2**30:.2f} GiB")

    esz, nent = h["entsize"], h["nent"]
    align = ALIGN_BYTES // lba

    # ---- the entry array, from where the header says it is ----
    eoff = h["entlba"] * lba
    if eoff + nent * esz > len(pri):
        die(f"the entry array at block {h['entlba']} (offset {eoff}) runs past the "
            f"{len(pri)}-byte dump: the dump is too short")
    ents = bytes(pri[eoff:eoff + nent * esz])
    if crc32(ents) != h["entcrc"]:
        die("the entry array does not match its checksum: the GPT was read badly")

    entries = [bytearray(ents[i * esz:(i + 1) * esz]) for i in range(nent)]
    used = [(name_of(e), *struct.unpack_from("<QQ", e, 32)) for e in entries if e[0:16] != b"\0" * 16]
    print(f"{len(used)} partitions, last usable block {h['last']}")

    try:
        victim = next(i for i, e in enumerate(entries) if name_of(e) == args.shrink)
    except StopIteration:
        die(f"no partition called {args.shrink} in this GPT")
    try:
        free = next(i for i, e in enumerate(entries) if e[0:16] == b"\0" * 16)
    except StopIteration:
        die("no free entry left in the GPT to put the new partition in")

    new_blocks = int(args.gib * 2 ** 30) // lba
    if new_blocks <= align:
        die(f"--gib {args.gib} is too small to be a partition on {lba}-byte blocks")

    vstart, vend = struct.unpack_from("<QQ", entries[victim], 32)
    print(f"{args.shrink}: {vstart}..{vend} ({(vend - vstart + 1) * lba / 2**30:.2f} GiB), entry {victim}")

    new_start = (vend + 1 - new_blocks) & ~(align - 1)
    new_end = vend
    if new_start <= vstart + align:
        die(f"{args.shrink} is {(vend - vstart + 1) * lba / 2**30:.2f} GiB and --gib {args.gib} "
            f"does not fit in it: use a smaller --gib")
    for nm, s, e in used:
        if nm != args.shrink and not (e < new_start or s > new_end):
            die(f"{nm} is in the way ({s}..{e})")

    struct.pack_into("<QQ", entries[victim], 32, vstart, new_start - 1)
    e = entries[free]
    e[0:16] = NEW_TYPE.bytes_le
    e[16:32] = uuid.uuid4().bytes_le
    struct.pack_into("<QQQ", e, 32, new_start, new_end, 0)
    e[56:128] = args.name.encode("utf-16-le").ljust(72, b"\0")

    print(f"{args.shrink}: {vstart}..{new_start - 1} ({(new_start - vstart) * lba / 2**30:.2f} GiB)")
    print(f"{args.name}:   {new_start}..{new_end} ({(new_end - new_start + 1) * lba / 2**30:.2f} GiB), entry {free}")

    new_ents = b"".join(bytes(x) for x in entries)

    # ---- the primary: header at LBA 1, entries where the old header put them ----
    pri[eoff:eoff + len(new_ents)] = new_ents
    pri[hoff:hoff + h["hsize"]] = build_header(h, new_ents, 1, total - 1, h["entlba"], lba)

    # ---- the backup: it lives at the end of the disk, so its offsets come from its own dump ----
    #
    # The backup dump is the last `len(sec) // lba` blocks, so its first block is
    # total - that count. Both the header and the array are located through the blocks the
    # header itself names, never by counting backwards from the end: on the XAGA the array is
    # seven blocks before the header, not one.
    s = parse(sec[sec.find(GPT_SIGNATURE):sec.find(GPT_SIGNATURE) + GPT_HEADER_MIN])
    s_first = total - len(sec) // lba
    shoff = (s["mylba"] - s_first) * lba
    seoff = (s["entlba"] - s_first) * lba
    if shoff < 0 or seoff < 0 or seoff + nent * esz > len(sec):
        die(f"the backup dump does not cover the blocks its own header names "
            f"(header at {s['mylba']}, entries at {s['entlba']}, dump starts at {s_first}): "
            f"read the last {len(sec) // lba} blocks of the disk")
    if crc32(sec[seoff:seoff + nent * esz]) != s["entcrc"]:
        die("the backup's entry array does not match its checksum: the backup was read badly")

    sec[seoff:seoff + len(new_ents)] = new_ents
    sec[shoff:shoff + s["hsize"]] = build_header(s, new_ents, total - 1, 1, s["entlba"], lba)

    open(pri_path + ".new", "wb").write(bytes(pri))
    open(sec_path + ".new", "wb").write(bytes(sec))
    print(f"written: {pri_path}.new ({len(pri)} B, blocks 0..{len(pri) // lba - 1}), "
          f"{sec_path}.new ({len(sec)} B, blocks {s_first}..{total - 1})")


if __name__ == "__main__":
    main()
