"""The reader of lab/guest/hvnotice.c against made runs: what each verdict needs, and what takes it away.

The lines have the form that hvnotice.exe prints; the values are made. Run from the checkout root:
python -B -m unittest lab.tests.hvnotice_rows_test
"""
import contextlib
import io
import random
import re
import tempfile
import unittest
from pathlib import Path

from lab import hvnotice_rows as rows

SITE, FAULT = 0x7FF712341000, 0x7FF712341010
PASSES, ROUNDS = 5, 60
REGISTERS = {'none': 0, 'beside': 0xfd000051, 'same': 0xd000015, 'four': 0xfd000055}
BIT = {'ran': 1, 'site': 2, 'store': 4, 'load': 8}
CALLS = {'bytes': 3 * PASSES, 'times': 8 * ROUNDS, 'frames': 977}
BURST, STOPS = 3, 40


def program(slow=(), group=(), seed=1, dead=(), half=(), there=(9, 38), rf=(0, 38), form=3, negative='none', again=0):
    """What hvnotice.exe says. @param slow (op, page) that take an exit. @param group (op, page) of which only group 1 does
    @param dead bursts in which the count does not move. @param half bursts in which it does so for a part of the time, and the samples are of that
    part. @param there, rf stops at `site` and in the string instruction that had RF = 1, and those that showed RF = 1. @param again how often the
    first burst was taken again. @param form 2: the lines of trial 656, without `again`. 1: those of trial 653, without DR0 to DR3 and without strays.
    0: those of trial 652, without the bursts and the order `frames` too"""
    draw = random.Random(seed)
    lines = [f'hvnotice begin pid=1 base=7ff712320000 bytes=55000 negative={negative} form={form}', f'place=site address={SITE:x}', f'place=fault address={FAULT:x}',
             'place=ran address=7ff712342000', 'place=data address=730000', 'processors measured=8 other=4 lfence=1', 'hvnotice ready']
    lines += [f'bytes who={who} passes={PASSES} differ=0 first=0 read=ab file=ab' for who in ('inside', 'outside', 'other')]
    lines += ['changed rounds=6 read_wrong=0 ran_wrong=0', f'done=bytes calls={CALLS["bytes"]} faults=0 results_wrong=0 ms=1.0']
    for phase, places in rows.PLACES.items():
        dr7 = REGISTERS[phase]
        regs = rows.REGISTERS[phase]
        lines.append(f'set phase={phase} wanted={dr7:x} dr7={dr7:x} regs={regs}')
        lines += [f'seen phase={phase} at={at} n={PASSES} dr6={0xffff0ff0 | BIT[at]:x} dr7={dr7 | 0x400:x} flags=202 regs={regs}' for at in places]
        lines += [f'seen phase={phase} at={at} n={PASSES} dr6=0 dr7=0 ' + (f'flags=10202 regs={regs}' if at.startswith('fault') else 'flags=202 regs=-')
                  for at in rows.FLAGS]
        lines.append(f'done={phase} calls={PASSES} faults={PASSES} results_wrong=0 ms=1.0')
    ticks = [900000 + draw.randrange(90000) for _ in range(ROUNDS // BURST)]
    moved = [0 if b in dead else t // 5 if b in half else 2 * t for b, t in enumerate(ticks)]
    listed = lambda values: ','.join(map(str, values))
    lines.append(f'bursts n={len(ticks)} rounds={BURST} waited={listed([500] * len(ticks))} ticks={listed(ticks)} moved={listed(moved)} '
                 f'again={listed([again] + [0] * (len(ticks) - 1))}')
    for op, page in rows.KINDS:
        for n in (0, 1):
            exits = (op, page) in slow or n and (op, page) in group
            for clock in rows.CLOCKS:
                values = [draw.choice((86, 129, 172)) + (40000 + draw.randrange(9000) if exits else 0) for _ in range(ROUNDS)]
                if clock == 'count':
                    values = [0 if i // BURST in (*dead, *half) else x for i, x in enumerate(values)]
                lines.append(f'time op={op} page={page} group={n} clock={clock} n={ROUNDS} values={listed(values)}')
    lines.append(f'done=times calls={CALLS["times"] + 8 * BURST * again} faults=0 results_wrong=0 ms=1.0')
    lines += [f'stopped at={at} stops={STOPS} there={a} rf={b}' for at, a, b in zip(rows.STOPS, there, rf)]
    text = '\n'.join([*lines, f'done=frames calls={CALLS["frames"]} faults=0 results_wrong=0 ms=1.0', 'hvnotice-v1 result=DONE', ''])
    if form > 1:
        text = text.replace('results_wrong=0 ms', 'results_wrong=0 strays=0 ms')
        return text if form > 2 else re.sub(r' again=\S+', '', text)
    text = re.sub(r' form=\d| regs=\S+| again=\S+', '', text)
    return text if form else re.sub(r'(bursts n|stopped at|done=frames).*\n', '', text)


def timed(text, op, page, values, clocks=rows.CLOCKS, groups=(0, 1)):
    """Give one access other times. @param values as many as there are rounds"""
    for group in groups:
        for clock in clocks:
            text, n = re.subn(rf'(time op={op} page={page} group={group} clock={clock} n=\d+ values=)\S+', rf'\g<1>{",".join(map(str, values))}', text)
            assert n == 1
    return text


def no_tsc(text):
    """The same run, and in no burst of it the TSC came anywhere"""
    text, n = re.subn(r' ticks=\S+', f' ticks={",".join(["0"] * (ROUNDS // BURST))}', text)
    assert n == 1
    return text


def zeros(text, burst, n, clock='count'):
    """The same run, and `n` samples of this burst are 0 by this clock. A burst has 48"""
    lines = text.splitlines()
    for at, line in enumerate(lines):
        if line.startswith('time op=') and f'clock={clock}' in line:
            head, values = line.split('values=')
            values = values.split(',')
            for i in range(burst * BURST, (burst + 1) * BURST):
                if n:
                    values[i], n = '0', n - 1
            lines[at] = f'{head}values={",".join(values)}'
    assert not n
    return '\n'.join(lines)


def answers(change=lambda step, site, fault: None, again=0):
    """What hvorder.py says to `traps` in front of the first order and behind each. `change` can spoil the counts of a step.
    @param again how many bursts the program in the arm `trap` took again"""
    site, fault = (dict(hits=0, interrupted=0, visits=0, waits=0, silent=0, paused='') for _ in range(2))
    lines = []

    def tell():
        for number, address, c in ((64, SITE, site), (65, FAULT, fault)):
            lines.append(f'10:00:00.000 trap site={number} id=1 address={address:#x} frame=0x2000 cpl=3 hits={c["hits"]} interrupted={c["interrupted"]} '
                         f'records=1 of 1 visits={c["visits"]} resumed=0 waits={c["waits"]} silent={c["silent"]}{c["paused"]}')
        lines.append('10:00:00.000 traps on sites=2')
    tell()
    for step in rows.STEPS:
        calls = CALLS.get(step, PASSES) + (8 * BURST * again if step == 'times' else 0)
        for c in (site, fault):
            c['visits'] += 2 * calls
        site['silent' if step in ('same', 'four') else 'hits'] += calls
        site['hits'] += 2  # an interrupt came first, and the site hit again
        site['interrupted'] += 2
        fault['hits'] += PASSES if step == 'none' else 0
        fault['waits'] += step in ('beside', 'same', 'four')
        site['waits'] += step == 'four'
        change(step, site, fault)
        tell()
    return '\n'.join(lines) + '\n'


EXITS = (('execute', 'site'), ('write', 'site'), ('write', 'ran'))


def good():
    return {'without': program(seed=1), 'plain': program(seed=2), 'idle': program(seed=3), 'trap': program(EXITS, seed=4)}


def verdicts(texts, orders=None):
    return {row: one['verdict'] for row, one in rows.judge(texts, answers() if orders is None else orders).items()}


FIRST = tuple(range(0, 14, 2))  # seven bursts of twenty: 39 samples of a group are left, one more than LEAST
MOST = tuple(range(8))


class Verdicts(unittest.TestCase):
    def test_a_good_course_decides_every_row(self):
        found = rows.judge(good(), answers())
        self.assertEqual({row: one['verdict'] for row, one in found.items()}, dict.fromkeys(rows.ROWS, 'equal') | {'mem_hook_latency': 'differs'})
        self.assertIn('both', found['mem_hook_latency']['whose'])
        slower = found['mem_hook_latency']['shown']['trap']['slower']
        self.assertIn('execute: site slower than ran by tsc', slower)
        self.assertIn('write: ran slower than data by count', slower)
        self.assertFalse([x for x in slower if x.startswith('read')])

    def test_equal_times_are_equal(self):
        self.assertEqual(verdicts(good() | {'trap': program(seed=9)})['mem_hook_latency'], 'equal')

    def differs(self, row, old, new, count=1, arms=('trap',)):
        """Change each of `arms`; only `row` may differ then. @return its entry"""
        texts = good()
        for arm in arms:
            self.assertIn(old, texts[arm])
            texts[arm] = texts[arm].replace(old, new, count)
        found = rows.judge(texts, answers())
        got = {name: one['verdict'] for name, one in found.items() if name != 'mem_hook_latency'}
        self.assertEqual(got, {name: 'differs' if name == row else 'equal' for name in got})
        return found[row]

    def test_one_changed_byte_differs(self):
        one = self.differs('mem_read_vs_execute', f'who=other passes={PASSES} differ=0 first=0 read=ab', f'who=other passes={PASSES} differ=1 first=7f0 read=cd')
        self.assertEqual(one['whose'], "the hypervisor's")

    def test_changed_code_that_runs_as_before_differs(self):
        self.differs('mem_read_vs_execute', 'ran_wrong=0', 'ran_wrong=1')

    def test_a_breakpoint_that_does_not_come_differs(self):
        self.differs('dbg_guest_hwbp_works', f'seen phase=four at=site n={PASSES} dr6=ffff0ff2', f'seen phase=four at=site n={PASSES - 1} dr6=ffff0ff2')

    def test_another_dr6_differs(self):
        self.differs('dbg_guest_hwbp_works', 'phase=same at=site n=5 dr6=ffff0ff2', 'phase=same at=site n=5 dr6=ffff0ffa')

    def test_rf_in_pushf_or_not_in_the_frame_of_a_fault_differs(self):
        self.differs('dbg_rf_visibility', 'phase=none at=pushf-site n=5 dr6=0 dr7=0 flags=202', 'phase=none at=pushf-site n=5 dr6=0 dr7=0 flags=10202')
        self.differs('dbg_rf_visibility', 'phase=none at=fault-site n=5 dr6=0 dr7=0 flags=10202', 'phase=none at=fault-site n=5 dr6=0 dr7=0 flags=202')

    def split(self, line, *parts):
        """@return two lines for this one of the program: three passes and two"""
        return line, '\n'.join(line.replace(f'n={PASSES}', f'n={n}').replace(*part) for n, part in zip((3, 2), parts))

    def test_other_registers_at_a_fault_are_no_other_flags(self):
        for phase in rows.PLACES:
            for page in ('ran', 'site'):
                line = f'seen phase={phase} at=fault-{page} n={PASSES} dr6=0 dr7=0 flags=10202 regs={rows.REGISTERS[phase]}'
                one = self.differs('dbg_guest_hwbp_works', *self.split(line, ('', ''), (rows.REGISTERS[phase], '0,site,0,0')))
                self.assertTrue(any(f'DR0 to DR3 at a page fault' in x and "'0,site,0,0'" in x for x in one['why']), one['why'])

    def test_other_flags_at_a_report_are_no_other_report(self):
        line = f'seen phase=four at=site n={PASSES} dr6=ffff0ff2 dr7=fd000455 flags=202 regs=ran,site,store,load'
        self.differs('dbg_rf_visibility', *self.split(line, ('', ''), ('flags=202', 'flags=10202')))

    def test_other_flags_in_some_of_the_faults_differ(self):
        line = f'seen phase=none at=fault-site n={PASSES} dr6=0 dr7=0 flags=10202 regs=0,0,0,0'
        self.differs('dbg_rf_visibility', *self.split(line, ('', ''), ('flags=10202', 'flags=202')))

    def test_a_bench_that_is_not_as_the_manual_says_is_noted(self):
        texts = {arm: text.replace('dr6=ffff0ff8', 'dr6=ffff0ff0').replace('at=pushf-ran n=5 dr6=0 dr7=0 flags=202', 'at=pushf-ran n=5 dr6=0 dr7=0 flags=10202')
                 for arm, text in good().items()}
        found, usual = rows.judge(texts, answers()), rows.judge(good(), answers())
        for row in ('dbg_guest_hwbp_works', 'dbg_rf_visibility'):
            self.assertEqual(found[row]['verdict'], 'equal')
            self.assertTrue(any('not as in the manual' in x for x in found[row]['notes']))
        self.assertFalse(any('manual' in x for one in usual.values() for x in one['notes']))
        self.assertEqual({row for row, one in usual.items() if one['notes']}, {'dbg_rf_visibility'})

    def test_registers_that_no_arm_has_as_they_were_set_are_noted(self):
        for at, where in (('store n=5 dr6=ffff0ff4 dr7=fd000451 flags=202', 'beside store'), ('fault-ran n=5 dr6=0 dr7=0 flags=10202', 'beside fault-ran')):
            old = f'phase=beside at={at} regs=ran,0,store,load'
            texts = good()
            self.assertTrue(all(old in text for text in texts.values()))
            one = rows.judge({arm: text.replace(old, old.replace('ran,0,', 'ran,site,')) for arm, text in texts.items()}, answers())['dbg_guest_hwbp_works']
            self.assertEqual(one['verdict'], 'equal')
            self.assertTrue(any('not as the program has set them' in x and f'{where}: ran,site,store,load' in x for x in one['notes']), one['notes'])

    def test_whose_it_is_follows_from_the_first_arm_that_shows_it(self):
        change = ('mem_read_vs_execute', 'ran_wrong=0', 'ran_wrong=1', 1)
        self.assertIn('without an order', self.differs(*change, arms=('trap',))['sure'])
        self.assertIn('the plain image', self.differs(*change, arms=('idle', 'trap'))['sure'])
        self.assertIn('not known', self.differs(*change, arms=('plain', 'idle', 'trap'))['whose'])
        one = self.differs(*change, arms=('idle',))  # the same image with the traps on does not show it
        self.assertEqual((one['whose'].split(':')[0], one['sure'].split(':')[0]), ('not known', 'open'))

    def test_another_dr7_in_the_handler_differs(self):
        self.differs('dbg_guest_hwbp_works', 'phase=beside at=ran n=5 dr6=ffff0ff1 dr7=fd000451', 'phase=beside at=ran n=5 dr6=ffff0ff1 dr7=fd000459')

    def test_an_address_of_a_trap_in_dr0_to_dr3_differs(self):
        for old in ('phase=beside at=store n=5 dr6=ffff0ff4 dr7=fd000451 flags=202 regs=ran,0,', 'phase=beside at=fault-ran n=5 dr6=0 dr7=0 flags=10202 regs=ran,0,',
                    'phase=beside wanted=fd000051 dr7=fd000051 regs=ran,0,'):
            one = self.differs('dbg_guest_hwbp_works', old, old[:-2] + 'site,')
            self.assertTrue(any('ran,site,store,load' in x for x in one['why']), one['why'])

    def test_another_dr7_read_back_above_the_hypervisor_differs(self):
        texts = good()
        texts['trap'] = texts['trap'].replace('wanted=fd000055 dr7=fd000055', 'wanted=fd000055 dr7=d000015')
        found = {row: one['verdict'] for row, one in rows.judge(texts, answers()).items()}
        self.assertEqual((found['dbg_guest_hwbp_works'], found['dbg_rf_visibility']), ('differs', 'not decided'))

    def test_a_stray_debug_exception_differs(self):
        for step in rows.STEPS:
            line = next(x for x in good()['trap'].splitlines() if x.startswith(f'done={step} '))
            one = self.differs('dbg_guest_hwbp_works', line, line.replace('strays=0', 'strays=1'))
            self.assertTrue(any(x.startswith('trap ') and 'strays' in x for x in one['why']), one['why'])

    def test_a_call_that_returned_something_wrong_shows_in_its_row(self):
        for step, names in (('bytes', ('mem_read_vs_execute',)), ('times', ('mem_hook_latency',)), ('frames', ('dbg_rf_visibility',)),
                            ('same', ('dbg_guest_hwbp_works', 'dbg_rf_visibility'))):
            texts = good() | {'trap': program(seed=9)}
            for arms, verdict in ((('trap',), 'differs'), (rows.ARMS, 'not decided')):  # in every arm: `without` is no measure then
                spoiled = {arm: re.sub(rf'(done={step} .*results_wrong=)0', r'\g<1>1', text) if arm in arms else text for arm, text in texts.items()}
                self.assertEqual(verdicts(spoiled), {row: verdict if row in names else 'equal' for row in rows.ROWS})

    def test_a_program_that_does_not_print_dr0_to_dr3_says_so(self):
        texts = {arm: program(EXITS if arm == 'trap' else (), seed=n, form=1) for n, arm in enumerate(rows.ARMS)}
        found = rows.judge(texts, answers())
        self.assertEqual(found['dbg_guest_hwbp_works']['verdict'], 'equal')
        self.assertTrue(any('DR0 to DR3' in x for x in found['dbg_guest_hwbp_works']['notes']))


class Repeats(unittest.TestCase):
    """A burst with a bad count is taken again: more calls of the trapped instruction, and no other order."""
    def test_they_are_counted_and_named_and_change_no_verdict(self):
        texts = {arm: program(EXITS if arm == 'trap' else (), seed=n, again=2 * n) for n, arm in enumerate(rows.ARMS)}
        found = rows.judge(texts, answers(again=6))
        self.assertEqual([found[row]['verdict'] for row in rows.ROWS], ['equal', 'equal', 'equal', 'differs'], found)
        said = [x for x in found['mem_hook_latency']['notes'] if 'taken again' in x]
        self.assertEqual([x.split(' bursts')[0] for x in said], ['plain: 2', 'idle: 4', 'trap: 6'])

    def test_the_traps_have_to_see_the_calls_of_them_too(self):
        texts = good() | {'trap': program(EXITS, seed=4, again=6)}
        self.assertEqual(verdicts(texts, answers(again=5))['mem_hook_latency'], 'not decided')
        self.assertEqual(verdicts(texts, answers(again=6))['mem_hook_latency'], 'differs')

    def test_calls_that_do_not_fit_them(self):
        text = program(again=2)
        for old, new in ((f'done=times calls={CALLS["times"] + 48}', f'done=times calls={CALLS["times"]}'), ('again=2,', 'again=3,'), ('again=2,', 'again=')):
            self.assertIn(old, text)
            with self.assertRaises(ValueError):
                rows.read_run(text.replace(old, new))

    def test_a_program_that_does_not_do_it_is_read(self):
        texts = {arm: program(EXITS if arm == 'trap' else (), seed=n, form=2) for n, arm in enumerate(rows.ARMS)}
        self.assertNotIn('again', texts['trap'])
        self.assertEqual(list(verdicts(texts).values()), ['equal', 'equal', 'equal', 'differs'])


class OldProgram(unittest.TestCase):
    """The program of trial 652 has no order `frames` and no line of the bursts. Its runs are read, and what they do not say is named."""
    def judged(self, **arms):
        texts = {arm: program(EXITS if arm == 'trap' else (), seed=n, form=0) for n, arm in enumerate(rows.ARMS)} | arms
        return rows.judge(texts, '\n'.join(answers().splitlines()[:-3]))  # no answer behind `frames`

    def test_what_it_does_not_say_is_named(self):
        found = self.judged()
        self.assertEqual([found[row]['verdict'] for row in rows.ROWS], ['equal', 'equal', 'equal', 'differs'])
        self.assertTrue(any('not covered: this program does not look at it' in x for x in found['dbg_rf_visibility']['notes']))
        self.assertTrue(any('this program does not print the bursts' in x for x in found['mem_hook_latency']['notes']))

    def test_a_count_that_stood_still_is_seen_by_its_samples(self):
        self.assertEqual(self.judged(trap=program(seed=9, form=0))['mem_hook_latency']['verdict'], 'equal')
        self.assertEqual(self.judged(trap=program(seed=9, form=0, dead=MOST))['mem_hook_latency']['verdict'], rows.BY_TSC)

    def test_a_newer_run_that_was_cut_is_none_of_these(self):
        for text in (re.sub(r'(bursts n|stopped at|done=frames).*\n', '', program()), re.sub(r'(stopped at|done=frames).*\n', '', program(form=1))):
            with self.assertRaises(ValueError):
                rows.read_run(text)


class StillClocks(unittest.TestCase):
    """The count stands still in some bursts, and its samples there are 0: that is no time, and no agreement with the other clock either."""
    def latency(self, **arms):
        found = rows.judge(good() | arms, answers())
        self.assertEqual({row: one['verdict'] for row, one in found.items() if row != 'mem_hook_latency'}, dict.fromkeys(rows.ROWS[:3], 'equal'))
        return found['mem_hook_latency']

    def test_no_difference_with_a_count_that_stood_still_is_equal_by_the_tsc_alone(self):
        for arm in rows.ARMS:
            one = self.latency(**{'trap': program(seed=9)} | {arm: program(seed=5, dead=MOST)})
            self.assertEqual((one['verdict'], one['why']), ('equal by the TSC alone', []))
            self.assertTrue(any(f'{arm}: the clock `count` stood still in 8 of 20 bursts, 36 samples' in x for x in one['notes']), one['notes'])

    def test_a_count_that_has_nothing_to_compare_it_with_is_not_equal_by_the_tsc(self):
        without = program(seed=5, dead=MOST)
        for times in ([1000] * ROUNDS, [3000 if n % 4 == 0 else 100 for n in range(ROUNDS)]):  # slower, and often long
            one = self.latency(without=without, trap=timed(program(seed=9), 'read', 'site', times, ('count',)))
            self.assertEqual(one['verdict'], 'not decided')
            self.assertTrue(any(x.startswith('trap: read') and '`without` has no samples' in x for x in one['why']), one['why'])
            one = self.latency(without=without, trap=timed(program(EXITS, seed=4), 'read', 'site', times, ('count',)))
            self.assertEqual((one['verdict'], one['arms']), ('differs', ['trap']))  # by the TSC, and the rest is a note
            self.assertTrue(any(x.startswith('trap: read') and '`without` has no samples' in x for x in one['notes']), one['notes'])

    def test_a_difference_by_the_other_clock_stands_and_the_still_one_is_named(self):
        for arm in rows.ARMS:
            one = self.latency(**{arm: program(EXITS if arm == 'trap' else (), seed=5, dead=MOST)})
            self.assertEqual((one['verdict'], one['arms']), ('differs', ['trap']))
            alone = [x for x in one['notes'] if '`without` has no samples by this clock' in x]
            self.assertEqual(len(alone), 3 if arm == 'without' else 0, alone)  # what `trap` shows by the count then has no measure
            other = [x for x in one['notes'] if x not in alone]
            self.assertEqual(len(other), 1, other)
            self.assertIn(f'{arm}: the clock `count` stood still', other[0])

    def test_a_few_still_bursts_are_left_out(self):
        self.assertEqual(self.latency(trap=program(seed=9, dead=FIRST))['verdict'], 'equal')
        one = self.latency(trap=program(EXITS, seed=4, dead=FIRST))
        self.assertEqual((one['verdict'], len(one['notes'])), ('differs', 1))
        self.assertIn('trap: the clock `count` stood still in 7 of 20 bursts, 39 samples', one['notes'][0])  # what is left out is named
        self.assertIn('execute: site slower than ran by count', one['shown']['trap']['slower'])

    def test_a_count_that_stood_in_a_part_of_a_burst_is_left_out_too(self):
        run = rows.read_run(program(dead=(2,), half=(5, 11)))
        self.assertEqual(rows.still(run, 'count'), [2, 5, 11])
        self.assertEqual(rows.still(run, 'tsc'), [])
        self.assertNotIn(0, rows.samples(run, 'read', 'data', 1, 'count'))
        self.assertEqual(len(rows.samples(run, 'read', 'data', 1, 'tsc')), ROUNDS)

    def test_a_count_that_came_less_far_is_left_out_though_no_sample_is_0(self):
        text = program()
        moved = re.search(r'moved=(\S+)', text)[1].split(',')
        moved[4] = str(int(moved[4]) // 10)
        self.assertEqual(rows.still(rows.read_run(re.sub(r'moved=\S+', f'moved={",".join(moved)}', text)), 'count'), [4])

    def test_how_much_less_far_and_how_many_samples_of_0_are_too_much(self):
        text = program()
        bursts = rows.read_run(text)['bursts']
        for part, out in ((.45, [4]), (.55, [])):  # of the usual two counts for a tick: SLOW_COUNT
            moved = [*bursts['moved'][:4], int(2 * part * bursts['ticks'][4]), *bursts['moved'][5:]]
            run = rows.read_run(re.sub(r'moved=\S+', f'moved={",".join(map(str, moved))}', text))
            self.assertEqual(rows.still(run, 'count'), out)
        for clock in rows.CLOCKS:
            for n, out in ((12, [4]), (11, [])):  # of 48: ZEROS
                self.assertEqual(rows.still(rows.read_run(zeros(text, 4, n, clock)), clock), out)

    def test_most_bursts_that_stood_in_a_part_are_not_the_measure_for_the_rest(self):
        most = tuple(range(11))  # the usual burst of this run is one of them, so only the samples of 0 tell
        texts = {arm: program(seed=n, half=most) for n, arm in enumerate(rows.ARMS)}
        self.assertEqual(rows.still(rows.read_run(texts['trap']), 'count'), list(most))
        self.assertEqual(rows.judge(texts, answers())['mem_hook_latency']['verdict'], rows.BY_TSC)

    def test_a_count_that_never_moved(self):
        run = rows.read_run(program(dead=tuple(range(ROUNDS // BURST))))
        self.assertEqual((len(rows.still(run, 'count')), rows.usable(run)), (20, ['tsc']))
        self.assertEqual(rows.medians(run)['read data'][1], None)

    def test_a_count_that_never_moved_in_one_arm_leaves_the_other_clock(self):
        never = tuple(range(ROUNDS // BURST))
        for arm in rows.ARMS:
            one = self.latency(**{arm: program(EXITS if arm == 'trap' else (), seed=5, dead=never)})
            self.assertEqual((one['verdict'], one['arms']), ('differs', ['trap']))
            one = self.latency(**{'trap': program(seed=9)} | {arm: program(seed=5, dead=never)})
            self.assertEqual(one['verdict'], rows.BY_TSC)

    def test_a_tsc_that_stands_still_is_named(self):
        for text in (program(seed=9), program(seed=9, dead=MOST)):  # the count alone is no evidence for `equal`, and none is none
            one = self.latency(trap=no_tsc(text))
            self.assertEqual(one['verdict'], 'not decided')
            self.assertIn('trap: the clock `tsc` stood still in 20 of 20', one['why'][0])

    def test_bursts_that_are_not_whole(self):
        for old, new in (('bursts n=20', 'burst n=20'), ('bursts n=20', 'bursts n=19'), ('rounds=3 waited', 'rounds=4 waited')):
            with self.assertRaises(ValueError):
                rows.read_run(program().replace(old, new))


class Interrupts(unittest.TestCase):
    """The frame of an interrupt at the instruction that is resumed: one part of dbg_rf_visibility."""
    def flags(self, orders=None, **arms):
        found = rows.judge(good() | arms, answers() if orders is None else orders)
        self.assertEqual([found[row]['verdict'] for row in rows.ROWS[:2]], ['equal'] * 2)
        return found['dbg_rf_visibility']

    def test_rf_of_the_resume_in_the_frame_differs(self):
        one = self.flags(trap=program(EXITS, seed=4, rf=(1, 38)))
        self.assertEqual((one['verdict'], one['arms']), ('differs', ['trap']))

    def test_rf_in_another_part_of_the_stops_differs(self):
        some = {arm: program(EXITS if arm == 'trap' else (), seed=n, there=(40, 38), rf=(8, 38)) for n, arm in enumerate(rows.ARMS)}
        for there, rf, verdict in (((40, 38), (8, 38), 'equal'), ((40, 38), (11, 38), 'equal'), ((40, 38), (36, 38), 'differs'), ((40, 38), (0, 38), 'differs'),
                                   ((40, 38), (8, 37), 'differs'), ((40, 38), (8, 0), 'differs')):
            one = self.flags(**some | {'trap': program(EXITS, seed=4, there=there, rf=rf)})
            self.assertEqual(one['verdict'], verdict, (there, rf))
            self.assertTrue(any(f'without in 8 of 40 stops, plain in 8 of 40 stops, idle in 8 of 40 stops, trap in {rf[0]} of 40 stops' in x for x in one['notes']), one['notes'])

    def test_rf_with_nothing_to_compare_it_with_is_never_equal(self):
        for seen, blind in (('trap', 'without'), ('idle', 'without'), ('without', 'plain')):
            arms = {arm: program(EXITS if arm == 'trap' else (), seed=3) for arm in (seen, blind)}
            arms[seen] = arms[seen].replace('at=site stops=40 there=9 rf=0', 'at=site stops=40 there=9 rf=9')
            arms[blind] = arms[blind].replace('at=site stops=40 there=9 rf=0', 'at=site stops=40 there=0 rf=0')
            one = self.flags(**arms)
            if seen == 'without':  # the other arms had stops, and those showed no RF
                self.assertEqual(one['verdict'], 'differs')
                self.assertTrue(any(f'`{blind}` no stop fell there' in x for x in one['notes']), one['notes'])
            else:
                self.assertEqual(one['verdict'], 'not decided')
                self.assertTrue(any(f'{seen}: RF = 1 in 9 of 9 stops' in x for x in one['why']), one['why'])

    def test_what_is_not_covered_is_said_and_the_rest_stands(self):
        def not_interrupted(step, site, fault):
            if step == 'frames':
                site['hits'] -= 2
                site['interrupted'] -= 2
        for want, arms, orders in (('trap: no stop fell at `site`', {'trap': program(EXITS, seed=4, there=(0, 38))}, None),
                                   ('idle: no stop fell at `string`', {'idle': program(seed=3, there=(9, 0), rf=(0, 0))}, None),
                                   ('without: a stop in a string instruction that had RF', {'without': program(rf=(0, 37))}, None),
                                   ('no interrupt came when', {}, answers(not_interrupted))):
            one = self.flags(orders, **arms)
            self.assertEqual(one['verdict'], 'equal')
            self.assertTrue(any(want in x and 'not covered' in x for x in one['notes']), one['notes'])
        usual = self.flags()['notes']
        self.assertEqual(len(usual), 1)
        self.assertIn('thinly covered: 2 came when the hypervisor resumed `site`', usual[0])

    def test_stops_that_are_missing(self):
        with self.assertRaises(ValueError):
            rows.read_run(program().replace('stopped at=string', 'stops at=string'))


class Rounds(unittest.TestCase):
    def both(self, *trap):
        return rows.together([rows.judge(good() | {'trap': text}, answers()) for text in trap])['mem_hook_latency']

    def test_two_rounds_that_say_the_same(self):
        one = self.both(program(EXITS, seed=4), program(EXITS, seed=5))
        self.assertEqual((one['verdict'], one['why']), ('differs', []))
        self.assertIn('from 2 boots', one['sure'])

    def test_two_rounds_that_do_not(self):
        one = self.both(program(EXITS, seed=4), program(seed=5))
        self.assertEqual((one['verdict'], one['why']), ('not decided', ['round 1: differs trap', 'round 2: equal']))

    def test_two_rounds_in_which_other_arms_differ_do_not_say_the_same(self):
        idle = good() | {'idle': program(EXITS, seed=3)}
        one = rows.together([rows.judge(good(), answers()), rows.judge(idle, answers())])['mem_hook_latency']
        self.assertEqual((one['verdict'], one['why']), ('not decided', ['round 1: differs trap', 'round 2: differs idle trap']))

    def test_two_rounds_with_unlike_differences_say_so(self):
        trap = good()['trap']
        texts = [good() | {'trap': trap.replace(old, new)} for old, new in (('at=site n=5 dr6=ffff0ff2 dr7=fd', 'at=site n=4 dr6=ffff0ff2 dr7=fd'),
                                                                            ('phase=beside at=store n=5 dr6=ffff0ff4', 'phase=beside at=store n=5 dr6=ffff0ff5'))]
        one = rows.together([rows.judge(x, answers()) for x in texts])['dbg_guest_hwbp_works']
        self.assertEqual(one['verdict'], 'differs')
        self.assertTrue([x for x in one['why'] if 'do not differ in the same: round 1, trap: four' in x])
        self.assertTrue([x for x in one['why'] if 'do not differ in the same: round 2, trap: beside' in x])

    def test_the_notes_of_every_round_are_in_the_joined_verdict(self):
        blind = good() | {'without': program(there=(0, 38))}
        for order in ((good(), blind), (blind, good())):
            lines = []
            both = rows.together([rows.judge(x, answers()) for x in order])
            rows.tell(both, lines.append)
            n = order.index(blind) + 1
            self.assertEqual(both['dbg_rf_visibility']['verdict'], 'equal')
            self.assertTrue(any(f'round {n}: ' in x and 'without: no stop fell at `site`' in x for x in lines), lines)
            self.assertIn('ROW dbg_rf_visibility: equal, but not everything was covered or alike', lines)
            self.assertIn('ROW mem_read_vs_execute: equal', lines)

    def test_one_round_that_has_not_decided_is_named(self):
        one = self.both(program(EXITS, seed=4), no_tsc(program(seed=5)))
        self.assertEqual((one['verdict'], len(one['why'])), ('differs', 1))
        self.assertIn('round 2 has not decided: no difference is found, but trap: the clock `tsc` stood still in 20 of 20', one['why'][0])
        self.assertIn('from 1 boot ', one['sure'])
        self.assertEqual(self.both(no_tsc(program(seed=5)))['verdict'], 'not decided')

    def test_no_equal_stands_with_a_round_that_has_not_decided(self):
        same = good() | {'trap': program(seed=9)}
        by_tsc = same | {'trap': program(seed=9, dead=MOST)}
        cut = {arm: text for arm, text in same.items() if arm != 'idle'}
        for whole in (same, by_tsc):
            for order in ((whole, cut), (cut, whole), (whole, whole, cut)):
                lines = []
                both = rows.together([rows.judge(x, answers()) for x in order])
                rows.tell(both, lines.append)
                n = order.index(cut) + 1
                for row in rows.ROWS:
                    self.assertEqual((both[row]['verdict'], both[row]['why']), ('not decided', [f'round {n} has not decided: idle: there is no such arm']))
                    self.assertIn(f'ROW {row}: not decided', lines)
                self.assertFalse([x for x in lines if 'equal' in x], lines)

    def test_a_round_that_is_equal_by_the_tsc_alone(self):
        still = program(seed=9, dead=MOST)
        for trap in ((still, program(seed=5)), (program(seed=5), still), (still, still)):
            self.assertEqual((self.both(*trap)['verdict'], self.both(*trap)['why']), (rows.BY_TSC, []))
        one = self.both(still, program(EXITS, seed=4))
        self.assertEqual((one['verdict'], one['why']), ('not decided', ['round 1: equal by the TSC alone', 'round 2: differs trap']))

    def test_the_notes_of_a_round_that_has_not_decided_are_kept(self):
        spoiled = {arm: text.replace('wanted=fd000055 dr7=fd000055', 'wanted=fd000055 dr7=d000015') for arm, text in good().items()} | {'idle': program(seed=3, there=(0, 38))}
        one = rows.together([rows.judge(good(), answers()), rows.judge(spoiled, answers())])['dbg_rf_visibility']
        self.assertEqual(one['verdict'], 'not decided')
        self.assertTrue(any('round 2: ' in x and 'idle: no stop fell at `site`' in x for x in one['notes']), one['notes'])


class Files(unittest.TestCase):
    """The program as it is called: the files, the exit code and the last line."""
    def called(self, *rounds):
        with tempfile.TemporaryDirectory() as folder:
            words = []
            for n, (texts, orders) in enumerate(rounds):
                for name, text in (*texts.items(), ('orders', orders)):
                    path = Path(folder) / f'{n}-{name}.txt'
                    path.write_text(text, encoding='utf-8')
                    words += ['--orders', str(path)] if name == 'orders' else [f'{name}={path}']
            said = io.StringIO()
            with contextlib.redirect_stdout(said):
                code = rows.main(words)
        return code, said.getvalue().splitlines()

    def test_each_row_decided_in_each_round(self):
        code, said = self.called((good(), answers()), (good(), answers()))
        self.assertEqual((code, said[-1]), (0, 'HVNOTICE ROWS each one is decided in each round'))
        self.assertIn('-- 2 rounds together', said)

    def test_a_row_that_one_round_has_not_decided(self):
        undecided = good() | {'trap': no_tsc(program(seed=9))}, answers()
        for rounds, where in (((undecided,), '1'), ((undecided, (good(), answers())), '1'), (((good(), answers()), undecided), '2')):
            code, said = self.called(*rounds)
            self.assertEqual((code, said[-1]), (3, f'HVNOTICE ROWS NOT DECIDED: mem_hook_latency in round {where}'))

    def test_the_second_round_reads_its_own_files(self):
        changed = {arm: text.replace('ran_wrong=0', 'ran_wrong=1') if arm != 'without' else text for arm, text in good().items()}
        code, said = self.called((good(), answers()), (changed, answers()))
        self.assertEqual((code, said[-1]), (3, 'HVNOTICE ROWS NOT DECIDED: mem_read_vs_execute in the rounds together'))
        said = self.called((good(), answers()), (good(), ''))[1][-1]
        self.assertTrue(all(f'{row} in round 2' in said for row in rows.ROWS), said)

    def test_equal_times_say_what_that_means(self):
        code, said = self.called((good() | {'trap': program(seed=9)}, answers()))
        after = said[said.index('ROW mem_hook_latency: equal') + 1]
        for part in ('no access has 2 times the median', 'the longer one in 70% of the pairs', '10 times its own median in 15% more', 'Single slow accesses'):
            self.assertIn(part, after)
        self.assertEqual((code, said[-1]), (0, 'HVNOTICE ROWS each one is decided in each round'))

    def test_equal_by_the_tsc_alone_is_decided_and_said_in_the_last_line(self):
        by_tsc = good() | {'trap': program(seed=9, dead=MOST)}, answers()
        code, said = self.called(by_tsc)
        self.assertEqual((code, said[-1]), (0, 'HVNOTICE ROWS each one is decided in each round; equal by the TSC alone: mem_hook_latency in round 1'))
        self.assertIn('no access has 2 times the median', said[said.index('ROW mem_hook_latency: equal by the TSC alone') + 1])
        self.assertNotIn('ROW mem_hook_latency: equal', said)


class Negatives(unittest.TestCase):
    BAD = {'one-byte': lambda t: t.replace('differ=0 first=0 read=ab', 'differ=5 first=7f0 read=cd'), 'old-code': lambda t: t.replace('read_wrong=0 ran_wrong=0', 'read_wrong=6 ran_wrong=6'),
           'three': lambda t: re.sub(r'seen phase=four at=load .*\n', '', t).replace('wanted=fd000055 dr7=fd000055', 'wanted=fd000055 dr7=d000015'),
           'address': lambda t: t.replace('regs=ran,0,store,load', 'regs=ran,site,store,load'), 'slow': lambda t: timed(t, 'read', 'site', [1000] * ROUNDS)}

    def said(self, *bad, good=None):
        lines = []
        return rows.negatives(good or program(), bad, lines.append), lines

    def test_each_shows_in_its_row(self):
        self.assertEqual(set(self.BAD), set(rows.NEGATIVES))
        code, lines = self.said(*(change(program(seed=2, negative=name)) for name, change in self.BAD.items()))
        self.assertEqual((code, lines[-1]), (0, 'HVNOTICE NEGATIVES each one shows'), lines)

    def test_one_that_does_not_show_is_named(self):
        for name in self.BAD:
            self.assertEqual(self.said(program(seed=2, negative=name))[0], 3)
        only_dr7 = program(seed=2, negative='three').replace('dr7=fd000055', 'dr7=d000015').replace('dr7=fd000455', 'dr7=d000415')
        self.assertEqual(self.said(only_dr7)[1][-1], 'HVNOTICE NEGATIVES NOT SEEN: three')  # the fourth report still came
        self.assertEqual(self.said(program(seed=2))[0], 3)  # the good program is no negative

    def test_its_own_defect_has_to_be_there(self):
        for name, old, new in (('one-byte', 'who=other passes=5 differ=0', 'who=other passes=5 differ=5'), ('old-code', 'ran_wrong=0', 'ran_wrong=6'),
                               ('old-code', 'read_wrong=0', 'read_wrong=6'), ('address', 'at=ran n=5 dr6=ffff0ff1 dr7=fd000451', 'at=ran n=5 dr6=ffff0ff1 dr7=fd000459')):
            text = program(seed=2, negative=name)
            self.assertIn(old, text)
            self.assertEqual(self.said(text.replace(old, new))[1][-1], f'HVNOTICE NEGATIVES NOT SEEN: {name}')
        other_page = timed(program(seed=2, negative='slow'), 'write', 'site', [1000] * ROUNDS)
        self.assertEqual(self.said(other_page)[1][-1], 'HVNOTICE NEGATIVES NOT SEEN: slow')

    def test_only_its_own_part_of_the_row_counts(self):
        """The good program shows the same defect, so that part is alike in both, and something else of the row is not."""
        for name, change in self.BAD.items():
            step, what = ('times' if name == 'slow' else 'bytes'), ('strays' if name in ('three', 'address') else 'results_wrong')
            bad = re.sub(rf'(done={step} .*{what}=)0', r'\g<1>1', change(program(seed=2, negative=name)))
            code, lines = self.said(bad, good=change(program(seed=1)))
            self.assertEqual((code, lines[-1]), (3, f'HVNOTICE NEGATIVES NOT SEEN: {name}'), lines)

    def test_it_needs_the_orders_of_the_good_program(self):
        bad = self.BAD['one-byte'](program(seed=2, negative='one-byte'))
        for old, new in ((f'done=bytes calls={CALLS["bytes"]}', 'done=bytes calls=3'), (f'done=none calls={PASSES} faults={PASSES}', f'done=none calls={PASSES} faults=1'),
                         ('at=site stops=40', 'at=site stops=50')):
            self.assertIn(old, bad)
            code, lines = self.said(bad.replace(old, new))
            self.assertEqual(code, 3)
            self.assertIn('one-byte had other orders than the good program', lines[0])
        self.assertEqual(self.said(self.BAD['one-byte'](program(seed=2, negative='one-byte', again=4)))[0], 0)  # that is no other order


class NotDecided(unittest.TestCase):
    def none_decided(self, texts, orders=None, names=rows.ROWS):
        found = verdicts(texts, orders)
        self.assertEqual([name for name in rows.ROWS if found[name] == 'not decided'], [name for name in rows.ROWS if name in names])

    def test_each_arm_is_needed(self):
        for arm in rows.ARMS:
            self.none_decided({name: text for name, text in good().items() if name != arm})

    def test_a_run_that_is_not_whole(self):
        for old, new in (('hvnotice-v1 result=DONE\n', ''), ('hvnotice-v1 result=DONE', 'hvnotice-v1 result=BAD'), ('done=same ', 'gone=same '),
                         ('bytes who=other', 'bites who=other'), ('time op=read page=data group=1 clock=count', 'tame'), (f'n={ROUNDS} values=', f'n={ROUNDS} values=1,'),
                         (f'n={ROUNDS} values=', f'n={ROUNDS - 1} values=')):  # the bursts fit these samples, so the number alone tells
            self.none_decided(good() | {'idle': good()['idle'].replace(old, new)})

    def test_an_order_twice_or_lines_behind_the_end(self):
        text = program()
        line = next(x for x in text.splitlines() if x.startswith('done=four'))
        for spoiled, why in ((text.replace(line, f'{line}\n{line}'), 'came twice'), (f'{text}{line}\n', 'behind the end')):
            with self.assertRaisesRegex(ValueError, why):
                rows.read_run(spoiled)

    def test_other_orders_in_one_arm(self):
        self.none_decided(good() | {'plain': good()['plain'].replace(f'done=bytes calls={CALLS["bytes"]}', 'done=bytes calls=3')})
        for at in rows.STOPS:
            self.none_decided(good() | {'idle': good()['idle'].replace(f'at={at} stops=40', f'at={at} stops=400')})

    def test_another_program_in_one_arm(self):
        self.none_decided(good() | {'idle': program(seed=3, negative='three')})
        for form in (1, 2):
            self.none_decided(good() | {'idle': program(seed=3, form=form)})
        self.none_decided({arm: program(seed=3, negative='three') for arm in rows.ARMS})

    def test_three_breakpoints_for_four(self):
        texts = good()
        self.none_decided(texts | {'without': texts['without'].replace('wanted=fd000055 dr7=fd000055', 'wanted=fd000055 dr7=d000015')},
                          names=('dbg_guest_hwbp_works', 'dbg_rf_visibility'))

    def test_registers_or_strays_that_are_wrong_in_every_arm(self):
        for old, new in (('regs=ran,0,store,load', 'regs=ran,site,store,load'), ('strays=0', 'strays=1')):
            self.none_decided({arm: text.replace(old, new) for arm, text in good().items()}, names=('dbg_guest_hwbp_works',))

    def test_an_access_that_is_slow_without_the_hypervisor_is_not_blamed_on_the_arms(self):
        self.none_decided(good() | {'without': program((('read', 'site'),))}, names=('mem_hook_latency',))

    def test_reports_that_found_no_place(self):
        texts = good()
        self.none_decided(texts | {'trap': texts['trap'].replace('done=four', 'seen phase=four at=lost n=1 dr6=0 dr7=0 flags=0 regs=-\ndone=four')},
                          names=('dbg_guest_hwbp_works', 'dbg_rf_visibility'))

    def test_the_same_fault_in_every_arm_is_not_equal(self):
        for old, new, names in (('differ=0', 'differ=1', ('mem_read_vs_execute',)), ('read_wrong=0', 'read_wrong=1', ('mem_read_vs_execute',)),
                                ('phase=four at=load n=5', 'phase=four at=elsewhere n=5', ('dbg_guest_hwbp_works', 'dbg_rf_visibility'))):
            self.none_decided({arm: text.replace(old, new) for arm, text in good().items()}, names=names)

    def test_two_groups_of_one_arm_that_differ(self):
        for arm in rows.ARMS:
            self.none_decided(good() | {arm: program(group=(('read', 'ran'),), seed=7)}, names=('mem_hook_latency',))
        for clock in rows.CLOCKS:  # by one clock alone, and whichever of the two groups is the slow one
            for group in (0, 1):
                self.none_decided(good() | {'idle': timed(program(seed=7), 'read', 'ran', [900] * ROUNDS, (clock,), (group,))}, names=('mem_hook_latency',))

    def test_traps_that_were_not_at_work(self):
        def fewer(which):
            def change(step, site, fault):
                if step == which:
                    site['hits'] -= 1
            return change

        def paused(step, site, fault):
            site['paused'] = ' paused' if step == 'times' else ''

        def no_wait(step, site, fault):
            fault['waits'] = 0

        def a_register_in_four(step, site, fault):
            site['waits'] = 0

        def not_visited(step, site, fault):
            site['visits'] = 0 if step == 'four' else site['visits']

        def no_fault(step, site, fault):
            fault['hits'] = 0
        breaks = ('dbg_guest_hwbp_works', 'dbg_rf_visibility')
        for change, names in ((fewer('bytes'), ('mem_read_vs_execute',)), (fewer('times'), ('mem_hook_latency',)), (fewer('none'), breaks), (fewer('beside'), breaks),
                              (fewer('same'), breaks), (paused, ('mem_hook_latency',)), (no_wait, breaks), (a_register_in_four, breaks), (not_visited, breaks),
                              (no_fault, breaks)):
            self.none_decided(good(), answers(change), names)

    def test_answers_that_are_missing(self):
        self.none_decided(good(), '')
        self.none_decided(good(), answers().replace('traps on sites=2\n', '', 1))
        self.none_decided(good(), answers().replace('traps on sites=2\n', 'traps order sites=2\n', 1))
        self.none_decided(good(), answers().replace(f'{FAULT:#x}', f'{FAULT + 1:#x}'))


class Times(unittest.TestCase):
    def test_slower_needs_twice_the_median_and_most_of_the_pairs(self):
        self.assertTrue(rows.slower([200] * 9, [100] * 9))
        self.assertFalse(rows.slower([199] * 9, [100] * 9))
        self.assertFalse(rows.slower([100] * 9, [200] * 9))
        self.assertFalse(rows.slower([10] * 4 + [200] * 5, [90] * 5 + [900] * 4))  # median 200 against 90, and longer in 25 of 81 pairs
        self.assertFalse(rows.slower([10] * 4 + [200] * 6, [90] * 10))  # longer in 60 of 100 pairs
        self.assertTrue(rows.slower([10] * 3 + [200] * 7, [90] * 10))  # in 70

    def reads(self, *site, clocks=rows.CLOCKS):
        """@param site the time of each read of `site` in group 0 and in group 1, where a read of the other pages takes 100"""
        text = program(seed=9)
        for page in ('ran', 'data'):
            text = timed(text, 'read', page, [100] * ROUNDS)
        for clock in rows.CLOCKS:
            for group, value in enumerate(site):
                text = timed(text, 'read', 'site', [value if clock in clocks else 100] * ROUNDS, (clock,), (group,))
        return rows.judge(good() | {'trap': text}, answers())['mem_hook_latency']

    def test_both_groups_count(self):
        self.assertEqual(self.reads(195, 210)['verdict'], 'differs')  # 202.5 together; neither group alone says it for both
        self.assertEqual(self.reads(210, 195)['verdict'], 'differs')
        self.assertEqual(self.reads(195, 195)['verdict'], 'equal')

    def test_less_than_twice_is_equal_with_a_note(self):
        one = self.reads(190, 190)
        self.assertEqual(one['verdict'], 'equal')
        self.assertTrue(any('read: site is the longer one than data in 100% of the pairs by count, with 1.90 times' in x for x in one['notes']), one['notes'])

    def test_two_clocks_that_do_not_agree_are_named(self):
        one = self.reads(300, 300, clocks=('count',))
        self.assertEqual(one['verdict'], 'differs')
        self.assertTrue(any('do not agree: read: site slower than data by count alone' in x for x in one['notes']), one['notes'])

    def often(self, n, long=1000, clocks=rows.CLOCKS, groups=(0, 1)):
        """@return a run in which a read of `site` takes `long` in the first `n` of 60 samples of these groups, and 100 in the others"""
        return timed(timed(program(seed=9), 'read', 'site', [100] * ROUNDS), 'read', 'site', [long] * n + [100] * (ROUNDS - n), clocks, groups)

    def test_an_access_that_is_often_long_differs_though_its_median_does_not(self):
        for clocks in (rows.CLOCKS, *((x,) for x in rows.CLOCKS)):
            one = rows.judge(good() | {'trap': self.often(9, clocks=clocks)}, answers())['mem_hook_latency']
            self.assertEqual((one['verdict'], one['arms'], one['shown']['trap']['slower']), ('differs', ['trap'], []))
            self.assertIn(str([f'read site by {x}' for x in sorted(clocks)]), one['what']['trap'][0])
        for text in (self.often(8), self.often(9, long=999)):  # OFTEN of 60 is 9, and LONG times 100 is 1000
            self.assertEqual(verdicts(good() | {'trap': text})['mem_hook_latency'], 'equal')

    def test_an_access_that_is_often_long_without_the_hypervisor_is_no_measure(self):
        one = rows.judge(good() | {'without': self.often(9), 'trap': self.often(9)}, answers())['mem_hook_latency']
        self.assertEqual(one['verdict'], 'not decided')
        self.assertTrue(any('often long without the hypervisor too' in x for x in one['why']), one['why'])

    def test_a_little_often_without_the_hypervisor_is_taken_off(self):
        for n, verdict in ((14, 'equal'), (15, 'differs')):  # 6 of 60 there
            self.assertEqual(verdicts(good() | {'without': self.often(6), 'trap': self.often(n)})['mem_hook_latency'], verdict)

    def test_both_groups_count_for_what_is_often_long(self):
        for first, second in ((7, 11), (11, 7)):  # 18 of 120 together, which is OFTEN; the group with 7 of 60 alone does not say it
            text = timed(self.often(first, groups=(0,)), 'read', 'site', [1000] * second + [100] * (ROUNDS - second), groups=(1,))
            one = rows.judge(good() | {'trap': text}, answers())['mem_hook_latency']
            self.assertEqual((one['verdict'], one['arms']), ('differs', ['trap']))

    def test_two_groups_of_which_one_is_often_long(self):
        for group in (0, 1):
            one = rows.judge(good() | {'idle': self.often(12, groups=(group,))}, answers())['mem_hook_latency']
            self.assertEqual(one['verdict'], 'not decided')
            self.assertTrue(any('two groups that differ in nothing' in x for x in one['why']), one['why'])

    def test_the_least_samples_that_share_needs(self):
        error = lambda n: ((2 * n + 1) / (12 * n * n)) ** .5
        self.assertGreaterEqual(rows.SHARE - .5, 3 * error(rows.LEAST))
        self.assertLess(rows.SHARE - .5, 3 * error(rows.LEAST - 1))


if __name__ == '__main__':
    unittest.main()
