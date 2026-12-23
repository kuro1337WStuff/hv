"""The parser of the log that lab/guest/userprobe.c writes, and its tests.

`runs(text)` splits a log into its runs, `judge(run, words, stopped_at)` says
what is not as declared. The bench driver imports both from the checkout that
built the program. The tests need no compiler and do not start the program; they
compare CASES with the table in the source.

Run from the checkout root: python -B -m unittest lab.tests.userprobe_log_test
"""
import pathlib
import re
import unittest

CASES = ('step-new-page', 'ticks', 'step-write-code', 'dr7-100', 'dr7-200', 'dr7-300', 'dr7-300-step', 'cpuid-4g', 'rdtsc-4g', 'ss-ud2',
         'privileged', 'vmmcall', 'bp-exec', 'bp-write', 'bp-rw', 'bp-syscall')
RUN = re.compile(r'USERPROBE:RUN:V=1:TAG=([\w.\-]+):REV=([\w\-]+):WINDOWS=([\d.]+):ADMIN=(-?\d):WORDS=([\w,\-]+)')
LINE = re.compile(r'USERPROBE:([a-z0-9\-]+):(?:(BEGIN)|(OK|WRONG):(.*))')
END = re.compile(r'USERPROBE:END:ok=(\d+):wrong=(\d+)')
TICKS = re.compile(r'USERPROBE:ticks:CPU=(\d+):SWITCHES=(\d+):LONGEST_GAP_US=(\d+):LONGEST_RUN_US=(\d+):CPUTIME_MS=(\d+),(\d+):MS=(\d+):'
                   r'KICKED=(-?\d+):CONTEXTS=(-?\d+):DPCS=(-?\d+):CAPPED=([01]):GOOD=([01])')
TICKS_NAMES = ('CPU', 'SWITCHES', 'LONGEST_GAP_US', 'LONGEST_RUN_US', 'CPUTIME_A', 'CPUTIME_B', 'MS', 'KICKED', 'CONTEXTS', 'DPCS',
               'CAPPED', 'GOOD')
LEAST_SWITCHES_PER_S, LONGEST_RUN_MS = 5, 1000  # the limits of userprobe.c


def runs(text):
    """The runs of a log, in order. `lines` holds (case, 'BEGIN' | 'OK' | 'WRONG', values); `ticks` one dictionary for each
    processor line, which counts only behind the BEGIN of its case; `end` is (ok, wrong) or None;
    `bad` holds every line that does not fit there, a line cut at the end of the log included."""
    found = []
    for raw in text.splitlines(keepends=True):
        line = raw.rstrip('\r\n')
        if not line:
            continue
        start = RUN.fullmatch(line)
        if start:
            tag, rev, windows, admin, words = start.groups()
            found.append({'tag': tag, 'rev': rev, 'windows': windows, 'admin': int(admin), 'words': words.split(','),
                          'lines': [], 'ticks': [], 'end': None, 'bad': []})
            continue
        if not found:
            found.append({'tag': None, 'rev': None, 'windows': None, 'admin': None, 'words': [], 'lines': [], 'ticks': [], 'end': None,
                          'bad': []})
        run, case, end, ticks = found[-1], LINE.fullmatch(line), END.fullmatch(line), TICKS.fullmatch(line)
        in_ticks = bool(run['lines']) and run['lines'][-1][:2] == ('ticks', 'BEGIN')
        if not raw.endswith('\n') or run['end'] or not (case or end or ticks and in_ticks):
            run['bad'].append(line)
        elif ticks:
            run['ticks'].append(dict(zip(TICKS_NAMES, map(int, ticks.groups()))))
        elif end:
            run['end'] = int(end[1]), int(end[2])
        else:
            run['lines'].append((case[1], case[2] or case[3], case[4] or ''))
    return found


def judge_ticks(run, cpus=None):
    """What contradicts OK in the processor lines of a run whose `ticks` ended OK: the limits are applied again here.
    @param cpus how many processors the guest must have had; None: as many as the program says."""
    said = [re.match(r'CPUS=(\d+):GOOD=(\d+):', values) for case, state, values in run['lines'] if (case, state) == ('ticks', 'OK')]
    if len(said) != 1 or not said[0]:
        return ['ticks: no OK line with CPUS and GOOD']
    count, good = int(said[0][1]), int(said[0][2])
    wrong = []
    if [t['CPU'] for t in run['ticks']] != list(range(count)) or good != count or cpus not in (None, count):
        wrong.append(f'ticks: processors {[t["CPU"] for t in run["ticks"]]}, CPUS={count}, GOOD={good}, declared {cpus or count}')
    for t in run['ticks']:
        if t['SWITCHES'] * 1000 < LEAST_SWITCHES_PER_S * t['MS'] or t['LONGEST_RUN_US'] > LONGEST_RUN_MS * 1000 or not t['GOOD'] or not t['MS']:
            wrong.append(f'ticks: processor {t["CPU"]}: {t["SWITCHES"]} switches in {t["MS"]} ms, longest run {t["LONGEST_RUN_US"]} us')
    return wrong


