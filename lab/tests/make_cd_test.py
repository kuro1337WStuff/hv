"""The CD image of lab/make_cd.py, read back by its boot catalog and by each of its file systems.

Run from the checkout root: python -B -m unittest lab.tests.make_cd_test
"""
import io
import os
import struct
import tempfile
import unittest
from pathlib import Path

import pycdlib
from pyfatfs.PyFatFS import PyFatBytesIOFS

from lab import make_cd

LOADER, WINDOWS = b'our loader\0HV:IP:LINK:FOR:ID=\0', b'the boot manager of Windows'
KEPT = {'/efi/microsoft/boot/hvbootmg.efi': WINDOWS, '/efi/microsoft/boot/bcd': bytes(range(256)) * 97,
        '/efi/microsoft/boot/de-de/bootmgr.efi.mui': b'text', '/efi/microsoft/recovery/bcd': b'another BCD',
        '/hvlink.txt': b'the addresses that the loader reads in the root of its volume'}
OF_WINDOWS = {'/system volume information/wpsettings.dat': b'1', '/$recycle.bin/desktop.ini': b'2'}
SECTOR = 2048


def in_fat(raw):
    """The files of the image that the boot catalog names (El Torito: boot record in sector 17, the catalog's place at 47h)."""
    catalog = struct.unpack_from('<I', raw, 17 * SECTOR + 0x47)[0] * SECTOR
    assert raw[catalog + 1] == 0xEF and raw[catalog + 32] == 0x88 and not raw[catalog + 33], 'no entry for EFI without emulation'
    count, at = struct.unpack_from('<HI', raw, catalog + 38)
    with PyFatBytesIOFS(io.BytesIO(raw[at * SECTOR:at * SECTOR + count * 512])) as fs:
        return {path.lower(): fs.readbytes(path) for path in fs.walk.files()}


def in_cd(raw, kind):
    cd, found = pycdlib.PyCdlib(), {}
    cd.open_fp(io.BytesIO(raw))
    for folder, _, names in cd.walk(**{kind: '/'}):
        for name in names:
            out = io.BytesIO()
            cd.get_file_from_iso_fp(out, **{kind: f"{folder.rstrip('/')}/{name}"})
            found[f"{folder.rstrip('/')}/{name}".lower()] = out.getvalue()
    cd.close()
    return found


@unittest.skipUnless(os.name == 'nt', 'IMAPI2 of Windows writes the image')
class MakeCd(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.home = Path(folder.name) / "the owner's folder"
        self.tree, self.iso, self.loader = self.home / 'tree', self.home / 'new.iso', self.home / 'loader.efi'
        for name, data in {**KEPT, **OF_WINDOWS, '/efi/boot/bootx64.efi': WINDOWS}.items():
            path = self.tree / name[1:]
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
        self.loader.write_bytes(LOADER)

    def refused(self, why):
        before = sorted(self.home.iterdir())
        with self.assertRaisesRegex(SystemExit, why):
            make_cd.make(self.tree, self.loader, self.iso)
        self.assertEqual(sorted(self.home.iterdir()), before)

    def test_the_loader_is_what_the_firmware_starts_and_nothing_else_is(self):
        self.assertEqual(make_cd.make(self.tree, self.loader, self.iso), len(KEPT) + 1)
        raw = self.iso.read_bytes()
        self.assertEqual(in_fat(raw), {**KEPT, '/efi/boot/bootx64.efi': LOADER})
        self.assertEqual(in_cd(raw, 'udf_path'), KEPT)
        self.assertEqual(sorted(in_cd(raw, 'iso_path').values()), sorted(KEPT.values()))
        self.assertEqual((self.tree / 'efi/boot/bootx64.efi').read_bytes(), WINDOWS)  # the tree is only read

    def test_an_iso_that_is_there_stays_as_it_is(self):
        self.iso.write_bytes(b'the master copy')
        self.refused('is there already')
        self.assertEqual(self.iso.read_bytes(), b'the master copy')

    def test_a_boot_manager_under_the_name_that_the_firmware_knows(self):
        boot = self.tree / 'efi/microsoft/boot'
        (boot / 'bootmgfw.efi').write_bytes(WINDOWS)
        self.refused('has to be renamed')
        (boot / 'bootmgfw.efi').unlink()
        (boot / 'hvbootmg.efi').unlink()
        self.refused('has to be renamed')

    def test_a_loader_of_the_bench(self):
        for loader in (b'packets-card, which hides the port and leaves it open', b'hide-0200 link\0HV:IP:LINK:FOR:CLASS=\0'):
            self.loader.write_bytes(loader)
            self.refused('not the loader of')


if __name__ == '__main__':
    unittest.main()
