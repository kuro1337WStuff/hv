"""The PC's side of the program for the network port alone (firmware/ip_net_echo.c): sends numbered packets of every size
that fits into one frame, and checks that each comes back as it was sent.

usage: python -B lab/net_echo.py [--wait SECONDS] [--bursts N]

This PC's port at the other end of the cable needs the address HERE; the program answers at THERE. Both are fixed there.
First one packet is repeated until an answer comes, for --wait seconds. Then every size from 0 to MOST goes alone, up to
TRIES times. Then N bursts go without waiting in between; a packet lost there is counted and is no failure, for the
card's ring is short.
Exit: 0 every size came back as it was sent and nothing else came; 1 not so; 2 nobody answered.
"""
import argparse
import collections
import hashlib
import json
import pathlib
import struct
import sys
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import hvlink  # noqa: E402

THERE, HERE = ('192.168.152.2', 51000), ('192.168.152.1', 51001)
MOST = 1472    # IpUdpMost of ip_udp.h
TRIES = 5
ANSWER = 0.2   # seconds for one answer
BURST = 8      # packets; the card's ring holds 15 frames


class Cable(hvlink.Udp):
    """An empty packet counts here. In hvlink.Udp b'' stands for one of somebody else."""

    def receive(self):
        try:
            data, sender = self.socket.recvfrom(65536)
        except (BlockingIOError, ConnectionResetError):  # Windows: the second, if nobody was there for a packet before
            return None
        return data if sender == self.hypervisor else None


def packet(number, size):
    """The number, its low byte first so that short packets differ too, and bytes that depend on it."""
    head = struct.pack('<I', number)
    return (head + hashlib.sha256(head).digest() * (size // 32 + 1))[:size]


class Echo:
    def __init__(self, link, clock=time):
        self.link, self.clock = link, clock
        self.number, self.sent = 0, set()
        self.late, self.wrong = 0, []

    def send(self, size):
        self.number += 1
        data = packet(self.number, size)
        self.sent.add(data)
        self.link.send(data)
        return data

    def wait(self, data, seconds):
        """Until every packet of `data`, a Counter, has come back. @return those that have not"""
        missing, end = collections.Counter(data), self.clock.monotonic() + seconds
        while missing and self.clock.monotonic() < end:
            came = self.link.receive()
            if came is None:
                self.clock.sleep(0.0005)
            elif missing[came]:
                missing -= collections.Counter([came])
            elif came in self.sent:
                self.late += 1  # the answer to an earlier try, or a second one
            else:
                self.wrong.append(came[:16].hex() + f' {len(came)} bytes')
        return missing

    def one(self, size):
        """@return the try that was answered, 0 for none"""
        data = self.send(size)
        for n in range(1, TRIES + 1):
            if not self.wait([data], ANSWER):
                return n
            if n < TRIES:
                self.link.send(data)
        return 0


def run(link, wait, bursts, clock=time):
    """@return (exit code, what was seen)"""
    echo, end = Echo(link, clock), clock.monotonic() + wait
    while not echo.one(64):
        if clock.monotonic() >= end:
            return 2, {'answered': 0, 'wrong': echo.wrong[:8]}
    tries, missing = collections.Counter(), []
    for size in range(MOST + 1):
        n = echo.one(size)
        tries[n] += 1
        if not n:
            missing.append(size)
    lost = 0
    for n in range(bursts):
        lost += sum(echo.wait([echo.send(MOST - i * n % 64) for i in range(BURST)], 2 * ANSWER).values())
    seen = {'answered': MOST + 1 - len(missing), 'missing': missing, 'tries': dict(sorted(tries.items())),
            'late': echo.late, 'wrong': len(echo.wrong), 'first wrong': echo.wrong[:8],
            'burst packets': bursts * BURST, 'burst lost': lost}
    return (1 if missing or echo.wrong else 0), seen


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('--wait', type=float, default=60, help='seconds until the first answer (default: 60)')
    parser.add_argument('--bursts', type=int, default=50, help=f'of {BURST} packets each (default: 50)')
    args = parser.parse_args()
    link = Cable(THERE, HERE)
    try:
        code, seen = run(link, args.wait, args.bursts)
    finally:
        link.close()
    print(json.dumps(seen))
    print('NET ECHO', {0: 'good', 1: 'NOT AS SENT', 2: 'NO ANSWER'}[code])
    return code


if __name__ == '__main__':
    sys.exit(main())
