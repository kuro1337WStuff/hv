"""Host-only execution of the interrupt-shadow guest of the event fixture
(Unicorn 2.1.4).

Runs the second blob of firmware/event_guest.asm (EfStiStart, EF_MODE_STI)
in the memory image and start state firmware/event_fixture.h builds for it.
The CPU model, the guest's own tables and the board model are those of
lab/tests/event_fixture_replay.py; this file adds what the blob needs:

- a fetch that crosses a page boundary counts as a fetch from both pages, so
  the second page turns read+execute at that instruction (the board:
  stock_lazy_exec_page on the nested page fault of the second page);
- the interrupt shadow of STI: the instruction after an STI. A first fetch
  from a page, or a store to a read+execute page, by that instruction is
  recorded as a nested page fault taken in the shadow;
- a read of the xAPIC version register.

It checks the guest's logic: its serial lines, that exactly the crossing
instructions of STI-WRITE and STI-READ and the store of STI-STORE meet a
page fault in the shadow, that every crossing is the first fetch from its
second page, the order of the xAPIC accesses, and that the guest's verdict
fails when the model does not execute a crossing instruction, loses the
store, reads another version, or takes an interrupt inside the shadow.
With the fault 'refuse-shadow' the model is a board whose lazy page owners
refuse a fault taken in an interrupt shadow: the run then ends at STI-WRITE
with the board's stop, after PLAIN has passed.
It cannot show what a processor or an outer hypervisor saves in VMCB 068h
or reports in EXITINFO1 and EXITINFO2 for these faults; that is what the
fixture image is booted for.

Input: the image written by the host control built with the assembled guest
(see lab/tests/stock_lazy_shadow_test.c):
    stock_lazy_shadow_test.exe --image build\\event_fixture_sti.img
    python lab/tests/event_fixture_sti_replay.py -v [build\\event_fixture_sti.img]
"""
from pathlib import Path
import os
import sys
import tempfile
import unittest

from unicorn import x86_const as x

sys.path.insert(0, str(Path(__file__).resolve().parent))
import event_fixture_replay as base  # noqa: E402

PAGE = base.PAGE
RW, RX, RWX = base.RW, base.RX, base.RWX
IMAGE = base.ROOT / 'build' / 'event_fixture_sti.img'
MODE_STI = 3
STUB_AT = 0xFF2
CROSS_AT = 0xFFB
STORE_PAGE = 6
STORE_AT = 0x800
VERSION = 0x00050014  # stock_xapic.h, register 30h
CASES = ('PLAIN', 'STI-WRITE', 'STI-READ', 'STI-STORE', 'MMIO-WRITE', 'MMIO-READ')
# Trap page each crossing instruction starts on.
CROSSING = {'PLAIN': 0, 'STI-WRITE': 1, 'STI-READ': 2, 'MMIO-WRITE': 3, 'MMIO-READ': 4}


