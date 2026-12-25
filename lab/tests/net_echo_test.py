"""lab/net_echo.py against an echo made here that loses, doubles, delays, changes or cuts packets, and once over a real
socket of this PC. The clock is made here too, but for the socket.
Run from the checkout root: python -B -m unittest lab.tests.net_echo_test
"""
import socket
import threading
import unittest

from lab import net_echo as e


class Clock:
    def __init__(self):
        self.now = 0.0

    def monotonic(self):
        self.now += 1e-6
        return self.now

    def sleep(self, seconds):
        self.now += seconds


class Port:
    """The other end. `change(n, data)` gives what comes back for the packet with the count n: a list."""

    def __init__(self, change=lambda n, data: [data]):
        self.change, self.count, self.waiting = change, 0, []

    def send(self, data):
        self.count += 1
        self.waiting += self.change(self.count, data)

    def receive(self):
        return self.waiting.pop(0) if self.waiting else None


def run(change=lambda n, data: [data], bursts=4):
    return e.run(Port(change), 5, bursts, Clock())


class NetEchoTest(unittest.TestCase):
    def test_every_size_comes_back(self):
        sizes = []
        code, seen = run(lambda n, data: sizes.append(len(data)) or [data])
        self.assertEqual((code, seen['answered'], seen['missing'], seen['wrong'], seen['late'], seen['burst lost']),
                         (0, 1473, [], 0, 0, 0))
        self.assertEqual(set(sizes), set(range(1473)))

    def test_packets_of_a_size_differ(self):
        for size in (1, 4, 1472):
            self.assertNotEqual(e.packet(1, size), e.packet(2, size))
            self.assertEqual(len(e.packet(7, size)), size)

    def test_a_lost_packet_is_sent_again(self):
        code, seen = run(lambda n, data: [] if n % 3 == 0 else [data], bursts=0)
        self.assertEqual((code, seen['missing']), (0, []))
        self.assertGreater(seen['tries'][2], 0)

    def test_a_loss_in_a_burst_is_counted_and_no_failure(self):
        code, seen = run(lambda n, data: [] if n > 1474 and n % 8 == 0 else [data])
        self.assertEqual((code, seen['burst lost'], seen['burst packets']), (0, 4, 32))

    def test_a_second_answer_is_late(self):
        code, seen = run(lambda n, data: [data, data], bursts=0)
        self.assertEqual((code, seen['wrong']), (0, 0))
        self.assertGreater(seen['late'], 1000)

    def test_a_size_that_never_comes(self):
        code, seen = run(lambda n, data: [] if len(data) == 1472 else [data], bursts=0)
        self.assertEqual((code, seen['missing'], seen['tries'][0]), (1, [1472], 1))

    def test_an_empty_packet_that_never_comes(self):
        code, seen = run(lambda n, data: [data] if data else [], bursts=0)
        self.assertEqual((code, seen['missing']), (1, [0]))

    def test_changed_packets(self):
        for change in (lambda data: data[:-1] + bytes([data[-1] ^ 1]), lambda data: data[:-1], lambda data: data + b'\0'):
            code, seen = run(lambda n, data: [change(data)] if len(data) == 100 else [data], bursts=0)
            self.assertEqual((code, seen['missing']), (1, [100]))
            self.assertEqual(seen['wrong'], e.TRIES)

    def test_nobody_answers(self):
        self.assertEqual(run(lambda n, data: [])[0], 2)

    def test_over_a_socket(self):
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as other, socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as third:
            other.bind(('127.0.0.1', 0))
            other.settimeout(10)
            cable = e.Cable(other.getsockname(), ('127.0.0.1', 0))
            try:
                def answer():
                    for _ in range(2):
                        data, sender = other.recvfrom(65536)
                        third.sendto(b'somebody else', sender)
                        other.sendto(data, sender)
                thread = threading.Thread(target=answer)
                thread.start()
                echo = e.Echo(cable)
                for size in (0, 1472):
                    self.assertFalse(echo.wait([echo.send(size)], 10))
                thread.join()
                self.assertEqual((echo.wrong, echo.late), ([], 0))
            finally:
                cable.close()


if __name__ == '__main__':
    unittest.main()
