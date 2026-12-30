"""The reader of HV:IP:TRAP:PARTS= and of lab/guest/hvonecall.c against made lines.

The lines have the form that ip_parts_tell() and hvonecall.exe print; the values are made. Run from the checkout root:
python -B -m unittest lab.tests.trap_parts_test
"""
import unittest

from lab import trap_parts as parts

CALLS, REST = 48, 28000
TICKS = {'IN': {'EXIT': 300, 'STORE': 900000, 'READ': 40000, 'WRITE': 50000, 'LAST': 200}, 'HIT': {'CONTROL': 7000, 'CHECK': 60000, 'LAST': 200},
         'OUT': {'JUDGE': 500, 'ROOT': 800, 'READ': 40000, 'WRITE': 50000, 'LAST': 200}}
OUTSIDE = {'HIT': 30000, 'OUT': 20000}


def lines(number, calls, more=(), kinds=parts.KINDS):
    """The answer to one order `traps` behind `calls` trapped calls. @param more (kind, part, ticks) that each call takes beyond TICKS"""
    said = []
    for kind in kinds:
        each = {part: TICKS[kind].get(part, 0) for part in parts.PIECES}
        for at, part, ticks in more:
            if at == kind:
                each[part] += ticks
        each |= {'WHOLE': sum(each.values()), 'OUTSIDE': OUTSIDE.get(kind, 0)}
        for word in parts.WORDS:
            row = {part: x * calls if word == 'SUM' else x if calls else 0 for part, x in each.items()}
            said.append(f'{parts.HEAD}{number:016X}:{kind}:{word}:EXITS={calls:016X}:GAPS={calls if kind in OUTSIDE else 0:016X}' +
                        ''.join(f':{part}={x:016X}' for part, x in row.items()))
    return '\n'.join(said) + '\n'


def one_call(more=()):
    return sum(sum(x.values()) for x in TICKS.values()) + sum(OUTSIDE.values()) + sum(ticks for *_, ticks in more) + REST


def program(more=(), trapped=None, ran=129, write=158000, wrong=0):
    """What hvonecall.exe says: the phase `before` the trap, and `trap`"""
    text = 'hvonecall begin pid=1 base=7ff700000000 bytes=5000\nhvonecall ready\n'
    for phase, site, beside, one in (('before', 129, 129, 158000), ('trap', trapped or one_call(more), ran, write)):
        for page, ticks in (('site', site), ('ran', beside)):
            text += f'time phase={phase} op=call page={page} n={CALLS} values={",".join([str(ticks)] * CALLS)}\n'
        text += f'done=calls phase={phase} n={CALLS} wrong={wrong} ms=1.0\n'
        text += f'time phase={phase} op=write page=ran n=12 values={",".join([str(one)] * 12)}\ndone=writes phase={phase} n=12 wrong=0 ms=1.0\n'
    return text


def read(more=(), **words):
    orders = parts.read_parts('HV:CFG:V=1\n' + lines(1, 0) + lines(2, CALLS, more))
    return parts.account(parts.between(orders[1], orders[2]), parts.read_program(program(more, **words))['trap', 'call', 'site'])


