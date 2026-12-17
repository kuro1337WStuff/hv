"""Fill copies of the three AMD measurement templates from one checked hvbench run pair.

Templates (read-only): guest-benchmark.svg (Figure 7), guest-benchmark-20261026.svg (Figure 8),
guest-exit-cost.svg (Figure 9). Output: new files <name>.vmware-nested.svg (or .synthetic.svg)
in --out-dir, never the template directory. Every value comes from hvbench_results.load();
each figure states that the numbers are from a VMware Workstation nested bench, not bare metal.

Timing and profiling stay separate. Figures 7 and 8 (times, ratios) are filled from the timing
pass when one is given (--timing-hv-log: hvbench --no-profile, ideally above a hypervisor built
with HV_WITH_EXIT_PROFILE=0) and otherwise from the profile pass, and say which on the figure.
Figure 9 (exits and host time per exit) is filled only from a profile pass.

The templates are matched literally. A template whose SHA-256 is not the one this table was
written against, or a line that is not found exactly once, stops the fill: the replacement
table has to be re-derived, not guessed.
"""
import argparse
import hashlib
import math
from pathlib import Path
import re
from xml.dom import minidom
from xml.sax.saxutils import escape

import hvbench_results as results

TEMPLATES = {
    'guest-benchmark.svg': '9e762c459c7c9fa08c53975bef11b7e627d7b83b5e294b9d54bc72adabe574ff',
    'guest-benchmark-20261026.svg': '9e7b8e0d395a6be7947f8cc9e0c00ad4d2d505f49a0c257e8e07afee1bb15483',
    'guest-exit-cost.svg': '40313c3947d98cc0541504423a4cda74a5b2e595e80c8615ed9ee544ef471c1f',
}
NESTED = 'VMware Workstation nested bench, NOT bare metal'
SYNTHETIC = 'SYNTHETIC FIXTURE: simulated exits, not a measurement of any machine'
# Phrases that are true only of an empty template; none may survive a fill.
STALE = ('not measured', 'no AMD data', 'Nothing in this figure is a measurement', 'No AMD cohort',
         'no AMD run recorded', 'No data marks are drawn', 'measurement template', 'not recorded',
         'Contains no measured data', 'Design mapping, not a run record', 'template only')
CARD_CHARS = 47   # 296 px card at 11.5 px text
PROFILE_LINES = {'on': 'Timed WITH the exit profile running (slot 33)',
                 'off': 'Timed with no slot-33 request (profile unused)',
                 'unavailable': 'Timed with slot 33 refused (profile absent)'}
LABEL_CHARS = 48  # a run label inside the 12 px subtitle line


def require(condition, message):
    if not condition:
        raise ValueError(message)


class Template:
    """One template's text with literal, exactly-once replacement."""

    def __init__(self, directory, name):
        raw = (Path(directory) / name).read_bytes()
        digest = hashlib.sha256(raw).hexdigest()
        require(digest == TEMPLATES[name], f'{name}: template SHA-256 {digest[:12]} is not the one this fill '
                                           f'was written against ({TEMPLATES[name][:12]})')
        self.name, self.text = name, raw.decode('utf-8')

    def replace(self, old, new):
        require(self.text.count(old) == 1, f'{self.name}: expected exactly one {old[:60]!r}')
        self.text = self.text.replace(old, new)

    def line(self, old, new, limit):
        """Replace the visible text of one <text> element; @new is plain text of at most @limit chars."""
        require(len(new) <= limit, f'{self.name}: {new!r} exceeds {limit} characters')
        self.replace('>' + old + '</text>', '>' + escape(new) + '</text>')

    def finish(self, out_path):
        for phrase in STALE:
            require(phrase not in self.text, f'{self.name}: template statement {phrase!r} survived the fill')
        minidom.parseString(self.text.encode('utf-8'))
        Path(out_path).write_text(self.text, encoding='utf-8', newline='\n')


def number(x, significant=3, decimals=6):
    """@significant digits (all integer digits are kept, at most @decimals after the point), no exponent."""
    if x == 0:
        return '0'
    digits = min(decimals, max(0, significant - 1 - math.floor(math.log10(abs(x)))))
    return f'{x:.{digits}f}'


def compact_range(low, high, limit):
    """low–high in at most @limit characters: two significant digits, then thousands."""
    text = f'{number(low, 2)}–{number(high, 2)}'
    if len(text) > limit:
        text = f'{low / 1e3:.0f}k–{high / 1e3:.0f}k'
    return fit(text, limit)


def bench_phrase(data):
    return 'VMware nested bench (not bare metal)' if data['origin'] == 'observed' else 'SYNTHETIC FIXTURE (not a measurement)'


def scale_ns(ns):
    for limit, unit, div in ((1e3, 'ns', 1), (1e6, 'µs', 1e3), (1e9, 'ms', 1e6)):
        if abs(ns) < limit:
            return unit, div
    return 's', 1e9


def time_text(ns):
    """hvbench prints nanoseconds with three decimals; never show more than it measured."""
    unit, div = scale_ns(ns)
    return f'{number(ns / div, decimals=3 if unit == "ns" else 6)} {unit}'


def range_text(p50, low, high):
    unit, div = scale_ns(p50)
    return f'{number(p50 / div)} [{number(low / div)}–{number(high / div)}] {unit}'


