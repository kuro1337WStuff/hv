"""Offline status record interpretation controls. No bench, guest or boot receipt."""
from pathlib import Path
import struct
import sys
import unittest
from uuid import UUID

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from stock_status_records import decode


class StatusRecordsTest(unittest.TestCase):
    def test_pei_requires_active_progress_not_same_number_error(self):
        buf = bytearray(1056)
        guid = UUID('060cc026-4c0d-4dda-8f41-595fef00a502').bytes_le
        struct.pack_into('<HHI16sHHI', buf, 0, 4, 1056, 0, guid, 0, 2, 85)
        for slot, record in enumerate([(0x80000002, 0x03021001, 0),
                                       (1, 0x03021001, 1), (1, 0x03021001, 0)]):
            struct.pack_into('<III', buf, 32 + 12 * slot, *record)
        self.assertEqual(decode('pei-hob', buf)['matches'], [])
        struct.pack_into('<H', buf, 26, 3)
        self.assertEqual(decode('pei-hob', buf)['matches'], [{'logical_index': 2, 'event': 'pei-handoff'}])
        struct.pack_into('<HH', buf, 24, 1, 2)
        self.assertEqual(decode('pei-hob', buf)['matches'][0]['logical_index'], 0)
        buf[8] ^= 1
        with self.assertRaises(ValueError):
            decode('pei-hob', buf)

    def test_runtime_wrap_and_reverse_order(self):
        buf = bytearray(1036)
        struct.pack_into('<III', buf, 0, 1, 86, 85)
        struct.pack_into('<III', buf, 12 + 12 * 84, 1, 0x03041001, 0)
        struct.pack_into('<III', buf, 12, 1, 0x03051005, 0)
        report = decode('dxe-table', buf)
        self.assertTrue(report['handoff_before_connect'])
        self.assertEqual([m['logical_index'] for m in report['matches']], [83, 84])
        struct.pack_into('<III', buf, 0, 0, 85, 85)
        self.assertFalse(decode('dxe-table', buf)['handoff_before_connect'])
        struct.pack_into('<III', buf, 0, 1, 1, 85)
        self.assertEqual(decode('dxe-table', buf)['matches'], [{'logical_index': 0, 'event': 'bds-connect'}])

    def test_inconsistent_and_partial_captures_refused(self):
        for index, total, capacity in [(85, 85, 85), (2, 86, 85), (0, 85, 0), (0, 85, 86)]:
            buf = struct.pack('<III', index, total, capacity) + bytes(1024)
            with self.subTest(index=index, total=total, capacity=capacity), self.assertRaises(ValueError):
                decode('dxe-table', buf)
        buf = struct.pack('<III', 0, 0, 85) + bytes(1024)
        for bad in (buf[:-1], buf + b'\0'):
            with self.assertRaises(ValueError):
                decode('dxe-table', bad)


if __name__ == '__main__':
    unittest.main()