def judge(run, words, stopped_at=None, open_case=None):
    """What of `run` is not as declared, as a list of sentences.
    @param words      the cases the program was started with, in order
    @param stopped_at None: every case ends OK and the run has its END line. A case: those before it end OK, its BEGIN is the
                      last line, and there is no END line.
    @param open_case  a case whose outcome nobody declares: OK, WRONG, or the run ends in it. The rest is judged as usual."""
    if open_case is not None:
        states = [state for case, state, _ in run['lines'] if case == open_case]
        if run['end'] is None and states in (['BEGIN'], ['BEGIN', 'WRONG']):  # the program gives up behind a WRONG without END
            lines = [line for line in run['lines'] if line[:2] != (open_case, 'WRONG')]
            return judge(run | {'lines': lines}, words, open_case)
        if states == ['BEGIN', 'WRONG']:
            lines = [(case, 'OK' if (case, state) == (open_case, 'WRONG') else state, values) for case, state, values in run['lines']]
            end = run['end'] and (run['end'][0] + 1, run['end'][1] - 1)
            run = run | {'lines': lines, 'end': end}
    wrong = [f'unreadable line: {line}' for line in run['bad']]
    if run['words'] != list(words):
        wrong.append(f'started with {run["words"]}, declared {list(words)}')
    if stopped_at is not None and stopped_at not in words:
        return wrong + [f'{stopped_at} is not one of the words']
    before = list(words) if stopped_at is None else list(words)[:list(words).index(stopped_at)]
    wanted = [(case, state) for case in before for state in ('BEGIN', 'OK')] + ([] if stopped_at is None else [(stopped_at, 'BEGIN')])
    got = [(case, state) for case, state, _ in run['lines']]
    if got != wanted:
        at = next((i for i, (a, b) in enumerate(zip(got, wanted)) if a != b), min(len(got), len(wanted)))
        said = ':'.join(run['lines'][at]) if at < len(got) else 'nothing more'
        wrong.append(f'line {at + 1}: {said}; declared {":".join(wanted[at]) if at < len(wanted) else "nothing more"}')
    end = None if stopped_at is not None else (len(before), 0)
    if run['end'] != end:
        wrong.append(f'END {run["end"]}, declared {end}')
    if 'ticks' in before and ('ticks', 'OK') in got and open_case != 'ticks':
        wrong += judge_ticks(run)
    return wrong


def values_of(run, case):
    """The values behind OK or WRONG of a case, or None if the run has no such line."""
    return next((values for name, state, values in run['lines'] if name == case and state != 'BEGIN'), None)


def tick_line(cpu, switches=1280, run_us=32000, ms=40000, good=1):
    return (f'USERPROBE:ticks:CPU={cpu}:SWITCHES={switches}:LONGEST_GAP_US=15625:LONGEST_RUN_US={run_us}:CPUTIME_MS=20000,20000:MS={ms}:'
            f'KICKED=2600:CONTEXTS=1300:DPCS=90:CAPPED=0:GOOD={good}\r\n')


def made(words=CASES, stopped_at=None, tag='t', cpus=1):
    """A log as declared."""
    text = f'USERPROBE:RUN:V=1:TAG={tag}:REV=0123456789ab:WINDOWS=10.0.19044:ADMIN=0:WORDS={",".join(words)}\r\n'
    for case in words:
        text += f'USERPROBE:{case}:BEGIN\r\n'
        if case == stopped_at:
            return text
        if case == 'ticks':
            text += ''.join(map(tick_line, range(cpus)))
            text += f'USERPROBE:ticks:OK:CPUS={cpus}:GOOD={cpus}:SECONDS=40:LEAST_SWITCHES_PER_S=5:LONGEST_RUN_MS=1000\r\n'
            continue
        text += f'USERPROBE:{case}:OK:N=1:DR6=4FF0\r\n'
    return text + f'USERPROBE:END:ok={len(words)}:wrong=0\r\n'