def ratio_text(r):
    return f'{number(r)}×'


def log_axis(text, name):
    """Pixel position of a ratio on the template's own log axis, from its 1× and 10× tick labels."""
    ticks = {m[2]: float(m[1]) for m in re.finditer(
        r'<text class="cap" x="([0-9.]+)" y="267" text-anchor="middle" style="font-weight:600">([0-9.]+)×</text>', text)}
    require('1' in ticks and '10' in ticks, f'{name}: ratio axis ticks 1× and 10× not found')
    return ticks['1'], ticks['10'] - ticks['1']


def subtitle(data, measured, hv_label, nohv_label):
    if data['origin'] == 'synthetic':
        first = SYNTHETIC + '.'
    else:
        first = f'AMD SVM · {NESTED} · measured by lab/guest/hvbench.c · {measured}'
    second = f'hv run: {hv_label} · no-hv run: {nohv_label} · one boot and one process per arm.'
    return first, second


def vcpus(data):
    return f'vCPUs: hv {data["hv"]["run"]["cpus"]}, no-hv {data["nohv"]["run"]["cpus"]}'


def fill_ratio_rows(t, rows, cells, x_one, per_decade, x_min, x_max):
    """Fill the measured workload rows of Figure 7/8. @cells(row, y) -> [(old, new)] literal pairs."""
    done = 0
    for row in rows:
        m = re.search(rf'<text class="m b" x="26" y="([0-9.]+)">{re.escape(row["workload"])}</text>', t.text)
        if not m:
            continue  # hvbench has a workload the figure has no row for: listed in the CSV only
        y = m[1]
        for old, new in cells(row, y):
            t.replace(old, new)
        if row['ratio']:
            x = x_one + per_decade * math.log10(row['ratio'])
            inside = x_min <= x <= x_max
            t.replace(f'<text class="m" x="940" y="{y}" text-anchor="end">',
                      f'<circle class="{"mhv" if inside else "mun"}" cx="{min(max(x, x_min), x_max):.1f}" '
                      f'cy="{float(y) - 4:.1f}" r="3.5"/>\n  <text class="m" x="940" y="{y}" text-anchor="end">')
        done += 1
    return done


