"""The PC's end of the link: orders to the in-place hypervisor over a cable of its own, and its log.

The packets and their rules are in firmware/ip_link.h, the orders in firmware/ip_order.h and hvorder.py.
There is no command line here: Session does what the serial session of hvorder.py does, for its Analyst and
its main(). Standard library only.

What comes from the cable is not trusted. A packet counts only with a right HMAC, and then only
  Answer   with the counter of the order that is open now;
  Log      at a position that was not seen yet. What is missing before it is named in the text:
           HVLINK:LOG:MISSING=<characters>:AT=<position>, and counted in Session.gaps and Session.missing;
  Key      if it was not in use before the good one. A new one is a candidate, beside the good one, until
           an Answer under it has come: a Key proves nothing about its sender, and one that somebody else
           has sent must not cost the good one. Text of the log under a candidate waits for that Answer.
           If too many come before the next order the oldest is given up, and the text says so:
           HVLINK:KEY:PUSHED OUT. If that was the real one, that machine has to start anew.
Everything else is dropped and counted in Session.dropped.

The key comes in the clear at each start of the hypervisor, before Windows runs there, so a program with a
Session has to listen then. Whoever can capture the cable, or take this port first, has the key, and whoever
can also send and answer from the hypervisor's address can put one of his own in its place. An ordinary
program on this PC cannot send one, for Udp takes packets from the hypervisor's address only, and it cannot
take the port away from a Udp that has it.

State keeps the key and the counter, so that a program can be started again while the hypervisor goes on."""
import contextlib
import hashlib
import hmac
import ipaddress
import json
import os
import socket
import struct
import sys
import time
import types

TO_HV, TO_PC = 1, 2
KEY, READY, ORDER, ANSWER, LOG = range(1, 6)
VERSION = 1
HEAD = struct.Struct('<BBHHHQ')  # direction, kind, piece, pieces, version, counter or position
MAC = 32
KEY_BYTES = 32

REPEAT = 0.25    # seconds from one try of an order to the next. A repeat is not carried out again
PATIENCE = 20.0  # without an answer: the hypervisor ends a session after that time (IP_SERIAL_QUIET)
PAUSE = 0.002    # when nothing has come
AT_ONCE = 64     # packets taken before the clock is looked at: a flood must not stop it
CANDIDATES = 8   # new keys that wait for an answer. One more pushes the oldest out: 8 behind the real one are enough
EARLY = 64       # packets with text under a candidate that wait with it. Full ones hold more than the hypervisor's
#                  ring, short ones may not: what comes behind the 64 is dropped, and is a named gap
HELD = 50        # tries to replace the file of State while another program has it open,
HELD_PAUSE = 0.005  # and the seconds between them


def addresses(path):
    """Both ends for Udp, the hypervisor's first, from the file that also stands on its medium. The loader of the
    hypervisor judges that file line by line (firmware/ip_link_file.h); here it is only read.
    OSError; ValueError: a name is missing, or a value is none."""
    said = {}
    with open(path, encoding='ascii') as file:
        for line in file:
            name, *value = line.split() or '#'
            if not name.startswith('#'):
                said[name] = ' '.join(value)
    ends = []
    for name, port in (('hypervisor', 'port'), ('pc', 'pc-port')):
        for one in (name, port):
            if one not in said:
                raise ValueError(f'{one} is missing')
        if not said[port].isdecimal() or not 0 < int(said[port]) < 65536:
            raise ValueError(f'{port} {said[port]}: not a port')
        ends.append((str(ipaddress.IPv4Address(said[name])), int(said[port])))
    return ends


def seal(key, kind, number, body=b''):
    """A packet of the PC."""
    rest = HEAD.pack(TO_HV, kind, 0, 1, VERSION, number) + body
    return hmac.digest(key, rest, 'sha256') + rest


