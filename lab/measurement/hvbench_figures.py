"""Fill copies of the three AMD measurement templates from one checked hvbench run pair or cohort.

Templates (read-only): guest-benchmark.svg (Figure 7), guest-benchmark-20261026.svg (Figure 8),
guest-exit-cost.svg (Figure 9). Output: new files <name>.vmware-nested.svg (or .synthetic.svg)
in --out-dir, never the template directory. Every value comes from hvbench_results.load();
each figure states that the numbers are from a VMware Workstation nested bench, not bare metal.

Timing and profiling stay separate. Figures 7 and 8 (times, ratios) are filled from the timing
pass when one is given (--timing-hv-log: hvbench --no-profile, ideally above a hypervisor built
with HV_WITH_EXIT_PROFILE=0) and otherwise from the profile pass, and say which on the figure.
Figure 9 (exits and host time per exit) is filled only from a profile pass.

One run per arm (a run pair): a row's value is that process's batch p50 and its range the
batch minimum and maximum; nothing is classified. Several runs per arm (a cohort: repeat
--hv-log with --serial, and --nohv-log): a row's value is the median of the per-run p50s and
its range their minimum and maximum; Figures 7 and 8 draw every run, and Figure 8 classifies
each row by the bootstrap its card states (hvbench_results.classify: 10000 resamples of the
runs, fixed seed, so the same logs always give the same classes). Figure 9 then shows the
median over the profile runs.

--provenance FILE (one per pair, in the order of the logs) and --require-provenance are those
of hvbench_results.py: the files are checked against the runs of every loaded pass before a
figure is written and embedded in the manifests. One card line of Figure 8 says whether a
provenance file was recorded; Figures 7 and 9 have no line for it.

The templates are matched literally. A template whose SHA-256 is not the one this table was
written against, or a line that is not found exactly once, stops the fill: the replacement
table has to be re-derived, not guessed.
"""
import argparse
import hashlib
import math
from pathlib import Path
import re
import sys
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
# ("not recorded" is not among them: a card keeps or prints it for a fact the logs do not hold.)
STALE = ('not measured', 'no AMD data', 'Nothing in this figure is a measurement', 'No AMD cohort',
         'no AMD run recorded', 'No data marks are drawn', 'measurement template',
         'Contains no measured data', 'Design mapping, not a run record', 'template only')
CARD_CHARS = 47   # 296 px card at 11.5 px text
PROFILE_LINES = {'on': 'Timed WITH the exit profile running (slot 33)',
                 'off': 'Timed with no slot-33 request (profile unused)',
                 'unavailable': 'Timed with slot 33 refused (profile absent)'}
LABEL_CHARS = 48  # a run label inside the 12 px subtitle line
LEGEND_CHARS = 140  # the marks legend of Figures 7 and 8 ends before the "1× =" key at x = 842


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
    if data['cohort']:
        second = (f'hv: {len(data["hv_runs"])} boots ({hv_label}) · no-hv: {len(data["nohv_runs"])} boots '
                  f'({nohv_label}) · 1 process per boot')
    else:
        second = f'hv run: {hv_label} · no-hv run: {nohv_label} · one boot and one process per arm.'
    return first, second


def vcpus(data):
    return f'vCPUs: hv {data["hv"]["run"]["cpus"]}, no-hv {data["nohv"]["run"]["cpus"]}'


def layer_text(data):
    """What the hv arm adds to the control's machine. In place, Windows keeps the machine's devices; only the
    serial port of the hypervisor's log is a model there (firmware/ip_uart.h). An image can hide PCI devices
    as well (firmware/ip_pci_hide.h)."""
    serial = data['serial']
    return 'The hv arm adds a second virtualization layer and ' + (
        'its own device model.' if not serial['in_place'] else
        'hides PCI devices from Windows.' if serial['hidden'] else 'a model of its log port.')


def devices_text(data):
    """The card line on the shape of the two arms."""
    serial = data['serial']
    return vcpus(data) + ('; devices differ' if not serial['in_place'] else
                          '; some PCI devices hidden' if serial['hidden'] else '; same devices but log port')


def exits_line(t, data):
    """The caption on the exits behind the rows of Figures 7 and 8. The template's is that of the emulated
    board. In place these are not intercepted (ip_state_controls() in firmware/ip_state.h)."""
    if data['serial']['in_place']:
        t.line('AMD exit sources behind these workloads are keyed in Figure 9 (guest-exit-cost): CPUID 72h, MSR 7Ch, '
               'INTR 60h, VMMCALL 81h, VINTR 64h.',
               'In place CPUID, RDTSC and maskable interrupts are not intercepted. This image has no exit profile, so '
               'there is no Figure 9.', 170)


def source_text(data, roles=('hv', 'nohv', 'serial')):
    """The SHA-256 of every input of @roles, for the comment at the top of a filled figure."""
    names = {'hv': 'hv log', 'nohv': 'no-hv log', 'serial': 'serial'}
    parts = []
    for role in roles:
        runs = data['nohv_runs'] if role == 'nohv' else data['hv_runs']
        parts.append(f'{names[role]} sha256 ' + ', '.join(run['sources'][role]['sha256'] for run in runs))
    return '; '.join(parts)


def arm_runs(data, arm):
    """The HVBENCH_RUN records of the runs of @arm ('hv' or 'nohv'), in command-line order."""
    return [run[arm]['run'] for run in data[arm + '_runs']]


def first_fit(limit, *options):
    """The first of @options that fits a card line."""
    for text in options:
        if len(text) <= limit:
            return text
    require(False, f'{options[-1]!r} exceeds {limit} characters')


