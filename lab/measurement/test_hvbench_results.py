"""Invented records only (synthetic_hvbench.py): they test parsing, cross-checks and refusals,
not any machine. Set HVBENCH_SIM_DIR to a directory written by
`build\\hvbench_wire_test.exe <dir>` to also parse the real program's (simulated-exit) output."""
import atexit
import contextlib
import csv
from fractions import Fraction
import hashlib
import io
import itertools
import json
import math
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
# a cohort in today's record format: 3 hv boots (profile and timing pass each) and 2 no-hv boots
for _name, _text in synthetic_hvbench.cohort_texts().items():
    (FIXTURES / f'cohort_{_name}.txt').write_text(_text, encoding='utf-8', newline='')
COHORT_HV = [(FIXTURES / f'cohort_hv_{i}.txt', FIXTURES / f'cohort_serial_{i}.txt') for i in range(3)]
COHORT_TIMING = [(FIXTURES / f'cohort_timing_hv_{i}.txt', FIXTURES / f'cohort_timing_serial_{i}.txt') for i in range(3)]
COHORT_NOHV = [FIXTURES / f'cohort_nohv_{i}.txt' for i in range(2)]


def clock_fault(name, count, kind='backward'):
    """An edit that gives row @name @count clock faults of @kind: its check and, in a log with the
    clock proof, the matching clock_<kind> count."""
    def line(match):
        text = match[0].replace(' check=0x0', f' check=0x{count:x}', 1)
        return text.replace(f' clock_{kind}=0', f' clock_{kind}={count}', 1)
    return lambda text: re.sub(rf'HVBENCH v=1 workload={name} .*', line, text)


def unmarked(text, check_kind=False):
    """A log with the clock proof as an earlier hvbench printed it: no clock_proof marker and none of
    the fields that came with it; with @check_kind the field check_kind stays (the revision between)."""
    text = re.sub(r' (clock_proof|clock_backward|clock_early|clock_late|clock_stalled|clock_reads|qpc_backward|'
                  r'guest_qpc_span|guest_qpc_mark|guest_qpc_latch|guest_tsc_span|guest_tsc_inner|tsc_per_ref|'
                  r'ref_check|ref_slack_ns|ref_slack_frac|run_guest_qpc_span|run_guest_qpc_start|run_guest_qpc_end|'
                  r'run_ref_100ns|run_ref_check|run_ref_slack_ns|run_ref_slack_frac|lfence_serializing|'
                  r'tsc_invariant|run_tsc_outer)=\S+', '', text)
    if not check_kind:
        text = re.sub(r' check_kind=\S+', '', text)
    return re.sub(r'(HVBENCH_END .*) tsc_backward=\S+', r'\1', text)


def window_edit(name, change):
    """An edit of the fields of @name's delta window: change(fields as strings) returns the new values."""
    def line(match):
        fields = dict(part.split('=', 1) for part in match[0].split()[1:])
        out = match[0]
        for key, value in change(fields).items():
            out = re.sub(rf' {key}=\S+', f' {key}={value}', out)
        return out
    return lambda text: re.sub(rf'HVBENCH_XPROF v=1 workload={name} window=delta .*', line, text)


def load_edited(directory, hv=None, nohv=None, serial=None, **kwargs):
    """load() with one fixture's text replaced by edit(text)."""
    paths = []
    for name, source, edit in (('hv.log', HV, hv), ('nohv.log', NOHV, nohv), ('serial.log', SERIAL, serial)):
        text = source.read_text(encoding='utf-8')
        path = Path(directory) / name
        path.write_text(edit(text) if edit else text, encoding='utf-8', newline='')
        paths.append(path)
    return results.load(*paths, 'synthetic', **kwargs)


def invented(label):
    """A SHA-256 that stands for something the tools never see (an image, a runner's receipt)."""
    return hashlib.sha256(label.encode('utf-8')).hexdigest()


def provenance_file(path, timing=None, profile=None, control=None, edit=None):
    """Write the provenance file of one pair (README, "Provenance file") the way the bench
    driver is meant to: a run given as (guest log, serial log[, index]) for @timing and
    @profile or as (guest log[, index]) for @control is stated through results.run_identity()
    and results.serial_identity(); a role that is not given was not run and is null. What the
    tools cannot see (image, receipts) is invented. @edit(record) changes the object before it
    is written. Returns @path."""
    def stated(role, given):
        if given is None:
            return None
        hv = role != 'control'
        log, *rest = given
        serial = results.serial_identity(rest.pop(0)) if hv else None
        identity = results.run_identity(log, 'hv' if hv else 'nohv', rest[0] if rest else None)
        return dict(arm='hv' if hv else 'nohv', guest_log_sha256=identity['guest_log_sha256'],
                    run_index=identity['run_index'], first_line=identity['first_line'],
                    run_sha256=identity['run_sha256'], serial_sha256=serial['serial_sha256'] if hv else None,
                    image_sha256=invented(role + ' image') if hv else None,
                    config=(serial['config_lines'] or [None])[0] if hv else None,
                    boot_receipt_sha256=invented(role + ' boot receipt'), outcome='invented: complete')

    record = dict(v=1, record='synthetic fixture 000',
                  runs={role: stated(role, given)
                        for role, given in (('timing', timing), ('profile', profile), ('control', control))},
                  restore=dict(acknowledged='ARMED receipt-original.cmd', command_exit=0, shutdown_confirmed=True,
                               receipt_sha256=invented('restore receipt')))
    if edit:
        edit(record)
    path = Path(path)
    path.write_text(json.dumps(record, indent=1), encoding='utf-8')
    return path


def cohort_with_provenance(directory):
    """The cohort fixture as three whole pairs: its two control logs and a third one written
    into @directory, and one provenance file per pair. Returns (control logs, files)."""
    third = Path(directory) / 'cohort_nohv_2.txt'
    third.write_text(synthetic_hvbench.cohort_texts(nohv_scales=(1.0, 1.02, 0.99))['nohv_2'], encoding='utf-8',
                     newline='')
    controls = COHORT_NOHV + [third]
    files = [provenance_file(Path(directory) / f'pair-{n}.json', timing=COHORT_TIMING[n], profile=COHORT_HV[n],
                             control=(controls[n],)) for n in range(3)]
    return controls, files