def figure7(data, template_dir, out_path, hv_label, nohv_label):
    t = Template(template_dir, 'guest-benchmark.svg')
    rows = results.ratio_rows(data)
    x_one, per_decade = log_axis(t.text, t.name)

    def cells(row, y):
        dash = '<text class="m mu" x="{x}" y="{y}" text-anchor="{a}">—</text>'
        value = '<text class="m" x="{x}" y="{y}" text-anchor="{a}">{v}</text>'
        return [(dash.format(x=252, y=y, a='start'),
                 value.format(x=252, y=y, a='start', v=range_text(row['hv_ns_p50'], row['hv_ns_min'], row['hv_ns_max']))),
                (dash.format(x=420, y=y, a='start'),
                 value.format(x=420, y=y, a='start',
                              v=range_text(row['nohv_ns_p50'], row['nohv_ns_min'], row['nohv_ns_max']))),
                (dash.format(x=940, y=y, a='end'),
                 value.format(x=940, y=y, a='end', v=ratio_text(row['ratio']) if row['ratio'] else 'n/a'))]

    done = fill_ratio_rows(t, rows, cells, x_one, per_decade, 576.0, 900.0)
    require(done, 'no hvbench workload matches a Figure 7 row')
    first, second = subtitle(data, f'{done} of 38 ratio rows run, the rest not run.', hv_label, nohv_label)
    hv, nohv = data['hv']['run'], data['nohv']['run']
    t.replace('<!-- AMD SVM measurement template derived from images/guest-benchmark.svg (source SHA-256 prefix '
              '3e369f9ecfcf). Contains no measured data. -->',
              f'<!-- Filled copy of the AMD template guest-benchmark.svg, generated by lab/measurement/hvbench_figures.py. '
              f'origin={data["origin"]}; hv log sha256 {data["sources"]["hv"]["sha256"]}; no-hv log sha256 '
              f'{data["sources"]["nohv"]["sha256"]}; serial sha256 {data["sources"]["serial"]["sha256"]}. -->')
    t.replace('>Physical guest benchmark, hv versus native: AMD SVM measurement template</title>',
              f'>Guest benchmark, hv versus no hv, AMD SVM: {bench_phrase(data)}</title>')
    t.replace(t.text[t.text.index('<desc id="desc">'):t.text.index('</desc>')],
              '<desc id="desc">' + escape(
                  f'{first} {second} {done} of the 38 ratio rows carry the hvbench batch median with its minimum and '
                  f'maximum for Windows above the lab hypervisor and for Windows on the same VMware virtual hardware '
                  f'without it, and their ratio on a logarithmic axis. Rows showing a dash were not run. Both arms are '
                  f'VMware guests: nested-bench numbers, not bare metal.'))
    t.replace('</tspan> Physical guest benchmark, hv versus native: AMD template (no AMD data)</text>',
              f'</tspan> Guest benchmark, hv versus no hv: AMD SVM, {bench_phrase(data)}</text>')
    t.line('AMD SVM equivalent of the Intel VT-x figure · measurement template, not a run record · 38 ratio rows and '
           '3 non-ratio rows kept, every value removed.', first, 150)
    t.line("No AMD cohort has been measured. The Intel figure's times, ranges, ratios and run points are "
           "intentionally not carried over.", second, 150)
    def card(klass, x, y, old, new):
        t.replace(f'<text class="{klass}" x="{x}" y="{y}" style="font-size:11.5px">{old}</text>',
                  f'<text class="{klass}" x="{x}" y="{y}" style="font-size:11.5px">{escape(fit(new, CARD_CHARS))}</text>')

    t.line('Package, processes, boots: not recorded', '1 boot, 1 process, hvbench log ' + data['sources']['hv']['sha256'][:8],
           CARD_CHARS)
    t.line('Boot time: not recorded', f'Guest uptime at start: {hv["uptime_ms"] / 1000:.0f} s', CARD_CHARS)
    t.line('Preflight CPU load: not recorded', f'{hv["batches"]} batches per row, target {hv["target_ms"]} ms each',
           CARD_CHARS)
    card('t0', 30, '174.5', 'VBS status and services: not recorded', f'Guest sees {hv["cpus"]} CPU; QPC {hv["qpc_hz"]} Hz')
    t.line('Ping, Selftest, acknowledgement: not run', PROFILE_LINES[data['profile']], CARD_CHARS)
    card('t0', 30, '205.5', 'Timing oracles: not run', rdtsc_fact(data))
    t.line('hv arm (L0 hv present)', 'hv arm (lab hypervisor below Windows)', CARD_CHARS)
    t.line('Native arm (no hv L0)', 'No-hv arm (Windows on VMware, hv absent)', CARD_CHARS)
    t.line('NATIVE  median [min–max]', 'NO-HV  median [min–max]', 24)
    t.line('NATIVE', 'NO-HV', 6)
    no_hv_axis(t)
    t.line('Windows Hyper-V presence: not recorded', f'CPUID hypervisor vendor: {nohv.get("hv_vendor", "none")}', CARD_CHARS)
    t.line('Boot time, processes: not recorded', '1 boot, 1 process, hvbench log ' + data['sources']['nohv']['sha256'][:8],
           CARD_CHARS)
    t.line('Initial CPU load: not recorded', f'Guest uptime at start: {nohv["uptime_ms"] / 1000:.0f} s', CARD_CHARS)
    card('thw', 342, '174.5', 'VBS status and services: not recorded',
         f'Guest sees {nohv["cpus"]} CPU; QPC {nohv["qpc_hz"]} Hz')
    t.line('Client hash (same in both arms): not recorded', 'Wire answered NOHV: no lab hypervisor below', CARD_CHARS)
    card('thw', 342, '205.5', 'Timing oracles: not run',
         f'{nohv["batches"]} batches per row, target {nohv["target_ms"]} ms each')
    t.line('Machine, LP count, measured and peer LP: none', 'NESTED under VMware Workstation: not bare metal', CARD_CHARS)
    t.line('Quiet qualification: not done', 'One run per arm: no spread across boots', CARD_CHARS)
    t.line('Start-uptime matching, ABBA order: not done', vcpus(data) + '; devices differ', CARD_CHARS)
    t.line('Ranges would be process-p50 spread, not CIs', '[min–max] = batch spread in one process', CARD_CHARS)
    # non-ratio rows: what hvbench has instead of the template's two hv-only rows
    wire = next((w for w in data['hv']['workloads'] if w['workload'] == 'wire_xprof_read'), None)
    idle = data['windows'].get(('idle_sleep', 'delta'))
    t.line('hypercall_ping', 'wire_xprof_read', 26)
    t.replace('<text class="m" x="250" y="1058">—</text>',
              f'<text class="m" x="250" y="1058">{escape(time_text(wire["qpc_ns"] / wire["units"]) + "/request") if wire else "—"}</text>')
    t.line('no native counterpart: without hv there is nothing to ping, so no ratio',
           'hv only: slot-33 read incl. one debug serial receipt per request', 72)
    t.line('idle_exit_profile', 'idle_sleep window', 26)
    if idle and idle['tsc_elapsed'] and data['tsc_hz']:
        seconds = idle['tsc_elapsed'] / data['tsc_hz']
        idle_text = f'{number(idle["total_exits"] / seconds)} exits/s'
    else:
        idle_text = '—'
    t.replace('<text class="m" x="250" y="1078">—</text>', f'<text class="m" x="250" y="1078">{escape(idle_text)}</text>')
    t.line('hv-only idle window; not a workload ratio', 'hv-only Sleep window; exit rate, not a workload ratio', 72)
    t.line('No data marks are drawn: native bands, hv process points and ratio markers appear only once an AMD run is recorded.',
           'Filled marker = hv ÷ no-hv ratio of the batch p50s; hollow marker = off the axis (value in the RATIO column).', 170)
    t.line('Ratio = median of the hv process p50s ÷ median of the native process p50s. Values would be batch-average ns per '
           'named unit, scaled for display.',
           'Ratio = hv batch p50 ÷ no-hv batch p50, one process per arm. Values are batch-average time per named unit from '
           'QueryPerformanceCounter.', 170)
    t.line('Nothing in this figure is a measurement: every cell is an empty slot. Row order follows the Intel figure; it is '
           'not an AMD ranking.',
           'Rows showing a dash were not run. Row order follows the Intel figure; it is not an AMD ranking.', 170)
    t.line('Workload and idle profile passes are separate and are not subtracted from timing; profile host-time totals are '
           'not guest latency.',
           'Profile windows bracket the timed batches; the wire requests are outside the timed region. Profile host-time '
           'totals are not guest latency.' if data['profile'] == 'on' else
           'Timing pass: no exit-profile request was sent. Exit attribution (Figure 9) comes from a separate profile pass.',
           170)
    t.line('hv is a type-1 hypervisor: both arms run on the same bare-metal machine. Record boots, processes, quiet '
           'qualification, Windows Hyper-V presence and VBS services per arm.',
           'Both arms ran as VMware Workstation guests on one host: nested-bench numbers, not bare metal. The hv arm adds '
           'a second virtualization layer and its own device model.', 175)
    t.finish(out_path)
    return done


