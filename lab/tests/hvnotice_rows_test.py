"""The reader of lab/guest/hvnotice.c against made runs: what each verdict needs, and what takes it away.

The lines have the form that hvnotice.exe prints; the values are made. Run from the checkout root:
python -B -m unittest lab.tests.hvnotice_rows_test
"""
import random
import unittest

from lab import hvnotice_rows as rows

SITE, FAULT = 0x7FF712341000, 0x7FF712341010
PASSES, ROUNDS = 5, 60
REGISTERS = {'none': 0, 'beside': 0xfd000051, 'same': 0xd000015, 'four': 0xfd000055}
BIT = {'ran': 1, 'site': 2, 'store': 4, 'load': 8}
CALLS = {'bytes': 3 * PASSES, 'times': 8 * ROUNDS}


def program(slow=(), group=(), seed=1):
    """What hvnotice.exe says. @param slow (op, page) that take an exit. @param group (op, page) of which only group 1 does"""
    draw = random.Random(seed)
    lines = ['hvnotice begin pid=1 base=7ff712320000 bytes=55000 negative=none', f'place=site address={SITE:x}', f'place=fault address={FAULT:x}',
             'place=ran address=7ff712342000', 'place=data address=730000', 'processors measured=8 other=4 lfence=1', 'hvnotice ready']
    lines += [f'bytes who={who} passes={PASSES} differ=0 first=0 read=ab file=ab' for who in ('inside', 'outside', 'other')]
    lines += ['changed rounds=6 read_wrong=0 ran_wrong=0', f'done=bytes calls={CALLS["bytes"]} faults=0 results_wrong=0 ms=1.0']
    for phase, places in rows.PLACES.items():
        dr7 = REGISTERS[phase]
        lines.append(f'set phase={phase} wanted={dr7:x} dr7={dr7:x}')
        lines += [f'seen phase={phase} at={at} n={PASSES} dr6={0xffff0ff0 | BIT[at]:x} dr7={dr7 | 0x400:x} flags=202' for at in places]
        lines += [f'seen phase={phase} at={at} n={PASSES} dr6=0 dr7=0 flags={"10202" if at.startswith("fault") else "202"}' for at in rows.FLAGS]
        lines.append(f'done={phase} calls={PASSES} faults={PASSES} results_wrong=0 ms=1.0')
    for op, page in rows.KINDS:
        for n in (0, 1):
            exits = (op, page) in slow or n and (op, page) in group
            for clock in rows.CLOCKS:
                values = [draw.choice((86, 129, 172)) + (40000 + draw.randrange(9000) if exits else 0) for _ in range(ROUNDS)]
                lines.append(f'time op={op} page={page} group={n} clock={clock} n={ROUNDS} values={",".join(map(str, values))}')
    return '\n'.join([*lines, f'done=times calls={CALLS["times"]} faults=0 results_wrong=0 ms=1.0', 'hvnotice-v1 result=DONE', ''])


def answers(change=lambda step, site, fault: None):
    """What hvorder.py says to `traps` in front of the first order and behind each. `change` can spoil the counts of a step."""
    site, fault = (dict(hits=0, interrupted=0, visits=0, waits=0, silent=0, paused='') for _ in range(2))
    lines = []

    def tell():
        for number, address, c in ((64, SITE, site), (65, FAULT, fault)):
            lines.append(f'10:00:00.000 trap site={number} id=1 address={address:#x} frame=0x2000 cpl=3 hits={c["hits"]} interrupted={c["interrupted"]} '
                         f'records=1 of 1 visits={c["visits"]} resumed=0 waits={c["waits"]} silent={c["silent"]}{c["paused"]}')
        lines.append('10:00:00.000 traps on sites=2')
    tell()
    for step in rows.STEPS:
        calls = CALLS.get(step, PASSES)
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

    def test_a_bench_that_is_not_as_the_manual_says_is_noted(self):
        texts = {arm: text.replace('dr6=ffff0ff8', 'dr6=ffff0ff0').replace('at=pushf-ran n=5 dr6=0 dr7=0 flags=202', 'at=pushf-ran n=5 dr6=0 dr7=0 flags=10202')
                 for arm, text in good().items()}
        found = rows.judge(texts, answers())
        for row in ('dbg_guest_hwbp_works', 'dbg_rf_visibility'):
            self.assertEqual(found[row]['verdict'], 'equal')
            self.assertEqual(len(found[row]['notes']), 1)
        self.assertFalse(any(one['notes'] for one in rows.judge(good(), answers()).values()))

    def test_whose_it_is_follows_from_the_first_arm_that_shows_it(self):
        change = ('mem_read_vs_execute', 'ran_wrong=0', 'ran_wrong=1', 1)
        self.assertIn('without an order', self.differs(*change, arms=('trap',))['sure'])
        self.assertIn('the plain image', self.differs(*change, arms=('idle', 'trap'))['sure'])
        self.assertIn('not known', self.differs(*change, arms=('plain', 'idle', 'trap'))['whose'])


class NotDecided(unittest.TestCase):
    def none_decided(self, texts, orders=None, names=rows.ROWS):
        found = verdicts(texts, orders)
        self.assertEqual([name for name in rows.ROWS if found[name] == 'not decided'], [name for name in rows.ROWS if name in names])

    def test_each_arm_is_needed(self):
        for arm in rows.ARMS:
            self.none_decided({name: text for name, text in good().items() if name != arm})

    def test_a_run_that_is_not_whole(self):
        for old, new in (('hvnotice-v1 result=DONE\n', ''), ('hvnotice-v1 result=DONE', 'hvnotice-v1 result=BAD'), ('done=same ', 'gone=same '),
                         ('bytes who=other', 'bites who=other'), ('time op=read page=data group=1 clock=count', 'tame'), (f'n={ROUNDS} values=', f'n={ROUNDS} values=1,')):
            self.none_decided(good() | {'idle': good()['idle'].replace(old, new)})

    def test_other_orders_in_one_arm(self):
        self.none_decided(good() | {'plain': good()['plain'].replace(f'done=bytes calls={CALLS["bytes"]}', 'done=bytes calls=3')})

    def test_three_breakpoints_for_four(self):
        texts = good()
        self.none_decided(texts | {'trap': texts['trap'].replace('wanted=fd000055 dr7=fd000055', 'wanted=fd000055 dr7=d000015')},
                          names=('dbg_guest_hwbp_works', 'dbg_rf_visibility'))

    def test_reports_that_found_no_place(self):
        texts = good()
        self.none_decided(texts | {'trap': texts['trap'].replace('done=four', 'seen phase=four at=lost n=1 dr6=0 dr7=0 flags=0\ndone=four')},
                          names=('dbg_guest_hwbp_works', 'dbg_rf_visibility'))

    def test_the_same_fault_in_every_arm_is_not_equal(self):
        for old, new, names in (('differ=0', 'differ=1', ('mem_read_vs_execute',)), ('read_wrong=0', 'read_wrong=1', ('mem_read_vs_execute',)),
                                ('phase=four at=load n=5', 'phase=four at=elsewhere n=5', ('dbg_guest_hwbp_works', 'dbg_rf_visibility'))):
            self.none_decided({arm: text.replace(old, new) for arm, text in good().items()}, names=names)

    def test_two_groups_of_one_arm_that_differ(self):
        for arm in rows.ARMS:
            self.none_decided(good() | {arm: program(group=(('read', 'ran'),), seed=7)}, names=('mem_hook_latency',))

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

    def test_a_clock_that_stands_still_is_no_difference(self):
        self.assertFalse(rows.slower([0] * 9, [0] * 9))


if __name__ == '__main__':
    unittest.main()