def boots_line(data, arm):
    """How many boots and processes the arm's numbers come from, and which hvbench build."""
    run = arm_runs(data, arm)[0]
    named = run.get('rev', 'unknown') != 'unknown'  # a build outside a checkout prints rev=unknown
    build = f'hvbench {run["rev"]}' if named else 'hvbench log ' + data['sources'][arm]['sha256'][:8]
    if data['cohort']:
        boots = len(data[arm + '_runs'])
        return first_fit(CARD_CHARS, f'{boots} boots, 1 process each; {build}',
                         f'{boots} boots, 1 process each; hvbench {run["rev"][:12]}…', f'{boots} boots, 1 process each')
    return first_fit(CARD_CHARS, f'1 boot, 1 process, {build}', '1 boot, 1 process')


def windows_line(data, arm):
    """Windows version as hvbench read it (RtlGetVersion) and the guest uptime when each run began."""
    runs = arm_runs(data, arm)
    seconds = [run['uptime_ms'] / 1000 for run in runs]
    low, high = f'{min(seconds):.0f}', f'{max(seconds):.0f}'
    uptime = f'up {low if low == high else low + "–" + high} s at start'
    version = runs[0].get('windows', 'not recorded')
    return first_fit(CARD_CHARS, f'Windows {version}; {uptime}', f'Windows {version}')


def machine_line(data, arm):
    """Processors and memory Windows reports to hvbench, and the QPC rate."""
    run = arm_runs(data, arm)[0]
    memory = f'{run["mem_mb"]} MiB' if run.get('mem_mb') else 'memory not recorded'
    return first_fit(CARD_CHARS, f'{run["cpus"]} CPU, {memory}; QPC {run["qpc_hz"]} Hz', f'{run["cpus"]} CPU, {memory}')


def shape_line(data):
    """Figure 8's "VP count, memory, Windows build" line, hv value / no-hv value."""
    hv, nohv = arm_runs(data, 'hv')[0], arm_runs(data, 'nohv')[0]
    cpus = f'vCPU {hv["cpus"]}/{nohv["cpus"]}'
    if not all(run.get('mem_mb') and run.get('windows') not in (None, 'unknown') for run in (hv, nohv)):
        return first_fit(CARD_CHARS, f'hv/no-hv: {cpus}; memory, build not recorded',
                         f'{cpus}; incomplete memory/build')
    builds = [run['windows'].rpartition('.')[2] for run in (hv, nohv)]
    build = builds[0] if builds[0] == builds[1] else '/'.join(builds)
    rest = f'{cpus}, MiB {hv["mem_mb"]}/{nohv["mem_mb"]}, build {build}'
    return first_fit(CARD_CHARS, 'hv/no-hv: ' + rest, rest)


def non_ratio(data):
    """results.other_rows() keyed by (workload, arm)."""
    return {(o['workload'], o['arm']): o for o in results.other_rows(data)}


def idle_rate(run):
    """Exits per second of one hv run's idle_sleep window, or None without a profile. With several
    vCPUs tsc_elapsed is that of the vCPU that closed the window; if it was halted at the MARK its
    span begins at its next entry, so the window's length is taken from the reference clock."""
    idle = run['windows'].get(('idle_sleep', 'delta'))
    if not idle or not idle['tsc_elapsed'] or not run['tsc_hz']:
        return None
    if 'vcpus' in idle:
        return idle['total_exits'] * results.REF_HZ / idle['ref_100ns']
    return idle['total_exits'] / (idle['tsc_elapsed'] / run['tsc_hz'])


def late_rounds(data):
    """arm -> results.wake_totals() of each arm with late wake-ups, for the row ipi_wake_pingpong."""
    totals = {arm: results.wake_totals(results.wake_rounds(run[arm]) for run in data[arm + '_runs']) for arm in ('hv', 'nohv')}
    return {arm: t for arm, t in totals.items() if t and t['rounds_late']}


def late_mark(data, row, arm):
    """'*' behind the time of an arm with late wake-ups; the cell has no room for more, late_note() says the rest."""
    return '*' if row['workload'] == results.WAKE_ROW and arm in late_rounds(data) else ''


def late_note(data, rows, line, limit):
    """@line, a note of at most @limit characters, with what the '*' means behind it if a row carries one."""
    late = late_rounds(data)
    if not late or not any(r['workload'] == results.WAKE_ROW for r in rows):
        return line
    bound = f'{next(iter(late.values()))["round_bound_ns"] / 1e6:g} ms'
    counts = ', '.join(f'{"no-hv" if arm == "nohv" else arm} {t["rounds_late"]} of {t["units"]}' for arm, t in late.items())
    return first_fit(limit, f'{line} * = rounds above {bound}: {counts}.',
                     f'{line} * = rounds above {bound}: {counts.replace(" of ", "/")}.',
                     f'{line} * = some rounds above {bound}: workload CSV.')


DIAMOND = {'slower': 'msg', 'faster': 'mhv', 'unresolved': 'mun'}  # template classes of Figure 8's median marker


def row_marks(row, y, x_one, per_decade, x_min, x_max, classified):
    """SVG marks of one row on the template's log axis, where 1× is the no-hv value.
    Run pair: one circle at the ratio, hollow when it lies beyond the axis.
    Cohort: a band over the no-hv per-run p50s with a tick per run, a whisker over the hv
    per-run p50s with a point per run, and a diamond at the ratio of the medians; a mark
    beyond the axis is drawn at its edge. @classified: the diamond's class says how
    hvbench_results.classify() classed the row (Figure 8); otherwise it is plain (Figure 7)."""
    cy, base = float(y) - 4, row['nohv_ns_p50']

    def x(value):
        return min(max(x_one + per_decade * math.log10(value / base), x_min), x_max)

    if row['hv_runs'] == 1 and row['nohv_runs'] == 1:
        at = x_one + per_decade * math.log10(row['ratio'])
        return [f'<circle class="{"mhv" if x_min <= at <= x_max else "mun"}" cx="{x(row["hv_ns_p50"]):.1f}" '
                f'cy="{cy:.1f}" r="3.5"/>']
    low, high, at = x(row['nohv_ns_min']), x(row['nohv_ns_max']), x(row['hv_ns_p50'])
    marks = [f'<rect class="nat" x="{low:.1f}" y="{cy - 5:.1f}" width="{max(high - low, 1.0):.1f}" height="10"/>']
    marks += [f'<rect class="natd" x="{x(p) - 0.5:.1f}" y="{cy - 5:.1f}" width="1" height="10"/>'
              for p in row['nohv_run_p50s']]
    marks.append(f'<line class="whk" x1="{x(row["hv_ns_min"]):.1f}" x2="{x(row["hv_ns_max"]):.1f}" '
                 f'y1="{cy:.1f}" y2="{cy:.1f}"/>')
    marks += [f'<circle class="dot" cx="{x(p):.1f}" cy="{cy:.1f}" r="2.5"/>' for p in row['hv_run_p50s']]
    marks.append(f'<path class="{DIAMOND[row["classification"]] if classified else "mhv"}" '
                 f'd="M{at:.1f} {cy - 4.5:.1f} L{at + 4.5:.1f} {cy:.1f} L{at:.1f} {cy + 4.5:.1f} L{at - 4.5:.1f} {cy:.1f} Z"/>')
    return marks