def no_hv_axis(t):
    """Both benchmark figures call the comparison arm "native"; on this bench it is a VMware guest."""
    t.line('HV ÷ NATIVE (native median = 1×, log axis)', 'HV ÷ NO-HV (no-hv p50 = 1×, log axis)', 42)
    t.line('1× = native', '1× = no hv', 11)


def fit(text, limit):
    require(len(text) <= limit, f'{text!r} exceeds {limit} characters')
    return text


def rdtsc_fact(data):
    """What the rdtsc_lfence window shows about the guest's TSC, stated from the data."""
    if data['profile'] != 'on':
        return 'Exit profile not used in this pass'
    window = data['windows'].get(('rdtsc_lfence', 'delta'))
    units = next((w['units'] for w in data['hv']['workloads'] if w['workload'] == 'rdtsc_lfence'), 0)
    if not window or not units:
        return 'RDTSC workload not run'
    hits = next((e['count'] for e in window['exits'] if e['exitcode'] == 0x6e), 0)
    return 'Guest RDTSC exits (6Eh): TSC is synthesized' if hits >= units else 'Guest RDTSC does not exit'


def figure8(data, template_dir, out_path, hv_label, nohv_label):
    t = Template(template_dir, 'guest-benchmark-20261026.svg')
    rows = results.ratio_rows(data)
    x_one, per_decade = log_axis(t.text, t.name)

    def cells(row, y):
        dash = '<text class="m mu" x="{x}" y="{y}" text-anchor="end">—</text>'
        value = '<text class="m" x="{x}" y="{y}" text-anchor="end">{v}</text>'
        excess = ('+' if row['excess_ns'] >= 0 else '−') + time_text(abs(row['excess_ns']))
        return [(dash.format(x=318, y=y), value.format(x=318, y=y, v=time_text(row['nohv_ns_p50']))),
                (dash.format(x=388, y=y), value.format(x=388, y=y, v=time_text(row['hv_ns_p50']))),
                (dash.format(x=458, y=y), value.format(x=458, y=y, v=fit(excess, 10))),
                (dash.format(x=940, y=y), value.format(x=940, y=y, v=ratio_text(row['ratio']) if row['ratio'] else 'n/a'))]

    done = fill_ratio_rows(t, rows, cells, x_one, per_decade, 492.0, 900.0)
    require(done, 'no hvbench workload matches a Figure 8 row')
    first, second = subtitle(data, f'{done} of 38 rows run, the rest not run.', hv_label, nohv_label)
    splitmix = next((r for r in rows if r['workload'] == 'compute_splitmix'), None)
    t.replace('<!-- AMD SVM measurement template derived from images/guest-benchmark-20261026.svg (source SHA-256 prefix '
              '2e65e2697c94). Contains no measured data. -->',
              f'<!-- Filled copy of the AMD template guest-benchmark-20261026.svg, generated by '
              f'lab/measurement/hvbench_figures.py. origin={data["origin"]}; hv log sha256 {data["sources"]["hv"]["sha256"]}; '
              f'no-hv log sha256 {data["sources"]["nohv"]["sha256"]}; serial sha256 {data["sources"]["serial"]["sha256"]}. -->')
    t.replace('>Guest benchmark template: hv overhead versus native on AMD SVM (no AMD data)</title>',
              f'>hv overhead versus no hv on AMD SVM: {bench_phrase(data)}</title>')
    t.replace(t.text[t.text.index('<desc id="desc">'):t.text.index('</desc>')],
              '<desc id="desc">' + escape(
                  f'{first} {second} {done} of the 38 workload rows carry the hvbench batch median per unit without the lab '
                  f'hypervisor, with it, the excess, and the ratio on a logarithmic axis. Rows showing a dash were not run. '
                  f'No row is classified: there is one run per arm. Both arms are VMware guests: nested-bench numbers, not '
                  f'bare metal.'))
    t.replace('</tspan> hv overhead versus native: AMD benchmark template (no AMD data)</text>',
              f'</tspan> hv overhead versus no hv: AMD SVM, {bench_phrase(data)}</text>')
    t.line('AMD SVM equivalent of the Intel VT-x figure · measurement template, not a run record · 38 workload rows kept, '
           'every value removed.', first, 150)
    t.line("No AMD cohort has been measured. The Intel figure's times, ratios, run points and classifications are "
           "intentionally not carried over.", second, 150)
    t.line('NATIVE', 'NO-HV', 6)
    no_hv_axis(t)
    t.line('hv group (no AMD runs recorded)', 'hv group (1 run, VMware nested)', CARD_CHARS)
    t.line('Source, build kind, profile: not recorded', 'hvbench log sha256 ' + data['sources']['hv']['sha256'][:16], CARD_CHARS)
    t.replace('<text class="t0" x="30" y="143.5" style="font-size:11.5px">Runs: none</text>',
              '<text class="t0" x="30" y="143.5" style="font-size:11.5px">Runs: 1 (one boot, one process)</text>')
    t.line('Fresh restore per run; per-run p50 per row', 'No fresh restore; batch p50 per row', CARD_CHARS)
    t.line('Type-1 target: bare metal; nested is dev-only', 'NESTED under VMware: a development check', CARD_CHARS)
    t.line('Earlier-package comparison: none', PROFILE_LINES[data['profile']], CARD_CHARS)
    t.line('Native group (no AMD runs recorded)', 'No-hv group (1 run, VMware guest)', CARD_CHARS)
    t.line('Native = same bare-metal machine, hv absent', 'No-hv = Windows on VMware hardware, hv absent', CARD_CHARS)
    t.replace('<text class="thw" x="342" y="143.5" style="font-size:11.5px">Runs: none</text>',
              '<text class="thw" x="342" y="143.5" style="font-size:11.5px">Runs: 1 (one boot, one process)</text>')
    t.line('VP count, memory, Windows build: not recorded', vcpus(data) + '; memory not read', CARD_CHARS)
    t.line('Secure Boot and SVM exposure: not recorded', 'hvbench log sha256 ' + data['sources']['nohv']['sha256'][:16],
           CARD_CHARS)
    t.line('Outer host and excluded runs: not recorded', 'Outer host: VMware Workstation; none excluded', CARD_CHARS)
    t.line('Saturation check on compute_splitmix: not run',
           f'compute_splitmix ratio: {ratio_text(splitmix["ratio"])}' if splitmix and splitmix['ratio']
           else 'compute_splitmix: not run', CARD_CHARS)
    t.line('38 rows: none classified (no AMD cohort)', '38 rows: none classified (1 run per arm)', CARD_CHARS)
    t.line('Run counts per arm: none recorded', 'Run counts per arm: hv 1, no-hv 1', CARD_CHARS)
    t.line('10000 run resamples; no multiplicity correction', 'Not applied here: needs several runs per arm', CARD_CHARS)
    t.replace('Method and limits: <tspan class="m">docs/performance/benchmarks.md</tspan> § Guest benchmark.</text>',
              'Method: <tspan class="m">lab/guest/hvbench.c</tspan>; data: <tspan class="m">hvbench-ratios.*.csv</tspan> '
              'beside this file.</text>')
    t.line('No data marks are drawn: native bands, hv run points and median markers appear only once an AMD run is recorded.',
           'Filled marker = hv ÷ no-hv ratio of the batch p50s; hollow marker = off the axis (value in the RATIO column).', 170)
    t.line('Ratio = median of the hv per-run p50s ÷ median of the native per-run p50s; EXCESS = hv − native median p50 per unit.',
           'Ratio = hv batch p50 ÷ no-hv batch p50, one process per arm; EXCESS = hv − no-hv batch p50 per unit.', 170)
    t.line('Points would show each run’s p50 ÷ native median. Nothing in this figure is a measurement: every cell is an empty slot.',
           'One run per arm: no run points and no spread across boots. Rows showing a dash were not run.', 170)
    t.line('hv is a type-1 hypervisor: the AMD cohort of record is bare metal. A run nested beneath Hyper-V is a development '
           'check. Exit counts are not latency.',
           'hv is a type-1 hypervisor: a cohort of record would be bare metal. This run is nested beneath VMware Workstation: '
           'a development check.', 170)
    t.finish(out_path)
    return done