class StiBoard(base.Board):
    """One run of the interrupt-shadow guest. `faults` selects a different
    board or a model defect: 'refuse-shadow' (the board stops at the first
    nested page fault taken in an interrupt shadow), 'drop:<case>' (the
    crossing instruction of that case, or the store of STI-STORE, does not
    execute), 'version:<hex>' (the xAPIC version register reads that value),
    'irq:<case>' (vector 42h is delivered at the crossing instruction of that
    case, inside its shadow)."""

    def __init__(self, image, mode=MODE_STI, faults=(), trap_pages=None):
        self.fetched = []        # (rip, page): first fetch from a page
        self.shadow_faults = []  # (kind, rip, page): page fault taken in the shadow
        self.apic_log = []       # ('r', offset) / ('w', offset, value)
        self.previous = b''      # the instruction executed before the current one
        self.in_shadow = False   # the current instruction follows an STI
        # The image starts with the start state as quadwords, then whole
        # pages. The base model may read more start-state fields than the
        # writer of this image knew; this guest uses none of them, so the
        # header is brought to the base model's length with zeros.
        data = Path(image).read_bytes()
        header, want = len(data) % PAGE, len(base.STATE) * 8
        data = data[:min(header, want)] + bytes(max(0, want - header)) + data[header:]
        handle, name = tempfile.mkstemp(suffix='.img')
        try:
            with os.fdopen(handle, 'wb') as out:
                out.write(data)
            super().__init__(name, mode, faults)
        finally:
            os.unlink(name)
        if trap_pages is not None:
            self.m.reg_write(x.UC_X86_REG_RDI, trap_pages)
        self.trap = self.cpu['rsi']

    def site(self, case):
        """Address of the instruction a fault flag names for `case`."""
        if case == 'STI-STORE':
            return self.store_site()
        return self.trap + CROSSING[case] * PAGE + CROSS_AT

    def store_site(self):
        """The store of STI-STORE: MOV [R14+6800h],EAX between STI and CLI."""
        code = self.cpu['rip']
        blob = bytes(self.m.mem_read(code, PAGE))
        at = blob.index(b'\xfb\x41\x89\x86\x00\x68\x00\x00\xfa')
        return code + at + 1

    # ---- nested page rights ----
    def refuse(self, kind, rip, page):
        self.shadow_faults.append((kind, rip, page))
        if 'refuse-shadow' in self.faults:
            self.pending = ('npf-stop',)
            self.m.emu_stop()
            return True
        return False

    def on_code(self, m, address, size, user):
        self.in_shadow = self.previous == b'\xfb'
        self.previous = bytes(m.mem_read(address, size))
        for case in CASES:
            if address != self.site(case):
                continue
            if 'drop:' + case in self.faults:
                self.pending = ('skip', size)
                m.emu_stop()
                return
            if 'irq:' + case in self.faults and ('irq', case) not in self.apic_log:
                self.apic_log.append(('irq', case))
                self.pending = ('irq',)
                m.emu_stop()
                return
        # Every page the instruction's bytes lie on, lowest first.
        for page in sorted({address & ~(PAGE - 1), (address + size - 1) & ~(PAGE - 1)}):
            if self.rights[page] == RW:
                if self.in_shadow and self.refuse('fetch', address, page):
                    return
                self.rights[page] = RX
                self.fetched.append((address, page))
        super().on_code(m, address, size, user)

    def on_write(self, m, access, address, size, value, user):
        page = address & ~(PAGE - 1)
        if self.rights[page] != RX:
            return
        rip = m.reg_read(x.UC_X86_REG_RIP)
        if self.in_shadow:
            self.refuse('store', rip, page)
        else:
            self.stray_writes.append((rip, address))
        self.rights[page] = RWX

    # ---- devices ----
    def apic_read(self, m, offset, size, user):
        self.apic_log.append(('r', offset))
        if offset != 0x30 or size != 4:
            raise base.Stop('xAPIC read %x' % offset)
        for fault in self.faults:
            if fault.startswith('version:'):
                return int(fault[8:], 16)
        return VERSION

    def apic_write(self, m, offset, size, value, user):
        self.apic_log.append(('w', offset, value))
        super().apic_write(m, offset, size, value, user)

    def step(self):
        pending = self.pending
        if pending and pending[0] == 'npf-stop':
            self.pending = None
            self.stop = 'NESTED PAGE FAULT'
            return False
        if pending and pending[0] == 'skip':
            self.pending = None
            self.reg(x.UC_X86_REG_RIP, self.reg(x.UC_X86_REG_RIP) + pending[1])
            return True
        if pending and pending[0] == 'irq':
            self.pending = None
            self.deliver(0x42, 'intr', self.reg(x.UC_X86_REG_RIP))
            return True
        return super().step()


