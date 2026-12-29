"""The analyst's end of the serial line against a hypervisor made here: a port that keeps few bytes and can lose
some, log lines between the bytes of a frame, and answers that get lost.

Run from the checkout root: python -B -m unittest lab.tests.hvorder_test
"""
import contextlib
import hashlib
import io
import os
import re
import struct
import tempfile
import unittest
from unittest import mock

from lab import hvorder as h

HELLO_LINE = bytes.fromhex('c0 81 84 80 80 80 b8 a4 b4 ba a0 89 c1')  # the same bytes are in ip_order_test.c
CODE = bytes(range(1, 65)) + bytes(64) + bytes(range(100, 164))
BASE, PROCESS = 0x7FF612340000, 0x1AB000


def program():
    """A PE32+ file with code at 1000h and an export table at 2000h: target at 1080h."""
    head = bytearray(0x400)
    head[:2] = b'MZ'
    struct.pack_into('<I', head, 0x3C, 0x80)
    head[0x80:0x84] = b'PE\0\0'
    struct.pack_into('<H', head, 0x86, 2)
    struct.pack_into('<H', head, 0x94, 0xF0)
    struct.pack_into('<H', head, 0x98, 0x20B)
    struct.pack_into('<I', head, 0x98 + 112, 0x2000)
    for i, (rva, at, flags) in enumerate(((0x1000, 0x400, 0x60000020), (0x2000, 0x600, 0x40000040))):
        struct.pack_into('<4I', head, 0x98 + 0xF0 + 40 * i + 8, 0xC0, rva, 0x200, at)
        struct.pack_into('<I', head, 0x98 + 0xF0 + 40 * i + 36, flags)
    exports = bytearray(0x200)
    struct.pack_into('<5I', exports, 20, 1, 1, 0x2040, 0x2050, 0x2060)
    struct.pack_into('<I', exports, 0x40, 0x1080)
    struct.pack_into('<I', exports, 0x50, 0x2070)
    exports[0x70:0x77] = b'target\0'
    return bytes(head) + CODE.ljust(0x200, b'\0') + bytes(exports)


class Board:
    """The hypervisor's end, as a link."""

    def __init__(self, window=15, lose=(), mute=(), noise=b''):
        self.window, self.lose, self.mute, self.noise = window, set(lose), set(mute), noise
        self.out, self.six, self.taken, self.count, self.frames = bytearray(), None, 0, 0, 0
        self.on, self.last, self.done, self.room = False, None, [], 1
        self.down = 0  # why its site is not up
        self.level = 3  # and its privilege level, as Arm takes it
        self.watch = (0,) * 23
        self.records = []
        self.track = [1, 1, 0, 1, 7, 2] + [0] * 28  # the answer to Tracking
        self.runs, self.pages, self.opened = [], {}, []  # caught records; copies by their number; frames
        self.part, self.parts = ((0,) * 20, [], {}), []  # the last copy of a process, as part() makes them; those to come
        self.soon = 0  # so many orders for a copy come before that machine has run long enough
        self.places, self.calls_seen = [], (0,) * 11  # places as struct.pack('<6Q') makes them; IpCallsSeen
        self.calls_cost = (0, 0)  # IpTraps.share and least[0]
        self.traps, self.traps_end = [], (0, 0)  # sites as trap_told() makes them; IpTrapOver, and how many ended with the tracking

    def write(self, data):
        assert len(data) <= self.room, 'more than the port can keep'
        for byte in data:
            self.count += 1
            if self.count not in self.lose:
                self._take(byte)
        return len(data)

    def read(self):
        data, self.out = bytes(self.out[:7]), self.out[7:]
        return b''.join(bytes([byte]) + self.noise for byte in data)

    def close(self):
        pass

    def _take(self, byte):
        if byte == h.BEGIN:
            self.six, self.taken = [], 0
        elif self.six is None:
            return
        self.taken += 1
        self.out.append(h.TAKEN | self.taken & 15)
        if byte == h.END:
            whole, self.six = h.unframe(self.six), None
            self._frame(whole)
        elif byte != h.BEGIN:
            self.six.append(byte & 63)

    def _frame(self, whole):
        self.frames += 1
        if whole is None:
            answer = h.frame(h.REFUSED, 0, b'\0ORDER DAMAGED')
        elif self.on and self.last and self.last[0] == whole[1] and whole[0] not in (h.HELLO, h.RESUME):
            answer = self.last[1]
        else:
            kind, number, body = whole
            words = struct.unpack(f'<{len(body) // 8}Q', body)
            self.done.append((kind, *words))
            got = self._answer(kind, words) if self.on or kind in (h.HELLO, h.RESUME, h.STATE) else 'ORDER ALONE'
            answer = h.frame(h.REFUSED, number, bytes([kind]) + got.encode()) if isinstance(got, str) else h.frame(kind | 0x80, number, got)
            self.last = number, answer
        if self.frames not in self.mute:
            self.out += answer

    def _answer(self, kind, words):
        if kind in (h.HELLO, h.RESUME):
            self.on, self.room = True, self.window
            return struct.pack('<6Q', h.VERSION, self.window, 2, 1000, 5000, 77)
        if kind == h.BYE:
            self.on = False
            return b''
        if kind == h.STATE:
            return struct.pack('<9Q', self.on, len(self.done), 0, 9, 10, 11, 12, 13, 14)
        if kind == h.PROCESSORS:
            return struct.pack('<14Q', 0, 3, 77, 306, 0x400, 2, 0x60, 5, 4, 8, 0, 0, 0, 0)
        if kind == h.PROCESSES:
            return struct.pack('<Q', 0) + struct.pack('<QQQII', 0x5000, 0x10, 0x20, 3, 1) + struct.pack('<QQQII', PROCESS, BASE + 0x1090, BASE + 0x1005, 9, 2)
        if kind == h.REGISTERS:
            return struct.pack('<51Q', *range(51)) if words[0] < 2 else 'ORDER PROCESSOR'
        if kind == h.MEMORY:
            process, address, size = words
            if process != PROCESS:
                return 'MEMORY NOT PRESENT'
            return CODE.ljust(0x1000, b'\0')[address - BASE - 0x1000:][:size]
        if kind in (h.ARM, h.DISARM):
            return struct.pack('<2Q', 0, 4)
        if kind == h.SITE:
            return struct.pack('<11Q', self.down, 4, PROCESS, BASE + 0x1080, self.level, not self.down, 70000, 0, 0, 0, 0)
        if kind in (h.WATCH, h.UNWATCH):
            return struct.pack('<Q', 5)
        if kind == h.WATCHING:
            return struct.pack('<23Q', *self.watch)
        if kind == h.RECORD:
            return struct.pack('<2Q', 6, self.down) + (self.records.pop(0) if self.records else b'')
        if kind in (h.TRACK, h.UNTRACK):
            return struct.pack('<Q', 1)
        if kind in (h.TRAP, h.UNTRAP, h.TRAP_AGAIN):
            return struct.pack('<2Q', h.TRAP_FIRST if kind == h.TRAP else words[0], 8)
        if kind == h.TRAPS:  # one in one answer
            at = words[0]
            return struct.pack('<3Q', at + 1 if at + 1 < len(self.traps) else 0, *self.traps_end) + b''.join(self.traps[at:at + 1])
        if kind in (h.CALLS, h.UNCALLS, h.CALLS_AGAIN):
            return struct.pack('<2Q', 3, 2)
        if kind == h.CALLED:  # two in one answer
            at = words[0]
            return (struct.pack('<14Q', at + 2 if at + 2 < len(self.places) else 0, *self.calls_seen, *self.calls_cost) +
                    b''.join(self.places[at:at + 2]))
        if kind == h.TRACKING:
            return struct.pack('<34Q', *self.track)
        if kind == h.CAUGHT:  # two in one answer
            return struct.pack('<Q', 1) + b''.join([run for run in self.runs if struct.unpack_from('<Q', run)[0] >= words[0]][:2])
        if kind == h.COPY:
            return self.pages.get(words[0], 'TRACK NO COPY')
        if kind == h.OPENED:
            at = words[0]
            return struct.pack('<Q', at + 1 if at + 1 < len(self.opened) else 0) + b''.join(self.opened[at:at + 1])
        if kind in (h.PART, h.FRAMES):
            if self.soon:
                self.soon -= 1
                return 'COPY TOO SOON'
            self.part = self.parts.pop(0)
        if kind in (h.PART, h.FRAMES, h.PART_NOW):
            return struct.pack('<20Q', *self.part[0])
        if kind in (h.PART_LIST, h.PART_PAGE) and words[0] != self.part[0][0]:
            return 'COPY ANOTHER'
        if kind == h.PART_LIST:  # two in one answer
            return b''.join(self.part[1][words[1] - 1:][:2])
        if kind == h.PART_PAGE:
            return self.part[2].get(words[1], 'COPY NO PAGE')
        return 'ORDER UNKNOWN'


class Quiet(Board):
    """Its session ends by itself before orders of these kinds, one after the other."""

    def __init__(self, *before):
        super().__init__()
        self.before = list(before)

    def _frame(self, whole):
        if whole and self.before[:1] == [whole[0]]:
            self.before.pop(0)
            self.on = False
        super()._frame(whole)


def record(silent=0):
    return (struct.pack('<4Q', 7000, BASE + 0x1080, 0x246, PROCESS) + struct.pack('<16Q', *range(0x100, 0x110)) +
            struct.pack('<4Q', 0xAA, 0xBB, 0xCC, 0xDD) + struct.pack('<IiBBBBi', 1, 5, 0, 3, 2, silent, 4))


def run(number, page, copy, why=2, stored=1, linear=0x401000, opens=0, efer=0x500, cs=0x29B, since=0, marks=0, frame=0x7000):
    """An IpTrackRecord of ip_track.h, field by field."""
    return (struct.pack('<9Q', number, 5000 + 1000 * number, PROCESS, linear, frame, linear + 0x10, 0, 0x80050033, efer) +
            struct.pack('<3I', cs, copy, 1) + bytes([why, stored, 3, marks]) + hashlib.sha256(page).digest() + struct.pack('<2Q', opens, since))


def trap_told(number, address, frame=0x7000, hot=0, silent=0):
    """An IpTrapTold of ip_trap.h, field by field."""
    return struct.pack('<14Q', number, 7, address, frame, 3, hot, 16, 2, 5, 1, 0, 9, 4, silent)


ABSENT, REFUSED = 3, 4


def part(number, low, high, following=0, moved=0, process=PROCESS, gaps=(), changing=(), compared=None):
    """A copy of the pages from `low` on up to `following` or `high`: the IpCopyTold, the IpCopyRecords and the store.
    @param gaps (ABSENT or REFUSED, address, pages): records of more than one page.
    @param changing numbers of the pages that were others at the second read.
    @param compared pages that were read twice, if not all."""
    store, rows = {}, []
    for n, linear in enumerate(range(low, following or high, 0x1000), 1):
        store[n] = bytes([number, n]) * 0x800
        rows.append(struct.pack('<4QI4B', linear, 0x700000 + 0x1000 * n, 0x700007 + 0x1000 * n, 1, n, 1, 3, 12, n in changing))
    rows += [struct.pack('<4QI4B', linear, 0, 0xABC0E0, count, 0, what, 0, 12, 0) for what, linear, count in gaps]
    absent, refused = (sum(count for what, _, count in gaps if what == kind) for kind in (ABSENT, REFUSED))
    told = (number, 4 if following else 1, process, low, high, following, len(rows), len(store), 0, absent, refused, moved, 5000 + number, 20,
            70, 0x80050033, 0x6F8, 0xD01, len(store) if compared is None else compared, len(changing))
    return told, rows, store