FIGURE9_ROWS = (  # (label y, template label) in template order: 2 + 2 + 4 + 2 + 2 rows
    ('173.0', '7Ch WRMSR HV_X64_MSR_ICR'), ('203.0', '81h VMMCALL HvCallSendSyntheticClusterIpi'),
    ('253.0', '60h INTR, host vector 0xe1 at STGI'), ('283.0', '60h INTR, host vector 0xd1 at STGI'),
    ('333.0', '7Ch WRMSR HV_X64_MSR_EOI'), ('363.0', '7Ch WRMSR HV_X64_MSR_STIMER0_COUNT'),
    ('393.0', '7Ch WRMSR PRED_CMD (MSR 49h)'), ('423.0', '7Ch WRMSR HV_X64_MSR_STIMER0_CONFIG'),
    ('473.0', '72h CPUID leaf 0x1'), ('503.0', '72h CPUID leaf 0x0'),
    ('553.0', '64h VINTR (interrupt window)'), ('583.0', 'no TPR-threshold exit: 18h CR8 write'))
FIGURE9_HEADS = (
    ('IPI send: ICR write and the cluster-IPI hypercall', 'CPUID (72h), isolated by hvbench workload windows'),
    ('INTR exits (60h): no vector in the VMCB; L0 learns it when it takes the interrupt at STGI',
     'Timer reads, isolated by hvbench workload windows'),
    ('Synthetic timer, EOI and speculation-control MSR writes',
     'Whole run since first guest entry: top EXITCODEs by host cycles (HLT 78h = idle wait, excluded)'),
    ('CPUID', 'Whole run: next EXITCODEs by host cycles'),
    ('Other exits in the table', 'Template keys this profile resolves (whole run)'))