class EventFixtureStiReplay(unittest.TestCase):
    def run_board(self, **kw):
        return StiBoard(IMAGE, **kw).run()

    def assert_halted(self, b):
        self.assertEqual(b.stop, 'GUEST HLT')
        self.assertFalse(b.reg(x.UC_X86_REG_EFLAGS) & 0x200)
        self.assertTrue(b.apic['lvt'] & 0x10000 and b.tpr == 0xF0)

    def test_every_case_passes(self):
        b = self.run_board()
        lines = b.lines()
        trap, code = b.trap, b.cpu['rip']
        store = b.store_site()
        self.assertEqual(lines, [
            'EVENT:FIXTURE:STI:SITES:FIRST=%016X:STORE=%016X' % (trap + CROSS_AT, store),
            'EVENT:FIXTURE:STI:OK:CASE=PLAIN',
            'EVENT:FIXTURE:STI:OK:CASE=STI-WRITE',
            'EVENT:FIXTURE:STI:OK:CASE=STI-READ',
            'EVENT:FIXTURE:STI:OK:CASE=STI-STORE',
            'EVENT:FIXTURE:STI:OK:CASE=MMIO-WRITE',
            'EVENT:FIXTURE:STI:OK:CASE=MMIO-READ',
            'EVENT:FIXTURE:STI:PASS', ''])
        page = lambda n: trap + n * PAGE
        # First fetches, in order: the blob; the first stub's own page; then
        # one crossing per case, each with its RIP five bytes before the end
        # of one page and the fetch from the next; the RET of trap page 6
        # between the STI cases and the MMIO cases.
        self.assertEqual(b.fetched, [
            (code, code),
            (page(0) + STUB_AT, page(0)),
            (page(0) + CROSS_AT, page(1)),
            (page(1) + CROSS_AT, page(2)),
            (page(2) + CROSS_AT, page(3)),
            (page(STORE_PAGE), page(STORE_PAGE)),
            (page(3) + CROSS_AT, page(4)),
            (page(4) + CROSS_AT, page(5))])
        # Exactly three of the guest's page faults are taken in the shadow.
        self.assertEqual(b.shadow_faults, [
            ('fetch', page(1) + CROSS_AT, page(2)),
            ('fetch', page(2) + CROSS_AT, page(3)),
            ('store', store, page(STORE_PAGE))])
        # The xAPIC accesses before the two STIs, the two crossing ones, and
        # the mask of the final halt.
        self.assertEqual(b.apic_log, [('w', 0xB0, 0), ('r', 0x30), ('w', 0xB0, 0), ('r', 0x30), ('w', 0x320, 0x10000)])
        # The copy of the stubs met no read+execute page, no event was
        # delivered, and the store arrived.
        self.assertEqual((b.stray_writes, b.delivered, b.interrupted), ([], [], []))
        self.assertEqual(bytes(b.m.mem_read(page(STORE_PAGE) + STORE_AT, 4)), bytes.fromhex('f4f3f2f1'))
        self.assertEqual(b.rights[code], RX)
        self.assertEqual([b.rights[page(n)] for n in range(7)], [RX] * 6 + [RWX])
        self.assert_halted(b)

    def test_stub_layout_in_the_trap_pages(self):
        b = self.run_board()
        for n, case in enumerate(('PLAIN', 'STI-WRITE', 'STI-READ', 'MMIO-WRITE', 'MMIO-READ')):
            at = b.trap + n * PAGE
            stub = bytes(b.m.mem_read(at + STUB_AT, 21))
            sti = case.startswith('STI')
            self.assertEqual(stub[8:9], b'\xfb' if sti else b'\x90', case)
            self.assertEqual(stub[20:], b'\xc3', case)
            if case.startswith('MMIO'):
                # the xAPIC access is the crossing instruction: five bytes on
                # this page, its last on the next
                self.assertIn(stub[9:15], (bytes.fromhex('8983b0000000'), bytes.fromhex('8b8b30000000')), case)
                self.assertEqual(stub[:9], bytes.fromhex('660f1f440000669090'), case)
            else:
                self.assertEqual(stub[9:11], b'\x48\xb8', case)  # MOV RAX, imm64: ten bytes from FFBh
                self.assertEqual(stub[19:20], b'\xfa' if sti else b'\x90', case)

    def test_board_that_refuses_a_fault_in_the_shadow_stops_at_sti_write(self):
        b = self.run_board(faults=['refuse-shadow'])
        lines = b.lines()
        self.assertEqual(lines[1:], ['EVENT:FIXTURE:STI:OK:CASE=PLAIN', ''])
        self.assertEqual(b.stop, 'NESTED PAGE FAULT')
        # The stop: RIP five bytes before the end of trap page 1, the fault on
        # page 2, behind the retired EOI store, with IF set by the STI.
        self.assertEqual(b.shadow_faults, [('fetch', b.trap + PAGE + CROSS_AT, b.trap + 2 * PAGE)])
        self.assertEqual(b.reg(x.UC_X86_REG_RIP), b.trap + PAGE + CROSS_AT)
        self.assertEqual(b.apic_log, [('w', 0xB0, 0)])
        self.assertEqual(b.reg(x.UC_X86_REG_EFLAGS) & 0xFFF, 0x246)
        self.assertEqual((b.reg(x.UC_X86_REG_RAX), b.reg(x.UC_X86_REG_RCX)), (0, 0))
        self.assertEqual(b.rights[b.trap + 2 * PAGE], RW)

    def test_crossing_instruction_not_executed_fails_its_case(self):
        want = {'PLAIN': 0xA1A2A3A4A5A6A7A8, 'STI-WRITE': 0xB1B2B3B4B5B6B7B8, 'STI-READ': 0xC1C2C3C4C5C6C7C8}
        for case, rax in want.items():
            lines = self.run_board(faults=['drop:' + case]).lines()
            bad = [l for l in lines if ':FAIL:CASE=' in l]
            self.assertEqual(len(bad), 1, lines)
            self.assertTrue(bad[0].startswith(
                'EVENT:FIXTURE:STI:FAIL:CASE=%s:RAX=0000000000000000:WANT=%016X:RCX=' % (case, rax)), bad[0])
            self.assertEqual(lines[-2:], ['EVENT:FIXTURE:STI:FAIL', ''])
            self.assertEqual(len([l for l in lines if ':OK:CASE=' in l]), 5, lines)

    def test_crossing_read_not_executed_fails_its_case(self):
        lines = self.run_board(faults=['drop:MMIO-READ']).lines()
        self.assertIn('EVENT:FIXTURE:STI:FAIL:CASE=MMIO-READ:RAX=00000000E1E2E3E4:WANT=00000000E1E2E3E4'
                      ':RCX=0000000000000000:WANT=0000000000050014', lines)
        self.assertEqual(lines[-2:], ['EVENT:FIXTURE:STI:FAIL', ''])

    def test_lost_store_fails_its_case(self):
        b = self.run_board(faults=['drop:STI-STORE'])
        lines = b.lines()
        self.assertIn('EVENT:FIXTURE:STI:FAIL:CASE=STI-STORE:RAX=0000000000000000:WANT=00000000F1F2F3F4'
                      ':RCX=0000000000000000:WANT=0000000000000000', lines)
        self.assertEqual(lines[-2:], ['EVENT:FIXTURE:STI:FAIL', ''])
        self.assertEqual([f for f in b.shadow_faults if f[0] == 'store'], [])

    def test_another_version_fails_both_read_cases(self):
        lines = self.run_board(faults=['version:50015']).lines()
        self.assertIn('EVENT:FIXTURE:STI:FAIL:CASE=STI-READ:RAX=C1C2C3C4C5C6C7C8:WANT=C1C2C3C4C5C6C7C8'
                      ':RCX=0000000000050015:WANT=0000000000050014', lines)
        self.assertIn('EVENT:FIXTURE:STI:FAIL:CASE=MMIO-READ:RAX=00000000E1E2E3E4:WANT=00000000E1E2E3E4'
                      ':RCX=0000000000050015:WANT=0000000000050014', lines)
        self.assertEqual(len([l for l in lines if ':OK:CASE=' in l]), 4, lines)
        self.assertEqual(lines[-2:], ['EVENT:FIXTURE:STI:FAIL', ''])

    def test_interrupt_taken_in_the_shadow_is_reported_and_ends_the_run(self):
        for case in ('STI-WRITE', 'STI-READ'):
            b = self.run_board(faults=['irq:' + case])
            lines = b.lines()
            site = b.site(case)
            self.assertEqual(lines[-2:], [
                'EVENT:FIXTURE:STI:FAIL:TRAP:S0=%016X:S1=0000000000000008:S2=0000000000000246' % site, ''])
            self.assertNotIn('EVENT:FIXTURE:STI:PASS', lines)
            self.assertNotIn('EVENT:FIXTURE:STI:OK:CASE=' + case, lines)
            self.assertEqual(b.delivered, [0x42])
            self.assertEqual(b.stop, 'GUEST HLT')

    def test_wrong_mode_or_too_few_trap_pages_is_refused_by_the_guest(self):
        for kw in ({'mode': 1}, {'mode': 2}, {'trap_pages': 6}):
            b = self.run_board(**kw)
            self.assertEqual(b.lines(), ['EVENT:FIXTURE:STI:FAIL:ENTRY', ''])
            self.assertEqual((b.fetched, b.shadow_faults), ([(b.cpu['rip'], b.cpu['rip'])], []))
            self.assert_halted(b)


if __name__ == '__main__':
    if len(sys.argv) > 1 and not sys.argv[-1].startswith('-'):
        IMAGE = Path(sys.argv.pop())
    unittest.main()
