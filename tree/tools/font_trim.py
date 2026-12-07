#!/usr/bin/env python3
"""
font_trim.py: smaller copies of the two fonts Darwin has that are too big for a system image kept in
the phone's memory, made from the files themselves (nothing of them is in the repository).

  font_trim.py emoji SRC DST [PPEM,...]
      Apple Color Emoji (AppleColorEmoji-160px.ttc, 130 MB) with only the bitmap strikes asked for
      (default 40,64,96: what the screen's text sizes use at three pixels a point; the 160-pixel
      strike alone is 71 MB). The 'sbix' table is rebuilt with those strikes, every other table is
      kept as it is; CoreText scales the nearest strike for sizes in between.

  font_trim.py faces SRC DST REGEX
      A font collection (PingFang.ttc: 18 faces, 78 MB) with only the faces whose PostScript name
      matches REGEX, and only the tables they use.

  font_trim.py pingfang-aliases SRC DST
      Complete [.]PingFang{SC,TC,HK} with Medium/Light/Thin/Ultralight aliases.
      Keep existing faces; Medium borrows Semibold, the lighter weights borrow Regular.
      Names and weight/style metadata describe the alias; glyph tables remain shared.

All commands write a TrueType collection that CoreText reads as it reads the original; DST may be SRC.
sysimage/unpack.sh makes both for the system image this way.
"""
import os
import re
import struct
import sys