def axis_step(largest, ticks):
    """Smallest 1-2-5 step whose last of @ticks intervals covers @largest."""
    step = 10.0 ** math.floor(math.log10(largest / ticks)) if largest > 0 else 1.0
    for factor in (1, 2, 5, 10, 20):
        if step * factor * ticks >= largest:
            return step * factor
    return step * 50


def figure9(data, template_dir, out_path, hv_label, nohv_label, timing=None):
    """@data must be a profile pass. The inset is a timing claim: it uses @timing when given."""
    require(data['profile'] == 'on', 'Figure 9 needs a profile pass (profile=on)')
    t = Template(template_dir, 'guest-exit-cost.svg')
    hz, windows = data['tsc_hz'], data['windows']
    units = {w['workload']: (w['units'], w['unit']) for w in data['hv']['workloads']}
    deltas = [w for (name, kind), w in windows.items() if kind == 'delta']
    total = {e['exitcode']: e for e in windows[('__at_end__', 'total')]['exits']}

    def micro(e):
        return e['cycles'] / e['count'] * 1e6 / hz

    def users(code):
        """(rows, range, heaviest users) of an EXITCODE over the workload windows."""
        seen = [(w, e) for w in deltas for e in w['exits'] if e['exitcode'] == code]
        if not seen:
            return '0', '—', '—'
        values = [micro(e) for _, e in seen]
        ranked = sorted(seen, key=lambda pair: -pair[1]['count'] / units[pair[0]['workload']][0])
        text = ''
        for w, e in ranked[:2]:
            n, unit = units[w['workload']]
            item = f'{w["workload"]} {number(e["count"] / n)}/{unit}'
            if len(text) + len(item) + 2 <= 31:
                text += (', ' if text else '') + item
        return str(len(seen)), compact_range(min(values), max(values), 12), text or '—'

    def isolated(workload, code=None):
        """Row for one workload window; @code None picks that window's most frequent EXITCODE."""
        w = windows.get((workload, 'delta'))
        if w and code is None and w['exits']:
            code = max(w['exits'], key=lambda e: e['count'])['exitcode']
        e = next((e for e in w['exits'] if e['exitcode'] == code), None) if w else None
        if e is None:
            name = f'{code:X}h {results.exit_name(code)}' if code is not None else 'no exits'
            return dict(label=f'{name} ({workload})', value=None, rng='—', rows='1' if w else '0', users='—')
        n, unit = units[workload]
        return dict(label=f'{code:X}h {results.exit_name(code)} ({workload})', value=micro(e), rng='—', rows='1',
                    users=f'{workload} {number(e["count"] / n)}/{unit}')

    def whole(code, label=None):
        e = total.get(code)
        rows, rng, heavy = users(code)
        return dict(label=label or f'{code:X}h {results.exit_name(code)}', value=micro(e) if e else None, rng=rng,
                    rows=rows, users=heavy)

    ranked = sorted((e for code, e in total.items() if code not in (0x78, 0x64, 0x18)), key=lambda e: -e['cycles'])
    top = [whole(e['exitcode']) for e in ranked[:6]]
    top += [dict(label='(no further EXITCODE in this run)', value=None, rng='—', rows='0', users='—')] * (6 - len(top))
    filled = [isolated('cpuid_leaf1', 0x72), isolated('cpuid_leaf0', 0x72), isolated('rdtsc_lfence', 0x6e),
              isolated('qpc_read')] + top + [whole(0x64, '64h VINTR (interrupt window)'),
                                             whole(0x18, '18h CR8 write (C-visible only)')]
    step = axis_step(max([r['value'] for r in filled if r['value']] or [1.0]), 8)
    for i in range(9):  # relabel the template's 0..16 µs axis in place
        x = f'{300 + 29.5 * i:.1f}'
        for y, style in (('127', ' style="font-weight:600"'), ('608', '')):
            t.replace(f'<text class="cap" x="{x}" y="{y}" text-anchor="middle"{style}>{2 * i}</text>',
                      f'<text class="cap" x="{x}" y="{y}" text-anchor="middle"{style}>{step * i:g}</text>')
    for (y, old), row in zip(FIGURE9_ROWS, filled):
        value = number(row['value']) if row['value'] is not None else '0 exits'
        bar = ''
        if row['value']:
            width = min(row['value'] / (8 * step), 1.0) * 236.0
            bar = f'<rect class="bar" x="300.0" y="{float(y) - 11:.1f}" width="{max(width, 1.0):.1f}" height="12"/>\n  '
        t.replace(f'<text class="m b" x="26" y="{y}">{old}</text>\n  <text class="m mu" x="546" y="{y}">not measured</text>\n'
                  f'  <text class="m mu" x="604" y="{y}" dx="30">—</text>\n  <text class="m mu" x="688" y="{y}">—</text>\n'
                  f'  <text class="m mu" x="730" y="{y}">—</text>',
                  f'{bar}<text class="m b" x="26" y="{y}">{escape(fit(row["label"], 41))}</text>\n'
                  f'  <text class="m" x="546" y="{y}">{escape(fit(value, 8))}</text>\n'
                  f'  <text class="m" x="604" y="{y}">{escape(fit(row["rng"], 12))}</text>\n'
                  f'  <text class="m" x="688" y="{y}">{row["rows"]}</text>\n'
                  f'  <text class="m" x="730" y="{y}">{escape(fit(row["users"], 31))}</text>')
    for old, new in FIGURE9_HEADS:
        t.line(old, new, 100)
    # inset: per-CPUID time of the two arms on the template's 0..3 µs axis, relabelled
    ratio = {r['workload']: r for r in results.ratio_rows(timing or data)}.get('cpuid_leaf0')
    require(ratio is not None, 'cpuid_leaf0 was not run in both arms')
    hv_us, nohv_us = ratio['hv_ns_p50'] / 1e3, ratio['nohv_ns_p50'] / 1e3
    inset = axis_step(max(hv_us, nohv_us), 6)
    for i, old in enumerate(('0', '0.5', '1', '1.5', '2', '2.5', '3')):
        x = f'{200 + 105 * i:.1f}'
        t.replace(f'<text class="cap" x="{x}" y="756" text-anchor="middle">{old}</text>',
                  f'<text class="cap" x="{x}" y="756" text-anchor="middle">{inset * i:g}</text>')
    for y, klass, value in ((674, 'bar', hv_us), (718, 'nat', nohv_us)):
        width = max(value / (6 * inset) * 630.0, 1.0)
        t.replace(f'<text class="m mu" x="231.9" y="{y}" text-anchor="middle">not measured</text>',
                  f'<rect class="{klass}" x="200.0" y="{y - 11}" width="{width:.1f}" height="14"/>\n'
                  f'  <text class="m" x="{min(200 + width + 6, 760):.1f}" y="{y}">{escape(time_text(value * 1e3))}</text>')
    t.line('excess over native: not measured', f'excess over no-hv: {time_text(ratio["excess_ns"])} per CPUID', 60)
    t.replace('>hv</text><text class="cap" x="26" y="686">no AMD run recorded</text>',
              f'>hv</text><text class="cap" x="26" y="686">{"timing" if timing else "profile"} pass, nested</text>')
    t.replace('>native</text><text class="cap" x="26" y="730">no AMD run recorded</text>',
              '>no hv</text><text class="cap" x="26" y="730">1 run, VMware guest</text>')
    t.replace('>Dev-VM nested envelope on <tspan class="m">cpuid_leaf0</tspan> (hv beneath Hyper-V; none on bare metal): '
              'template only, not measured</text>',
              '>VMware nested envelope on <tspan class="m">cpuid_leaf0</tspan> (hv beneath VMware Workstation; not bare '
              'metal): one run per arm</text>')
    first, second = subtitle(data, 'keyed by EXITCODE (APM Vol. 2 App. C).', hv_label, nohv_label)
    final = data['final_dump']
    t.replace('<!-- AMD SVM equivalent of images/guest-exit-cost.svg (source SHA-256 prefix e78d98b57222). Hardware facts: '
              'AMD64 APM 24593 r3.46. Design mapping, not a run record. -->',
              f'<!-- Filled copy of the AMD template guest-exit-cost.svg, generated by lab/measurement/hvbench_figures.py. '
              f'origin={data["origin"]}; hv log sha256 {data["sources"]["hv"]["sha256"]}; serial sha256 '
              f'{data["sources"]["serial"]["sha256"]}. Hardware facts: AMD64 APM 24593 r3.46. -->')
    t.replace('>AMD SVM exit-source keys for hv host time per #VMEXIT: measurement template, no AMD data</title>',
              f'>hv host time per #VMEXIT by EXITCODE, AMD SVM: {bench_phrase(data)}</title>')
    t.replace(t.text[t.text.index('<desc id="desc">'):t.text.index('</desc>')],
              '<desc id="desc">' + escape(
                  f'{first} {second} Twelve rows give the mean hypervisor host time per exit in microseconds, keyed by '
                  f'EXITCODE only: CPUID and timer-read exits isolated by hvbench workload windows, the six EXITCODEs with '
                  f'the most host cycles over the whole run, VINTR and CR8 write. The whole run counted {final["total"]} '
                  f'exits. The inset compares the time per CPUID with and without the lab hypervisor. Every hypervisor exit '
                  f'on this bench is itself emulated by VMware: these are not bare-metal exit costs.'))
    t.replace('</tspan> hv host time per #VMEXIT: AMD exit-source keys (template, no AMD data)</text>',
              f'</tspan> hv host time per #VMEXIT by EXITCODE: AMD SVM, {bench_phrase(data)}</text>')
    t.line('AMD SVM equivalent of the Intel VT-x figure · measurement template, not a run record · AMD64 APM Vol. 2 '
           '(24593 r3.46) §15.11, §15.13 · EXITCODEs: App. C',
           first, 150)
    t.line("No AMD cohort has been measured. The Intel figure's values, ranges, row counts and exits per operation are "
           "intentionally not carried over.", second, 150)
    t.line('No data marks are drawn: bars, per-row dots, min–max ranges and the inset bars appear only once an AMD run is '
           'recorded.',
           f'Whole run: {final["total"]} exits counted by the run loop and by the table (equal); TSC rate '
           f'{number(hz / 1e6)} MHz from the run\'s reference clock.', 170)
    t.line('Host time = L0 handling between #VMEXIT and the next VMRUN. Nothing in this figure is a measurement: every row is '
           'an empty slot.',
           'Host time = C dispatch between #VMEXIT and the next VMRUN call (entry stub excluded), mean per exit. ROW RANGE and '
           'ROWS: the workload windows.', 170)
    t.line("Rows mirror the Intel figure's exit sources, re-keyed by AMD EXITCODE (APM Vol. 2 App. C); an AMD run may rank "
           "other sources higher.",
           'Rows are re-keyed to what this profile resolves: EXITCODE only (APM Vol. 2 App. C). MSR index, CPUID leaf and '
           'INTR vector are not split.', 170)
    t.line('Hyper-V synthetic MSRs (4000_00xxh) lie outside the three MSRPM ranges and always intercept (APM §15.11): 7Ch, '
           'EXITINFO1 = 1 for WRMSR.',
           'VMware Workstation nested bench: every hv exit is itself emulated by VMware. These are not bare-metal exit '
           'costs.', 170)
    t.line('PRED_CMD (MSR 49h) is inside MSRPM range 1 and can be passed through; its row then has no exits. CPUID exits only '
           'when its intercept is set (72h).',
           'CR8 exits retired inside the entry stub are not counted (C-visible exits only). CPUID exits only when its '
           'intercept is set (72h).', 170)
    t.finish(out_path)
    return filled