def fill_ratio_rows(t, rows, cells, x_one, per_decade, x_min, x_max, classified=False):
    """Fill the measured workload rows of Figure 7/8. @cells(row, y) -> [(old, new)] literal pairs."""
    done = 0
    for row in rows:
        m = re.search(rf'<text class="m b" x="26" y="([0-9.]+)">{re.escape(row["workload"])}</text>', t.text)
        if not m:
            continue  # hvbench has a workload the figure has no row for: listed in the CSV only
        y = m[1]
        for old, new in cells(row, y):
            t.replace(old, new)
        marks = row_marks(row, y, x_one, per_decade, x_min, x_max, classified)
        t.replace(f'<text class="m" x="940" y="{y}" text-anchor="end">',
                  '\n  '.join(marks) + f'\n  <text class="m" x="940" y="{y}" text-anchor="end">')
        done += 1
    return done


def figure7(data, template_dir, out_path, hv_label, nohv_label, profile=None):
    """Use timing-pass rows when available; only the idle exit rate comes from a separate profile."""
    t = Template(template_dir, 'guest-benchmark.svg')
    rows = results.ratio_rows(data)
    x_one, per_decade = log_axis(t.text, t.name)

    def cells(row, y):
        dash = '<text class="m mu" x="{x}" y="{y}" text-anchor="{a}">—</text>'
        value = '<text class="m" x="{x}" y="{y}" text-anchor="{a}">{v}</text>'
        return [(dash.format(x=252, y=y, a='start'),
                 value.format(x=252, y=y, a='start', v=range_text(row['hv_ns_p50'], row['hv_ns_min'], row['hv_ns_max'])
                              + late_mark(data, row, 'hv'))),
                (dash.format(x=420, y=y, a='start'),
                 value.format(x=420, y=y, a='start',
                              v=range_text(row['nohv_ns_p50'], row['nohv_ns_min'], row['nohv_ns_max'])
                              + late_mark(data, row, 'nohv'))),
                (dash.format(x=940, y=y, a='end'),
                 value.format(x=940, y=y, a='end', v=ratio_text(row['ratio'])))]

    done = fill_ratio_rows(t, rows, cells, x_one, per_decade, 576.0, 900.0)
    require(done, 'no hvbench workload matches a Figure 7 row')
    first, second = subtitle(data, f'{done} of 38 rows comparable.', hv_label, nohv_label)
    idle_sources = f'; idle profile: {source_text(profile, ("hv", "serial"))}' if profile else ''
    hv, nohv, cohort = data['hv']['run'], data['nohv']['run'], data['cohort']
    counts = f'hv {len(data["hv_runs"])}, no-hv {len(data["nohv_runs"])}'
    t.replace('<!-- AMD SVM measurement template derived from images/guest-benchmark.svg (source SHA-256 prefix '
              '3e369f9ecfcf). Contains no measured data. -->',
              f'<!-- Filled copy of the AMD template guest-benchmark.svg, generated by lab/measurement/hvbench_figures.py. '
              f'origin={data["origin"]}; {source_text(data)}{idle_sources}. -->')
    t.replace('>Physical guest benchmark, hv versus native: AMD SVM measurement template</title>',
              f'>Guest benchmark, hv versus no hv, AMD SVM: {bench_phrase(data)}</title>')
    t.replace(t.text[t.text.index('<desc id="desc">'):t.text.index('</desc>')],
              '<desc id="desc">' + escape(
                  f'{first} {second} {done} of the 38 ratio rows carry '
                  + ('the median of the per-run hvbench batch medians with the smallest and largest of them'
                     if cohort else 'the hvbench batch median with its minimum and maximum') +
                  ' for Windows above the lab hypervisor and for Windows on VMware '
                  'without it, and their ratio on a logarithmic axis. Dashes mean no comparison. Both arms are '
                  'VMware guests: nested-bench numbers, not bare metal.'))
    t.replace('</tspan> Physical guest benchmark, hv versus native: AMD template (no AMD data)</text>',
              f'</tspan> Guest benchmark, hv versus no hv: AMD SVM, {bench_phrase(data)}</text>')
    t.line('AMD SVM equivalent of the Intel VT-x figure · measurement template, not a run record · 38 ratio rows and '
           '3 non-ratio rows kept, every value removed.', first, 150)
    t.line("No AMD cohort has been measured. The Intel figure's times, ranges, ratios and run points are "
           "intentionally not carried over.", second, 150)
    def card(klass, x, y, old, new):
        t.replace(f'<text class="{klass}" x="{x}" y="{y}" style="font-size:11.5px">{old}</text>',
                  f'<text class="{klass}" x="{x}" y="{y}" style="font-size:11.5px">{escape(fit(new, CARD_CHARS))}</text>')

    t.line('Package, processes, boots: not recorded', boots_line(data, 'hv'), CARD_CHARS)
    t.line('Boot time: not recorded', windows_line(data, 'hv'), CARD_CHARS)
    t.line('Preflight CPU load: not recorded', f'{hv["batches"]} batches per row, target {hv["target_ms"]} ms each',
           CARD_CHARS)
    card('t0', 30, '174.5', 'VBS status and services: not recorded', machine_line(data, 'hv'))
    t.line('Ping, Selftest, acknowledgement: not run', PROFILE_LINES[data['profile']], CARD_CHARS)
    card('t0', 30, '205.5', 'Timing oracles: not run', rdtsc_fact(data))
    t.line('hv arm (L0 hv present)', 'hv arm (lab hypervisor below Windows)', CARD_CHARS)
    t.line('Native arm (no hv L0)', 'No-hv arm (Windows on VMware, hv absent)', CARD_CHARS)
    t.line('NATIVE  median [min–max]', 'NO-HV  median [min–max]', 24)
    t.line('NATIVE', 'NO-HV', 6)
    no_hv_axis(t)
    t.line('Windows Hyper-V presence: not recorded', f'CPUID hypervisor vendor: {nohv.get("hv_vendor", "none")}', CARD_CHARS)
    t.line('Boot time, processes: not recorded', boots_line(data, 'nohv'), CARD_CHARS)
    t.line('Initial CPU load: not recorded', windows_line(data, 'nohv'), CARD_CHARS)
    card('thw', 342, '174.5', 'VBS status and services: not recorded', machine_line(data, 'nohv'))
    t.line('Client hash (same in both arms): not recorded', 'Wire answered NOHV: no lab hypervisor below', CARD_CHARS)
    card('thw', 342, '205.5', 'Timing oracles: not run',
         f'{nohv["batches"]} batches per row, target {nohv["target_ms"]} ms each')
    t.line('Machine, LP count, measured and peer LP: none', 'NESTED under VMware Workstation: not bare metal', CARD_CHARS)
    t.line('Quiet qualification: not done', f'Runs: {counts}; not quiet-qualified' if cohort else
           'One run per arm: no spread across boots', CARD_CHARS)
    t.line('Start-uptime matching, ABBA order: not done', devices_text(data), CARD_CHARS)
    t.line('Ranges would be process-p50 spread, not CIs', '[min–max] = spread of the per-run p50s, not CIs' if cohort else
           '[min–max] = batch spread in one process', CARD_CHARS)
    # non-ratio rows
    extra = non_ratio(data)

    def cell(o):
        return '—' if o is None else 'not run' if o['state'] == 'unsupported' else \
            range_text(o['ns_p50'], o['ns_min'], o['ns_max'])

    large = [extra.get(('mem_first_touch_large_page', arm)) for arm in ('hv', 'nohv')]
    if any(large):  # hvbench tried the row: its time, or why this machine could not run it
        t.replace('<text class="m" x="250" y="1038">—</text>', f'<text class="m" x="250" y="1038">{escape(cell(large[0]))}</text>')
        t.replace('<text class="m mu" x="440" y="1038">—</text>',
                  f'<text class="m mu" x="440" y="1038">{escape(cell(large[1]))}</text>')
        reasons = '; '.join(f'{arm}: {o["reason"]}' for arm, o in zip(('hv', 'no-hv'), large)
                            if o and o['state'] == 'unsupported')
        t.replace('<text class="cap" x="520" y="1038">—</text>',
                  f'<text class="cap" x="520" y="1038">{escape(fit(reasons or "no ratio: not a ratio row", 72))}</text>')
    ping, wire = extra.get((results.PING, 'hv')), next(
        (w for w in data['hv']['workloads'] if w['workload'] == 'wire_xprof_read'), None)
    if ping and ping['state'] == 'measured':
        t.replace('<text class="m" x="250" y="1058">—</text>', f'<text class="m" x="250" y="1058">{escape(cell(ping))}</text>')
        t.line('no native counterpart: without hv there is nothing to ping, so no ratio',
               'hv only: slot-32 exit count, one serial receipt per request; no ratio', 72)
    else:  # a log older than the hypercall_ping row: the profile reader's requests are what it has
        t.line('hypercall_ping', 'wire_xprof_read', 26)
        t.replace('<text class="m" x="250" y="1058">—</text>',
                  f'<text class="m" x="250" y="1058">{escape(time_text(wire["qpc_ns"] / wire["units"]) + "/request") if wire else "—"}</text>')
        t.line('no native counterpart: without hv there is nothing to ping, so no ratio',
               'hv only: slot-33 read incl. one debug serial receipt per request', 72)
    t.line('idle_exit_profile', 'idle_sleep window', 26)
    rates = [rate for rate in map(idle_rate, (profile or data)['hv_runs']) if rate is not None]
    idle_text = f'{number(results.median(rates))} exits/s' if rates else '—'
    if len(rates) > 1:
        idle_text += f' [{number(min(rates))}–{number(max(rates))}]'
    t.replace('<text class="m" x="250" y="1078">—</text>', f'<text class="m" x="250" y="1078">{escape(idle_text)}</text>')
    t.line('hv-only idle window; not a workload ratio', 'Profile pass: Sleep window, exits/s; not a ratio' if rates else
           'No idle profile supplied', 72)
    t.line('No data marks are drawn: native bands, hv process points and ratio markers appear only once an AMD run is recorded.',
           'Band, ticks = no-hv per-run p50s; whisker, points = hv per-run p50s; diamond = ratio; all ÷ no-hv median. '
           'Axis edge = beyond it.' if cohort else
           'Filled marker = hv ÷ no-hv ratio of the batch p50s; hollow marker = off the axis (value in the RATIO column).',
           LEGEND_CHARS)
    t.line('Ratio = median of the hv process p50s ÷ median of the native process p50s. Values would be batch-average ns per '
           'named unit, scaled for display.',
           'Ratio = median of the hv per-run p50s ÷ median of the no-hv per-run p50s, one process per boot. Values are '
           'batch-average time per named unit (QPC).' if cohort else
           'Ratio = hv batch p50 ÷ no-hv batch p50, one process per arm. Values are batch-average time per named unit from '
           'QueryPerformanceCounter.', 170)
    t.line('Nothing in this figure is a measurement: every cell is an empty slot. Row order follows the Intel figure; it is '
           'not an AMD ranking.',
           late_note(data, rows, 'Dash = no comparison; see workload CSV for unsupported rows. Row order follows the Intel '
                                 'figure.', 170), 170)
    t.line('Workload and idle profile passes are separate and are not subtracted from timing; profile host-time totals are '
           'not guest latency.',
           'Profile windows bracket the batches; hypercall_ping times wire requests. Profile host-time totals are not guest latency.'
           if data['profile'] == 'on' else
           'Timing pass: no exit profiling. ' + ('The exits behind a row are not known.' if data['serial']['in_place'] else
                                                 'Exit attribution requires a separate profile pass.'),
           170)
    exits_line(t, data)
    t.line('hv is a type-1 hypervisor: both arms run on the same bare-metal machine. Record boots, processes, quiet '
           'qualification, Windows Hyper-V presence and VBS services per arm.',
           'Both arms ran as VMware Workstation guests on one host: nested-bench numbers, not bare metal. '
           + layer_text(data), 175)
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
    return 'RDTSC: ≥1 exit/op in first profile run' if hits >= units else 'RDTSC: <1 exit/op in first profile run'


