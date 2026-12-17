"""Invented records only (synthetic_hvbench.py): they test parsing, cross-checks and refusals,
not any machine. Set HVBENCH_SIM_DIR to a directory written by
`build\\hvbench_wire_test.exe <dir>` to also parse the real program's (simulated-exit) output."""
import atexit
import contextlib
import csv
import io
import json
import os
from pathlib import Path
import re
import shutil
import sys
from tempfile import TemporaryDirectory, mkdtemp
import unittest
from unittest import mock

import hvbench_results as results
import synthetic_hvbench

FIXTURES = Path(mkdtemp(prefix='hvbench-synthetic-'))
atexit.register(shutil.rmtree, FIXTURES, ignore_errors=True)
for _name, _text in synthetic_hvbench.texts().items():
    (FIXTURES / f'{_name}.txt').write_text(_text, encoding='utf-8', newline='')
HV, NOHV, SERIAL = (FIXTURES / n for n in ('hv.txt', 'nohv.txt', 'serial.txt'))
TIMING_HV, TIMING_SERIAL = FIXTURES / 'timing_hv.txt', FIXTURES / 'timing_serial.txt'
SIM_DIR = os.environ.get('HVBENCH_SIM_DIR')


def load_edited(directory, hv=None, nohv=None, serial=None, **kwargs):
    """load() with one fixture's text replaced by edit(text)."""
    paths = []
    for name, source, edit in (('hv.log', HV, hv), ('nohv.log', NOHV, nohv), ('serial.log', SERIAL, serial)):
        text = source.read_text(encoding='utf-8')
        path = Path(directory) / name
        path.write_text(edit(text) if edit else text, encoding='utf-8', newline='')
        paths.append(path)
    return results.load(*paths, 'synthetic', **kwargs)


