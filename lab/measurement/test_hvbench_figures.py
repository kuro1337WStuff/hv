"""Invented records only (synthetic_hvbench.py): tests the figure fill mechanics and refusals, not any machine.
Needs the read-only AMD templates: HV_AMD_FIGURES, or ~/Downloads/images-amd (skipped when absent)."""
import contextlib
import hashlib
import io
import json
import math
import os
from pathlib import Path
import re
import shutil
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest import mock
from xml.dom import minidom

import hvbench_figures as figures
import hvbench_results as results
import synthetic_hvbench
from test_hvbench_results import (COHORT_HV, COHORT_NOHV, COHORT_TIMING, HV, NOHV, SERIAL, TIMING_HV, TIMING_SERIAL,
                                  cohort_with_provenance, invented, load_edited, processor_pair, provenance_file,
                                  rounds_text)

TEMPLATE_DIR = Path(os.environ.get('HV_AMD_FIGURES') or Path.home() / 'Downloads' / 'images-amd')
HAVE_TEMPLATES = all((TEMPLATE_DIR / name).is_file() for name in figures.TEMPLATES)


class TestFormatting(unittest.TestCase):
    def test_numbers_keep_three_significant_digits_without_exponent(self):
        self.assertEqual([figures.number(x) for x in (0, 0.604, 23.48, 137.64, 1234.5, 0.01234)],
                         ['0', '0.604', '23.5', '138', '1234', '0.0123'])
        self.assertEqual([figures.time_text(ns) for ns in (0.604, 23.48, 1500, 2.5e6, 3e9, 0.002)],
                         ['0.604 ns', '23.5 ns', '1.50 µs', '2.50 ms', '3.00 s', '0.002 ns'])
        self.assertEqual(figures.range_text(1500, 1400, 2600), '1.50 [1.40–2.60] µs')  # one unit for all three
        self.assertEqual(figures.compact_range(0.0123, 0.0456, 12), '0.012–0.046')
        self.assertEqual(figures.compact_range(123456, 234567, 12), '123k–235k')

    def test_axis_step_covers_the_largest_value(self):
        for largest, ticks in ((0.9, 8), (16, 8), (16.1, 8), (250, 8), (3, 6), (41, 6), (0.02, 6)):
            step = figures.axis_step(largest, ticks)
            self.assertGreaterEqual(step * ticks, largest)
            self.assertLess(step * ticks, largest * 5.01)  # and is not needlessly coarse


def in_place_pair(directory):
    """The invented in-place pair, loaded."""
    paths = {name: Path(directory) / f'in-place-{name}.txt' for name in ('hv', 'nohv', 'serial')}
    for name, text in synthetic_hvbench.in_place_texts().items():
        paths[name].write_text(text, encoding='utf-8', newline='')
    return results.load(paths['hv'], paths['nohv'], paths['serial'], 'synthetic')


class TestForm(unittest.TestCase):
    """What a figure says of the devices follows the serial log. Needs no template."""

    def test_the_board_and_the_machine_in_place(self):
        with TemporaryDirectory() as directory:
            place, board = in_place_pair(directory), results.load(HV, NOHV, SERIAL, 'synthetic')
        self.assertEqual((figures.devices_text(place), figures.layer_text(place)),
                         ('vCPUs: hv 4, no-hv 4; same devices but log port',
                          'The hv arm adds a second virtualization layer and a model of its log port.'))
        self.assertEqual((figures.devices_text(board), figures.layer_text(board)),
                         ('vCPUs: hv 1, no-hv 4; devices differ',
                          'The hv arm adds a second virtualization layer and its own device model.'))
        self.assertLessEqual(len(figures.devices_text(place)), figures.CARD_CHARS)

    def test_an_image_that_hides_devices(self):
        with TemporaryDirectory() as directory:
            place = in_place_pair(directory)
        text = synthetic_hvbench.in_place_texts()['serial']
        hides = f'HV:IP:HIDE:DEVICES={1:016X}:AT={0x18:016X}\r\nHV:STOCK:RUN\r\n'
        place['serial'] = results.parse_serial(text.replace('HV:STOCK:RUN\r\n', hides))
        self.assertEqual((figures.devices_text(place), figures.layer_text(place)),
                         ('vCPUs: hv 4, no-hv 4; some PCI devices hidden',
                          'The hv arm adds a second virtualization layer and hides PCI devices from Windows.'))
        self.assertLessEqual(len(figures.devices_text(place)), figures.CARD_CHARS)