class TestStatistics(unittest.TestCase):
    """The cohort rules on plain numbers, each against a case worked by hand."""

    def test_median_of_odd_and_even_counts(self):
        self.assertEqual(results.median([20, 10, 12]), 12)
        self.assertEqual(results.median([10, 1, 3, 2]), 2.5)  # mean of the two middle values
        self.assertEqual(results.median([7]), 7)

    def test_bootstrap_interval_of_a_three_against_three_case(self):
        # Resampling 3 of 3 with replacement gives the smallest value as median with probability
        # 7/27, likewise the largest. The smallest difference, 100 - 12 = 88, therefore has
        # probability 49/729 = 6.7 %, more than 2.5 %, and so has the largest, 103 - 10 = 93:
        # the 95 % percentile interval is [88, 93] for any reasonable random stream.
        hv, nohv = [100, 101, 103], [10, 11, 12]
        differences = results.bootstrap_differences(hv, nohv, 'row')
        self.assertEqual((len(differences), min(differences), max(differences)), (10_000, 88, 93))
        self.assertTrue(differences == sorted(differences))
        share = differences.count(88) / len(differences)
        self.assertAlmostEqual(share, 49 / 729, delta=0.01)  # the resampling is uniform over the runs
        self.assertEqual(results.classify(hv, nohv, 'row'),
                         dict(classification='slower', delta_ci_low_ns=88, delta_ci_high_ns=93, run_spread_ns=3,
                              excess_ns=90))
        self.assertEqual(results.classify(nohv, hv, 'row')['classification'], 'faster')

    def test_interval_ends_are_the_two_and_a_half_percent_points_not_the_extremes(self):
        # hv = 1..7 against a constant arm: a difference is the median of 7 draws from 1..7. That median is 1 only
        # when at least 4 of the 7 draws are the 1: probability 1.0 %, less than 2.5 %. It is at most 2 with
        # probability 12 %. So the 2.5 % point is 2, and by symmetry the 97.5 % point is 6, though 1 and 7 occur.
        hv, nohv = [1, 2, 3, 4, 5, 6, 7], [0, 0]
        differences = results.bootstrap_differences(hv, nohv, 'row')
        self.assertEqual((differences[0], differences[-1]), (1, 7))
        result = results.classify(hv, nohv, 'row')
        self.assertEqual((result['delta_ci_low_ns'], result['delta_ci_high_ns']), (2, 6))

    def test_both_conditions_are_needed_to_resolve_a_row(self):
        # interval excludes 0 (every difference is at least 10 - 9 = 1) but |12 - 5| = 7 is within the run spread 10
        inside = results.classify([10, 12, 20], [4, 5, 9], 'row')
        self.assertEqual((inside['classification'], inside['run_spread_ns']), ('unresolved', 10))
        self.assertGreater(inside['delta_ci_low_ns'], 0)
        # |20 - 8.5| = 11.5 exceeds the run spread 11, but 10 - 10.5 < 0 has probability 49/729: the interval holds 0
        straddling = results.classify([10, 20, 21], [8, 8.5, 10.5], 'row')
        self.assertEqual((straddling['classification'], straddling['run_spread_ns'], straddling['delta_ci_low_ns']),
                         ('unresolved', 11, -0.5))
        self.assertEqual(results.classify([10, 11, 12], [10, 11, 12], 'row')['classification'], 'unresolved')
        # Delta equals spread; separately, the CI just touches zero even though delta > spread.
        self.assertEqual(results.classify([10, 12, 15], [7, 7, 7], 'row')['classification'], 'unresolved')
        self.assertEqual(results.classify([10, 20, 21], [8, 8.5, 10], 'row')['classification'], 'unresolved')

    def test_decimal_tie_is_not_resolved_in_either_direction(self):
        higher, lower = [1.000, 1.100, 1.200], [0.900, 0.900]
        for hv, nohv in ((higher, lower), (lower, higher)):
            row = results.classify(hv, nohv, 'compute_splitmix')
            self.assertGreater(row['delta_ci_low_ns'] * row['delta_ci_high_ns'], 0)
            self.assertEqual(abs(row['excess_ns']), row['run_spread_ns'])
            self.assertEqual(row['classification'], 'unresolved')
        # Half a thousandth more than the spread must still resolve.
        self.assertEqual(results.classify(higher, [0.899, 0.900], 'compute_splitmix')['classification'], 'slower')

    def test_bootstrap_depends_on_the_inputs_only(self):
        hv, nohv = [31.0, 32.5, 30.25, 33.75, 29.5], [1.5, 2.25, 1.75, 2.0]
        first = results.bootstrap_differences(hv, nohv, 'cpuid_leaf0')
        # (assertTrue, not assertEqual: a failure must not try to print the difference of two 10000-item lists)
        self.assertTrue(first == results.bootstrap_differences(hv, nohv, 'cpuid_leaf0'))  # no clock, no global state
        self.assertTrue(first != results.bootstrap_differences(hv, nohv, 'cpuid_leaf1'))  # each row its own stream
        # Independently generate the whole seeded stream, including the percentile ranks.
        from statistics import median
        state = results.BOOTSTRAP_SEED ^ int.from_bytes(hashlib.sha256(b'cpuid_leaf0').digest()[:8], 'big')
        def draw(arm):
            nonlocal state
            for _ in arm:
                state = (state + 0x9E3779B97F4A7C15) % 2**64
                z = state
                z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) % 2**64
                z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) % 2**64
                yield arm[((z ^ (z >> 31)) * len(arm)) // 2**64]
        expected = sorted(median(draw(hv)) - median(draw(nohv)) for _ in range(10_000))
        self.assertTrue(expected == first)
        self.assertEqual((results.BOOTSTRAP_LOW, results.BOOTSTRAP_HIGH), (250, 9749))


class TestCohort(unittest.TestCase):
    def setUp(self):
        self.tmp = TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)

    def edited(self, path, edit):
        out = Path(self.tmp.name) / ('edited-' + Path(path).name)
        out.write_text(edit(Path(path).read_text(encoding='utf-8')), encoding='utf-8', newline='')
        return out

    def refused(self, message, hv=COHORT_HV, nohv=COHORT_NOHV):
        with self.assertRaisesRegex(ValueError, message):
            results.load_cohort(hv, nohv, 'synthetic')

    def test_row_value_is_the_median_of_the_per_run_p50s_and_its_range_their_extremes(self):
        data = results.load_cohort(COHORT_HV, COHORT_NOHV, 'synthetic')
        self.assertTrue(data['cohort'])
        row = {r['workload']: r for r in results.ratio_rows(data)}['cpuid_leaf0']
        # by hand: the fixture's batch p50 is 31000 ns in the hv arm and 1900 ns in the no-hv arm; its three hv runs
        # are scaled by 1, 1.04 and 0.97 and its two no-hv runs by 1 and 1.02
        self.assertEqual(row['hv_run_p50s'], [31000.0, 32240.0, 30070.0])
        self.assertEqual(row['nohv_run_p50s'], [1900.0, 1938.0])
        self.assertEqual((row['hv_ns_p50'], row['hv_ns_min'], row['hv_ns_max']), (31000.0, 30070.0, 32240.0))
        self.assertEqual((row['nohv_ns_p50'], row['nohv_ns_min'], row['nohv_ns_max']), (1919.0, 1900.0, 1938.0))
        self.assertEqual((row['ratio'], row['excess_ns']), (31000.0 / 1919.0, 29081.0))
        self.assertEqual((row['hv_runs'], row['nohv_runs'], row['range_of']), (3, 2, 'per-run p50s'))
        # run spread: the larger of 32240 - 30070 and 1938 - 1900. Interval: the extreme differences 30070 - 1938 and
        # 32240 - 1900 each have probability 7/27 * 1/4 = 6.5 % > 2.5 %
        self.assertEqual((row['run_spread_ns'], row['delta_ci_low_ns'], row['delta_ci_high_ns'], row['classification']),
                         (2170.0, 28132.0, 30340.0, 'slower'))
        classes = {r['workload']: r['classification'] for r in results.ratio_rows(data)}
        self.assertEqual((classes['yield_sleep0'], classes['compute_splitmix']), ('faster', 'unresolved'))
        # exits per unit do not vary between the invented runs: the median is each run's value
        self.assertEqual(row['exits_per_unit'], 1.0)
        self.assertAlmostEqual(row['host_ns_per_unit'], 9_000 / 3.0, delta=0.01)  # 9000 cycles at the invented 3 GHz

    def test_every_row_is_accounted_for_measured_or_unsupported(self):
        data = results.load_cohort(COHORT_TIMING, COHORT_NOHV, 'synthetic')
        ratio = [r['workload'] for r in results.ratio_rows(data)]
        self.assertEqual(len(ratio), 9)
        self.assertNotIn('rdtscp', ratio)  # the virtual CPU has no RDTSCP: one arm alone is not a ratio
        other = {(o['workload'], o['arm']): (o['state'], o['reason']) for o in results.other_rows(data)}
        self.assertEqual(other[('rdtscp', 'hv')], ('unsupported', 'cpuid_80000001_edx27_clear'))
        self.assertEqual(other[('rdtscp', 'nohv')], ('measured', ''))
        self.assertEqual(other[('hypercall_ping', 'hv')], ('measured', ''))
        self.assertEqual(other[('hypercall_ping', 'nohv')], ('unsupported', 'no_hypervisor'))
        self.assertEqual({other[('mem_first_touch_large_page', arm)] for arm in ('hv', 'nohv')},
                         {('unsupported', 'large_pages_error_1300')})
        table = len(synthetic_hvbench.COHORT_WORKLOADS)
        for arm, runs in (('hv', data['hv_runs']), ('nohv', data['nohv_runs'])):
            for run in runs:  # every line of the table is one or the other
                self.assertEqual(len(run[arm]['workloads']) + len(run[arm]['unsupported']), table)
        # an unsupported row has no numbers to carry, and a row that failed units is not a result
        hv, serial = COHORT_TIMING[0]
        with self.assertRaisesRegex(ValueError, 'unsupported workload carries measurements'):
            results.validate(self.edited(hv, lambda t: t.replace(
                'status=unsupported reason=cpuid_80000001_edx27_clear', 'status=unsupported reason=x units=3')),
                serial, 'synthetic')
        with self.assertRaisesRegex(ValueError, r'hv run: row compute_splitmix \(index 0\) failed: errors=2$'):
            results.validate(self.edited(hv, lambda t: t.replace(' errors=0 ', ' errors=2 ', 1)), serial, 'synthetic')
        with self.assertRaisesRegex(ValueError, 'unknown workload status'):
            results.validate(self.edited(hv, lambda t: t.replace('status=unsupported', 'status=later', 1)), serial,
                             'synthetic')

    def test_ping_requests_are_tied_to_the_serial_receipts(self):
        hv, serial = COHORT_TIMING[0]
        pings = 2 * 8 - 1 + 3 * 8  # the fixture's calibration and its three batches of eight
        valid = results.validate(hv, serial, 'synthetic')
        self.assertEqual(results.ping_requests(valid['hv']), pings)
        self.assertEqual(valid['hv']['end']['wire_requests'], pings + 4)

        def drop_one_receipt(text):  # the 10th ping's receipt is missing
            lines = text.splitlines(keepends=True)
            del lines[next(i for i, line in enumerate(lines) if 'HV:WIRE:RCX=800000B000000000' in line)]
            return ''.join(lines)
        with self.assertRaisesRegex(ValueError, f'has {pings - 1} exit-count receipts .* accounts for {pings}'):
            results.validate(hv, self.edited(serial, drop_one_receipt), 'synthetic')
        # the same number of receipts, but one sequence number twice: not one uninterrupted session
        with self.assertRaisesRegex(ValueError, 'timing pass: no end receipt'):
            results.validate(hv, self.edited(serial, lambda t: t.replace(
                'HV:WIRE:RCX=800000B000000000', 'HV:WIRE:RCX=800000A000000000')), 'synthetic')
        with self.assertRaisesRegex(ValueError, 'exit-count receipts do not increase'):
            results.validate(hv, self.edited(serial, lambda t: re.sub(
                r'(HV:WIRE:RCX=800000B000000000:R10=[0-9A-F]{16}:RAX=)[0-9A-F]{16}', r'\g<1>' + '0' * 16, t)), 'synthetic')
        with self.assertRaisesRegex(ValueError, 'missing calib_units'):
            results.validate(self.edited(hv, lambda t: re.sub(
                r'(workload=hypercall_ping .*) calib_units=\d+', r'\1', t)), serial, 'synthetic')
        # a profile pass counts them too, among its slot-33 requests
        hv, serial = COHORT_HV[0]
        self.assertEqual(results.validate(hv, serial, 'synthetic')['summary']['result'], 'VALID')

        def drop_first_ping(text):
            lines = text.splitlines(keepends=True)
            counts = [i for i, line in enumerate(lines) if 'HV:WIRE:RCX=8' in line]
            del lines[counts[3]]  # logon count, first count, then the pings
            return ''.join(lines)
        with self.assertRaisesRegex(ValueError, f'has {pings - 1} exit-count receipts'):
            results.validate(hv, self.edited(serial, drop_first_ping), 'synthetic')

    def test_profile_ping_exits_are_counted_once_including_calibration(self):
        with_ping = synthetic_hvbench.COHORT_WORKLOADS
        without_ping = tuple(w for w in with_ping if w[0] != 'hypercall_ping')
        def cpuid_count(table):
            serial = results.parse_serial(synthetic_hvbench.records(table, boot=0)['serial'])
            return next(k['count'] for k in serial['dumps'][0]['kinds'] if k['exitcode'] == 0x72)
        # 15 calibration, 24 timed, MARK, LATCH, 14 meta + 3 field reads, NOTE.
        self.assertEqual(cpuid_count(with_ping) - cpuid_count(without_ping), 15 + 24 + 1 + 1 + 14 + 3 + 1)

    def test_profile_count_never_has_sequence_zero_even_after_reestablish(self):
        hv, serial = COHORT_HV[0]
        for index in (-2, -1):  # last ping, final count
            def clear_sequence(text):
                counts = re.findall(r'HV:WIRE:RCX=80[0-9A-F]{14}', text)
                return text.replace(counts[index], 'HV:WIRE:RCX=8000000000000000')
            with self.assertRaisesRegex(ValueError, 'sequence zero'):
                results.validate(hv, self.edited(serial, clear_sequence), 'synthetic')

    def test_profile_ping_belongs_inside_its_window_of_receipts(self):
        hv, serial = COHORT_HV[0]
        def move_ping(text):
            lines = text.splitlines(keepends=True)
            ping = lines.pop([i for i, line in enumerate(lines) if 'HV:WIRE:RCX=80' in line][-2])
            lines.insert(-2, ping)  # count still rises; same number of receipts, but after END
            return ''.join(lines)
        with self.assertRaisesRegex(ValueError, 'receipt outside its workload'):
            results.validate(hv, self.edited(serial, move_ping), 'synthetic')
        with self.assertRaisesRegex(ValueError, 'fewer CPUID exits'):
            results.validate(self.edited(hv, lambda t: t.replace('workload=hypercall_ping window=delta exitcode=0x72',
                                                                  'workload=hypercall_ping window=delta exitcode=0x7b')),
                             serial, 'synthetic')

    def test_timing_count_requires_exact_payload_and_rejected_probe_only_on_fallback(self):
        with self.assertRaisesRegex(ValueError, 'nonzero data'):
            results.validate(TIMING_HV, self.edited(TIMING_SERIAL, lambda t: t.replace('8000002000000000',
                                                                                      '8000002000000001')), 'synthetic')
        probe = synthetic_hvbench.receipt(synthetic_hvbench.wire_pack(33, 2), 0xfffffffffffffe00, 0x4856523352454a54)
        serial = self.edited(TIMING_SERIAL, lambda t: t.replace('HV:WIRE:RCX=8000002000000000',
                                                                 probe + 'HV:WIRE:RCX=8000002000000000'))
        fallback = self.edited(TIMING_HV, lambda t: t.replace('profile=off', 'profile=unavailable')
                                                     .replace('wire_requests=4', 'wire_requests=5'))
        self.assertEqual(results.validate(fallback, serial, 'synthetic')['summary']['hv_profile'], 'unavailable')
        with self.assertRaisesRegex(ValueError, 'unexpected request'):
            results.validate(TIMING_HV, serial, 'synthetic')
        with self.assertRaisesRegex(ValueError, 'no rejected profile probe'):
            results.validate(fallback, TIMING_SERIAL, 'synthetic')

    def test_incomplete_run_facts_or_partial_measured_rows_stop_before_export(self):
        for field in ('uptime_ms', 'windows', 'mem_mb', 'timer', 'cpuid1_eax', 'rev', 'rows'):
            with self.subTest(field=field):
                self.refused('missing ' + field, nohv=[self.edited(
                    p, lambda t: re.sub(rf' {field}=\S+', '', t, count=1)) for p in COHORT_NOHV])
        for field in ('ns_per_unit_p50', 'ns_per_unit_min', 'ns_per_unit_max', 'errors', 'calib_units'):
            with self.subTest(field=field):
                self.refused('missing ' + field, nohv=[self.edited(
                    COHORT_NOHV[0], lambda t: re.sub(rf'(workload=rdtscp .*) {field}=\S+', r'\1', t)), COHORT_NOHV[1]])
        for name in ('compute_splitmix', 'yield_sleep0'):
            for value in ('0.000', 'nan', 'inf', '-1'):
                def invalid(t):
                    return re.sub(rf'(workload={name} .*?ns_per_unit_p50=)\S+', rf'\g<1>{value}', t)
                with self.subTest(name=name, value=value):
                    self.refused('positive ordered|invalid ns_per_unit', nohv=[self.edited(COHORT_NOHV[0], invalid),
                                                                               COHORT_NOHV[1]])
                    hv, serial = COHORT_TIMING[0]
                    self.refused('positive ordered|invalid ns_per_unit', hv=[(self.edited(hv, invalid), serial),
                                                                              *COHORT_TIMING[1:]])

    def test_arm_options_fixed_sleep_and_unsupported_reasons_are_not_interchangeable(self):
        def control(change):
            return [self.edited(COHORT_NOHV[0], change), COHORT_NOHV[1]]
        self.refused('unsupported workload carries measurements', nohv=control(
            lambda t: t.replace('reason=no_hypervisor', 'reason=no_hypervisor errors=1 calib_units=1')))
        self.refused('missing reason', nohv=control(lambda t: t.replace(' reason=no_hypervisor', '')))
        self.refused('same unsupported rows', nohv=control(lambda t: t.replace('large_pages_error_1300', 'large_pages_error_8')))
        self.refused('wrong unit/ratio', nohv=control(lambda t: t.replace('unit=op ratio=1', 'unit=op ratio=0', 1)))
        self.refused('wrong unit/ratio', nohv=control(lambda t: t.replace('unit=op ratio=1', 'unit=wait ratio=1', 1)))
        self.refused('nohv runs differ in mem_mb', nohv=control(lambda t: t.replace('mem_mb=4095', 'mem_mb=2047')))
        self.refused('nohv run carries hypervisor evidence', nohv=control(
            lambda t: t.replace('HVBENCH_END', synthetic_hvbench.window_lines('idle_sleep', 'delta', {}, 1)
                               + 'HVBENCH_END')))
        self.refused('arms differ in target_ms', nohv=[self.edited(
            p, lambda t: t.replace(' target_ms=40 ', ' target_ms=20 ')) for p in COHORT_NOHV])
        self.refused('the same hv log is given twice', hv=[COHORT_HV[0], (COHORT_HV[0][0], COHORT_HV[1][1])])
        def quick_sleep(text):
            return re.sub(r'workload=idle_sleep .*', lambda m: m[0].replace('units=1000', 'units=100')
                          .replace('qpc_ticks=10001000', 'qpc_ticks=1000100').replace('qpc_ns=1000100000', 'qpc_ns=100010000')
                          .replace('tsc_cycles=3000300000', 'tsc_cycles=300030000'),
                          text)
        self.refused('same measured rows', nohv=control(quick_sleep))
        self.refused('same ratio workloads', nohv=[self.edited(p, quick_sleep) for p in COHORT_NOHV])

    def test_the_carrier_of_the_wire_is_the_same_in_both_arms_and_names_the_ping_exit(self):
        """wire_by= may be missing (CPUID). With it, both arms name one carrier, and a profile pass
        must hold the ping requests under that carrier's EXITCODE."""
        def said(carrier):
            return lambda text: re.sub(r'(HVBENCH_RUN .*? wire=\w+)', rf'\1 wire_by={carrier}', text)

        def as_vmmcall(text):  # the ping window's requests leave as VMMCALL exits
            return said('vmmcall')(text).replace('workload=hypercall_ping window=delta exitcode=0x72',
                                                 'workload=hypercall_ping window=delta exitcode=0x81')

        def cohort(hv_edit, nohv_edit):
            return results.load_cohort([(self.edited(hv, hv_edit), serial) for hv, serial in COHORT_HV],
                                       [self.edited(path, nohv_edit) for path in COHORT_NOHV], 'synthetic')

        cohort(said('cpuid'), said('cpuid'))
        cohort(as_vmmcall, said('vmmcall'))
        with self.assertRaisesRegex(ValueError, "arms differ in wire_by: hv 'vmmcall', nohv 'cpuid'"):
            cohort(as_vmmcall, said('cpuid'))
        with self.assertRaisesRegex(ValueError, 'arms differ in wire_by'):
            cohort(as_vmmcall, lambda text: text)
        with self.assertRaisesRegex(ValueError, 'fewer VMMCALL exits than requests'):
            cohort(said('vmmcall'), said('vmmcall'))
        with self.assertRaisesRegex(ValueError, "unknown wire_by 'rdtsc'"):
            cohort(said('rdtsc'), said('rdtsc'))

    def test_runs_of_different_revisions_are_not_pooled(self):
        other = lambda text: text.replace(f' rev={synthetic_hvbench.REV} ', ' rev=fedcba987654 ')
        hv = [COHORT_HV[0], (self.edited(COHORT_HV[1][0], other), COHORT_HV[1][1]), COHORT_HV[2]]
        self.refused("hv runs differ in rev: '0123456789ab' and 'fedcba987654'", hv=hv)
        self.refused('nohv runs differ in rev', nohv=[COHORT_NOHV[0], self.edited(COHORT_NOHV[1], other)])
        # both no-hv runs from another build than the hv runs: each arm is uniform, the comparison is not
        self.refused("arms differ in rev: hv '0123456789ab', nohv 'fedcba987654'",
                     nohv=[self.edited(path, other) for path in COHORT_NOHV])
        for bad in ('unknown', '0123456789ab-dirty'):  # a cohort must name the build it ran
            unnamed = lambda text: text.replace(f' rev={synthetic_hvbench.REV} ', f' rev={bad} ')
            with self.subTest(rev=bad), self.assertRaisesRegex(ValueError, 'does not name a clean hvbench revision'):
                results.load_cohort([(self.edited(hv, unnamed), serial) for hv, serial in COHORT_HV],
                                    [self.edited(path, unnamed) for path in COHORT_NOHV], 'synthetic')
        self.refused('hv runs differ in target_ms', hv=[COHORT_HV[0], COHORT_HV[1], (self.edited(
            COHORT_HV[2][0], lambda t: t.replace(' target_ms=40 ', ' target_ms=20 ')), COHORT_HV[2][1])])

    def test_synthetic_and_observed_records_are_not_pooled(self):
        unmarked = lambda text: text.split('\n', 1)[1]  # one input without the fixture banner
        self.refused('inputs mix synthetic and observed records',
                     nohv=[COHORT_NOHV[0], self.edited(COHORT_NOHV[1], unmarked)])
        self.refused('inputs mix synthetic and observed records',
                     hv=[COHORT_HV[0], COHORT_HV[1], (COHORT_HV[2][0], self.edited(COHORT_HV[2][1], unmarked))])
        with self.assertRaisesRegex(ValueError, 'log marked synthetic cannot be reported as observed'):
            results.load_cohort(COHORT_HV, COHORT_NOHV, 'observed')

    def test_a_cohort_is_whole_runs_each_given_once(self):
        self.refused('the same nohv log is given twice', nohv=[COHORT_NOHV[0], COHORT_NOHV[0]])
        copy = self.edited(COHORT_NOHV[0], lambda text: text)  # another path, the same bytes
        self.refused('the same nohv log is given twice', nohv=[COHORT_NOHV[0], copy])
        self.refused('the same serial log is given twice',
                     hv=[COHORT_HV[0], (COHORT_HV[1][0], COHORT_HV[0][1]), COHORT_HV[2]])
        self.refused('a cohort needs at least two runs in each arm', nohv=COHORT_NOHV[:1])
        self.refused('a cohort needs at least two runs in each arm', hv=COHORT_HV[:1])
        self.refused('at least one run in each arm', nohv=[])
        with self.assertRaisesRegex(ValueError, 'no run index'):
            results.load_cohort(COHORT_HV, COHORT_NOHV, 'synthetic', hv_index=0)
        # the serial log of another boot of the same cohort does not validate this boot's guest log
        self.refused('no NOTE receipt', hv=[(COHORT_HV[0][0], COHORT_HV[1][1]), (COHORT_HV[1][0], COHORT_HV[0][1]),
                                            COHORT_HV[2]])
        # a timing boot has no NOTE receipts: its exit counts alone tie it to its serial log, and another boot's differ
        self.refused("serial log has no receipt of the hv log's first exit count",
                     hv=[(COHORT_TIMING[0][0], COHORT_TIMING[1][1]), (COHORT_TIMING[1][0], COHORT_TIMING[0][1]),
                         COHORT_TIMING[2]])

        table = len(synthetic_hvbench.COHORT_WORKLOADS)

        def without_yield(text):  # a run that went through every row but one its header counts
            text = '\n'.join(line for line in text.splitlines() if ' workload=yield_sleep0 ' not in line) + '\n'
            return text.replace(f' workloads={table} ', f' workloads={table - 1} ')
        self.refused(rf'nohv run: row index 8 missing: the run header counts {table} rows$',
                     nohv=[COHORT_NOHV[0], self.edited(COHORT_NOHV[1], without_yield)])
        self.refused(rf'nohv run: row index 8 missing: the run header counts {table} rows$',
                     nohv=[self.edited(path, without_yield) for path in COHORT_NOHV])

    def test_one_run_given_through_two_files_is_one_run(self):
        # a copy with a wrapper's line in front is another file with another hash and the very same run
        wrapped = self.edited(COHORT_NOHV[0], lambda text: 'wrapper: copied later\n' + text)
        self.assertNotEqual(results.sha256(wrapped), results.sha256(COHORT_NOHV[0]))
        self.assertEqual(results.run_identity(wrapped, 'nohv')['run_sha256'],
                         results.run_identity(COHORT_NOHV[0], 'nohv')['run_sha256'])
        same = 'the same nohv run is given twice: two logs hold identical run bytes'
        self.refused(same, nohv=[COHORT_NOHV[0], wrapped])
        self.refused(same, nohv=[wrapped, COHORT_NOHV[1], COHORT_NOHV[0]])  # wherever the two stand
        hv, serial = COHORT_HV[0]
        again = (self.edited(hv, lambda text: text + 'wrapper: end of logon\n'),
                 self.edited(serial, lambda text: text + 'another line of serial text\n'))
        self.refused('the same hv run is given twice: two logs hold identical run bytes',
                     hv=[COHORT_HV[0], again, COHORT_HV[2]])
        # one byte of the run changed is another run: the wrapped copy with another uptime passes this check
        later = self.edited(COHORT_NOHV[1], lambda text: 'wrapper: copied later\n' + text.replace(
            'uptime_ms=91500 ', 'uptime_ms=91501 '))
        self.assertTrue(results.load_cohort(COHORT_HV, [COHORT_NOHV[0], COHORT_NOHV[1], later], 'synthetic')['cohort'])

    def test_cohort_outputs_name_every_run_and_the_statistics(self):
        data = results.load_cohort(COHORT_TIMING, COHORT_NOHV, 'synthetic')
        manifest = results.write_outputs(data, self.tmp.name)
        self.assertEqual(manifest['run_counts'], dict(hv=3, nohv=2))
        self.assertEqual([run['sources']['hv']['sha256'] for run in manifest['runs']['hv']],
                         [results.sha256(hv) for hv, _ in COHORT_TIMING])
        self.assertEqual([run['sources']['nohv']['sha256'] for run in manifest['runs']['nohv']],
                         [results.sha256(path) for path in COHORT_NOHV])
        self.assertEqual((manifest['statistics']['bootstrap']['resamples'], manifest['statistics']['bootstrap']['seed'],
                          manifest['statistics']['multiplicity_correction']),
                         (10_000, '0x6876626E63683031 xor SHA-256(row name)[:8]', None))
        self.assertEqual(manifest['arms']['hv']['windows'], '10.0.19045')
        self.assertEqual(manifest['saturation']['excluded_by_tool'], 0)
        # hvbench rounds each per-unit time to 0.001 ns before it reaches the tool.
        self.assertEqual(manifest['saturation']['compute_splitmix_max_over_min']['nohv'], 1.285 / 1.260)
        with open(Path(self.tmp.name) / 'hvbench-ratios.timing-pass.csv', newline='', encoding='utf-8') as f:
            ratios = {r['workload']: r for r in csv.DictReader(f)}
        self.assertEqual((ratios['cpuid_leaf0']['hv_run_p50s'], ratios['cpuid_leaf0']['classification']),
                         ('31000.0;32240.0;30070.0', 'slower'))
        with open(Path(self.tmp.name) / 'hvbench-workloads.timing-pass.csv', newline='', encoding='utf-8') as f:
            lines = list(csv.DictReader(f))
        table = len(synthetic_hvbench.COHORT_WORKLOADS)
        self.assertEqual(len(lines), 5 * table)  # every row of every run, measured or not
        self.assertEqual(sum(r['status'] == 'unsupported' for r in lines), 3 * 2 + 2 * 2)
        # one run per arm keeps its meaning: batch p50, batch range, no class
        single = results.load(TIMING_HV, NOHV, TIMING_SERIAL, 'synthetic')
        row = results.ratio_rows(single)[0]
        self.assertEqual((single['cohort'], row['range_of'], row['classification'], row['hv_runs'], row['nohv_runs']),
                         (False, 'batches of one process', '', 1, 1))
        self.assertIsNone(results.write_outputs(single, Path(self.tmp.name) / 'single')['statistics']['classification'])


