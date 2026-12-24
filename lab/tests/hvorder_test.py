"""The analyst's end of the serial line against a hypervisor made here: a port that keeps few bytes and can lose
some, log lines between the bytes of a frame, and answers that get lost.

Run from the checkout root: python -B -m unittest lab.tests.hvorder_test
"""
import contextlib
import io
import os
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
        self.records = []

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
        elif self.last and self.last[0] == whole[1] and whole[0] != h.HELLO:
            answer = self.last[1]
        else:
            kind, number, body = whole
            words = struct.unpack(f'<{len(body) // 8}Q', body)
            self.done.append((kind, *words))
            got = self._answer(kind, words)
            answer = h.frame(h.REFUSED, number, bytes([kind]) + got.encode()) if isinstance(got, str) else h.frame(kind | 0x80, number, got)
            self.last = number, answer
        if self.frames not in self.mute:
            self.out += answer

    def _answer(self, kind, words):
        if kind == h.HELLO:
            self.on, self.room = True, self.window
            return struct.pack('<6Q', 1, self.window, 2, 1000, 5000, 77)
        if kind == h.BYE:
            self.on = False
            return b''
        if kind == h.STATE:
            return struct.pack('<4Q', 1, len(self.done), 0, 9)
        if kind == h.PROCESSES:
            return struct.pack('<Q', 0) + struct.pack('<QQQII', 0x5000, 0x10, 0x20, 3, 1) + struct.pack('<QQQII', PROCESS, BASE + 0x1090, BASE + 0x1005, 9, 2)
        if kind == h.MEMORY:
            process, address, size = words
            if process != PROCESS:
                return 'MEMORY NOT PRESENT'
            return CODE.ljust(0x1000, b'\0')[address - BASE - 0x1000:][:size]
        if kind == h.ARM:
            return struct.pack('<2Q', 0, 4)
        if kind == h.RECORD:
            return struct.pack('<Q', 6) + (self.records.pop(0) if self.records else b'')
        return 'ORDER UNKNOWN'


def record():
    return (struct.pack('<4Q', 7000, BASE + 0x1080, 0x246, PROCESS) + struct.pack('<16Q', *range(0x100, 0x110)) +
            struct.pack('<4Q', 0xAA, 0xBB, 0xCC, 0xDD) + struct.pack('<IiBBBxi', 1, 5, 0, 3, 2, 4))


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
        board.records.append(record())
        del self.lines[:]
        analyst.do('records')
        self.assertIn('at=2.000000', self.lines[0])
        self.assertIn(f'rip={BASE + 0x1080:#x} cr3={PROCESS:#x} cpl=3', self.lines[0])
        self.assertIn('interrupted', self.lines[0])
        self.assertIn('rcx=101 ', self.lines[1])
        self.assertEqual(self.lines[2:], ['  stack aa bb', 'records end lost=6'])
        for wrong in ('arm 0x1000', 'arm nothing.exe!target', 'arm "my calls.exe!other"', 'memory 1 2', 'site x', 'jump 1', 'registers 0'):
            with self.assertRaises(h.Refused, msg=wrong):
                analyst.do(wrong)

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

    def test_replay(self):
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, 'raw')
            hello = h.frame(h.HELLO | 0x80, 1, struct.pack('<6Q', 1, 15, 2, 1000, 5000, 77))
            hit = h.frame(h.RECORD | 0x80, 2, struct.pack('<Q', 0) + record())
            for damage, code in ((0, 0), (4, 1)):
                with open(path, 'wb') as file:
                    file.write(b'HV:IP:HOST\r\n' + hello + hit[:50] + b'\nHV:IP:EXITS=1\r\n' + bytes([hit[50] ^ damage]) + hit[51:])
                out = []
                self.assertEqual(h.replay(path, out.append), code)
                self.assertEqual([line for line in out if line.startswith('HV:')], ['HV:IP:HOST', 'HV:IP:EXITS=1'])
                self.assertEqual(any('record site=0 id=4 cpu=1' in line for line in out), not code)
                self.assertEqual('frames damaged=1' in out, bool(code))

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
        for commands, code in ((['state'], 0), (['registers 0', 'state'], 1)):
            board = Board()
            with mock.patch.object(h, 'open_link', lambda name: board), contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(h.main(['x', '--log', os.devnull, *commands]), code)
            self.assertFalse(board.on)
        silent = Board(lose=range(1, 100000))
        with mock.patch.object(h, 'open_link', lambda name: silent), contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(h.main(['x', '--wait', '0.1', '--log', os.devnull, 'state']), 2)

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
