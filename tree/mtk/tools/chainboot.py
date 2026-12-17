#!/usr/bin/env python3
"""
Put a bare-metal program in front of Android's kernel in a boot image (header v2 or v4).

  chainboot.py <android-boot.img> <program.bin> <out.img> [payload.bin] [--partition-size SIZE]

Header v3/v4 (Pixel 6 and later, Redmi Note 11T Pro/xaga and other newer devices) is parsed by
the AOSP layout: kernel_size at 8, ramdisk_size at 12, os_version at 16, header_size at 20
(1580 for v3, 1584 for v4), header_version at 40, a 1536-byte cmdline from 44 and, v4 only, a
signature_size at 1580 followed after the paged kernel and ramdisk by that many bytes of AVB
signature (magic AVB0). The page size is fixed at 4096 - the header has no page_size field.
Header v2 is parsed as before: sizes at 8..36, page_size at 36, header_version at 40, the
components kernel, ramdisk, second, recovery_dtbo, dtb, and the sha1 over them at 576.

LK decompresses the kernel to 0x40080000 and enters it there. The new kernel is gzip of:
program.bin, padded to CHAIN_OFFSET, then Android's own (uncompressed) Image. The program runs
first and then moves the Image down to 0x40080000 and starts it (mtkloader/fbdiag.c). An optional
payload (mtkloader's "XNUP") follows the Image, 16-aligned. The program's own arm64 header gets
the Image's length in res2 (0x28), the payload's offset in res3 (0x30) and a covering image_size.
Everything else - header fields, cmdline, ramdisk, signature - is copied from the Android image.
The copied v4 signature no longer covers the new kernel (the AVB hash is stale either way: zeroed
or copied); it is kept so the output keeps the exact shape of the original image, and an unlocked
LK does not verify it.
"""
import argparse
import gzip
import hashlib
import struct
import sys

CHAIN_OFFSET = 0x40000
BOOT_PARTITION = 32 << 20
V34_PAGE = 4096            # v3/v4: no page_size field in the header, the page size is fixed


def pad(b, n):
    return b + b'\0' * (-len(b) % n)


def parse_size(s):
    """A byte count, plain (67108864) or with a K/M/G suffix (64M = 67108864)."""
    s = s.strip()
    mult = 1
    if s and s[-1] in 'kKmMgG':
        mult = {'k': 1 << 10, 'm': 1 << 20, 'g': 1 << 30}[s[-1].lower()]
        s = s[:-1]
    n = int(s)
    if n <= 0:
        raise ValueError(s)
    return n * mult


def parse_v2(d):
    """Header v2: sizes at 8..36, page_size at 36, header_version at 40; kernel, ramdisk,
    second, recovery_dtbo, dtb; sha1 at 576."""
    ksize, _, rsize, _, ssize, _, _, page, hver = struct.unpack_from('<9I', d, 8)
    assert hver == 2, f'header v{hver}, expected 2'
    rdo_size = struct.unpack_from('<I', d, 1632)[0]
    dtb_size = struct.unpack_from('<I', d, 1648)[0]

    def pages(n):
        return (n + page - 1) // page * page

    off = page
    kernel = d[off:off + ksize]; off += pages(ksize)
    ramdisk = d[off:off + rsize]; off += pages(rsize)
    second = d[off:off + ssize]; off += pages(ssize)
    rdo = d[off:off + rdo_size]; off += pages(rdo_size)
    dtb = d[off:off + dtb_size]
    return {'hver': 2, 'page': page, 'header': bytearray(d[:page]), 'kernel': kernel,
            'ramdisk': ramdisk, 'second': second, 'rdo': rdo, 'dtb': dtb, 'sig': b''}


def parse_v34(d):
    """Header v3/v4 (AOSP layout, verified byte-for-byte against a xaga boot_a.img):
    kernel_size 8, ramdisk_size 12, os_version 16, header_size 20 (1580 for v3, 1584 for v4),
    reserved 24..40, header_version 40, cmdline 44..1580, and v4 only signature_size 1580.
    Data: the paged kernel, the paged ramdisk, then (v4) the paged signature block (AVB0).
    There is no page_size, no second, no recovery_dtbo, no dtb and no sha1 in these headers:
    576..608 is the middle of the cmdline and must never be written."""
    hver = struct.unpack_from('<I', d, 40)[0]
    assert hver in (3, 4), f'header v{hver}, expected 2, 3 or 4'
    ksize = struct.unpack_from('<I', d, 8)[0]
    rsize = struct.unpack_from('<I', d, 12)[0]
    hsize = struct.unpack_from('<I', d, 20)[0]
    want = 1584 if hver == 4 else 1580
    assert hsize == want, f'header_size {hsize}, expected {want} for v{hver}'
    sig_size = struct.unpack_from('<I', d, 1580)[0] if hver == 4 else 0
    page = V34_PAGE

    def pages(n):
        return (n + page - 1) // page * page

    off = page
    kernel = d[off:off + ksize]; off += pages(ksize)
    ramdisk = d[off:off + rsize]; off += pages(rsize)
    sig = d[off:off + sig_size]
    return {'hver': hver, 'page': page, 'header': bytearray(d[:page]), 'kernel': kernel,
            'ramdisk': ramdisk, 'second': b'', 'rdo': b'', 'dtb': b'', 'sig': sig}