def figure8(data, template_dir, out_path, hv_label, nohv_label):
    t = Template(template_dir, 'guest-benchmark-20261026.svg')
    rows = results.ratio_rows(data)
    x_one, per_decade = log_axis(t.text, t.name)

    def cells(row, y):
        dash = '<text class="m mu" x="{x}" y="{y}" text-anchor="end">—</text>'
        value = '<text class="m" x="{x}" y="{y}" text-anchor="end">{v}</text>'
        excess = ('+' if row['excess_ns'] >= 0 else '−') + time_text(abs(row['excess_ns']))
        return [(dash.format(x=318, y=y),
                 value.format(x=318, y=y, v=time_text(row['nohv_ns_p50']) + late_mark(data, row, 'nohv'))),
                (dash.format(x=388, y=y),
                 value.format(x=388, y=y, v=time_text(row['hv_ns_p50']) + late_mark(data, row, 'hv'))),
                (dash.format(x=458, y=y), value.format(x=458, y=y, v=fit(excess, 10))),
                (dash.format(x=940, y=y), value.format(x=940, y=y, v=ratio_text(row['ratio'])))]

    cohort, n, m = data['cohort'], len(data['hv_runs']), len(data['nohv_runs'])
    done = fill_ratio_rows(t, rows, cells, x_one, per_decade, 492.0, 900.0, classified=cohort)
    require(done, 'no hvbench workload matches a Figure 8 row')
    first, second = subtitle(data, f'{done} of 38 rows comparable.', hv_label, nohv_label)
    drawn = [r for r in rows if f'>{r["workload"]}</text>' in t.text]
    partial = [o for o in results.other_rows(data)
               if o['state'] == 'measured' and results.ROW_CONTRACT[o['workload']][1]]
    if partial:  # ratio rows one arm measured and the other reported unsupported (rdtscp, tsc_cross_lp_monotonic)
        row = partial[0]
        arm = 'no-hv' if row['arm'] == 'nohv' else 'hv'
        text = f'{row["workload"]}: {arm} only, no comparison'
        if len(partial) > 1 or len(text) > CARD_CHARS:
            text = f'{len(partial)} ratio row(s) in one arm only: no comparison'
        t.line('No regression statement can be made', text, CARD_CHARS)
    classes = {k: sum(r['classification'] == k for r in drawn) for k in DIAMOND}
    t.replace('<!-- AMD SVM measurement template derived from images/guest-benchmark-20261026.svg (source SHA-256 prefix '
              '2e65e2697c94). Contains no measured data. -->',
              f'<!-- Filled copy of the AMD template guest-benchmark-20261026.svg, generated by '
              f'lab/measurement/hvbench_figures.py. origin={data["origin"]}; {source_text(data)}. -->')
    t.replace('>Guest benchmark template: hv overhead versus native on AMD SVM (no AMD data)</title>',
              f'>hv overhead versus no hv on AMD SVM: {bench_phrase(data)}</title>')
    t.replace(t.text[t.text.index('<desc id="desc">'):t.text.index('</desc>')],
              '<desc id="desc">' + escape(
                  f'{first} {second} {done} of the 38 workload rows carry the hvbench batch median per unit without the lab '
                  f'hypervisor, with it, the excess, and the ratio on a logarithmic axis. Dashes mean no comparison. '
                  + (f'Each value is the median of the per-run medians ({n} hv runs, {m} no-hv runs). Rows are classified '
                     f'by a bootstrap over the runs with a fixed seed: {classes["slower"]} slower, {classes["faster"]} '
                     f'faster, {classes["unresolved"]} unresolved; unresolved is not equivalence. ' if cohort else
                     'No row is classified: there is one run per arm. ') +
                  'Both arms are VMware guests: nested-bench numbers, not bare metal.'))
    t.replace('</tspan> hv overhead versus native: AMD benchmark template (no AMD data)</text>',
              f'</tspan> hv overhead versus no hv: AMD SVM, {bench_phrase(data)}</text>')
    t.line('AMD SVM equivalent of the Intel VT-x figure · measurement template, not a run record · 38 workload rows kept, '
           'every value removed.', first, 150)
    t.line("No AMD cohort has been measured. The Intel figure's times, ratios, run points and classifications are "
           "intentionally not carried over.", second, 150)
    t.line('NATIVE', 'NO-HV', 6)
    no_hv_axis(t)
    rev = arm_runs(data, 'hv')[0].get('rev')
    t.line('hv group (no AMD runs recorded)', f'hv group ({n} runs, VMware nested)' if cohort else
           'hv group (1 run, VMware nested)', CARD_CHARS)
    t.line('Source, build kind, profile: not recorded',
           first_fit(CARD_CHARS, f'hvbench {rev}; hashes in the manifest', f'hvbench {rev}',
                     f'hvbench {rev[:12]}…; see manifest') if cohort else
           'hvbench log sha256 ' + data['sources']['hv']['sha256'][:16], CARD_CHARS)
    t.replace('<text class="t0" x="30" y="143.5" style="font-size:11.5px">Runs: none</text>',
              f'<text class="t0" x="30" y="143.5" style="font-size:11.5px">Runs: {n} (one boot each, one process)</text>'
              if cohort else
              '<text class="t0" x="30" y="143.5" style="font-size:11.5px">Runs: 1 (one boot, one process)</text>')
    # the restore receipt is part of a provenance file (hvbench_results.check_provenance); without one nothing states it
    t.line('Fresh restore per run; per-run p50 per row', ('Per-run p50 per row; ' if cohort else 'Batch p50 only; ') +
           ('provenance recorded' if data['provenance'] else 'provenance not recorded'), CARD_CHARS)
    t.line('Type-1 target: bare metal; nested is dev-only', 'NESTED under VMware: a development check', CARD_CHARS)
    t.line('Earlier-package comparison: none', PROFILE_LINES[data['profile']], CARD_CHARS)
    t.line('Native group (no AMD runs recorded)', f'No-hv group ({m} runs, VMware guest)' if cohort else
           'No-hv group (1 run, VMware guest)', CARD_CHARS)
    t.line('Native = same bare-metal machine, hv absent', 'No-hv = Windows on VMware hardware, hv absent', CARD_CHARS)
    t.replace('<text class="thw" x="342" y="143.5" style="font-size:11.5px">Runs: none</text>',
              f'<text class="thw" x="342" y="143.5" style="font-size:11.5px">Runs: {m} (one boot each, one process)</text>'
              if cohort else
              '<text class="thw" x="342" y="143.5" style="font-size:11.5px">Runs: 1 (one boot, one process)</text>')
    t.line('VP count, memory, Windows build: not recorded', shape_line(data), CARD_CHARS)
    if not cohort:  # one log per arm: its hash fits here; a cohort's hashes are in the manifest and the line stays
        t.line('Secure Boot and SVM exposure: not recorded', 'hvbench log sha256 ' + data['sources']['nohv']['sha256'][:16],
               CARD_CHARS)
    t.line('Outer host and excluded runs: not recorded', 'VMware; tool excludes no runs', CARD_CHARS)
    spread = results.saturation(data)
    if spread:
        saturation = first_fit(CARD_CHARS,
                               f'compute_splitmix max÷min: hv {ratio_text(spread["hv"])}, no-hv {ratio_text(spread["nohv"])}',
                               f'SplitMix max÷min (hv/no-hv) {spread["hv"]:.2g}/{spread["nohv"]:.2g}')
    else:
        saturation = 'compute_splitmix: no cohort range'
    t.line('Saturation check on compute_splitmix: not run', saturation, CARD_CHARS)
    t.line('38 rows: none classified (no AMD cohort)',
           f'{len(drawn)} rows: {classes["slower"]} slower, {classes["faster"]} faster, {classes["unresolved"]} unresolved'
           if cohort else '38 rows: none classified (1 run per arm)', CARD_CHARS)
    t.line('Run counts per arm: none recorded', f'Run counts per arm: hv {n}, no-hv {m}', CARD_CHARS)
    if not cohort:  # the cohort keeps the card's own statement of the bootstrap
        t.line('10000 run resamples; no multiplicity correction', 'Not applied here: needs several runs per arm', CARD_CHARS)
    t.replace('Method and limits: <tspan class="m">docs/performance/benchmarks.md</tspan> § Guest benchmark.</text>',
              'Method: <tspan class="m">lab/guest/hvbench.c</tspan>; data: <tspan class="m">hvbench-ratios.*.csv</tspan> '
              'beside this file.</text>')
    t.line('No data marks are drawn: native bands, hv run points and median markers appear only once an AMD run is recorded.',
           'Filled diamond = median resolved slower or faster, hollow = not resolved; band, ticks = no-hv runs; points = hv '
           'runs; axis edge = beyond it.' if cohort else
           'Filled marker = hv ÷ no-hv ratio of the batch p50s; hollow marker = off the axis (value in the RATIO column).',
           LEGEND_CHARS)
    t.line('Ratio = median of the hv per-run p50s ÷ median of the native per-run p50s; EXCESS = hv − native median p50 per unit.',
           late_note(data, rows, 'Ratio = median of the hv per-run p50s ÷ median of the no-hv per-run p50s; EXCESS = hv − '
                                 'no-hv median p50 per unit.' if cohort else
                     'Ratio = hv batch p50 ÷ no-hv batch p50, one process per arm; EXCESS = hv − no-hv batch p50 per unit.',
                     170), 170)
    t.line('Points would show each run’s p50 ÷ native median. Nothing in this figure is a measurement: every cell is an empty slot.',
           'Bootstrap: runs resampled per arm, fixed seed (same logs, same classes). Run spread = the larger min–max of the '
           'two arms’ per-run p50s. Dash = no comparison.' if cohort else
           'One run per arm supports counts only, not timing conclusions. Dash = no comparison.', 170)
    t.line('hv is a type-1 hypervisor: the AMD cohort of record is bare metal. A run nested beneath Hyper-V is a development '
           'check. Exit counts are not latency.',
           'hv is a type-1 hypervisor: a cohort of record would be bare metal. '
           + ('These runs are' if cohort else 'This run is') + ' nested beneath VMware Workstation: a development check.', 170)
    exits_line(t, data)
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
    cohort = data['cohort']
    # one entry per profile run; a value shown for several runs is the median over them
    runs = [dict(hz=run['tsc_hz'], windows=run['windows'],
                 units={w['workload']: (w['units'], w['unit']) for w in run['hv']['workloads']},
                 total={e['exitcode']: e for e in run['windows'][('__at_end__', 'total')]['exits']})
            for run in data['hv_runs']]
    hz = results.median([run['hz'] for run in runs])

    def micro(e, run):
        return e['cycles'] / e['count'] * 1e6 / run['hz']

    def users(code):
        """(rows, range, heaviest users) of an EXITCODE over the workload windows of every run."""
        seen = [(run, w, e) for run in runs for (name, kind), w in run['windows'].items() if kind == 'delta'
                for e in w['exits'] if e['exitcode'] == code]
        if not seen:
            return '0', '—', '—'
        values = [micro(e, run) for run, _, e in seen]
        ranked = sorted(seen, key=lambda s: -s[2]['count'] / s[0]['units'][s[1]['workload']][0])
        text, named = '', set()
        for run, w, e in ranked:
            if w['workload'] in named or len(named) == 2:
                continue  # each workload once (its heaviest run), at most two
            named.add(w['workload'])
            n, unit = run['units'][w['workload']]
            item = f'{w["workload"]} {number(e["count"] / n)}/{unit}'
            if len(text) + len(item) + 2 <= 31:
                text += (', ' if text else '') + item
        return str(len(seen)), compact_range(min(values), max(values), 12), text or '—'

    def isolated(workload, code=None):
        """For QPC choose the most frequent code across all windows, breaking ties by EXITCODE."""
        have = [(run, run['windows'][(workload, 'delta')]) for run in runs if (workload, 'delta') in run['windows']]
        if not have:
            return dict(label=workload, value=None, rng='—', rows='0', users='—', missing=True)
        if code is None:
            counts = {}
            for _, window in have:
                for e in window['exits']:
                    counts[e['exitcode']] = counts.get(e['exitcode'], 0) + e['count']
            code = min(counts, key=lambda k: (-counts[k], k), default=None)
        seen = [(run, e) for run, w in have for e in w['exits'] if e['exitcode'] == code]
        if not seen:
            name = f'{code:X}h {results.exit_name(code)}' if code is not None else 'no exits'
            return dict(label=f'{name} ({workload})', value=None, rng='—', rows='0', users='—')
        values = [micro(e, run) for run, e in seen]
        n, unit = seen[0][0]['units'][workload]
        return dict(label=f'{code:X}h {results.exit_name(code)} ({workload})', value=results.median(values),
                    rng=compact_range(min(values), max(values), 12) if len(values) > 1 else '—', rows=str(len(seen)),
                    users=f'{workload} {number(results.median([e["count"] / r["units"][workload][0] for r, e in seen]))}'
                          f'/{unit}')

    def whole(code, label=None):
        values = [micro(run['total'][code], run) for run in runs if code in run['total']]
        rows, rng, heavy = users(code)
        name = label or f'{code:X}h {results.exit_name(code)}'
        if cohort:
            name += f' ({len(values)}/{len(runs)})'
        return dict(label=name, value=results.median(values) if values else None, rng=rng, rows=rows, users=heavy)

    cycles = {}
    for run in runs:
        for code, e in run['total'].items():
            cycles[code] = cycles.get(code, 0) + e['cycles']
    ranked = sorted((code for code in cycles if code not in (0x78, 0x64, 0x18, results.ABORTED)),
                    key=lambda code: (-cycles[code], code))
    top = [whole(code) for code in ranked[:6]]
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
        value = number(row['value']) if row['value'] is not None else 'not run' if row.get('missing') else '0 exits'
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
    timed = timing or data
    t.replace('>native</text><text class="cap" x="26" y="730">no AMD run recorded</text>',
              f'>no hv</text><text class="cap" x="26" y="730">{len(timed["nohv_runs"])} runs, VMware guest</text>'
              if cohort else '>no hv</text><text class="cap" x="26" y="730">1 run, VMware guest</text>')
    t.replace('>Dev-VM nested envelope on <tspan class="m">cpuid_leaf0</tspan> (hv beneath Hyper-V; none on bare metal): '
              'template only, not measured</text>',
              '>VMware nested envelope on <tspan class="m">cpuid_leaf0</tspan> (hv beneath VMware Workstation; not bare '
              'metal): ' + (f'medians of {len(timed["hv_runs"])} hv and {len(timed["nohv_runs"])} no-hv runs'
                            if cohort else 'one run per arm') + '</text>')
    first, second = subtitle(data, 'keyed by EXITCODE (APM Vol. 2 App. C).', hv_label, nohv_label)
    totals = [run['final_dump']['total'] for run in data['hv_runs']]
    counted = (f'{min(totals)}–{max(totals)} exits per run' if min(totals) != max(totals) else
               f'{totals[0]} exits per run') if cohort else f'{totals[0]} exits'
    t.replace('<!-- AMD SVM equivalent of images/guest-exit-cost.svg (source SHA-256 prefix e78d98b57222). Hardware facts: '
              'AMD64 APM 24593 r3.46. Design mapping, not a run record. -->',
              f'<!-- Filled copy of the AMD template guest-exit-cost.svg, generated by lab/measurement/hvbench_figures.py. '
              f'origin={data["origin"]}; {source_text(data)}. '
              + (f'Inset timing: {source_text(timing)}. ' if timing else '') + 'Hardware facts: AMD64 APM 24593 r3.46. -->')
    t.replace('>AMD SVM exit-source keys for hv host time per #VMEXIT: measurement template, no AMD data</title>',
              f'>hv host time per #VMEXIT by EXITCODE, AMD SVM: {bench_phrase(data)}</title>')
    t.replace(t.text[t.text.index('<desc id="desc">'):t.text.index('</desc>')],
              '<desc id="desc">' + escape(
                  f'{first} {second} Twelve rows give the mean hypervisor host time per exit in microseconds, keyed by '
                  f'EXITCODE only: CPUID and timer-read exits isolated by hvbench workload windows, the six EXITCODEs with '
                  f'the most host cycles over the whole run, VINTR and CR8 write. The whole run counted {counted}. '
                  + ('Each value is the median over runs where that exit occurred. ' if cohort else '') +
                  'The inset compares the time per CPUID with and without the lab hypervisor. Every hypervisor exit '
                  'on this bench is itself emulated by VMware: these are not bare-metal exit costs.'))
    t.replace('</tspan> hv host time per #VMEXIT: AMD exit-source keys (template, no AMD data)</text>',
              f'</tspan> hv host time per #VMEXIT by EXITCODE: AMD SVM, {bench_phrase(data)}</text>')
    t.line('AMD SVM equivalent of the Intel VT-x figure · measurement template, not a run record · AMD64 APM Vol. 2 '
           '(24593 r3.46) §15.11, §15.13 · EXITCODEs: App. C',
           first, 150)
    t.line("No AMD cohort has been measured. The Intel figure's values, ranges, row counts and exits per operation are "
           "intentionally not carried over.", second, 150)
    t.line('No data marks are drawn: bars, per-row dots, min–max ranges and the inset bars appear only once an AMD run is '
           'recorded.',
           f'Whole run: {counted} counted by the run loop and by the table (equal); TSC rate '
           f'{number(hz / 1e6)} MHz from the run\'s reference clock.', 170)
    t.line('Host time = L0 handling between #VMEXIT and the next VMRUN. Nothing in this figure is a measurement: every row is '
           'an empty slot.',
           'C dispatch only: mean per exit, median where present. Whole-run labels: contributing runs/total. '
           'ROW RANGE and ROWS: windows with that exit.' if cohort else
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
    if timing is not None:
        results.check_passes(data, timing)
        require(timing_label, 'the timing pass needs its own label')
    for label in (hv_label, nohv_label) + ((timing_label,) if timing else ()):
        require(0 < len(label) <= LABEL_CHARS and re.fullmatch(r'[\w.\-+ ]+', label),
                f'run label {label!r}: 1..{LABEL_CHARS} characters of letters, digits, . - + _ and space')
    out.mkdir(parents=True, exist_ok=True)
    suffix = 'synthetic' if data['origin'] == 'synthetic' else 'vmware-nested'
    timed, timed_label = (timing, timing_label) if timing else (data, hv_label)
    paths = [out / f'{name}.{suffix}.svg' for name in ('guest-benchmark', 'guest-benchmark-20261026')]
    figure7(timed, template_dir, paths[0], timed_label, nohv_label, data if timing else None)
    figure8(timed, template_dir, paths[1], timed_label, nohv_label)
    if data['profile'] == 'on':
        paths.append(out / f'guest-exit-cost.{suffix}.svg')
        figure9(data, template_dir, paths[-1], hv_label, nohv_label, timing)
    return paths


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--hv-log', required=True, action='append',
                        help='repeat for a cohort; the n-th --hv-log goes with the n-th --serial')
    parser.add_argument('--nohv-log', required=True, action='append', help='repeat for a cohort')
    parser.add_argument('--serial', required=True, action='append')
    parser.add_argument('--origin', required=True, choices=results.ORIGINS)
    parser.add_argument('--hv-label', required=True, help='run (or cohort) directory name of the hv arm')
    parser.add_argument('--nohv-label', required=True, help='run (or cohort) directory name of the no-hv arm')
    parser.add_argument('--template-dir', required=True)
    parser.add_argument('--out-dir', required=True)
    parser.add_argument('--hv-index', type=int)
    parser.add_argument('--nohv-index', type=int)
    parser.add_argument('--timing-hv-log', action='append',
                        help='hvbench --no-profile output of a separate hv boot; repeat for a cohort')
    parser.add_argument('--timing-serial', action='append', help='serial log of that boot')
    parser.add_argument('--timing-label', help='run (or cohort) directory name of the timing boots')
    parser.add_argument('--timing-hv-index', type=int)
    parser.add_argument('--provenance', action='append',
                        help='provenance file of a pair (lab/measurement/README.md, "Provenance file"); repeat for a '
                             'cohort: the n-th file goes with the n-th log of every arm')
    parser.add_argument('--require-provenance', action='store_true', help='refuse to fill without --provenance')
    args = parser.parse_args()
    require(len(args.hv_log) == len(args.serial), 'every --hv-log needs its own --serial')
    data = results.load_cohort(zip(args.hv_log, args.serial), args.nohv_log, args.origin, args.hv_index, args.nohv_index)
    timing = None
    require(args.timing_hv_log or not (args.timing_serial or args.timing_label or args.timing_hv_index is not None),
            'timing options require --timing-hv-log')
    if args.timing_hv_log:
        require(args.timing_serial and len(args.timing_serial) == len(args.timing_hv_log) and args.timing_label,
                '--timing-hv-log needs its own --timing-serial each, and --timing-label')
        timing = results.load_cohort(zip(args.timing_hv_log, args.timing_serial), args.nohv_log, args.origin,
                                     args.timing_hv_index, args.nohv_index)
        results.check_passes(data, timing)  # one profile pass and one timing pass before a file is matched to them
    results.record_provenance(args.provenance, args.require_provenance, data, *((timing,) if timing else ()))
    paths = fill_all(data, args.template_dir, args.out_dir, args.hv_label, args.nohv_label, timing, args.timing_label)
    for loaded in (data, timing) if timing else (data,):
        manifest = results.write_outputs(loaded, args.out_dir)
        results.print_wake_rounds(manifest['pass_kind'], manifest['wake_rounds'])
    for path in paths:
        print(path)


if __name__ == '__main__':
    try:
        main()
    except (ValueError, OSError) as refusal:
        print(f'REFUSED: {refusal}', file=sys.stderr)
        sys.exit(3)
