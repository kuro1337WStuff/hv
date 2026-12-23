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

CASES = ('step-new-page', 'ticks', 'spin-sleep', 'step-write-code', 'dr7-100', 'dr7-200', 'dr7-300', 'dr7-300-step', 'cpuid-4g', 'rdtsc-4g',
         'ss-ud2', 'privileged', 'vmmcall', 'svm-cpl3', 'cpuid-hv', 'bp-exec', 'bp-write', 'bp-rw', 'bp-syscall')
RUN = re.compile(r'USERPROBE:RUN:V=1:TAG=([\w.\-]+):REV=([\w\-]+):WINDOWS=([\d.]+):ADMIN=(-?\d):WORDS=([\w,\-]+)')
LINE = re.compile(r'USERPROBE:([a-z0-9\-]+):(?:(BEGIN)|(OK|WRONG):(.*))')
END = re.compile(r'USERPROBE:END:ok=(\d+):wrong=(\d+)')
TICKS = re.compile(r'USERPROBE:ticks:CPU=(\d+):SWITCHES=(\d+):LONGEST_GAP_US=(\d+):LONGEST_RUN_US=(\d+):CPUTIME_MS=(\d+),(\d+):MS=(\d+):'
                   r'KICKED=(-?\d+):CONTEXTS=(-?\d+):DPCS=(-?\d+):CAPPED=([01]):GOOD=([01])')
TICKS_NAMES = ('CPU', 'SWITCHES', 'LONGEST_GAP_US', 'LONGEST_RUN_US', 'CPUTIME_A', 'CPUTIME_B', 'MS', 'KICKED', 'CONTEXTS', 'DPCS',
               'CAPPED', 'GOOD')
LEAST_SWITCHES_PER_S, LONGEST_RUN_MS, LONGEST_GAP_MS = 5, 1000, 1000  # the limits of userprobe.c
ANNOUNCED = re.compile(r'USERPROBE:([a-z0-9\-]+):AT=([0-9A-F]+)')
ANNOUNCES = {'step-new-page': 2, 'step-write-code': 1, 'dr7-300-step': 1}  # AT lines of a case that ends
# What may be declared for a case. EITHER: it must end, OK or WRONG. ANY: the run may also end in it.
ALLOWED = {'OK': ('OK',), 'WRONG': ('WRONG',), 'EITHER': ('OK', 'WRONG'), 'ANY': ('OK', 'WRONG')}


