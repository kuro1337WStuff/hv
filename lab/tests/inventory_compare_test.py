"""Planted differences between outputs of inventory.exe: each has to be found, sorted and counted as inventory_compare says.

Run from the checkout root: python -B -m unittest lab.tests.inventory_compare_test
"""
import contextlib
import io
import json
import pathlib
import tempfile
import unittest

from lab import inventory_compare

BASE = """meta rev=0123456789ab
meta rights=user
meta uptime-s={uptime}
fact cpuid.00000001.00=00A20F12,00000800,7ED8320B,178BFBFF
cpu table.tsc-aux=00000000|00000001
fact insn.vmrun=exc:C000001D:at:0:rf:1
fact efi.8BE4DF61.BootCurrent=0000
fact table.idt.base={idt}
vary cpuid.0000000D.01={xsave}
time cost.cpuid=n:4000:tsc:{cost}:count:1,2,3
meta end=complete
"""
KNOWN = [{'key': 'insn.vm*', 'change': 'exc:C000001D(.*) -> exc:C0000096\\1', 'reason': 'EFER.SVME is on', 'todo': 'answer as with SVM off'}]

# A machine whose hypervisor took 21000h bytes at 7EDF000h, in front of a page that the firmware reserves, and the page 9F000h.
LOG = ('HV:IP:MEM:BLOCK=0000000007EDF000:BYTES=0000000000010000:SHOWN=0000000007EEF000:LOW=000000000009F000:TYPE=6\r\n')
MEMORY = [  # key, without, with
    ('map.physical.000000001000', '0000000A0000:type:3:flags:0000', '00000009F000:type:3:flags:0000'),
    ('map.physical.000000100000', '000007F00000:type:3:flags:0000', '000007EDF000:type:3:flags:0000'),
    ('map.physical.000007F01000', '000008000000:type:3:flags:0000', '000008000000:type:3:flags:0000'),
    ('map.physical', 'ranges:3:bytes:7F9E000', 'ranges:3:bytes:7F7C000'),
    ('map.reserved.000000001000', '0000000A0000:type:3:flags:0000', '00000009F000:type:3:flags:0000'),
    ('map.reserved', 'ranges:1:bytes:9F000', 'ranges:1:bytes:9E000'),
    ('map.loader-reserved.000000000000', '0000000A0000:type:3:flags:0000', '0000000A0000:type:3:flags:0000'),
    ('map.loader-reserved.000007EDF000', None, '000007F01000:type:3:flags:0000'),
    ('map.loader-reserved.000007F00000', '000007F01000:type:3:flags:0000', None),
    ('map.loader-reserved', 'ranges:2:bytes:A1000', 'ranges:2:bytes:C2000'),
    ('memory.usable', '7F9E000', '7F7C000'),
    ('shared.physical-pages', '7F9E', '7F7C'),
    ('nt.basic', '00000000AAAAAAAA001000009E7F000001000000', '00000000AAAAAAAA001000007C7F000001000000'),
    ('nt.physical-memory', '00E0F9070000000000000008', '00C0F7070000000000000008'),
    ('wmi.Win32_ComputerSystem.00.TotalPhysicalMemory', str(0x7F9E000), str(0x7F7C000)),
]


class InventoryCompareTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = pathlib.Path(folder.name)
        self.known = self.folder / 'known.json'
        self.known.write_text(json.dumps(KNOWN), encoding='utf-8')

    def outputs(self):
        """Two files for each arm as one machine gives them: only what may change does."""
        return [BASE.format(uptime=60 + n, idt=f'FFFF{n % 2:04d}', xsave=n, cost=f'{100 * n},200,300') for n in range(4)]

    def run_on(self, texts, split=2, known=None, logs=()):
        """(exit code, printed lines, error text) for the first `split` texts without and the others with the hypervisor.
        `known` is another list than that of this test, `logs` the texts of serial logs."""
        paths = []
        for n, text in enumerate(texts):
            paths.append(self.folder / f'{n}.txt')
            paths[-1].write_text(text, encoding='utf-8', newline='\n')
        more = []
        for n, text in enumerate(logs):
            path = self.folder / f'serial{n}.log'
            path.write_text(text, encoding='latin-1', newline='')
            more += ['--log'] * (not n) + [str(path)]
        return self.main(['--without', *paths[:split], '--with', *paths[split:], '--known', known or self.known, *more])

    def main(self, arguments):
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = inventory_compare.main([str(argument) for argument in arguments])
        return code, out.getvalue().splitlines(), err.getvalue()

    def pair(self, key, before, after):
        """Two files for each arm in which this one fact has another value with the hypervisor. None: no line."""
        texts = self.outputs()
        for n, text in enumerate(texts):
            value = after if n > 1 else before
            if value is not None:
                texts[n] = text.replace('fact insn.vmrun', f'fact {key}={value}\nfact insn.vmrun')
        return texts

    def plant(self, old, new, files=(2, 3)):
        texts = self.outputs()
        for n in files:
            self.assertIn(old, texts[n])
            texts[n] = texts[n].replace(old, new)
        return texts

    def test_two_arms_of_the_same_machine_do_not_differ(self):
        code, lines, _ = self.run_on(self.outputs())
        self.assertEqual(code, 0)
        self.assertFalse([line for line in lines if line.startswith(('NEW', 'KNOWN'))])
        self.assertIn('VARIES table.idt.base', lines)

    def test_a_new_difference_is_named_with_both_values(self):
        code, lines, _ = self.run_on(self.plant('BootCurrent=0000', 'BootCurrent=0003'))
        self.assertEqual(code, 1)
        at = lines.index('NEW efi.8BE4DF61.BootCurrent')
        self.assertEqual(lines[at + 1:at + 3], ['    without: 0000', '    with:    0003'])

    def test_a_difference_on_one_processor_is_found(self):
        code, lines, _ = self.run_on(self.plant('tsc-aux=00000000|00000001', 'tsc-aux=00000000|00000002'))
        self.assertEqual(code, 1)
        self.assertIn('NEW table.tsc-aux', lines)

    def test_a_missing_and_an_added_line_are_differences(self):
        texts = self.plant('fact efi.8BE4DF61.BootCurrent=0000\n', 'fact map.loader-reserved.0D814000=0DAF1000\n')
        code, lines, _ = self.run_on(texts)
        self.assertEqual(code, 1)
        self.assertIn('NEW efi.8BE4DF61.BootCurrent', lines)
        self.assertIn('NEW map.loader-reserved.0D814000', lines)
        self.assertEqual(sum(line.endswith(' absent') for line in lines), 2)

    def test_a_second_line_with_the_same_key_is_compared_too(self):
        texts = [text.replace('fact insn.vmrun', 'fact pci.none=first\nfact pci.none=second\nfact insn.vmrun') for text in self.outputs()]
        self.assertEqual(self.run_on(texts)[0], 0)
        texts[2], texts[3] = (text.replace('second', 'other') for text in texts[2:])
        code, lines, _ = self.run_on(texts)
        self.assertEqual(code, 1)
        self.assertIn('NEW pci.none#2', lines)

    def test_a_value_that_begins_or_stops_to_change_is_a_difference(self):
        code, lines, _ = self.run_on(self.plant('fact cpuid.00000001.00=', 'vary cpuid.00000001.00=', files=(0, 1)))
        self.assertEqual(code, 1)
        self.assertIn('NEW cpuid.00000001.00', lines)
        code, lines, _ = self.run_on(self.plant('fact cpuid.00000001.00=', 'vary cpuid.00000001.00='))
        self.assertEqual(code, 1)
        self.assertIn('NEW cpuid.00000001.00', lines)

    def test_a_fact_that_varies_only_with_the_hypervisor_fails(self):
        for new in ('BootCurrent=0003', 'Other=0000'):
            with self.subTest(new):
                code, lines, _ = self.run_on(self.plant('BootCurrent=0000', new, files=(3,)))
                self.assertEqual(code, 1)
                self.assertIn('VARIES ONLY WITH efi.8BE4DF61.BootCurrent', lines)

    def test_a_fact_that_varies_without_the_hypervisor_is_listed_apart(self):
        code, lines, _ = self.run_on(self.plant('BootCurrent=0000', 'BootCurrent=0003', files=(1,)))
        self.assertEqual(code, 0)
        self.assertIn('VARIES efi.8BE4DF61.BootCurrent', lines)

    def test_a_value_that_changes_in_every_run_is_printed(self):
        code, lines, _ = self.run_on(self.outputs())
        self.assertEqual(code, 0)
        at = lines.index('VARIES cpuid.0000000D.01')
        self.assertTrue(lines[at + 1].endswith(' 0 / (changes while the program runs) 1'), lines[at + 1])
        self.assertTrue(lines[at + 2].endswith(' 2 / (changes while the program runs) 3'), lines[at + 2])

    def test_what_every_run_was_refused_is_not_called_equal(self):
        code, lines, _ = self.run_on(self.pair('wmi', 'error:80041003', 'error:80041003'))
        self.assertEqual(code, 0)
        self.assertIn('NOT ASKED wmi: error:80041003', lines)
        self.assertIn(' 1 not asked,', lines[-1])
        code, lines, _ = self.run_on(self.pair('wmi', 'ok', 'error:80041003'))
        self.assertEqual(code, 1)
        self.assertIn('NEW wmi', lines)

    def test_varying_values_without_overlap_are_marked(self):
        texts = self.outputs()
        for n in (2, 3):
            texts[n] = texts[n].replace('idt.base=FFFF', 'idt.base=EEEE')
        code, lines, _ = self.run_on(texts)
        self.assertEqual(code, 0)
        self.assertIn('VARIES SEPARATE table.idt.base', lines)

    def test_a_known_difference_is_shown_with_its_reason_and_does_not_fail(self):
        code, lines, _ = self.run_on(self.plant('exc:C000001D', 'exc:C0000096'))
        self.assertEqual(code, 0)
        at = lines.index('KNOWN insn.vmrun')
        self.assertEqual(lines[at + 3:at + 5], ['    reason:  EFER.SVME is on', '    to do:   answer as with SVM off'])
        self.assertFalse([line for line in lines if line.startswith('UNSEEN')])

    def test_another_change_than_the_known_one_is_new(self):
        for value in ('ran', 'exc:C0000096:at:0:rf:0', 'exc:C0000096:at:0:rf:1:p:0,1'):
            with self.subTest(value):
                code, lines, _ = self.run_on(self.plant('exc:C000001D:at:0:rf:1', value))
                self.assertEqual(code, 1)
                self.assertIn('NEW insn.vmrun', lines)
        code, lines, _ = self.run_on(self.pair('insn.vmsave', 'ran', 'exc:C0000096:at:0:rf:1'))
        self.assertEqual(code, 1)
        self.assertIn('NEW insn.vmsave', lines)

    def test_an_entry_without_a_difference_is_named(self):
        _, lines, _ = self.run_on(self.outputs())
        self.assertIn('UNSEEN insn.vm*: EFER.SVME is on', lines)

    def test_a_difference_far_behind_in_a_value_is_found_and_shown(self):
        long = 'A' * 900
        code, lines, _ = self.run_on(self.pair('acpi', long + 'B' + long, long + 'C' + long))
        self.assertEqual(code, 1)
        at = lines.index('NEW acpi')
        self.assertIn('AB', lines[at + 1])
        self.assertIn('AC', lines[at + 2])
        each = [f'{cpu:035X}' for cpu in range(32)]
        code, lines, _ = self.run_on(self.pair('leaf', '|'.join(each), '|'.join(each[:20] + ['other'] + each[21:])))
        self.assertEqual(code, 1)
        at = lines.index('NEW leaf')
        self.assertEqual(lines[at + 2], '    with:    processor 20: other')

    def test_a_known_difference_does_not_hide_a_new_one(self):
        texts = self.plant('exc:C000001D', 'exc:C0000096')
        texts[2], texts[3] = (text.replace('BootCurrent=0000', 'BootCurrent=0003') for text in texts[2:])
        code, lines, _ = self.run_on(texts)
        self.assertEqual(code, 1)
        self.assertIn('KNOWN insn.vmrun', lines)
        self.assertIn('NEW efi.8BE4DF61.BootCurrent', lines)

    def test_times_are_shown_and_never_judged(self):
        code, lines, _ = self.run_on(self.plant('count:1,2,3', 'count:7000,8000,9000'))
        self.assertEqual(code, 0)
        at = lines.index('TIME cost.cpuid')
        self.assertEqual(sum('count:7000,8000,9000' in line for line in lines[at + 1:at + 5]), 2)

    def test_the_uptime_in_the_event_log_is_a_time(self):
        texts = [text.replace('fact insn.vmrun', f'fact event.EventLog.6013.00=<Data>{up}</Data>\nfact insn.vmrun')
                 for text, up in zip(self.outputs(), (5, 5, 10, 10))]
        code, lines, _ = self.run_on(texts)
        self.assertEqual(code, 0)
        self.assertIn('TIME event.EventLog.6013.00', lines)
        code, lines, _ = self.run_on(self.pair('event.EventLog.6008.00', 'a', 'b'))
        self.assertEqual(code, 1)
        self.assertIn('NEW event.EventLog.6008.00', lines)

    def test_unusable_input_is_refused(self):
        cases = {
            'not complete': self.plant('meta end=complete\n', '', files=(3,)),
            'differ in rights': self.plant('rights=user', 'rights=admin'),
            'differ in rev': self.plant('rev=0123456789ab', 'rev=ba9876543210'),
            'differ in logon': self.plant('meta rights=user', 'meta logon=other\nmeta rights=user'),
            'not a line': self.plant('meta uptime-s', 'garbage', files=(0,)),
        }
        for reason, texts in cases.items():
            with self.subTest(reason):
                code, _, error = self.run_on(texts)
                self.assertEqual(code, 2)
                self.assertIn(reason, error)
        with self.subTest('one file'):
            code, _, error = self.run_on(self.outputs(), split=1)
            self.assertEqual(code, 2)
            self.assertIn('at least two files', error)
        with self.subTest('one file in both arms'):
            self.run_on(self.outputs())
            files = [self.folder / f'{n}.txt' for n in range(3)]
            code, _, error = self.main(['--without', *files[:2], '--with', files[2], files[0], '--known', self.known])
            self.assertEqual(code, 2)
            self.assertIn('named twice', error)
        with self.subTest('a log without the block'):
            code, _, error = self.run_on(self.outputs(), logs=['HV:IP:START\r\n'])
            self.assertEqual(code, 2)
            self.assertIn('no line HV:IP:MEM', error)
        with self.subTest('logs of two blocks'):
            code, _, error = self.run_on(self.outputs(), logs=[LOG, LOG.replace('7EDF', '7EDE')])
            self.assertEqual(code, 2)
            self.assertIn('different blocks', error)

    def test_an_entry_has_to_say_why_and_what_it_covers(self):
        for entry, reason in (({'key': '*', 'reason': ' ', 'todo': 'x', 'change': '.*'}, 'needs key, reason and todo'),
                              ({'key': '*', 'reason': 'x', 'todo': 'x'}, 'needs one of change, clears, memory')):
            with self.subTest(reason):
                self.known.write_text(json.dumps([entry]), encoding='utf-8')
                code, _, error = self.run_on(self.outputs())
                self.assertEqual(code, 2)
                self.assertIn(reason, error)

    def memory(self, **changed):
        """The outputs of the machine of LOG. `changed`: another value with the hypervisor for a key, '.' written as '_'."""
        texts = self.outputs()
        table = {key: (before, after) for key, before, after in MEMORY}
        for key, value in changed.items():
            key = key.replace('__', '-').replace('_', '.')
            table[key] = table.get(key, (None,))[0], value
        for n, text in enumerate(texts):
            facts = ''.join(f'fact {key}={pair[n > 1]}\n' for key, pair in table.items() if pair[n > 1] is not None)
            texts[n] = text.replace('fact insn.vmrun', facts + 'fact insn.vmrun')
        return texts

    def test_memory_is_known_as_far_as_it_follows_from_the_log(self):
        known = inventory_compare.KNOWN
        code, lines, _ = self.run_on(self.memory(), known=known, logs=[LOG, LOG])
        self.assertEqual((code, [line for line in lines if line.startswith('NEW')]), (0, []))
        self.assertIn('KNOWN map.loader-reserved.000007EDF000', lines)
        altered = {'memory_usable': '3FBE000', 'nt_basic': '0' * 40, 'map_loader__reserved_000080000000': '000090000000:type:3:flags:0000',
                   'map_physical_000000100000': '000007EDE000:type:3:flags:0000', 'map_loader__reserved': 'ranges:3:bytes:100C2000'}
        for key, value in altered.items():
            with self.subTest(key):
                code, lines, _ = self.run_on(self.memory(**{key: value}), known=known, logs=[LOG])
                self.assertEqual(code, 1)
                self.assertIn('NEW ' + key.replace('__', '-').replace('_', '.'), lines)
        with self.subTest('without the log'):
            code, lines, _ = self.run_on(self.memory(), known=known)
            self.assertEqual(code, 1)
            self.assertIn('NEW memory.usable', lines)

    def test_a_block_inside_a_range_leaves_a_range_on_both_sides(self):
        facts = {'map.physical.000000100000': '000007F00000:type:3:flags:0000'}
        found = inventory_compare.expected_memory(facts, [(0x200000, 0x300000)])
        self.assertEqual({key: value for key, value in found.items() if key.startswith('map.physical')}, {
            'map.physical.000000100000': '000000200000:type:3:flags:0000',
            'map.physical.000000300000': '000007F00000:type:3:flags:0000',
            'map.physical': 'ranges:2:bytes:7D00000'})

    def test_the_list_of_the_repository_is_usable_and_covers_no_whole_class(self):
        entries = inventory_compare.known_list(inventory_compare.KNOWN)
        self.assertTrue(entries)
        for key in ('cpuid.00000001.00', 'insn.cpuid.wire', 'insn32.cpuid.1', 'nt.hypervisor', 'smbios.type001.00', 'firmware.ACPI.FACP',
                    'device.ACPI\\PNP0501\\1', 'event.EventLog.6008.00', 'volumes', 'efi.8BE4DF61.BootOrder',
                    'wmi.Win32_ComputerSystem.00.HypervisorPresent'):
            for change in (('1', '0'), ('ran', 'exc:C000001D:at:0:rf:1'), ('absent', 'planted'), ('00000008', '00000000')):
                self.assertIsNone(inventory_compare.match(entries, key, *change), key)

    def test_the_list_of_the_repository_covers_a_change_and_not_its_neighbours(self):
        entries = inventory_compare.known_list(inventory_compare.KNOWN)
        ud, gp = 'exc:C000001D:at:0:rf:1', 'exc:C0000005:at:0:rf:1:p:0,FFFFFFFFFFFFFFFF'
        guard = 'wmi.Win32_DeviceGuard.00.AvailableSecurityProperties'
        cases = (  # key, without, with, covered
            ('insn.vmrun', ud, gp, True),
            ('insn32.vmrun', ud, gp, True),
            ('insn.vmrun', ud, gp.replace('at:0:rf:1', 'at:3:rf:0'), False),
            ('insn.vmmcall.zero', 'ran:rax:FFFFFFFF', ud, True),
            ('insn.vmmcall.zero', 'ran:rax:FFFFFFFF', ud.replace('rf:1', 'rf:0'), False),
            ('insn.vmmcall.zero', ud, 'ran', False),
            ('insn.vmmcall.16-bytes', gp, ud, False),
            ('description.cpu.FeatureSet', 'FF3D3B3C', 'FF3D3B34', True),
            ('description.cpu.FeatureSet', 'FF3D3B34', 'FF3D3B3C', False),
            ('description.cpu.FeatureSet', 'FF3D3B3C', '00000000', False),
            ('nt.processor', '09001A0000440400FFBDBBBC', '09001A0000440400FFBDBBB4', True),
            ('nt.processor', '09001A0000440400FFBDBBBC', '09001B0000440400FFBDBBB4', False),
            (guard, '1:4:5:6:7', '4:5:6:7', True),
            (guard, '1:4:5:6:7', 'none', False),
            ('feature.21', '0', '1', False),
            ('volume.D.root', 'error:21', 'BOOT.CAT/ESP.IMG', True),
            ('volume.D.root', 'error:21', 'BOOT.CAT/ESP.IMG/OTHER', False),
        )
        for key, before, after, covered in cases:
            with self.subTest(f'{key}: {before} -> {after}'):
                self.assertEqual(bool(inventory_compare.match(entries, key, before, after)), covered)


if __name__ == '__main__':
    unittest.main()