class TrapPartsTest(unittest.TestCase):
    def test_the_parts_and_the_rest_are_what_the_guest_measured(self):
        one = read()
        self.assertEqual(one['parts']['IN']['STORE'], 900000)
        self.assertEqual((one['guest'], one['rest']), (one_call(), REST))
        self.assertEqual(one['whole'] + one['outside'] + one['rest'], one['guest'])
        self.assertEqual(parts.differences(one), [])
        said = []
        parts.table(one, said.append)
        self.assertEqual(len(said), len(parts.PARTS) + 3)
        self.assertRegex(said[parts.PARTS.index('STORE') + 2], r'^STORE +900000 +0 +0 +900000 +\d+\.\d%$')

    def test_a_delay_shows_in_its_part_alone(self):
        good = read()
        for kind in parts.KINDS:
            for part in parts.PIECES:
                one = read([(kind, part, 77000)])
                moved = [(k, p) for k in parts.KINDS for p in parts.PIECES if one['parts'][k][p] != good['parts'][k][p]]
                self.assertEqual(moved, [(kind, part)])
                self.assertEqual(one['rest'], REST)

    def test_the_calls_in_front_do_not_count(self):
        orders = parts.read_parts(lines(1, 5, [('IN', 'STORE', 10 ** 6)]) + lines(2, 5 + 2 * CALLS, [('IN', 'STORE', 10 ** 6)]))
        came = parts.between(orders[1], orders[2])
        self.assertEqual((came['IN']['exits'], came['IN']['ticks']['STORE'], came['IN']['fresh']), (2 * CALLS, 2 * CALLS * 1900000, False))
        with self.assertRaisesRegex(ValueError, 'went back'):
            parts.between(orders[2], orders[1])

    def test_the_ticks_are_for_a_call_and_not_for_an_exit(self):
        orders = parts.read_parts(lines(1, 0) + lines(2, 2 * CALLS))  # each call was interrupted, and went in, hit and went out twice
        one = parts.account(parts.between(orders[1], orders[2]), [2 * one_call()] * CALLS)
        self.assertEqual((one['parts']['IN']['STORE'], one['rest']), (2 * 900000, 2 * REST))

    def test_one_long_call_is_in_the_account(self):
        orders = parts.read_parts(lines(1, 0) + lines(2, CALLS))
        one = parts.account(parts.between(orders[1], orders[2]), [one_call()] * (CALLS - 1) + [one_call() + 1000 * CALLS])
        self.assertEqual((one['guest'], one['median'], one['rest']), (one_call() + 1000, one_call(), REST + 1000))  # the sums have it too

    def test_what_is_not_as_expected_is_named(self):
        for more, words, want in (([('HIT', 'CHECK', 2000000)], {}, 'the largest part is CHECK of HIT'), ([], {'trapped': one_call() * 2}, 'the rest is'),
                                  ([], {'trapped': one_call() - REST + 14000}, 'the rest is 14000 ticks and OUTSIDE of HIT 30000'),
                                  ([], {'trapped': one_call() - 2 * REST}, 'more than the guest measured')):
            said = parts.differences(read(more, **words))
            self.assertEqual(len(said), 1, said)
            self.assertIn(want, said[0])
        one = read()
        one['exits']['HIT'] = 2 * CALLS
        self.assertEqual([x.split(' for ')[0] for x in parts.differences(one)][:1], [f'{2 * CALLS} exits HIT'])
        one = read()
        one['gaps']['OUT'] = 0
        self.assertIn('exits OUT had another exit in front', '\n'.join(parts.differences(one)))

    def test_the_controls(self):
        self.assertEqual(parts.controls(parts.read_program(program())), [])
        self.assertIn('`ran` beside the trap', '\n'.join(parts.controls(parts.read_program(program(ran=5000)))))
        self.assertIn('a write to the tracked page', '\n'.join(parts.controls(parts.read_program(program(write=500000)))))

    def test_the_cost_of_the_instrument(self):
        self.assertEqual(len(parts.own_cost([[100, 100], [104, 104]], [[105, 105], [103, 103]])), 1)
        self.assertIn('more than a tenth', '\n'.join(parts.own_cost([[100, 100]], [[120, 120]])))

    def test_the_stored_entries(self):
        line = lambda number, entries: f'{parts.STORED}{number:016X}:ENTRIES={entries:016X}\n'
        self.assertEqual(parts.read_stored('HV:CFG:V=1\n' + line(1, 0) + lines(2, CALLS) + line(2, 2048 * CALLS)), {1: 0, 2: 2048 * CALLS})
        self.assertEqual(parts.read_stored(lines(1, 0)), {})
        for text, want in ((line(1, 5)[:-3], 'is not whole'), (line(1, 5) * 2, 'there twice'), (line(2, 5), 'the orders with'), (line(1, 5) + line(2, 4), 'went back')):
            with self.assertRaisesRegex(ValueError, want):
                parts.read_stored(text)

    def test_exits_of_one_processor(self):
        text = 'processor 2 id=2 state=guest exits=5 out=none\nprocessor 3 id=3 state=guest exits=70 out=none\nprocessor 3 id=3 state=guest exits=90 out=none\n'
        self.assertEqual(parts.exits_of(text, 3), [70, 90])

    def test_lines_that_are_not_whole_are_refused(self):
        good = lines(1, 0) + lines(2, CALLS)
        cut = good.splitlines()
        for text, want in (('\n'.join(cut[:-1]), 'the lines of OUT are not all there'), (good.replace(':SITES=', ':SITE=', 1), 'other parts than'),
                           ('\n'.join([cut[0][:200], *cut[1:]]), 'other parts than|is not whole'), (good + cut[0], 'is there twice'), (lines(2, 1), 'the orders are'),
                           (lines(1, 1).replace(f':STORE={900000:016X}', f':STORE={900001:016X}'), 'do not add up'),
                           (lines(1, 1).replace(f':HIT:MOST:EXITS={1:016X}', f':HIT:MOST:EXITS={2:016X}'), 'other counts')):
            with self.assertRaisesRegex(ValueError, want):
                parts.read_parts(text)
        for text, want in ((program(wrong=3), 'returned something else'), (program().replace('n=48 values=129,', 'n=48 values=', 1), '47 times and n=48'),
                           (program().replace('ready', 'gone'), 'not ready')):
            with self.assertRaisesRegex(ValueError, want):
                parts.read_program(text)


if __name__ == '__main__':
    unittest.main()