class State:
    """The good key, the candidates (`new`), counter, position of the log, and the digests of all keys that
    were good so far, in a file.

    `folder` is made for this user alone: os.mkdir() with 0o700 does that on Windows since Python 3.12.4,
    and an older one is refused there. One that exists is taken as it is. Every change is a new file that
    replaces the old one, and it is on the disk before anything goes out that relies on it; count() has the
    one exception. The file grows by 68 bytes with each start of the hypervisor. OSError: it cannot be read
    or written, or is damaged, and nothing has changed.

    One State at a time for a folder: an older one would write the old key back. So make the Udp first,
    whose port only one program can have. A program that is killed leaves the position of the log as it was
    at its last order: the next one names text as missing that had come."""

    def __init__(self, folder):
        if os.name == 'nt' and sys.version_info < (3, 12, 4):
            raise OSError('before Python 3.12.4 every user of this PC could read the key of the link')
        with contextlib.suppress(FileExistsError):
            os.mkdir(folder, 0o700)
        self.path = os.path.join(folder, 'link.json')
        self.key, self.new, self.counter, self.log, self.used = None, [], 0, 0, []
        try:
            with contextlib.suppress(FileNotFoundError), open(self.path, encoding='ascii') as file:
                kept = json.load(file)
                self.key = bytes.fromhex(kept['key']) if kept['key'] else None
                self.new = [bytes.fromhex(key) for key in kept['new']]
                self.counter, self.log, self.used = kept['counter'], kept['log'], kept['used']
        except (ValueError, KeyError, TypeError) as error:
            raise OSError(f'{self.path} is damaged ({error!r}). Without it that machine has to start anew') from None

    def save(self, **changes):
        """Write the state with these changes, and only then take them over."""
        values = {'key': self.key, 'new': self.new, 'counter': self.counter, 'log': self.log, 'used': self.used, **changes}
        text = json.dumps({**values, 'key': values['key'].hex() if values['key'] else None, 'new': [key.hex() for key in values['new']]})
        new = self.path + '.new'
        try:
            with open(new, 'w', encoding='ascii') as file:
                file.write(text)
                file.flush()
                os.fsync(file.fileno())
            self._replace(new)
        except OSError as error:
            why = f'key, counter and log position of the link could not be stored: {error.strerror}'
            raise OSError(error.errno, why, self.path) from error
        self.__dict__.update(values)

    def _replace(self, new):
        """Windows refuses it while another program has one of the two files open, as a virus scanner has
        for a moment."""
        for left in reversed(range(HELD)):
            try:
                return os.replace(new, self.path)
            except PermissionError:
                if not left:
                    raise
                time.sleep(HELD_PAUSE)

    def count(self, stored=True):
        """The counter of the next order: above all before it, also if the file is an old copy, unless the
        clock was set back too. `stored` false: if it cannot be stored it is used all the same, and only the
        clock puts the next program above it. That is for an order that ends a session: it has to go out
        also when the disk is full."""
        number = max(self.counter + 1, time.time_ns())
        try:
            self.save(counter=number)
        except OSError:
            if stored:
                raise
            self.counter = number
        return number

    def take_key(self, key):
        """A key from the cable. False: it was good before the present one. A new one is a candidate."""
        if key == self.key or key in self.new:
            return True
        if hashlib.sha256(key).hexdigest() in self.used:
            return False
        self.save(new=[*self.new, key][-CANDIDATES:])
        return True

    def prove(self, key):
        """An Answer under this candidate has come: it is the good key now. The candidates that came after
        it stay, for that machine may have started once more since."""
        self.save(key=key, new=self.new[self.new.index(key) + 1:], log=0, used=[*self.used, hashlib.sha256(key).hexdigest()])


class Udp:
    """The cable, by a UDP socket. `hypervisor` and `here` are (address, port).

    send() may lose a packet, as the cable may: also while the other PC is off and there is no network.
    receive() gives None when nothing is there, and b'' for a packet of somebody else."""

    def __init__(self, hypervisor, here):
        self.hypervisor = socket.gethostbyname(hypervisor[0]), hypervisor[1]  # receive() compares numbers with it
        self.socket = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            # Windows: else a socket at one address takes the packets away from one at all addresses (0.0.0.0)
            if hasattr(socket, 'SO_EXCLUSIVEADDRUSE'):
                self.socket.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
            self.socket.bind(here)
        except OSError:
            self.socket.close()
            raise
        self.socket.setblocking(False)

    def receive(self):
        try:
            data, sender = self.socket.recvfrom(65536)
        except BlockingIOError:
            return None
        except ConnectionResetError:  # Windows: nobody was there for a packet sent before
            return b''
        return data if sender == self.hypervisor else b''

    def send(self, data):
        with contextlib.suppress(OSError):
            self.socket.sendto(data, self.hypervisor)

    def close(self):
        self.socket.close()


