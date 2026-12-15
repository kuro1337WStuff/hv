"""Host-only installed disk intake controls using a sparse, synthetic VHDX layout."""
from hashlib import file_digest, sha256
from pathlib import Path
import struct
import tempfile
import unittest

from lab import stage_installed_disk as disk


MIB = 1 << 20
BAT = 3 * MIB


def seal(blob):
    """Fill a record's CRC32C field after editing it."""
    struct.pack_into('<I', blob, 4, disk.checksum(blob))
    return blob


def prefix():
    """Make a metadata envelope with the first post-bitmap logical block present."""
    data = bytearray(4 * MIB)
    data[:8] = b'vhdxfile'
    for seq in (1, 2):
        head = bytearray(4096)
        struct.pack_into('<4sIQ', head, 0, b'head', 0, seq)
        struct.pack_into('<HHIQ', head, 64, 0, 1, MIB, MIB)
        data[seq * 65536:seq * 65536 + 4096] = seal(head)
    table = bytearray(65536)
    struct.pack_into('<4sII', table, 0, b'regi', 0, 2)
    for i, (tag, region) in enumerate(disk.REGIONS.items()):
        struct.pack_into('<16sQII', table, 16 + 32 * i, tag.bytes_le, *region)
    data[3 * 65536:5 * 65536] = seal(table) * 2
    meta = 2 * MIB
    struct.pack_into('<8s2xH', data, meta, b'metadata', 5)
    offset = 65536
    for i, (tag, (size, flags, value)) in enumerate(disk.ITEMS.items(), 1):
        struct.pack_into('<16sIIII', data, meta + 32 * i, tag.bytes_le, offset, size, flags, 0)
        data[meta + offset:meta + offset + size] = value or bytes(range(size))
        offset += size
    struct.pack_into('<Q', data, BAT + 8 * 127, 2)
    struct.pack_into('<Q', data, BAT + 8 * 129, 4 * MIB + 6)
    return data


class InstalledInputTest(unittest.TestCase):
    def test_stages_only_a_map_and_never_replaces_a_view(self):
        with tempfile.TemporaryDirectory() as work:
            image = Path(work) / 'baseline.vhdx'
            target = Path(work) / 'disk.map'
            with image.open('xb') as stream:
                stream.write(prefix())
                stream.truncate(36 * MIB)
            with image.open('rb') as stream:
                pin = file_digest(stream, 'sha256').hexdigest()
            with self.assertRaisesRegex(ValueError, 'read-only'):
                disk.stage(image, pin, target)
            image.chmod(0o400)
            with self.assertRaisesRegex(ValueError, 'SHA-256'):
                disk.stage(image, '0' * 64, target)
            self.assertFalse(target.exists())
            receipt = disk.stage(image, pin, target)
            expected = [0] * 1536
            expected[128] = 1
            self.assertEqual(target.read_bytes(), bytes.fromhex(pin) + struct.pack('<1536I', *expected))
            self.assertEqual(receipt, sha256(target.read_bytes()).hexdigest())
            with self.assertRaises(FileExistsError):
                disk.stage(image, pin, target)
            self.assertEqual(sha256(target.read_bytes()).hexdigest(), receipt)
            self.assertEqual({image, target}, set(Path(work).iterdir()))

    def test_rejects_unclean_redundancy_or_another_profile(self):
        data = prefix()
        for offset in (0, 65536 + 11, 4 * 65536 + 28, 2 * MIB + 65536 + 4,
                       2 * MIB + 65536 + 9, 2 * MIB + 65536 + 16):
            with self.subTest(offset=offset):
                data[offset] ^= 2
                with self.assertRaises(ValueError):
                    disk.verify_layout(data)
                data[offset] ^= 2
        head = data[131072:131072 + 4096]
        head[48] = 1
        data[131072:131072 + 4096] = seal(head)
        with self.assertRaisesRegex(ValueError, 'active log'):
            disk.verify_layout(data)

    def test_rejects_non_data_offsets_aliases_and_unspecified_payloads(self):
        data = bytearray(36 * MIB)
        data[:4 * MIB] = prefix()
        for slot, entry in ((128, 6), (0, 4 * MIB + 6), (129, 2 * MIB + 6),
                            (129, 5 * MIB + 6), (129, 36 * MIB + 6), (129, 4 * MIB + 14),
                            (129, 1), (129, 3), (129, 4), (129, 5), (129, 7), (129, 0)):
            with self.subTest(slot=slot, entry=entry):
                struct.pack_into('<Q', data, BAT + slot * 8, entry)
                with self.assertRaises(ValueError):
                    disk.payload_map(data)
                struct.pack_into('<Q', data, BAT + slot * 8, 4 * MIB + 6 if slot == 129 else 0)
        struct.pack_into('<Q', data, BAT + 129 * 8, 0)
        struct.pack_into('<Q', data, BAT + 1546 * 8, 4 * MIB + 6)
        self.assertEqual(disk.payload_map(data), bytes(1535 * 4) + b'\x01\x00\x00\x00')
        data.pop()
        with self.assertRaisesRegex(ValueError, 'length'):
            disk.payload_map(data)