@unittest.skipUnless(HAVE_TEMPLATES, f'AMD templates not found in {TEMPLATE_DIR}')
class TestFill(unittest.TestCase):
    def setUp(self):
        self.tmp = TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.data = results.load(HV, NOHV, SERIAL, 'synthetic')

    def test_three_figures_are_filled_from_the_data_and_templates_stay_untouched(self):
        before = {n: hashlib.sha256((TEMPLATE_DIR / n).read_bytes()).hexdigest() for n in figures.TEMPLATES}
        paths = figures.fill_all(self.data, TEMPLATE_DIR, self.tmp.name, 'run-hv-0001', 'run-nohv-0001')
        self.assertEqual([p.name for p in paths], ['guest-benchmark.synthetic.svg', 'guest-benchmark-20261026.synthetic.svg',
                                                   'guest-exit-cost.synthetic.svg'])
        self.assertEqual(before, {n: hashlib.sha256((TEMPLATE_DIR / n).read_bytes()).hexdigest() for n in figures.TEMPLATES})
        rows = {r['workload']: r for r in results.ratio_rows(self.data)}
        for path in paths:
            text = path.read_text(encoding='utf-8')
            minidom.parseString(text.encode('utf-8'))
            self.assertIn('SYNTHETIC FIXTURE', text)                 # a fixture can never pass for a bench run
            self.assertNotIn('VMware Workstation nested bench, NOT bare metal · measured', text)
            self.assertIn('run-hv-0001', text)
            self.assertIn(self.data['sources']['hv']['sha256'], text)
            for phrase in figures.STALE:
                self.assertNotIn(phrase, text)
        seven, eight, nine = (p.read_text(encoding='utf-8') for p in paths)
        # Figure 7: the measured row carries both arms and the ratio; an unmeasured row keeps its dashes
        y = re.search(r'<text class="m b" x="26" y="([0-9.]+)">compute_splitmix</text>', seven)[1]
        row = rows['compute_splitmix']
        self.assertIn(f'<text class="m" x="252" y="{y}" text-anchor="start">'
                      f'{figures.range_text(row["hv_ns_p50"], row["hv_ns_min"], row["hv_ns_max"])}</text>', seven)
        self.assertIn(f'<text class="m" x="940" y="{y}" text-anchor="end">{figures.ratio_text(row["ratio"])}</text>', seven)
        y = re.search(r'<text class="m b" x="26" y="([0-9.]+)">ipi_broadcast_flush</text>', seven)[1]
        self.assertIn(f'<text class="m mu" x="252" y="{y}" text-anchor="start">—</text>', seven)
        # one marker per measured row; the invented 2500x rdtsc and 1464x qpc ratios are off both axes
        self.assertEqual((len(re.findall('<circle class="mhv"', seven)), len(re.findall('<circle class="mun"', seven))), (5, 2))
        self.assertEqual((len(re.findall('<circle class="mhv"', eight)), len(re.findall('<circle class="mun"', eight))), (5, 2))
        y = re.search(r'<text class="m b" x="26" y="([0-9.]+)">rdtsc_lfence</text>', seven)[1]
        self.assertIn(f'<circle class="mun" cx="900.0" cy="{float(y) - 4:.1f}" r="3.5"/>', seven)
        self.assertIn(f'<text class="m" x="940" y="{y}" text-anchor="end">2500×</text>', seven)
        self.assertIn('>128 exits/s</text>', seven)  # idle window: 64 INTR + 64 HLT in 1.0004 s
        self.assertIn('7 of the 38 ratio rows', seven)
        # Figure 9: CPUID rows come from the isolated windows, one exit per op
        self.assertIn('72h CPUID (cpuid_leaf0)', nine)
        self.assertIn('cpuid_leaf0 1.00/op', nine)
        self.assertIn('6Eh RDTSC (rdtsc_lfence)', nine)
        self.assertIn('7Bh IOIO (qpc_read)', nine)
        y = re.search(r'<text class="m b" x="26" y="([0-9.]+)">72h CPUID \(cpuid_leaf0\)</text>', nine)[1]
        self.assertIn(f'<text class="m" x="546" y="{y}">3.00</text>', nine)  # 9000 cycles at the invented 3 GHz = 3 µs
        self.assertNotIn('78h HLT', nine)  # idle wait is not a handling cost: kept out of the ranking
        # bars: 4 window rows + the 6 whole-run kinds + 18h; 64h has no exits in these records
        self.assertEqual(len(re.findall('<rect class="bar" x="300.0"', nine)), 11)
        self.assertEqual(nine.count('>0 exits</text>'), 1)
        self.assertIn(f'Whole run: {self.data["final_dump"]["total"]} exits', nine)

    def test_timing_figures_come_from_the_timing_pass_and_exit_costs_from_the_profile_pass(self):
        timing = results.load(TIMING_HV, NOHV, TIMING_SERIAL, 'synthetic')
        paths = figures.fill_all(self.data, TEMPLATE_DIR, self.tmp.name, 'run-profile', 'run-nohv', timing, 'run-timing')
        seven, eight, nine = (p.read_text(encoding='utf-8') for p in paths)
        for text in (seven, eight):
            self.assertIn('Timed with no slot-33 request (profile unused)', text)
            self.assertIn('hv run: run-timing', text)
            self.assertNotIn('run-profile', text)
            self.assertIn(timing['sources']['hv']['sha256'], text)
        self.assertNotIn(self.data['sources']['hv']['sha256'], eight)
        self.assertIn('idle profile: hv log sha256 ' + self.data['sources']['hv']['sha256'], seven)
        self.assertIn('>128 exits/s</text>', seven)
        self.assertIn('Inset timing: hv log sha256 ' + timing['sources']['hv']['sha256'], nine)
        row = {r['workload']: r for r in results.ratio_rows(timing)}['compute_splitmix']
        self.assertIn(f'>{figures.range_text(row["hv_ns_p50"], row["hv_ns_min"], row["hv_ns_max"])}</text>', seven)
        self.assertIn('hv run: run-profile', nine)          # exit costs: the profile pass
        self.assertIn('timing pass, nested', nine)          # inset time per CPUID: the timing pass
        # alone, a timing pass fills the two timing figures and no exit-cost figure
        alone = figures.fill_all(timing, TEMPLATE_DIR, Path(self.tmp.name) / 'alone', 'run-timing', 'run-nohv')
        self.assertEqual([p.name for p in alone], ['guest-benchmark.synthetic.svg', 'guest-benchmark-20261026.synthetic.svg'])
        with self.assertRaisesRegex(ValueError, 'Figure 9 needs a profile pass'):
            figures.figure9(timing, TEMPLATE_DIR, Path(self.tmp.name) / 'x.svg', 'a', 'b')
        with self.assertRaisesRegex(ValueError, 'timing pass must be a profile=off'):
            figures.fill_all(self.data, TEMPLATE_DIR, self.tmp.name, 'a', 'b', self.data, 'c')
        # without a timing pass the figures say that the times were taken with the profile running
        mixed = figures.fill_all(self.data, TEMPLATE_DIR, Path(self.tmp.name) / 'mixed', 'run-profile', 'run-nohv')
        self.assertIn('Timed WITH the exit profile running (slot 33)', mixed[0].read_text(encoding='utf-8'))
        self.assertIn('profile pass, nested', mixed[2].read_text(encoding='utf-8'))

    def test_a_board_with_several_vcpus_ranks_no_aborted_entry_and_times_idle_by_the_reference(self):
        paths = []
        for name, text in synthetic_hvbench.smp_texts().items():
            paths.append(Path(self.tmp.name) / f'smp-{name}.txt')
            paths[-1].write_text(text, encoding='utf-8', newline='')
        nohv, hv, serial = paths[:3]
        data = results.load(hv, nohv, serial, 'synthetic')
        for run in data['hv_runs']:  # aborted entries that would lead the ranking, and an asker that slept at the MARK
            run['windows'][('__at_end__', 'total')]['exits'][-1]['cycles'] = 10**15
            run['windows'][('idle_sleep', 'delta')]['tsc_elapsed'] //= 100
        seven, _, nine = (p.read_text(encoding='utf-8') for p in
                          figures.fill_all(data, TEMPLATE_DIR, self.tmp.name, 'run-hv-smp', 'run-nohv-smp'))
        self.assertNotIn('ABORTED', nine)
        self.assertIn('>128 exits/s</text>', seven)  # 64 INTR + 64 HLT in 1.0004 s

    def test_figure_7_names_the_devices_of_its_form(self):
        for data, said, other in ((in_place_pair(self.tmp.name), 'a model of its log port', 'its own device model'),
                                  (self.data, 'its own device model', 'a model of its log port')):
            text = figures.fill_all(data, TEMPLATE_DIR, self.tmp.name, 'run-a', 'run-b')[0].read_text(encoding='utf-8')
            self.assertIn(said, text)
            self.assertNotIn(other, text)
            self.assertIn(figures.devices_text(data), text)

    def test_the_captions_on_exits_are_those_of_the_form(self):
        board = 'AMD exit sources behind these workloads are keyed in Figure 9'
        place = 'In place CPUID, RDTSC and maskable interrupts are not intercepted.'
        for data, said, other in ((in_place_pair(self.tmp.name), place, board), (self.data, board, place)):
            for path in figures.fill_all(data, TEMPLATE_DIR, self.tmp.name, 'run-a', 'run-b')[:2]:
                text = path.read_text(encoding='utf-8')
                with self.subTest(figure=path.name, said=said):
                    self.assertIn(said, text)
                    self.assertNotIn(other, text)
                    if said == place:
                        self.assertNotIn('separate profile pass', text)

    def test_late_wake_ups_are_marked_in_the_cell_and_counted_in_the_note(self):
        def texts(**rounds):
            data = results.load(*processor_pair(self.tmp.name, **rounds), 'synthetic')
            return [p.read_text(encoding='utf-8') for p in figures.fill_all(data, TEMPLATE_DIR, self.tmp.name, 'run-t', 'run-c')]

        def cells(text):  # the row's four or more cells, left to right
            y = re.search(r'<text class="m b" x="26" y="([0-9.]+)">ipi_wake_pingpong</text>', text)[1]
            return re.findall(rf'<text class="m" x="[0-9]+" y="{re.escape(y)}" text-anchor="\w+">([^<]*)</text>', text)
        time, whole = '1.00 [1.00–1.00] µs', '1.00 µs'
        late, longest = rounds_text(12_000, 2), rounds_text(29_000, 3)
        for rounds, hv, nohv, note in (({}, '', '', None), (dict(hv=late), '*', '', 'hv 2 of 3000'),
                                       (dict(nohv=late), '', '*', 'no-hv 2 of 3000'),
                                       (dict(hv=longest, nohv=late), '*', '*', 'hv 3 of 3000, no-hv 2 of 3000')):
            seven, eight = texts(**rounds)
            with self.subTest(note=note):
                self.assertEqual(cells(seven)[:2], [time + hv, time + nohv])
                self.assertEqual(cells(eight)[:2], [whole + nohv, whole + hv])
                for text in (seven, eight):
                    self.assertEqual(text.count('*</text>'), len(hv + nohv))
                    if note is None:
                        self.assertNotIn('rounds above', text)
                    else:
                        self.assertRegex(text, rf' \* = rounds above 1 ms: ({note}|{note.replace(" of ", "/")})\.</text>')

    def test_a_note_without_room_for_the_counts_names_the_csv(self):
        data = results.load(*processor_pair(self.tmp.name, hv=rounds_text(29_000, 3), nohv=rounds_text(12_000, 2)), 'synthetic')
        rows = results.ratio_rows(data)
        for length, tail in ((110, 'rounds above 1 ms: hv 3 of 3000, no-hv 2 of 3000.'),
                             (120, 'rounds above 1 ms: hv 3/3000, no-hv 2/3000.'), (128, 'some rounds above 1 ms: workload CSV.')):
            self.assertEqual(figures.late_note(data, rows, 'x' * length, 170), 'x' * length + ' * = ' + tail)
        self.assertEqual(figures.late_note(data, [], 'x' * 170, 170), 'x' * 170)

    def test_no_ratio_is_invented_when_the_comparison_arm_has_no_time(self):
        zero = lambda text: re.sub(r'(workload=rdtsc_lfence .*?ns_per_unit_p50=)[0-9.]+', r'\g<1>0.000', text)
        with self.assertRaisesRegex(ValueError, 'rdtsc_lfence needs positive'):
            load_edited(self.tmp.name, nohv=zero)

    def test_ratio_marker_sits_on_the_template_axis(self):
        template = figures.Template(TEMPLATE_DIR, 'guest-benchmark.svg')
        x_one, per_decade = figures.log_axis(template.text, template.name)
        self.assertEqual((x_one, round(x_one + per_decade, 1)), (596.3, 753.4))
        two = x_one + per_decade * 0.30103
        self.assertAlmostEqual(two, 643.6, delta=0.06)  # the template's own 2× tick

    def test_observed_origin_states_the_nested_bench_on_every_figure(self):
        observed = dict(self.data, origin='observed')  # text path only; written to a temporary directory
        for path in figures.fill_all(observed, TEMPLATE_DIR, self.tmp.name, 'run-a', 'run-b'):
            text = path.read_text(encoding='utf-8')
            self.assertTrue(path.name.endswith('.vmware-nested.svg'))
            self.assertIn('VMware Workstation nested bench, NOT bare metal', text)
            self.assertIn('not bare metal', re.search('<title id="title">(.*?)</title>', text)[1])
            self.assertNotIn('SYNTHETIC', text)

    def test_one_run_per_arm_says_so_and_draws_no_run_marks(self):
        paths = figures.fill_all(self.data, TEMPLATE_DIR, self.tmp.name, 'run-hv-0001', 'run-nohv-0001')
        seven, eight, nine = (p.read_text(encoding='utf-8') for p in paths)
        for text in (seven, eight, nine):
            self.assertIn('one boot and one process per arm', text)
            for mark in ('class="nat" x', 'class="natd"', 'class="whk"', 'class="dot"', '<path class="m'):
                self.assertNotIn(mark, text.replace('<rect class="nat" x="200.0"', ''))  # Figure 9's inset bar aside
        self.assertIn('>38 rows: none classified (1 run per arm)<', eight)
        self.assertIn('>Run counts per arm: hv 1, no-hv 1<', eight)
        self.assertIn('>Not applied here: needs several runs per arm<', eight)
        self.assertIn('>One run per arm: no spread across boots<', seven)
        # these records are older than the fields hvbench now prints: the cards say so instead of guessing
        self.assertIn('>Windows not recorded; up 200 s at start<', seven)
        self.assertIn('>1 CPU, memory not recorded; QPC 10000000 Hz<', seven)
        self.assertIn('>hv/no-hv: vCPU 1/4; memory, build not recorded<', eight)
        self.assertIn('>wire_xprof_read<', seven)  # and they have no hypercall_ping row

    def command(self, out_dir, *arguments):
        """hvbench_figures.py for the fixture pair with its separate timing pass; returns what it printed."""
        argv = ['hvbench_figures.py', '--origin', 'synthetic', '--template-dir', TEMPLATE_DIR, '--out-dir', out_dir,
                '--hv-log', HV, '--serial', SERIAL, '--hv-label', 'run-profile', '--nohv-log', NOHV, '--nohv-label',
                'run-nohv', '--timing-hv-log', TIMING_HV, '--timing-serial', TIMING_SERIAL, '--timing-label',
                'run-timing', *arguments]
        printed = io.StringIO()
        with mock.patch.object(sys, 'argv', [str(a) for a in argv]), contextlib.redirect_stdout(printed):
            figures.main()
        return printed.getvalue()

    def test_the_command_prints_the_late_rounds_of_both_arms(self):
        hv, nohv, serial = processor_pair(self.tmp.name, nohv=rounds_text(12_000, 2))
        argv = ['hvbench_figures.py', '--origin', 'synthetic', '--template-dir', TEMPLATE_DIR, '--out-dir', self.tmp.name,
                '--hv-log', hv, '--serial', serial, '--hv-label', 'run-t', '--nohv-log', nohv, '--nohv-label', 'run-c']
        err = io.StringIO()
        with mock.patch.object(sys, 'argv', [str(a) for a in argv]), contextlib.redirect_stdout(io.StringIO()), \
                contextlib.redirect_stderr(err):
            figures.main()
        self.assertRegex(err.getvalue(), r'^LATE ROUNDS timing-pass hv: 0 of 3000 .*\nLATE ROUNDS timing-pass nohv: 2 of 3000 .*\n$')

    def test_figure_8_says_whether_a_provenance_file_was_recorded(self):
        out = Path(self.tmp.name) / 'out'
        self.command(out)
        eight = (out / 'guest-benchmark-20261026.synthetic.svg').read_text(encoding='utf-8')
        self.assertIn('>Batch p50 only; provenance not recorded<', eight)
        self.assertNotIn('provenance recorded', eight)
        self.assertIn('"provenance": null', (out / 'manifest.timing-pass.json').read_text(encoding='utf-8'))
        # one file for the pair: all three of its runs are loaded here, and all three are compared
        path = provenance_file(Path(self.tmp.name) / 'provenance.json', timing=(TIMING_HV, TIMING_SERIAL),
                               profile=(HV, SERIAL), control=(NOHV,))
        with_file = Path(self.tmp.name) / 'with-file'
        printed = self.command(with_file, '--provenance', path, '--require-provenance')
        self.assertEqual(len(printed.splitlines()), 3)
        eight = (with_file / 'guest-benchmark-20261026.synthetic.svg').read_text(encoding='utf-8')
        self.assertIn('>Batch p50 only; provenance recorded<', eight)
        self.assertNotIn('provenance not recorded', eight)
        for kind in ('timing-pass', 'profile-pass'):
            manifest = json.loads((with_file / f'manifest.{kind}.json').read_text(encoding='utf-8'))
            self.assertEqual([(entry['sha256'], entry['checked'], entry['not_loaded']) for entry in manifest['provenance']],
                             [(results.sha256(path), ['timing', 'profile', 'control'], [])])
        # the other two figures have no card line for it and are the same with and without a file
        for name in ('guest-benchmark.synthetic.svg', 'guest-exit-cost.synthetic.svg'):
            self.assertEqual((with_file / name).read_bytes(), (out / name).read_bytes())
        # required and absent, or a statement that is not the loaded run: refused before a figure is written
        refused = Path(self.tmp.name) / 'refused'
        with self.assertRaisesRegex(ValueError, 'provenance is required'):
            self.command(refused, '--require-provenance')
        wrong = provenance_file(Path(self.tmp.name) / 'wrong.json', timing=(TIMING_HV, TIMING_SERIAL), profile=(HV, SERIAL),
                                control=(NOHV,),
                                edit=lambda record: record['runs']['profile'].update(run_sha256=invented('another run')))
        with self.assertRaisesRegex(ValueError, 'provenance 1: profile run_sha256 differs from the loaded run'):
            self.command(refused, '--provenance', wrong)
        self.assertFalse(refused.exists())

    def test_refusals(self):
        with self.assertRaisesRegex(ValueError, 'template directory'):
            figures.fill_all(self.data, TEMPLATE_DIR, TEMPLATE_DIR, 'a', 'b')
        with self.assertRaisesRegex(ValueError, 'run label'):
            figures.fill_all(self.data, TEMPLATE_DIR, self.tmp.name, 'x' * 49, 'b')
        with self.assertRaisesRegex(ValueError, 'run label'):
            figures.fill_all(self.data, TEMPLATE_DIR, self.tmp.name, 'a<b', 'b')
        changed = Path(self.tmp.name) / 'templates'
        shutil.copytree(TEMPLATE_DIR, changed)
        target = changed / 'guest-exit-cost.svg'
        target.write_text(target.read_text(encoding='utf-8').replace('ROW RANGE', 'ROW  RANGE'), encoding='utf-8', newline='\n')
        with self.assertRaisesRegex(ValueError, 'guest-exit-cost.svg: template SHA-256'):
            figures.fill_all(self.data, changed, Path(self.tmp.name) / 'out', 'a', 'b')


