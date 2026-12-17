"""Invented records only (synthetic_hvbench.py): tests the figure fill mechanics and refusals, not any machine.
Needs the read-only AMD templates: HV_AMD_FIGURES, or ~/Downloads/images-amd (skipped when absent)."""
import hashlib
import os
from pathlib import Path
import re
import shutil
from tempfile import TemporaryDirectory
import unittest
from xml.dom import minidom

import hvbench_figures as figures
import hvbench_results as results
from test_hvbench_results import HV, NOHV, SERIAL, TIMING_HV, TIMING_SERIAL, load_edited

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
            self.assertNotIn(self.data['sources']['hv']['sha256'], text)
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

    def test_no_ratio_is_invented_when_the_comparison_arm_has_no_time(self):
        zero = lambda text: re.sub(r'(workload=rdtsc_lfence .*?ns_per_unit_p50=)[0-9.]+', r'\g<1>0.000', text)
        data = load_edited(self.tmp.name, nohv=zero)
        self.assertIsNone({r['workload']: r for r in results.ratio_rows(data)}['rdtsc_lfence']['ratio'])
        seven = figures.fill_all(data, TEMPLATE_DIR, Path(self.tmp.name) / 'out', 'a', 'b')[0].read_text(encoding='utf-8')
        y = re.search(r'<text class="m b" x="26" y="([0-9.]+)">rdtsc_lfence</text>', seven)[1]
        self.assertIn(f'<text class="m" x="940" y="{y}" text-anchor="end">n/a</text>', seven)
        self.assertNotIn(f'cy="{float(y) - 4:.1f}"', seven)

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


if __name__ == '__main__':
    unittest.main()
