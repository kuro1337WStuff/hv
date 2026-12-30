"""The PC's end of the link: alone against packets made here, and against firmware/ip_link.h itself, which
ip_link_test.c serves as a program, over a cable that loses, doubles, delays, reorders and damages.

The clock is made here too, so nothing waits and every run is the same.
Run from the checkout root, with cl on the PATH: python -B -m unittest lab.tests.hvlink_test
"""
import collections
import contextlib
import heapq
import hmac
import io
import os
import pathlib
import random
import re
import socket
import struct
import subprocess
import tempfile
import time
import types
import unittest
from unittest import mock

from lab import hvlink as l
from lab import hvorder as h
from lab.tests.hvorder_test import BASE, PROCESS, Board, part, program, record, run

ROOT = pathlib.Path(__file__).resolve().parents[2]
KEY, NEXT, WRONG = bytes(range(0x40, 0x60)), bytes(range(0x80, 0xA0)), bytes(32)
PIECE = 1424  # IpLinkPiece
# hardware address, IPv4 address, port: those of ip_link_test.c
HV = bytes.fromhex('020000000001'), bytes((192, 168, 77, 1)), 51000
PC = bytes.fromhex('020000000002'), bytes((192, 168, 77, 2)), 50000


class Clock:
    """In place of the module time. Looking at it takes time too, or a flood would last for ever."""

    def __init__(self):
        self.now = 1000.0

    def monotonic(self):
        self.now += 1e-5
        return self.now

    def sleep(self, seconds):
        self.now += seconds

    def time_ns(self):
        return int(self.now * 1e9)


def packet(key, kind, number, body=b'', piece=0, pieces=1, way=l.TO_PC, version=l.VERSION):
    """One of the hypervisor."""
    rest = struct.pack('<BBHHHQ', way, kind, piece, pieces, version, number) + body
    return hmac.digest(key, rest, 'sha256') + rest


def answer(kind, body=b''):
    return struct.pack('<BBH', kind | 0x80, 0, len(body)) + body


class Paper:
    """A link whose other end is the test: `reply` gives the packets that a packet of the PC causes."""

    def __init__(self, *come, reply=lambda data: ()):
        self.come, self.sent, self.reply = list(come), [], reply

    def receive(self):
        return self.come.pop(0) if self.come else None

    def send(self, data):
        self.sent.append(data)
        self.come += self.reply(data)


def counter_of(data):
    return struct.unpack_from('<Q', data, 40)[0]


# ---- the cable ----
def total(data):
    """The sum of RFC 1071."""
    data += bytes(len(data) & 1)
    value = sum(struct.unpack(f'>{len(data) // 2}H', data))
    while value >> 16:
        value = (value & 0xFFFF) + (value >> 16)
    return value


def frame_of(text, to_hv):
    (to, ip_to, port_to), (mac, ip, port) = (HV, PC) if to_hv else (PC, HV)
    udp = struct.pack('>4H', port, port_to, 8 + len(text), 0) + text
    whole = 0xFFFF ^ total(ip + ip_to + struct.pack('>HH', 17, len(udp)) + udp) or 0xFFFF
    head = struct.pack('>BBHHHBBH', 0x45, 0, 20 + len(udp), 0, 0x4000, 64, 17, 0) + ip + ip_to
    head = head[:10] + struct.pack('>H', 0xFFFF ^ total(head)) + head[12:]
    return (to + mac + b'\x08\0' + head + udp[:6] + struct.pack('>H', whole) + text).ljust(60, b'\0')


def text_of(frame):
    """What the PC's system gives its program for a frame, or None."""
    if len(frame) < 42 or frame[:6] != PC[0] or frame[12:15] != b'\x08\0\x45' or total(frame[14:34]) != 0xFFFF:
        return None
    size = struct.unpack_from('>H', frame, 16)[0]
    udp = frame[34:14 + size]
    if len(udp) != size - 20 or len(udp) < 8 or frame[26:34] != HV[1] + PC[1] or udp[:6] != struct.pack('>3H', HV[2], PC[2], len(udp)):
        return None
    return udp[8:] if total(frame[26:34] + struct.pack('>HH', 17, len(udp)) + udp) == 0xFFFF else None


class Guest(Board):
    """What the orders do. `done` has each that was carried out, `given` its answer."""

    def __init__(self):
        super().__init__(window=0)
        self.given = []

    def order(self, kind, *words):
        self.done.append((kind, *words))
        if not self.on and kind not in (h.HELLO, h.RESUME, h.STATE):
            got = 'ORDER ALONE'
        elif kind == h.PHYSICAL:
            got = bytes((words[0] + 7 * i + len(self.done)) & 255 for i in range(words[1]))
        else:
            got = self._answer(kind, words)
        self.given.append(got)
        return got


class Machine(Paper):
    """A hypervisor with this key behind a cable without harm. An order under another key gets no answer."""

    def __init__(self, key):
        super().__init__()
        self.key, self.guest = key, Guest()

    def send(self, data):
        self.sent.append(data)
        if data[33] == l.ORDER and hmac.digest(self.key, data[32:], 'sha256') == data[:32]:
            kind, *rest = struct.unpack(f'<{(len(data) - 48) // 8}Q', data[48:])
            got = self.guest.order(kind, *rest)
            whole = answer(h.REFUSED, bytes([kind]) + got.encode()) if isinstance(got, str) else answer(kind, got)
            self.come.append(packet(self.key, l.ANSWER, counter_of(data), whole))

    def close(self):
        pass


class Hypervisor:
    """ip_link_test.c as a program: the records are explained there."""

    def __init__(self, path, guest):
        self.guest = guest
        self.process = subprocess.Popen([path, 'serve'], stdin=subprocess.PIPE, stdout=subprocess.PIPE)

    def start(self, key, piece=PIECE):
        self.give(b'K', key + struct.pack('<I', piece))

    def give(self, tag, data=b''):
        """The frames that it sends because of this."""
        self._put(tag, data)
        frames = []
        while True:
            tag, size = struct.unpack('<cI', self.process.stdout.read(5))
            data = self.process.stdout.read(size)
            if tag == b'F':
                frames.append(data)
            elif tag == b'D':
                got = self.guest.order(*struct.unpack(f'<{size // 8}Q', data))
                self._put(b'A', b'\1' + got.encode() if isinstance(got, str) else b'\0' + got)
            else:
                self.shape, self.forged, self.old, self.last, self.ready = struct.unpack('<IIIQB', data)
                return frames

    def _put(self, tag, data):
        self.process.stdin.write(struct.pack('<cI', tag, len(data)) + data)
        self.process.stdin.flush()

    def close(self):
        self.process.stdin.close()
        self.process.stdout.close()
        self.process.wait()


