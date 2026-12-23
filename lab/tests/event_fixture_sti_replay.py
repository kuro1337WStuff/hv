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
- delivery of the pending xAPIC timer vector at the first instruction
  boundary with IF = 1 that is not inside the shadow (the base model
  delivers it at a HLT only);
- reads of the xAPIC version register and of the IRR word of the timer
  vector.

It checks the guest's logic: its serial lines, that exactly the crossing
instructions of STI-WRITE, STI-READ and STI-IRQ and the store of STI-STORE
meet a page fault in the shadow, that every crossing is the first fetch
from its second page, that the vector of STI-IRQ is delivered once with the
address after the crossing instruction, the order of the xAPIC accesses,
and that the guest's verdict fails when the model does not execute a
crossing instruction, loses the store, reads another version, takes a stray
vector inside the shadow, delivers the timer vector inside the shadow,
loses it or never makes it pending.
The three STEP cases use the base model's single-step trap: a first fetch, a
store to a read+execute page and the push of the #DB frame onto one, each with
RFLAGS.TF set. With the fault 'refuse-step' the model is a board whose owners
refuse such a fault: the run ends at STEP-FETCH, after MMIO-READ has passed.
With the fault 'refuse-shadow' the model is a board whose lazy page owners
refuse a fault taken in an interrupt shadow: the run then ends at STI-WRITE
with the board's stop, after PLAIN has passed.
It cannot show what a processor or an outer hypervisor saves in VMCB 068h
or reports in EXITINFO1 and EXITINFO2 for these faults, nor when it takes a
virtual interrupt; that is what the fixture image is booted for.

Input: the image written by the host control built with the assembled guest
(see lab/tests/stock_lazy_shadow_test.c):
    stock_lazy_shadow_test.exe --image build\\event_fixture_sti.img
    python lab/tests/event_fixture_sti_replay.py -v [build\\event_fixture_sti.img]