class TestRowStates(unittest.TestCase):
    """The five row states and the clock rule, each on an invented log that differs from a valid one
    in that one respect."""

    def setUp(self):
        self.tmp = TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)

    def edited(self, path, edit):
        out = Path(self.tmp.name) / ('edited-' + Path(path).name)
        out.write_text(edit(Path(path).read_text(encoding='utf-8')), encoding='utf-8', newline='')
        return out

    def run_of(self, path, arm):
        return results.select_run(results.parse_log(Path(path).read_text(encoding='utf-8')), arm)

    def test_measured_and_unsupported_rows_give_a_clean_verdict_that_lists_them(self):
        hv, serial = COHORT_TIMING[0]
        states = results.row_states(self.run_of(hv, 'hv'))
        self.assertEqual([s['index'] for s in states], list(range(len(synthetic_hvbench.COHORT_WORKLOADS))))
        self.assertEqual({s['workload']: (s['state'], s['detail']) for s in states if s['state'] != 'measured'},
                         {'rdtscp': ('unsupported', 'cpuid_80000001_edx27_clear'),
                          'mem_first_touch_large_page': ('unsupported', 'large_pages_error_1300')})
        summary = results.validate(hv, serial, 'synthetic')['summary']
        self.assertEqual((summary['result'], summary['measured_rows'], summary['unsupported']),
                         ('VALID', 11, {'rdtscp': 'cpuid_80000001_edx27_clear',
                                        'mem_first_touch_large_page': 'large_pages_error_1300'}))
        data = results.load_cohort(COHORT_TIMING, COHORT_NOHV, 'synthetic')
        results.write_outputs(data, self.tmp.name)
        with open(Path(self.tmp.name) / 'hvbench-workloads.timing-pass.csv', newline='', encoding='utf-8') as f:
            lines = list(csv.DictReader(f))
        self.assertEqual({(r['state'], r['status']) for r in lines}, {('measured', 'ok'), ('unsupported', 'unsupported')})
        self.assertEqual(sum(r['state'] == 'unsupported' for r in lines), 3 * 2 + 2 * 2)

    def test_a_value_row_may_carry_any_check(self):
        # cpuid_leaf0's check is the sum of the EAX results: nonzero on every real run
        cpuid = lambda t: re.sub(r'(workload=cpuid_leaf0 .*?) check=0x0', r'\1 check=0xa8000', t)
        self.assertEqual(results.validate(self.edited(HV, cpuid), SERIAL, 'synthetic')['summary']['result'], 'VALID')
        hv, serial = COHORT_TIMING[0]
        self.assertEqual(results.validate(self.edited(hv, cpuid), serial, 'synthetic')['summary']['result'], 'VALID')
        older = self.edited(hv, lambda t: unmarked(cpuid(t)))  # before check_kind existed
        self.assertEqual(results.validate(older, serial, 'synthetic')['summary']['result'], 'VALID')

    CLOCK_INDEX = dict(qpc_read=5, rdtsc_lfence=6, rdtscp=7)  # rows of the cohort table

    def check_row(self, name, edit):
        """Validate one of today's cohort records with @edit applied, the run that measures clock row @name:
        the timing-pass hv run, or the first no-hv run for rdtscp (the hv arm has no RDTSCP).
        Returns the arm whose run was edited."""
        if name == 'rdtscp':
            text = self.edited(COHORT_NOHV[0], edit).read_text(encoding='utf-8')
            results.check_run(results.select_run(results.parse_log(text), 'nohv'), 'nohv')
            return 'nohv'
        hv, serial = COHORT_TIMING[0]
        results.validate(self.edited(hv, edit), serial, 'synthetic')
        return 'hv'

    def test_a_clock_fault_is_refused_even_in_a_complete_passing_log(self):
        refusal = r'run: row {} \(index {}\) failed: 3 clock fault\(s\) in its timed batches \(check=0x3\)'
        # the first record format: no errors, no check_kind; the run says result=PASS
        for name in ('qpc_read', 'rdtsc_lfence'):
            timing = self.edited(TIMING_HV, clock_fault(name, 3))
            self.assertIn('result=PASS', timing.read_text(encoding='utf-8'))
            with self.subTest(name=name, log='first format'), \
                    self.assertRaisesRegex(ValueError, 'hv ' + refusal.format(name, self.CLOCK_INDEX[name]) + '$'):
                results.validate(timing, TIMING_SERIAL, 'synthetic')
        for name, index in self.CLOCK_INDEX.items():
            # today's format (errors=0 contradicts it), a log before the clock proof, and one before check_kind
            for log, edit, tail in (
                    ('today', clock_fault(name, 3), r' \[backward 3, early 0, late 0, stalled 0\]$'),
                    ('before the proof', lambda t, n=name: unmarked(clock_fault(n, 3)(t), check_kind=True), '$'),
                    ('check_kind stripped', lambda t, n=name: unmarked(clock_fault(n, 3)(t)), '$')):
                with self.subTest(name=name, log=log), \
                        self.assertRaisesRegex(ValueError, refusal.format(name, index) + tail):
                    self.check_row(name, edit)
        hv, serial = COHORT_TIMING[0]
        with self.assertRaisesRegex(ValueError, r'stalled 2\]$'):  # last sample not above the first
            results.validate(self.edited(hv, clock_fault('rdtsc_lfence', 2, 'stalled')), serial, 'synthetic')

    def test_a_clock_row_cannot_claim_another_kind(self):
        for name in self.CLOCK_INDEX:
            for kind in ('value', 'failed_units'):
                with self.subTest(name=name, kind=kind), self.assertRaisesRegex(
                        ValueError, rf'line \d+: clock row {name} claims check_kind={kind}$'):
                    self.check_row(name, lambda t: re.sub(rf'(workload={name} .*) check_kind=clock',
                                                          rf'\1 check_kind={kind}', t))
            # the same line without the claim, in a log before the clock proof (which requires the field), is a
            # clock row by name, and valid while its check is 0
            with self.subTest(name=name, stripped=True):
                self.check_row(name, lambda t: re.sub(rf'(workload={name} .*) check_kind=clock', r'\1',
                                                      unmarked(t, check_kind=True)))
        hv, serial = COHORT_TIMING[0]
        with self.assertRaisesRegex(ValueError, "unknown check_kind 'checksum'"):
            results.validate(self.edited(hv, lambda t: t.replace('check_kind=value', 'check_kind=checksum', 1)),
                             serial, 'synthetic')

    def test_failed_rows_name_their_failure(self):
        hv, serial = COHORT_TIMING[0]
        table = len(synthetic_hvbench.COHORT_WORKLOADS)

        def skipped(text):  # what hvbench prints for a row that could not run; it does not count it as done
            text = re.sub(r'HVBENCH v=1 workload=yield_sleep0 .*',
                          'HVBENCH v=1 workload=yield_sleep0 index=8 unit=op status=skipped', text)
            return text.replace(f' workloads={table} ', f' workloads={table - 1} ')
        with self.assertRaisesRegex(ValueError, r'hv run: row yield_sleep0 \(index 8\) failed: status=skipped'):
            results.validate(self.edited(hv, skipped), serial, 'synthetic')
        failed_units = lambda t: re.sub(r'(workload=syscall_nt_query_process .*?) errors=0', r'\1 errors=4', t)
        with self.assertRaisesRegex(ValueError, r'hv run: row syscall_nt_query_process \(index 4\) failed: errors=4 '
                                                r'\(failed units, calibration included\)$'):
            results.validate(self.edited(hv, failed_units), serial, 'synthetic')
        # a failed_units row whose check counts failed units, even while it claims errors=0
        failed_check = lambda t: re.sub(r'(workload=syscall_nt_query_process .*?) check=0x0', r'\1 check=0x2', t)
        with self.assertRaisesRegex(ValueError, r'hv run: row syscall_nt_query_process \(index 4\) failed: 2 failed '
                                                r'unit\(s\) in its timed batches \(check=0x2\)$'):
            results.validate(self.edited(hv, failed_check), serial, 'synthetic')
        # a clock fault seen only while calibrating: check 0, errors 1
        calibration = lambda t: re.sub(r'(workload=rdtsc_lfence .*?) errors=0', r'\1 errors=1', t)
        with self.assertRaisesRegex(ValueError, r'hv run: row rdtsc_lfence \(index 6\) failed: errors=1 '
                                                r'\(clock faults, calibration included\)$'):
            results.validate(self.edited(hv, calibration), serial, 'synthetic')

    def test_a_row_the_log_lost_is_missing(self):
        hv, serial = COHORT_TIMING[0]
        table = len(synthetic_hvbench.COHORT_WORKLOADS)
        lost = lambda t: '\n'.join(line for line in t.splitlines() if ' workload=yield_sleep0 ' not in line) + '\n'
        with self.assertRaisesRegex(ValueError, rf'hv run: row index 8 missing: the run header counts {table} rows; '
                                                rf'the run ended after {table} workloads, its log holds {table - 1}$'):
            results.validate(self.edited(hv, lost), serial, 'synthetic')
        states = results.row_states(self.run_of(self.edited(hv, lost), 'hv'), self.run_of(COHORT_NOHV[0], 'nohv'))
        self.assertEqual([(s['workload'], s['state']) for s in states if s['index'] == 8], [('yield_sleep0', 'missing')])

    def test_rows_an_only_run_did_not_attempt_are_not_measured(self):
        table = len(synthetic_hvbench.COHORT_WORKLOADS)

        def only_yield(text):  # hvbench --only yield_sleep0: the header, one row, the end line
            lines = [line for line in text.splitlines() if not line.startswith('HVBENCH v=1 ')
                     or ' workload=yield_sleep0 ' in line]
            return '\n'.join(lines).replace(f' workloads={table} ', ' workloads=1 ') + '\n'
        only = self.edited(COHORT_NOHV[0], only_yield)
        run = self.run_of(only, 'nohv')
        states = results.row_states(run)
        self.assertEqual([s['state'] for s in states], ['not_measured'] * 8 + ['measured'] + ['not_measured'] * 4)
        named = results.row_states(run, self.run_of(COHORT_NOHV[1], 'nohv'))
        self.assertEqual((named[0]['workload'], named[0]['state']), ('compute_splitmix', 'not_measured'))
        with self.assertRaisesRegex(ValueError, r'nohv run: row index 0 not_measured: not attempted: the run went '
                                                r'through 1 row\(s\), as a run made with --only does$'):
            results.check_run(run, 'nohv')
        # the same log with its one line lost: the row it went through is missing, not unattempted
        lost = self.run_of(self.edited(only, lambda t: re.sub(r'HVBENCH v=1 workload=yield_sleep0 .*\n', '', t)),
                           'nohv')
        self.assertEqual({s['state'] for s in results.row_states(lost)}, {'missing'})