class TestHvbenchResults(unittest.TestCase):
    def setUp(self):
        self.tmp = TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)

    def refused(self, message, **edits):
        with self.assertRaisesRegex(ValueError, message):
            load_edited(self.tmp.name, **edits)

    def test_fixture_pair_loads_and_accounts_for_every_exit(self):
        self.assertEqual(synthetic_hvbench.texts(), synthetic_hvbench.texts())  # deterministic
        data = results.load(HV, NOHV, SERIAL, 'synthetic')
        self.assertEqual([w['workload'] for w in data['hv']['workloads']][-1], 'wire_xprof_read')
        rows = {r['workload']: r for r in results.ratio_rows(data)}
        self.assertEqual(sorted(rows), ['compute_splitmix', 'cpuid_leaf0', 'cpuid_leaf1', 'mem_first_touch_4k',
                                        'qpc_read', 'rdtsc_lfence', 'syscall_nt_query_process'])
        self.assertEqual(rows['cpuid_leaf0']['exits_per_unit'], 1.0)  # the window excludes its own wire requests
        self.assertEqual(rows['rdtsc_lfence']['exits_per_unit'], 1.0)
        self.assertEqual(rows['compute_splitmix']['exits_per_unit'], 0.0)
        self.assertEqual(rows['mem_first_touch_4k']['exits_per_unit'], 0.3125)  # 18h at 1/4 + 400h at 1/16 per page
        self.assertAlmostEqual(rows['cpuid_leaf0']['ratio'], 31_000 / 1_900)
        self.assertAlmostEqual(rows['cpuid_leaf0']['host_ns_per_unit'], 9_000 / 3.0)  # 9000 cycles at the invented 3 GHz
        self.assertAlmostEqual(data['tsc_hz'], 3.0e9, delta=3.0e9 * 1e-6)
        final = data['final_dump']
        self.assertEqual(final['total'], sum(k['count'] for k in final['kinds']) + final['ovf']['count'])
        self.assertGreaterEqual(final['total'], data['windows'][('__at_end__', 'total')]['total_exits'])
        self.assertAlmostEqual(data['tsc_hz'], final['tsc'] * 1e7 / final['ref'])

    def test_fast_path_row_is_reported_apart_and_tiles_the_window(self):
        data = results.load(HV, NOHV, SERIAL, 'synthetic')
        window = data['windows'][('mem_first_touch_4k', 'delta')]
        units = 3 * 4_096
        self.assertEqual((window['fast_count'], window['fast_cycles']), (6 * units, 6 * units * 450))
        # the stub's exits are in no EXITCODE row and not in the count of exits that reach C
        self.assertEqual(window['total_exits'], sum(e['count'] for e in window['exits']))
        self.assertEqual(window['total_exits'], round(0.3125 * units))
        # ...and the window tiles only with the row
        three = window['host_cycles'] + window['guest_cycles'] + window['serial_cycles']
        self.assertEqual(three + window['fast_cycles'], window['tsc_elapsed'])
        self.assertLess(three, window['tsc_elapsed'])
        final = data['final_dump']
        self.assertEqual(final['host'] + final['guest'] + final['serial'] + final['fast']['cycles'], final['tsc'])
        self.assertGreaterEqual(final['fast']['count'], data['windows'][('__at_end__', 'total')]['fast_count'])
        fast = [r for r in results.profile_rows(data) if r['exitcode'] == results.FAST_ROW]
        self.assertEqual({(r['workload'], r['window']) for r in fast},
                         {('__at_start__', 'total'), ('mem_first_touch_4k', 'delta'),
                          ('syscall_nt_query_process', 'delta'), ('__at_end__', 'total'),
                          ('mark=0x48564245454e44', 'serial-dump')})
        row = next(r for r in fast if r['workload'] == 'mem_first_touch_4k')
        self.assertEqual((row['count'], row['cycles_per_exit'], row['exits_per_unit']), (6 * units, 450.0, 6.0))
        manifest = results.write_outputs(data, self.tmp.name)
        self.assertEqual((manifest['end_dump']['fast_count'], manifest['end_dump']['fast_cycles']),
                         (final['fast']['count'], final['fast']['cycles']))

    def test_dropping_the_fast_path_row_is_refused(self):
        strip = lambda text: re.sub(r' fast_count=\d+ fast_cycles=\d+', '', text)
        self.refused('missing fast_count, fast_cycles', hv=strip)

        def zero_cycles(text):  # the row is there but empty: the three other terms no longer reach elapsed
            return re.sub(r'(workload=mem_first_touch_4k window=delta .* fast_cycles=)\d+', r'\g<1>0', text)
        self.refused('window mem_first_touch_4k: tiling flag contradicts its numbers', hv=zero_cycles)
        self.refused('window mem_first_touch_4k: intervals do not tile and no TSC anomaly',
                     hv=lambda t: re.sub(r'(workload=mem_first_touch_4k window=delta .*) tiling=ok', r'\g<1> tiling=gap',
                                         zero_cycles(t)))
        self.refused('dump has no FAST line', serial=lambda t: re.sub(r'HV:XPROF:FAST:[^\n]*\n', '', t, count=1))
        self.refused('HOST \\+ GUEST \\+ SERIAL \\+ FAST cycles differ from TSC',
                     serial=lambda t: re.sub(r'(HV:XPROF:FAST:N=[0-9A-F]{16}:C=)[0-9A-F]{16}', r'\g<1>' + '0' * 16, t))
        self.refused('FAST outside a dump or before OVF',
                     serial=lambda t: re.sub(r'(HV:XPROF:FAST:[^\n]*\n)', r'\1\1', t, count=1))
        self.refused('unsupported layout', serial=lambda t: t.replace('BEGIN:V=0000000000000002', 'BEGIN:V=0000000000000001'))

        def cycles_without_count(text):  # the cycles still tile, but no row would carry them
            return re.sub(r'(workload=mem_first_touch_4k window=delta .* fast_count=)\d+', r'\g<1>0', text)
        self.refused('window mem_first_touch_4k: fast_cycles without a fast_count', hv=cycles_without_count)
        self.refused('FAST cycles without a FAST count',
                     serial=lambda t: re.sub(r'HV:XPROF:FAST:N=[0-9A-F]{16}', 'HV:XPROF:FAST:N=' + '0' * 16, t))

        def older_fast(text):  # a self-consistent dump with fewer stub-retired exits than the guest's end window saw
            m = re.search('HV:XPROF:FAST:N=([0-9A-F]{16})', text)
            return text.replace(m[0], f'HV:XPROF:FAST:N={int(m[1], 16) - 1:016X}')
        self.refused('different runs', serial=older_fast)

    def test_timing_pass_is_a_separate_kind_of_run(self):
        data = results.load(TIMING_HV, NOHV, TIMING_SERIAL, 'synthetic')
        self.assertEqual((data['profile'], data['windows'], data['final_dump'], data['tsc_hz']), ('off', {}, None, None))
        rows = results.ratio_rows(data)
        self.assertEqual(len(rows), 7)
        self.assertTrue(all(r['hv_profile'] == 'off' and r['exits_per_unit'] == '' and r['host_ns_per_unit'] == ''
                            for r in rows))  # a timing pass makes no profile claim
        manifest = results.write_outputs(data, self.tmp.name)
        self.assertEqual((manifest['pass_kind'], manifest['end_dump'], manifest['tsc_hz']), ('timing-pass', None, None))
        self.assertEqual(sorted(p.name for p in Path(self.tmp.name).iterdir()),
                         ['hvbench-ratios.timing-pass.csv', 'hvbench-workloads.timing-pass.csv', 'manifest.timing-pass.json'])
        # the serial log of the profile boot does not belong to the timing boot's guest log, and vice versa
        with self.assertRaisesRegex(ValueError, 'no receipt of the hv log\'s (first|final) exit count'):
            results.load(TIMING_HV, NOHV, SERIAL, 'synthetic')
        with self.assertRaisesRegex(ValueError, 'no receipt of the hv log\'s (first|final) exit count'):
            results.load(HV, NOHV, TIMING_SERIAL, 'synthetic')

    def test_a_serial_log_that_stops_at_the_first_receipt_is_not_a_completed_benchmark(self):
        def logon_only(text):  # what a watcher sees that stops at another client's establish/count/retire
            at = text.index('HV:WIRE:RCX=3000000000000001')
            return text[:text.index('\n', at) + 1]
        with self.assertRaisesRegex(ValueError, 'no receipt of the hv log\'s first exit count'):
            results.load(*self.edited(TIMING_HV, NOHV, TIMING_SERIAL, serial=logon_only), 'synthetic')
        self.refused('no receipt of the hv log\'s first exit count', serial=logon_only)

        def cut_after_first_count(text):  # the benchmark started and the capture stopped
            at = text.rindex('HV:WIRE:RCX=8000001000000000')
            return text[:text.index('\n', at) + 1]
        with self.assertRaisesRegex(ValueError, 'benchmark not complete on serial'):
            results.load(*self.edited(TIMING_HV, NOHV, TIMING_SERIAL, serial=cut_after_first_count), 'synthetic')
        self.refused('benchmark not complete on serial', serial=cut_after_first_count)
        self.refused('benchmark not complete on serial',     # the dump is out, the final count is not
                     serial=lambda t: t[:t.index('\n', t.index('HV:XPROF:END')) + 1])

        def no_retire(text):
            return text.replace('HV:WIRE:RCX=3000000000000001', 'HV:WIRE:RCX=3000000000000000')
        with self.assertRaisesRegex(ValueError, 'timing pass: no end receipt'):
            results.load(*self.edited(TIMING_HV, NOHV, TIMING_SERIAL, serial=no_retire), 'synthetic')
        self.refused('profile pass: no end receipt', serial=no_retire)

    def test_profile_completion_requires_dump_then_count_then_own_retire(self):
        def move_dump_after_retire(text):
            start = text.index('HV:XPROF:BEGIN')
            after = text.index('HV:WIRE:', start)
            return text[:start] + text[after:] + text[start:after]

        truncated = lambda text: text[:text.rindex('HV:WIRE:')]
        self.refused('not between the benchmark exit counts', serial=move_dump_after_retire)
        self.refused('profile pass: no end receipt', serial=truncated)
        self.refused('profile pass: no end receipt',
                     serial=lambda t: truncated(t) + synthetic_hvbench.logon_receipts(9_000_000))

    def edited(self, hv, nohv, serial_path, serial):
        path = Path(self.tmp.name) / 'edited-serial.txt'
        path.write_text(serial(serial_path.read_text(encoding='utf-8')), encoding='utf-8', newline='')
        return hv, nohv, path

    def test_wrapper_lines_are_ignored_but_unknown_records_are_not(self):
        noise = lambda text: 'hvwire-v5 result=PASS\r\n==== logon\r\n' + text
        self.assertEqual(load_edited(self.tmp.name, hv=noise)['origin'], 'synthetic')
        self.refused('unknown record HVBENCH_FOO', hv=lambda t: t.replace('HVBENCH_END', 'HVBENCH_FOO v=1 a=1\nHVBENCH_END'))
        self.refused('HVBENCH_XEXIT outside a run', hv=lambda t: t + 'HVBENCH_XEXIT v=1 workload=x\n')
        self.refused('unsupported record version', hv=lambda t: t.replace('HVBENCH_END v=1', 'HVBENCH_END v=2'))

    def test_truncated_or_inconsistent_guest_log_is_refused(self):
        self.refused('no HVBENCH_END', hv=lambda t: t[:t.index('HVBENCH_END')])
        self.refused('announces 1 rows, has 0', hv=lambda t: '\n'.join(
            line for line in t.splitlines() if not line.startswith('HVBENCH_XEXIT v=1 workload=cpuid_leaf0 ')))

        def one_more_exit(text):
            head, sep, tail = text.partition('HVBENCH_XEXIT v=1 workload=cpuid_leaf0 window=delta exitcode=0x72 count=')
            count, space, rest = tail.partition(' ')
            return head + sep + str(int(count) + 1) + space + rest
        self.refused('window cpuid_leaf0: rows .* differ', hv=one_more_exit)
        self.refused('units != batches', hv=lambda t: t.replace(' batches=3 batch_units=', ' batches=4 batch_units=', 1))
        self.refused('did not PASS', hv=lambda t: t.replace('HVBENCH_END v=1 result=PASS', 'HVBENCH_END v=1 result=FAIL'))
        self.refused('status mark_failed', hv=lambda t: t.replace(
            'workload=qpc_read window=delta status=ok', 'workload=qpc_read window=delta status=mark_failed'))

    def test_arms_must_be_what_they_claim(self):
        with self.assertRaisesRegex(ValueError, 'no arm=hv run'):
            results.load(NOHV, NOHV, SERIAL, 'synthetic')
        with self.assertRaisesRegex(ValueError, 'no arm=nohv run'):
            results.load(HV, HV, SERIAL, 'synthetic')
        self.refused('same ratio workloads', nohv=lambda t: '\n'.join(
            line for line in t.splitlines() if ' workload=qpc_read ' not in line))
        with self.assertRaisesRegex(ValueError, 'unknown data origin'):
            results.load(HV, NOHV, SERIAL, 'measured')

    def test_any_simulator_banner_vetoes_observed_origin(self):
        # Earlier inputs have no banner; a later marked input must still stop the export.
        paths = [HV, NOHV, SERIAL]
        for index, role in enumerate(('hv', 'nohv', 'serial')):
            with self.subTest(role=role), self.assertRaisesRegex(ValueError, f'{role} log marked synthetic'):
                results.load(*paths, 'observed')
            if index < 2:
                unmarked = Path(self.tmp.name) / f'{role}.txt'
                unmarked.write_text(paths[index].read_text(encoding='utf-8').split('\n', 1)[1], encoding='utf-8')
                paths[index] = unmarked

    def test_several_runs_in_one_log_need_an_explicit_choice(self):
        twice = lambda text: text + text
        self.refused('2 runs of arm=nohv: choose one', nohv=twice)
        self.assertEqual(load_edited(self.tmp.name, nohv=twice, nohv_index=1)['nohv']['end']['result'], 'PASS')
        self.refused('index 2 out of range', nohv=twice, nohv_index=2)

    def test_serial_log_must_be_complete_consistent_and_from_this_run(self):
        self.refused('truncated dump', serial=lambda t: t[:t.index('HV:XPROF:END')])
        self.refused('ROWS differs', serial=lambda t: t.replace('END:ROWS=0000000000000008', 'END:ROWS=0000000000000009'))

        def lost_exit(text):  # TOTAL one higher than the table: an exit without a kind
            at = text.index(':TOTAL=') + 7
            return text[:at] + f'{int(text[at:at + 16], 16) + 1:016X}' + text[at + 16:]
        self.refused('SUM .* TOTAL .* differ', serial=lost_exit)
        self.refused('malformed HV:XPROF', serial=lambda t: t.replace('HV:XPROF:OVF:N=', 'HV:XPROF:OVF:X='))
        self.refused('no NOTE receipt for hv workload compute_splitmix',
                     serial=lambda t: t.replace('HV:XPROF:NOTE:M=00', 'HV:XPROF:NOTE:M=7F', 1))
        self.refused('0 end-of-benchmark dumps', serial=lambda t: t.replace(':MARK=0048564245454E44:', ':MARK=0000000053544F50:'))
        self.refused('stop markers', serial=lambda t: t + 'HV:UNH:EX=000000000000007F\r\n')

        def older_dump(text):  # a self-consistent dump with fewer CPUID exits than the guest's end window saw
            m = re.search('HV:XPROF:K=0000000000000072:N=([0-9A-F]{16})', text)
            text = text.replace(m[0], f'HV:XPROF:K=0000000000000072:N={int(m[1], 16) - 1000:016X}')
            for key in (':TOTAL=', ':SUM='):
                at = text.index(key) + len(key)
                text = text[:at] + f'{int(text[at:at + 16], 16) - 1000:016X}' + text[at + 16:]
            return text
        self.refused('different runs', serial=older_dump)

    def test_one_hv_log_is_validated_with_its_serial_log_alone(self):
        profile = results.validate(HV, SERIAL, 'synthetic')['summary']
        self.assertEqual((profile['result'], profile['pass_kind'], profile['windows'], profile['workloads']),
                         ('VALID', 'profile-pass', 10, 9))
        self.assertEqual(profile['end_dump']['fast_count'], 2_400_000 + 3 * 4_096 * 6 + 3 * 50_000 // 2)
        timing = results.validate(TIMING_HV, TIMING_SERIAL, 'synthetic')['summary']
        self.assertEqual((timing['result'], timing['pass_kind'], timing['windows'], timing['end_dump']),
                         ('VALID', 'timing-pass', 0, None))
        # the other boot's serial log, a nohv log, an unfinished serial log and a marked fixture are refused
        with self.assertRaisesRegex(ValueError, 'no receipt of the hv log\'s first exit count'):
            results.validate(HV, TIMING_SERIAL, 'synthetic')
        with self.assertRaisesRegex(ValueError, 'no arm=hv run'):
            results.validate(NOHV, SERIAL, 'synthetic')
        with self.assertRaisesRegex(ValueError, 'hv log marked synthetic'):
            results.validate(HV, SERIAL, 'observed')
        cut = Path(self.tmp.name) / 'cut-serial.txt'
        text = SERIAL.read_text(encoding='utf-8')
        cut.write_text(text[:text.rindex('HV:WIRE:')], encoding='utf-8', newline='')
        with self.assertRaisesRegex(ValueError, 'profile pass: no end receipt'):
            results.validate(HV, cut, 'synthetic')

    def command(self, *arguments):
        out, err = io.StringIO(), io.StringIO()
        with mock.patch.object(sys, 'argv', ['hvbench_results.py', *map(str, arguments)]), \
                contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            try:
                results.main()
                code = 0
            except SystemExit as stop:
                code = stop.code
        return code, out.getvalue(), err.getvalue()

    def test_command_line_validates_or_names_the_refusal(self):
        code, out, _ = self.command('--hv-log', HV, '--serial', SERIAL, '--origin', 'synthetic')
        self.assertEqual((code, json.loads(out)['result'], json.loads(out)['pass_kind']), (0, 'VALID', 'profile-pass'))
        self.assertEqual(list(Path(self.tmp.name).iterdir()), [])  # validation writes nothing
        code, out, err = self.command('--hv-log', HV, '--serial', TIMING_SERIAL, '--origin', 'synthetic')
        self.assertEqual((code, out), (3, ''))
        self.assertRegex(err, 'REFUSED: serial log has no receipt of the hv log\'s first exit count')
        code, _, err = self.command('--hv-log', HV, '--nohv-log', NOHV, '--serial', SERIAL, '--origin', 'observed',
                                    '--out-dir', self.tmp.name)
        self.assertEqual(code, 3)
        self.assertRegex(err, 'REFUSED: hv log marked synthetic cannot be reported as observed')
        self.assertEqual(list(Path(self.tmp.name).iterdir()), [])
        code, out, err = self.command('--hv-log', Path(self.tmp.name) / 'absent.log', '--serial', SERIAL,
                                      '--origin', 'synthetic')
        self.assertEqual((code, out), (3, ''))
        self.assertRegex(err, 'REFUSED: cannot read an input: .*absent.log')
        code, _, err = self.command('--hv-log', HV, '--nohv-log', NOHV, '--serial', SERIAL, '--origin', 'synthetic')
        self.assertEqual(code, 2)  # argparse usage error: a pair needs an output directory
        self.assertIn('--nohv-log and --out-dir go together', err)
        code, _, err = self.command('--hv-log', HV, '--serial', SERIAL, '--origin', 'synthetic', '--nohv-index', '0')
        self.assertEqual(code, 2)
        self.assertIn('--nohv-index needs --nohv-log', err)
        code, out, _ = self.command('--hv-log', HV, '--nohv-log', NOHV, '--serial', SERIAL, '--origin', 'synthetic',
                                    '--out-dir', self.tmp.name)
        self.assertEqual((code, json.loads(out)['pass_kind']), (0, 'profile-pass'))

    def test_exit_names_follow_table_c1(self):
        self.assertEqual([results.exit_name(c) for c in (0x72, 0x18, 0x08, 0x4e, 0x400, 0x7b, 2**64 - 1, 0xa7, 0x408)],
                         ['CPUID', 'CR8_WRITE', 'CR8_READ', 'EXCP14', 'NPF', 'IOIO', 'INVALID', 'EXITCODE_A7',
                          'EXITCODE_408'])

    def test_csv_rows_carry_origin_and_source_hash(self):
        data = results.load(HV, NOHV, SERIAL, 'synthetic')
        manifest = results.write_outputs(data, self.tmp.name)
        self.assertIn('not bare metal', manifest['bench'])
        self.assertEqual(manifest['pass_kind'], 'profile-pass')
        self.assertEqual(json.loads((Path(self.tmp.name) / 'manifest.profile-pass.json').read_text())['origin'], 'synthetic')
        with open(Path(self.tmp.name) / 'hvbench-exit-profile.csv', newline='', encoding='utf-8') as f:
            profile = list(csv.DictReader(f))
        self.assertTrue(all(r['origin'] == 'synthetic' for r in profile))
        cpuid = [r for r in profile if r['workload'] == 'cpuid_leaf0' and r['window'] == 'delta']
        self.assertEqual([(r['exitcode'], r['exit_name'], r['exits_per_unit']) for r in cpuid], [('0x72', 'CPUID', '1.0')])
        self.assertEqual(cpuid[0]['source_sha256'], results.sha256(HV))
        self.assertTrue(any(r['window'] == 'serial-dump' and r['source_sha256'] == results.sha256(SERIAL) for r in profile))
        with open(Path(self.tmp.name) / 'hvbench-workloads.profile-pass.csv', newline='', encoding='utf-8') as f:
            arms = [r['arm'] for r in csv.DictReader(f)]
        self.assertEqual((arms.count('hv'), arms.count('nohv')), (9, 8))
        with open(Path(self.tmp.name) / 'hvbench-ratios.profile-pass.csv', newline='', encoding='utf-8') as f:
            ratios = list(csv.DictReader(f))
        self.assertEqual((len(ratios), {r['hv_profile'] for r in ratios}), (7, {'on'}))

    @unittest.skipUnless(SIM_DIR, 'HVBENCH_SIM_DIR not set')
    def test_output_of_the_real_program_parses(self):
        sim = Path(SIM_DIR)
        data = results.load(sim / 'hvbench-sim-hv.txt', sim / 'hvbench-sim-nohv.txt', sim / 'hvbench-sim-serial.txt',
                            'synthetic')
        self.assertEqual(data['profile'], 'on')
        timing = results.load(sim / 'hvbench-sim-hv-timing.txt', sim / 'hvbench-sim-nohv.txt',
                              sim / 'hvbench-sim-serial-timing.txt', 'synthetic')
        self.assertEqual(timing['profile'], 'off')


if __name__ == '__main__':
    unittest.main()