def fill_all(data, template_dir, out_dir, hv_label, nohv_label, timing=None, timing_label=None):
    """Write the filled figures and return their paths. @data: the profile pass, or a timing pass
    when there is no profile pass (then Figure 9 is not written). @timing: an optional timing
    pass of the same benchmark; Figures 7 and 8 and the Figure 9 inset then come from it."""
    template_dir, out = Path(template_dir).resolve(), Path(out_dir).resolve()
    require(out != template_dir, 'refusing to write into the template directory')
    require(timing is None or (timing['profile'] != 'on' and timing['origin'] == data['origin'] and timing_label),
            'the timing pass must be a profile=off/unavailable run of the same origin, with its own label')
    for label in (hv_label, nohv_label) + ((timing_label,) if timing else ()):
        require(0 < len(label) <= LABEL_CHARS and re.fullmatch(r'[\w.\-+ ]+', label),
                f'run label {label!r}: 1..{LABEL_CHARS} characters of letters, digits, . - + _ and space')
    out.mkdir(parents=True, exist_ok=True)
    suffix = 'synthetic' if data['origin'] == 'synthetic' else 'vmware-nested'
    timed, timed_label = (timing, timing_label) if timing else (data, hv_label)
    paths = []
    for name, fill in (('guest-benchmark', figure7), ('guest-benchmark-20261026', figure8)):
        paths.append(out / f'{name}.{suffix}.svg')
        fill(timed, template_dir, paths[-1], timed_label, nohv_label)
    if data['profile'] == 'on':
        paths.append(out / f'guest-exit-cost.{suffix}.svg')
        figure9(data, template_dir, paths[-1], hv_label, nohv_label, timing)
    return paths


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--hv-log', required=True)
    parser.add_argument('--nohv-log', required=True)
    parser.add_argument('--serial', required=True)
    parser.add_argument('--origin', required=True, choices=results.ORIGINS)
    parser.add_argument('--hv-label', required=True, help='run directory name of the hv arm')
    parser.add_argument('--nohv-label', required=True, help='run directory name of the no-hv arm')
    parser.add_argument('--template-dir', required=True)
    parser.add_argument('--out-dir', required=True)
    parser.add_argument('--hv-index', type=int)
    parser.add_argument('--nohv-index', type=int)
    parser.add_argument('--timing-hv-log', help='hvbench --no-profile output of a separate hv boot')
    parser.add_argument('--timing-serial', help='serial log of that boot')
    parser.add_argument('--timing-label', help='run directory name of that boot')
    parser.add_argument('--timing-hv-index', type=int)
    args = parser.parse_args()
    data = results.load(args.hv_log, args.nohv_log, args.serial, args.origin, args.hv_index, args.nohv_index)
    results.write_outputs(data, args.out_dir)
    timing = None
    if args.timing_hv_log:
        require(args.timing_serial and args.timing_label, '--timing-hv-log needs --timing-serial and --timing-label')
        timing = results.load(args.timing_hv_log, args.nohv_log, args.timing_serial, args.origin,
                              args.timing_hv_index, args.nohv_index)
        results.write_outputs(timing, args.out_dir)
    for path in fill_all(data, args.template_dir, args.out_dir, args.hv_label, args.nohv_label, timing,
                         args.timing_label):
        print(path)


if __name__ == '__main__':
    main()