def checksum(data):
    data += b'\0' * (-len(data) % 4)
    return sum(struct.unpack('>%dI' % (len(data) // 4), data)) & 0xffffffff


def read_collection(d):
    """[(sfnt version, [(tag, offset, length), ...]), ...] for each face of a TTC"""
    if d[:4] != b'ttcf':
        raise SystemExit('font_trim.py: not a TrueType collection')
    count = struct.unpack('>I', d[8:12])[0]
    faces = []
    for at in struct.unpack('>%dI' % count, d[12:12 + 4 * count]):
        version, tables = struct.unpack('>IH', d[at:at + 6])
        records = []
        for i in range(tables):
            tag, _, offset, length = struct.unpack('>4sIII', d[at + 12 + 16 * i:at + 28 + 16 * i])
            records.append((tag, offset, length))
        faces.append((version, records))
    return faces


def write_collection(faces, tables):
    """faces: [(version, [tag, ...])]; tables: {(face, tag): bytes}, identical bytes stored once"""
    header = 12 + 4 * len(faces)
    directories = [12 + 16 * len(tags) for _, tags in faces]
    at = header + sum(directories)
    at += -at % 4
    stored, blobs, place = {}, [], {}
    checks = {}
    def table_checksum(blob, head=False):
        key = (id(blob), head)
        if key not in checks:
            # checkSumAdjustment is zero only for the head checksum; preserve the table itself.
            value = blob[:8] + b'\0' * 4 + blob[12:] if head else blob
            checks[key] = (blob, checksum(value))  # retain bytes: id cannot be reused
        return checks[key][1]
    for f, (_, tags) in enumerate(faces):
        for tag in tags:
            blob = tables[(f, tag)]
            key = (len(blob), table_checksum(blob, tag == b'head'), blob[:64])
            if key not in stored or tables[stored[key]] != blob:
                stored[key] = (f, tag)
                place[(f, tag)] = at
                blobs.append(blob + b'\0' * (-len(blob) % 4))
                at += len(blobs[-1])
            else:
                place[(f, tag)] = place[stored[key]]
    out = bytearray(b'ttcf' + struct.pack('>HHI', 1, 0, len(faces)))
    face_at = header
    for size in directories:
        out += struct.pack('>I', face_at)
        face_at += size
    for f, (version, tags) in enumerate(faces):
        n = len(tags)
        power = 1 << (n.bit_length() - 1)
        out += struct.pack('>IHHHH', version, n, power * 16, power.bit_length() - 1, n * 16 - power * 16)
        for tag in sorted(tags):
            blob = tables[(f, tag)]
            out += struct.pack('>4sIII', tag, table_checksum(blob, tag == b'head'), place[(f, tag)], len(blob))
    out += b'\0' * (-len(out) % 4)
    for blob in blobs:
        out += blob
    return bytes(out)


def save(dst, data):
    """dst replaced whole: written beside it and renamed, so that a dst that is the source, or a hard link shared
    with another copy of the tree, is never written into"""
    with open(dst + '.part', 'wb') as f:
        f.write(data)
    os.replace(dst + '.part', dst)


def emoji(src, dst, keep):
    d = open(src, 'rb').read()
    faces = read_collection(d)
    tables = {}
    for f, (_, records) in enumerate(faces):
        for tag, offset, length in records:
            tables[(f, tag)] = d[offset:offset + length]
    maxp = tables[(0, b'maxp')]
    glyphs = struct.unpack('>H', maxp[4:6])[0]
    sbix = tables[(0, b'sbix')]
    version, flags, strikes = struct.unpack('>HHI', sbix[:8])
    offsets = struct.unpack('>%dI' % strikes, sbix[8:8 + 4 * strikes])
    kept = []
    for o in offsets:
        ppem = struct.unpack('>H', sbix[o:o + 2])[0]
        ends = struct.unpack('>%dI' % (glyphs + 1), sbix[o + 4:o + 8 + 4 * glyphs])
        if ppem in keep:
            kept.append(sbix[o:o + ends[-1]])
        print('font_trim.py: strike %3d px: %5.1f MB, %s' % (ppem, ends[-1] / 1048576, 'kept' if ppem in keep else 'left out'))
    if not kept:
        raise SystemExit('font_trim.py: none of the strikes asked for is there')
    head = 8 + 4 * len(kept)
    new = bytearray(struct.pack('>HHI', version, flags, len(kept)))
    at = head
    for strike in kept:
        new += struct.pack('>I', at)
        at += len(strike) + (-len(strike) % 4)
    for strike in kept:
        new += strike + b'\0' * (-len(strike) % 4)
    for f in range(len(faces)):
        tables[(f, b'sbix')] = bytes(new)
    out = write_collection([(v, [t for t, _, _ in r]) for v, r in faces], tables)
    save(dst, out)
    print('font_trim.py: %s: %.1f MB (was %.1f MB)' % (dst, len(out) / 1048576, len(d) / 1048576))


def postscript_name(name_table):
    fmt, count, strings = struct.unpack('>HHH', name_table[:6])
    for i in range(count):
        platform, encoding, language, name_id, length, offset = struct.unpack('>6H', name_table[6 + 12 * i:18 + 12 * i])
        if name_id == 6:
            raw = name_table[strings + offset:strings + offset + length]
            return raw.decode('utf-16-be') if platform in (0, 3) else raw.decode('mac_roman')
    return ''


def faces_of(src, dst, pattern):
    d = open(src, 'rb').read()
    faces = read_collection(d)
    chosen, tables = [], {}
    for version, records in faces:
        table = {tag: d[offset:offset + length] for tag, offset, length in records}
        name = postscript_name(table[b'name'])
        wanted = re.search(pattern, name) is not None
        print('font_trim.py: %-28s %s' % (name, 'kept' if wanted else 'left out'))
        if wanted:
            f = len(chosen)
            chosen.append((version, list(table)))
            for tag, blob in table.items():
                tables[(f, tag)] = blob
    if not chosen:
        raise SystemExit('font_trim.py: no face matches %s' % pattern)
    out = write_collection(chosen, tables)
    save(dst, out)
    print('font_trim.py: %s: %.1f MB (was %.1f MB)' % (dst, len(out) / 1048576, len(d) / 1048576))


PINGFANG_WEIGHTS = {'Medium': (500, 'Semibold'), 'Light': (300, 'Regular'),
                    'Thin': (200, 'Regular'), 'Ultralight': (100, 'Regular')}


def name_records(blob):
    fmt, count, start = struct.unpack_from('>3H', blob)
    if fmt != 0:
        raise SystemExit('font_trim.py: aliases require a format 0 name table')
    records = []
    for i in range(count):
        p, e, l, n, size, offset = struct.unpack_from('>6H', blob, 6 + i * 12)
        # Mac records retain their original bytes; all substituted text is ASCII.
        codec = 'utf-16-be' if p in (0, 3) else 'latin-1'
        if p not in (0, 3) and (p != 1 or e not in (0, 2)):
            raise SystemExit('font_trim.py: unsupported name encoding %d/%d' % (p, e))
        records.append((p, e, l, n, blob[start + offset:start + offset + size].decode(codec)))
    return records


def alias_names(blob, target_ps, source_ps):
    """Retain localized families (1/16); replace style, unique/full and PS names (2/3/4/6/17).

    The hidden family keeps its leading dot. CFF's shared Name INDEX is intentionally untouched:
    the original collection already shares each CFF among SC/TC/HK and public/hidden faces.
    """
    rows = name_records(blob)
    families = {(p, e, l): text for p, e, l, n, text in rows if n == 1}
    style = target_ps.rsplit('-', 1)[1]
    result, storage = [], bytearray()
    for p, e, l, n, text in rows:
        if n in (2, 17):
            text = style
        elif n == 3:
            text = target_ps + '; HakiOS alias of ' + source_ps
        elif n == 4:
            text = families.get((p, e, l), target_ps.rsplit('-', 1)[0]) + ' ' + style
        elif n == 6:
            text = target_ps
        raw = text.encode('utf-16-be' if p in (0, 3) else 'latin-1')
        result.append(struct.pack('>6H', p, e, l, n, len(raw), len(storage)))
        storage += raw
    return struct.pack('>3H', 0, len(result), 6 + 12 * len(result)) + b''.join(result) + storage


def alias_tables(base, source_ps, target_ps):
    table = dict(base)
    table[b'name'] = alias_names(base[b'name'], target_ps, source_ps)
    weight = PINGFANG_WEIGHTS[target_ps.rsplit('-', 1)[1]][0]
    os2 = bytearray(base[b'OS/2'])
    struct.pack_into('>H', os2, 4, weight)
    selection = struct.unpack_from('>H', os2, 62)[0] & ~((1 << 0) | (1 << 5) | (1 << 6) | (1 << 9))
    struct.pack_into('>H', os2, 62, selection)  # not italic, bold, regular or oblique
    table[b'OS/2'] = bytes(os2)
    head = bytearray(base[b'head'])
    head[8:12] = b'\0' * 4  # TTC uses table checksums, not per-sfnt checkSumAdjustment
    struct.pack_into('>H', head, 44, struct.unpack_from('>H', head, 44)[0] & ~3)
    table[b'head'] = bytes(head)
    return table


def legacy_regular_alias(table, regular):
    """Recognize only a171ab4's malformed aliases, never replace a genuine existing face.

    That command copied every non-name table from Regular and left unique/typographic style
    names as Regular. Normalize those four old SC aliases in place, without duplicating names.
    """
    if set(table) != set(regular) or any(table[t] != regular[t] for t in table if t != b'name'):
        return False
    rows, originals = name_records(table[b'name']), name_records(regular[b'name'])
    identity = {(p, e, l, n): text for p, e, l, n, text in originals if n in (3, 17)}
    inherited = {(p, e, l, n): text for p, e, l, n, text in rows if n in (3, 17)}
    return bool(identity) and inherited == identity


def pingfang_aliases(src, dst, requested=None):
    with open(src, 'rb') as stream:
        data = stream.read()
    faces, pool = [], {}
    names = {}
    for version, records in read_collection(data):
        # Preserve object identity for tables already shared by input faces.
        table = {tag: pool.setdefault((offset, length), data[offset:offset + length])
                 for tag, offset, length in records}
        ps = postscript_name(table[b'name'])
        if ps in names:
            raise SystemExit('font_trim.py: duplicate PostScript name ' + ps)
        names[ps] = len(faces)
        faces.append((version, table))
    targets = requested or [(prefix + 'PingFang' + region + '-' + weight,
                            prefix + 'PingFang' + region + '-' + source)
                           for prefix in ('', '.') for region in ('SC', 'TC', 'HK')
                           for weight, (_, source) in PINGFANG_WEIGHTS.items()]
    added = repaired = 0
    for target, source in targets:
        if source not in names:
            raise SystemExit('font_trim.py: no face named ' + source)
        version, base = faces[names[source]]
        if target in names:
            existing = names[target]
            # Recognize a171ab4 aliases against Regular, including its incorrectly light Medium.
            regular_ps = target.rsplit('-', 1)[0] + '-Regular'
            regular = faces[names[regular_ps]][1] if regular_ps in names else None
            if regular is not None and legacy_regular_alias(faces[existing][1], regular):
                faces[existing] = (version, alias_tables(base, source, target))
                repaired += 1
            continue
        names[target] = len(faces)
        faces.append((version, alias_tables(base, source, target)))
        added += 1
    if not added and not repaired:
        if os.path.abspath(src) != os.path.abspath(dst):
            save(dst, data)
        print('font_trim.py: aliases already complete; preserved %d faces' % len(faces))
        return
    tables = {(i, tag): blob for i, (_, table) in enumerate(faces) for tag, blob in table.items()}
    out = write_collection([(version, list(table)) for version, table in faces], tables)
    save(dst, out)
    print('font_trim.py: %d faces, %d added, %d legacy aliases repaired, %+d bytes' %
          (len(faces), added, repaired, len(out) - len(data)))


def alias(src, dst, source_ps, target_ps):
    """Backward-compatible single-alias command, restricted to the supported PingFang weights."""
    match = re.fullmatch(r'(\.?PingFang(?:SC|TC|HK))-(Medium|Light|Thin|Ultralight)', target_ps)
    if not match:
        raise SystemExit('font_trim.py: unsupported alias target ' + target_ps)
    # The weight determines its correct outline source, even for the old CLI's Regular/Medium pair.
    expected = match[1] + '-' + PINGFANG_WEIGHTS[match[2]][1]
    if source_ps.rsplit('-', 1)[0] != match[1]:
        raise SystemExit('font_trim.py: alias source must have the same family and visibility')
    pingfang_aliases(src, dst, [(target_ps, expected)])


if __name__ == '__main__':
    if len(sys.argv) >= 4 and sys.argv[1] == 'emoji':
        emoji(sys.argv[2], sys.argv[3], set(int(x) for x in (sys.argv[4] if len(sys.argv) > 4 else '40,64,96').split(',')))
    elif len(sys.argv) == 5 and sys.argv[1] == 'faces':
        faces_of(sys.argv[2], sys.argv[3], sys.argv[4])
    elif len(sys.argv) == 4 and sys.argv[1] == 'pingfang-aliases':
        pingfang_aliases(sys.argv[2], sys.argv[3])
    elif len(sys.argv) == 5 and sys.argv[1] == 'alias':
        alias(sys.argv[2], sys.argv[3], sys.argv[4].split(',')[0], sys.argv[4].split(',')[1])
    else:
        print(__doc__)
        sys.exit(2)
