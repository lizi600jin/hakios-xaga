#!/usr/bin/env python3
"""Unpack an APFS ramdisk made by mkapfs.py into a directory tree, using apfs-tool.

mkapfs.py -z stores a file compressed in the resource fork (decmpfs), and apfs-tool cat
returns the decoded bytes, so the tree it writes here is what mkapfs.py was given.

usage: apfs-unpack.py IMAGE OUTDIR
"""
import os
import subprocess
import sys

TOOL = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'apfs-work', 'apfs-tool')


def census(image):
    out = subprocess.run([TOOL, 'census', image], capture_output=True, text=True, check=True).stdout
    rows = []
    for line in out.splitlines():
        f = line.split('\t')
        if len(f) >= 7:
            rows.append(dict(path=f[0], type=int(f[1]), mode=f[2], uid=f[3], gid=f[4],
                             size=int(f[5]), hash=f[6]))
    return rows


def cat(image, path, dest, mode):
    """apfs-tool cat writes to stdout; keep the bytes as they are."""
    r = subprocess.run([TOOL, 'cat', image, path], capture_output=True, check=True)
    with open(dest, 'wb') as f:
        f.write(r.stdout)
    os.chmod(dest, int(mode[3:], 8))


def main():
    image, outdir = sys.argv[1], sys.argv[2]
    rows = census(image)
    os.makedirs(outdir, exist_ok=True)
    dirs, links, files = [], [], []
    for r in rows:
        kind = r['type']
        if kind == 4:
            dirs.append(r)
        elif kind == 10:
            links.append(r)
        elif kind == 8:
            files.append(r)
    # directories first, shallow to deep
    for r in sorted(dirs, key=lambda x: x['path'].count('/')):
        d = os.path.join(outdir, r['path'].lstrip('/'))
        os.makedirs(d, exist_ok=True)
        os.chmod(d, int(r['mode'][3:], 8))
    for r in links:
        # census does not give the target; apfs-tool cat prints it for a symlink
        p = subprocess.run([TOOL, 'cat', image, r['path']], capture_output=True)
        target = p.stdout.decode('utf-8', 'replace').strip()
        d = os.path.join(outdir, r['path'].lstrip('/'))
        if os.path.lexists(d):
            os.unlink(d)
        os.symlink(target, d)
    for r in files:
        d = os.path.join(outdir, r['path'].lstrip('/'))
        os.makedirs(os.path.dirname(d), exist_ok=True)
        cat(image, r['path'], d, r['mode'])
    print(f'{image} -> {outdir}: {len(dirs)} directories, {len(links)} symlinks, {len(files)} files')


if __name__ == '__main__':
    main()