class HvOrderTest(unittest.TestCase):
    def setUp(self):
        for name, value in (('SILENT', 0.05), ('KNOCK', 0.03), ('LAST', 0.05)):
            patch = mock.patch.object(h, name, value)
            patch.start()
            self.addCleanup(patch.stop)
        self.log, self.lines = bytearray(), []

    def session(self, board):
        session = h.Session(board, self.log.extend)
        session.begin(2)
        return session

    def main(self, board, *commands):
        out, errors = io.StringIO(), io.StringIO()
        with mock.patch.object(h, 'open_link', lambda name: board), contextlib.redirect_stdout(out), contextlib.redirect_stderr(errors):
            code = h.main(['x', '--wait', '2', '--log', os.devnull, *commands])
        self.errors = errors.getvalue()
        return code, out.getvalue().splitlines()

    def test_frames(self):
        self.assertEqual(h.frame(h.HELLO, 1), HELLO_LINE)
        for size in (0, 1, 2, 3, 8, 208, 4096):
            line = h.frame(0x86, 9, bytes(i & 255 for i in range(size)))
            self.assertEqual(h.Ear(self.log.extend).hear(line), [(0x86, 9, bytes(i & 255 for i in range(size)))])
        line = h.frame(0x86, 9, b'memory of the guest')
        for at in range(1, len(line) - 1):
            for bad in (line[:at] + bytes([line[at] ^ 4]) + line[at + 1:], line[:at] + line[at + 1:]):
                ear = h.Ear(self.log.extend)
                self.assertEqual((ear.hear(bad), ear.damaged), ([], 1))

    def test_log_between_bytes(self):
        board = Board(noise=b'HV:IP:X\r\n')
        session = self.session(board)
        self.assertEqual((session.cpus, session.hz, session.window), (2, 1000, 15))
        self.assertEqual(h.words(session.ask(h.STATE))[3], 9)
        self.assertEqual(bytes(self.log).replace(b'HV:IP:X\r\n', b''), b'')
        self.assertTrue(self.log)

    def test_lost_bytes(self):
        for lose in range(14, 60, 5):  # behind Hello
            board = Board(lose=[lose])
            session = self.session(board)
            session.ask(h.ARM, PROCESS, BASE, 3)
            session.ask(h.STATE)
            self.assertEqual([order[0] for order in board.done], [h.HELLO, h.ARM, h.STATE], lose)

    def test_lost_answer_is_not_a_second_order(self):
        board = Board(mute=[2])
        session = self.session(board)
        self.assertEqual(h.words(session.ask(h.ARM, PROCESS, BASE, 3)), (0, 4))
        self.assertEqual((board.frames, len(board.done)), (3, 2))

    def test_small_port_and_nobody(self):
        session = self.session(Board(window=1))  # Board asserts that no byte comes too early
        session.ask(h.ARM, PROCESS, BASE, 3)
        with self.assertRaises(h.Nobody):
            self.session(Board(lose=range(1, 100000)))
        with self.assertRaises(h.Nobody):
            session.link.lose = range(1, 100000)
            session.ask(h.STATE)

    def test_session_is_kept(self):
        board = Board()
        session = self.session(board)
        with mock.patch.object(h, 'ALIVE', 0.05):
            session.sleep(0.3)
        self.assertGreaterEqual(board.done.count((h.STATE,)), 2)

    def test_find_arm_records(self):
        board = Board()
        analyst = h.Analyst(self.session(board), self.lines.append)
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, 'my calls.exe')
            with open(path, 'wb') as file:
                file.write(program())
            analyst.do(f'find "{path}" 0')
        self.assertEqual(self.lines, [f'found my calls.exe process={PROCESS:#x} base={BASE:#x}'])
        analyst.do('arm "my calls.exe!target"')
        self.assertEqual(board.done[-1], (h.ARM, PROCESS, BASE + 0x1080, 3))
        analyst.do('arm "my calls.exe+0x1000" 0x2000 0')
        self.assertEqual(board.done[-1], (h.ARM, 0x2000, BASE + 0x1000, 0))
        board.records.append(record(silent=1))
        del self.lines[:]
        analyst.do('records')
        self.assertIn(' silent: it ran without a hit, behind a breakpoint of the program itself or a page fault there', self.lines[0])
        board.records.append(record())
        del self.lines[:]
        analyst.do('records')
        self.assertNotIn('silent', self.lines[0])
        self.assertIn('at=2.000000', self.lines[0])
        self.assertIn(f'rip={BASE + 0x1080:#x} cr3={PROCESS:#x} cpl=3', self.lines[0])
        self.assertIn('interrupted', self.lines[0])
        self.assertIn('rcx=101 ', self.lines[1])
        self.assertEqual(self.lines[2:], ['  stack aa bb', 'records end lost=6'])
        for wrong in ('arm 0x1000', 'arm nothing.exe!target', 'arm "my calls.exe!other"', 'memory 1 2', 'site x', 'jump 1', 'registers 2'):
            with self.assertRaises(h.Refused, msg=wrong):
                analyst.do(wrong)

    def test_watch(self):
        """The numbers of the orders are those of ip_order.h, written out."""
        board = Board()
        analyst = h.Analyst(self.session(board), self.lines.append)
        analyst.programs['calls.exe'] = h.Program(program()), PROCESS, BASE
        for command, order in (('watch calls.exe', (21, PROCESS, 0)), ('watch 0x5000 0x6000', (21, 0x5000, 0x6000)),
                               ('arm --view calls.exe!target', (16, PROCESS, BASE + 0x1080, 0x103)),
                               ('arm --view 0x1000 0x5000', (16, 0x5000, 0x1000, 0x103)), ('arm --view 0x1000 0x5000 0', (16, 0x5000, 0x1000, 0x100)),
                               ('arm 0x1000 0x5000 0', (16, 0x5000, 0x1000, 0)), ('unwatch', (22,)), ('watching', (23,))):
            analyst.do(command)
            self.assertEqual(board.done[-1], order, command)
        self.assertEqual((self.lines[0], self.lines[-2:]), ('watch id=5', ['unwatch id=5', 'watching nothing so far']))
        for wrong in ('watch', 'watch 1 2 3', 'watch nothing.exe', 'unwatch 1', 'arm --view', 'arm --view 0x1000', 'arm 1 2 3 4', 'arm --view 1 2 3 4'):
            count = len(board.done)
            with self.assertRaises(h.Refused, msg=wrong):
                analyst.do(wrong)
            self.assertEqual(len(board.done), count, wrong)
        del self.lines[:]
        board.watch = (5, 0, PROCESS, 0x6000, 9, 1, 11, 12, 13, 14, 15, 16, 17, 18, 0, 21, 22, 23, 24, 25, 26, 27, 28)
        analyst.do('watching')
        self.assertEqual(self.lines, [f'watching on id=5 process={PROCESS:#x} second=0x6000 pages=9 in=32 out=40 outside=38 stray=44 early=46',
                                      '  processor 0 inside=1 in=11 user=12 delivery=13 outside=14 out=15 same=16 stray=17 early=18',
                                      '  processor 1 inside=0 in=21 user=22 delivery=23 outside=24 out=25 same=26 stray=27 early=28'])
        board.watch = (5, 2) + (0,) * 21
        analyst.do('watching')
        self.assertTrue(self.lines[3].startswith('watching too many writes from outside id=5 process=0x0 '), self.lines[3])
        board.level, board.down = 0x103, 5
        analyst.do('site 0')
        self.assertEqual(self.lines[-2], f'site watch ended id=4 process={PROCESS:#x} address={BASE + 0x1080:#x} cpl=3 hits=70000 view')

    def test_track(self):
        """The numbers of the orders are those of ip_order.h, written out."""
        board = Board()
        analyst = h.Analyst(self.session(board), self.lines.append)
        for command, order in (('track', (24, 1)), ('track --last', (24, 2)), ('untrack', (25,))):
            analyst.do(command)
            self.assertEqual(board.done[-1], order, command)
        self.assertEqual([line for line in self.lines if ' id=' in line], ['track id=1', 'track id=1', 'untrack id=1'])
        self.assertEqual(sum('can notice that in its own timing' in line for line in self.lines), 2)
        for wrong in ('track first', 'track --last 1', 'untrack 1', 'tracking 1', 'caught x', 'save'):
            count = len(board.done)
            with self.assertRaises(h.Refused, msg=wrong):
                analyst.do(wrong)
            self.assertEqual(len(board.done), count, wrong)
        del self.lines[:]
        board.track[2], board.track[6:] = 5, list(range(100, 128))
        board.opened = [struct.pack('<4Q3I4BQ32xQ2I', 0x7000, 0x401234, 0x401000, 2500, 3, 1, 0, 1, 8, 8, 7, 0, 0, 0, 0),
                        struct.pack('<4Q3I4BQ32xQ2I', 0x8000, 0x402234, 0x402000, 1, 17, 0, 2, 1, 0, 0, 0, 0, 77, 88, 4),
                        struct.pack('<4Q3I4BQ32xQ2I', 0x9000, 0, 0, 0, 0, 0, 0, 4, 0, 0, 0, 0, 0, 0, 0),
                        struct.pack('<4Q3I4BQ32xQ2I', 0xA000, 0, 0x403000, 0, 0, 0, 0, 2, 0, 0, 13, 0, 0, 0, 0)]
        analyst.do('tracking')
        self.assertEqual(board.done[-5:], [(26,), (29, 0), (29, 1), (29, 2), (29, 3)])
        self.assertEqual(self.lines, [
            'tracking too much time id=1 keeps=first pages=7 open=2 records=100 copies=101 full=102 full_first=103 skipped=104 first=105 '
            'again=106 kernel=107 written=108 walked=109 outside=110 opened=111 closed=112 changed=113 same=114 longest=115.000ms stale=116 '
            'blind=117 frames=118 spent=119.000ms compared=120 hashed=121 device=122 gap=123.000ms gap_hashed=124.000ms '
            'comparing=125.000ms left=126 gone=127',
            'compared so far: longest time between two looks at a page 123.000ms with a copy, 124.000ms without one. What a device has written and '
            'replaced within that time can have run unseen',
            'may have missed address=0x401000 frame=0x7000 rip=0x401234 opens=3 changed=1 longest=2500.000ms device=0 lost=0',
            'may have missed address=0x402000 frame=0x8000 rip=0x402234 opens=17 changed=0 longest=1.000ms device=4 lost=2',
            'may have missed address=? frame=0x9000 rip=0x0 opens=0 changed=0 longest=0.000ms device=0 lost=0 cannot be copied',
            'may have missed address=0x403000 frame=0xa000 rip=0x0 opens=0 changed=0 longest=0.000ms device=0 lost=0 not compared at the end'])
        board.track = [0] * 34
        analyst.do('tracking')
        self.assertEqual(self.lines[6], 'tracking nothing so far')
        board.track[0] = 1
        del self.lines[:]
        board.track[6] = 3
        page = bytes(range(256)) * 16
        board.runs = [run(1, page, 1, 1), run(2, page, 1, 2, 2, 0, efer=0x500, cs=0x4FB), run(3, page, 0, 4, 3, cs=0x9B, efer=0)]
        analyst.do('caught')
        self.assertEqual(board.done[-3:], [(26,), (27, 1), (27, 3)])
        self.assertEqual(self.lines[0], 'run 1 first address=0x401000 frame=0x7000 rip=0x401010 process=0x1ab000 bits=64 cpu=1 tsc=6000 '
                                        f'at=1.000000 opens=0 copy=1 new sha256={hashlib.sha256(page).hexdigest()}')
        self.assertIn('run 2 again address=? ', self.lines[1])
        self.assertIn(' bits=32 ', self.lines[1])
        self.assertIn(' bits=16 ', self.lines[2])
        self.assertIn(' copy=0 no room ', self.lines[2])
        self.assertEqual(self.lines[3], 'caught records=3')
        # What a device wrote: when it was found, and when the page was last as before. Nothing is known to have run.
        del self.lines[:]
        board.track[6], board.runs = 4, [run(4, page, 2, 5, since=8000)]
        analyst.do('caught 4')
        self.assertEqual(self.lines, ['run 4 by a device address=0x401000 frame=0x7000 process=0x1ab000 cpu=1 tsc=9000 at=4.000000 since=8000 '
                                      f'opens=0 copy=2 new sha256={hashlib.sha256(page).hexdigest()}', 'caught records=1'])
        # Its address leads elsewhere by now, or nothing but the kernel had run there: each has its words, in this order.
        for marks, words in ((1, ' frame passed on'), (2, ' ran at CPL 0 before'), (3, ' frame passed on ran at CPL 0 before')):
            del self.lines[:]
            board.runs = [run(4, page, 2, 5, since=8000, marks=marks)]
            analyst.do('caught 4')
            self.assertTrue(self.lines[0].endswith(f'sha256={hashlib.sha256(page).hexdigest()}{words}'), self.lines)

    def test_traps(self):
        board = Board()
        board.traps = [trap_told(64, 0x401000), trap_told(69, 0x402010, frame=0, hot=1, silent=2), trap_told(72, 0x403000, frame=0)]
        code, out = self.main(board, 'trap --records 3 0x401000', 'trap 0x402010 0', 'traps', 'again 69', 'untrap 64')
        self.assertEqual(code, 0)
        orders = [order for order in board.done if order[0] in (h.TRAP, h.UNTRAP, h.TRAP_AGAIN, h.TRAPS, h.AGAIN)]
        self.assertEqual(orders, [(h.TRAP, 0x401000, 3, 3), (h.TRAP, 0x402010, 0, h.TRAP_RECORDS), (h.TRAPS, 0), (h.TRAPS, 1),
                                  (h.TRAPS, 2), (h.TRAP_AGAIN, 69), (h.UNTRAP, 64)])
        for line in ('trap site=64 id=8', 'trap again site=69 id=8', 'untrap site=64 id=8', 'traps on sites=3',
                     'trap site=64 id=7 address=0x401000 frame=0x7000 cpl=3 hits=5 interrupted=1 records=2 of 16 visits=9 resumed=4 '
                     'waits=0 silent=0',
                     'trap site=69 id=7 address=0x402010 frame=none cpl=3 hits=5 interrupted=1 records=2 of 16 visits=9 resumed=4 '
                     'waits=0 silent=2 paused: it ran without a hit, behind a breakpoint of the program itself or a page fault there',
                     'trap site=72 id=7 address=0x403000 frame=none cpl=3 hits=5 interrupted=1 records=2 of 16 visits=9 resumed=4 '
                     'waits=0 silent=0 waits until its page runs'):
            self.assertIn(line, out)

    def test_calls(self):
        """The numbers of the orders are those of ip_order.h, written out. One page of the program can be read."""
        code = bytearray(0x1000)
        code[0] = code[0x100] = 0xE8  # the page in front of the first one cannot be read
        code[0x200:0x202] = b'\xFF\x15'

        class Calls(Board):
            def _answer(self, kind, words):
                if kind != h.MEMORY:
                    return super()._answer(kind, words)
                process, address, size = words
                if process != PROCESS or address & ~0xFFF != 0x401000:
                    return 'MEMORY NOT PRESENT'
                return bytes(code[address & 0xFFF:][:size])

        def board(state, *seen):
            made = Calls()
            made.watch = (1, 0, PROCESS) + (0,) * 20
            made.calls_seen = (3, state, 2, 5, 12, 1, 9, 6000, *seen)
            made.calls_cost = (738, 11652)
            made.places = [struct.pack('<6Q', 0x7000 + n, back, n + 1, 6000, 7000, back == 0x7FFABC)
                           for n, back in enumerate((0x401105, 0x401206, 0x401300, 0x401002, 0, 0x401105, 0x401005, 0x7FFABC))]
            return made

        on = board(1, 0, 0, 0)
        result, out = self.main(on, 'calls 0x7ff000 0x801000', 'calls', 'calls again', 'uncalls')
        self.assertEqual(result, 0)
        self.assertEqual([order for order in on.done if order[0] in (39, 40, 41, 42)],
                         [(39, 0x7FF000, 0x801000), (42, 0), (42, 2), (42, 4), (42, 6), (41,), (40,)])
        self.assertEqual(sum(order[:3] == (h.MEMORY, PROCESS, 0x4010FE) for order in on.done), 1)  # each address once
        self.assertFalse([order for order in on.done if order[0] == h.MEMORY and order[2] >= 0x7FF000])  # nor one in a library
        head = ('calls on id=3 libraries=2 places=5 calls=12 unplaced=1 returns=9 began=1.000000 pauses=0 missed=0.000ms '
                'share=0.738 least=11652')
        self.assertIn(head, out)
        first = out.index(head)
        self.assertEqual(out[first - 1], 'calls id=3 libraries=2')
        self.assertEqual(out[first + 1:first + 9], [
            'call function=0x7000 back=0x401105 count=1 first=1.000000 last=2.000000',
            'call function=0x7001 back=0x401206 count=2 first=1.000000 last=2.000000',
            'call function=0x7002 back=0x401300 count=3 first=1.000000 last=2.000000 no CALL in front of the return address',
            'call function=0x7003 back=0x401002 count=4 first=1.000000 last=2.000000 '
            'the memory in front of the return address could not be read',
            'call function=0x7004 back=? count=5 first=1.000000 last=2.000000 the top of the stack could not be read, or is 0',
            'call function=0x7005 back=0x401105 count=6 first=1.000000 last=2.000000',
            'call function=0x7006 back=0x401005 count=7 first=1.000000 last=2.000000',
            'call function=0x7007 back=0x7ffabc count=8 first=1.000000 last=2.000000 the return address lies in a library'])
        self.assertEqual(out[first + 9:first + 11], ['calls again id=3 libraries=2', 'uncalls id=3 libraries=2'])
        for state, name in ((2, 'PAUSED'), (3, 'order'), (4, 'tracking ended')):
            still = board(state, 6500, 1, 0)
            out = self.main(still, 'calls')[1]
            self.assertEqual(any(order[0] == h.MEMORY for order in still.done), name == 'PAUSED', name)
            self.assertIn(f'calls {name}: counted until 1.500000, and nothing since. id=3 libraries=2 places=5 calls=12 unplaced=1 '
                          'returns=9 began=1.000000 pauses=1 missed=0.000ms share=0.738 least=11652', out)
        self.assertIn('calls nothing so far', self.main(Board(), 'calls')[1])
        for wrong in ('calls 0x1000', 'calls once', 'calls 1 2 3', 'uncalls 1', 'calls nothing.exe 0x1000'):
            self.assertEqual(self.main(Board(), wrong)[0], 1, wrong)

    def test_calls_of_another_view(self):
        class Anew(Board):
            def _answer(self, kind, words):
                if kind == h.CALLED and words[0]:
                    self.calls_seen = (4, 1) + (0,) * 9
                return super()._answer(kind, words)

        board = Anew()
        board.calls_seen = (3, 1) + (0,) * 9
        board.places = [struct.pack('<6Q', 0x7000 + n, 0, 1, 6000, 7000, 0) for n in range(3)]
        code, out = self.main(board, 'calls')
        self.assertEqual((code, sum(line.startswith('call function=') for line in out)), (1, 2))

    def test_calls_behind_the_end(self):
        """Another process is watched by then. Its memory says nothing about a return address in the first one."""
        other = 0x2CD000

        class Two(Board):
            def _answer(self, kind, words):
                if kind == h.MEMORY:
                    return (b'\xE8' if words[0] == PROCESS else b'\0') * words[2]
                if kind == h.WATCH:
                    self.watch = (1, 0, words[0]) + (0,) * 20
                if kind in (h.CALLS, h.UNWATCH):
                    self.calls_seen = (3, 1 if kind == h.CALLS else 4) + (0,) * 9
                return super()._answer(kind, words)

        board = Two()
        board.places = [struct.pack('<6Q', 0x7000, 0x401105, 1, 6000, 7000, 0)]
        code, out = self.main(board, f'watch {PROCESS:#x}', 'track', 'calls 0x7ff000 0x801000', 'calls', 'unwatch', f'watch {other:#x}', 'calls')
        place = 'call function=0x7000 back=0x401105 count=1 first=1.000000 last=2.000000'
        self.assertEqual((code, [line for line in out if line.startswith('call function=')]),
                         (0, [place, f'{place} not looked for a CALL in front of the return address: the view is over']))
        self.assertEqual({order[1] for order in board.done if order[0] == h.MEMORY}, {PROCESS})

    def test_calls_in_a_session_that_ends(self):
        """The memory in front of a return address is not unreadable then: nobody has looked."""
        class Ends(Board):
            def _answer(self, kind, words):
                got = super()._answer(kind, words)
                if kind == h.WATCHING:  # the last answer before the memory is asked for
                    self.on = False
                return got

        board = Ends()
        board.watch = (1, 0, PROCESS) + (0,) * 20
        board.calls_seen = (3, 1) + (0,) * 9
        board.places = [struct.pack('<6Q', 0x7000, 0x401105, 1, 6000, 7000, 0)]
        analyst = h.Analyst(self.session(board), self.lines.append)
        with self.assertRaisesRegex(h.Refused, '^calls: the session had ended'):
            analyst.do('calls')
        self.assertIn(h.MEMORY, [order[0] for order in board.done])
        self.assertFalse([line for line in self.lines if line.startswith('call function=')])

    def test_call_in_front(self):
        """Near CALLs, each behind bytes that are none, and what is not one. The lengths are those of the tables 1-13 and 1-14 of
        AMD APM vol. 3 (24594 Rev. 3.39, physical pp. 1349-1350), written out."""
        for form in ('E8 01 02 03 04', 'FF D0', 'FF D7', 'FF 10', 'FF 14 24', 'FF 50 08', 'FF 54 24 08', 'FF 90 01 02 03 04',
                     'FF 94 24 01 02 03 04', 'FF 15 01 02 03 04', 'FF 14 25 01 02 03 04', 'FF 14 C5 01 02 03 04', 'FF 55 08'):
            code = bytes.fromhex(form)
            self.assertIs(h.call_in_front(bytes(7) + code), True, form)
            self.assertIs(h.call_in_front(code), True, form)
        for form in ('E9 01 02 03 04', 'E8 01 02 03', 'FF E0', 'FF 20', 'FF 14', 'FF 50', 'FF 15 01 02 03', 'FF 25 01 02 03 04',
                     'FF 10 08', 'FF 14 25', 'FF D0 01', 'FF 18'):
            self.assertIs(h.call_in_front(bytes(7) + bytes.fromhex(form)), False, form)
        for code in (b'', b'\0', bytes(6)):
            self.assertIs(h.call_in_front(code), None)

    def test_version(self):
        """Both sides have to change it together."""
        with open(os.path.join(os.path.dirname(h.__file__), '..', 'firmware', 'ip_order.h'), encoding='utf-8') as file:
            self.assertEqual(re.findall(r'\bIpSerialVersion = (\d+),', file.read()), [str(h.VERSION)])

    def test_registers(self):
        code, out = self.main(Board(), 'registers 1')
        self.assertEqual(code, 0)
        self.assertIn('kernelgsbase=0000000000000030 lstar=0000000000000031 cstar=0000000000000032', out)

    def test_traps_that_have_ended(self):
        board = Board()
        self.assertIn('traps nothing so far', self.main(board, 'traps')[1])
        board = Board()
        board.traps_end = 2, 5
        self.assertIn('traps tracking ended sites=0 ended=5', self.main(board, 'traps')[1])

    def test_save(self):
        """Each content becomes one file, whose name is its hash, and all that is missing is named."""
        a, b, c, d = (bytes([i]) * 4096 for i in range(1, 5))
        name = {page: f'{hashlib.sha256(page).hexdigest()}.bin' for page in (a, b, c, d)}

        def save(board, folder, *rest):
            board.track[6] = max(struct.unpack_from('<Q', one)[0] for one in board.runs)
            analyst = h.Analyst(self.session(board), self.lines.append)
            del self.lines[:]
            analyst.do(' '.join(('save', f'"{folder}"', *rest)))

        with tempfile.TemporaryDirectory() as folder:
            board = Board()
            board.runs, board.pages = [run(1, a, 1, 1), run(2, b, 2), run(3, a, 1, 2, 2)], {1: a, 2: b}
            save(board, folder)
            self.assertEqual([order for order in board.done if order[0] == 28], [(28, 2), (28, 1)])  # what ran again comes first
            for page in (a, b):
                with open(os.path.join(folder, name[page]), 'rb') as file:
                    self.assertEqual(file.read(), page)
            with open(os.path.join(folder, 'caught-1.txt'), encoding='ascii') as file:
                lines = file.read().splitlines()
            self.assertEqual([line.rpartition(' file=')[2] for line in lines], [name[a], name[b], name[a]])
            self.assertEqual(self.lines, [f'saved records=3 of=3 files=2 list=caught-1.txt folder={folder}'])
            count = len(board.done)
            save(board, folder)  # nothing is taken twice
            self.assertNotIn(28, [order[0] for order in board.done[count:]])
            with open(os.path.join(folder, name[b]), 'wb') as file:  # but for a file that was cut off
                file.write(b[:100])
            save(board, folder)
            self.assertEqual([order for order in board.done[count:] if order[0] == 28], [(28, 2)])
            self.assertEqual(sorted(file for file in os.listdir(folder) if file.endswith('.txt')), ['caught-1.txt'])
            # More records of the same tracking: the list grows. That machine started anew: its list stays, and so
            # does the new one at the next `save`.
            board.runs.append(run(4, b, 2))
            save(board, folder)
            with open(os.path.join(folder, 'caught-1.txt'), encoding='ascii') as file:
                first = file.read()
            self.assertEqual(len(first.splitlines()), 4)
            anew = Board()
            anew.runs, anew.pages = [run(1, c, 1)], {1: c}
            for _ in range(2):
                save(anew, folder)
                self.assertEqual(self.lines[0], f'saved records=1 of=1 files=1 list=caught-1-2.txt folder={folder}')
            self.assertEqual(sorted(file for file in os.listdir(folder) if file.endswith('.txt')), ['caught-1-2.txt', 'caught-1.txt'])
            with open(os.path.join(folder, 'caught-1.txt'), encoding='ascii') as file:
                self.assertEqual(file.read(), first)

        def fails(board, why, *rest):
            with tempfile.TemporaryDirectory() as folder:
                with self.assertRaises(h.Refused) as caught:
                    save(board, folder, *rest)
                self.assertEqual(str(caught.exception), f'save: missing: {why}')
                return sorted(file for file in os.listdir(folder) if file.endswith('.bin'))

        # No room for one; one overwritten, and there again under a later number; one overwritten for good.
        board = Board()
        board.runs = [run(1, a, 1), run(2, b, 0, 2, 3), run(3, c, 3), run(4, a, 4)]
        board.pages = {4: a}
        self.assertEqual(fails(board, '1 records without room in the store; 1 records overwritten in the store'), [name[a]])
        self.assertTrue(self.lines[0].startswith('missing without room in the store: run 2 again '), self.lines[0])
        # Records that the store has no more, those that were left out, and the end of the tracking by itself.
        board = Board()
        board.runs, board.pages, board.track[2] = [run(9, a, 1)], {1: a}, 3
        board.track[10], board.track[17], board.track[19] = 5, 2, 1
        board.track[13], board.track[23] = 7, 1  # runs at CPL 0; pages that cannot be copied
        lost = struct.pack('<4Q3I4BQ32xQ2I', 0x8000, 0x402234, 0x402000, 1, 17, 0, 5, 1, 0, 0, 0, 0, 0, 0, 0)
        blind = struct.pack('<4Q3I4BQ32xQ2I', 0x9000, 0, 0, 0, 0, 0, 0, 4, 0, 0, 0, 0, 0, 0, 0)
        board.opened = [lost, blind]
        why = ('8 records no longer or never in the store; 5 records left out, as what comes into open pages or from devices has half of '
               'the store; 1 pages that cannot be copied; all behind its end: no more tables')
        fails(board, why)
        named = ['may have missed address=0x402000 frame=0x8000 rip=0x402234 opens=17 changed=0 longest=1.000ms device=0 lost=5',
                 'may have missed address=? frame=0x9000 rip=0x0 opens=0 changed=0 longest=0.000ms device=0 lost=0 cannot be copied']
        self.assertEqual(self.lines[1:], named + [
            'saved opened=2 changed=1: a content can have been missed while one of these pages was open',
            'saved kernel=7: runs at CPL 0, which are counted and not copied'])
        fails(board, why, '0x500000..0x501000')
        self.assertEqual(self.lines[1:2], named[1:])  # not at these addresses, and one of which that is not known
        # A device wrote into a page that had run, and at the end the time was not enough for all pages.
        board = Board()
        board.runs, board.pages = [run(1, a, 1, 1), run(2, b, 2, 5, since=5500)], {1: a, 2: b}
        board.track[24], board.track[26], board.track[28:31], board.track[32] = 2, 9, [1, 2, 3], 4
        self.assertEqual(fails(board, '4 pages that were not compared at the end, as the time for it was over'), sorted((name[a], name[b])))
        self.assertTrue(self.lines[1].startswith('saved device=1: '), self.lines)
        self.assertTrue(self.lines[2].startswith('compared so far: longest time between two looks at a page 2.000ms with a copy, 3.000ms without'))
        # One that could not be read any more is missing, and that is not called a device. No page without a copy was compared.
        board = Board()
        board.runs, board.pages = [run(1, a, 1, 1)], {1: a}
        board.track[1], board.track[24], board.track[26], board.track[29], board.track[33] = 0, 1, 9, 2, 1
        fails(board, '1 pages that had run and could not be read any more')
        self.assertFalse([line for line in self.lines if line.startswith('saved device=')], self.lines)
        self.assertTrue(self.lines[1].startswith('compared: longest time between two looks at a page 2.000ms with a copy, none compared without'),
                        self.lines)
        # No page was compared so far: that is said, and nothing is missing because of it.
        board = Board()
        board.runs, board.pages, board.track[24] = [run(1, a, 1, 1)], {1: a}, 1
        with tempfile.TemporaryDirectory() as folder:
            save(board, folder)
        self.assertIn('compared: no page so far, so nobody knows whether a device has written into one that has run', self.lines)
        # It ends by itself while the copies are taken, and it makes records meanwhile.
        class Ends(Board):
            def _answer(self, kind, words):
                got = super()._answer(kind, words)
                if kind == h.COPY:
                    self.track[1], self.track[2], self.track[6] = 0, 5, 4
                return got
        board = Ends()
        board.runs, board.pages = [run(1, a, 1)], {1: a}
        fails(board, 'all behind its end: too much time')
        self.assertIn('saved without the 3 records made meanwhile: they are for the next `save`', self.lines)
        # The process makes one while the list is read, which is in the list, and two behind that.
        class Grows(Board):
            def _answer(self, kind, words):
                if kind == h.CAUGHT:
                    self.runs, self.track[6] = [run(1, a, 1), run(2, b, 2)], 4
                return super()._answer(kind, words)
        board = Grows()
        board.runs, board.pages = [run(1, a, 1)], {1: a, 2: b}
        with tempfile.TemporaryDirectory() as folder:
            save(board, folder)
            self.assertEqual(self.lines, [f'saved records=2 of=2 files=2 list=caught-1.txt folder={folder}',
                                          'saved without the 2 records made meanwhile: they are for the next `save`'])
        # Another tracking has begun, before the records or behind them.
        for kind, why in ((h.TRACKING, 'the records of the one before are gone'), (h.COPY, 'What the list of tracking 1 does not have is gone')):
            class Another(Board):
                def _answer(self, asked, words):
                    got = super()._answer(asked, words)
                    if asked == h.CAUGHT and self.track[0] == 2:
                        got = struct.pack('<Q', 2) + got[8:]
                    if asked == kind:
                        self.track[0] = 2
                    return got
            board = Another()
            board.runs, board.pages = [run(1, a, 1)], {1: a}
            with tempfile.TemporaryDirectory() as folder:
                with self.assertRaisesRegex(h.Refused, why):
                    save(board, folder)
                self.assertEqual(os.path.exists(os.path.join(folder, 'caught-1.txt')), kind == h.COPY)
        # A copy that is not what its record says is not written.
        board = Board()
        board.runs, board.pages = [run(1, a, 1)], {1: d}
        self.assertEqual(fails(board, '1 records with another content than its hash'), [])
        board.pages = {1: a}
        self.assertEqual(fails(board, '1 records not taken in time', '-1'), [])
        # What a device wrote has the address of the page's last run, here 0x409010. It is taken if the frame had a run at the
        # addresses asked for (2), or if only CPL 0 was seen to run there (3). Not one of another page (4), nor a run elsewhere (5).
        board = Board()
        board.runs = [run(1, a, 1, 1, linear=0x400010), run(2, b, 2, 5, linear=0x409010),
                      run(3, c, 3, 5, linear=0x409010, marks=2, frame=0x9000), run(4, d, 4, 5, linear=0x409010, frame=0xB000),
                      run(5, d, 4, linear=0x409010)]
        board.pages = {1: a, 2: b, 3: c, 4: d}
        board.opened = [struct.pack('<4Q3I4BQ32xQ2I', frame, 0, 0x409010, 0, 0, 0, 0, 1, 0, 0, flags, 0, 0, 0, 1)
                        for frame, flags in ((0x7000, 0), (0xB000, 0), (0xC000, 4))]
        with tempfile.TemporaryDirectory() as folder:
            save(board, folder, '0x400000..0x401000')
            self.assertEqual(sorted(os.listdir(folder)), sorted([name[a], name[b], name[c], 'caught-1.txt']))
        self.assertTrue(self.lines[0].startswith('saved records=3 of=5 files=3 '), self.lines)
        self.assertEqual([line.split()[4] for line in self.lines if line.startswith('may have missed ')], ['frame=0x7000', 'frame=0xc000'])
        # Only a part of the addresses.
        board = Board()
        board.runs, board.pages = [run(1, a, 1, linear=0x400FFF), run(2, b, 2, linear=0x401000), run(3, c, 3, linear=0x402000)], {2: b}
        with tempfile.TemporaryDirectory() as folder:
            save(board, folder, '0x401000..0x402000')
            self.assertEqual(sorted(os.listdir(folder)), sorted([name[b], 'caught-1.txt']))
        # One without an address can be one of them.
        board = Board()
        board.runs, board.pages = [run(1, a, 1, linear=0), run(2, b, 2, linear=0x500000)], {1: a}
        with tempfile.TemporaryDirectory() as folder:
            save(board, folder, '0x401000..0x402000')
            self.assertEqual(sorted(os.listdir(folder)), sorted([name[a], 'caught-1.txt']))
        board = Board()
        board.track, board.runs = [0] * 34, [run(1, a, 1)]
        with self.assertRaisesRegex(h.Refused, 'nothing was tracked so far'):
            save(board, 'nowhere')
        self.assertFalse(os.path.exists('nowhere'))
        # A folder that cannot be made is told, and the session goes on.
        board = Board()
        board.runs, board.pages = [run(1, a, 1)], {1: a}
        with tempfile.NamedTemporaryFile() as file, self.assertRaisesRegex(h.Refused, '^save: '):
            save(board, file.name)
        self.assertTrue(board.on)

    def test_kept_tracking_is_gone(self):
        """It has ended by itself while nobody was there, or that machine has started anew."""
        for state, want in (((1, 1, 0), None), ((1, 0, 5), 'refused leave: gone: the tracking, too much time'),
                            ((0, 0, 0), 'refused leave: gone: the tracking. That machine has started anew, or somebody else had a session')):
            board = Board()
            board.watch, board.track[:3] = (5, 0, 0x5000) + (0,) * 20, state
            code, lines = self.main(board, 'watch 0x5000', 'track', 'leave --keep 0')
            self.assertEqual((code, lines[-1]), (1, want) if want else (0, 'session again exits=77'), state)

    def test_sites_of_a_watch(self):
        """`unwatch` takes the sites with --view down, as ordered, so `records` does not complain of them. If the
        watch was over already, somebody else has ended it, and `records` has to say so. An ordinary site stays."""
        class Sites(Board):
            """Why each site is not up, by its number; the watch takes down those that Arm has marked for it."""
            def __init__(self, over=False):
                super().__init__()
                self.why, self.marked, self.ident, self.over = [], [], 0, over

            def _answer(self, kind, words):
                if kind == h.ARM:  # in the first place that is not up
                    site = next((n for n, why in enumerate(self.why) if why), len(self.why))
                    self.why[site:site + 1], self.marked[site:site + 1] = [0], [words[2] >> 8]
                    self.ident += 1
                    return struct.pack('<2Q', site, self.ident)
                if kind == h.UNWATCH:
                    self.why = [5 if marked else why for marked, why in zip(self.marked, self.why)]
                    if self.over:
                        return 'VIEW NONE'
                if kind == h.RECORD:
                    return struct.pack('<Q', 0) + bytes(self.why).ljust(8, b'\0')
                return super()._answer(kind, words)

        arm = ('watch 0x5000', 'arm --view 0x1000 0x5000', 'arm 0x2000 0x5000', 'arm --view 0x3000 0x5000')
        for over, kept in ((False, {1: 2}), (True, {0: 1, 1: 2, 2: 3})):
            board = Sites(over)
            analyst = h.Analyst(self.session(board), self.lines.append)
            for command in arm:
                analyst.do(command)
            if over:
                with self.assertRaisesRegex(h.Refused, 'VIEW NONE'):
                    analyst.do('unwatch')
                with self.assertRaisesRegex(h.Refused, 'site 0 is not up: watch ended; site 2 is not up: watch ended'):
                    analyst.do('records')
            else:
                analyst.do('unwatch')
            self.assertEqual(analyst.sites, kept)
            if not over:
                analyst.do('records')
        # Site 0 is armed again, now without --view. So the end of the next watch does not take it along.
        board.over = False
        for command in ('arm 0x4000 0x5000', 'watch 0x5000', 'unwatch', 'records'):
            analyst.do(command)
        self.assertEqual(analyst.sites, {0: 4, 1: 2})

    def copying(self, board, line):
        """@return why it was refused, or ''."""
        self.lines = []
        try:
            h.Analyst(self.session(board), self.lines.append).do(line)
        except h.Refused as error:
            return str(error)
        return ''

    def holds(self, board):
        return [order for order in board.done if order[0] in (h.PART, h.FRAMES)]

    def test_copy(self):
        end = 1 << 47
        with tempfile.TemporaryDirectory() as folder:
            board = Board()
            first = part(1, 0x10000, end, 0x13000, moved=h.UNKNOWN)
            second = part(2, 0x13000, 0x15000, gaps=[(ABSENT, 0x900000, 7), (ABSENT, 0x910000, 1), (REFUSED, 0xA00000, 5)])
            board.parts = [first, second]
            with mock.patch.object(h, 'SAMPLE', 0):
                self.assertEqual('', self.copying(board, f'copy {PROCESS:#x} "{folder}"'))
            self.assertEqual(self.holds(board), [(h.PART, PROCESS, 0, 0), (h.PART, PROCESS, 0x13000, end)])
            for n, (_, rows, store) in enumerate((first, second), 1):
                with open(os.path.join(folder, f'part-{n}.bin'), 'rb') as file:
                    self.assertEqual(file.read(), b''.join(store.values()))
                with open(os.path.join(folder, f'part-{n}.txt'), encoding='ascii') as file:
                    self.assertEqual(len(file.read().splitlines()), 2 + len(rows))
            with open(os.path.join(folder, 'part-2.txt'), encoding='ascii') as file:
                text = file.read()
            self.assertIn('page kept address=0x14000 frame=0x702000 entry=0x702007 pages=1 size=0x1000 rights=w-u copy=2 '
                          'changing=0\n', text)
            self.assertIn('page absent address=0x900000 frame=0x0 entry=0xabc0e0 pages=7 size=0x1000 rights=--- copy=0 changing=0\n', text)
            shown = '\n'.join(self.lines)
            self.assertIn('hold=70.000ms', shown)
            self.assertLess(shown.index('2 pages to fetch, about'), shown.index('part number=2'))
            for word in ('and more parts behind it', 'copied parts=2 pages=5', 'copied at 2 moments', 'part 2: records= counts lines',
                         'missing absent=8: pages that are not present in the page tables, in 2 lines', 'missing refused=5: '):
                self.assertIn(word, shown)
            self.assertNotIn('nobody can tell', shown)
            self.assertNotIn('part 1: records=', shown)  # there the sum is right
            # All is there: no other hold, and nothing is fetched again.
            board.done.clear()
            self.assertEqual('', self.copying(board, f'copy {PROCESS:#x} "{folder}"'))
            self.assertFalse([order for order in board.done if order[0] in (h.PART, h.PART_PAGE)])
            # The folder is for this copy only.
            self.assertIn('has another copy', self.copying(board, f'copy {PROCESS:#x} 0x10000..0x12000 "{folder}"'))
            self.assertFalse(self.holds(board))

    def test_copy_while_a_device_writes(self):
        """A page that was another one at the second read has a mark, and so has a part with pages that were read once."""
        with tempfile.TemporaryDirectory() as folder:
            board = Board()
            board.parts = [part(1, 0x10000, 0x15000, 0x13000, moved=h.UNKNOWN, changing=(2,)), part(2, 0x13000, 0x15000, compared=1)]
            self.assertEqual('', self.copying(board, f'copy {PROCESS:#x} 0x10000..0x15000 "{folder}"'))
            with open(os.path.join(folder, 'part-1.txt'), encoding='ascii') as file:
                self.assertEqual([line.rpartition(' copy=')[2] for line in file.read().splitlines()[2:]],
                                 ['1 changing=0', '2 changing=1', '3 changing=0'])
            shown = '\n'.join(self.lines)
            self.assertIn('copied changing=1: ', shown)
            self.assertIn('part 2: only 1 of 2 pages were read twice', shown)
            self.assertNotIn('part 1: only', shown)

    def test_copy_goes_on(self):
        line = f'copy {PROCESS:#x} 0x10010..0x12001 "%s"'
        with tempfile.TemporaryDirectory() as folder:
            board = Board()
            board.parts = [part(1, 0x10000, 0x13000), part(2, 0x11000, 0x13000, moved=h.UNKNOWN)]
            self.assertIn('broken off, with 0 of 3 pages of part 1', self.copying(board, line % folder + ' 0'))
            self.assertEqual(self.holds(board), [(h.PART, PROCESS, 0x10000, 0x13000)])  # whole pages
            with open(os.path.join(folder, 'part-1.bin'), 'wb') as file:
                file.write(board.part[2][1] + b'half of one')
            # From the store, behind the page that is there, and without another hold.
            whole = os.path.join(folder, 'whole')
            os.mkdir(whole)
            for name in ('part-1.bin', 'part-1.txt'):
                with open(os.path.join(folder, name), 'rb') as one, open(os.path.join(whole, name), 'wb') as other:
                    other.write(one.read())
            board.done.clear()
            self.assertEqual('', self.copying(board, line % whole))
            self.assertEqual([order[2] for order in board.done if order[0] == h.PART_PAGE], [2, 3])
            self.assertFalse(self.holds(board))
            with open(os.path.join(whole, 'part-1.bin'), 'rb') as file:
                self.assertEqual(file.read(), b''.join(board.part[2].values()))
            # The store has another copy, with the same number as that machine has started anew: another part has the rest.
            board.part = ((*board.part[0][:12], 99, *board.part[0][13:]), *board.part[1:])
            self.assertEqual('', self.copying(board, line % folder))
            self.assertEqual(self.holds(board), [(h.PART, PROCESS, 0x11000, 0x13000)])
            shown = '\n'.join(self.lines)
            self.assertIn('part 1 has only 1 of 3 pages', shown)
            self.assertIn('nobody can tell that it is still the same process', shown)
            self.assertIn('copied parts=2 pages=3', shown)

    def test_copy_counts_once_what_two_parts_have(self):
        """The rest of a part comes again in the next one."""
        with tempfile.TemporaryDirectory() as folder:
            board = Board()
            behind = [(ABSENT, 0x900000, 7), (REFUSED, 0xA00000, 5)]
            board.parts = [part(1, 0x10000, 0x13000, gaps=[(ABSENT, 0xE000, 2), *behind]), part(3, 0x11000, 0x13000, gaps=behind)]
            line = f'copy {PROCESS:#x} 0xe000..0x13000 "{folder}"'
            self.assertIn('broken off', self.copying(board, line + ' 0'))
            with open(os.path.join(folder, 'part-1.bin'), 'wb') as file:
                file.write(board.part[2][1])
            board.part = part(2, 0, 0x1000)
            self.assertEqual('', self.copying(board, line))
            shown = '\n'.join(self.lines)
            for word in ('copied parts=2 pages=3', 'missing absent=9: ', 'in 2 lines', 'missing refused=5: '):
                self.assertIn(word, shown)

    def test_copy_with_a_range_that_is_none(self):
        """No range of the analyst's becomes another one, least of all everything."""
        with tempfile.TemporaryDirectory() as folder:
            board, new = Board(), os.path.join(folder, 'new')
            for span in ('0..0', '0x1000..0x1000', '0x1001..0x1001', '0x2000..0x1000', '0..0x10000000000000000', '5..0x10000000000000000',
                         '0x1000..0x10000000000001000', '-0x2000..0x1000'):
                board.parts = [part(1, 0x1000, 0x2000)]  # for an order that must not come
                self.assertIn('FROM..TO', self.copying(board, f'copy {PROCESS:#x} {span} "{new}"'), span)
            self.assertFalse(self.holds(board) or os.path.exists(new))
            board.parts = [part(1, 2**64 - 0x2000, 2**64)]
            board.parts[0] = ((*board.parts[0][0][:4], 0, *board.parts[0][0][5:]), *board.parts[0][1:])  # as IpCopyTold has it
            self.assertEqual('', self.copying(board, f'copy {PROCESS:#x} 0xffffffffffffe000..0x10000000000000000 "{new}"'))
            self.assertEqual(self.holds(board), [(h.PART, PROCESS, 2**64 - 0x2000, 0)])

    def test_copy_with_a_range_and_no_folder(self):
        """The range does not become the folder of a copy of everything."""
        with mock.patch.object(h.Analyst, 'parts') as parts:  # it would make the folder
            for words, why in (('0x1000..0x3000', 'no FOLDER'), ('0x1000..0x3000 0x4000..0x5000', 'no FOLDER'),
                               ('0x1000..0x3000 0x4000..0x5000 30', 'no FOLDER'), ('0x1000..0x30zz', 'not a number'),
                               ('0x1000..0x30zz new', 'not a number'), ('0x1000..', 'not a number')):
                self.assertIn(why, self.copying(Board(), f'copy {PROCESS:#x} {words}'), words)
                parts.assert_not_called()
            # Two points alone make no range.
            for name in (r'..\out', '../out', 'out..2', r'.\1..2'):
                self.assertEqual('', self.copying(Board(), f'copy {PROCESS:#x} {name}'), name)
                parts.assert_called_once_with(h.PART, PROCESS, 0, 0, name)
                parts.reset_mock()

    def test_copy_with_files_that_are_damaged(self):
        """Files that are not as they were written are named, and nobody goes on with them."""
        line = f'copy {PROCESS:#x} 0x10000..0x20000 "%s"'
        longer = lambda text: text + 'x' * 0x1000
        without = lambda word: lambda text: re.sub(rf' {word}=\S+(?=[^\n]*\n\Z)', '', text)  # in the last line, which stays a line
        damages = {'without its last end': ('part-1.txt', str.rstrip),
                   'in a line': ('part-2.txt', lambda text: text[:text.rindex(' rights=')]),
                   'between two lines': ('part-1.txt', lambda text: text[:text.rindex('\n', 0, -1) + 1]),
                   'behind the first line': ('part-2.txt', lambda text: text[:text.index('\n') + 1]),
                   'empty': ('part-2.txt', lambda text: ''),
                   **{f'without {word}': ('part-2.txt', without(word)) for word in h.PAGE_LINE},
                   'with a word that is no number': ('part-1.txt', lambda text: text.replace(' pages=1 ', ' pages=? ', 1)),
                   'without what it is': ('part-1.txt', lambda text: text.replace('page kept ', '', 1)),
                   'with no number in the head': ('part-1.txt', lambda text: text.replace(' kept=0x', ' kept=?', 1)),
                   'a page more': ('part-2.bin', longer), 'a page more before': ('part-1.bin', longer)}
        for what, (name, damage) in damages.items():
            with tempfile.TemporaryDirectory() as folder:
                board = Board()
                board.parts = [part(1, 0x10000, 0x20000, 0x13000), part(2, 0x13000, 0x20000)]
                self.assertEqual('', self.copying(board, line % folder))
                path = os.path.join(folder, name)
                with open(path, encoding='latin-1', newline='') as file:
                    text = file.read()
                with open(path, 'w', encoding='latin-1', newline='') as file:
                    file.write(damage(text))
                board.done.clear()
                try:
                    why = self.copying(board, line % folder)
                except Exception as error:  # it would end the program, and the session with it
                    self.fail(f'{what}: {error!r}')
                self.assertIn(f'{name} ', why, what)
                self.assertFalse(self.holds(board) or any(x.startswith('copied') for x in self.lines), what)

    def test_copy_with_other_numbers_in_its_list(self):
        """The numbers of the pages lead from the list into the file, which has only the first page yet."""
        line = f'copy {PROCESS:#x} 0x10000..0x13000 "%s"'
        for what, old, new in (('a gap', 'copy=2 ', 'copy=9 '), ('one twice', 'copy=2 ', 'copy=1 '), ('one less', 'copy=2 ', 'copy=0 '),
                               ('a mark that the head does not count', 'copy=2 changing=0\n', 'copy=2 changing=1\n'),
                               ('another count', ' kept=0x3 ', f' kept={2**63:#x} ')):
            with tempfile.TemporaryDirectory() as folder:
                board = Board()
                board.parts = [part(1, 0x10000, 0x13000), part(2, 0x11000, 0x13000)]
                self.assertEqual('', self.copying(board, line % folder))
                with open(os.path.join(folder, 'part-1.txt'), encoding='ascii') as file:
                    text = file.read()
                self.assertEqual(text.count(old), 1, what)
                with open(os.path.join(folder, 'part-1.txt'), 'w', encoding='ascii') as file:
                    file.write(text.replace(old, new))
                os.truncate(os.path.join(folder, 'part-1.bin'), 0x1000)
                board.part = (0,) * 20, [], {}  # that machine has started anew
                board.done.clear()
                try:
                    why = self.copying(board, line % folder)
                except Exception as error:  # it would end the program, and the session with it
                    self.fail(f'{what}: {error!r}')
                self.assertIn('part-1.txt is not a whole list', why, what)
                self.assertFalse(self.holds(board), what)

    def test_copy_of_a_process_that_has_ended(self):
        with tempfile.TemporaryDirectory() as folder:
            board = Board()
            board.parts = [part(1, 0x10000, 0x20000, 0x11000), part(2, 0x11000, 0x20000, moved=2)]
            for _ in range(2):  # the next part would pass as the same process as the second one
                self.assertIn('most likely ended', self.copying(board, f'copy {PROCESS:#x} 0x10000..0x20000 "{folder}"'))
                self.assertEqual(len(self.holds(board)), 2)
            self.assertFalse(os.path.exists(os.path.join(folder, 'part-2.bin')))

    def test_copy_asks_again_while_that_machine_has_to_run(self):
        line = f'copy {PROCESS:#x} 0x10000..0x12000 "%s"'
        with tempfile.TemporaryDirectory() as folder:
            board = Board()
            board.parts, board.soon = [part(1, 0x10000, 0x12000)], 3
            self.assertEqual('', self.copying(board, line % folder))
            self.assertEqual(self.holds(board), [(h.PART, PROCESS, 0x10000, 0x12000)] * 4)
        with tempfile.TemporaryDirectory() as folder, unittest.mock.patch.object(h, 'PAUSE', 0.05):
            board = Board()
            board.soon = 10**9
            self.assertIn('COPY TOO SOON', self.copying(board, line % folder))
            self.assertEqual(os.listdir(folder), [])

    def test_copy_in_another_session(self):
        """Before each of its orders the session can have ended. One hold is enough all the same."""
        line = f'copy {PROCESS:#x} 0x10000..0x13000 "%s"'
        for before in ((h.PART,), (h.PART_LIST,), (h.PART_NOW,), (h.PART_PAGE,), (h.PART_LIST, h.PART_NOW, h.PART_PAGE, h.PART_PAGE)):
            with tempfile.TemporaryDirectory() as folder:
                board = Quiet(*before)
                board.parts = [part(1, 0x10000, 0x13000)]  # a second hold would find none
                self.assertEqual('', self.copying(board, line % folder), before)
                self.assertEqual((board.before, sum(x.startswith('session again') for x in self.lines)), ([], len(before)))
                with open(os.path.join(folder, 'part-1.bin'), 'rb') as file:
                    self.assertEqual(file.read(), b''.join(board.part[2].values()), before)

    def test_copy_in_another_session_of_a_machine_that_has_started_anew(self):
        """Its store has another copy with the same number: no page or record of that comes into the part."""
        class Anew(Quiet):
            def _answer(self, kind, words):
                if kind == h.HELLO and self.done[1:]:
                    self.part = ((*self.part[0][:12], 99, *self.part[0][13:]), self.part[1], dict.fromkeys(self.part[2], bytes(0x1000)))
                return super()._answer(kind, words)

        line = f'copy {PROCESS:#x} 0x10000..0x13000 "%s"'
        with tempfile.TemporaryDirectory() as folder:
            board = Anew(h.PART_PAGE)
            first = part(1, 0x10000, 0x13000)
            board.parts = [first, part(2, 0x10000, 0x13000, moved=h.UNKNOWN)]
            self.assertEqual('', self.copying(board, line % folder))
            self.assertEqual(os.path.getsize(os.path.join(folder, 'part-1.bin')), 0)
            self.assertIn('part 1 has only 0 of 3 pages', '\n'.join(self.lines))
        with tempfile.TemporaryDirectory() as folder:
            board = Anew(h.PART_LIST)
            board.parts = [first]
            self.assertIn('the list of part 1 is not whole', self.copying(board, line % folder))
            self.assertEqual(os.listdir(folder), [])

    def test_copy_behind_the_copy_of_somebody_else(self):
        """`moved` counts since the copy before, which has to be the part before."""
        for number, told in ((2, False), (3, True)):
            with tempfile.TemporaryDirectory() as folder:
                board = Board()
                board.parts = [part(1, 0x10000, 0x20000, 0x11000), part(number, 0x11000, 0x20000)]
                self.assertEqual('', self.copying(board, f'copy {PROCESS:#x} 0x10000..0x20000 "{folder}"'))
                self.assertEqual(any('nobody can tell' in x for x in self.lines), told)
                # Whoever looks at the whole folder later is told as well.
                self.assertEqual('', self.copying(board, f'copy {PROCESS:#x} 0x10000..0x20000 "{folder}"'))
                self.assertEqual(sum('part 2: nobody can tell' in x for x in self.lines), told)

    def test_copy_behind_a_new_start_of_that_machine(self):
        """Its numbers begin anew: a copy into another folder can have made the one of part 1, and part 2 is the next one."""
        line = f'copy {PROCESS:#x} 0x10000..0x20000 "%s"'
        with tempfile.TemporaryDirectory() as folder:
            board = Board()
            board.parts = [part(1, 0x10000, 0x20000, 0x11000)]
            with mock.patch.object(h.Analyst, 'hold', side_effect=[board.parts[0][0], h.Refused('broken off')]):
                board.part = board.parts.pop()
                self.assertIn('broken off', self.copying(board, line % folder))
            self.assertEqual(os.path.getsize(os.path.join(folder, 'part-1.bin')), 0x1000)
            other = part(1, 0x50000, 0x51000)
            board.part = ((*other[0][:12], 99, *other[0][13:]), *other[1:])
            board.parts = [part(2, 0x11000, 0x20000)]
            self.assertEqual('', self.copying(board, line % folder))
            self.assertTrue(any('part 2: nobody can tell' in x for x in self.lines))
            self.assertTrue(any(x.startswith('part number=2') and ' moved=unknown ' in x for x in self.lines))

    def test_session_that_has_ended(self):
        """Every other command is refused in words that say what is gone, and the next one has a session."""
        board = Board()
        analyst = h.Analyst(self.session(board), self.lines.append)
        analyst.do('arm 0x1000 0x2000')
        board.on = False
        with self.assertRaisesRegex(h.Refused, '^records: the session had ended'):
            analyst.do('records')
        self.assertEqual((board.on, analyst.sites, board.done[-1]), (True, {}, (h.HELLO,)))
        self.assertIn('Its sites and its watch are gone', self.lines[-1])
        analyst.do('processes')

    def test_copy_with_a_list_that_ends_early(self):
        with tempfile.TemporaryDirectory() as folder:
            board = Board()
            told, rows, store = part(1, 0x10000, 0x13000)
            board.parts = [(told, rows[:2], store)]
            self.assertIn('ends behind 2 records', self.copying(board, f'copy {PROCESS:#x} 0x10000..0x13000 "{folder}"'))
            self.assertEqual(os.listdir(folder), [])  # nothing there that the next one would go on with

    def test_copy_of_frames(self):
        with tempfile.TemporaryDirectory() as folder:
            board = Board()
            board.parts = [part(1, 0x10000, 0x14000, 0x11000, process=0), part(2, 0x11000, 0x14000, moved=h.UNKNOWN, process=0)]
            self.assertEqual('', self.copying(board, f'frames 0x10000 4 "{folder}"'))
            self.assertEqual(self.holds(board), [(h.FRAMES, 0x10000, 4), (h.FRAMES, 0x11000, 3)])
            self.assertNotIn('nobody can tell that it', '\n'.join(self.lines))
            # A folder that cannot be made is an error of this command, and the session goes on.
            self.assertTrue(self.copying(board, f'frames 0x10000 4 "{os.path.join(folder, "part-1.txt")}"').startswith('frames: '))
            self.assertEqual(len(self.holds(board)), 2)

    def test_fifo_is_switched_off(self):
        """Behind Hello the port keeps one byte of those that come together, whatever Hello has said."""
        class Shut(Board):
            def write(self, data):
                super().write(data[:1] if self.on else data)
                return len(data)

        board = Shut()
        session = self.session(board)
        self.assertEqual(session.window, 15)
        session.ask(h.STATE)
        self.assertEqual((session.window, [kind for kind, *_ in board.done]), (1, [h.HELLO, h.STATE]))

    def test_leave(self):
        """The log is read while there is no session, and nothing is sent."""
        class Quiet(Board):
            sent = told = 0

            def write(self, data):
                self.sent += not self.on and h.BYE in [kind for kind, *_ in self.done] and not self.told
                return super().write(data)

            def read(self):
                data = super().read()
                if data or self.on or not self.done or self.told:
                    return data
                self.told = 1
                return b'HV:IP:SESSION:OFF=BYE\r\n'

        board = Quiet()
        analyst = h.Analyst(self.session(board), self.lines.append)
        analyst.do('leave 0.1')
        self.assertEqual([kind for kind, *_ in board.done], [h.HELLO, h.BYE, h.HELLO])
        self.assertEqual((board.sent, bytes(self.log), self.lines), (0, b'HV:IP:SESSION:OFF=BYE\r\n', ['session again exits=77']))

    def test_leave_and_keep(self):
        """The sites stay, on both sides. Without --keep neither side has them any more."""
        board = Board()
        analyst = h.Analyst(self.session(board), self.lines.append)
        analyst.do('arm 0x1000 0x2000')
        analyst.do('leave --keep 0')
        self.assertEqual((board.done[-3:], analyst.sites), ([(h.BYE, h.KEEP), (h.RESUME,), (h.SITE, 0)], {0: 4}))
        analyst.do('leave 0')
        self.assertEqual((board.done[-2:], analyst.sites), ([(h.BYE, 0), (h.HELLO,)], {}))
        for wrong in ('leave --keep', 'leave 1 2', 'leave --keep 1 2', 'leave'):
            with self.assertRaises(h.Refused, msg=wrong):
                analyst.do(wrong)
        self.assertTrue(board.on)

    def test_kept_site_is_gone(self):
        """That machine has started anew: Resume succeeds there too, but its list of sites is empty. Or
        somebody else has said Hello: then the ID is the same, and the site is down. A pause is not that."""
        class Anew(Board):
            def _answer(self, kind, words):
                return bytes(88) if kind == h.SITE else super()._answer(kind, words)

        code, lines = self.main(Anew(), 'arm 0x1000 0x2000', 'leave --keep 0', 'records')
        self.assertEqual((code, lines[-2]), (1, 'session again exits=77'))
        self.assertTrue(lines[-1].startswith('refused leave: gone: site 0.'), lines[-1])
        for down, code in ((h.DOWN.index('session'), 1), (2, 0)):
            board = Board()
            board.down = down
            self.assertEqual(self.main(board, 'arm 0x1000 0x2000', 'leave --keep 0')[0], code)

    def test_kept_watch_is_gone(self):
        """Also without a site: lifted by writes from outside, or lost with a new start of that machine."""
        class Meanwhile(Board):
            def __init__(self, after):
                super().__init__()
                self.after = after

            def _answer(self, kind, words):
                if kind == h.RESUME:
                    self.watch = self.after + (0,) * (23 - len(self.after))
                return super()._answer(kind, words)

        for after, want in (((5, 0, 0x5000), None), ((5, 2), 'refused leave: gone: the watch, too many writes from outside'),
                            ((5, 3), 'refused leave: gone: the watch, session. That machine has started anew, or somebody else had a session'),
                            ((), 'refused leave: gone: the watch. That machine has started anew, or somebody else had a session'),
                            ((7, 0, 0x5000), 'refused leave: gone: the watch. That machine has started anew, or somebody else had a session')):
            code, lines = self.main(Meanwhile(after), 'watch 0x5000', 'leave --keep 0')
            self.assertEqual((code, lines[-1]), (1, want) if want else (0, 'session again exits=77'), after)
        for before in ('unwatch', 'leave 0'):  # nothing is kept, and nothing is asked
            board = Meanwhile(())
            self.assertEqual(self.main(board, 'watch 0x5000', before, 'leave --keep 0')[0], 0, before)
            self.assertNotIn((h.WATCHING,), board.done, before)

    def test_interrupted_before_the_answer_to_keep(self):
        """The hypervisor has kept the sites already, so a Bye alone would leave them armed."""
        class Cut(Board):
            def _answer(self, kind, words):
                answer = super()._answer(kind, words)
                if (kind, *words) == (h.BYE, h.KEEP):
                    raise KeyboardInterrupt
                return answer

        board = Cut()
        self.assertEqual(self.main(board, 'leave --keep 5')[0], 1)
        self.assertEqual(board.done[-3:], [(h.BYE, h.KEEP), (h.HELLO,), (h.BYE, 0)])

    def test_interrupted_with_kept_sites(self):
        """Nobody has a session while Ctrl+C comes, but the sites are up: Hello takes them down."""
        board = Board()
        sleep = h.time.sleep

        def interrupt(seconds):
            if board.done[-1:] == [(h.BYE, h.KEEP)]:
                board.done.append('Ctrl+C')
                raise KeyboardInterrupt
            sleep(seconds)

        with mock.patch.object(h.time, 'sleep', interrupt):
            self.assertEqual(self.main(board, 'leave --keep 5')[0], 1)
        self.assertEqual(board.done[-3:], ['Ctrl+C', (h.HELLO,), (h.BYE, 0)])

    def test_quiet(self):
        """The warning comes before the order, and nothing is sent behind it: that would be a knock."""
        board = Board()
        code, lines = self.main(board, 'state', 'quiet')
        self.assertEqual((code, board.done), (0, [(h.HELLO,), (h.STATE,), (h.STATE,), (h.BYE, h.SILENCE)]))
        self.assertTrue(lines[-1].startswith('quiet: ') and 'to come back' in lines[-1])
        board = Board()
        with mock.patch.object(h, 'typed', lambda session: iter(['quiet', 'state'])):
            self.assertEqual((self.main(board)[0], board.done), (0, [(h.HELLO,), (h.STATE,), (h.BYE, h.SILENCE)]))
        # Without a session the order would be refused, and that machine would listen on.
        board = Quiet(h.STATE)
        self.assertEqual((self.main(board, 'quiet')[0], board.done), (0, [(h.HELLO,), (h.STATE,), (h.HELLO,), (h.BYE, h.SILENCE)]))
        with self.assertRaises(SystemExit):
            self.main(Board(), 'quiet', 'state')

    def test_lost_answer_to_quiet(self):
        """Behind it nobody listens, so the order cannot be asked for again. Only an order that was taken to
        its end counts, and only for `quiet`."""
        class Silent(Board):
            def _take(self, byte):
                if self.on or not self.done:
                    super()._take(byte)

        code, lines = self.main(Silent(mute=(3,)), 'quiet')
        self.assertEqual(code, 0)
        self.assertIn('the answer was lost', lines[-1])
        self.assertEqual(self.main(Silent(mute=(3,)), 'state')[0], 2)
        self.assertEqual(self.main(Board(lose=range(33, 100000)), 'quiet')[0], 2)  # in the middle of Bye

    def test_line_goes_away_behind_quiet(self):
        """Cut at each place behind Bye. It was carried out if the answer is whole, or if the log says so."""
        class Cut(Board):
            left = None  # bytes that still come

            def __init__(self, cut, log, good=True):
                super().__init__()
                self.cut, self.log, self.good = cut, log, good

            def _frame(self, whole):
                before = len(self.out)
                super()._frame(whole)
                if whole and whole[0] == h.BYE:
                    self.out[before + 3] ^= not self.good
                    self.out += self.log
                    self.left = before + self.cut

            def read(self):
                if self.left == 0:
                    raise h.Nobody('the line is gone: cut')
                data = super().read()[:self.left]
                if self.left:
                    self.left -= len(data)
                return data

        answer = len(h.frame(h.BYE | 0x80, 1))
        log = lambda silent: b'\r\nHV:IP:SESSION:OFF=BYE:N=%016X:ORDERS=%016X:SILENT=%016X\r\n' % (1, 0x1C0, silent)
        for silent, good in ((1, True), (1, False), (0, False)):  # 0: the session is over, and that machine listens on
            whole = answer + len(log(silent))
            for cut in range(whole + 1):
                code, lines = self.main(Cut(cut, log(silent), good), 'quiet')
                done = good and cut >= answer or silent and cut >= whole - 2
                self.assertEqual((code, 'carried out' in lines[-1]), (0, True) if done else (2, False), (silent, good, cut))
        # What came before decides.
        with mock.patch.object(h, 'typed', lambda session: iter(['memory 1 2 3', 'quiet'])):
            self.assertEqual(self.main(Cut(answer, log(1)))[0], 1)
        # Only for `quiet`.
        for command in ('state', 'leave 1'):
            self.assertEqual(self.main(Cut(answer + len(log(0)), log(0)), command)[0], 2, command)

    def test_quiet_behind_the_end_of_a_session(self):
        """ORDER ALONE: the session was over before Bye came, and that machine listens on. Only its log can say that
        this was the order itself, whose answer was lost."""
        class Cut(Quiet):
            """The line goes away so many bytes behind the first Bye, whose session has ended by itself."""
            left = None

            def __init__(self, cut):
                super().__init__(h.BYE)
                self.cut = cut

            def _frame(self, whole):
                if whole and whole[0] == h.BYE and self.left is None:
                    self.left = len(self.out) + self.cut
                super()._frame(whole)

            def read(self):
                if self.left == 0:
                    raise h.Nobody('the line is gone: cut')
                data = super().read()[:self.left]
                if self.left:
                    self.left -= len(data)
                return data

        class Logs(Board):
            """The answer to the first Bye is lost, and a line of the log comes in its place."""
            def __init__(self, log):
                super().__init__(mute=(3,))
                self.log = log

            def _frame(self, whole):
                super()._frame(whole)
                if self.frames == 3:
                    self.out += self.log

        bye = (h.BYE, h.SILENCE)
        board = Quiet(h.BYE)
        code, lines = self.main(board, 'quiet')
        self.assertEqual((code, board.done), (0, [(h.HELLO,), (h.STATE,), bye, (h.HELLO,), bye]))
        self.assertTrue(any(line.startswith('session again') for line in lines))
        for cut in range(1000):
            board = Cut(cut)
            code, _ = self.main(board, 'quiet')
            if code == 0:
                break
            self.assertEqual((code, 'still listens' in self.errors), (2, True), cut)
        self.assertEqual((code, board.on, board.done.count(bye)), (0, False, 2))
        board = Quiet(*[h.BYE] * 99)
        self.assertEqual((self.main(board, 'quiet')[0], board.done.count(bye), 'still listens' in self.errors), (2, h.TRIES, True))
        for silent, times in ((1, 1), (0, 2)):
            board = Logs(b'\r\nHV:IP:SESSION:OFF=BYE:N=%016X:SILENT=%016X\r\n' % (1, silent))
            code, lines = self.main(board, 'quiet')
            self.assertEqual((code, sum(order == (h.HELLO,) for order in board.done), 'as the log says' in lines[-1]), (0, times, silent == 1))

    def test_full_disk(self):
        """The error is told, and the session ends all the same, though the disk stays full."""
        for option in ('--log', '--raw'):
            board = Board(noise=b'HV:IP:X\r\n')

            def write(data):
                if (h.STATE,) in board.done:
                    raise OSError(28, 'No space left on device')

            full = mock.Mock()
            full.write.side_effect, full.close.side_effect = write, OSError(28, 'No space left on device')
            with mock.patch.object(h, 'open', lambda path, *rest, **more: full if path == 'FULL' else open(path, *rest, **more), create=True):
                code = self.main(board, option, 'FULL', 'state', 'processors')[0]
            self.assertEqual((code, board.on, board.done), (2, False, [(h.HELLO,), (h.STATE,), (h.BYE, 0)]), option)

    def test_replay(self):
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, 'raw')
            hello = h.frame(h.HELLO | 0x80, 1, struct.pack('<6Q', h.VERSION, 15, 2, 1000, 5000, 77))
            hit = h.frame(h.RECORD | 0x80, 2, struct.pack('<2Q', 0, 0) + record())
            for damage, code in ((0, 0), (4, 1)):
                with open(path, 'wb') as file:
                    file.write(b'HV:IP:HOST\r\n' + hello + hit[:50] + b'\nHV:IP:EXITS=1\r\n' + bytes([hit[50] ^ damage]) + hit[51:])
                out = []
                self.assertEqual(h.replay(path, out.append), code)
                self.assertEqual([line for line in out if line.startswith('HV:')], ['HV:IP:HOST', 'HV:IP:EXITS=1'])
                self.assertEqual(any('record site=0 id=4 cpu=1' in line for line in out), not code)
                self.assertEqual('frames damaged=1' in out, bool(code))

    def test_processors(self):
        code, lines = self.main(Board(), 'processors')
        self.assertEqual((code, lines[-2:]), (0, [
            'processor 0 id=0 state=guest exits=77 out=306.000ms out_exit=400 held=2.000ms held_exit=60',
            'processor 1 id=5 state=leaving exits=8 out=none held=none']))
        with self.assertRaises(h.Refused):  # three words for each, as versions before had it
            h.checked(h.PROCESSORS, bytes(24 * 2), 2)

    def test_many_processors(self):
        """From 74 on the longest times have no room. 77 short rows are as long as 33 whole ones."""
        for cpus, size in ((73, 24 * 73), (74, 4096), (74, 56 * 74), (77, 56 * 33 - 8)):
            with self.assertRaises(h.Refused, msg=(cpus, size)):
                h.checked(h.PROCESSORS, bytes(size), cpus)
        whole = struct.pack('<511Q', *(value for i in range(73) for value in (i, 3, 9, 1000 + i, 0x61, 0, 0)))
        lines = list(h.show(h.PROCESSORS, h.checked(h.PROCESSORS, whole, 73), hz=1000, cpus=73))
        self.assertEqual((len(lines), lines[72]), (73, 'processor 72 id=72 state=guest exits=9 out=1072.000ms out_exit=61 held=none'))
        short = struct.pack('<231Q', *(value for i in range(77) for value in (i, 3, 10 + i)))
        lines = list(h.show(h.PROCESSORS, h.checked(h.PROCESSORS, short, 77), hz=1000, cpus=77))
        self.assertEqual((len(lines), lines[0], lines[-1]), (
            78, 'processors: out= and held= are left out, for 77 processors they do not fit into one answer',
            'processor 76 id=76 state=guest exits=86'))

    def test_replay_of_another_version(self):
        """Its answers can have another form, so only the log is shown, and both versions are named."""
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, 'raw')
            with open(path, 'wb') as file:
                file.write(b'HV:IP:HOST\r\n' + h.frame(h.HELLO | 0x80, 1, struct.pack('<6Q', h.VERSION - 2, 15, 2, 1000, 5000, 77)) +
                           h.frame(h.PROCESSORS | 0x80, 2, bytes(24 * 2)) + b'HV:IP:EXITS=1\r\n')
            out = []
            self.assertEqual(h.replay(path, out.append), 1)
        self.assertEqual([line for line in out if line.startswith('HV:')], ['HV:IP:HOST', 'HV:IP:EXITS=1'])
        hello, *behind = [line for line in out if not line.startswith('HV:')]
        self.assertIn(f'hello version={h.VERSION - 2} ', hello)
        self.assertEqual(len(behind), 1, behind)  # nothing of the answer, and no frame that is called damaged
        self.assertIn(f'version {h.VERSION - 2} of the orders, this program has {h.VERSION}:', behind[0])

    @unittest.skipUnless(os.name == 'nt', 'a named pipe of Windows')
    def test_named_pipe(self):
        import _winapi
        name = rf'\\.\pipe\hvorder-test-{os.getpid()}'
        server = _winapi.CreateNamedPipe(name, 3, 0, 1, 4096, 4096, 0, 0)  # as VMware: in and out, bytes
        link = h.open_link(name)
        self.addCleanup(link.close)
        try:
            self.assertEqual(link.read(), b'')
            self.assertEqual(link.write(HELLO_LINE), 13)
            self.assertEqual(_winapi.ReadFile(server, 100)[0], HELLO_LINE)
            _winapi.WriteFile(server, b'\xe1HV\r\n')
            self.assertEqual((link.read(), link.read()), (b'\xe1HV\r\n', b''))
        finally:
            _winapi.CloseHandle(server)
        for gone in (link.read, lambda: link.write(b'x')):
            with self.assertRaises(h.Nobody):
                gone()

    def test_exit_codes(self):
        for commands, code in ((['state'], 0), (['registers 2', 'state'], 1)):
            board = Board()
            with mock.patch.object(h, 'open_link', lambda name: board), contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(h.main(['x', '--log', os.devnull, *commands]), code)
            self.assertFalse(board.on)
        silent = Board(lose=range(1, 100000))
        with mock.patch.object(h, 'open_link', lambda name: silent), contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(h.main(['x', '--wait', '0.1', '--log', os.devnull, 'state']), 2)

    def test_lost_answer_to_bye(self):
        """The second Bye meets no session any more, and that is what the first one was for."""
        board = Board(mute=(3,))
        self.assertEqual((self.main(board, 'state')[0], board.on), (0, False))

    def test_paused_site_is_told(self):
        arm = f'arm {BASE + 0x1080} {PROCESS}'
        board = Board()
        self.assertEqual(self.main(board, arm, 'records')[0], 0)
        board.down = 2
        code, lines = self.main(board, arm, 'records', 'state')
        self.assertEqual((code, lines[-1]), (1, 'refused records: site 0 is not up: paused: breakpoint repeated'))

    def test_paused_site_is_told_at_once(self):
        """Between the records, not behind them, and `records` ends early only when no site is up."""
        board = Board()
        board.records = [record() for _ in range(3)]
        analyst = h.Analyst(self.session(board), self.lines.append)
        analyst.sites = {0: 4}
        board.down = 2
        begin = h.time.monotonic()
        with self.assertRaises(h.Refused):
            analyst.do('records 60')
        self.assertLess(h.time.monotonic() - begin, 30)
        told = 'site 0 is not up: paused: breakpoint repeated'
        self.assertEqual((self.lines[3], self.lines.count(told), len(self.lines)), (told, 1, 11))
        analyst.sites = {0: 4, 1: 5}
        begin = h.time.monotonic()
        with self.assertRaises(h.Refused):
            analyst.do('records 0.5')
        self.assertGreaterEqual(h.time.monotonic() - begin, 0.5)
        analyst.sites = {1: 5}  # the other one is not of this session
        analyst.do('records')

    def test_paused_site_is_given_up(self):
        """The hypervisor has nothing to take down, and `records` must not fail for it any more."""
        class Paused(Board):
            def _answer(self, kind, words):
                return 'SITE NOT ARMED' if kind == h.DISARM else super()._answer(kind, words)

        board = Paused()
        analyst = h.Analyst(self.session(board), self.lines.append)
        analyst.sites, board.down = {0: 4}, 2
        with self.assertRaises(h.Refused):
            analyst.do('disarm 0')
        analyst.do('records')

    def test_site_hit_faster_than_the_line(self):
        """There is always one more record. Behind its time `records` takes those that can have waited, and
        before it any number."""
        class Hot(Board):
            def _answer(self, kind, words):
                if kind == h.RECORD:
                    assert self.done.count((h.RECORD,)) <= h.WAITING, 'no end'
                    self.records = [record()]
                return super()._answer(kind, words)

        board = Hot()
        code, lines = self.main(board, 'arm 0x1000 0x2000', 'records', 'disarm 0')
        self.assertEqual((code, board.done.count((h.RECORD,)), board.done[-2:]), (0, h.WAITING, [(h.DISARM, 0), (h.BYE, 0)]))
        self.assertIn('records end lost=6, and more may wait', lines)
        board = Board()
        board.records, board.down = [record() for _ in range(h.WAITING + 6)], 2
        analyst = h.Analyst(self.session(board), self.lines.append)
        analyst.sites = {0: 4}
        with self.assertRaises(h.Refused):
            analyst.do('records 60')
        self.assertEqual((sum(line.startswith('record ') for line in self.lines), self.lines[-1]), (h.WAITING + 6, 'records end lost=6'))

    def test_line_is_gone(self):
        link = h.Tcp.__new__(h.Tcp)
        link.socket = mock.Mock(recv=mock.Mock(side_effect=ConnectionResetError('reset')), send=mock.Mock(side_effect=ConnectionResetError('reset')))
        for gone in (link.read, lambda: link.write(b'x')):
            with self.assertRaises(h.Nobody):
                gone()
        with self.assertRaises(h.Refused):
            h.Analyst(self.session(Board()), self.lines.append).do('find no-such-file.exe')

    def test_short_answers(self):
        """A frame with a good sum whose body is no answer to the order."""
        class Short(Board):
            def _answer(self, kind, words):
                return self.body if kind == self.short else super()._answer(kind, words)

        for short, command, length in ((h.HELLO, 'state', 0), (h.STATE, 'state', 0), (h.ARM, 'arm 1 2', 0), (h.SITE, 'site 0', 0),
                                       (h.RECORD, 'records', 0), (h.WATCH, 'watch 1', 0), (h.WATCHING, 'watching', 0),
                                       (h.WATCHING, 'watching', 48),  # cut in the middle of a processor
                                       (h.REGISTERS, 'registers 0', 392),  # without lstar and cstar
                                       (h.TRACK, 'track', 0), (h.TRACKING, 'tracking', 200), (h.OPENED, 'tracking', 90),
                                       (h.CAUGHT, 'caught', 100), (h.TRAP, 'trap 0x401000', 0), (h.TRAP_AGAIN, 'again 64', 8),
                                       (h.UNTRAP, 'untrap 64', 8), (h.TRAPS, 'traps', 0),
                                       (h.TRAPS, 'traps', 100),  # cut in the middle of a site
                                       (h.CALLS, 'calls 0x1000 0x2000', 8), (h.CALLS_AGAIN, 'calls again', 0), (h.UNCALLS, 'uncalls', 8),
                                       (h.CALLED, 'calls', 0), (h.CALLED, 'calls', 96),
                                       (h.CALLED, 'calls', 116)):  # and of a place
            board = Short()
            board.short, board.body = short, bytes(length)
            board.track[6] = 1  # a record, or `caught` would not ask for it
            self.assertEqual(self.main(board, command)[0], 1, (command, length))
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, 'raw')
            with open(path, 'wb') as file:
                file.write(h.frame(h.STATE | 0x80, 1))
            self.assertEqual(h.replay(path, self.lines.append), 1)

    def test_interrupted(self):
        """Ctrl+C ends the session too, or the next run would find its sites."""
        board = Board()
        with mock.patch.object(h.Analyst, 'do', side_effect=KeyboardInterrupt):
            self.assertEqual(self.main(board, 'state')[0], 1)
        self.assertEqual((board.on, board.done[-1]), (False, (h.BYE, 0)))

    def test_ear(self):
        """An acknowledgement of more than is out belongs to the try before. A frame without an end is dropped."""
        ear = h.Ear(self.log.extend)
        ear.hear(bytes([h.TAKEN | 5]), 1)
        self.assertEqual(ear.taken, 0)
        ear.hear(bytes([h.TAKEN | 1]), 1)
        self.assertEqual(ear.taken, 1)
        ear.hear(bytes([h.BEGIN]) + bytes([0x80]) * 100000)
        self.assertEqual((ear.six, ear.damaged), (None, 1))
        self.assertEqual(ear.hear(h.frame(0x86, 9, bytes(h.PAGE))), [(0x86, 9, bytes(h.PAGE))])

    def test_numbers(self):
        """0 is the number of a damaged frame, so 1 comes behind 255."""
        board = Board()
        session = self.session(board)
        session.number = 254
        seen = []
        for _ in range(3):
            session.ask(h.STATE)
            seen.append(board.last[0])
        session.number = 255
        session.begin(2)
        self.assertEqual((seen, board.last[0]), ([255, 1, 2], 1))

    def test_code_in_two_places(self):
        found = h.Program(program())
        self.assertEqual(found.base(BASE + 0x1000, CODE[:64]), BASE)
        found.sections = [(0x1000, CODE.ljust(0x10000, b'\0') + CODE, True)]  # two bases that a program could have
        self.assertIsNone(found.base(BASE + 0x1000, CODE[:64]))

    def test_two_processes_of_one_program(self):
        class Two(Board):
            def _answer(self, kind, words):
                if kind == h.PROCESSES:
                    return super()._answer(kind, words) + struct.pack('<QQQII', 0x2CD000, BASE + 0x1005, BASE + 0x1005, 9, 1)
                return super()._answer(kind, (PROCESS, *words[1:]) if kind == h.MEMORY and words[0] == 0x2CD000 else words)

        board = Two()
        analyst = h.Analyst(self.session(board), self.lines.append)
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, 'calls.exe')
            with open(path, 'wb') as file:
                file.write(program())
            analyst.do(f'find "{path}" 0')
        self.assertEqual(self.lines, [f'found calls.exe process={PROCESS:#x} base={BASE:#x}', f'also calls.exe process=0x2cd000 base={BASE:#x}'])
        analyst.do('arm calls.exe!target')
        self.assertEqual(board.done[-1], (h.ARM, PROCESS, BASE + 0x1080, 3))

    def test_log_file(self):
        """The log of the last machine can be deleted until this one is there, and the last line is in it."""
        class Last(Board):
            def read(self):
                data = super().read()
                if data or self.on or not self.done:
                    return data
                self.done = []
                return b'HV:IP:SESSION:OFF=BYE\r\n'

        with tempfile.TemporaryDirectory() as folder:
            log, raw = os.path.join(folder, 'log'), os.path.join(folder, 'raw')
            tries = []

            def link(name):
                self.assertEqual(os.listdir(folder), [])
                tries.append(name)
                if len(tries) == 1:
                    raise FileNotFoundError(name)
                return Last()

            with mock.patch.object(h, 'open_link', link), contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(h.main(['x', '--log', log, '--raw', raw, 'state']), 0)
            with open(log, 'rb') as file:
                self.assertEqual(file.read(), b'HV:IP:SESSION:OFF=BYE\r\n')
            with open(raw, 'rb') as file:
                self.assertTrue(file.read().endswith(b'HV:IP:SESSION:OFF=BYE\r\n'))
            with mock.patch.object(h, 'open_link', mock.Mock(side_effect=FileNotFoundError('x'))), contextlib.redirect_stderr(io.StringIO()):
                self.assertEqual(h.main(['x', '--wait', '0', '--log', log, 'state']), 2)


if __name__ == '__main__':
    unittest.main()
