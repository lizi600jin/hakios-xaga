#!/usr/bin/env python3
"""Offline structural/FreeType gate; CoreText must also run font_alias_check on the phone.

python3 tools/tests/test_pingfang_aliases.py --font /path/to/trimmed/PingFang.ttc
Optional --legacy-module PATH checks migration from a171ab4's four malformed aliases.
"""
import argparse
import ctypes
import ctypes.util
import hashlib
import importlib.util
from pathlib import Path
import struct
import tempfile
import unittest


def module(path, name):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def parsed(data):
    pool, fonts = {}, []
    for version, records in mod.read_collection(data):
        fonts.append((version, {t: pool.setdefault((p, n), data[p:p+n]) for t, p, n in records}))
    return fonts


def serialize(fonts):
    return mod.write_collection([(v, list(t)) for v, t in fonts],
                                {(i, tag): blob for i, (_, t) in enumerate(fonts) for tag, blob in t.items()})


class Aliases(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.src = Path(args.font)
        cls.original = cls.src.read_bytes()
        cls.source_hash = hashlib.sha256(cls.original).hexdigest()
        cls.bases = parsed(cls.original)
        if len(cls.bases) != 12:
            raise ValueError('--font must be the trimmed 12-face PingFang collection')
        cls.output = Path(cls.tmp.name) / 'complete.ttc'
        mod.pingfang_aliases(str(cls.src), str(cls.output))
        cls.data = cls.output.read_bytes()
        cls.fonts = parsed(cls.data)
        cls.names = {mod.postscript_name(t[b'name']): i for i, (_, t) in enumerate(cls.fonts)}

    @classmethod
    def tearDownClass(cls):
        assert hashlib.sha256(cls.src.read_bytes()).hexdigest() == cls.source_hash
        cls.tmp.cleanup()

    def test_metadata_and_originals(self):
        self.assertEqual(len(self.fonts), 36)
        self.assertEqual(len(self.names), 36)
        for i, base in enumerate(self.bases):
            self.assertEqual(base, self.fonts[i])
        for prefix in ('', '.'):
            for region in ('SC', 'TC', 'HK'):
                for style, (weight, source) in mod.PINGFANG_WEIGHTS.items():
                    ps = prefix + 'PingFang' + region + '-' + style
                    base_ps = prefix + 'PingFang' + region + '-' + source
                    t = self.fonts[self.names[ps]][1]
                    base = self.fonts[self.names[base_ps]][1]
                    self.assertEqual(struct.unpack_from('>H', t[b'OS/2'], 4)[0], weight)
                    self.assertEqual(struct.unpack_from('>H', t[b'OS/2'], 62)[0] & 0x261, 0)
                    self.assertEqual(struct.unpack_from('>H', t[b'head'], 44)[0] & 3, 0)
                    rows = mod.name_records(t[b'name'])
                    before = {(p,e,l,n):v for p,e,l,n,v in mod.name_records(base[b'name'])}
                    for p,e,l,n,text in rows:
                        if n in (1,16): self.assertEqual(text, before[p,e,l,n])
                        if n in (2,17): self.assertEqual(text, style)
                        if n == 3: self.assertIn(ps, text); self.assertNotEqual(text, before[p,e,l,n])
                        if n == 4: self.assertTrue(text.endswith(' ' + style))
                        if n == 6: self.assertEqual(text, ps)
        # Verify the large tables and every non-metadata table share actual file offsets.
        directories = [{t:(p,n) for t,p,n in rr} for _,rr in mod.read_collection(self.data)]
        self.assertEqual(len({r[b'CFF '] for r in directories}), 2)
        for ps,i in self.names.items():
            style = ps.rsplit('-',1)[1]
            if style not in mod.PINGFANG_WEIGHTS: continue
            base = self.names[ps.rsplit('-',1)[0] + '-' + mod.PINGFANG_WEIGHTS[style][1]]
            for tag in directories[i]:
                if tag not in (b'name',b'OS/2',b'head'):
                    self.assertEqual(directories[i][tag], directories[base][tag])
        checked = {}
        for at in struct.unpack_from('>36I', self.data, 12):
            count = struct.unpack_from('>H', self.data, at + 4)[0]
            for j in range(count):
                tag, declared, p, n = struct.unpack_from('>4sIII', self.data, at + 12 + 16*j)
                if (p,n) not in checked:
                    blob = self.data[p:p+n]
                    if tag == b'head': blob = blob[:8] + b'\0'*4 + blob[12:]
                    blob += b'\0' * (-len(blob) % 4)
                    checked[p,n] = sum(word[0] for word in struct.iter_unpack('>I', blob)) & 0xffffffff
                self.assertEqual(declared, checked[p,n])

    def test_idempotence_and_existing_face(self):
        mod.pingfang_aliases(str(self.output), str(self.output))
        self.assertEqual(self.output.read_bytes(), self.data)
        other = Path(self.tmp.name) / 'second.ttc'
        mod.pingfang_aliases(str(self.output), str(other))
        self.assertEqual(other.read_bytes(), self.data)
        # A real, already-present Medium must remain byte-identical (do not rewrite its metadata).
        fonts = list(self.bases)
        native = dict(self.fonts[self.names['PingFangSC-Medium']][1])
        os2 = bytearray(native[b'OS/2']); os2[8] ^= 1; native[b'OS/2'] = bytes(os2)
        fonts.append((fonts[0][0], native))
        partial = Path(self.tmp.name) / 'partial.ttc'; partial.write_bytes(serialize(fonts))
        mod.pingfang_aliases(str(partial), str(partial))
        self.assertEqual(parsed(partial.read_bytes())[12][1], native)

    def test_duplicate_rejected_without_overwrite(self):
        path = Path(self.tmp.name) / 'duplicate.ttc'; path.write_bytes(serialize(self.bases + [self.bases[0]]))
        before = path.read_bytes()
        with self.assertRaises(SystemExit): mod.pingfang_aliases(str(path), str(path))
        self.assertEqual(path.read_bytes(), before)

    def test_single_alias_cli(self):
        path = Path(self.tmp.name) / 'single.ttc'
        mod.alias(str(self.src), str(path), 'PingFangSC-Regular', 'PingFangSC-Medium')
        fonts = parsed(path.read_bytes())
        self.assertEqual(len(fonts), 13)
        self.assertEqual(fonts[-1][1][b'CFF '], self.fonts[self.names['PingFangSC-Semibold']][1][b'CFF '])
        before = path.read_bytes()
        mod.alias(str(path), str(path), 'PingFangSC-Regular', 'PingFangSC-Medium')
        self.assertEqual(path.read_bytes(), before)

    def test_a171ab4_migration(self):
        if not args.legacy_module:
            self.skipTest('supply --legacy-module to validate a171ab4 migration')
        old = module(args.legacy_module, 'old_font_trim')
        fonts = list(self.bases)
        base = self.fonts[self.names['PingFangSC-Regular']][1]
        for style in mod.PINGFANG_WEIGHTS:
            table = dict(base)
            table[b'name'] = old.rename_face(base[b'name'], 'PingFang SC', style,
                                             'PingFang SC ' + style, 'PingFangSC-' + style)
            fonts.append((fonts[0][0], table))
        path = Path(self.tmp.name) / 'legacy.ttc'; path.write_bytes(serialize(fonts))
        mod.pingfang_aliases(str(path), str(path))
        result = parsed(path.read_bytes())
        self.assertEqual(len(result), 36)
        names = {mod.postscript_name(t[b'name']):t for _,t in result}
        for style in mod.PINGFANG_WEIGHTS:
            self.assertEqual(names['PingFangSC-'+style], self.fonts[self.names['PingFangSC-'+style]][1])
        before = path.read_bytes(); mod.pingfang_aliases(str(path), str(path))
        self.assertEqual(path.read_bytes(), before)

    def test_freetype_names_and_raster(self):
        f = ctypes.CDLL(ctypes.util.find_library('freetype')); P = ctypes.c_void_p
        f.FT_Init_FreeType.argtypes = [ctypes.POINTER(P)]
        f.FT_New_Memory_Face.argtypes = [P,P,ctypes.c_long,ctypes.c_long,ctypes.POINTER(P)]
        f.FT_Get_Postscript_Name.argtypes = [P]; f.FT_Get_Postscript_Name.restype = ctypes.c_char_p
        f.FT_Get_Char_Index.argtypes = [P,ctypes.c_ulong]; f.FT_Get_Char_Index.restype = ctypes.c_uint
        f.FT_Set_Pixel_Sizes.argtypes = [P,ctypes.c_uint,ctypes.c_uint]
        f.FT_Load_Char.argtypes = [P,ctypes.c_ulong,ctypes.c_int32]
        f.FT_Done_Face.argtypes = [P]; f.FT_Done_FreeType.argtypes = [P]
        lib = P(); self.assertEqual(f.FT_Init_FreeType(ctypes.byref(lib)), 0)
        blob = ctypes.create_string_buffer(self.data)
        for i,(_,table) in enumerate(self.fonts):
            face = P(); self.assertEqual(f.FT_New_Memory_Face(lib,blob,len(self.data),i,ctypes.byref(face)), 0)
            self.assertEqual(f.FT_Get_Postscript_Name(face).decode(), mod.postscript_name(table[b'name']))
            self.assertEqual(f.FT_Set_Pixel_Sizes(face,0,51), 0)
            for c in '中文测试':
                self.assertNotEqual(f.FT_Get_Char_Index(face,ord(c)), 0)
                self.assertEqual(f.FT_Load_Char(face,ord(c),4), 0)
            f.FT_Done_Face(face)
        f.FT_Done_FreeType(lib)


if __name__ == '__main__':
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--font', required=True)
    ap.add_argument('--module', default=str(Path(__file__).resolve().parents[1] / 'font_trim.py'))
    ap.add_argument('--legacy-module')
    args, rest = ap.parse_known_args()
    mod = module(args.module, 'font_trim_under_test')
    unittest.main(argv=[__file__] + rest)