def runs(text):
    """The runs of a log, in order. `lines` holds (case, 'BEGIN' | 'OK' | 'WRONG', values); `ticks` one dictionary for each
    processor line, `at` (case, address) for each AT line; both count only behind the BEGIN of their case; `end` is (ok, wrong)
    or None;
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
                          'lines': [], 'ticks': [], 'at': [], 'end': None, 'bad': []})
            continue
        if not found:
            found.append({'tag': None, 'rev': None, 'windows': None, 'admin': None, 'words': [], 'lines': [], 'ticks': [], 'at': [],
                          'end': None, 'bad': []})
        run, case, end, ticks = found[-1], LINE.fullmatch(line), END.fullmatch(line), TICKS.fullmatch(line)
        at = ANNOUNCED.fullmatch(line)
        inside = run['lines'][-1][0] if run['lines'] and run['lines'][-1][1] == 'BEGIN' else None
        if not raw.endswith('\n') or run['end'] or not (case or end or ticks and inside == 'ticks' or at and inside == at[1]):
            run['bad'].append(line)
        elif ticks:
            run['ticks'].append(dict(zip(TICKS_NAMES, map(int, ticks.groups()))))
        elif at:
            run['at'].append((at[1], int(at[2], 16)))
        elif end:
            run['end'] = int(end[1]), int(end[2])
        else:
            run['lines'].append((case[1], case[2] or case[3], case[4] or ''))
    return found


def judge_ticks(run, cpus=None, seconds=None):
    """What contradicts the processor lines of a run whose `ticks` came to its end: there must be one for each processor, and
    if the program said OK its limits are applied again here.
    @param cpus    how many processors the guest must have had; None: as many as the program says
    @param seconds how long it must have computed; None: as long as the program says"""
    state, values = next(((state, values) for case, state, values in run['lines'] if case == 'ticks' and state != 'BEGIN'), (None, ''))
    said = re.match(r'CPUS=(\d+):GOOD=(\d+):SECONDS=(\d+):', values)
    if not said:
        return [] if state == 'WRONG' else ['ticks: no OK line with CPUS, GOOD and SECONDS']  # WRONG: the program gave up
    count, good, ran = map(int, said.groups())
    wrong = []
    if [t['CPU'] for t in run['ticks']] != list(range(count)) or cpus not in (None, count):
        wrong.append(f'ticks: processors {[t["CPU"] for t in run["ticks"]]}, CPUS={count}, declared {cpus or count}')
    if state != 'OK':
        return wrong
    if good != count or seconds not in (None, ran):
        wrong.append(f'ticks: GOOD={good} of {count}, SECONDS={ran}, declared {seconds or ran}')
    for t in run['ticks']:
        least = LEAST_SWITCHES_PER_S * t['MS'] / 1000
        if (not t['GOOD'] or t['CAPPED'] or not 900 * ran <= t['MS'] <= 1100 * ran or t['SWITCHES'] < least or t['KICKED'] < least
                or t['LONGEST_RUN_US'] > LONGEST_RUN_MS * 1000 or t['LONGEST_GAP_US'] > LONGEST_GAP_MS * 1000):
            wrong.append(f'ticks: processor {t["CPU"]} is not within the limits: ' + ' '.join(f'{k}={v}' for k, v in t.items()))
    return wrong


def judge(run, words, stopped_at=None, verdicts=None, cpus=None, seconds=None):
    """What of `run` is not as declared, as a list of sentences.
    @param words      the cases the program was started with, in order
    @param stopped_at None: every case comes to its end and the run has its END line. A case: those before it come to their end,
                      its BEGIN is the last line, and there is no END line.
    @param verdicts   {case: a key of ALLOWED}; a case that is not there must be OK
    @param cpus, seconds  for judge_ticks()"""
    verdicts, lines = verdicts or {}, [(case, state) for case, state, _ in run['lines']]
    begun = [case for case, state in lines if state == 'BEGIN']
    if stopped_at is None and run['end'] is None and begun and verdicts.get(begun[-1]) == 'ANY':
        stopped_at = begun[-1]
        if lines[-1] == (stopped_at, 'WRONG'):  # the program gives up behind a WRONG without END
            lines.pop()
    wrong = [f'unreadable line: {line}' for line in run['bad']]
    if run['words'] != list(words):
        wrong.append(f'started with {run["words"]}, declared {list(words)}')
    if stopped_at is not None and stopped_at not in words:
        return wrong + [f'{stopped_at} is not one of the words']
    before = list(words) if stopped_at is None else list(words)[:list(words).index(stopped_at)]
    wanted = [(case, states) for case in before for states in (('BEGIN',), ALLOWED[verdicts.get(case, 'OK')])]
    wanted += [] if stopped_at is None else [(stopped_at, ('BEGIN',))]
    fits = [got[0] == want[0] and got[1] in want[1] for got, want in zip(lines, wanted)]
    if len(lines) != len(wanted) or not all(fits):
        at = fits.index(False) if False in fits else len(fits)
        said = ':'.join(run['lines'][at]) if at < len(lines) else 'nothing more'
        wrong.append(f'line {at + 1}: {said}; declared {wanted[at][0] + ":" + "/".join(wanted[at][1]) if at < len(wanted) else "nothing more"}')
    end = None if stopped_at is not None else tuple(sum(state == s for _, state in lines) for s in ('OK', 'WRONG'))
    if run['end'] != end:
        wrong.append(f'END {run["end"]}, declared {end}')
    if 'ticks' in before:
        wrong += judge_ticks(run, cpus, seconds)
    if verdicts.get('spin-sleep') == 'WRONG' and 'spin-sleep' in before:
        bound = re.search(r':ROUNDS=(\d+):OF=(\d+)$', values_of(run, 'spin-sleep') or '')
        if not bound or bound[1] != bound[2]:
            wrong.append('spin-sleep: the sleep ended before the bound of rounds, so the clock did not stand')
    return wrong


def values_of(run, case):
    """The values behind OK or WRONG of a case, or None if the run has no such line."""
    return next((values for name, state, values in run['lines'] if name == case and state != 'BEGIN'), None)


def tick_line(cpu, switches=1280, run_us=32000, ms=40000, good=1, gap_us=15625, kicked=2600, capped=0):
    return (f'USERPROBE:ticks:CPU={cpu}:SWITCHES={switches}:LONGEST_GAP_US={gap_us}:LONGEST_RUN_US={run_us}:CPUTIME_MS=20000,20000:MS={ms}:'
            f'KICKED={kicked}:CONTEXTS=1300:DPCS=90:CAPPED={capped}:GOOD={good}\r\n')


def made(words=CASES, stopped_at=None, tag='t', cpus=1, wrong=()):
    """A log as declared; the cases in `wrong` end WRONG."""
    text = f'USERPROBE:RUN:V=1:TAG={tag}:REV=0123456789ab:WINDOWS=10.0.19044:ADMIN=0:WORDS={",".join(words)}\r\n'
    for case in words:
        state = 'WRONG' if case in wrong else 'OK'
        text += f'USERPROBE:{case}:BEGIN\r\n'
        for n in range(1 if case == stopped_at and case in ANNOUNCES else 0 if case == stopped_at else ANNOUNCES.get(case, 0)):
            text += f'USERPROBE:{case}:AT={0x1d0a0000 + n * 0x1000:X}\r\n'
        if case == stopped_at:
            return text
        if case == 'ticks':
            text += ''.join(tick_line(k, good=int(state == 'OK')) for k in range(cpus))
            values = f'CPUS={cpus}:GOOD={cpus if state == "OK" else 0}:SECONDS=40:LEAST_SWITCHES_PER_S=5:LONGEST_RUN_MS=1000:LONGEST_GAP_MS=1000'
        elif case == 'spin-sleep':
            values = 'SLEPT_US=2000:LIMIT_US=1000000:ROUNDS=10:OF=50' if state == 'OK' else 'SLEPT_US=5000000:LIMIT_US=1000000:ROUNDS=50:OF=50'
        else:
            values = 'N=1:DR6=4FF0'
        text += f'USERPROBE:{case}:{state}:{values}\r\n'
    return text + f'USERPROBE:END:ok={len([c for c in words if c not in wrong])}:wrong={len([c for c in words if c in wrong])}\r\n'


class UserprobeLog(unittest.TestCase):
    def refused(self, text, words=CASES, stopped_at=None):
        found = runs(text)
        self.assertEqual(len(found), 1)
        self.assertTrue(judge(found[0], words, stopped_at), text[-200:])

    def test_the_table_in_the_source(self):
        source = (pathlib.Path(__file__).resolve().parents[1] / 'guest' / 'userprobe.c').read_text(encoding='utf-8')
        table = source[source.index('} cases[] = {'):]
        self.assertEqual(tuple(re.findall(r'^    \{ "([^"]+)", case_', table[:table.index('\n};')], re.M)), CASES)
        limits = [int(re.search(rf'#define {name} (\d+)u', source)[1]) for name in ('TICKS_LEAST_SWITCHES_PER_S', 'TICKS_LONGEST_RUN_MS',
                                                                                 'TICKS_LONGEST_GAP_MS')]
        self.assertEqual(limits, [LEAST_SWITCHES_PER_S, LONGEST_RUN_MS, LONGEST_GAP_MS])

    def test_ticks(self):
        good = made(('ticks',), cpus=4)
        self.assertEqual(judge(runs(good)[0], ('ticks',)), [])
        self.assertEqual(judge_ticks(runs(good)[0], 4), [])
        self.assertTrue(judge_ticks(runs(good)[0], 2))
        for bad in (tick_line(2, switches=199), tick_line(2, run_us=1000001), tick_line(2, good=0), tick_line(2, ms=0), tick_line(1), '',
                    tick_line(2, gap_us=1000001), tick_line(2, kicked=199), tick_line(2, kicked=-1), tick_line(2, capped=1), tick_line(2, ms=80000),
                    tick_line(2, ms=35000)):
            self.refused(good.replace(tick_line(2), bad), ('ticks',))
        self.refused(good.replace('GOOD=4', 'GOOD=3'), ('ticks',))
        self.assertTrue(judge_ticks(runs(good)[0], 4, 1))
        self.assertEqual(judge_ticks(runs(good)[0], 4, 40), [])
        self.refused(made(('bp-rw',)).replace('USERPROBE:END', tick_line(0) + 'USERPROBE:END'), ('bp-rw',))  # outside its case

    def test_values(self):
        run = runs(made(stopped_at='bp-exec').replace('vmmcall:OK:N=1:DR6=4FF0', 'vmmcall:OK:CAUGHT=0:EXC=0:CHANGED=1:RAX=5'))[0]
        self.assertEqual(judge(run, CASES, 'bp-exec'), [])
        self.assertEqual(values_of(run, 'vmmcall'), 'CAUGHT=0:EXC=0:CHANGED=1:RAX=5')
        self.assertIsNone(values_of(run, 'bp-exec'))

    def test_verdicts(self):
        words = ('step-new-page', 'ticks', 'bp-exec')
        declared = {'ticks': 'ANY'}
        good, said_wrong = made(words), made(words, wrong=('ticks',))
        gave_up = made(words, 'ticks') + 'USERPROBE:ticks:WRONG:JOIN=2:ERROR=0\r\n'
        for text in (good, said_wrong, made(words, 'ticks'), made(words, 'ticks') + tick_line(0), gave_up):
            self.assertEqual(judge(runs(text)[0], words, None, declared), [])
        self.refused(said_wrong, words)
        self.refused(gave_up, words)
        for bad in (gave_up + 'USERPROBE:bp-exec:BEGIN\r\n', said_wrong.replace('bp-exec:OK', 'bp-exec:WRONG'), said_wrong.replace('ok=2', 'ok=1'),
                    made(words, 'bp-exec'), made(words, 'step-new-page'), said_wrong.replace('USERPROBE:ticks:BEGIN\r\n', ''),
                    said_wrong.replace(tick_line(0, good=0), '')):
            self.assertTrue(judge(runs(bad)[0], words, None, declared), bad)
        for text in (good, said_wrong):
            self.assertEqual(judge(runs(text)[0], words, None, {'ticks': 'EITHER'}), [])
        self.assertTrue(judge(runs(made(words, 'ticks'))[0], words, None, {'ticks': 'EITHER'}))

    def test_spin_sleep(self):
        words, declared = ('spin-sleep', 'bp-exec'), {'spin-sleep': 'WRONG'}
        stood = made(words, wrong=('spin-sleep',))
        self.assertEqual(judge(runs(stood)[0], words, None, declared), [])
        self.assertTrue(judge(runs(made(words))[0], words, None, declared))                                  # the sleep ended
        self.assertTrue(judge(runs(stood.replace('ROUNDS=50', 'ROUNDS=49'))[0], words, None, declared))      # late, but not by the bound
        self.refused(stood, words)

    def test_addresses(self):
        run = runs(made(stopped_at='step-new-page'))[0]
        self.assertEqual(run['at'], [('step-new-page', 0x1d0a0000)])
        self.assertEqual(len(runs(made())[0]['at']), 4)
        self.refused(made().replace('USERPROBE:bp-rw:BEGIN\r\n', 'USERPROBE:bp-rw:BEGIN\r\nUSERPROBE:step-new-page:AT=10\r\n'))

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