def main():
    ap = argparse.ArgumentParser(description='chainboot: put a bare-metal program in front of '
                                             'Android\'s kernel in a boot image (header v2/v3/v4)')
    ap.add_argument('src', help='Android boot image (boot header v2 or v4)')
    ap.add_argument('prog', help='the bare-metal program (arm64 Image header)')
    ap.add_argument('out', help='output boot image')
    ap.add_argument('payload', nargs='?', default='', help='optional payload (mtkloader "XNUP")')
    ap.add_argument('--partition-size', default=f'{BOOT_PARTITION}', metavar='SIZE',
                    help='boot partition size in bytes, or with a K/M/G suffix (default 32M; '
                         'e.g. --partition-size 64M for the xaga boot_a)')
    args = ap.parse_args()
    boot_partition = parse_size(args.partition_size)

    payload = open(args.payload, 'rb').read() if args.payload else b''
    d = open(args.src, 'rb').read()
    assert d[:8] == b'ANDROID!', 'not an Android boot image'
    # header_version is at 40 in every version; v3/v4 also put header_size (1580/1584) at 20,
    # where a v2 header has ramdisk_addr (a physical load address, never 1580/1584), so the
    # layouts cannot be confused.
    hver = struct.unpack_from('<I', d, 40)[0]
    hsize = struct.unpack_from('<I', d, 20)[0]
    if hsize in (1580, 1584) and hver in (3, 4):
        h = parse_v34(d)
    elif hver == 2:
        h = parse_v2(d)
    else:
        raise SystemExit(f'不支持的 boot header：header_size={hsize}, header_version={hver}；'
                         f'只支持 v2 / v3 / v4')
    page = h['page']
    kernel, ramdisk, second, rdo, dtb, sig = (h['kernel'], h['ramdisk'], h['second'], h['rdo'],
                                              h['dtb'], h['sig'])

    image = gzip.decompress(kernel) if kernel[:2] == b'\x1f\x8b' else kernel
    assert image[0x38:0x3c] == b'ARM\x64', 'Android kernel is not an arm64 Image'
    linux_image_size = struct.unpack_from('<Q', image, 0x10)[0]

    prog = bytearray(open(args.prog, 'rb').read())
    assert prog[0x38:0x3c] == b'ARM\x64', 'program has no arm64 header'
    assert len(prog) <= CHAIN_OFFSET, 'program too large'
    payload_off = CHAIN_OFFSET + len(pad(image, 16)) if payload else 0
    total = max(CHAIN_OFFSET + linux_image_size, payload_off + len(payload))
    struct.pack_into('<Q', prog, 0x10, (total + 0xfffff) & ~0xfffff)
    struct.pack_into('<Q', prog, 0x28, len(image))
    struct.pack_into('<Q', prog, 0x30, payload_off)
    blob = bytes(prog) + b'\0' * (CHAIN_OFFSET - len(prog)) + image
    if payload:
        blob = pad(blob, 16) + payload
    new_kernel = gzip.compress(blob, 9, mtime=0)

    hdr = h['header']
    struct.pack_into('<I', hdr, 8, len(new_kernel))
    if h['hver'] == 2:
        # v2 only: the sha1 id at 576. A v4 header has no id - 576..608 is cmdline territory.
        sha = hashlib.sha1()
        for part in (new_kernel, ramdisk, second, rdo, dtb):
            sha.update(part)
            sha.update(struct.pack('<I', len(part)))
        hdr[576:608] = pad(sha.digest(), 32)

    img = (bytes(hdr) + pad(new_kernel, page) + pad(ramdisk, page) + pad(second, page) +
           pad(rdo, page) + pad(dtb, page) + pad(sig, page))
    avbf = d[-64:] if len(d) >= 64 else b''
    has_avbf = len(avbf) == 64 and avbf[:4] == b'AVBf'
    avb0 = b''
    if has_avbf:
        _magic, _maj, _minv, _orig_sz, vb_off, vb_sz = struct.unpack_from('>4sIIQQQ', avbf, 0)
        if vb_off + vb_sz <= len(d) - 64 and d[vb_off:vb_off + 4] == b'AVB0':
            avb0 = d[vb_off:vb_off + vb_sz]
    need_len = len(img) + (len(avb0) + 64 if avb0 else 0)
    if need_len > boot_partition:
        print(f'错误：输出镜像 {args.out} 为 {need_len} 字节，超过 boot 分区上限 '
              f'{boot_partition} 字节（{boot_partition >> 20} MiB），超出 '
              f'{need_len - boot_partition} 字节。'
              f'请用 --partition-size 放宽上限（例如 --partition-size 64M），'
              f'或者缩小 payload。', file=sys.stderr)
        sys.exit(1)
    if avb0:
        orig_sz = len(img)
        padded = bytearray(boot_partition)
        padded[:orig_sz] = img
        padded[orig_sz:orig_sz + len(avb0)] = avb0
        new_avbf = bytearray(avbf)
        struct.pack_into('>QQQ', new_avbf, 12, orig_sz, orig_sz, len(avb0))
        padded[-64:] = new_avbf
        img = bytes(padded)
    open(args.out, 'wb').write(img)
    print(f'{args.out}: {len(img)} bytes (program {len(prog)}, Image {len(image)}, payload {len(payload)}, kernel gz {len(new_kernel)})')


if __name__ == '__main__':
    main()