"""
from pathlib import Path
import struct
import sys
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
AFTER_AT = 0x1005  # the byte after a crossing MOV RAX,imm64, from its page
STORE_AT = 0x800   # STI-STORE stores here on the first trap page
VERSION = 0x00050014  # stock_xapic.h, register 30h
TIMER = 0x42
STRAY = 0x51       # a vector the guest has no handler for
WAIT_LIMIT = 100000  # event_guest.asm EFS_WAIT_LIMIT
TF = 0x100
DR6_STEP = 0xFFFF4FF0
CASES = ('PLAIN', 'STI-WRITE', 'STI-READ', 'STI-STORE', 'STI-IRQ', 'MMIO-WRITE', 'MMIO-READ',
         'STEP-FETCH', 'STEP-STORE', 'STEP-PUSH')
# Trap page each crossing instruction starts on.
CROSSING = {'PLAIN': 0, 'STI-WRITE': 1, 'STI-READ': 2, 'STI-IRQ': 3, 'MMIO-WRITE': 4, 'MMIO-READ': 5}
STORE_INSN = b'\xfb\x41\x89\x86\x00\x08\x00\x00\xfa'  # STI; MOV [R14+800h],EAX; CLI


class StiBoard(base.Board):
    """One run of the interrupt-shadow guest. `faults` selects a different
    board or a model defect: 'refuse-shadow' (the board stops at the first
    nested page fault taken in an interrupt shadow), 'drop:<case>' (the
    crossing instruction of that case, or the store of STI-STORE, does not
    execute), 'version:<hex>' (the xAPIC version register reads that value),
    'irq:<case>' (a stray vector is delivered at the crossing instruction of
    that case, inside its shadow), 'drop-shadow' (the shadow does not hold a
    pending vector back: the timer vector is delivered before the
    instruction after the STI), 'lose:42' (the timer vector is dropped),
    'no-timer' (the one-shot never expires), 'refuse-step' (the board stops at
    the first nested page fault taken with RFLAGS.TF set). `wait_limit` replaces the
    number of IRR reads the guest makes before it gives up."""

    def __init__(self, image, mode=MODE_STI, faults=(), trap_pages=None, wait_limit=None):
        self.fetched = []        # (rip, page): first fetch from a page
        self.shadow_faults = []  # (kind, rip, page): page fault taken in the shadow
        self.step_faults = []    # (kind, rip, page): page fault taken with RFLAGS.TF set
        self.apic_log = []       # ('r', offset) / ('w', offset, value)
        self.previous = b''      # the instruction executed before the current one
        self.in_shadow = False   # the current instruction follows an STI
        self.strayed = set()     # cases whose stray vector was delivered
        super().__init__(image, mode, faults)
        if trap_pages is not None:
            self.m.reg_write(x.UC_X86_REG_RDI, trap_pages)
        self.trap = self.cpu['rsi']
        code = self.cpu['rip']
        blob = bytes(self.m.mem_read(code, PAGE))
        self.store = code + blob.index(STORE_INSN) + 1
        self.sites = {self.trap + page * PAGE + CROSS_AT: case for case, page in CROSSING.items()}
        self.sites[self.store] = 'STI-STORE'
        if wait_limit is not None:
            at = blob.index(b'\x41\xb8' + struct.pack('<I', WAIT_LIMIT))  # MOV R8D, EFS_WAIT_LIMIT
            self.m.mem_write(code + at + 2, struct.pack('<I', wait_limit))

    def site(self, case):
        """Address of the crossing instruction of `case`, or of the store."""
        return next(address for address, name in self.sites.items() if name == case)

    # ---- nested page rights ----
    def refuse(self, kind, rip, page):
        self.shadow_faults.append((kind, rip, page))
        if 'refuse-shadow' in self.faults:
            self.pending = ('npf-stop',)
            self.m.emu_stop()
            return True
        return False

    def stepped(self, kind, rip, page):
        """Record a page fault with TF set; True if the board refuses it."""
        if not self.m.reg_read(x.UC_X86_REG_EFLAGS) & TF:
            return False
        self.step_faults.append((kind, rip, page))
        if 'refuse-step' in self.faults:
            self.pending = ('npf-stop',)
            self.m.emu_stop()
            return True
        return False

    def on_code(self, m, address, size, user):
        self.in_shadow = self.previous == b'\xfb'
        self.previous = bytes(m.mem_read(address, size))
        case = self.sites.get(address)
        if case and 'drop:' + case in self.faults:
            self.pending = ('skip', size)
            m.emu_stop()
            return
        if case and 'irq:' + case in self.faults and case not in self.strayed:
            self.strayed.add(case)
            self.pending = ('stray',)
            m.emu_stop()
            return
        # Every page the instruction's bytes lie on, lowest first.
        for page in sorted({address & ~(PAGE - 1), (address + size - 1) & ~(PAGE - 1)}):
            if self.rights[page] == RW:
                if self.in_shadow and self.refuse('fetch', address, page):
                    return
                if self.stepped('fetch', address, page):
                    return
                self.rights[page] = RX
                self.fetched.append((address, page))
        # The pending timer vector, at this boundary: after the fetch fault
        # of the instruction, before it executes.
        if self.timer_vector() is not None and m.reg_read(x.UC_X86_REG_EFLAGS) & 0x200 and \
                (not self.in_shadow or 'drop-shadow' in self.faults):
            self.pending = ('timer',)
            m.emu_stop()
            return
        super().on_code(m, address, size, user)

    def on_write(self, m, access, address, size, value, user):
        page = address & ~(PAGE - 1)
        if self.rights[page] != RX:
            return
        rip = m.reg_read(x.UC_X86_REG_RIP)
        if self.in_shadow:
            self.refuse('store', rip, page)
        elif not m.reg_read(x.UC_X86_REG_EFLAGS) & TF:
            self.stray_writes.append((rip, address))
        elif self.stepped('store', rip, page):
            return
        self.rights[page] = RWX

    # ---- devices ----
    def apic_read(self, m, offset, size, user):
        self.apic_log.append(('r', offset))
        if size != 4 or offset not in (0x30, 0x220):
            raise base.Stop('xAPIC read %x' % offset)
        if offset == 0x220:  # IRR of vectors 40h..5Fh
            vector = self.timer_vector()
            return 1 << (vector & 31) if vector is not None and vector >> 5 == 2 else 0
        for fault in self.faults:
            if fault.startswith('version:'):
                return int(fault[8:], 16)
        return VERSION

    def apic_write(self, m, offset, size, value, user):
        self.apic_log.append(('w', offset, value))
        super().apic_write(m, offset, size, value, user)
        if offset == 0x380 and 'no-timer' in self.faults:
            self.apic['armed'] = False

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
        if pending and pending[0] == 'stray':
            self.pending = None
            self.deliver(STRAY, 'exception', self.reg(x.UC_X86_REG_RIP))
            return True
        if pending and pending[0] == 'timer':
            self.pending = None
            vector = self.timer_vector()
            if 'lose:%x' % vector in self.faults:
                self.apic['armed'] = False
            else:
                self.deliver(vector, 'intr', self.reg(x.UC_X86_REG_RIP))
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
        self.assertEqual(lines, [
            'EVENT:FIXTURE:STI:SITES:FIRST=%016X:STORE=%016X' % (trap + CROSS_AT, b.store),
            'EVENT:FIXTURE:STI:OK:CASE=PLAIN',
            'EVENT:FIXTURE:STI:OK:CASE=STI-WRITE',
            'EVENT:FIXTURE:STI:OK:CASE=STI-READ',
            'EVENT:FIXTURE:STI:OK:CASE=STI-STORE',
            'EVENT:FIXTURE:STI:OK:CASE=STI-IRQ',
            'EVENT:FIXTURE:STI:OK:CASE=MMIO-WRITE',
            'EVENT:FIXTURE:STI:OK:CASE=MMIO-READ',
            'EVENT:FIXTURE:STI:OK:CASE=STEP-FETCH',
            'EVENT:FIXTURE:STI:OK:CASE=STEP-STORE',
            'EVENT:FIXTURE:STI:OK:CASE=STEP-PUSH',
            'EVENT:FIXTURE:STI:PASS', ''])
        page = lambda n: trap + n * PAGE
        # First fetches, in order: the blob; the first stub's own page; then
        # one crossing per stub, each with its RIP five bytes before the end
        # of one page and the fetch from the next.
        self.assertEqual(b.fetched, [(code, code), (page(0) + STUB_AT, page(0))] +
                         [(page(n) + CROSS_AT, page(n + 1)) for n in range(6)] +
                         [(page(7), page(7)), (page(8), page(8))])
        # The first fetch from page 7 and the store to it are single-stepped;
        # the call that arms page 8 is not.
        self.assertEqual([(kind, at) for kind, _, at in b.step_faults], [('fetch', page(7)), ('store', page(7))])
        # Exactly four of the guest's page faults are taken in the shadow.
        self.assertEqual(b.shadow_faults, [
            ('fetch', page(1) + CROSS_AT, page(2)),
            ('fetch', page(2) + CROSS_AT, page(3)),
            ('store', b.store, page(0)),
            ('fetch', page(3) + CROSS_AT, page(4))])
        # The timer vector: once, on the writable boot stack. The guest's OK
        # line says its return RIP was the CLI after the crossing MOV of
        # STI-IRQ; test_timer_vector_delivered_inside_the_shadow_fails_sti_irq
        # shows the line fails for the other RIP.
        # Then the three single steps; only the frame of the last one meets a
        # read+execute page.
        self.assertEqual(b.delivered, [TIMER, 1, 1, 1])
        self.assertEqual([(kind, vector, at) for kind, vector, _, at in b.interrupted], [('exception', 1, page(8))])
        self.assertEqual(bytes(b.m.mem_read(page(3) + AFTER_AT, 2)), b'\xfa\xc3')
        # The xAPIC accesses: before the two STIs; the one-shot, one read of
        # IRR and the handler's EOI; the two crossing ones; the final mask.
        self.assertEqual(b.apic_log, [
            ('w', 0xB0, 0), ('r', 0x30),
            ('w', 0xF0, 0x1FF), ('w', 0x3E0, 0xB), ('w', 0x320, TIMER), ('w', 0x380, 100000), ('r', 0x220), ('w', 0xB0, 0),
            ('w', 0xB0, 0), ('r', 0x30), ('w', 0x320, 0x10000)])
        # The copy of the stubs met no read+execute page and the store arrived.
        self.assertEqual(b.stray_writes, [])
        self.assertEqual(bytes(b.m.mem_read(page(0) + STORE_AT, 4)), bytes.fromhex('f4f3f2f1'))
        self.assertEqual(b.rights[code], RX)
        self.assertEqual([b.rights[page(n)] for n in range(9)], [RWX] + [RX] * 6 + [RWX] * 2)
        self.assert_halted(b)

    def test_stub_layout_in_the_trap_pages(self):
        b = self.run_board()
        for case, n in CROSSING.items():
            stub = bytes(b.m.mem_read(b.trap + n * PAGE + STUB_AT, 21))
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

    def test_board_that_refuses_a_stepped_fault_stops_at_step_fetch(self):
        b = self.run_board(faults=['refuse-step'])
        self.assertEqual(b.lines()[-2:], ['EVENT:FIXTURE:STI:OK:CASE=MMIO-READ', ''])
        self.assertEqual(b.stop, 'NESTED PAGE FAULT')
        page = b.trap + 7 * PAGE
        self.assertEqual(b.step_faults, [('fetch', page, page)])
        self.assertEqual((b.reg(x.UC_X86_REG_RIP), b.rights[page]), (page, RW))
        self.assertTrue(b.reg(x.UC_X86_REG_EFLAGS) & TF)

    def test_step_trap_lost_doubled_early_or_with_another_dr6_fails_the_cases(self):
        for fault, count in (('lose:1', 0), ('twice:1', 2), ('step-b0', 1)):
            lines = self.run_board(faults=[fault]).lines()
            bad = [l for l in lines if ':FAIL:CASE=STEP-' in l]
            self.assertTrue(bad, (fault, lines))
            self.assertIn(':COUNT=%016X:' % count, bad[0])
            self.assertEqual(lines[-2:], ['EVENT:FIXTURE:STI:FAIL', ''])
            self.assertEqual(len([l for l in lines if ':OK:CASE=' in l and 'STEP' not in l]), 7, lines)
        # 'step-early' moves the pushed RIP back by one byte. Behind the RET of
        # STEP-FETCH that is the last byte of the guest's IRETQ, which this
        # model does not run: the run ends there, before any STEP line.
        b = StiBoard(IMAGE, faults=['step-early'])
        self.assertRaises(base.Stop, b.run)
        self.assertEqual(b.delivered, [TIMER, 1])
        self.assertFalse([l for l in b.lines() if 'STEP' in l or l.endswith('PASS')])

    def test_timer_vector_delivered_inside_the_shadow_fails_sti_irq(self):
        # What a lost shadow looks like to the guest: the vector arrives at
        # the crossing MOV, ten bytes before the address it must arrive at.
        b = self.run_board(faults=['drop-shadow'])
        lines = b.lines()
        site = b.site('STI-IRQ')
        self.assertIn('EVENT:FIXTURE:STI:FAIL:CASE=STI-IRQ:COUNT=0000000000000001:RIP=%016X:WANT=%016X'
                      ':RAX=9192939495969798:WANT=9192939495969798' % (site, site + 10), lines)
        self.assertEqual(site + 10, b.trap + 3 * PAGE + AFTER_AT)
        self.assertEqual(len([l for l in lines if ':OK:CASE=' in l]), len(CASES) - 1, lines)
        self.assertEqual(lines[-2:], ['EVENT:FIXTURE:STI:FAIL', ''])
        # the fetch fault of the MOV was still taken in the shadow, before the vector
        self.assertIn(('fetch', site, b.trap + 4 * PAGE), b.shadow_faults)
        self.assertEqual(b.delivered[0], TIMER)

    def test_lost_timer_vector_fails_sti_irq(self):
        b = self.run_board(faults=['lose:%x' % TIMER])
        lines = b.lines()
        want = b.trap + 3 * PAGE + AFTER_AT
        self.assertIn('EVENT:FIXTURE:STI:FAIL:CASE=STI-IRQ:COUNT=0000000000000000:RIP=0000000000000000:WANT=%016X'
                      ':RAX=9192939495969798:WANT=9192939495969798' % want, lines)
        self.assertEqual(lines[-2:], ['EVENT:FIXTURE:STI:FAIL', ''])
        self.assertNotIn(TIMER, b.delivered)

    def test_timer_that_never_expires_fails_sti_irq_without_running_its_stub(self):
        b = self.run_board(faults=['no-timer'], wait_limit=3)
        lines = b.lines()
        self.assertIn('EVENT:FIXTURE:STI:FAIL:CASE=STI-IRQ:NO-VECTOR', lines)
        self.assertEqual(lines[-2:], ['EVENT:FIXTURE:STI:FAIL', ''])
        self.assertEqual(b.apic_log.count(('r', 0x220)), 3)
        self.assertNotIn(b.site('STI-IRQ'), [rip for rip, _ in b.fetched])
        # the stubs after it still run, on their own pages
        self.assertIn('EVENT:FIXTURE:STI:OK:CASE=MMIO-WRITE', lines)
        self.assertIn('EVENT:FIXTURE:STI:OK:CASE=MMIO-READ', lines)
        self.assert_halted(b)

    def test_crossing_instruction_not_executed_fails_its_case(self):
        want = {'PLAIN': 0xA1A2A3A4A5A6A7A8, 'STI-WRITE': 0xB1B2B3B4B5B6B7B8, 'STI-READ': 0xC1C2C3C4C5C6C7C8}
        for case, rax in want.items():
            lines = self.run_board(faults=['drop:' + case]).lines()
            bad = [l for l in lines if ':FAIL:CASE=' in l]
            self.assertEqual(len(bad), 1, lines)
            self.assertTrue(bad[0].startswith(
                'EVENT:FIXTURE:STI:FAIL:CASE=%s:RAX=0000000000000000:WANT=%016X:RCX=' % (case, rax)), bad[0])
            self.assertEqual(lines[-2:], ['EVENT:FIXTURE:STI:FAIL', ''])
            self.assertEqual(len([l for l in lines if ':OK:CASE=' in l]), len(CASES) - 1, lines)

    def test_crossing_instruction_of_sti_irq_not_executed_fails_it(self):
        b = self.run_board(faults=['drop:STI-IRQ'])
        lines = b.lines()
        want = b.trap + 3 * PAGE + AFTER_AT
        # the vector is still delivered at the right place; the marker is missing
        self.assertIn('EVENT:FIXTURE:STI:FAIL:CASE=STI-IRQ:COUNT=0000000000000001:RIP=%016X:WANT=%016X'
                      ':RAX=0000000000000000:WANT=9192939495969798' % (want, want), lines)
        self.assertEqual(lines[-2:], ['EVENT:FIXTURE:STI:FAIL', ''])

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
        self.assertEqual(len([l for l in lines if ':OK:CASE=' in l]), len(CASES) - 2, lines)
        self.assertEqual(lines[-2:], ['EVENT:FIXTURE:STI:FAIL', ''])

    def test_stray_vector_in_the_shadow_is_reported_and_ends_the_run(self):
        for case in ('STI-WRITE', 'STI-READ'):
            b = self.run_board(faults=['irq:' + case])
            lines = b.lines()
            site = b.site(case)
            self.assertEqual(lines[-2:], [
                'EVENT:FIXTURE:STI:FAIL:TRAP:S0=%016X:S1=0000000000000008:S2=0000000000000246' % site, ''])
            self.assertNotIn('EVENT:FIXTURE:STI:PASS', lines)
            self.assertNotIn('EVENT:FIXTURE:STI:OK:CASE=' + case, lines)
            self.assertEqual(b.delivered, [STRAY])
            self.assertEqual(b.stop, 'GUEST HLT')

    def test_wrong_mode_or_too_few_trap_pages_is_refused_by_the_guest(self):
        for kw in ({'mode': 1}, {'mode': 2}, {'trap_pages': 8}):
            b = self.run_board(**kw)
            self.assertEqual(b.lines(), ['EVENT:FIXTURE:STI:FAIL:ENTRY', ''])
            self.assertEqual((b.fetched, b.shadow_faults), ([(b.cpu['rip'], b.cpu['rip'])], []))
            self.assert_halted(b)


if __name__ == '__main__':
    if len(sys.argv) > 1 and not sys.argv[-1].startswith('-'):
        IMAGE = Path(sys.argv.pop())
    unittest.main()
