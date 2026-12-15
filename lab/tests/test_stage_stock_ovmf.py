"""Run: python -m unittest discover -s lab/tests -p test_stage_stock_ovmf.py"""
from hashlib import sha256
from pathlib import Path
import stat
import tempfile
import unittest
from unittest.mock import patch
from zipfile import ZIP_DEFLATED, ZipFile

from lab import stage_stock_ovmf as ovmf


class StockFlashTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.source = self.root / 'input'
        self.source.mkdir()
        pins = {}
        for i, (name, (size, _)) in enumerate(ovmf.MEMBERS.items(), 1):
            data = bytes([i]) * size
            (self.source / name).write_bytes(data)
            pins[name] = size, sha256(data).hexdigest()
        self.assertEqual((pins['W01CODE.FD'][0], pins['W01VARS.FD'][0]), (0x37c000, 0x84000))
        # Only test input identities change; the CLI has no digest override.
        replace = patch.object(ovmf, 'MEMBERS', pins)
        replace.start()
        self.addCleanup(replace.stop)

    def test_fresh_attempt_preserves_state(self):
        one, two = self.root / 'one', self.root / 'two'
        ovmf.stage(self.source, one)
        code, nv = one / 'W01CODE.FD', one / 'W01VARS.FD'
        self.assertEqual(code.read_bytes(), (self.source / code.name).read_bytes())
        self.assertFalse(code.stat().st_mode & stat.S_IWUSR)
        self.assertEqual(nv.read_bytes(), (self.source / nv.name).read_bytes())
        nv.write_bytes(b'changed state')
        with self.assertRaises(FileExistsError):
            ovmf.stage(self.source, one)
        ovmf.stage(self.source, two)
        self.assertEqual(nv.read_bytes(), b'changed state')
        self.assertEqual((two / nv.name).read_bytes(), bytes([2]) * 0x84000)
        self.assertEqual({p.name for p in two.iterdir()}, {code.name, nv.name})
        self.assertFalse(code.samefile(self.source / code.name))
        self.assertFalse((two / nv.name).samefile(self.source / nv.name))

    def test_corrupt_or_wrong_size_member_leaves_no_attempt(self):
        attempt = self.root / 'rejected'
        for member in ovmf.MEMBERS:
            path = self.source / member
            original = path.read_bytes()
            for bad in (original[:-1], original + b'x', b'x' + original[1:]):
                with self.subTest(member=member, size=len(bad)):
                    path.write_bytes(bad)
                    with self.assertRaises(ValueError):
                        ovmf.stage(self.source, attempt)
                    self.assertFalse(attempt.exists())
            path.write_bytes(original)

    def test_archive_identity_is_separate_from_members(self):
        archive = self.root / 'artifact.zip'
        with ZipFile(archive, 'w', compression=ZIP_DEFLATED) as package:
            for path in self.source.iterdir():
                package.write(path, path.name)
        data = archive.read_bytes()
        with patch.object(ovmf, 'ARCHIVE', (len(data), sha256(data).hexdigest())):
            ovmf.stage(archive, self.root / 'accepted')
            archive.write_bytes(data[:-1] + bytes([data[-1] ^ 1]))
            with self.assertRaisesRegex(ValueError, 'SHA-256 mismatch'):
                ovmf.stage(archive, self.root / 'rejected')
            self.assertFalse((self.root / 'rejected').exists())


if __name__ == '__main__':
    unittest.main()
