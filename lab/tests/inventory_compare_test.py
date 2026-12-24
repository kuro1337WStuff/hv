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
KNOWN = [{'key': 'insn.vm*', 'with': r'exc:C0000096.*', 'reason': 'EFER.SVME is on', 'todo': 'answer as with SVM off'}]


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

    def run_on(self, texts, split=2):
        """(exit code, printed lines, error text) for the first `split` texts without and the others with the hypervisor."""
        paths = []
        for n, text in enumerate(texts):
            paths.append(self.folder / f'{n}.txt')
            paths[-1].write_text(text, encoding='utf-8', newline='\n')
        paths = [str(path) for path in paths]
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = inventory_compare.main(['--without', *paths[:split], '--with', *paths[split:], '--known', str(self.known)])
        return code, out.getvalue().splitlines(), err.getvalue()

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

    def test_a_value_that_begins_to_change_is_a_difference(self):
        code, lines, _ = self.run_on(self.plant('fact cpuid.00000001.00=', 'vary cpuid.00000001.00='))
        self.assertEqual(code, 1)
        self.assertIn('NEW cpuid.00000001.00', lines)

    def test_a_value_that_differs_in_one_file_of_an_arm_is_listed_apart(self):
        code, lines, _ = self.run_on(self.plant('BootCurrent=0000', 'BootCurrent=0003', files=(3,)))
        self.assertEqual(code, 0)
        self.assertIn('VARIES efi.8BE4DF61.BootCurrent', lines)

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

    def test_another_value_than_the_known_one_is_new(self):
        code, lines, _ = self.run_on(self.plant('exc:C000001D:at:0:rf:1', 'ran'))
        self.assertEqual(code, 1)
        self.assertIn('NEW insn.vmrun', lines)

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

    def test_unusable_input_is_refused(self):
        cases = {
            'not complete': self.plant('meta end=complete\n', '', files=(3,)),
            'differ in rights': self.plant('rights=user', 'rights=admin'),
            'differ in rev': self.plant('rev=0123456789ab', 'rev=ba9876543210'),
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

    def test_a_known_entry_without_a_reason_is_refused(self):
        self.known.write_text(json.dumps([{'key': '*', 'reason': ' ', 'todo': 'x'}]), encoding='utf-8')
        code, _, error = self.run_on(self.outputs())
        self.assertEqual(code, 2)
        self.assertIn('needs key, reason and todo', error)

    def test_the_list_of_the_repository_is_usable_and_covers_no_whole_class(self):
        entries = inventory_compare.known_list(inventory_compare.KNOWN)
        self.assertTrue(entries)
        for key in ('cpuid.00000001.00', 'insn.cpuid.wire', 'nt.hypervisor', 'wmi.Win32_ComputerSystem.00.HypervisorPresent'):
            self.assertIsNone(inventory_compare.match(entries, key, 'planted'), key)
        # An exception of ours that a program can tell from the processor's by RF is not the known one.
        self.assertIsNone(inventory_compare.match(entries, 'insn.vmmcall.zero', 'exc:C000001D:at:0:rf:0'))
        # Covered is that SVM looks switched off, not that the feature bits lose or gain that bit the other way round.
        self.assertTrue(inventory_compare.match(entries, 'description.cpu.FeatureSet', 'FF3D3B34'))
        self.assertIsNone(inventory_compare.match(entries, 'description.cpu.FeatureSet', 'FF3D3B3C'))


if __name__ == '__main__':
    unittest.main()