class Cable:
    """The link for a Session, with the hypervisor behind it. Each harm comes to so many of the frames as
    `bad` says, and `harm` counts it. Somebody on the cable also sends old frames again, and forged ones."""
    each = 0.05  # seconds from one turn of the hypervisor to the next

    def __init__(self, hypervisor, clock, seed=0, bad=0.0):
        self.hv, self.clock, self.random, self.bad = hypervisor, clock, random.Random(seed), bad
        self.way, self.come, self.number = [], collections.deque(), 0
        self.latest = {True: 0, False: 0}
        self.harm, self.seen = collections.Counter(), []
        self.tick, self.log, self.lines = clock.now, bytearray(), 0

    def send(self, data):
        self._put(frame_of(data, True), True)

    def receive(self):
        while self.tick <= self.clock.now:
            self.tick += self.each
            if self.bad:  # now and then more than its ring of 1024 characters keeps
                self.say(self.random.choice((0, 1, 3, 60)))
            for frame in self.hv.give(b'T'):
                self._put(frame, False)
        while self.way and self.way[0][0] <= self.clock.now:
            _, number, to_hv, frame = heapq.heappop(self.way)
            self.harm['reordered'] += number < self.latest[to_hv]
            self.latest[to_hv] = max(number, self.latest[to_hv])
            if to_hv:
                for back in self.hv.give(b'F', frame):
                    self._put(back, False)
            elif (text := text_of(frame)) is not None:
                self.come.append(text)
        return self.come.popleft() if self.come else None

    def close(self):
        pass

    def say(self, lines):
        for _ in range(lines):
            self.lines += 1
            line = b'HV:IP:LINE=%08d\r\n' % self.lines
            self.log += line
            self.hv.give(b'L', line)

    def again(self, what):
        """Somebody sends each frame again that has this in it."""
        for frame, to_hv in self.seen:
            if what in frame:
                self._late(frame, to_hv)

    def _is(self, harm):
        if self.random.random() >= self.bad:
            return False
        self.harm[harm] += 1
        return True

    def _put(self, frame, to_hv):
        self.seen.append((frame, to_hv))
        if self._is('old'):
            self._late(*self.random.choice(self.seen))
        if self._is('forged'):
            order = l.seal(WRONG, l.ORDER, 2 ** 63, struct.pack('<4Q', h.ARM, 0x666, 0x666, 0))
            back = frame[42:]  # what one end has sent, for itself
            self._late(*self.random.choice(((frame_of(order, True), True), (frame_of(back, not to_hv), not to_hv))))
        if self._is('lost'):
            return
        if self._is('doubled'):
            self._late(frame, to_hv)
        self._late(self._damage(frame, to_hv) if self._is('damaged') else frame, to_hv)

    def _late(self, frame, to_hv):
        self.number += 1
        late = self.random.random() * (2 if self._is('delayed') else 0.004)  # longer than several repeats
        heapq.heappush(self.way, (self.clock.now + late, self.number, to_hv, frame))

    def _damage(self, frame, to_hv):
        """In the frame, where a sum may find it, or in the packet, with all sums right. Never in the sender's
        hardware address: only the FCS is over that, and a chip drops such a frame. Here it would come through,
        and the answers to that order would all go to the wrong address."""
        r = self.random
        whole = r.random() < 0.5
        data = bytearray(frame if whole else frame[42:])
        how = r.randrange(3)
        if how == 0:
            at = r.randrange(len(data))
            data[at + 6 if whole and 6 <= at < 12 else at] ^= 1 << r.randrange(8)
        elif how == 1:
            del data[r.randrange(len(data)):]
        else:
            data += r.randbytes(r.randrange(1, 40))
        return bytes(data) if whole else frame_of(bytes(data), to_hv)


class Start(Cable):
    """The start of the hypervisor: until it has Ready its key goes out once a second (IP_LINK_KEY_EACH). `lose` and
    `twice` name packets of the PC by kind and number from 1. `sent` has the kinds of all of them, R and O, and `keys`
    counts Key. The frames stay in their order, as those of one sender on one cable do."""
    each = 1.0

    def __init__(self, hypervisor, clock, lose=(), twice=()):
        super().__init__(hypervisor, clock)
        self.lose, self.twice, self.sent, self.keys = lose, twice, '', 0

    def _late(self, frame, to_hv):
        self.number += 1
        heapq.heappush(self.way, (self.clock.now + 0.002, self.number, to_hv, frame))

    def _put(self, frame, to_hv):
        kind = frame[42 + 33]
        self.keys += not to_hv and kind == l.KEY
        if to_hv:
            self.sent += {l.READY: 'R', l.ORDER: 'O'}[kind]
            one = self.sent[-1], self.sent.count(self.sent[-1])
            if one in self.lose:
                return
            if one in self.twice:
                super()._put(frame, to_hv)
        super()._put(frame, to_hv)


class Made(unittest.TestCase):
    """The clock and the folder of a test."""

    def setUp(self):
        self.clock, self.log = Clock(), bytearray()
        for module in (l, h):
            patch = mock.patch.object(module, 'time', self.clock)
            patch.start()
            self.addCleanup(patch.stop)
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = folder.name
        self.place = os.path.join(folder.name, 'link')

    def session(self, link, key=KEY, raw=None):
        state = l.State(self.place)
        if key and not state.key:
            state.take_key(key)
            state.prove(key)
        return l.Session(h, link, state, self.log.extend, raw)

    def main(self, link, *words):
        """hvorder.py as it is, with this link behind the name. Its exit code, its lines and its errors."""
        out, told = io.StringIO(), io.StringIO()
        with mock.patch.object(h, 'open_link', lambda name: link), contextlib.redirect_stdout(out), contextlib.redirect_stderr(told):
            code = h.main(['link:x', '--state', self.place, *words])
        return code, out.getvalue().splitlines(), told.getvalue()