class TestClockProof(unittest.TestCase):
    """The checks a log with clock_proof=1 carries (invented records of today's format), each against
    a log that differs from a valid one in that one respect."""

    def setUp(self):
        self.tmp = TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)

    def edited(self, path, edit):
        out = Path(self.tmp.name) / ('edited-' + Path(path).name)
        out.write_text(edit(Path(path).read_text(encoding='utf-8')), encoding='utf-8', newline='')
        return out

    def refused(self, message, edit, pair=COHORT_HV[0]):
        with self.assertRaisesRegex(ValueError, message):
            results.validate(self.edited(pair[0], edit), pair[1], 'synthetic')

    def test_a_log_with_the_proof_says_what_it_proved(self):
        profile = results.validate(*COHORT_HV[0], 'synthetic')['summary']
        proof = profile['clock_proof']
        self.assertEqual((proof['recorded'], proof['harness_clock_reads'], proof['windows_compared']),
                         (True, synthetic_hvbench.CLOCK_READS, 11))
        # every invented window allows 250 guest TSC ticks per 100 ns, the invented rate, and only a narrow band
        self.assertLess(proof['tsc_per_ref'][0], 250)
        self.assertGreater(proof['tsc_per_ref'][1], 250)
        self.assertLess(proof['tsc_per_ref'][1] - proof['tsc_per_ref'][0], 1)
        # the tolerance the reference bound allowed: two invented brackets of 2000 ticks, 3 ticks and one unit,
        # widest relative to the shortest window; and the whole run between the two LATCH_TOTAL requests
        widest = proof['widest_window_slack']
        windows = results.validate(*COHORT_HV[0], 'synthetic')['windows']
        shortest = min((w for w in windows.values() if w['window'] == 'delta'), key=lambda w: w['ref_100ns'])
        self.assertEqual((widest['window'], widest['slack_ns']), (shortest['workload'], 400_400))
        self.assertAlmostEqual(widest['slack_frac'], 400_400 / (shortest['ref_100ns'] * 100), delta=1e-9)
        self.assertEqual(proof['whole_run']['slack_ns'], 400_400)
        self.assertLess(proof['whole_run']['slack_frac'], widest['slack_frac'])
        self.assertEqual((proof['lfence_serializing'], proof['tsc_invariant']), ('unknown', '0'))
        timing = results.validate(*COHORT_TIMING[0], 'synthetic')['summary']['clock_proof']
        self.assertEqual((timing['windows_compared'], timing['tsc_per_ref'], timing['whole_run']), (0, None, None))

    def test_a_log_without_the_marker_is_read_under_the_earlier_rules(self):
        for check_kind in (True, False):
            with self.subTest(check_kind=check_kind):
                older = self.edited(COHORT_HV[0][0], lambda t: unmarked(t, check_kind))
                self.assertEqual(results.validate(older, COHORT_HV[0][1], 'synthetic')['summary']['clock_proof'],
                                 'not recorded')
        self.assertEqual(results.validate(HV, SERIAL, 'synthetic')['summary']['clock_proof'], 'not recorded')
        # a log without the marker that carries a field of the proof is refused by name, not read half-way
        for field, edit in (('qpc_backward', lambda t: unmarked(t).replace('HVBENCH_END v=1 ', 'HVBENCH_END v=1 qpc_backward=0 ')),
                            ('clock_early', lambda t: re.sub(r'(workload=qpc_read .*)', r'\1 clock_early=0', unmarked(t))),
                            ('ref_slack_ns', lambda t: re.sub(r'(workload=cpuid_leaf0 window=delta .*)',
                                                              r'\1 ref_slack_ns=1', unmarked(t)))):
            with self.subTest(field=field):
                self.refused(rf'^line \d+: clock proof field\(s\) {field} without clock_proof=1 in the run header$', edit)

    def test_a_log_with_the_marker_carries_every_field(self):
        for field, line in (('clock_reads', 'HVBENCH_END'), ('qpc_backward', 'HVBENCH_END'),
                            ('clock_stalled', 'HVBENCH v=1 workload=rdtsc_lfence'),
                            ('clock_early', 'HVBENCH v=1 workload=qpc_read'),
                            ('check_kind', 'HVBENCH v=1 workload=cpuid_leaf0'),
                            ('guest_qpc_span', 'HVBENCH_XPROF v=1 workload=cpuid_leaf0 window=delta'),
                            ('ref_check', 'HVBENCH_XPROF v=1 workload=idle_sleep window=delta'),
                            ('ref_slack_frac', 'HVBENCH_XPROF v=1 workload=idle_sleep window=delta'),
                            ('run_ref_check', 'HVBENCH_XPROF v=1 workload=__at_end__ window=total'),
                            ('lfence_serializing', 'HVBENCH_RUN'), ('tsc_invariant', 'HVBENCH_RUN')):
            with self.subTest(field=field):
                self.refused(f'line \\d+: missing {field}$', lambda t: re.sub(
                    rf'({re.escape(line)} .*?) {field}=\S+', r'\1', t, count=1))
        self.refused('line \\d+: unknown clock_proof revision 2', lambda t: t.replace('clock_proof=1', 'clock_proof=2'))
        self.refused('line \\d+: rdtsc_lfence clock faults add up to 1, check is 0',
                     lambda t: re.sub(r'(workload=rdtsc_lfence .*) clock_late=0', r'\1 clock_late=1', t))

    def test_the_harness_clock_chain_never_steps_back(self):
        self.refused(r'^hv run: harness clock chain: 0 QPC and 1 TSC read\(s\) below the previous harness read of '
                     rf'the same clock among {synthetic_hvbench.CLOCK_READS} harness clock reads$',
                     lambda t: re.sub(r'(HVBENCH_END .*) tsc_backward=0', r'\1 tsc_backward=1', t))
        self.refused(r'^hv run: harness clock chain: 2 QPC and 0 TSC', lambda t: t.replace(' qpc_backward=0', ' qpc_backward=2'),
                     COHORT_TIMING[0])
        with self.assertRaisesRegex(ValueError, r'^nohv run: harness clock chain: 1 QPC'):
            results.load_cohort(COHORT_TIMING, [self.edited(COHORT_NOHV[0], lambda t: t.replace(
                ' qpc_backward=0', ' qpc_backward=1')), COHORT_NOHV[1]], 'synthetic')
        self.refused(r'^hv run: a clock did not advance across the run \(run_qpc_ns=\d+, run_tsc_cycles=0\)$',
                     lambda t: re.sub(r'run_tsc_cycles=\d+', 'run_tsc_cycles=0', t), COHORT_TIMING[0])
        # 10 measured rows of 3 batches and idle_sleep's one, 4 reads each, the run's 6; 11 windows of 8, the reader's
        # 4, two LATCH_TOTAL brackets of 4
        self.refused(r'^hv run: clock_reads=99 is below the 230 harness reads its batches and windows imply$',
                     lambda t: t.replace(f'clock_reads={synthetic_hvbench.CLOCK_READS}', 'clock_reads=99'))

    def test_no_row_has_a_qpc_span_shorter_than_its_tsc_span_allows(self):
        pair = COHORT_TIMING[0]
        text = pair[0].read_text(encoding='utf-8')
        end = dict(f.split('=', 1) for f in re.search(r'HVBENCH_END v=1 (.*)', text)[1].split())
        row = dict(f.split('=', 1) for f in re.search(r'HVBENCH v=1 (workload=cpuid_leaf0 .*)', text)[1].split())
        hz, n, q, t = (int(row[k]) for k in ('qpc_hz', 'batches', 'qpc_ticks', 'tsc_cycles'))
        outer, run_ns = int(end['run_tsc_outer']), int(end['run_qpc_ns'])
        run_qpc = math.ceil(Fraction((run_ns - 1) * hz, 10**9))  # the fewest ticks the printed ns allow
        # the fewest TSC cycles the bound refuses with this row's QPC span: (q + n)(S + 1) <= (P - 1)(t - n)
        edge = n + math.ceil(Fraction((q + n) * (outer + 1), run_qpc - 1))

        def tsc(cycles):  # the row's TSC span set to @cycles (its QPC span, and so its printed times, stay)
            return lambda s: re.sub(r'(workload=cpuid_leaf0 .*) tsc_cycles=\d+ ', rf'\1 tsc_cycles={cycles} ', s)
        refusal = r'^hv run: row cpuid_leaf0 \(index 1\): its QPC span is shorter than its TSC span allows '
        # the QPC stood still for 5 % of one 40 ms batch (2 ms) while the TSC ran: the TSC span is 2 ms longer
        lag = round(Fraction(t, q) * hz // 500)
        self.refused(refusal + rf'\(qpc_ticks={q} over 3 timed batch\(es\) must exceed ', tsc(t + lag), pair)
        # the edge: the fewest cycles the bound refuses, and one cycle fewer
        self.refused(refusal, tsc(edge), pair)
        self.assertEqual(results.validate(self.edited(pair[0], tsc(edge - 1)), pair[1], 'synthetic')['summary']
                         ['result'], 'VALID')
        # the invented run's tolerance: n ticks, n cycles and the run's two outer ticks, a few QPC ticks' worth
        self.assertLess(edge - t, 10 * Fraction(t, q))
        # the outer reads must contain the inner ones
        self.refused(r'^hv run: run_tsc_outer=1 is below run_tsc_cycles=\d+: the outer TSC reads do not contain',
                     lambda s: s.replace(f'run_tsc_outer={outer}', 'run_tsc_outer=1'), pair)
        rows = results.validate(*pair, 'synthetic')['summary']['clock_proof']['rows_qpc_against_tsc']
        self.assertEqual((rows['rows'], rows['tightest'] is not None), (11, True))

    def test_the_guest_qpc_keeps_pace_with_the_hypervisor_reference(self):
        def slow(f):  # 3 % short of the reference span
            return dict(guest_qpc_span=int(f['ref_100ns']) * 97 // 100, ref_check='slow')
        self.refused(r'^window cpuid_leaf0: guest QPC span of \d+ ticks is shorter than the hypervisor reference span '
                     r'of \d+ x 100 ns by more than one QPC tick and one reference unit: the guest clock ran slower',
                     window_edit('cpuid_leaf0', slow))
        self.refused('^window cpuid_leaf0: ref_check=ok contradicts its numbers \\(slow\\)$',
                     window_edit('cpuid_leaf0', lambda f: dict(slow(f), ref_check='ok')))
        # the reference span lies within the outer bracket: one tick and one unit short is still in time
        edge = window_edit('cpuid_leaf0', lambda f: dict(guest_qpc_span=int(f['ref_100ns']) - 2))
        self.assertEqual(results.validate(self.edited(COHORT_HV[0][0], edge), COHORT_HV[0][1], 'synthetic')
                         ['summary']['result'], 'VALID')
        self.refused('^window cpuid_leaf0: ref_check=ok contradicts its numbers \\(slow\\)$',
                     window_edit('cpuid_leaf0', lambda f: dict(guest_qpc_span=int(f['ref_100ns']) - 3)))
        bound = 2 * synthetic_hvbench.BRACKET + 4  # both brackets, three ticks and one unit at 1 tick = 1 unit
        self.refused(r'^window cpuid_leaf0: guest QPC span of \d+ ticks is longer than the hypervisor reference span '
                     r'of \d+ x 100 ns by more than its two request brackets \(2000 \+ 2000 ticks\)',
                     window_edit('cpuid_leaf0', lambda f: dict(guest_qpc_span=int(f['ref_100ns']) + bound + 1,
                                                               ref_check='fast')))
        longest = window_edit('cpuid_leaf0', lambda f: dict(guest_qpc_span=int(f['ref_100ns']) + bound))
        self.assertEqual(results.validate(self.edited(COHORT_HV[0][0], longest), COHORT_HV[0][1], 'synthetic')
                         ['summary']['result'], 'VALID')
        self.refused(r'^window cpuid_leaf0: ref_slack_ns=1 or ref_slack_frac=\S+ is not the slack its brackets allow '
                     r'\(400400 ns, ', window_edit('cpuid_leaf0', lambda f: dict(ref_slack_ns='1')))

    def test_every_run_of_a_comparison_states_its_clock_proof(self):
        manifest = results.write_outputs(results.load_cohort(COHORT_HV, COHORT_NOHV, 'synthetic'), self.tmp.name)
        self.assertEqual([run['clock_proof']['windows_compared'] for run in manifest['runs']['hv']], [11, 11, 11])
        self.assertEqual([run['clock_proof']['lfence_serializing'] for run in manifest['runs']['nohv']], ['1', '1'])
        older = results.write_outputs(results.load(HV, NOHV, SERIAL, 'synthetic'), Path(self.tmp.name) / 'older')
        self.assertEqual([run['clock_proof'] for arm in ('hv', 'nohv') for run in older['runs'][arm]],
                         ['not recorded', 'not recorded'])
        out, err = io.StringIO(), io.StringIO()
        arguments = ['hvbench_results.py', '--origin', 'synthetic', '--out-dir', str(Path(self.tmp.name) / 'cli')]
        for hv, serial in COHORT_HV:
            arguments += ['--hv-log', str(hv), '--serial', str(serial)]
        for nohv in COHORT_NOHV:
            arguments += ['--nohv-log', str(nohv)]
        with mock.patch.object(sys, 'argv', arguments), contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            results.main()
        self.assertEqual(json.loads(out.getvalue())['rev'],
                         results.parse_log(Path(COHORT_NOHV[0]).read_text(encoding='utf-8'))[0]['run']['rev'])
        printed = json.loads(out.getvalue())['clock_proof']
        self.assertEqual((len(printed['hv']), len(printed['nohv']), printed['hv'][0]['whole_run']['slack_ns']),
                         (3, 2, 400_400))

    def test_the_whole_run_keeps_pace_with_the_hypervisor_reference(self):
        def at_end(change):
            def edit(text):
                def line(match):
                    fields = dict(part.split('=', 1) for part in match[0].split()[1:])
                    out = match[0]
                    for key, value in change(fields).items():
                        out = re.sub(rf' {key}=\S+', f' {key}={value}', out)
                    return out
                return re.sub(r'HVBENCH_XPROF v=1 workload=__at_end__ window=total .*', line, text)
            return edit
        self.refused(r'^whole run: guest QPC span of \d+ ticks is shorter than the hypervisor reference span of \d+ x '
                     r'100 ns by more than one QPC tick and one reference unit: the guest clock ran slower',
                     at_end(lambda f: dict(run_guest_qpc_span=int(f['run_ref_100ns']) * 99 // 100, run_ref_check='slow')))
        self.refused(r'^whole run: guest QPC span .* longer than the hypervisor reference span',
                     at_end(lambda f: dict(run_guest_qpc_span=int(f['run_ref_100ns']) + 4005, run_ref_check='fast')))
        self.refused(r'^whole run: ref_check=ok contradicts its numbers \(slow\)$',
                     at_end(lambda f: dict(run_guest_qpc_span=int(f['run_ref_100ns']) * 99 // 100)))
        self.refused(r'^hv run: run_ref_100ns=1 is not the reference span between the two total windows',
                     at_end(lambda f: dict(run_ref_100ns=1)))

    def test_the_guest_tsc_runs_at_one_rate_in_every_window(self):
        def faster(f):  # the guest TSC 3 % faster in the longest window
            span, inner, ref = (int(f[k]) for k in ('guest_tsc_span', 'guest_tsc_inner', 'ref_100ns'))
            return dict(guest_tsc_span=span * 103 // 100, guest_tsc_inner=inner * 103 // 100,
                        tsc_per_ref=f'{span * 103 // 100 / ref:.6f}')
        self.refused(r'^hv run: guest TSC ticks per reference unit are not constant across the profile windows: '
                     r'window idle_sleep needs at least 257\.\d+, window \w+ at most 250\.\d+$',
                     window_edit('idle_sleep', faster))
        self.refused(r'^window idle_sleep: tsc_per_ref=1\.0 is not guest_tsc_span / ref_100ns$',
                     window_edit('idle_sleep', lambda f: dict(tsc_per_ref='1.000000')))

    def test_the_cross_processor_row_is_a_clock_row(self):
        hv, serial = COHORT_TIMING[0]
        table = len(synthetic_hvbench.COHORT_WORKLOADS)

        def add_row(line):
            def edit(text):
                text = text.replace(f' rows={table} ', f' rows={table + 1} ').replace(
                    f' workloads={table} ', f' workloads={table + 1} ')
                return text.replace('HVBENCH_END', line + '\nHVBENCH_END')
            return edit
        one = 'HVBENCH v=1 workload=tsc_cross_lp_monotonic index=13 unit=roundtrip ratio=1 status=unsupported ' \
              'reason=one_processor'
        self.assertEqual(results.validate(self.edited(hv, add_row(one)), serial, 'synthetic')['summary']['unsupported']
                         ['tsc_cross_lp_monotonic'], 'one_processor')
        # the gate: a run whose header counts more than one processor cannot skip the row
        with self.assertRaisesRegex(ValueError, r'^hv run: tsc_cross_lp_monotonic unsupported \(reason=one_processor\) '
                                                r'on a run with 2 processors$'):
            results.validate(self.edited(hv, lambda t: add_row(one)(t).replace(' cpus=1 ', ' cpus=2 ')), serial,
                             'synthetic')
        nohv = [self.edited(path, add_row(one)) for path in COHORT_NOHV]
        with self.assertRaisesRegex(ValueError, r'^nohv run: tsc_cross_lp_monotonic unsupported \(reason=one_processor\) '
                                                r'on a run with 4 processors$'):
            results.load_cohort(COHORT_TIMING, nohv, 'synthetic')
        with self.assertRaisesRegex(ValueError, r'line \d+: clock row tsc_cross_lp_monotonic claims check_kind=value'):
            results.validate(self.edited(hv, add_row(
                'HVBENCH v=1 workload=tsc_cross_lp_monotonic index=13 unit=roundtrip ratio=1 batches=3 batch_units=8 '
                'units=24 capped=0 qpc_ticks=30 qpc_hz=10000000 qpc_ns=3000 tsc_cycles=7500 ns_per_unit_p50=125.000 '
                'ns_per_unit_min=125.000 ns_per_unit_max=125.000 tsc_per_unit_p50=312.500 tsc_per_unit_min=312.500 '
                'tsc_per_unit_max=312.500 check=0x2 errors=0 calib_units=15 check_kind=value')), serial, 'synthetic')
        with self.assertRaisesRegex(ValueError, r'hv run: row tsc_cross_lp_monotonic \(index 13\) failed: 2 clock '
                                                r'fault\(s\) in its timed batches \(check=0x2\); errors=3'):
            results.validate(self.edited(hv, add_row(
                'HVBENCH v=1 workload=tsc_cross_lp_monotonic index=13 unit=roundtrip ratio=1 batches=3 batch_units=8 '
                'units=24 capped=0 qpc_ticks=30 qpc_hz=10000000 qpc_ns=3000 tsc_cycles=7500 ns_per_unit_p50=125.000 '
                'ns_per_unit_min=125.000 ns_per_unit_max=125.000 tsc_per_unit_p50=312.500 tsc_per_unit_min=312.500 '
                'tsc_per_unit_max=312.500 check=0x2 errors=3 calib_units=15 check_kind=clock')), serial, 'synthetic')


PROCESSOR_TABLE = (('ipi_wake_pingpong', 'roundtrip', 1), ('ipi_broadcast_flush', 'op', 1),
                   ('tlb_remote_protect', 'protect', 1), ('tlb_remote_decommit', 'decommit', 1),
                   ('vcpu_state_isolation', 'ms', 0))
CLEAN_STATE = ' state_checks=600 state_gpr=0 state_sse=0 state_x87=0 state_control=0 state_idle=0'


def rounds_text(max_ticks=25, late=0, result=None):
    """The late wake-up fields of ipi_wake_pingpong, whose 3000 invented rounds take 3 ms together."""
    return (f' round_max_ticks={max_ticks} round_max_ns={max_ticks * 100} round_bound_ns=1000000 rounds_late={late} '
            f'round_result={result or ("late" if late else "ok")}')


def with_processor_rows(text, tsc_per_tick, unsupported=(), rounds=rounds_text()):
    """@text, an invented cohort log, with the five rows behind its table; those named are unsupported."""
    table, lines = len(synthetic_hvbench.COHORT_WORKLOADS), ''
    helpers = int(re.search(r' cpus=(\d+) ', text)[1]) - 1
    protect = (f' protect_takes=1500 protect_helpers={helpers} protect_faults={1500 * helpers} protect_failed=0 '
               'protect_unseen=0 protect_late_writes=0 protect_same_processor=0')
    for n, (name, unit, ratio) in enumerate(PROCESSOR_TABLE):
        head = f'HVBENCH v=1 workload={name} index={table + n} unit={unit} ratio={ratio} '
        if name in unsupported:
            lines += head + 'status=unsupported reason=one_processor\n'
            continue
        batches, units = (1, 3000) if ratio == 0 else (3, 1000)
        ticks = units * batches * (10_000 if ratio == 0 else 10)
        ns, tsc = ticks * 100 / units / batches, ticks * tsc_per_tick / units / batches
        lines += (head + f'batches={batches} batch_units={units} units={units * batches} capped=0 qpc_ticks={ticks} '
                  f'qpc_hz=10000000 qpc_ns={ticks * 100} tsc_cycles={ticks * tsc_per_tick} '
                  + ''.join(f'{k}_per_unit_{s}={v:.3f} ' for k, v in (('ns', ns), ('tsc', tsc)) for s in ('p50', 'min', 'max'))
                  + 'check=0x0 errors=0 calib_units=0 check_kind=failed_units'
                  + {'vcpu_state_isolation': CLEAN_STATE, 'ipi_wake_pingpong': rounds,
                     'tlb_remote_protect': protect}.get(name, '') + '\n')
    text = text.replace(f' rows={table} ', f' rows={table + 5} ').replace(f' workloads={table} ', f' workloads={table + 5} ')
    return text.replace('HVBENCH_END', lines + 'HVBENCH_END')


def processor_pair(directory, hv=rounds_text(), nohv=rounds_text()):
    """[hv log, control, serial log] of an invented timing pass on two processors, with each arm's rounds."""
    texts, ticks = synthetic_hvbench.smp_texts(), synthetic_hvbench.GUEST_TSC_PER_TICK
    paths = []
    for name, text in (('hv', with_processor_rows(texts['timing_hv'], ticks['hv'], rounds=hv)),
                       ('nohv', with_processor_rows(texts['nohv'], ticks['nohv'], rounds=nohv)),
                       ('serial', texts['timing_serial'])):
        paths.append(Path(directory) / f'processors-{name}.txt')
        paths[-1].write_text(text, encoding='utf-8', newline='')
    return paths


class TestProcessorRows(unittest.TestCase):
    """The rows that need a second processor, added to today's invented records of a board with two."""
    ROWS, CLEAN, ROUNDS = PROCESSOR_TABLE, CLEAN_STATE, rounds_text()

    def setUp(self):
        self.tmp = TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)

    def validate(self, edit=lambda t: t, unsupported=(), cpus=2):
        """The timing pass with the five rows behind the table; those named are unsupported for one_processor."""
        texts = synthetic_hvbench.smp_texts()
        hv = with_processor_rows(texts['timing_hv'].replace(' cpus=2 ', f' cpus={cpus} '),
                                 synthetic_hvbench.GUEST_TSC_PER_TICK['hv'], unsupported)
        paths = [Path(self.tmp.name) / 'hv.txt', Path(self.tmp.name) / 'serial.txt']
        for path, text in zip(paths, (edit(hv), texts['timing_serial'])):
            path.write_text(text, encoding='utf-8', newline='')
        return results.validate(*paths, 'synthetic')['summary']

    def test_the_rows_are_measured_on_two_processors_and_unsupported_on_one(self):
        self.assertEqual(self.validate()['result'], 'VALID')
        names = [name for name, _, _ in self.ROWS]
        one = self.validate(unsupported=names, cpus=1)
        self.assertEqual({name: one['unsupported'][name] for name in names}, dict.fromkeys(names, 'one_processor'))
        for name in names:  # none of them can be skipped on two
            with self.subTest(name=name), self.assertRaisesRegex(
                    ValueError, rf'^hv run: {name} unsupported \(reason=one_processor\) on a run with 2 processors$'):
                self.validate(unsupported=[name])

    def command(self, *arguments):
        """hvbench_results.py: (its JSON, its stderr)."""
        out, err = io.StringIO(), io.StringIO()
        with mock.patch.object(sys, 'argv', ['hvbench_results.py', '--origin', 'synthetic', *map(str, arguments)]), \
                contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            results.main()
        return json.loads(out.getvalue()), err.getvalue()

    def test_late_wake_ups_reach_the_csv_and_one_line_per_arm(self):
        hv, nohv, serial = processor_pair(self.tmp.name, hv=rounds_text(12_000, 2))
        out = Path(self.tmp.name) / 'out'
        _, err = self.command('--hv-log', hv, '--serial', serial, '--nohv-log', nohv, '--out-dir', out)
        line = 'LATE ROUNDS timing-pass {}: {} of 3000 rounds of ipi_wake_pingpong above 1000000 ns, longest {} ns\n'
        self.assertEqual(err, line.format('hv', 2, 1_200_000) + line.format('nohv', 0, 2500))
        self.assertEqual(self.command('--hv-log', hv, '--serial', serial)[1], line.format('hv', 2, 1_200_000))
        columns = ('rounds', 'rounds_late', 'round_bound_ns', 'round_max_ns')
        with open(out / 'hvbench-workloads.timing-pass.csv', newline='', encoding='utf-8') as f:
            lines = list(csv.DictReader(f))
        cells = {(r['arm'], r['workload']): tuple(r[c] for c in columns) for r in lines}
        self.assertEqual(cells.pop(('hv', 'ipi_wake_pingpong')), ('3000', '2', '1000000', '1200000'))
        self.assertEqual(cells.pop(('nohv', 'ipi_wake_pingpong')), ('3000', '0', '1000000', '2500'))
        self.assertEqual(set(cells.values()), {('',) * 4})
        # one arm without the fields: empty cells there; no arm with them: the file and the output of before
        data = results.load(hv, nohv, serial, 'synthetic')
        row = next(w for w in data['nohv']['workloads'] if w['workload'] == 'ipi_wake_pingpong')
        for field in results.WAKE_FIELDS:
            del row[field]
        with mock.patch.object(results, 'wake_rounds', lambda run: None if run is data['nohv'] else {'units': 1}):
            cells = {r['arm']: tuple(r[c] for c in columns) for r in results.workload_rows(data)
                     if r['workload'] == 'ipi_wake_pingpong'}
        self.assertEqual(cells, {'hv': (3000, 2, 1_000_000, 1_200_000), 'nohv': ('',) * 4})
        # one vCPU against a larger control: only the control has the row
        ticks, names = synthetic_hvbench.GUEST_TSC_PER_TICK, [name for name, _, _ in self.ROWS]
        for path, source, arm, unsupported in ((hv, COHORT_TIMING[0][0], 'hv', names), (nohv, COHORT_NOHV[0], 'nohv', ())):
            path.write_text(with_processor_rows(Path(source).read_text(encoding='utf-8'), ticks[arm], unsupported),
                            encoding='utf-8', newline='')
        one = results.workload_rows(results.load(hv, nohv, COHORT_TIMING[0][1], 'synthetic'))
        self.assertEqual({r['arm']: tuple(r[c] for c in columns) for r in one if r['workload'] == 'ipi_wake_pingpong'},
                         {'hv': ('',) * 4, 'nohv': (3000, 0, 1_000_000, 2500)})
        older = results.load_cohort(COHORT_TIMING, COHORT_NOHV, 'synthetic')
        self.assertFalse(set(columns) & set(results.workload_rows(older)[0]))
        self.assertEqual(self.command('--hv-log', COHORT_TIMING[0][0], '--serial', COHORT_TIMING[0][1])[1], '')

    def test_the_runs_of_an_arm_are_added_up(self):
        run = lambda units, late, longest: dict(units=units, rounds_late=late, round_bound_ns=1_000_000, round_max_ns=longest)
        self.assertEqual(results.wake_totals([run(3000, 2, 1_200_000), None, run(500, 1, 9_000_000), run(1, 0, 5)]),
                         run(3501, 3, 9_000_000))
        self.assertIsNone(results.wake_totals([None, None]))
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            results.print_wake_rounds('timing-pass', {'hv': [run(3000, 0, 5)], 'nohv': [None]})
        self.assertIn('LATE ROUNDS timing-pass nohv: not recorded\n', err.getvalue())

    def test_late_wake_ups_are_reported_and_must_agree_with_the_longest_round(self):
        late = lambda max_ticks, count, result='late': lambda t: t.replace(self.ROUNDS, rounds_text(max_ticks, count, result))
        self.assertEqual(self.validate()['wake_rounds']['round_result'], 'ok')
        summary = self.validate(late(10_001, 2))
        self.assertEqual((summary['result'], summary['wake_rounds']['rounds_late'], summary['wake_rounds']['round_max_ns'],
                          summary['wake_rounds']['units']), ('VALID', 2, 1_000_100, 3000))
        self.assertEqual(self.validate(late(10_000, 0, 'ok'))['wake_rounds']['rounds_late'], 0)  # at the bound
        for wrong in (late(10_001, 0), late(10_000, 1), late(10_001, 3001), late(10_001, 2, 'ok'), late(30_001, 2),
                      late(3, 0, 'ok')):  # shorter than the mean round
            with self.assertRaisesRegex(ValueError, 'longest round, late rounds and result do not agree$'):
                self.validate(wrong)
        with self.assertRaisesRegex(ValueError, 'missing rounds_late$'):
            self.validate(lambda t: t.replace(' rounds_late=0', ''))

    def test_a_taking_that_the_helper_did_not_feel_is_no_result(self):
        for old, new, shown in ((' protect_faults=1500 ', ' protect_faults=0 ', '0 fault(s) of 1 helper(s) for 1500 taking(s)'),
                                (' protect_faults=1500 ', ' protect_faults=1499 ', '1499 fault(s) of 1 helper(s) for 1500'),
                                (' protect_takes=1500 ', ' protect_takes=0 ', '1500 fault(s) of 1 helper(s) for 0 taking(s)'),
                                (' protect_helpers=1 protect_faults=1500 ', ' protect_helpers=0 protect_faults=0 ',
                                 '0 fault(s) of 0 helper(s) for 1500 taking(s)'),
                                (' protect_takes=1500 protect_helpers=1 protect_faults=1500 ',
                                 ' protect_takes=1 protect_helpers=1 protect_faults=1 ', '1 fault(s) of 1 helper(s) for 1 taking(s)')):
            with self.subTest(new=new), self.assertRaisesRegex(
                    ValueError, rf'tlb_remote_protect shows {re.escape(shown)}.* in 3000 units on 2 processors$'):
                self.validate(lambda t: t.replace(old, new))
        with self.assertRaisesRegex(ValueError, 'tlb_remote_protect faults add up to 3, check is 0$'):
            self.validate(lambda t: t.replace(' protect_same_processor=0', ' protect_same_processor=3'))
        bad = lambda t: re.sub(r'(workload=tlb_remote_protect .*) check=0x0 errors=0 (.*) protect_same_processor=0',
                               r'\1 check=0x3 errors=3 \2 protect_same_processor=3', t)
        with self.assertRaisesRegex(ValueError, r'hv run: row tlb_remote_protect \(index 15\) failed: 3 failed unit\(s\) in its '
                                                r'timed batches \(check=0x3\) \[failed 0, unseen 0, late writes 0, same processor 3\]'):
            self.validate(bad)
        with self.assertRaisesRegex(ValueError, 'missing protect_unseen$'):
            self.validate(lambda t: t.replace(' protect_unseen=0', ''))
        # the logs of trials 320 and 321 have none of the fields and stay readable
        self.assertEqual(self.validate(lambda t: re.sub(r' protect_\w+=\d+', '', t))['result'], 'VALID')

    def test_the_proof_of_the_takings_reaches_the_csv(self):
        columns = ('protect_takes', 'protect_helpers', 'protect_faults')
        paths = processor_pair(self.tmp.name)
        cells = {(r['arm'], r['workload']): tuple(r[c] for c in columns)
                 for r in results.workload_rows(results.load(*paths, 'synthetic'))}
        for arm in ('hv', 'nohv'):
            self.assertEqual(cells.pop((arm, 'tlb_remote_protect')), (1500, 1, 1500))
        self.assertEqual(set(cells.values()), {('',) * 3})
        for path in paths[:2]:  # an earlier program: the columns of before
            path.write_text(re.sub(r' protect_\w+=\d+', '', path.read_text(encoding='utf-8')), encoding='utf-8', newline='')
        self.assertFalse(set(columns) & set(results.workload_rows(results.load(*paths, 'synthetic'))[0]))

    def test_a_register_that_came_back_wrong_fails_the_run_by_its_kind(self):
        bad = lambda t: re.sub(r'(workload=vcpu_state_isolation .*) check=0x0 errors=0 (.*) state_sse=0 ',
                               r'\1 check=0x2 errors=2 \2 state_sse=2 ', t)
        with self.assertRaisesRegex(ValueError, r'hv run: row vcpu_state_isolation \(index 17\) failed: 2 failed unit\(s\) in '
                                                r'its timed batches \(check=0x2\) \[gpr 0, sse 2, x87 0, control 0, idle 0\]'):
            self.validate(bad)
        with self.assertRaisesRegex(ValueError, 'vcpu_state_isolation faults add up to 1, check is 0$'):
            self.validate(lambda t: t.replace(' state_x87=0 ', ' state_x87=1 '))
        with self.assertRaisesRegex(ValueError, r'vcpu_state_isolation made 1 comparison\(s\) on 2 processors$'):
            self.validate(lambda t: t.replace(' state_checks=600 ', ' state_checks=1 '))
        with self.assertRaisesRegex(ValueError, 'missing state_idle$'):
            self.validate(lambda t: t.replace(' state_idle=0', ''))


class TestImagesAndProof(unittest.TestCase):
    """What the two passes, the runs of a cohort and the two arms must have in common."""

    def setUp(self):
        self.tmp = TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.count = 0
        one = dict(hv=COHORT_HV[0][0], serial=COHORT_HV[0][1], timing_hv=COHORT_TIMING[0][0],
                   timing_serial=COHORT_TIMING[0][1], nohv=COHORT_NOHV[0])
        self.one = {name: Path(path).read_text(encoding='utf-8') for name, path in one.items()}

    def path(self, text):
        self.count += 1
        path = Path(self.tmp.name) / f'{self.count}.txt'
        path.write_text(text, encoding='utf-8', newline='')
        return path

    def pair(self, texts, **edits):
        """Both passes with their control through the tools; @edits: name -> function of its text."""
        path = {}
        for name, text in texts.items():
            edited = edits.get(name, lambda t: t)(text)
            self.assertTrue(name not in edits or edited != text, f'the edit of {name} changed nothing')
            path[name] = self.path(edited)
        profile = results.load(path['hv'], path['nohv'], path['serial'], 'synthetic')
        timing = results.load(path['timing_hv'], path['nohv'], path['timing_serial'], 'synthetic')
        results.check_passes(profile, timing)

    @staticmethod
    def field(name, value):
        return lambda t: re.sub(rf'(HV:CFG:.*:{name}=)[0-9A-F]+', rf'\g<1>{value:016X}', t)

    @staticmethod
    def without_proof(text):
        text = re.sub(r' (clock_proof|lfence_serializing|tsc_invariant)=\S+', '', text)
        text = re.sub(r' clock_(backward|early|late|stalled)=\d+', '', text)
        return re.sub(r' (clock_reads|qpc_backward|tsc_backward|run_tsc_outer)=\d+', '', text)

    def test_the_passes_differ_in_the_exit_profile_alone(self):
        for texts in (self.one, synthetic_hvbench.smp_texts()):
            self.pair(texts)
            for name, value, other in (('serial', 0x180, '0x180 and 0x0'), ('timing_serial', 0x100, '0x80 and 0x100'),
                                       ('timing_serial', 0x7f, '0x80 and 0x7f')):
                with self.assertRaisesRegex(ValueError, f'^images differ in MASK of the HV:CFG: line: {other}$'):
                    self.pair(texts, **{name: self.field('MASK', value)})
        # the images of the earlier records: every component on in both, the profile in one
        debug = lambda mask: lambda t: self.field('MASK', mask)(self.field('DEF', 0xff)(self.field('DEBUG', 1)(t)))
        self.pair(self.one, serial=debug(0xff), timing_serial=debug(0x7f))
        with self.assertRaisesRegex(ValueError, '^images differ in OPT of the HV:CFG: line: 0x2 and 0x1$'):
            self.pair(self.one, timing_serial=self.field('OPT', 1))
        drop = lambda t: re.sub('HV:CFG:.*\n', '', t)
        with self.assertRaisesRegex(ValueError, '^one serial log has an HV:CFG: line, the other has none$'):
            self.pair(self.one, timing_serial=drop)
        self.pair(self.one, serial=drop, timing_serial=drop)  # images older than the line
        gone = lambda t: re.sub(r'(HV:CFG:.*):FIX=[0-9A-F]+', r'\1', t)
        with self.assertRaisesRegex(ValueError, '^images differ in FIX of the HV:CFG: line: 0x0 and absent$'):
            self.pair(self.one, timing_serial=gone)

    def test_the_runs_of_a_cohort_have_one_configuration(self):
        serials = [Path(serial).read_text(encoding='utf-8') for _, serial in COHORT_HV]
        for mask in (0x180, 0):  # within an arm the profile bit has to agree as well
            pairs = [(hv, self.path(self.field('MASK', mask)(text) if n == 1 else text))
                     for n, ((hv, _), text) in enumerate(zip(COHORT_HV, serials))]
            with self.assertRaisesRegex(ValueError, f'^images differ in MASK of the HV:CFG: line: 0x80 and {mask:#x}$'):
                results.load_cohort(pairs, COHORT_NOHV, 'synthetic')

    def test_the_image_fits_the_processors(self):
        smp = synthetic_hvbench.smp_texts()
        with self.assertRaisesRegex(ValueError, r'^the run header counts 2 processors, the image was built for one vCPU '
                                                r'\(SMP=0\)$'):
            self.pair(smp, serial=self.field('SMP', 0))
        # Windows that found one processor on a board for several is not the documented one-vCPU case
        two = dict(serial=self.field('SMP', 2), timing_serial=self.field('SMP', 2))
        with self.assertRaisesRegex(ValueError, '^the hv run has 1 processors, its control 4: an image built for several '
                                                'vCPUs needs a control with as many$'):
            self.pair(self.one, **two)
        self.pair(self.one, nohv=lambda t: t.replace(' cpus=4 ', ' cpus=1 '), **two)
        self.pair(self.one)  # one vCPU against the larger control of the kept pairs

    def test_both_arms_have_a_clock_proof_or_neither(self):
        with self.assertRaisesRegex(ValueError, '^one arm has a clock proof, the other has none'):
            self.pair(self.one, nohv=self.without_proof)
        hv, nohv, serial = (self.path(edit(self.one[name])) for name, edit in (
            ('timing_hv', self.without_proof), ('nohv', self.without_proof), ('timing_serial', lambda t: t)))
        results.load(hv, nohv, serial, 'synthetic')  # logs from before the proof
        with self.assertRaisesRegex(ValueError, '^nohv runs differ in clock_proof: 1 and None$'):  # the second control
            results.load_cohort(COHORT_TIMING, [COHORT_NOHV[0], self.path(self.without_proof(
                Path(COHORT_NOHV[1]).read_text(encoding='utf-8')))], 'synthetic')

    def test_the_cycles_of_the_serial_table_add_up(self):
        more = lambda t: re.sub(r'(HV:XPROF:K=0000000000000072:N=[0-9A-F]+:C=)([0-9A-F]+)',
                                lambda m: f'{m[1]}{int(m[2], 16) * 10:016X}', t)
        for texts in (self.one, synthetic_hvbench.smp_texts()):
            with self.assertRaisesRegex(ValueError, r'the cycles of the K rows and OVF add up to \d+, HOST is \d+ and BACK is zero$'):
                self.pair(texts, serial=more)
        with self.assertRaisesRegex(ValueError, r'window cpuid_leaf0: row cycles differ from host_cycles$'):
            self.pair(self.one, hv=lambda t: re.sub(r'(HVBENCH_XEXIT v=1 workload=cpuid_leaf0 .* cycles=)(\d+)',
                                                    lambda m: f'{m[1]}{int(m[2]) + 1}', t))

    def test_an_end_line_without_the_tsc_rate_is_refused_by_name(self):
        with self.assertRaisesRegex(ValueError, 'missing tsc_hz_est$'):
            self.pair(self.one, hv=lambda t: re.sub(r' tsc_hz_est=\S+', '', t))


class TestStartedRows(unittest.TestCase):
    """HVBENCH_ROW: the program names each row before it starts."""

    def setUp(self):
        text = COHORT_TIMING[0][0].read_text(encoding='utf-8')
        self.old, self.text = text, re.sub(r'(?m)^(?=HVBENCH v=1 workload=(\S+) index=(\d+) )',
                                           r'HVBENCH_ROW v=1 workload=\1 index=\2\n', text)

    def test_a_log_cut_short_names_the_row_it_stops_in(self):
        self.assertEqual(len(results.parse_log(self.text)[0]['started']), len(synthetic_hvbench.COHORT_WORKLOADS))
        cut = self.text[:self.text.index('HVBENCH v=1 workload=yield_sleep0 ')]
        with self.assertRaisesRegex(ValueError, r'no HVBENCH_END \(truncated log\); the last row started is yield_sleep0 '
                                                r'\(index 8\)$'):
            results.parse_log(cut)
        with self.assertRaisesRegex(ValueError, r'inside an unfinished run; the last row started is yield_sleep0 \(index 8\)$'):
            results.parse_log(cut + self.text)
        with self.assertRaisesRegex(ValueError, r'run ends inside a row; the last row started is yield_sleep0 \(index 8\)$'):
            results.parse_log(cut + self.text[self.text.index('HVBENCH_END'):])
        with self.assertRaisesRegex(ValueError, r'\(truncated log\)$'):
            results.parse_log(self.old[:self.old.index('HVBENCH_END')])

    def test_a_row_belongs_to_the_line_that_named_it(self):
        named = 'HVBENCH_ROW v=1 workload=yield_sleep0 index=8\n'
        for text in (self.text.replace(named, ''), self.text.replace(named, named.replace('=8', '=9'))):
            with self.assertRaisesRegex(ValueError, 'row yield_sleep0 without its own HVBENCH_ROW line$'):
                results.parse_log(text)


class TestBatchLength(unittest.TestCase):
    """A long batch without a clock interrupt (journal trial 306) needs an image with the forced exit."""

    def setUp(self):
        self.tmp = TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)

    def validate(self, hv=lambda t: t, serial=lambda t: t):
        paths = []
        for path, edit in zip(COHORT_TIMING[0], (hv, serial)):
            paths.append(Path(self.tmp.name) / path.name)
            paths[-1].write_text(edit(path.read_text(encoding='utf-8')), encoding='utf-8', newline='')
        return results.validate(*paths, 'synthetic')['summary']['result']

    @staticmethod
    def forced(text):
        return text.replace(f':MASK={0:016X}', f':MASK={0x100:016X}')

    @staticmethod
    def target(ms):
        return lambda text: text.replace(' target_ms=40 ', f' target_ms={ms} ')

    @staticmethod
    def longer(field, ms):
        """The longest batch of yield_sleep0 by one clock, set to @ms (20,000 units a batch)."""
        per_unit = ms * 1e6 / 20_000 * (1 if field == 'ns' else synthetic_hvbench.GUEST_TSC_PER_TICK['hv'] / 100)
        return lambda text: re.sub(rf'(workload=yield_sleep0 .*{field}_per_unit_max=)[0-9.]+',
                                   lambda m: f'{m[1]}{per_unit:.3f}', text)

    def test_the_target_is_limited_without_the_word(self):
        self.assertEqual(self.validate(self.target(500)), 'VALID')
        with self.assertRaisesRegex(ValueError, r'^hv run: --target-ms 501 is above 500 on an image without the forced exit'):
            self.validate(self.target(501))
        self.assertEqual(self.validate(self.target(2000), self.forced), 'VALID')
        # an image that prints no configuration line does not show the word
        with self.assertRaisesRegex(ValueError, '--target-ms 2000 is above 500'):
            self.validate(self.target(2000), lambda t: re.sub('HV:CFG:.*\n', '', t))
        # the profile bit of a bench image is not that word
        with self.assertRaisesRegex(ValueError, '--target-ms 2000 is above 500'):
            self.validate(self.target(2000), lambda t: t.replace(f':MASK={0:016X}', f':MASK={0x80:016X}'))

    def test_a_long_batch_is_refused_by_either_clock(self):
        long = self.longer('tsc', 1001)
        with self.assertRaisesRegex(ValueError, r'^hv run: row yield_sleep0 \(index 8\): a batch lasted 1001 ms, above '
                                                r'1000 ms on an image without the forced exit$'):
            self.validate(long)
        self.assertEqual(self.validate(self.longer('tsc', 999)), 'VALID')
        self.assertEqual(self.validate(long, self.forced), 'VALID')
        run = results.select_run(results.parse_log(COHORT_TIMING[0][0].read_text(encoding='utf-8')), 'hv')
        next(w for w in run['workloads'] if w['workload'] == 'yield_sleep0')['ns_per_unit_max'] = 1001e6 / 20_000
        with self.assertRaisesRegex(ValueError, 'a batch lasted 1001 ms'):
            results.check_batch_length(run, dict(config_lines=[]))

    def test_the_control_may_run_long_batches(self):
        run = results.select_run(results.parse_log(self.target(2000)(COHORT_NOHV[0].read_text(encoding='utf-8'))), 'nohv')
        results.check_run(run, 'nohv')


class TestSeveralVcpus(unittest.TestCase):
    """A board with two vCPUs: profile layout 4 (synthetic_hvbench.smp_texts)."""

    def setUp(self):
        self.tmp = TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.texts = synthetic_hvbench.smp_texts()

    def files(self, *names, **edits):
        paths = []
        for name in names:
            path = Path(self.tmp.name) / f'{name}.txt'
            path.write_text(edits.get(name, lambda t: t)(self.texts[name]), encoding='utf-8', newline='')
            paths.append(path)
        return paths

    def refused(self, message, **edits):
        with self.assertRaisesRegex(ValueError, message):
            results.validate(*self.files('hv', 'serial', **edits), 'synthetic')

    def test_the_profile_is_accepted_and_added_up_over_the_vcpus(self):
        summary = results.validate(*self.files('hv', 'serial'), 'synthetic')['summary']
        self.assertEqual((summary['result'], summary['pass_kind']), ('VALID', 'profile-pass'))
        end = summary['end_dump']
        self.assertEqual((end['vcpus'], end['lock_cycles'], end['aborted_entries']), (2, 1600, 3))
        self.assertEqual(end['host_cycles'] + end['guest_cycles'] + end['lock_cycles'] + end['serial_cycles'],
                         end['elapsed_sum'])
        hv, serial, nohv = self.files('hv', 'serial', 'nohv')
        data = results.load(hv, nohv, serial, 'synthetic')
        results.write_outputs(data, self.tmp.name)
        # an aborted entry is no exit: one exit per CPUID, as on a board with one vCPU
        rows = {r['workload']: r for r in results.ratio_rows(data)}
        self.assertEqual(rows['cpuid_leaf0']['exits_per_unit'], 1.0)
        with open(Path(self.tmp.name) / 'hvbench-exit-profile.csv', newline='', encoding='utf-8') as f:
            window = {r['exitcode']: r for r in csv.DictReader(f)
                      if (r['workload'], r['window']) == ('cpuid_leaf0', 'delta')}
        self.assertEqual({k: (r['exit_name'], r['count'], r['cycles']) for k, r in window.items()},
                         {'0x72': ('CPUID', '6000', '54000000'), '0xf0000000': ('ENTRY_ABORTED', '3', '2100'),
                          'lock': ('#VMEXIT to board lock', '6003', '1600')})
        with open(Path(self.tmp.name) / 'hvbench-vcpus.csv', newline='', encoding='utf-8') as f:
            shares = [r for r in csv.DictReader(f) if (r['workload'], r['window']) == ('cpuid_leaf0', 'delta')]
        self.assertEqual([(r['vcpu'], r['exits'], r['lock_cycles']) for r in shares],
                         [('0', '4500', '900'), ('1', '1500', '700')])

    def test_one_vcpu_writes_no_vcpu_file(self):
        hv, serial = COHORT_HV[0]
        results.write_outputs(results.load(hv, COHORT_NOHV[0], serial, 'synthetic'), self.tmp.name)
        self.assertFalse((Path(self.tmp.name) / 'hvbench-vcpus.csv').exists())

    def test_the_vcpu_lines_must_add_up_to_their_window(self):
        def more(field):
            return lambda t: re.sub(rf'(HVBENCH_XVCPU v=1 workload=cpuid_leaf0 .* vcpu=1 .*{field}=)(\d+)',
                                    lambda m: f'{m[1]}{int(m[2]) + 1}', t)
        for field, total in (('exits', 'sum_counts'), ('host_cycles', 'host_cycles'), ('guest_cycles', 'guest_cycles'),
                             ('lock_cycles', 'lock_cycles'), ('tsc_elapsed', 'elapsed_sum'),
                             ('tsc_backward', 'tsc_backward')):
            with self.subTest(field=field):
                self.refused(rf'^window cpuid_leaf0: the vCPU lines add up to {field} \d+, the window has {total} \d+$',
                             hv=more(field))
        # cycles moved from one vCPU to the other: every sum holds, one vCPU books more than its own span
        def moved(text):
            for vcpu, by in ((0, -50_000), (1, 50_000)):
                text = re.sub(rf'(HVBENCH_XVCPU v=1 workload=cpuid_leaf0 .* vcpu={vcpu} .*guest_cycles=)(\d+)',
                              lambda m, by=by: f'{m[1]}{int(m[2]) + by}', text)
            return text
        self.refused(r'^window cpuid_leaf0: vCPU 1 books \d+ cycles in \d+$', hv=moved)

    def test_a_window_of_several_vcpus_must_be_whole(self):
        drop = lambda pattern: lambda t: re.sub(pattern, '', t, count=1)
        self.refused('window __at_start__ announces 2 vCPU lines, has 1$',
                     hv=drop(r'HVBENCH_XVCPU v=1 workload=__at_start__ window=total vcpu=1 .*\n'))
        self.refused('vCPU lines are not 0, 1, ...$',
                     hv=drop(r'HVBENCH_XVCPU v=1 workload=__at_start__ window=total vcpu=0 .*\n'))
        self.refused('missing lock_cycles$', hv=drop(r' lock_cycles=\d+(?= elapsed_sum)'))
        # the lock cycles are part of the sum
        lock = lambda t: re.sub(r'(workload=cpuid_leaf0 .*) lock_cycles=1600 ', r'\1 lock_cycles=1601 ', t)
        self.refused('window cpuid_leaf0: the vCPU lines add up to lock_cycles 1600', hv=lock)
        # one more elapsed cycle in the window and in a vCPU line: they agree, the parts leave a gap
        longer = lambda t: re.sub(r'(workload=cpuid_leaf0 .*(?: elapsed_sum=| vcpu=1 .* tsc_elapsed=))(\d+)',
                                  lambda m: f'{m[1]}{int(m[2]) + 1}', t)
        self.refused('window cpuid_leaf0: tiling flag contradicts its numbers$', hv=longer)

    def test_the_dump_of_several_vcpus_must_account_for_its_exits_and_ticks(self):
        begin = 'HV:XPROF:BEGIN:V=0000000000000004'
        self.refused('HOST \\+ GUEST \\+ LOCK \\+ SERIAL \\+ FAST cycles differ from ELAPSED',
                     serial=lambda t: t.replace(f':LOCK={1600:016X}', f':LOCK={1601:016X}'))
        self.refused('unsupported layout', serial=lambda t: t.replace(begin, 'HV:XPROF:BEGIN:V=0000000000000002'))
        self.refused('unsupported layout', serial=lambda t: re.sub(':VCPUS=[^\r\n]*', '', t))
        self.refused('unsupported layout', serial=lambda t: t.replace(begin, 'HV:XPROF:BEGIN:V=0000000000000003'))
        self.refused('VCPU line outside its place', serial=lambda t: t.replace(
            'HV:XPROF:END', 'HV:XPROF:VCPU:' + ':'.join(f'{k}={0:016X}' for k in (
                'ID', 'EXITS', 'HOST', 'GUEST', 'LOCK', 'TSC', 'BACK')) + '\r\nHV:XPROF:END'))
        self.refused('the serial end dump is of 3 vCPU', serial=lambda t: t.replace(
            f':VCPUS={2:016X}', f':VCPUS={3:016X}'))

    def test_a_stop_dump_is_read_and_its_numbers_are_not_compared(self):
        # printed while another processor may still run: here its SUM and ELAPSED disagree with its rows
        zero = ':'.join(f'{k}={0:016X}' for k in ('EXITS', 'HOST', 'GUEST', 'LOCK', 'TSC', 'BACK'))
        vcpu = lambda k: f'HV:XPROF:VCPU:ID={k:016X}:{zero}\r\n'
        text = self.texts['serial']
        stop = text[text.index('HV:XPROF:BEGIN'):text.index('\n', text.index('HV:XPROF:END')) + 1]
        stop = stop.replace(':MARK=0048564245454E44:', ':MARK=0000000053544F50:').replace(
            f':LOCK={1600:016X}', f':LOCK={1:016X}')
        whole = stop.replace('HV:XPROF:END', vcpu(0) + vcpu(1) + 'HV:XPROF:END')
        self.assertEqual([d['mark'] for d in results.parse_serial(text + whole)['dumps']],
                         [results.END_MARK, results.STOP_MARK])
        with self.assertRaisesRegex(ValueError, r'1 VCPU lines in a dump of 2 vCPU\(s\)$'):
            results.parse_serial(text + stop.replace('HV:XPROF:END', vcpu(0) + 'HV:XPROF:END'))
        with self.assertRaisesRegex(ValueError, 'VCPU line outside its place'):
            results.parse_serial(text + stop.replace('HV:XPROF:END', vcpu(1) + 'HV:XPROF:END'))

    def test_the_guest_uses_every_vcpu_of_its_board(self):
        self.refused(r'^window __at_start__ is of 2 vCPU\(s\), the run header counts 1 processor\(s\)$',
                     hv=lambda t: t.replace(' cpus=2 ', ' cpus=1 '))
        hv, serial = COHORT_HV[0]
        two = Path(self.tmp.name) / 'two.txt'
        two.write_text(Path(hv).read_text(encoding='utf-8').replace(' cpus=1 ', ' cpus=2 '), encoding='utf-8', newline='')
        board = Path(self.tmp.name) / 'board.txt'
        board.write_text(re.sub(':SMP=0{16}', f':SMP={2:016X}', Path(serial).read_text(encoding='utf-8')),
                         encoding='utf-8', newline='')
        with self.assertRaisesRegex(ValueError, r'^window __at_start__ is of 1 vCPU\(s\), the run header counts 2 '):
            results.validate(two, board, 'synthetic')

    def test_aborted_entries_belong_to_a_board_with_several_vcpus(self):
        hv, serial = (Path(p).read_text(encoding='utf-8') for p in COHORT_HV[0])
        extra = re.sub(r'(HV:XPROF:OVF:)', f'HV:XPROF:K={0xF0000000:016X}:N={1:016X}:C={0:016X}\r\n' + r'\1', serial)
        extra = re.sub('END:ROWS=([0-9A-F]+)', lambda m: f'END:ROWS={int(m[1], 16) + 1:016X}', extra)
        with self.assertRaisesRegex(ValueError, 'aborted entries on a board with one vCPU'):
            results.parse_serial(extra)
        self.assertNotIn('vcpus', hv)
        window = results.select_run(results.parse_log(hv), 'hv')['windows'][0]
        results.check_window(window)
        with self.assertRaisesRegex(ValueError, '^window __at_start__: aborted entries on a board with one vCPU$'):
            results.check_window(dict(window, exits=window['exits'] + [dict(exitcode=results.ABORTED, count=1, cycles=0)]))

    def test_a_guest_with_several_vcpus_needs_a_control_with_as_many(self):
        hv, serial, nohv = self.files('timing_hv', 'timing_serial', 'nohv')
        two = results.load(hv, nohv, serial, 'synthetic')
        self.assertEqual(results.write_outputs(two, self.tmp.name)['arm_mismatch'], {'mem_mb': [2047, 4095]})
        nohv, = self.files('nohv', nohv=lambda t: t.replace(' cpus=2 ', ' cpus=4 '))
        with self.assertRaisesRegex(ValueError, '^the hv run has 2 processors, its control 4: a guest with several vCPUs '
                                                'needs a control with as many$'):
            results.load(hv, nohv, serial, 'synthetic')
        one = results.load(COHORT_TIMING[0][0], COHORT_NOHV[0], COHORT_TIMING[0][1], 'synthetic')
        self.assertEqual(results.arm_mismatch(one['hv'], one['nohv']), {'cpus': [1, 4], 'mem_mb': [2047, 4095]})
        near = dict(run=dict(cpus=2, mem_mb=2041)), dict(run=dict(cpus=2, mem_mb=2047))
        self.assertEqual(results.arm_mismatch(*near), {})


class TestInPlace(unittest.TestCase):
    """The image that takes the running machine over (synthetic_hvbench.in_place_texts)."""

    def load(self, **edits):
        """The pair through the tools; @edits: name -> function of its text."""
        with TemporaryDirectory() as folder:
            paths = {}
            for name, text in synthetic_hvbench.in_place_texts().items():
                edited = edits.get(name, lambda t: t)(text)
                self.assertTrue(name not in edits or edited != text, f'the edit of {name} changed nothing')
                paths[name] = Path(folder) / f'{name}.txt'
                paths[name].write_text(edited, encoding='utf-8', newline='')
            return results.load(paths['hv'], paths['nohv'], paths['serial'], 'synthetic')

    def refused(self, message, **edits):
        with self.assertRaisesRegex(ValueError, message):
            self.load(**edits)

    @staticmethod
    def without(pattern):
        return lambda t: re.sub(pattern, '', t, count=1)

    def test_several_processors_with_counts_that_fall(self):
        data = self.load()
        counts = [rax for rcx, _, rax in data['serial']['wire'] if rcx >> 58 == 32]
        self.assertLess(counts[-1], counts[-2])
        self.assertIn(counts[-1], counts[:-1])  # an earlier request had the answer that ends the run
        self.assertEqual((data['hv']['run']['cpus'], data['serial']['joined']), (4, {1, 2, 3}))
        # a processor that is started again is still one
        again = lambda t: re.sub(r'(HV:IP:JOIN:CPU=0{15}1:.*\r\n)', r'\1\1', t)
        self.assertEqual(self.load(serial=again)['serial']['joined'], {1, 2, 3})

    @staticmethod
    def on_the_board(text):
        return re.sub('HV:IP:.*\r\n', '', text)

    def test_a_capture_without_the_loader_s_first_lines(self):
        cut = lambda t: self.without('HV:IP:START:.*\r\n')(self.without('HV:CFG:.*\r\n')(t))
        serial = self.load(serial=cut)['serial']
        self.assertEqual((serial['config_lines'], serial['image_bytes']), ([], None))
        self.assertTrue(serial['in_place'])

    def test_the_same_counts_on_the_board_are_refused(self):
        self.refused('4 processors, the image was built for one vCPU', serial=self.on_the_board)

        def board(text):  # built for several vCPUs, and a final count that is above the first
            text = self.on_the_board(text).replace(f':SMP={0:016X}', f':SMP={2:016X}')
            return re.sub(rf'{1131:016X}(:CPL.*\r\nHV:WIRE:RCX=3000000000000001:)', rf'{30000:016X}\1', text)
        self.refused('^exit-count receipts do not increase$', serial=board,
                     hv=lambda t: t.replace('hv_exits_end=1131', 'hv_exits_end=30000'))

    def test_a_processor_that_did_not_enter(self):
        self.refused('^the run header counts 4 processors, 3 entered the guest in place$',
                     serial=self.without('HV:IP:JOIN:CPU=0{15}2:.*\r\n'))

    def test_a_control_of_another_size(self):
        one = dict(hv=lambda t: t.replace(' cpus=4 ', ' cpus=1 '), serial=lambda t: re.sub('HV:IP:JOIN:.*\r\n', '', t))
        self.refused('^the hv run has 1 processors, its control 4: an image built for several vCPUs', **one)
        self.load(nohv=one['hv'], **one)

    def test_a_stop(self):
        self.refused(r"stop markers: \['HV:IP:STOP=MAP LOCK'\]", serial=lambda t: t + 'HV:IP:STOP=MAP LOCK\r\n')
        self.refused(r"stop markers: \['HV:IP:RESET=FADT:", serial=lambda t: t + 'HV:IP:RESET=FADT:PORT=0000000000000CF9\r\n')

    def test_a_missing_receipt(self):
        self.refused('exit-count receipts between', serial=self.without('HV:WIRE:RCX=8000009.*\r\n'))
        self.refused('benchmark not complete on serial', serial=self.without(r'HV:WIRE:RCX=3000000000000001.*\r\n\Z'))
        self.refused('benchmark not complete on serial', hv=lambda t: t.replace('hv_exits_end=1131', 'hv_exits_end=1132'))

    def test_the_two_forms_are_not_pooled(self):
        place, board = (results.parse_serial(text) for text in (
            synthetic_hvbench.in_place_texts()['serial'],
            self.on_the_board(synthetic_hvbench.in_place_texts()['serial'])))
        results.check_images(place, place, passes=False)
        with self.assertRaisesRegex(ValueError, '^one image runs in place, the other on the emulated board$'):
            results.check_images(place, board, passes=False)

    def test_two_images_of_different_size_are_not_pooled(self):
        text = synthetic_hvbench.in_place_texts()['serial']
        one, other = (results.parse_serial(t) for t in (text, text.replace(f'BYTES={0x28000:016X}', f'BYTES={0x26000:016X}')))
        with self.assertRaisesRegex(ValueError, '^images differ in BYTES of the HV:IP:START: line: 0x28000 and 0x26000$'):
            results.check_images(one, other, passes=False)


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
        # The serial reference is truncated to whole ticks; the conversion is exact at the derived rate.
        self.assertEqual(rows['cpuid_leaf0']['host_ns_per_unit'], 9_000 * 1e9 / data['tsc_hz'])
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
        # another client of the same boot (a second HV:STOCK:RUN would be a second boot: refused by that name)
        client = synthetic_hvbench.logon_receipts(9_000_000).replace('HV:STOCK:RUN\r\n', '')
        self.refused('profile pass: no end receipt', serial=lambda t: truncated(t) + client)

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
        without_qpc = lambda t: '\n'.join(line for line in t.splitlines() if ' workload=qpc_read ' not in line)
        # a log that lost a line no longer accounts for the rows its END line counts: the gap is named ...
        self.refused('nohv run: row index 5 missing: the run ended after 8 workloads, its log holds 7$',
                     nohv=without_qpc)
        # ... and a complete run of fewer rows lacks a row the other arm holds
        self.refused(r'nohv run: row qpc_read \(index 5\) missing: the other arm holds it$',
                     nohv=lambda t: without_qpc(t).replace(' workloads=8 ', ' workloads=7 '))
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
        # an index for the only run of an arm is accepted when it names that run, and refused otherwise
        single = results.load(HV, NOHV, SERIAL, 'synthetic', hv_index=0, nohv_index=0)
        self.assertEqual([run['identity']['run_index'] for run in single['hv_runs'] + single['nohv_runs']], [0, 0])
        for index in (1, -1):
            with self.subTest(index=index):
                with self.assertRaisesRegex(ValueError, f'arm=nohv run index {index} out of range'):
                    results.load(HV, NOHV, SERIAL, 'synthetic', nohv_index=index)
                with self.assertRaisesRegex(ValueError, f'arm=hv run index {index} out of range'):
                    results.load(HV, NOHV, SERIAL, 'synthetic', hv_index=index)

    def test_a_serial_log_is_the_capture_of_one_boot_from_its_start(self):
        # two captures of the same boot's text in one file: every receipt is there twice and the first would be taken
        text = TIMING_SERIAL.read_text(encoding='utf-8')
        doubled = Path(self.tmp.name) / 'two-boots.txt'
        doubled.write_text(text + text, encoding='utf-8', newline='')
        with self.assertRaisesRegex(ValueError, 'serial log holds 2 HV:STOCK:RUN lines: more than one boot in one file'):
            results.validate(TIMING_HV, doubled, 'synthetic')
        self.refused('serial log holds 2 HV:STOCK:RUN lines', serial=lambda t: t + 'HV:STOCK:RUN\r\n')
        # a longer word is not that line: still the one boot
        self.assertEqual(load_edited(self.tmp.name, serial=lambda t: t + 'HV:STOCK:RUNS:2\r\n')['serial']['boots'], 1)
        # a capture that began after the line does not show which boot its receipts belong to
        late = lambda t: t.replace('HV:STOCK:RUN\n', '')
        self.refused('serial log holds no HV:STOCK:RUN line: the start of the boot is missing', serial=late)
        self.refused('serial log holds no HV:STOCK:RUN line', serial=lambda t: late(t) + 'HV:STOCK:RUNS:2\r\n')
        # the line is found anywhere in a line, like the receipts: a capture that prefixes each line is one boot
        prefixed = load_edited(self.tmp.name, serial=lambda t: ''.join(
            '[00:00:01] ' + line for line in t.splitlines(keepends=True)))
        self.assertEqual((prefixed['serial']['boots'], prefixed['profile']), (1, 'on'))
        # a boot that printed its configuration and stopped before HV:STOCK:RUN, then the boot that ran: one
        # HV:STOCK:RUN line, two boots
        hv, serial = COHORT_TIMING[0]
        ran, stopped = (synthetic_hvbench.config_line(profile).strip() for profile in ('off', 'on'))
        two = Path(self.tmp.name) / 'two-config.txt'
        two.write_text(serial.read_text(encoding='utf-8').replace(ran, stopped + '\n' + ran), encoding='utf-8', newline='')
        for refused in (lambda: results.validate(hv, two, 'synthetic'), lambda: results.serial_identity(two)):
            with self.assertRaisesRegex(ValueError, 'serial log holds 2 HV:CFG: lines: more than one boot in one file'):
                refused()
        self.assertEqual(results.serial_identity(serial)['config_lines'], [ran])  # the capture of the one boot

    def test_receipts_of_a_program_that_moves_between_vcpus_are_the_same_receipts(self):
        hv, serial = COHORT_TIMING[0]
        plain = Path(serial).read_text(encoding='utf-8')
        vcpu = itertools.cycle((0, 1, 1, 0, 1))
        moving = re.sub(r'(HV:WIRE:.*:CR3=[0-9A-F]{16})', lambda m: f'{m[1]}:V={next(vcpu):016X}', plain)
        self.assertGreater(moving.count(':V=0000000000000001\n'), 10)
        self.assertEqual(results.parse_serial(moving)['wire'], results.parse_serial(plain)['wire'])
        path = Path(self.tmp.name) / 'moving.txt'
        path.write_text(moving, encoding='utf-8', newline='')
        self.assertEqual(results.validate(hv, path, 'synthetic')['summary']['result'], 'VALID')

    def test_a_stop_of_a_board_with_several_vcpus_is_a_stop(self):
        hv, serial = COHORT_TIMING[0]
        path = Path(self.tmp.name) / 'stopped.txt'
        path.write_text(Path(serial).read_text(encoding='utf-8') +
                        'HV:SMP:STOP:SILENT=0000000000000001:MARK=0000000000000000\r\n', encoding='utf-8', newline='')
        with self.assertRaisesRegex(ValueError, r"serial log has stop markers: \['HV:SMP:STOP:SILENT="):
            results.validate(hv, path, 'synthetic')

    def test_a_run_that_ended_in_a_reset_or_a_power_off_is_refused(self):
        hv, serial = COHORT_TIMING[0]
        text = Path(serial).read_text(encoding='utf-8')
        path = Path(self.tmp.name) / 'ended.txt'
        for line in ('HV:STOCK:FIRMWARE:GUEST RESET CF9', 'HV:STOCK:RESET:HOW=CF9', 'HV:STOCK:POWEROFF',
                     'HV:STOCK:FAIL:MACHINE RESET'):
            with self.subTest(line=line):
                path.write_text(text + line + '\r\n', encoding='utf-8', newline='')
                with self.assertRaisesRegex(ValueError, re.escape(f"serial log has stop markers: ['{line}']")):
                    results.validate(hv, path, 'synthetic')
        # the boot option of the start, printed or missing, ends nothing
        for value in ('0000000000000003', 'NONE'):
            path.write_text(f'HV:STOCK:BOOTCURRENT={value}\r\n' + text, encoding='utf-8', newline='')
            self.assertEqual(results.validate(hv, path, 'synthetic')['summary']['result'], 'VALID')

    def test_two_tables_of_one_mark_in_a_serial_log_are_refused(self):
        def table(text, mark):
            start = text.index('HV:XPROF:BEGIN')
            end = text.index('\n', text.index('HV:XPROF:END')) + 1
            return text[start:end].replace(':MARK=0048564245454E44:', f':MARK={mark}:'), end
        # the end-of-benchmark table a second time, directly after the first
        self.refused('serial line [0-9]+: second table with MARK=0048564245454E44 in one serial log',
                     serial=lambda t: t[:table(t, '0048564245454E44')[1]] + table(t, '0048564245454E44')[0]
                     + t[table(t, '0048564245454E44')[1]:])
        # one table of another mark is that table; a second one of the same mark has no telling them apart
        other = lambda t: table(t, '0000000000001234')[0]
        once = load_edited(self.tmp.name, serial=lambda t: other(t) + t)
        self.assertEqual([d['mark'] for d in once['serial']['dumps']], [0x1234, results.END_MARK])
        self.refused('serial line [0-9]+: second table with MARK=0000000000001234', serial=lambda t: other(t) * 2 + t)
        # every earlier table counts, not only the one before: A, B, A
        between = lambda t: table(t, '0000000000005678')[0]
        self.refused('serial line [0-9]+: second table with MARK=0000000000001234',
                     serial=lambda t: other(t) + between(t) + other(t) + t)
        apart = load_edited(self.tmp.name, serial=lambda t: other(t) + between(t) + t)
        self.assertEqual([d['mark'] for d in apart['serial']['dumps']], [0x1234, 0x5678, results.END_MARK])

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
        for line in ('HV:NVME:FLUSHERROR:ST=0000000000000080', 'HV:NVME:FLUSHERROR:ST=0000000000000080:V=0000000000000001',
                     'HV:NVME:ERROR:W=1:LBA=0000000000001234:N=0000000000000008:ST=0000000000000281'):
            self.refused('disk commands that the drive failed', serial=lambda t: t + line + '\r\n')
        # A slow command and the flush counter say nothing is wrong.
        for line in ('HV:NVME:SLOW:W=1:LBA=0000000000001234:N=0000000000000008:MS=00000000000003E8',
                     'HV:NVME:FLUSH:N=0000000000000001:US=0000000000000010'):
            load_edited(self.tmp.name, serial=lambda t: t + line + '\r\n')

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
        self.assertRegex(err, 'REFUSED: cannot read an input or write an output: .*absent.log')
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

    @unittest.skipUnless(SIM_DIR, 'HVBENCH_SIM_DIR not set: the logs of the real program come from the '
                                  'simulator (lab/tests/hvbench_wire_test.c), built on Windows only')
    def test_output_of_the_real_program_parses(self):
        sim = Path(SIM_DIR)
        data = results.load(sim / 'hvbench-sim-hv.txt', sim / 'hvbench-sim-nohv.txt', sim / 'hvbench-sim-serial.txt',
                            'synthetic')
        self.assertEqual(data['profile'], 'on')
        timing = results.load(sim / 'hvbench-sim-hv-timing.txt', sim / 'hvbench-sim-nohv.txt',
                              sim / 'hvbench-sim-serial-timing.txt', 'synthetic')
        self.assertEqual(timing['profile'], 'off')
        unavailable = results.validate(sim / 'hvbench-sim-hv-unavailable.txt',
                                       sim / 'hvbench-sim-serial-unavailable.txt', 'synthetic')
        self.assertEqual(unavailable['summary']['hv_profile'], 'unavailable')
        self.assertTrue(all(w['check_kind'] in results.CHECK_KINDS for w in data['hv']['workloads']
                            if w['workload'] != 'wire_xprof_read'))
        proof = results.validate(sim / 'hvbench-sim-hv.txt', sim / 'hvbench-sim-serial.txt', 'synthetic')['summary']
        self.assertEqual(proof['clock_proof']['windows_compared'], proof['measured_rows'])
        self.assertEqual(proof['clock_proof']['rows_qpc_against_tsc']['rows'], proof['measured_rows'])
        self.assertEqual(timing['hv']['run']['clock_proof'], 1)
        # the same program on a board with two vCPUs; hvbench_wire_test.exe on one processor writes no such logs
        if (sim / 'hvbench-sim-hv-smp.txt').exists():
            # a helper thread that never came back: the run ended, and the refusal names the row and the reason
            with self.assertRaisesRegex(ValueError, r'^hv run: row context_switch_same_vp \(index 12\) failed: status=skipped '
                                                    r'.*, reason=helper_stuck$'):
                results.validate(sim / 'hvbench-sim-hv-stuck.txt', sim / 'hvbench-sim-serial-stuck.txt', 'synthetic')
            smp = results.load(sim / 'hvbench-sim-hv-smp.txt', sim / 'hvbench-sim-nohv.txt',
                               sim / 'hvbench-sim-serial-smp.txt', 'synthetic')
            self.assertEqual((smp['final_dump']['vcpus'], smp['hv']['run']['cpus']), (2, 2))
            self.assertLessEqual({'tsc_cross_lp_monotonic', 'ipi_wake_pingpong', 'ipi_broadcast_flush', 'tlb_remote_protect',
                                  'tlb_remote_decommit'}, {r['workload'] for r in results.ratio_rows(smp)})
            self.assertEqual({o['state'] for o in results.other_rows(smp) if o['workload'] == 'vcpu_state_isolation'},
                             {'measured'})
            timed = results.load(sim / 'hvbench-sim-hv-smp-timing.txt', sim / 'hvbench-sim-nohv.txt',
                                 sim / 'hvbench-sim-serial-smp-timing.txt', 'synthetic')
            results.check_passes(smp, timed)
        # The guest QPC lost 5 % of one timed cpuid_leaf0 batch while the TSC ran: the program's own checks
        # pass (no clock row, no window in a timing pass); the row's spans do not.
        lag = sim / 'hvbench-sim-hv-qpc-lag.txt'
        self.assertIn('HVBENCH_END v=1 result=PASS ', lag.read_text(encoding='utf-8'))
        with self.assertRaisesRegex(ValueError, r'^hv run: row cpuid_leaf0 \(index 1\): its QPC span is shorter than '
                                                r'its TSC span allows'):
            results.validate(lag, sim / 'hvbench-sim-serial-qpc-lag.txt', 'synthetic')
        # 200 ms between the run's first QPC read and its inner TSC read: within the outer TSC span, accepted;
        # bounded with the inner span instead, the same run's rows would be refused
        gap = sim / 'hvbench-sim-hv-run-gap.txt'
        self.assertEqual(results.validate(gap, sim / 'hvbench-sim-serial-run-gap.txt', 'synthetic')['summary']
                         ['result'], 'VALID')
        inner = Path(self.tmp.name) / 'run-gap-inner.txt'
        inner.write_text(re.sub(r'run_tsc_cycles=(\d+) run_tsc_outer=\d+', r'run_tsc_cycles=\1 run_tsc_outer=\1',
                                gap.read_text(encoding='utf-8')), encoding='utf-8', newline='')
        with self.assertRaisesRegex(ValueError, r'^hv run: row \w+ \(index \d+\): its QPC span is shorter than its '
                                                r'TSC span allows'):
            results.validate(inner, sim / 'hvbench-sim-serial-run-gap.txt', 'synthetic')
        # The real hvbench.c with a simulated clock fault, each ending result=FAIL: the refusal names it. The
        # simulator replaces the assembly loops and computes the backward count itself. The compare in
        # hvbench.asm executes in every real run; its backward branch is exercised only by a boot of the
        # firmware's clock-fault image (build word clock-fault, firmware/stock_clock_fault.h), and only in
        # the rdtsc_lfence loop (the image alters RDTSC; RDTSCP is not offered under the hypervisor). No test
        # or image feeds a backward sample to the rdtscp loop. QPC faults go through work_qpc's own C compare.
        for case, refusal in (
                ('tsc-back', r'hv run: row rdtsc_lfence \(index 6\) failed: 1 clock fault\(s\) in its timed batches '
                             r'\(check=0x1\) \[backward 1, early 0, late 0, stalled 0\]; errors=1 \(clock faults'),
                ('tsc-calibration', r'hv run: row rdtsc_lfence \(index 6\) failed: errors=1 \(clock faults, '
                                    r'calibration included\)$'),
                ('tsc-boundary', r'^hv run: harness clock chain: 0 QPC and 1 TSC read\(s\) below the previous harness '
                                 r'read of the same clock'),
                ('tsc-stall', r'hv run: row rdtsc_lfence \(index 6\) failed: 3 clock fault\(s\) in its timed batches '
                              r'\(check=0x3\) \[backward 0, early 0, late 0, stalled 3\]'),
                ('tsc-early', r'hv run: row rdtsc_lfence \(index 6\) failed: 1 clock fault\(s\) in its timed batches '
                              r'\(check=0x1\) \[backward 0, early 1, late 0, stalled 0\]'),
                ('tsc-late', r'hv run: row rdtsc_lfence \(index 6\) failed: 1 clock fault\(s\) in its timed batches '
                             r'\(check=0x1\) \[backward 0, early 0, late 1, stalled 0\]'),
                ('qpc-back', r'hv run: row qpc_read \(index 5\) failed: 1 clock fault\(s\) in its timed batches '
                             r'\(check=0x1\) \[backward 1, early 0, late 0, stalled 0\]'),
                ('qpc-stall', r'hv run: row qpc_read \(index 5\) failed: 1 clock fault\(s\) in its timed batches '
                              r'\(check=0x1\) \[backward 0, early 0, late 0, stalled 1\]'),
                ('cross-qpc', r'hv run: row tsc_cross_lp_monotonic \(index 28\) failed: \d+ clock fault\(s\)'),
                ('qpc-slow', r'^window cpuid_leaf0: guest QPC span of \d+ ticks is shorter than the hypervisor '
                             r'reference span .* the guest clock ran slower than the reference$'),
                ('cross', r'hv run: row tsc_cross_lp_monotonic \(index 28\) failed: \d+ clock fault\(s\)')):
            hv, serial = sim / f'hvbench-sim-hv-{case}.txt', sim / f'hvbench-sim-serial-{case}.txt'
            if case.startswith('cross') and not hv.exists():
                continue  # hvbench_wire_test.exe ran on one processor: no cross-processor case
            with self.subTest(case=case):
                self.assertIn('result=FAIL', hv.read_text(encoding='utf-8'))
                with self.assertRaisesRegex(ValueError, refusal):
                    results.validate(hv, serial, 'synthetic')


class TestRunIdentity(unittest.TestCase):
    """What names a run: worked by hand on bytes built here, not read back from the tool."""

    def setUp(self):
        self.tmp = TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.path = Path(self.tmp.name) / 'guest.log'
        # the fixture's control run without its banner, with the CR LF line ends hvbench writes
        self.run = NOHV.read_text(encoding='utf-8').split('\n', 1)[1].replace('\n', '\r\n').encode('utf-8')
        self.assertTrue(self.run.startswith(b'HVBENCH_RUN ') and self.run.endswith(b'\r\n'))
        self.assertIn(b'HVBENCH_END ', self.run.splitlines()[-1])

    def identity(self, raw, arm='nohv', index=None):
        self.path.write_bytes(raw)
        return results.run_identity(self.path, arm, index)

    def test_a_run_is_named_by_its_own_lines_and_not_by_the_file_that_grows(self):
        first, lines = self.run, self.run.count(b'\n')
        second = first.replace(b'uptime_ms=90000 ', b'uptime_ms=90123 ')  # the next boot appends its run
        self.assertNotEqual(first, second)
        raw = b'wrapper: logon\r\n' + first + b'wrapper: next boot\r\n' + second
        whole = hashlib.sha256(raw).hexdigest()
        self.assertEqual(self.identity(raw, index=0),
                         dict(arm='nohv', guest_log_sha256=whole, runs_in_log=2, run_index=0, first_line=2,
                              run_sha256=hashlib.sha256(first).hexdigest()))
        self.assertEqual(self.identity(raw, index=1),
                         dict(arm='nohv', guest_log_sha256=whole, runs_in_log=2, run_index=1, first_line=lines + 3,
                              run_sha256=hashlib.sha256(second).hexdigest()))
        # a third run is appended: the file's hash changes, the second run's own does not
        grown = self.identity(raw + first.replace(b'uptime_ms=90000 ', b'uptime_ms=95000 '), index=1)
        self.assertEqual((grown['run_sha256'], grown['runs_in_log'], grown['first_line']),
                         (hashlib.sha256(second).hexdigest(), 3, lines + 3))
        self.assertNotEqual(grown['guest_log_sha256'], whole)
        for refusal, index in (('2 runs of arm=nohv: choose one with an index', None), ('index 2 out of range', 2)):
            with self.assertRaisesRegex(ValueError, refusal):
                self.identity(raw, index=index)
        with self.assertRaisesRegex(ValueError, 'no arm=hv run in the log'):
            self.identity(raw, arm='hv')

    def test_the_run_bytes_are_the_stored_bytes_of_the_lines_the_parser_numbered(self):
        run = self.run
        digest = lambda raw: hashlib.sha256(raw).hexdigest()
        # a wrapper's line inside the run, with a byte that is not UTF-8, is hashed as stored
        inside = run.replace(b'HVBENCH_END', b'wrapper \xff inside\r\nHVBENCH_END')
        self.assertEqual(self.identity(inside)['run_sha256'], digest(inside))
        # no terminator after the END record: the run ends where the file ends
        self.assertEqual(self.identity(run[:-2])['run_sha256'], digest(run[:-2]))
        # LF line ends are other bytes and another hash; the lines are the same lines
        unix = run.replace(b'\r\n', b'\n')
        self.assertEqual((self.identity(unix)['run_sha256'], self.identity(unix)['first_line']), (digest(unix), 1))
        self.assertNotEqual(digest(unix), digest(run))
        # a form feed ends a line of text: the parser numbers the run from line 3, and line 3 is where its bytes start
        paged = self.identity(b'wrapper\x0cpage\r\n' + run)
        self.assertEqual((paged['first_line'], paged['run_sha256']), (3, digest(run)))
        # text before and after the run is not part of it
        self.assertEqual(self.identity(b'before\r\n' + run + b'after\r\n')['run_sha256'], digest(run))

    def test_a_pass_log_holds_both_arms_and_the_index_counts_the_runs_of_one(self):
        hv_log = TIMING_HV.read_bytes()
        raw = hv_log + NOHV.read_bytes()  # the armed line ran once more in the boot without the hypervisor
        hv, nohv = self.identity(raw, 'hv'), self.identity(raw, 'nohv')
        self.assertEqual((hv['runs_in_log'], hv['run_index'], hv['first_line']), (2, 0, 2))  # line 1 is the banner
        self.assertEqual((nohv['runs_in_log'], nohv['run_index'], nohv['first_line']), (2, 0, hv_log.count(b'\n') + 2))
        self.assertEqual(hv['run_sha256'], hashlib.sha256(hv_log.split(b'\n', 1)[1]).hexdigest())
        self.assertNotIn('rev', hv)  # the first record format prints none
        self.assertEqual(results.run_identity(COHORT_NOHV[0], 'nohv')['rev'], synthetic_hvbench.REV)

    def test_manifest_and_validation_summary_name_the_run_and_hold_no_path(self):
        expected = dict(arm='hv', guest_log_sha256=hashlib.sha256(TIMING_HV.read_bytes()).hexdigest(), runs_in_log=1,
                        run_index=0, first_line=2,
                        run_sha256=hashlib.sha256(TIMING_HV.read_bytes().split(b'\n', 1)[1]).hexdigest(),
                        serial_sha256=hashlib.sha256(TIMING_SERIAL.read_bytes()).hexdigest(), config_lines=[])
        summary = results.validate(TIMING_HV, TIMING_SERIAL, 'synthetic')['summary']
        self.assertEqual((summary['identity'], summary['provenance']), (expected, 'not recorded'))
        self.assertEqual((summary['hv_log_sha256'], summary['serial_sha256']),  # the two keys the summary had before
                         (expected['guest_log_sha256'], expected['serial_sha256']))
        self.assertNotIn(FIXTURES.name, json.dumps(summary))
        manifest = results.write_outputs(results.load(TIMING_HV, NOHV, TIMING_SERIAL, 'synthetic'), self.tmp.name)
        self.assertEqual(manifest['runs']['hv'][0]['identity'], expected)
        control = manifest['runs']['nohv'][0]['identity']
        self.assertEqual(control, dict(arm='nohv', guest_log_sha256=hashlib.sha256(NOHV.read_bytes()).hexdigest(),
                                       runs_in_log=1, run_index=0, first_line=2,
                                       run_sha256=hashlib.sha256(NOHV.read_bytes().split(b'\n', 1)[1]).hexdigest()))
        self.assertIsNone(manifest['provenance'])
        self.assertIn('"provenance": null', (Path(self.tmp.name) / 'manifest.timing-pass.json').read_text(encoding='utf-8'))
        self.assertNotIn(FIXTURES.name, json.dumps([run['identity'] for run in manifest['runs']['hv'] + manifest['runs']['nohv']]))
        # records of today's format: the serial log's configuration line and the program revision are part of it
        cohort = results.write_outputs(results.load_cohort(COHORT_HV, COHORT_NOHV, 'synthetic'), self.tmp.name)
        self.assertEqual([run['identity']['config_lines'] for run in cohort['runs']['hv']],
                         [['HV:CFG:V=0000000000000001:DEBUG=0000000000000000:MASK=0000000000000080:'
                           'DEF=0000000000000000:OPT=0000000000000002:FIX=0000000000000000:SMP=0000000000000000']] * 3)
        self.assertEqual({run['identity']['rev'] for run in cohort['runs']['hv'] + cohort['runs']['nohv']},
                         {synthetic_hvbench.REV})
        self.assertEqual(len({run['identity']['run_sha256'] for run in cohort['runs']['hv'] + cohort['runs']['nohv']}), 5)
        self.assertEqual(results.serial_identity(COHORT_TIMING[0][1]),
                         dict(serial_sha256=hashlib.sha256(COHORT_TIMING[0][1].read_bytes()).hexdigest(),
                              config_lines=[synthetic_hvbench.config_line('off').strip()]))


class TestProvenance(unittest.TestCase):
    """A provenance file against the runs that were loaded. Records, images and receipts are invented."""
    command = TestHvbenchResults.command

    def setUp(self):
        self.tmp = TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.out = Path(self.tmp.name) / 'out'
        self.timing = results.load(TIMING_HV, NOHV, TIMING_SERIAL, 'synthetic')

    def pair(self, edit=None, **runs):
        """The provenance file of the fixture pair; @runs replace the runs it states, @edit changes the object."""
        given = dict(timing=(TIMING_HV, TIMING_SERIAL), profile=(HV, SERIAL), control=(NOHV,))
        given.update(runs)
        return provenance_file(Path(self.tmp.name) / 'provenance.json', edit=edit, **given)

    def refused(self, message, edit=None, **runs):
        """The timing pair is refused with that file, by @message, and stays without provenance."""
        with self.assertRaisesRegex(ValueError, message):
            results.record_provenance([self.pair(edit, **runs)], False, self.timing)
        self.assertIsNone(self.timing['provenance'])

    @staticmethod
    def change(role, **fields):
        return lambda record: record['runs'][role].update(fields)

    def test_a_matching_file_is_embedded_and_says_what_was_compared(self):
        path = self.pair()
        stated = json.loads(path.read_text(encoding='utf-8'))
        pair = ('--nohv-log', NOHV, '--origin', 'synthetic', '--out-dir', self.out, '--provenance', path,
                '--require-provenance')
        code, out, err = self.command('--hv-log', TIMING_HV, '--serial', TIMING_SERIAL, *pair)
        self.assertEqual((code, err), (0, ''))
        self.assertEqual(json.loads(out)['provenance'], '1 file(s) checked against the loaded runs')
        manifest = json.loads((self.out / 'manifest.timing-pass.json').read_text(encoding='utf-8'))
        self.assertEqual(manifest['provenance'], [dict(sha256=hashlib.sha256(path.read_bytes()).hexdigest(),
                                                       checked=['timing', 'control'], not_loaded=['profile'],
                                                       file=stated)])
        for role, arm in (('timing', 'hv'), ('control', 'nohv')):  # the run the manifest names is the run the file states
            identity = manifest['runs'][arm][0]['identity']
            self.assertEqual([identity[field] for field in ('guest_log_sha256', 'run_index', 'first_line', 'run_sha256')],
                             [stated['runs'][role][field] for field in ('guest_log_sha256', 'run_index', 'first_line',
                                                                        'run_sha256')])
        self.assertNotIn(Path(self.tmp.name).name, json.dumps(manifest['provenance']))  # the file's own path is not kept
        # the profile pass of the same pair is checked against the same file's other statement
        code, _, err = self.command('--hv-log', HV, '--serial', SERIAL, *pair)
        self.assertEqual((code, err), (0, ''))
        profile = json.loads((self.out / 'manifest.profile-pass.json').read_text(encoding='utf-8'))
        self.assertEqual((profile['provenance'][0]['checked'], profile['provenance'][0]['not_loaded']),
                         (['profile', 'control'], ['timing']))
        # one pass validated alone
        code, out, _ = self.command('--hv-log', HV, '--serial', SERIAL, '--origin', 'synthetic', '--provenance', path)
        summary = json.loads(out)
        self.assertEqual((code, summary['result'], summary['provenance'][0]['checked'],
                          summary['provenance'][0]['not_loaded'], summary['provenance'][0]['file']),
                         (0, 'VALID', ['profile'], ['timing', 'control'], stated))
        # a statement about the pass that was not loaded is compared with nothing: only its form is checked
        elsewhere = self.pair(self.change('profile', run_sha256=invented('another run')))
        self.assertEqual(results.record_provenance([elsewhere], True, self.timing)[0]['checked'], ['timing', 'control'])

    def test_a_role_that_did_not_run_is_null_and_a_loaded_role_is_not(self):
        # the profile pass of this pair was not run: the file says so, and the timing pair is what it states
        entry = results.record_provenance([self.pair(profile=None)], True, self.timing)[0]
        self.assertEqual((entry['checked'], entry['not_loaded'], entry['file']['runs']['profile']),
                         (['timing', 'control'], ['profile'], None))
        self.timing['provenance'] = None
        self.refused('provenance 1: timing is null but a timing run is loaded', timing=None)
        self.refused('provenance 1: control is null but a control run is loaded', control=None)
        self.refused('provenance 1: runs states no run: timing, profile and control are all null',
                     timing=None, profile=None, control=None)
        # the restore is stated whichever roles ran: the file is written after it
        self.refused('provenance 1: the file must hold exactly the keys', lambda record: record.pop('restore'),
                     profile=None)
        self.refused('provenance 1: shutdown after the restore is not confirmed',
                     lambda record: record['restore'].update(shutdown_confirmed=False), profile=None)
        # one pass validated after the pair is complete: its own role must be there, the others need not
        alone = provenance_file(Path(self.tmp.name) / 'alone.json', profile=(HV, SERIAL))
        self.assertEqual(results.validate(HV, SERIAL, 'synthetic', provenance=[alone])['provenance'][0]['checked'],
                         ['profile'])
        with self.assertRaisesRegex(ValueError, 'provenance 1: timing is null but a timing run is loaded'):
            results.validate(TIMING_HV, TIMING_SERIAL, 'synthetic', provenance=[alone])

    def test_a_pass_whose_profile_was_unavailable_is_neither_a_timing_nor_a_profile_run(self):
        # the fixture's timing pass as hvbench reports it when slot 33 refused the probe (one more wire request)
        probe = synthetic_hvbench.receipt(synthetic_hvbench.wire_pack(33, 2), 0xfffffffffffffe00, 0x4856523352454a54)
        hv, serial = Path(self.tmp.name) / 'unavailable-hv.txt', Path(self.tmp.name) / 'unavailable-serial.txt'
        hv.write_text(TIMING_HV.read_text(encoding='utf-8').replace('profile=off', 'profile=unavailable')
                      .replace('wire_requests=4', 'wire_requests=5'), encoding='utf-8', newline='')
        serial.write_text(TIMING_SERIAL.read_text(encoding='utf-8').replace(
            'HV:WIRE:RCX=8000002000000000', probe + 'HV:WIRE:RCX=8000002000000000'), encoding='utf-8', newline='')
        self.assertEqual(results.validate(hv, serial, 'synthetic')['summary']['hv_profile'], 'unavailable')
        refusal = 'provenance 1: the loaded pass has profile=unavailable and is neither a timing nor a profile run'
        for role in ('timing', 'profile'):  # whichever role the file gives it
            path = provenance_file(Path(self.tmp.name) / 'unavailable.json', control=(NOHV,), **{role: (hv, serial)})
            with self.subTest(role=role), self.assertRaisesRegex(ValueError, refusal):
                results.validate(hv, serial, 'synthetic', provenance=[path])
            data = results.load(hv, NOHV, serial, 'synthetic')
            with self.subTest(role=role, tool='pair'), self.assertRaisesRegex(ValueError, refusal):
                results.record_provenance([path], False, data)
            self.assertIsNone(data['provenance'])
        with self.assertRaisesRegex(ValueError, 'provenance is required'):
            results.validate(hv, serial, 'synthetic', require_provenance=True)

    def test_without_a_file_the_result_says_not_recorded_and_can_be_required(self):
        one = ('--hv-log', TIMING_HV, '--serial', TIMING_SERIAL, '--origin', 'synthetic')
        code, out, _ = self.command(*one)
        self.assertEqual((code, json.loads(out)['provenance']), (0, 'not recorded'))
        code, out, err = self.command(*one, '--require-provenance')
        self.assertEqual((code, out), (3, ''))
        self.assertRegex(err, r'REFUSED: provenance is required \(--require-provenance\) and no --provenance file is given')
        pair = one + ('--nohv-log', NOHV, '--out-dir', self.out)
        code, out, _ = self.command(*pair)
        self.assertEqual((code, json.loads(out)['provenance']), (0, 'not recorded'))
        self.assertIn('"provenance": null', (self.out / 'manifest.timing-pass.json').read_text(encoding='utf-8'))
        shutil.rmtree(self.out)
        code, out, err = self.command(*pair, '--require-provenance')
        self.assertEqual((code, out), (3, ''))
        self.assertRegex(err, 'REFUSED: provenance is required')
        self.assertFalse(self.out.exists())  # refused before anything is written
        code, _, err = self.command(*pair, '--provenance', Path(self.tmp.name) / 'absent.json')
        self.assertEqual(code, 3)
        self.assertRegex(err, 'REFUSED: cannot read an input or write an output: .*absent.json')
        code, _, err = self.command(*pair, '--provenance', self.pair(self.change('timing', run_index=1)))
        self.assertEqual(code, 3)
        self.assertRegex(err, r'REFUSED: provenance 1: timing run_index differs from the loaded run \(file 1, loaded 0\)')
        self.assertFalse(self.out.exists())

    def test_every_statement_about_a_loaded_run_must_be_that_run(self):
        other = invented('another file')
        for role in ('timing', 'control'):
            for field, value in (('guest_log_sha256', other), ('run_index', 1), ('first_line', 3), ('run_sha256', other)):
                with self.subTest(role=role, field=field):
                    self.refused(f'provenance 1: {role} {field} differs from the loaded run',
                                 self.change(role, **{field: value}))
        self.refused('provenance 1: timing serial_sha256 differs from the loaded run',
                     self.change('timing', serial_sha256=other))
        # the statements of another boot under this role: the profile boot's log is not the timing boot's
        self.refused('provenance 1: timing guest_log_sha256 differs from the loaded run', timing=(HV, SERIAL))
        # the right guest log with the serial log of the other boot
        self.refused('provenance 1: timing serial_sha256 differs from the loaded run',
                     self.change('timing', serial_sha256=results.sha256(SERIAL)))
        with self.assertRaisesRegex(ValueError, '2 provenance files for 1 timing runs: one file per pair'):
            results.record_provenance([self.pair(), self.pair()], False, self.timing)

    def test_config_is_the_one_configuration_line_of_the_serial_log_or_null(self):
        timing_line, profile_line = (synthetic_hvbench.config_line(p).strip() for p in ('off', 'on'))
        # the pair fixtures are of images older than the line: null is their statement, a line is not
        self.refused('provenance 1: timing config differs from the HV:CFG: line of the serial log',
                     self.change('timing', config=timing_line))
        hv, serial = COHORT_TIMING[0]

        def validated(edit=None):
            path = provenance_file(Path(self.tmp.name) / 'config.json', timing=(hv, serial), edit=edit)
            return results.validate(hv, serial, 'synthetic', provenance=[path], require_provenance=True)
        valid = validated()
        self.assertEqual(valid['identity']['config_lines'], [timing_line])
        self.assertEqual(valid['provenance'][0]['file']['runs']['timing']['config'], timing_line)
        self.assertIn('MASK=0000000000000000', timing_line)
        for wrong in (None, profile_line):  # no statement, or the line of the other image of the pair
            with self.subTest(config=wrong), self.assertRaisesRegex(
                    ValueError, 'provenance 1: timing config differs from the HV:CFG: line of the serial log'):
                validated(edit=self.change('timing', config=wrong))
        # a whole line as an image prints it, for a loaded role and for one that is not loaded: a line of the printed form
        for role in ('timing', 'profile'):
            for text in ('MASK=0000000000000000', 'HV:CFG:', 'HV:CFG:see the notes of the run', timing_line + ' and more',
                         timing_line.lower(), timing_line[:-1], timing_line + '\n' + profile_line, ' ' + timing_line):
                with self.subTest(role=role, config=text), self.assertRaisesRegex(
                        ValueError, f'provenance 1: {role} config is neither an HV:CFG: line nor null'):
                    path = provenance_file(Path(self.tmp.name) / 'config.json', timing=(hv, serial), profile=COHORT_HV[0],
                                           edit=self.change(role, config=text))
                    results.validate(hv, serial, 'synthetic', provenance=[path])

    def test_the_file_must_be_well_formed_whatever_was_loaded(self):
        other, change = invented('something else'), self.change
        cases = (
            ('provenance 1: unsupported provenance version', lambda r: r.update(v=2)),
            ('unsupported provenance version', lambda r: r.update(v=True)),
            ('unsupported provenance version', lambda r: r.update(v='1')),
            ('the file must hold exactly the keys v, record, runs, restore', lambda r: r.update(host='bench')),
            ('the file must hold exactly the keys', lambda r: r.pop('restore')),
            ('runs must hold exactly the keys timing, profile, control', lambda r: r['runs'].pop('profile')),
            ('runs must hold exactly the keys', lambda r: r.update(runs=[])),
            ('runs.control must hold exactly the keys', change('control', path='x')),
            ('runs.timing must hold exactly the keys', lambda r: r['runs']['timing'].pop('image_sha256')),
            ('runs.profile must hold exactly the keys', lambda r: r['runs'].update(profile=[])),
            ('runs.profile must hold exactly the keys', lambda r: r['runs'].update(profile={})),
            ('restore must hold exactly the keys', lambda r: r['restore'].pop('receipt_sha256')),
            ('restore must hold exactly the keys', lambda r: r['restore'].update(host='bench')),
            ('record must be 1..120 printable ASCII characters without / or', lambda r: r.update(record='D:\\logs\\run')),
            ('record must be', lambda r: r.update(record='logs/run-7')),
            ('record must be', lambda r: r.update(record='')),
            ('record must be', lambda r: r.update(record='x' * 121)),
            ('record must be', lambda r: r.update(record='line\nbreak')),
            ('record must be', lambda r: r.update(record=249)),
            ('profile outcome must be', change('profile', outcome=None)),
            ('control outcome must be', change('control', outcome='see ..\\receipts')),
            ("timing arm is 'nohv', a timing run has arm 'hv'", change('timing', arm='nohv')),
            ("profile arm is 'nohv'", change('profile', arm='nohv')),
            ("control arm is 'hv', a control run has arm 'nohv'", change('control', arm='hv')),
            ('timing image_sha256 is not a SHA-256', change('timing', image_sha256=None)),
            ('timing image_sha256 is not a SHA-256', change('timing', image_sha256=other.upper())),
            ('timing image_sha256 is not a SHA-256', change('timing', image_sha256=other + '0')),
            ('profile serial_sha256 is not a SHA-256', change('profile', serial_sha256=None)),
            ('control boot_receipt_sha256 is not a SHA-256', change('control', boot_receipt_sha256=other[:40])),
            ('control guest_log_sha256 is not a SHA-256', change('control', guest_log_sha256=7)),
            ('timing run_sha256 is not a SHA-256', change('timing', run_sha256='')),
            ('control names a serial log, an image or a configuration', change('control', image_sha256=other)),
            ('control names a serial log, an image or a configuration', change('control', serial_sha256=other)),
            ('control names a serial log, an image or a configuration', change('control', config='HV:CFG:V=1')),
            ('profile config is neither an HV:CFG: line nor null', change('profile', config='')),
            ('control run_index or first_line is not a line or run number', change('control', first_line=0)),
            ('timing run_index or first_line is not a line or run number', change('timing', run_index=-1)),
            ('timing run_index or first_line', change('timing', run_index=False)),
            ('profile run_index or first_line', change('profile', first_line='2')),
            ('restore receipt_sha256 is not a SHA-256', lambda r: r['restore'].update(receipt_sha256=None)),
        )
        for message, edit in cases:
            with self.subTest(message=message):
                self.refused(message, edit)
        valid = self.pair().read_bytes()
        raw = Path(self.tmp.name) / 'raw.json'
        for message, content in (('provenance 1: not a UTF-8 JSON file', valid[:-1]),
                                 ('provenance 1: not a UTF-8 JSON file', b'\xff\xfe' + valid),
                                 ('provenance 1: a key is given twice', valid.rstrip()[:-1] + b', "v": 1}'),
                                 ('provenance 1: a key is given twice',
                                  valid.replace(b'"command_exit": 0', b'"command_exit": 1, "command_exit": 0')),
                                 ('the file must hold exactly the keys', b'[]')):
            raw.write_bytes(content)
            with self.subTest(message=message, content=content[-24:]), self.assertRaisesRegex(ValueError, message):
                results.record_provenance([raw], False, self.timing)
        self.assertIn(b'"command_exit": 0', valid)

    def test_the_restore_must_be_acknowledged_exit_zero_and_shut_down(self):
        def restore(**fields):
            return lambda record: record['restore'].update(fields)
        for text in ('ARMED receipt-original.cmd ', 'armed receipt-original.cmd', 'ARMED', 'ARMED receipt-original.cmd\n',
                     'ARMED receipt-original.cmd ARMED receipt-original.cmd', None):
            with self.subTest(acknowledged=text):
                self.refused("provenance 1: restore is not acknowledged with exactly 'ARMED receipt-original.cmd'",
                             restore(acknowledged=text))
        for code in (1, -1, False, '0', None, 0.0):
            with self.subTest(command_exit=code):
                self.refused('provenance 1: restore command exit is not 0', restore(command_exit=code))
        for value in (False, 1, 'true', None):
            with self.subTest(shutdown_confirmed=value):
                self.refused('provenance 1: shutdown after the restore is not confirmed', restore(shutdown_confirmed=value))

    def test_a_cohort_takes_one_file_per_pair_in_the_order_of_its_logs(self):
        controls, files = cohort_with_provenance(self.tmp.name)
        arguments = ['--origin', 'synthetic', '--out-dir', self.out, '--require-provenance']
        for (hv, serial), control, path in zip(COHORT_TIMING, controls, files):
            arguments += ['--hv-log', hv, '--serial', serial, '--nohv-log', control, '--provenance', path]
        code, out, err = self.command(*arguments)
        self.assertEqual((code, err), (0, ''))
        self.assertEqual(json.loads(out)['provenance'], '3 file(s) checked against the loaded runs')
        manifest = json.loads((self.out / 'manifest.timing-pass.json').read_text(encoding='utf-8'))
        self.assertEqual([entry['sha256'] for entry in manifest['provenance']], [results.sha256(path) for path in files])
        self.assertEqual({tuple(entry['checked']) for entry in manifest['provenance']}, {('timing', 'control')})
        line = synthetic_hvbench.config_line('off').strip()
        self.assertEqual([entry['file']['runs']['timing']['config'] for entry in manifest['provenance']], [line] * 3)
        for n, entry in enumerate(manifest['provenance']):  # the n-th file states the n-th run of each arm
            self.assertEqual(entry['file']['runs']['timing']['run_sha256'], manifest['runs']['hv'][n]['identity']['run_sha256'])
            self.assertEqual(entry['file']['runs']['control']['run_sha256'],
                             manifest['runs']['nohv'][n]['identity']['run_sha256'])
        data = results.load_cohort(COHORT_TIMING, controls, 'synthetic')
        # the files of two pairs exchanged: each states another boot's runs
        with self.assertRaisesRegex(ValueError, 'provenance 1: timing guest_log_sha256 differs from the loaded run'):
            results.record_provenance([files[1], files[0], files[2]], False, data)
        with self.assertRaisesRegex(ValueError, '2 provenance files for 3 timing runs: one file per pair'):
            results.record_provenance(files[:2], False, data)
        # arms of different sizes are not whole pairs
        unequal = results.load_cohort(COHORT_TIMING, COHORT_NOHV, 'synthetic')
        with self.assertRaisesRegex(ValueError, '3 provenance files for 2 control runs: one file per pair'):
            results.record_provenance(files, False, unequal)
        self.assertIsNone(data['provenance'])
        # the profile cohort of the same pairs: the same files, their other statement
        profile = results.load_cohort(COHORT_HV, controls, 'synthetic')
        self.assertEqual([entry['checked'] for entry in results.record_provenance(files, True, profile)],
                         [['profile', 'control']] * 3)
        self.assertEqual(profile['provenance'][2]['file']['runs']['profile']['config'],
                         synthetic_hvbench.config_line('on').strip())

    def test_a_file_that_names_the_second_of_two_appended_runs_needs_the_index_of_that_run(self):
        # the control log of two boots: the fixture's run, then a run that began later
        text = NOHV.read_text(encoding='utf-8')
        appended = Path(self.tmp.name) / 'nohv-two-runs.txt'
        appended.write_text(text + text.split('\n', 1)[1].replace('uptime_ms=90000 ', 'uptime_ms=97000 '),
                            encoding='utf-8', newline='')
        path = self.pair(control=(appended, 1))
        stated = json.loads(path.read_text(encoding='utf-8'))['runs']['control']
        self.assertEqual((stated['run_index'], stated['first_line']), (1, text.count('\n') + 1))
        arguments = ('--hv-log', TIMING_HV, '--serial', TIMING_SERIAL, '--nohv-log', appended, '--origin', 'synthetic',
                     '--out-dir', self.out, '--provenance', path)
        code, _, err = self.command(*arguments, '--nohv-index', '1')
        self.assertEqual((code, err), (0, ''))
        manifest = json.loads((self.out / 'manifest.timing-pass.json').read_text(encoding='utf-8'))
        identity = manifest['runs']['nohv'][0]['identity']
        self.assertEqual((identity['run_index'], identity['runs_in_log'], identity['first_line'], identity['run_sha256']),
                         (1, 2, stated['first_line'], stated['run_sha256']))
        shutil.rmtree(self.out)
        code, out, err = self.command(*arguments, '--nohv-index', '0')  # a valid run of the same file, and not the one named
        self.assertEqual((code, out), (3, ''))
        self.assertRegex(err, r'REFUSED: provenance 1: control run_index differs from the loaded run \(file 1, loaded 0\)')
        self.assertFalse(self.out.exists())
        code, _, err = self.command(*arguments)  # and without an index the tool does not choose for the file
        self.assertEqual(code, 3)
        self.assertRegex(err, 'REFUSED: 2 runs of arm=nohv: choose one with an index')
        # the first run stated with the second run's line: the hash of the file alone would have passed
        mixed = self.pair(self.change('control', run_index=0), control=(appended, 1))
        code, _, err = self.command(*arguments[:-1], mixed, '--nohv-index', '0')
        self.assertEqual(code, 3)
        self.assertRegex(err, 'REFUSED: provenance 1: control first_line differs from the loaded run')


if __name__ == '__main__':
    unittest.main()
