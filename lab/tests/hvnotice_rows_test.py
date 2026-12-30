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
CALLS = {'bytes': 3 * PASSES, 'times': 8 * ROUNDS, 'frames': 977}
BURST, STOPS = 3, 40


def program(slow=(), group=(), seed=1, dead=(), half=(), there=(9, 38), rf=(0, 38)):
    """What hvnotice.exe says. @param slow (op, page) that take an exit. @param group (op, page) of which only group 1 does
    @param dead bursts in which the count does not move. @param half bursts in which it does so for a part of the time, and the samples are of that
    part. @param there, rf stops at `site` and in the string instruction that had RF = 1, and those that showed RF = 1"""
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
    ticks = [900000 + draw.randrange(90000) for _ in range(ROUNDS // BURST)]
    moved = [0 if b in dead else t // 5 if b in half else 2 * t for b, t in enumerate(ticks)]
    listed = lambda values: ','.join(map(str, values))
    lines.append(f'bursts n={len(ticks)} rounds={BURST} waited={listed([500] * len(ticks))} ticks={listed(ticks)} moved={listed(moved)}')
    for op, page in rows.KINDS:
        for n in (0, 1):
            exits = (op, page) in slow or n and (op, page) in group
            for clock in rows.CLOCKS:
                values = [draw.choice((86, 129, 172)) + (40000 + draw.randrange(9000) if exits else 0) for _ in range(ROUNDS)]
                if clock == 'count':
                    values = [0 if i // BURST in (*dead, *half) else x for i, x in enumerate(values)]
                lines.append(f'time op={op} page={page} group={n} clock={clock} n={ROUNDS} values={listed(values)}')
    lines.append(f'done=times calls={CALLS["times"]} faults=0 results_wrong=0 ms=1.0')
    lines += [f'stopped at={at} stops={STOPS} there={a} rf={b}' for at, a, b in zip(rows.STOPS, there, rf)]
    return '\n'.join([*lines, f'done=frames calls={CALLS["frames"]} faults=0 results_wrong=0 ms=1.0', 'hvnotice-v1 result=DONE', ''])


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


class StillClocks(unittest.TestCase):
    """The count stands still in some bursts, and its samples there are 0: that is no time, and no agreement with the other clock either."""
    def latency(self, **arms):
        found = rows.judge(good() | arms, answers())
        self.assertEqual({row: one['verdict'] for row, one in found.items() if row != 'mem_hook_latency'}, dict.fromkeys(rows.ROWS[:3], 'equal'))
        return found['mem_hook_latency']

    def test_no_difference_with_a_clock_that_stood_still_is_not_decided(self):
        for arm in rows.ARMS:
            one = self.latency(**{'trap': program(seed=9)} | {arm: program(seed=5, dead=MOST)})
            self.assertEqual(one['verdict'], 'not decided')
            self.assertTrue(any(x.startswith('no difference') and f'{arm}: the clock `count` stood still in 8 of 20' in x for x in one['why']), one['why'])

    def test_a_difference_by_the_other_clock_stands_and_the_still_one_is_named(self):
        for arm in rows.ARMS:
            one = self.latency(**{arm: program(EXITS if arm == 'trap' else (), seed=5, dead=MOST)})
            self.assertEqual((one['verdict'], one['arms']), ('differs', ['trap']))
            self.assertEqual(len(one['notes']), 1)
            self.assertIn(f'{arm}: the clock `count` stood still', one['notes'][0])

    def test_a_few_still_bursts_are_left_out(self):
        self.assertEqual(self.latency(trap=program(seed=9, dead=FIRST))['verdict'], 'equal')
        one = self.latency(trap=program(EXITS, seed=4, dead=FIRST))
        self.assertEqual((one['verdict'], one['notes']), ('differs', []))
        self.assertIn('execute: site slower than ran by count', one['shown']['trap']['slower'])

    def test_a_count_that_stood_in_a_part_of_a_burst_is_left_out_too(self):
        run = rows.read_run(program(dead=(2,), half=(5, 11)))
        self.assertEqual(rows.still(run, 'count'), [2, 5, 11])
        self.assertEqual(rows.still(run, 'tsc'), [])
        self.assertNotIn(0, rows.samples(run, 'read', 'data', 1, 'count'))
        self.assertEqual(len(rows.samples(run, 'read', 'data', 1, 'tsc')), ROUNDS)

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
            self.assertEqual(one['verdict'], 'not decided')

    def test_a_tsc_that_stands_still_is_named(self):
        lines = [' '.join(x if not x.startswith('ticks=') else 'ticks=' + ','.join(['0'] * 20) for x in line.split(' ')) for line in program(seed=9).splitlines()]
        one = self.latency(trap='\n'.join(lines))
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
            self.assertTrue(any(want in x for x in one['notes']), one['notes'])
        self.assertEqual(self.flags()['notes'], [])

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

    def test_one_round_that_has_not_decided_is_named(self):
        one = self.both(program(EXITS, seed=4), program(seed=5, dead=MOST))
        self.assertEqual((one['verdict'], one['why']), ('differs', ['round 2 has not decided']))
        self.assertIn('from 1 boot ', one['sure'])
        self.assertEqual(self.both(program(seed=5, dead=MOST))['verdict'], 'not decided')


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

    def test_the_least_samples_that_share_needs(self):
        error = lambda n: ((2 * n + 1) / (12 * n * n)) ** .5
        self.assertGreaterEqual(rows.SHARE - .5, 3 * error(rows.LEAST))
        self.assertLess(rows.SHARE - .5, 3 * error(rows.LEAST - 1))


if __name__ == '__main__':
    unittest.main()
