"""The PC's end of the link: orders to the in-place hypervisor over a cable of its own, and its log.

The packets and their rules are in firmware/ip_link.h, the orders in firmware/ip_order.h and hvorder.py.
There is no command line here: Session does what the serial session of hvorder.py does, for its Analyst and
its main(). Standard library only.

What comes from the cable is not trusted. A packet counts only with a right HMAC, and then only
  Answer   with the counter of the order that is open now;
  Log      at a position that was not seen yet. What is missing before it is named in the text:
           HVLINK:LOG:MISSING=<characters>:AT=<position>;
  Key      if it is new. The one in use is answered once more, and one of before is dropped.
Everything else is dropped and counted in Session.dropped.

The key comes in the clear at each start of the hypervisor, before Windows runs there, so a program with a
Session has to listen then. Whoever can capture the cable, or take this port first, has the key. An ordinary
program on this PC cannot send one, for Udp takes packets from the hypervisor's address only, and it cannot
take the port away from a Udp that has it.

State keeps the key and the counter, so that a program can be started again while the hypervisor goes on."""
import contextlib
import hashlib
import hmac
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


def seal(key, kind, number, body=b''):
    """A packet of the PC."""
    rest = HEAD.pack(TO_HV, kind, 0, 1, VERSION, number) + body
    return hmac.digest(key, rest, 'sha256') + rest


class State:
    """Key, counter, position of the log, and the digests of all keys so far, in a file.

    `folder` is made for this user alone: os.mkdir() with 0o700 does that on Windows since Python 3.12.4,
    and an older one is refused there. One that exists is taken as it is. Every change is a new file that
    replaces the old one, and it is on the disk before anything goes out that relies on it. The file grows by
    68 bytes with each start of the hypervisor. OSError: it cannot be read or written, and nothing has
    changed."""

    def __init__(self, folder):
        if os.name == 'nt' and sys.version_info < (3, 12, 4):
            raise OSError('before Python 3.12.4 every user of this PC could read the key of the link')
        with contextlib.suppress(FileExistsError):
            os.mkdir(folder, 0o700)
        self.path = os.path.join(folder, 'link.json')
        self.key, self.counter, self.log, self.used = None, 0, 0, []
        with contextlib.suppress(FileNotFoundError), open(self.path, encoding='ascii') as file:
            kept = json.load(file)
            self.key = bytes.fromhex(kept['key']) if kept['key'] else None
            self.counter, self.log, self.used = kept['counter'], kept['log'], kept['used']

    def save(self, **changes):
        """Write the state with these changes, and only then take them over."""
        values = {'key': self.key, 'counter': self.counter, 'log': self.log, 'used': self.used, **changes}
        new = self.path + '.new'
        with open(new, 'w', encoding='ascii') as file:
            json.dump({**values, 'key': values['key'].hex() if values['key'] else None}, file)
            file.flush()
            os.fsync(file.fileno())
        os.replace(new, self.path)
        self.__dict__.update(values)

    def count(self):
        """The counter of the next order: above all before it, also if the file is an old copy, unless the
        clock was set back too."""
        self.save(counter=max(self.counter + 1, time.time_ns()))
        return self.counter

    def take_key(self, key):
        """A key from the cable. False: it was in use before the present one."""
        digest = hashlib.sha256(key).hexdigest()
        if key == self.key:
            return True
        if digest in self.used:
            return False
        self.save(key=key, log=0, used=[*self.used, digest])
        return True


class Udp:
    """The cable, by a UDP socket. `hypervisor` and `here` are (address, port).

    send() may lose a packet, as the cable may: also while the other PC is off and there is no network.
    receive() gives None when nothing is there, and b'' for a packet of somebody else."""

    def __init__(self, hypervisor, here):
        self.hypervisor = hypervisor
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
        self.anew = False            # a new key has come: whatever was before is gone
        self.open, self.parts, self.whole = None, {}, None  # counter of the open order; its answer
        self.dropped = dict.fromkeys(('shape', 'forged', 'late', 'seen', 'old key'), 0)

    # ---- what comes ----
    def _hear(self):
        """Take what has come. True: there was something."""
        for count in range(AT_ONCE):
            data = self.link.receive()
            if data is None:
                return count > 0
            why = self._take(data)
            if why:
                self.dropped[why] += 1
        return True

    def _take(self, data):
        """One packet. Why it is dropped, or None."""
        if len(data) < MAC + HEAD.size:
            return 'shape'
        way, kind, piece, pieces, version, number = HEAD.unpack_from(data, MAC)
        body = data[MAC + HEAD.size:]
        if way != TO_PC or version != VERSION or piece >= pieces or kind == KEY and len(body) != KEY_BYTES:
            return 'shape'
        key = body if kind == KEY else self.state.key
        if key is None or not hmac.compare_digest(hmac.digest(key, data[MAC:], 'sha256'), data[:MAC]):
            return 'forged'
        if kind == KEY:
            return self._key(key)
        if kind == ANSWER:
            return self._answer(number, piece, pieces, body)
        if kind == LOG:
            return self._log(number, body)
        return 'shape'

    def _key(self, key):
        before = self.state.key
        if not self.state.take_key(key):
            return 'old key'
        if key != before:
            self.anew, self.on = True, False
        self.link.send(seal(key, READY, 0))  # behind the file: from now on that machine relies on it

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
            self._text(f'\r\nHVLINK:LOG:MISSING={position - self.state.log}:AT={self.state.log}\r\n'.encode())
        self.state.log = position + len(body)  # in the file with the next order, or at the end
        self._text(body)

    def _text(self, data):
        self._raw(data)
        self.ear.text(data)

    def _raw(self, data):
        if self.raw:
            self.raw.write(data)
            self.raw.flush()

    # ---- orders ----
    def _order(self, kind, words, seconds):
        """Send one order, and the same packet again until its answer is whole: kind and body of it.
        None: nobody has answered in that time, or that machine has started anew."""
        packet = seal(self.state.key, ORDER, self.state.count(), struct.pack(f'<{1 + len(words)}Q', kind, *words))
        self.open, self.parts, self.whole = self.state.counter, {}, None
        now = time.monotonic()
        end, again = now + seconds, now
        while now <= end and self.whole is None and not self.anew:
            if now >= again:
                self.link.send(packet)
                again = now + REPEAT
            if not self._hear():
                time.sleep(PAUSE)
            now = time.monotonic()
        number, whole, self.open = self.open, self.whole, None
        if whole is None:
            return None
        self.last = time.monotonic()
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
            if time.monotonic() > end:
                raise self.orders.Nobody(f'nobody has answered for {wait:g} s' + ('' if self.state.key else ', nor sent a key'))
            self.anew = False
            if self.state.key:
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
        """End the session, then send nothing and read the log for so long. `how` as in hvorder.py. True
        always: no answer is Nobody here, also to SILENCE, for nothing shows that the order has arrived."""
        self.kept = bool(how & self.orders.KEEP)  # first: Ctrl+C can come when the order is carried out already
        try:
            self.ask(self.orders.BYE, how)
        except self.orders.Refused as error:  # the session had ended by itself
            if 'ORDER ALONE' not in str(error):
                raise
        self.on = False
        self._listen(seconds, False)
        self.state.save()
        return True