class UserprobeLog(unittest.TestCase):
    def refused(self, text, words=CASES, stopped_at=None):
        found = runs(text)
        self.assertEqual(len(found), 1)
        self.assertTrue(judge(found[0], words, stopped_at), text[-200:])

    def test_the_table_in_the_source(self):
        source = (pathlib.Path(__file__).resolve().parents[1] / 'guest' / 'userprobe.c').read_text(encoding='utf-8')
        table = source[source.index('} cases[] = {'):]
        self.assertEqual(tuple(re.findall(r'^    \{ "([^"]+)", case_', table[:table.index('\n};')], re.M)), CASES)
        limits = [int(re.search(rf'#define {name} (\d+)u', source)[1]) for name in ('TICKS_LEAST_SWITCHES_PER_S', 'TICKS_LONGEST_RUN_MS')]
        self.assertEqual(limits, [LEAST_SWITCHES_PER_S, LONGEST_RUN_MS])

    def test_ticks(self):
        good = made(('ticks',), cpus=4)
        self.assertEqual(judge(runs(good)[0], ('ticks',)), [])
        self.assertEqual(judge_ticks(runs(good)[0], 4), [])
        self.assertTrue(judge_ticks(runs(good)[0], 2))
        for bad in (tick_line(2, switches=199), tick_line(2, run_us=1000001), tick_line(2, good=0), tick_line(2, ms=0), tick_line(1), ''):
            self.refused(good.replace(tick_line(2), bad), ('ticks',))
        self.refused(good.replace('GOOD=4', 'GOOD=3'), ('ticks',))
        self.refused(made(('bp-rw',)).replace('USERPROBE:END', tick_line(0) + 'USERPROBE:END'), ('bp-rw',))  # outside its case

    def test_values(self):
        run = runs(made(stopped_at='bp-exec').replace('vmmcall:OK:N=1:DR6=4FF0', 'vmmcall:OK:CAUGHT=0:EXC=0:CHANGED=1:RAX=5'))[0]
        self.assertEqual(judge(run, CASES, 'bp-exec'), [])
        self.assertEqual(values_of(run, 'vmmcall'), 'CAUGHT=0:EXC=0:CHANGED=1:RAX=5')
        self.assertIsNone(values_of(run, 'bp-exec'))

    def test_open_case(self):
        words = ('step-new-page', 'ticks', 'bp-exec')
        good = made(words)
        said_wrong = good.replace('ticks:OK', 'ticks:WRONG').replace('GOOD=1', 'GOOD=0').replace('ok=3:wrong=0', 'ok=2:wrong=1')
        gave_up = made(words, 'ticks') + 'USERPROBE:ticks:WRONG:JOIN=2:ERROR=0\r\n'
        for text in (good, said_wrong, made(words, 'ticks'), made(words, 'ticks') + tick_line(0), gave_up):
            self.assertEqual(judge(runs(text)[0], words, open_case='ticks'), [])
        self.refused(said_wrong, words)
        self.refused(gave_up, words)
        self.assertTrue(judge(runs(gave_up + 'USERPROBE:bp-exec:BEGIN\r\n')[0], words, open_case='ticks'))
        for bad in (said_wrong.replace('bp-exec:OK', 'bp-exec:WRONG'), said_wrong.replace('ok=2', 'ok=1'), made(words, 'bp-exec'),
                    made(words, 'step-new-page'), said_wrong.replace('USERPROBE:ticks:BEGIN\r\n', '')):
            self.assertTrue(judge(runs(bad)[0], words, open_case='ticks'), bad)

    def test_as_declared(self):
        self.assertEqual(judge(runs(made())[0], CASES), [])
        for case in CASES:
            self.assertEqual(judge(runs(made(stopped_at=case))[0], CASES, case), [])
        self.assertEqual(judge(runs(made(('dr7-100',)))[0], ('dr7-100',)), [])

    def test_wrong_logs_are_refused(self):
        good = made()
        self.refused(good.replace('bp-rw:OK', 'bp-rw:WRONG'))
        self.refused(good.replace('wrong=0', 'wrong=1'))
        self.refused(good[:good.index('USERPROBE:END')])
        self.refused(good.replace('USERPROBE:dr7-200:BEGIN\r\n', ''))
        self.refused(good.replace('USERPROBE:dr7-200:OK:N=1:DR6=4FF0\r\n', ''))
        self.refused(good + 'USERPROBE:bp-rw:BEGIN\r\n')
        self.refused(good.replace('USERPROBE:bp-rw:BEGIN', 'USERPROBE:bp-rw:BEG'))
        self.refused(good.rstrip('\r\n'))
        self.refused(good[good.index('\n') + 1:])
        self.refused(good, CASES[:-1])
        self.refused(made(tuple(reversed(CASES))))

    def test_wrong_stops_are_refused(self):
        stopped = made(stopped_at='bp-exec')
        self.refused(stopped)                                                    # declared to pass
        self.refused(stopped, stopped_at='bp-write')                             # stopped at another case
        self.refused(stopped, stopped_at='step-new-page')
        self.refused(made(), stopped_at='bp-exec')                               # did not stop
        self.refused(stopped + 'USERPROBE:bp-exec:OK:N=3\r\n', stopped_at='bp-exec')
        self.refused(stopped + 'USERPROBE:bp-exec:WRONG:N=0\r\n', stopped_at='bp-exec')
        self.refused(stopped.replace('dr7-300:OK', 'dr7-300:WRONG'), stopped_at='bp-exec')
        self.refused(stopped + 'USERPROBE:END:ok=10:wrong=0\r\n', stopped_at='bp-exec')
        self.refused(stopped, stopped_at='no-such-case')

    def test_several_runs(self):
        found = runs(made(tag='control') + made(('bp-exec',), 'bp-exec', 'one') + made(('dr7-100',), tag='two'))
        self.assertEqual([r['tag'] for r in found], ['control', 'one', 'two'])
        self.assertEqual(judge(found[1], ('bp-exec',), 'bp-exec'), [])
        self.assertEqual(runs(''), [])


if __name__ == '__main__':
    unittest.main()