@unittest.skipUnless(HAVE_TEMPLATES, f'AMD templates not found in {TEMPLATE_DIR}')
class TestCohortFill(unittest.TestCase):
    """Several runs per arm: every run drawn, the median shown, Figure 8 classified as its card states."""

    @classmethod
    def setUpClass(cls):
        cls.tmp = TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.profile = results.load_cohort(COHORT_HV, COHORT_NOHV, 'synthetic')
        cls.timing = results.load_cohort(COHORT_TIMING, COHORT_NOHV, 'synthetic')
        cls.paths = figures.fill_all(cls.profile, TEMPLATE_DIR, cls.tmp.name, 'cohort-profile', 'cohort-nohv',
                                     cls.timing, 'cohort-timing')
        cls.seven, cls.eight, cls.nine = (p.read_text(encoding='utf-8') for p in cls.paths)
        cls.rows = {r['workload']: r for r in results.ratio_rows(cls.timing)}

    def test_every_run_is_drawn_and_named(self):
        self.assertEqual(len(self.rows), 9)
        for text in (self.seven, self.eight):
            minidom.parseString(text.encode('utf-8'))
            self.assertIn('hv: 3 boots (cohort-timing) · no-hv: 2 boots (cohort-nohv) · 1 process per boot', text)
            self.assertNotIn('one boot and one process per arm', text)
            # per row: one band and a tick per no-hv run, one whisker and a point per hv run, one median diamond
            self.assertEqual([len(re.findall(mark, text)) for mark in (
                '<rect class="nat"', '<rect class="natd"', '<line class="whk"', '<circle class="dot"', '<path class="m')],
                [9, 9 * 2, 9, 9 * 3, 9])
            for hv, serial in COHORT_TIMING:  # every input is named by its hash
                self.assertIn(results.sha256(hv), text)
                self.assertIn(results.sha256(serial), text)
            for nohv in COHORT_NOHV:
                self.assertIn(results.sha256(nohv), text)
            for phrase in figures.STALE:
                self.assertNotIn(phrase, text)
        row = self.rows['cpuid_leaf0']
        y = re.search(r'<text class="m b" x="26" y="([0-9.]+)">cpuid_leaf0</text>', self.seven)[1]
        self.assertIn(f'<text class="m" x="252" y="{y}" text-anchor="start">31.0 [30.1–32.2] µs</text>', self.seven)
        self.assertIn(f'<text class="m" x="420" y="{y}" text-anchor="start">1.92 [1.90–1.94] µs</text>', self.seven)
        # a run point sits at that run's p50 over the no-hv median on the template's own axis
        x_one, per_decade = figures.log_axis(self.seven, 'figure 7')
        for p50 in row['hv_run_p50s']:
            x = x_one + per_decade * math.log10(p50 / row['nohv_ns_p50'])
            self.assertIn(f'<circle class="dot" cx="{x:.1f}" cy="{float(y) - 4:.1f}" r="2.5"/>', self.seven)
        self.assertIn('>3 boots, 1 process each; hvbench 0123456789ab<', self.seven)
        self.assertIn('>Windows 10.0.19045; up 200–203 s at start<', self.seven)
        self.assertIn('>1 CPU, 2047 MiB; QPC 10000000 Hz<', self.seven)
        self.assertIn('>4 CPU, 4095 MiB; QPC 10000000 Hz<', self.seven)
        self.assertIn('>Runs: hv 3, no-hv 2; not quiet-qualified<', self.seven)
        self.assertIn('>[min–max] = spread of the per-run p50s, not CIs<', self.seven)

    def test_figure_8_of_a_cohort_says_whether_provenance_files_were_recorded(self):
        self.assertIn('>Per-run p50 per row; provenance not recorded<', self.eight)
        controls, files = cohort_with_provenance(self.tmp.name)
        data = results.load_cohort(COHORT_TIMING, controls, 'synthetic')
        results.record_provenance(files, True, data)
        paths = figures.fill_all(data, TEMPLATE_DIR, Path(self.tmp.name) / 'recorded', 'cohort-timing', 'cohort-nohv')
        self.assertIn('>Per-run p50 per row; provenance recorded<', paths[1].read_text(encoding='utf-8'))

    def test_figure_8_classifies_as_its_card_states(self):
        classes = [r['classification'] for r in self.rows.values()]
        counts = [classes.count(k) for k in ('slower', 'faster', 'unresolved')]
        self.assertEqual(counts, [6, 1, 2])
        self.assertEqual([len(re.findall(f'<path class="{k}"', self.eight)) for k in ('msg', 'mhv', 'mun')], counts)
        self.assertEqual(len(re.findall('<path class="mhv"', self.seven)), 9)  # Figure 7 classifies nothing
        y = re.search(r'<text class="m b" x="26" y="([0-9.]+)">yield_sleep0</text>', self.eight)[1]
        self.assertRegex(self.eight, rf'<path class="mhv" d="M[0-9.]+ {float(y) - 8.5:.1f} ')  # the one faster row
        for line in ('9 rows: 6 slower, 1 faster, 2 unresolved', 'Resolved = 95% bootstrap CI of the median',
                     'difference excludes 0 and |Δ| &gt; run spread', '10000 run resamples; no multiplicity correction',
                     'Run counts per arm: hv 3, no-hv 2', 'Unresolved is not equivalent',
                     'hv group (3 runs, VMware nested)', 'No-hv group (2 runs, VMware guest)',
                     'hv/no-hv: vCPU 1/4, MiB 2047/4095, build 19045', 'Secure Boot and SVM exposure: not recorded',
                     'compute_splitmix max÷min: hv 1.07×, no-hv 1.02×'):
            self.assertIn(f'>{line}<', self.eight)
        self.assertIn('fixed seed (same logs, same classes)', self.eight)  # the figure says the bootstrap is deterministic
        self.assertIn('Run spread = the larger min–max of the two arms’ per-run p50s', self.eight)
        again = figures.fill_all(self.profile, TEMPLATE_DIR, Path(self.tmp.name) / 'again', 'cohort-profile',
                                 'cohort-nohv', self.timing, 'cohort-timing')
        self.assertEqual([p.read_bytes() for p in again], [p.read_bytes() for p in self.paths])

    def test_rows_without_a_ratio_say_what_the_logs_say(self):
        self.assertIn('<text class="m" x="250" y="1038">not run</text>', self.seven)
        self.assertIn('>hv: large_pages_error_1300; no-hv: large_pages_error_1300<', self.seven)
        self.assertIn('<text class="m b" x="26" y="1058">hypercall_ping</text>', self.seven)
        self.assertIn('<text class="m" x="250" y="1058">5.00 [4.85–5.20] ms</text>', self.seven)  # 5 ms x 1, 1.04, 0.97
        self.assertIn('>hv only: slot-32 exit count, one serial receipt per request; no ratio<', self.seven)
        self.assertIn('>rdtscp: no-hv only, no comparison<', self.eight)
        y = re.search(r'<text class="m b" x="26" y="([0-9.]+)">rdtscp</text>', self.seven)[1]
        self.assertIn(f'<text class="m mu" x="252" y="{y}" text-anchor="start">—</text>', self.seven)  # hv cannot run it
        self.assertNotIn(f'cy="{float(y) - 4:.1f}"', self.seven)

    def test_two_rows_in_one_arm_only_are_both_counted(self):
        # a guest with one processor reports tsc_cross_lp_monotonic unsupported; the control measures it
        from copy import deepcopy
        timing = deepcopy(self.timing)
        for run in timing['nohv_runs']:
            row = next(w for w in run['nohv']['workloads'] if w['workload'] == 'rdtscp')
            run['nohv']['workloads'].append(dict(row, workload='tsc_cross_lp_monotonic', unit='roundtrip', index=13))
        for run in timing['hv_runs']:
            run['hv']['unsupported'].append(dict(workload='tsc_cross_lp_monotonic', index=13, unit='roundtrip',
                                                 ratio=1, status='unsupported', reason='one_processor'))
        out = Path(self.tmp.name) / 'two-partial.svg'
        figures.figure8(timing, TEMPLATE_DIR, out, 'cohort-timing', 'cohort-nohv')
        text = out.read_text(encoding='utf-8')
        self.assertIn('>2 ratio row(s) in one arm only: no comparison<', text)
        self.assertNotIn('>rdtscp: no-hv only, no comparison<', text)

    def test_figure_9_shows_the_median_over_the_profile_runs(self):
        self.assertIn('hv: 3 boots (cohort-profile)', self.nine)
        self.assertIn('median where present', self.nine)
        self.assertIn('18h CR8 write (C-visible only) (3/3)', self.nine)
        y = re.search(r'<text class="m b" x="26" y="([0-9.]+)">72h CPUID \(cpuid_leaf0\)</text>', self.nine)[1]
        self.assertIn(f'<text class="m" x="546" y="{y}">3.00</text>', self.nine)  # 9000 cycles at 3 GHz in every run
        self.assertIn(f'<text class="m" x="688" y="{y}">3</text>', self.nine)     # one window per run
        self.assertIn('medians of 3 hv and 2 no-hv runs', self.nine)
        self.assertIn('>2 runs, VMware guest<', self.nine)

    def test_long_revision_and_sparse_qpc_in_either_order(self):
        from copy import deepcopy
        profile = deepcopy(self.profile)
        for run in profile['hv_runs']:
            run['hv']['run']['rev'] = '0123456789abcdef0123'
        for run in profile['nohv_runs']:
            run['nohv']['run']['rev'] = '0123456789abcdef0123'
        qpc = profile['hv_runs'][0]['windows'][('qpc_read', 'delta')]
        qpc['exits'] = []
        for i in range(2):
            paths = figures.fill_all(profile, TEMPLATE_DIR, Path(self.tmp.name) / f'sparse-{i}', 'p', 'c')
            self.assertIn('>hvbench 0123456789abcdef0123<', paths[1].read_text(encoding='utf-8'))
            text = paths[2].read_text(encoding='utf-8')
            self.assertIn('7Bh IOIO (qpc_read)', text)
            self.assertIn('x="688" y="283.0">2</text>', text)
            self.assertIn('median where present', text)
            profile['hv_runs'].reverse()

    def test_empty_qpc_windows_contribute_no_rows(self):
        from copy import deepcopy
        profile = deepcopy(self.profile)
        for run in profile['hv_runs']:
            run['windows'][('qpc_read', 'delta')]['exits'] = []
        paths = figures.fill_all(profile, TEMPLATE_DIR, Path(self.tmp.name) / 'empty-qpc', 'p', 'c')
        text = paths[2].read_text(encoding='utf-8')
        self.assertIn('no exits (qpc_read)', text)
        self.assertIn('x="688" y="283.0">0</text>', text)

    def test_different_controls_or_profile_guest_shape_cannot_share_one_figure(self):
        from copy import deepcopy
        for message, change in (('different controls', lambda d: d['nohv_runs'].reverse()),
                                ('differ in cpus', lambda d: d['hv']['run'].update(cpus=2))):
            timing = deepcopy(self.timing)
            change(timing)
            with self.assertRaisesRegex(ValueError, message):
                figures.fill_all(self.profile, TEMPLATE_DIR, Path(self.tmp.name) / 'mixed', 'p', 'c', timing, 't')

    def test_a_pair_and_a_cohort_are_not_combined(self):
        pair = results.load(TIMING_HV, NOHV, TIMING_SERIAL, 'synthetic')
        with self.assertRaisesRegex(ValueError, 'both be run pairs or both be cohorts'):
            figures.fill_all(self.profile, TEMPLATE_DIR, Path(self.tmp.name) / 'mixed', 'a', 'b', pair, 'c')


if __name__ == '__main__':
    unittest.main()
