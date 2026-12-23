"""Run: python lab/tests/stock_pei_layout_test.py (requires #363 build/w01/W01CODE.FD).

With `--native EXE` it instead runs stock_firmware_image_test.c, built with /DSTOCK_STAGED_PINS and the generated
stock_pei_pins.h on the include path, over the images of the pinned firmware.
"""
from hashlib import sha256
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'firmware'))
import stock_pei_layout as layout


def replace(data, offset, fragment):
    result = bytearray(data)
    result[offset:offset + len(fragment)] = fragment
    return result


def loadable_bytes(compact):
    """The image of every pin, in the order of the pins, found by its file name GUID."""
    pei, dxe, _ = layout._volumes(compact)
    found = {(key, kind): bytes(payload) for fv, name in ((pei, layout.PEIFV), (dxe, layout.DXEFV))
             for _, key, kind, body in layout.files(fv, name) if kind in (5, 6)
             for _, typ, payload in layout.sections(body) if typ == 0x10}
    return [found[p['ffs_guid'], 5 if p['core'] else 6] for p in layout._loadable_images(pei, dxe)]


class StockPeiLayoutTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with (ROOT / 'build/w01/W01CODE.FD').open('rb') as f:
            cls.code = f.read(0x37c001)
        cls.report = layout.inspect(cls.code)
        cls.compact = memoryview(cls.code)[:0x348000]
        cls.pei, _ = layout._extract(cls.compact)

    def test_artifact_anchors(self):
        # SEC entry is from SECFV.Fv.map; PEI anchors are the separate #363
        # readback, not claimed to come from a missing PEI linker map.
        r = self.report
        self.assertEqual(r['sec_entry_gpa'], 0xfffd44d4)
        self.assertEqual((r['pei_gpa'], r['pei_bytes'], r['pei_entry_gpa']), (0x830000, 0xd0000, 0x83703c))
        self.assertEqual(r['pei_sha256'], 'd1bfc396a32eafa7f9d1782328bee2c79511601676a4b4edf128f1a8e692d079')
        self.assertEqual((r['pei_expanded_offset'], r['lzma_code_offset']), (0x80, 0xa8))
        modules = {m['ffs_guid']: m for m in r['modules']}
        self.assertEqual(len(modules), 10)
        core = modules['52c05b14-0b98-496c-bc3b-04b50211d680']
        self.assertEqual((core['ui'], core['image_gpa'], core['entry_gpa']), ('PeiCore', 0x830140, 0x83703c))
        self.assertEqual(core['image_sha256'], '9228c47bfd196c599a15bfbb164e5e1b128d5481cc802c7b92f3eb0aabf885b0')
        actual = [(i['start'], i['end'], i['kind']) for i in r['intervals']
                  if i.get('ffs_guid') == core['ffs_guid'] and 'characteristics' in i]
        self.assertEqual(actual, [(0x830380, 0x8371c0, 'exec'), (0x8371c0, 0x837880, 'write'),
                                  (0x837880, 0x837940, 'read')])
        self.assertTrue(any(i['start'] == 0x837d00 and i['kind'] == 'exec'
                            and modules[i['ffs_guid']]['ui'] == 'PcdPeim' for i in r['intervals']))

    def test_partition_and_mixed_pages(self):
        rows = self.report['intervals']
        self.assertEqual((rows[0]['start'], rows[-1]['end']), (0x830000, 0x900000))
        self.assertTrue(all(r['start'] < r['end'] for r in rows))
        self.assertTrue(all(a['end'] == b['start'] for a, b in zip(rows, rows[1:])))
        self.assertEqual(rows[-1]['kind'], 'erased')
        pages = self.report['pages']
        self.assertEqual([p['gpa'] for p in pages], list(range(0x830000, 0x900000, 4096)))
        self.assertEqual([p['gpa'] for p in pages if p['classification'] == 'mixed-exec-write'],
                         [0x837000, 0x839000, 0x83a000, 0x83c000, 0x84a000, 0x84d000,
                          0x84f000, 0x85d000, 0x865000])
        self.assertEqual(pages[-1]['kinds'], ['erased'])
        self.assertIn('pe-headers', pages[0]['kinds'])
        self.assertNotIn('write', pages[0]['kinds'])
        self.assertEqual(pages[0]['classification'], 'exec-with-nontext')
        for i, p in enumerate(pages):
            self.assertEqual(p['sha256'], sha256(self.pei[i*4096:(i+1)*4096]).hexdigest())
            self.assertEqual(p['classification'] == 'text-only', p['kinds'] == ['exec'])

    def test_c_pins_are_whole_exec_pages(self):
        # Independent of the generator's per-page kinds: select from the raw
        # section intervals, then compare against bytes of the expanded volume.
        rows = re.findall(r'\{0x([0-9a-f]+)ULL, \{([^}]+)\}\}', layout.c_exec_pins(self.report))
        pins = [(int(gpa, 16), bytes(int(x, 16) for x in values.split(','))) for gpa, values in rows]
        expected = []
        for offset in range(0, len(self.pei), 4096):
            gpa = layout.PEI_BASE + offset
            if any(r['kind'] == 'exec' and r['start'] < gpa + 4096 and r['end'] > gpa
                   for r in self.report['intervals']):
                expected.append((gpa, sha256(self.pei[offset:offset+4096]).digest()))
        self.assertEqual(pins, expected)

    def test_image_pins(self):
        pins = self.report['loadable']
        self.assertEqual([p['ui'] for p in pins if p['core']], ['DxeCore'])
        core = pins[-1]
        self.assertEqual((core['ffs_guid'], core['image_size'], core['entry_rva'], core['preferred']),
                         ('d6a2cb7f-6a18-4e2f-b43b-9920a733700a', 0x25000, 0x12335, 0))
        # The PEI Core has its own owner; every other PEI module with relocations is pinned.
        modules = {m['ffs_guid']: m for m in self.report['modules']}
        for p in pins[:-1]:
            m = modules[p['ffs_guid']]
            self.assertEqual((p['ui'], p['image_size'], p['image_sha256'], p['preferred'] + p['entry_rva']),
                             (m['ui'], m['image_size'], m['image_sha256'], m['entry_gpa']))
        self.assertNotIn(layout.CORE, [p['ffs_guid'] for p in pins])
        self.assertLessEqual({'PcdPeim', 'DxeIpl', 'S3Resume2Pei', 'CpuMpPei'}, {p['ui'] for p in pins})
        # The C table holds the same rows, and the bytes behind them hash to their pins.
        rows = re.findall(r'\{0x([0-9a-f]+), 0x([0-9a-f]+), 0x([0-9a-f]+)ULL, ([01]), \{([^}]+)\}, \{([^}]+)\}\}',
                          layout.c_image_pins(self.report))
        self.assertEqual(len(rows), len(pins))
        # One row for each relocatable image of the two volumes, two files of one name included, with the name as the
        # file header holds it: the board compares it with a record in memory.
        pei, dxe, _ = layout._volumes(self.compact)
        names = []
        for fv, volume, wanted in ((pei, layout.PEIFV, 6), (dxe, layout.DXEFV, 5)):
            for offset, _, kind, body in layout.files(fv, volume):
                for _, typ, image in layout.sections(body) if kind == wanted else ():
                    if typ == 0x10 and layout.le(image, layout.le(image, 60, 4) + 24 + 156, 4):
                        names.append(bytes(fv[offset:offset + 16]))
        self.assertEqual([bytes(int(x, 16) for x in row[4].split(',')) for row in rows], names)
        for row, p, image in zip(rows, pins, loadable_bytes(self.compact)):
            self.assertEqual([int(x, 16) for x in row[:4]],
                             [p['image_size'], p['entry_rva'], p['preferred'], int(p['core'])])
            self.assertEqual(bytes(int(x, 16) for x in row[5].split(',')), sha256(image).digest())
            self.assertEqual(len(image), p['image_size'])

    def test_loadable_refusals(self):
        image = loadable_bytes(self.compact)[-1]
        h = int.from_bytes(image[60:64], 'little')
        opt, table = h + 24, int.from_bytes(image[h + 24 + 152:h + 24 + 156], 'little')
        self.assertTrue(layout._loadable(image, 'k', 'u', True))

        def word(value):
            return value.to_bytes(4, 'little')
        raw, block = (int.from_bytes(image[at:at + 4], 'little') for at in (opt + 240 + 16, table + 4))
        cases = {
            'not AMD64': [(h + 4, b'\x4c\x01')],
            'optional header size': [(h + 20, b'\xe0')],
            'PE32': [(opt, b'\x0b\x01')],
            'no relocation directory': [(opt + 108, word(5))],
            "SizeOfImage is not the file's": [(opt + 56, word(len(image) + 64))],
            'headers longer than a page': [(opt + 60, word(0x1040))],
            'section that moves when loaded': [(opt + 240 + 20, word(0x2000))],
            'section that grows when loaded': [(opt + 240 + 8, word(raw + 1))],
            'code in the one writable section': [(opt + 240 + 40 + 36, word(0xe0000040))],
            'two writable sections': [(opt + 240 + 2*40 + 36, word(0xc0000040))],
            'table in the headers': [(0x40, word(0) + word(8)), (opt + 152, word(0x40) + word(8))],
            'table that leaves the file': [(opt + 156, word(len(image) - table + 8))],
            'empty block': [(table + 4, word(0))],
            'block shorter than its header': [(table + 4, word(4)), (opt + 156, word(4))],
            'block longer than the table': [(opt + 156, word(block - 4))],
            'block length not a multiple of four': [(table + 4, word(10)), (opt + 156, word(10))],
            'another relocation type': [(table + 9, b'\x30')],
            'the same fixup twice': [(table + 10, image[table + 8:table + 10])],
            'fixup that reaches into the table': [(table, word(table - 0x1000) + word(12) + b'\xff\xaf\0\0'),
                                                  (opt + 156, word(12))]}
        for what, changes in cases.items():
            changed = image
            for off, change in changes:
                changed = replace(changed, off, change)
            with self.subTest(what), self.assertRaises(ValueError):
                layout._loadable(memoryview(bytes(changed)), 'k', 'u', True)
        with self.subTest('length not a multiple of 64'), self.assertRaises(ValueError):
            layout._loadable(memoryview(bytes(replace(image, opt + 56, word(len(image) + 4))) + bytes(4)), 'k', 'u', True)

    def test_image_list_refusals(self):
        pei, dxe, _ = layout._volumes(self.compact)
        loadable, sections = layout._loadable, layout.sections

        def pins_with(**fields):
            def stand_in(*args):
                pin = loadable(*args)
                return pin and {**pin, **fields}
            return stand_in
        cases = {'one DXE core': ('_loadable', pins_with(core=False)),
                 'two images of one size and entry': ('_loadable', pins_with(image_size=64, entry_rva=0)),
                 'one image and one name': ('sections', lambda body: [part for part in sections(body) for _ in range(2)])}
        for message, (name, stand_in) in cases.items():
            with self.subTest(message), mock.patch.object(layout, name, stand_in), \
                    self.assertRaisesRegex(ValueError, message):
                layout._loadable_images(pei, dxe)

    def test_authentication_no_pin_override(self):
        for data in (self.code[:-1], self.code + b'\0', replace(self.code, 0xffff, bytes([self.code[0xffff] ^ 1]))):
            with self.subTest(size=len(data)), self.assertRaisesRegex(ValueError, 'size/SHA-256'):
                layout.inspect(data)

    def test_compact_structural_refusals(self):
        # Exercise parsing *below* the digest guard, not a CLI admission bypass.
        for off, change in [(50, b'\0\0'), (0x78 + 16, b'\0'), (0x90, b'\xff\xff\xff'),
                            (0x94, b'\0'), (0xa4, b'\x1c'), (0xad, b'\xff'*8)]:
            with self.subTest(offset=off), self.assertRaises(ValueError):
                layout._extract(memoryview(replace(self.compact, off, change)))
        start, length = self.report['lzma_code_offset'], self.report['lzma_bytes']
        stream = bytes(self.compact[start:start + length])
        for candidate in (stream[:-100], stream + b'\0'):
            with self.assertRaises(ValueError):
                layout._inflate(candidate)

    def test_xip_structural_refusals(self):
        opt = 0x140 + 0x80 + 24
        table = opt + 240
        cases = [(0x40, b'\1'),                 # FV header checksum
                 (0xe8 + 23, b'\x00'),         # FFS state
                 (0x140 - 1, b'\x12'),         # TE instead of PE32
                 (opt + 16, b'\0'*4),          # entry in header
                 (opt + 24, b'\0'*8),          # preferred address is not XIP
                 (table + 8, b'\x41\x6e'),     # implicit virtual tail
                 (table + 40 + 12, b'\x40\x02'),  # overlapping RVA
                 (table + 20, b'\x80\x02'),    # Raw != RVA
                 (table + 39, b'\xe0'),        # writable executable section
                 (0xcffff, b'\0')]             # hidden file/free-tail garbage
        for off, change in cases:
            with self.subTest(offset=off), self.assertRaises(ValueError):
                layout._inventory(memoryview(replace(self.pei, off, change)))


def native(exe):
    with (ROOT / 'build/w01/W01CODE.FD').open('rb') as f:
        code = f.read(0x37c001)
    layout.inspect(code)  # the pinned file, or an exception
    with tempfile.TemporaryDirectory() as scratch:
        images = Path(scratch) / 'images.bin'
        images.write_bytes(b''.join(loadable_bytes(memoryview(code)[:0x348000])))
        return subprocess.run([exe, str(images)], check=False).returncode


if __name__ == '__main__':
    if len(sys.argv) == 3 and sys.argv[1] == '--native':
        sys.exit(native(sys.argv[2]))
    unittest.main()