class LinkTest(Made):
    # ---- the key and the file ----
    def test_state_is_kept(self):
        state = l.State(self.place)
        self.assertEqual((state.key, state.counter), (None, 0))
        self.assertTrue(state.take_key(KEY) and state.take_key(NEXT))
        state.prove(KEY)  # NEXT has come behind it: that machine may have started once more
        first = state.count()
        again = l.State(self.place)
        self.assertEqual((again.key, again.new, again.counter), (KEY, [NEXT], first))
        self.clock.now -= 500  # the clock was set back
        self.assertEqual(again.count(), first + 1)
        self.clock.now += 1000  # the file is an old copy: the clock is ahead of all that was sent
        self.assertEqual(again.count(), self.clock.time_ns())

    def test_only_this_user(self):
        if os.name == 'nt':  # the folder of a test lets nobody in, and would hand that down: all users may read here
            subprocess.run(['icacls', self.folder, '/grant', '*S-1-5-32-545:(OI)(CI)R'], check=True, capture_output=True)
        l.State(self.place).take_key(KEY)
        if os.name != 'nt':
            self.assertEqual(os.stat(self.place).st_mode & 0o777, 0o700)
            return
        listed = os.path.join(self.folder, 'access')
        for path in (self.place, os.path.join(self.place, 'link.json')):
            subprocess.run(['icacls', path, '/save', listed], check=True, capture_output=True)
            text = pathlib.Path(listed).read_text(encoding='utf-16-le')
            who = set(re.findall(r'\(\w+;\w*;\w+;\w*;\w*;([\w-]+)\)', text))
            self.assertTrue(who and who <= {'SY', 'BA', 'OW'}, text)  # the system, administrators, the owner
        with mock.patch.object(l, 'sys', types.SimpleNamespace(version_info=(3, 12, 3))), self.assertRaises(OSError):
            l.State(self.place + '2')

    def test_damaged_file(self):
        state = l.State(self.place)
        state.take_key(KEY)
        whole = pathlib.Path(state.path).read_text()
        for text in ('', whole[:40], '\0' * len(whole), '[]', '{}', whole.replace(KEY.hex(), 'no key')):
            pathlib.Path(state.path).write_text(text)
            try:
                with self.assertRaisesRegex(OSError, 'damaged', msg=text):
                    l.State(self.place)
            except (ValueError, KeyError, TypeError) as error:
                self.fail(f'{text!r}: {error!r}')

    @unittest.skipUnless(os.name == 'nt', 'elsewhere a file that is open can be replaced')
    def test_file_held_open(self):
        """Another program has the file open: for a moment, and for good."""
        state = l.State(self.place)
        state.take_key(KEY)
        waits = []
        with open(state.path) as held:
            def wait(seconds):
                waits.append(seconds)
                if len(waits) == 3:
                    held.close()

            self.clock.sleep = wait
            try:
                number = state.count()
            except OSError as error:
                self.fail(f'given up after {len(waits)} waits: {error}')
        self.assertEqual((len(waits), l.State(self.place).counter), (3, number))
        del waits[:]
        with open(state.path), self.assertRaisesRegex(OSError, 'could not be stored'):
            state.count()
        self.assertEqual((len(waits), state.counter, l.State(self.place).counter), (l.HELD - 1, number, number))

    def test_key(self):
        line = Paper(packet(KEY, l.KEY, 0, KEY), packet(KEY, l.KEY, 0, KEY))
        in_file = []
        line.reply = lambda data: in_file.append(l.State(self.place).new) or ()
        session = self.session(line, key=None)
        session._hear()
        self.assertEqual((line.sent, in_file), ([l.seal(KEY, l.READY, 0)] * 2, [[KEY]] * 2))  # stored before it is told
        self.assertEqual((session.state.key, session.state.new), (None, [KEY]))

        line = session.link = Machine(KEY)
        session.begin(5)
        self.assertEqual((l.State(self.place).key, line.guest.done), (KEY, [(h.STATE,), (h.HELLO,)]))
        session.state.log = 77
        line.come = [packet(KEY, l.KEY, 0, KEY)]  # the good one once more: nothing begins anew
        session._hear()
        self.assertEqual((line.sent[-1], session.anew, session.on, session.state.new, session.state.log),
                         (l.seal(KEY, l.READY, 0), False, True, [], 77))

        line.key, line.guest = NEXT, Guest()  # that machine starts anew
        line.come = [packet(NEXT, l.KEY, 0, NEXT), packet(NEXT, l.LOG, 0, b'early\r\n')]
        session._hear()
        self.assertEqual((session.anew, session.state.key, session.state.log, bytes(self.log)), (False, KEY, 77, b''))
        with self.assertRaisesRegex(h.Nobody, 'started anew'):
            session.ask(h.ARM, 1, 2, 3)
        self.assertEqual((session.on, session.state.key, session.state.log, bytes(self.log)), (False, NEXT, 7, b'early\r\n'))
        self.assertEqual((l.State(self.place).key, line.guest.done), (NEXT, [(h.STATE,)]))
        for one in (session, self.session(line)):  # an old one, also behind a new start of this program
            sent = len(line.sent)
            line.come = [packet(KEY, l.KEY, 0, KEY)]
            one._hear()
            self.assertEqual((one.state.key, one.state.new, one.dropped['old key'], len(line.sent)), (NEXT, [], 1, sent))
        line.come = [packet(KEY, l.KEY, 0, WRONG), packet(WRONG, l.KEY, 0, WRONG[:31]), packet(WRONG, l.KEY, 0, WRONG + b'0')]
        session._hear()
        self.assertEqual((session.state.key, session.state.new, session.dropped['forged'], session.dropped['shape']), (NEXT, [], 1, 2))

    def test_forged_key(self):
        """A Key packet of somebody else, from the hypervisor's address and port, in a good session. It has a
        good HMAC, for that is made with the key inside it. So has an Answer under it, but whoever does not
        see the cable does not know the counter."""
        forged = [packet(WRONG, l.KEY, 0, WRONG), packet(WRONG, l.ANSWER, 1, answer(h.STATE, bytes(72)))]
        line = Machine(KEY)
        line.come = [packet(KEY, l.KEY, 0, KEY)]
        session = self.session(line, key=None)
        session.begin(5)
        line.come = [*forged]
        session._hear()
        try:
            self.assertEqual(h.words(session.ask(h.ARM, 1, 2, 3)), (0, 4))
            line.come = [*forged]
            session._hear()
            session.begin(5)
            line.come = [*forged]
            session._hear()
            session = self.session(line)  # this program is started again
            self.assertEqual((session.state.key, session.state.new), (KEY, [WRONG]))
            session.begin(5, h.RESUME)
        except h.Nobody as error:
            self.fail(f'the good key is lost: {error}')
        self.assertEqual((session.state.new, line.guest.done),
                         ([], [(h.STATE,), (h.HELLO,), (h.ARM, 1, 2, 3), (h.HELLO,), (h.RESUME,)]))

        for before, behind in ((forged, []), ([], forged)):  # nor does it cost the real one of the next start
            line.key, line.guest = bytes([len(before)]) * 32, Guest()
            line.come = [*before, packet(line.key, l.KEY, 0, line.key), *behind]
            session._hear()
            with self.assertRaisesRegex(h.Nobody, 'started anew'):
                session.ask(h.ARM, 1, 2, 3)
            session.begin(5)
            self.assertEqual((session.state.key, session.state.new, line.guest.done), (line.key, [], [(h.STATE,), (h.HELLO,)]))

    def test_key_pushed_out(self):
        """The real new key, and behind it forged ones before the next order: as many as there is room for
        cost nothing, one more costs the real one, and the log says so."""
        for forged, why, text in ((l.CANDIDATES - 1, 'started anew', b''), (l.CANDIDATES, 'no answer', b'\r\nHVLINK:KEY:PUSHED OUT\r\n')):
            with self.subTest(forged=forged):
                self.place = os.path.join(self.folder, str(forged))
                self.log.clear()
                line = Machine(NEXT)
                session = self.session(line)
                keys = [NEXT, *(bytes([i]) * 31 + b'!' for i in range(forged))]
                line.come = [packet(key, l.KEY, 0, key) for key in keys]
                session._hear()
                self.assertEqual((session.state.new, bytes(self.log)), (keys[-l.CANDIDATES:], text))
                with self.assertRaisesRegex(h.Nobody, why):
                    session.ask(h.ARM, 1, 2, 3)

    def test_early_text(self):
        """Text under a candidate waits for the proof, so many packets of it. The next one is a named gap."""
        line = Machine(NEXT)
        session = self.session(line)
        parts = [b'%02d\r\n' % i for i in range(l.EARLY + 1)]
        line.come = [packet(NEXT, l.KEY, 0, NEXT), *(packet(NEXT, l.LOG, 4 * i, part) for i, part in enumerate(parts))]
        while session._hear():
            pass
        self.assertEqual((bytes(self.log), session.dropped['late']), (b'', 1))
        with self.assertRaisesRegex(h.Nobody, 'started anew'):
            session.ask(h.ARM, 1, 2, 3)
        line.come = [packet(NEXT, l.LOG, 4 * len(parts), b'more\r\n')]
        session._hear()
        self.assertEqual(bytes(self.log), b''.join(parts[:-1]) + b'\r\nHVLINK:LOG:MISSING=4:AT=%d\r\nmore\r\n' % (4 * l.EARLY))

    def test_new_key_ends_the_order(self):
        """That machine knows nothing of an order from before: it ends with the proof, and is not sent under
        the new key."""
        line = Machine(NEXT)
        session = self.session(line)
        line.come = [packet(NEXT, l.KEY, 0, NEXT)]
        for _ in range(2):  # the open one, and the next one without begin()
            before = self.clock.now
            with self.assertRaisesRegex(h.Nobody, 'started anew'):
                session.ask(h.ARM, 1, 2, 3)
            self.assertLess(self.clock.now - before, 2 * l.REPEAT)
            self.assertEqual(line.guest.done, [(h.STATE,)])

    def test_nothing_goes_out_that_is_not_stored(self):
        line = Paper()
        session = self.session(line)
        kept = l.State(self.place)
        line.reply = lambda data: self.assertEqual(l.State(self.place).counter, counter_of(data)) or [
            packet(KEY, l.ANSWER, counter_of(data), answer(h.ARM, bytes(16)))]
        session.ask(h.ARM, 1, 2, 3)
        self.assertEqual(len(line.sent), 1)
        before = vars(l.State(self.place))
        with mock.patch.object(l.os, 'replace', side_effect=OSError(28, 'No space left on device')):
            with self.assertRaises(OSError):
                session.ask(h.ARM, 1, 2, 3)
            line.come = [packet(NEXT, l.KEY, 0, NEXT)]
            with self.assertRaises(OSError):
                session._hear()
        self.assertEqual((len(line.sent), vars(session.state), vars(l.State(self.place))), (1, before, before))
        self.assertGreater(before['counter'], kept.counter)

    def test_full_disk(self):
        """From some moment on nothing can be stored. No other order goes out then, but what ends the session
        does, hvorder.py tells it, and the next program has a higher counter."""
        replace = os.replace
        for commands, full, rest in ((('state', 'processors'), (h.STATE,), [(h.BYE, 0)]),
                                     (('state',), (h.STATE,), [(h.BYE, 0)]),
                                     (('leave --keep 1', 'state'), (h.BYE, h.KEEP), [(h.HELLO,), (h.BYE, 0)])):
            line = Machine(KEY)
            self.session(line)

            def store(new, path):
                if full in line.guest.done:
                    raise OSError(28, 'No space left on device')
                replace(new, path)

            with mock.patch.object(l.os, 'replace', store):
                try:
                    code, _, told = self.main(line, '--wait', '5', '--log', os.devnull, *commands)
                except OSError as error:
                    self.fail(f'{commands}: out of main(): {error}')
            self.assertEqual((code, line.guest.on, line.guest.done), (2, False, [(h.HELLO,), full, *rest]), commands)
            self.assertIn('could not be stored', told)
            counters = [counter_of(data) for data in line.sent]
            self.assertEqual(counters, sorted(set(counters)))
            self.assertGreater(l.State(self.place).count(), counters[-1])

    def test_quiet_behind_the_end_of_a_session(self):
        """ORDER ALONE: the session was over before Bye came, and that machine listens on. Another session, and again."""
        class Ends(Guest):
            def __init__(self, times):
                super().__init__()
                self.times = times

            def order(self, kind, *words):
                if kind == h.BYE and self.times:
                    self.times -= 1
                    self.on = False
                return super().order(kind, *words)

        bye = (h.BYE, h.SILENCE)
        for times, want, byes in ((0, 0, 1), (1, 0, 2), (99, 2, h.TRIES)):
            line = Machine(KEY)
            line.guest = Ends(times)
            self.session(line)
            code, _, told = self.main(line, '--wait', '5', '--log', os.devnull, 'quiet')
            self.assertEqual((code, line.guest.done.count(bye), 'still listens' in told), (want, byes, want == 2), times)

    def test_last_line_counts_the_gaps(self):
        """Text that never came must not look like a whole log, also when the program fails."""
        for command, want in (('state', 0), ('arm', 1)):
            line = Machine(KEY)
            state = self.session(line).state
            at = state.log
            line.come = [packet(KEY, l.LOG, at, b'one\r\n'), packet(KEY, l.LOG, at + 12, b'two\r\n'), packet(KEY, l.LOG, at + 20, b'three\r\n')]
            code, lines, _ = self.main(line, '--wait', '5', '--log', os.devnull, command)
            self.assertEqual((code, lines[-1]), (want, 'log gaps=2 missing=10'), command)

    # ---- hvorder.py ----
    def test_name_of_the_link(self):
        """link:FILE takes the file of the medium, and one that is wrong is told at once."""
        self.assertEqual(l.addresses(ROOT / 'firmware' / 'ip_fixture_packets.txt'), [('192.168.77.1', 51000), ('192.168.77.2', 50000)])
        good = 'hypervisor 127.0.0.1\r\n# a cable\r\n\r\nport 51000\r\npc 127.0.0.1\r\npc-port %d\r\npc-mac 02:00:00:00:00:02\r\n'
        path = pathlib.Path(self.folder, 'hvlink.txt')
        with contextlib.closing(socket.socket(socket.AF_INET, socket.SOCK_DGRAM)) as one:
            one.bind(('127.0.0.1', 0))
            free = one.getsockname()[1]
        path.write_text(good % free, encoding='ascii', newline='')
        with contextlib.closing(h.open_link(f'link:{path}')) as link:
            self.assertEqual((link.hypervisor, link.socket.getsockname()), (('127.0.0.1', 51000), ('127.0.0.1', free)))
            with contextlib.redirect_stderr(io.StringIO()):  # the port is another program's, and so is the folder
                self.assertEqual(h.main([f'link:{path}', '--state', self.place, '--wait', '0', '--log', os.devnull, 'state']), 2)
            self.assertFalse(os.path.exists(self.place))
        for old, new, why in (('port 51000', 'port 0', 'port 0'), ('port 51000', 'port 70000', 'port 70000'), ('pc 127.0.0.1', '', 'pc is missing'),
                              ('port 51000', '', 'port is missing'), ('hypervisor 127.0.0.1', 'hypervisor test-pc', 'test-pc'),
                              ('port 51000', 'port', 'not a port'), ('# a cable', '# für', 'ascii')):
            path.write_bytes((good % free).replace(old, new).encode())
            with self.assertRaisesRegex(h.Refused, why, msg=new):
                h.open_link(f'link:{path}')
        before = self.clock.now
        with contextlib.redirect_stderr(io.StringIO()) as told:
            self.assertEqual(h.main([f'link:{path}.none', '--state', self.place, 'state']), 1)
            for words in (['link:x', 'state'], ['COM3', '--state', self.place, 'state']):
                with self.assertRaises(SystemExit):
                    h.main(words)
        self.assertLess(self.clock.now - before, 1)  # nobody waits for a file
        self.assertIn('hvlink.txt.none', told.getvalue())
        self.assertFalse(os.path.exists(self.place))

    def test_time_of_a_copy(self):
        """It comes from the pages, as they come in packets: the list says nothing about it, nor does a serial line."""
        clock = self.clock

        class Slow(Machine):
            def send(self, data):
                clock.now += {h.PART_LIST: 5, h.PART_PAGE: 0.6}.get(struct.unpack_from('<Q', data, 48)[0], 0)
                super().send(data)

        line, lines = Slow(KEY), []
        session = self.session(line)
        session.begin(5)
        line.guest.parts = [part(1, 0x10000, 0xD9000)]  # 201 pages
        folder = os.path.join(self.folder, 'copy')
        analyst, copy = h.Analyst(session, lines.append), f'copy {PROCESS:#x} 0x10000..0xd9000 "{folder}"'
        analyst.do(copy)
        self.assertEqual([x for x in lines if 'to fetch' in x], ['part 1: 200 pages to fetch, about 2.0 minutes'])
        self.assertEqual([x for x in lines if ' of 201 pages' in x], ['part 1: 101 of 201 pages', 'part 1: 201 of 201 pages'])  # one a minute
        self.assertTrue(any('copied parts=1 pages=201' in x for x in lines))
        os.truncate(os.path.join(folder, 'part-1.bin'), 101 * h.PAGE)  # the pages that are there took no time now
        lines.clear()
        analyst.do(copy)
        self.assertEqual([x for x in lines if 'to fetch' in x], ['part 1: 99 pages to fetch, about 1.0 minutes'])

    # ---- answers ----
    def test_answer_in_pieces(self):
        body = bytes(range(256)) * 16
        whole = answer(h.PHYSICAL, body)
        cut = [whole[at:at + PIECE] for at in range(0, len(whole), PIECE)]

        def reply(data):
            number, turn = counter_of(data), len(line.sent)
            pieces = [packet(KEY, l.ANSWER, number, part, i, len(cut)) for i, part in enumerate(cut)]
            return [pieces[2], pieces[2]] if turn == 1 else [pieces[0]] if turn == 2 else [pieces[1]]

        line = Paper(reply=reply)
        try:
            got = self.session(line).ask(h.PHYSICAL, 0, 4096)
        except h.Refused as error:
            self.fail(f'put together wrongly: {error}')
        self.assertEqual(got, body)
        self.assertEqual((len(line.sent), len(set(line.sent))), (3, 1))  # the same packet each time

    def test_answer_that_is_not_for_this_order(self):
        def reply(data):
            number = counter_of(data)
            good = packet(KEY, l.ANSWER, number, answer(h.DISARM, struct.pack('<2Q', 1, 1)))
            if len(line.sent) > 1:
                return [good]
            bad = answer(h.DISARM, struct.pack('<2Q', 6, 6))
            damaged = [good[:i // 8] + bytes([good[i // 8] ^ 1 << i % 8]) + good[i // 8 + 1:] for i in range(8 * len(good))]
            return [packet(KEY, l.ANSWER, number - 1, bad), packet(KEY, l.ANSWER, number + 1, bad), packet(WRONG, l.ANSWER, number, bad),
                    packet(KEY, l.ANSWER, number, bad, way=l.TO_HV), packet(KEY, l.ANSWER, number, bad, version=2),
                    packet(KEY, l.ANSWER, number, bad, 1, 1), packet(KEY, l.ORDER, number, bad), data, b'', bytes(47), *damaged]

        line = Paper(reply=reply)
        session = self.session(line)
        self.assertEqual(h.words(session.ask(h.DISARM, 0)), (1, 1))
        self.assertEqual((len(line.sent), session.dropped['late']), (2, 2))
        line.come = [packet(KEY, l.ANSWER, counter_of(line.sent[-1]), answer(h.DISARM, bytes(16)))]
        session._hear()  # no order is open
        self.assertEqual(session.dropped['late'], 3)

    def test_refused_and_nobody(self):
        line = Paper(reply=lambda data: [packet(KEY, l.ANSWER, counter_of(data), struct.pack('<BBH', 0xFF, 0, 13) + b'\x05NO PROCESSOR')])
        session = self.session(line)
        with self.assertRaisesRegex(h.Refused, 'registers: NO PROCESSOR'):
            session.ask(h.REGISTERS, 9)
        for reply in (lambda data: (), lambda data: [bytes(80)]):
            line.reply, line.sent = reply, []
            before = self.clock.now
            with self.assertRaises(h.Nobody):
                session.ask(h.STATE)
            self.assertEqual(len(set(line.sent)), 1)
            self.assertAlmostEqual(self.clock.now - before, l.PATIENCE, delta=0.1)

    def test_flood(self):
        """Packets come faster than they are looked at. The time is kept all the same, and the order goes out."""
        clock = self.clock

        class Flood(Paper):
            def receive(self):
                clock.now += 2e-4
                return super().receive() or bytes(100)

        line = Flood()
        session = self.session(line)
        with self.assertRaises(h.Nobody):
            session.ask(h.STATE)
        self.assertGreater(len(line.sent), 70)
        line.reply = lambda data: [packet(KEY, l.ANSWER, counter_of(data), answer(h.DISARM, bytes(16)))]
        self.assertEqual(session.ask(h.DISARM, 0), bytes(16))

    # ---- the log ----
    def test_log(self):
        line = Paper(packet(KEY, l.LOG, 0, b'one\r\n'), packet(KEY, l.LOG, 5, b'two\r\n'), packet(KEY, l.LOG, 5, b'two\r\n'),
                     packet(KEY, l.LOG, 2 ** 32 + 7, b'far\r\n'), packet(KEY, l.LOG, 10, b'late\r\n'), packet(WRONG, l.LOG, 2 ** 40, b'forged'))
        session = self.session(line)
        session._hear()
        self.assertEqual(bytes(self.log), b'one\r\ntwo\r\n\r\nHVLINK:LOG:MISSING=4294967293:AT=10\r\nfar\r\n')
        self.assertEqual((session.dropped['seen'], session.dropped['forged'], line.sent), (2, 1, []))  # nothing is acknowledged
        raw = io.BytesIO()  # what looks like a frame there is none
        self.session(Paper(packet(KEY, l.LOG, 0, b'a\xc0\x80\xc1\r\n')), raw=raw)._hear()
        self.assertEqual((bytes(self.log[-6:]), raw.getvalue()), (b'a\xc0\x80\xc1\r\n', b'a???\r\n'))

    # ---- the socket ----
    def test_udp(self):
        with contextlib.closing(socket.socket(socket.AF_INET, socket.SOCK_DGRAM)) as other, \
                contextlib.closing(socket.socket(socket.AF_INET, socket.SOCK_DGRAM)) as hv:
            for one in (other, hv):
                one.bind(('127.0.0.1', 0))
                one.settimeout(5)
            with contextlib.closing(l.Udp(('localhost', hv.getsockname()[1]), ('127.0.0.1', 0))) as link:
                here = link.socket.getsockname()

                def come():
                    end = time.monotonic() + 5
                    while (data := link.receive()) is None and time.monotonic() < end:
                        time.sleep(0.001)
                    return data

                self.assertIsNone(link.receive())
                link.send(b'order')
                self.assertEqual(hv.recvfrom(100), (b'order', here))
                other.sendto(b'forged', here)
                self.assertEqual(come(), b'')
                hv.sendto(bytes(1472), here)
                self.assertEqual(come(), bytes(1472))
                with contextlib.closing(socket.socket(socket.AF_INET, socket.SOCK_DGRAM)) as thief:
                    thief.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                    with self.assertRaises(OSError):  # the port is ours alone
                        thief.bind(here)
                with contextlib.closing(l.Udp(hv.getsockname(), ('0.0.0.0', 0))) as every, \
                        contextlib.closing(socket.socket(socket.AF_INET, socket.SOCK_DGRAM)) as thief:
                    with self.assertRaises(OSError):  # else what comes to this address would go to the thief
                        thief.bind(('127.0.0.1', every.socket.getsockname()[1]))
                hv.close()
                link.send(b'nobody')  # Windows tells it at the next receive
                time.sleep(0.05)
                self.assertIn(link.receive(), (None, b''))


@unittest.skipUnless(os.name == 'nt', 'ip_link_test.c needs cl and Windows')
class BothEndsTest(Made):
    """firmware/ip_link.h and ip_udp.h at the other end."""

    @classmethod
    def setUpClass(cls):
        folder = tempfile.TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.program = os.path.join(folder.name, 'link.exe')
        made = subprocess.run(['cl', '/nologo', '/std:c11', '/O2', '/W4', '/WX', '/TC', 'lab\\tests\\ip_link_test.c', '/Fe' + cls.program,
                               '/Fo' + folder.name + '\\'], cwd=ROOT, capture_output=True, text=True)
        if made.returncode:
            raise AssertionError(made.stdout + made.stderr)

    def hypervisor(self, key=KEY, piece=PIECE):
        hypervisor = Hypervisor(self.program, Guest())
        self.addCleanup(hypervisor.close)
        hypervisor.start(key, piece)
        return hypervisor

    def check_log(self, sent, at):
        """What came is what was written from `at` on, and each gap has its right place and length."""
        gaps = 0
        for part in re.split(rb'(\r\nHVLINK:LOG:MISSING=\d+:AT=\d+\r\n)', bytes(self.log)):
            gap = re.fullmatch(rb'\r\nHVLINK:LOG:MISSING=(\d+):AT=(\d+)\r\n', part)
            if gap:
                self.assertEqual(int(gap[2]), at)
                at, gaps = at + int(gap[1]), gaps + 1
            else:
                self.assertEqual(part, bytes(sent[at:at + len(part)]))
                at += len(part)
        self.assertLessEqual(at, len(sent))
        del self.log[:]
        return gaps

    def bad_line(self, piece, seed, orders):
        """No order is carried out twice, none that is forged, none that is old. Returns the harm done and
        what each end has dropped."""
        hv = self.hypervisor(piece=piece)
        cable, chance = Cable(hv, self.clock, seed, 0.12), random.Random(seed)
        asked, dropped, gaps = [], collections.Counter(), 0

        def work(session):
            for i in range(orders):
                asked.append(chance.choice(((h.STATE,), (h.PHYSICAL, 0x1000 * i, chance.randrange(1, 4097)), (h.ARM, PROCESS, BASE + i, 3))))
                self.assertEqual(session.ask(*asked[-1]), hv.guest.given[-1])
                if i % 8 == 0:
                    session.sleep(0.5)

        def count(session):
            dropped.update(session.dropped)
            dropped.update(hv_forged=hv.forged, hv_old=hv.old, hv_shape=hv.shape)

        session = self.session(cable, key=None)
        asked += (h.STATE,), (h.HELLO,)  # State shows that the key is good
        session.begin(60)
        work(session)
        gaps += self.check_log(cable.log, 0)
        dropped.update(session.dropped)

        session = self.session(cable, key=None)  # the PC's program has started again
        at = session.state.log
        asked.append((h.RESUME,))
        session.begin(60, h.RESUME)
        work(session)
        gaps += self.check_log(cable.log, at)
        count(session)

        before, at, prove, proved = cable.log, session.state.log, session.state.prove, []
        session.state.prove = lambda key: proved.append(len(self.log)) or prove(key)
        hv.start(NEXT, piece)  # the hypervisor has
        cable.log = bytearray()
        with self.assertRaisesRegex(h.Nobody, 'started anew'):
            session.ask(h.ARM, PROCESS, BASE, 3)
        self.assertEqual(len(proved), 1)
        text = self.log[proved[0]:]  # of the new start. The text before it can come late
        del self.log[proved[0]:]
        gaps += self.check_log(before, at)
        self.log.extend(text)
        session.dropped = dict.fromkeys(session.dropped, 0)
        asked += (h.STATE,), (h.HELLO,)
        session.begin(60)
        cable.again(KEY)  # only the packets with the key have it in them
        work(session)
        gaps += self.check_log(cable.log, 0)
        count(session)
        self.assertEqual(session.state.key, NEXT)
        self.assertEqual(hv.guest.done, asked)
        return cable.harm, dropped, gaps

    def test_bad_line(self):
        for piece, seed in ((PIECE, 1), (300, 2)):
            with self.subTest(piece=piece, seed=seed):
                self.place = os.path.join(self.folder, f'link{seed}')  # a PC that knows no key yet
                harm, dropped, gaps = self.bad_line(piece, seed, 60)
                for what in ('lost', 'doubled', 'delayed', 'reordered', 'damaged', 'old', 'forged'):
                    self.assertGreater(harm[what], 20, what)
                for what in ('shape', 'forged', 'late', 'seen', 'old key', 'hv_forged', 'hv_old', 'hv_shape'):
                    self.assertGreater(dropped[what], 0, what)
                self.assertGreater(gaps, 5)

    def test_first_ready_is_lost(self):
        """The session opens with the next try of the order and not with the second Key. The hypervisor counts each order
        that came before Ready under `shape`, and nothing under `forged` or `old`."""
        ready, more, order, hello = ('R', 1), ('R', 2), ('O', 1), ('O', 2)
        for name, lose, twice, sent, repeats, shape in (  # the last O that is sent is Hello
                ('nothing lost', (), (), 'ROO', 0, 0), ('Ready twice', (), (ready,), 'ROO', 0, 0), ('Ready lost', (ready,), (), 'ROROO', 1, 1),
                ('Ready and the order lost', (ready, order), (), 'ROROO', 1, 0), ('Ready lost, the next one twice', (ready,), (more,), 'ROROO', 1, 1),
                ('two Ready lost', (ready, more), (), 'ROROROO', 2, 2), ('the order lost', (order,), (), 'ROROO', 1, 0),
                ('Hello lost', (hello,), (), 'ROOO', 1, 0)):
            with self.subTest(name):
                self.place = os.path.join(self.folder, name)  # a PC that knows no key yet
                hv = self.hypervisor()
                cable, before = Start(hv, self.clock, lose, twice), self.clock.now
                session = self.session(cable, key=None)
                session.begin(20)
                took = self.clock.now - before
                self.assertEqual((cable.keys, hv.shape, hv.forged, hv.old, cable.sent), (1, shape, 0, 0, sent))
                self.assertLess(took, repeats * l.REPEAT + 0.1)
                self.assertEqual(hv.guest.done, [(h.STATE,), (h.HELLO,)])  # nothing twice
                session.ask(h.STATE)
                self.assertEqual((hv.shape, hv.forged, hv.old), (shape, 0, 0))

    def test_first_ready_is_lost_behind_another_start(self):
        """The PC has the key of the start before, and asks with it until the new one comes. Those orders are forged for
        the hypervisor, as they were, and nothing else is."""
        self.session(Paper())  # KEY is the good one now
        hv = self.hypervisor(NEXT)
        cable = Start(hv, self.clock, lose=[('R', 1)])
        session = self.session(cable)
        session.begin(20)
        self.assertEqual((cable.keys, cable.sent, hv.shape, hv.forged, hv.old), (1, 'OROROO', 0, 2, 0))
        self.assertEqual((session.state.key, hv.guest.done), (NEXT, [(h.STATE,), (h.HELLO,)]))

    def test_first_ready_is_lost_behind_a_foreign_key(self):
        """Two new keys, somebody else's first, and the Ready under the hypervisor's own is lost. Each of the two gets
        its second Ready, so the session opens with the next try here too."""
        hv = self.hypervisor()
        cable, before = Start(hv, self.clock, lose=[('R', 2)]), self.clock.now
        cable.come.append(packet(WRONG, l.KEY, 0, WRONG))
        session = self.session(cable, key=None)
        session.begin(20)
        took = self.clock.now - before
        self.assertEqual((cable.keys, cable.sent, hv.shape, hv.forged, hv.old), (1, 'RORROROO', 0, 4, 0))
        self.assertLess(took, l.REPEAT + 0.1)
        self.assertEqual((session.state.key, hv.guest.done), (KEY, [(h.STATE,), (h.HELLO,)]))

    def test_ready_under_another_key(self):
        """A Key of somebody else in a good session: what goes out under it is forged for the hypervisor. That is Ready
        and one order at first, and both again with each repeat. The good key and its counter stay."""
        for lost in (0, 1, 3):  # tries of the good order, which goes out in front of the one under the other key
            with self.subTest(lost=lost):
                self.place = os.path.join(self.folder, f'lost {lost}')
                hv = self.hypervisor()
                cable = Start(hv, self.clock)
                session = self.session(cable, key=None)
                session.begin(20)
                cable.sent, cable.lose = '', [('O', 1 + 2 * i) for i in range(lost)]
                cable.come.append(packet(WRONG, l.KEY, 0, WRONG))
                session._hear()
                session.ask(h.ARM, 1, 2, 3)
                self.assertEqual((cable.sent, hv.shape, hv.forged, hv.old), ('ROO' + 'ORO' * lost, 0, 2 + 2 * lost, 0))
                self.assertEqual((session.state.key, session.state.new), (KEY, []))
                self.assertEqual(hv.guest.done, [(h.STATE,), (h.HELLO,), (h.ARM, 1, 2, 3)])

    def test_analyst(self):
        """hvorder.py as it is, on this link: its commands, its main(), --state, --log, --raw and --replay."""
        hv = self.hypervisor()
        cable = Cable(hv, self.clock)
        path, log, raw = (os.path.join(self.folder, name) for name in ('my calls.exe', 'log', 'raw'))
        pathlib.Path(path).write_bytes(program())
        hv.guest.records.append(record())
        cable.say(2)
        code, lines, _ = self.main(cable, '--wait', '9', '--log', log, '--raw', raw, f'find "{path}" 0', 'arm "my calls.exe!target"', 'records',
                                   'sleep 12', 'leave --keep 1', 'site 0', 'state')
        self.assertEqual(code, 0, lines)
        self.assertEqual(lines[1:3], [f'found my calls.exe process={PROCESS:#x} base={BASE:#x}', 'arm site=0 id=4'])
        self.assertTrue(any(line.startswith('record site=0') for line in lines))
        self.assertRegex(lines[-3], '^state session=1 .* busy=11 shape=12 forged=13 old=14$')  # the last three are of packets
        self.assertEqual(lines[-2:], ['state here shape=0 forged=0 late=0 seen=0 old_key=0', 'log gaps=0 missing=0'])
        self.assertIn((h.ARM, PROCESS, BASE + 0x1080, 3), hv.guest.done)
        self.assertEqual([order for order in hv.guest.done if order[0] in (h.HELLO, h.BYE, h.RESUME)],
                         [(h.HELLO,), (h.BYE, h.KEEP), (h.RESUME,), (h.BYE, 0)])
        self.assertGreaterEqual(hv.guest.done.count((h.STATE,)), 3)  # one for the key; the session was kept
        self.assertEqual(pathlib.Path(log).read_bytes(), bytes(cable.log))
        shown = []
        self.assertEqual(h.replay(raw, shown.append), 0)
        self.assertTrue(any(' hello version=' in line for line in shown) and 'HV:IP:LINE=00000002' in shown)
        self.assertTrue(any(line.endswith(' shape=12 forged=13 old=14') for line in shown), shown)
        self.assertNotIn(KEY, pathlib.Path(raw).read_bytes())

    def test_tracking(self):
        """The orders of tracking on this link: each count at its place, a copy that needs several packets, and both lists.
        Names and numbers are written out: taken from hvorder.py, they would follow a mistake there."""
        hv = self.hypervisor()
        first, second = bytes([1]) * 4096, bytes(range(256)) * 16
        hv.guest.runs = [run(1, first, 1, 1), run(2, second, 2, h.DEVICE, efer=0, cs=0, since=6500, marks=3)]
        hv.guest.pages = {1: first, 2: second}
        hv.guest.track[6:] = [2, *range(101, 128)]
        hv.guest.opened = [struct.pack('<4Q3I4BQ32xQ2I', 0xA000, 0, 0x403000, 0, 0, 0, 0, 2, 0, 0, 8, 0, 0, 0, 0)]
        folder = os.path.join(self.folder, 'saved')
        code, lines, told = self.main(Cable(hv, self.clock), '--wait', '9', '--log', os.path.join(self.folder, 'log'), 'track', 'tracking',
                                      f'save "{folder}"')
        self.assertEqual((code, told), (1, ''), lines)  # as save says what is missing by these counts
        self.assertRegex(lines[-2], '^refused save: missing: 104 records .*; 117 pages .*; 126 pages .*; 127 pages ')
        self.assertIn((h.TRACK, h.KEEP_FIRST), hv.guest.done)
        self.assertIn('tracking on id=1 keeps=first pages=7 open=2 records=2 copies=101 full=102 full_first=103 skipped=104 first=105 again=106 '
                      'kernel=107 written=108 walked=109 outside=110 opened=111 closed=112 changed=113 same=114 longest=115.000ms stale=116 '
                      'blind=117 frames=118 spent=119.000ms compared=120 hashed=121 device=122 gap=123.000ms gap_hashed=124.000ms '
                      'comparing=125.000ms left=126 gone=127', lines)
        self.assertTrue(any(line.startswith('may have missed address=0x403000 ') and line.endswith(' not compared at the end') for line in lines), lines)
        rows = pathlib.Path(folder, 'caught-1.txt').read_text(encoding='ascii').splitlines()
        self.assertEqual([pathlib.Path(folder, row.rpartition(' file=')[2]).read_bytes() for row in rows], [first, second])
        for words in ('run 2 by a device ', ' since=6500 ', ' frame passed on ran at CPL 0 before '):
            self.assertIn(words, rows[1])


if __name__ == '__main__':
    unittest.main()