class Session:
    """In place of hvorder.Session: the same methods and attributes, over packets.

    `orders` is the module hvorder. It is given and not imported: run as a program it is __main__, and an
    import would make a second one, whose exceptions the first does not catch.
    `text` gets the log. `raw`, if there is one, gets the log and the answers in the form that
    `hvorder.py --replay` reads. No key and no packet is ever written there."""

    def __init__(self, orders, link, state, text, raw=None):
        self.orders, self.link, self.state, self.raw = orders, link, state, raw
        self.ear = types.SimpleNamespace(text=text)  # hvorder.main() changes it when a disk is full
        self.last = 0.0
        self.version = self.window = self.cpus = self.hz = self.tsc = self.exits = self.wait = None
        self.on = self.kept = False  # kept: there are sites that wait for the next session
        self.anew = False            # there is a new good key: whatever was before is gone
        self.early = []              # packets with text under a candidate
        self.open, self.parts, self.whole = None, {}, None  # counter of the open order; its answer
        self.dropped = dict.fromkeys(('shape', 'forged', 'late', 'seen', 'old key'), 0)
        self.gaps = self.missing = 0  # in the log, and their characters

    # ---- what comes ----
    def _hear(self):
        """Take what has come. True: there was something."""
        for count in range(AT_ONCE):
            data = self.link.receive()
            if data is None:
                return count > 0
            self._packet(data)
        return True

    def _packet(self, data):
        why = self._take(data)
        if why:
            self.dropped[why] += 1

    def _take(self, data):
        """One packet. Why it is dropped, or None."""
        if len(data) < MAC + HEAD.size:
            return 'shape'
        way, kind, piece, pieces, version, number = HEAD.unpack_from(data, MAC)
        body = data[MAC + HEAD.size:]
        if way != TO_PC or version != VERSION or piece >= pieces or kind == KEY and len(body) != KEY_BYTES:
            return 'shape'
        for key in [body] if kind == KEY else [self.state.key, *self.state.new]:
            if key and hmac.compare_digest(hmac.digest(key, data[MAC:], 'sha256'), data[:MAC]):
                break
        else:
            return 'forged'
        if kind == KEY:
            return self._key(key)
        if key != self.state.key:
            return self._candidate(key, kind, number, data)
        if kind == ANSWER:
            return self._answer(number, piece, pieces, body)
        if kind == LOG:
            return self._log(number, body)
        return 'shape'

    def _key(self, key):
        before = self.state.new
        if not self.state.take_key(key):
            return 'old key'
        self.link.send(seal(key, READY, 0))  # behind the file: from now on that machine relies on it
        if before and before[0] not in self.state.new:
            self._text(b'\r\nHVLINK:KEY:PUSHED OUT\r\n')

    def _candidate(self, key, kind, number, data):
        """A good packet under a key that is not the good one yet."""
        if kind == LOG and len(self.early) < EARLY:
            self.early.append(data)
            return None
        if kind != ANSWER or number != self.open:
            return 'late'
        self.state.prove(key)
        self.anew, self.on, self.open = True, False, None  # None: more pieces of this answer are not for the open order
        early, self.early = self.early, []
        for data in early:
            self._packet(data)

    def _answer(self, number, piece, pieces, body):
        if number != self.open:
            return 'late'
        self.parts[piece] = body  # also from an earlier try: the hypervisor has kept one answer
        if len(self.parts) == pieces:
            self.whole = b''.join(self.parts[i] for i in range(pieces))

    def _log(self, position, body):
        if position < self.state.log:
            return 'seen'
        if position > self.state.log:
            self.gaps += 1
            self.missing += position - self.state.log
            self._text(f'\r\nHVLINK:LOG:MISSING={position - self.state.log}:AT={self.state.log}\r\n'.encode())
        self.state.log = position + len(body)  # in the file with the next order, or at the end
        self._text(body)

    def _text(self, data):
        self._raw(data.decode('latin-1').encode('ascii', 'replace'))  # from 80h on --replay sees frames
        self.ear.text(data)

    def _raw(self, data):
        if self.raw:
            self.raw.write(data)
            self.raw.flush()

    # ---- orders ----
    def _order(self, kind, words, seconds):
        """Send one order, and the same packet again until its answer is whole: the body of it.
        None: nobody has answered in that time, or that machine has started anew.

        Each candidate is asked for State beside it, under the same counter: that changes nothing there, and
        needs no session. Its answer makes the key the good one. An answer under the good key shows that the
        candidates from before this order are not of that machine, and they are dropped.

        That machine takes no order before Ready, and the one of _key() can be lost: Windows may drop it while it
        still asks for the hardware address. So Ready goes out again in front of each repeat, and nobody has to wait
        for the next Key. A second one changes nothing there. Not in front of the first try: as long as nothing is
        lost it is not needed, and a machine with another key would count it as forged.

        Bye, and Hello behind a session that was kept, only take down what is there. They go out also if
        their counter cannot be stored; bye() tells that at its end."""
        ends = kind == self.orders.BYE or kind == self.orders.HELLO and self.kept
        number = self.open = self.state.count(stored=not ends)
        self.parts, self.whole, before = {}, None, self.state.new
        order, probe = struct.pack(f'<{1 + len(words)}Q', kind, *words), struct.pack('<Q', self.orders.STATE)
        now = time.monotonic()
        end, again, repeat = now + seconds, now, False
        while now <= end and self.whole is None and not self.anew:
            if now >= again:
                if self.state.key:
                    self.link.send(seal(self.state.key, ORDER, number, order))
                for key in self.state.new:
                    if repeat:
                        self.link.send(seal(key, READY, 0))
                    self.link.send(seal(key, ORDER, number, probe))
                again, repeat = now + REPEAT, True
            if not self._hear():
                time.sleep(PAUSE)
            now = time.monotonic()
        whole, self.open = self.whole, None
        if whole is None:
            return None
        self.last = time.monotonic()
        self.state.new = [key for key in self.state.new if key not in before]  # in the file with the next order
        if not self.state.new:
            self.early = []
        got, _, length = struct.unpack_from('<BBH', whole)
        body = whole[4:]
        if length != len(body) or got not in (kind | 0x80, self.orders.REFUSED):
            raise self.orders.Refused(f'{self.orders.NAMES[kind]}: an answer of another form')
        self._raw(self.orders.frame(got, number % 255 + 1, body))
        if got == self.orders.REFUSED:
            raise self.orders.Refused(f'{self.orders.NAMES[kind]}: {body[1:].decode("ascii", "replace")}')
        return self.orders.checked(kind, body)

    def ask(self, kind, *words):
        """The body of the answer."""
        body = self._order(kind, words, PATIENCE)
        if body is None:
            why = 'that machine has started anew' if self.anew else f'no answer for {PATIENCE:g} s'
            raise self.orders.Nobody(f'{self.orders.NAMES[kind]}: {why}')
        return body

    def begin(self, wait, kind=None):
        """Say Hello, or Resume, until somebody answers. Without a key it waits for one first, and a new one
        begins it again: that machine may start only now."""
        kind = self.orders.HELLO if kind is None else kind
        self.wait = wait
        end, body = time.monotonic() + wait, None
        while body is None:
            keys = self.state.key or self.state.new
            if time.monotonic() > end:
                raise self.orders.Nobody(f'nobody has answered for {wait:g} s' + ('' if keys else ', nor sent a key'))
            self.anew = False
            if keys:
                body = self._order(kind, (), end - time.monotonic())
            elif not self._hear():
                time.sleep(PAUSE)
        self.version, self.window, self.cpus, self.hz, self.tsc, self.exits = struct.unpack('<6Q', body)
        if self.version != self.orders.VERSION:
            raise self.orders.Refused(f'the hypervisor has version {self.version} of the orders, this program {self.orders.VERSION}')
        self.on, self.kept = True, False

    def keep(self):
        if time.monotonic() - self.last > self.orders.ALIVE:
            self.ask(self.orders.STATE)

    def _listen(self, seconds, keep):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            if keep:
                self.keep()
            if not self._hear():
                time.sleep(0.02)

    def sleep(self, seconds):
        self._listen(seconds, True)

    def bye(self, seconds, how=0):
        """End the session, then send nothing and read the log for so long. `how` as in hvorder.py. ''
        always: no answer is Nobody here, also to SILENCE, for nothing shows that the order has arrived.
        Refused, ORDER ALONE, only for SILENCE: the session was over before, and that machine listens on.
        OSError behind the end of the session: the counter or the position of the log is not stored."""
        self.kept = bool(how & self.orders.KEEP)  # first: Ctrl+C can come when the order is carried out already
        try:
            self.ask(self.orders.BYE, how)
        except self.orders.Refused as error:  # the session had ended by itself
            if how & self.orders.SILENCE or 'ORDER ALONE' not in str(error):
                raise
        self.on = False
        self._listen(seconds, False)
        self.state.save()
        return ''
