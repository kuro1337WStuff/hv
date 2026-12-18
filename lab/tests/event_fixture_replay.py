"""Host-only execution of the event-delivery fixture guest (Unicorn 2.1.4).

Runs the assembled guest of firmware/event_guest.asm, in the memory image and
start state firmware/event_fixture.h builds for it, on an emulated x86-64 CPU
with the guest's own page tables, GDT and IDT. No SVM and no hypervisor code
runs here. A small model stands in for the stock board:

- nested page rights per guest page, as the stock policy keeps them: writable
  and not executable until the page is fetched from, then read+execute, then
  writable and executable once it is written (stock_lazy_exec_page,
  stock_lazy_write_page);
- COM1 output, the xAPIC registers the guest uses, APIC_BASE, CR8 and reads
  and writes of DR6;
- event delivery through the guest IDT (AMD64 APM Vol. 2 section 8.9.3),
  which Unicorn leaves to the caller. A delivery whose stack page is
  read+execute is recorded as an interrupted delivery, the page is made
  writable, and the delivery is then completed once, which is what the
  hypervisor's event layer has to achieve;
- INT1 (opcode F1h) as a trap through vector 1 that changes no DR6 bit, which
  is how this file reads APM Vol. 2 sections 8.2.2 and 13.1.1.3. Unicorn
  does not deliver it;
- the single-step trap Unicorn raises one instruction after POPF sets
  RFLAGS.TF, delivered through vector 1 with DR6.BS set (section 13.1.4);
- guest page faults. Unicorn raises the #PF of a store to an address the
  guest's tables do not map and sets CR2; this file delivers it with error
  code 2 (not present, write, supervisor; section 8.4.2) on the IST 1 stack
  the gate asks for (section 8.9.4). A delivery whose own stack is unmapped
  becomes a #PF with the address of the instruction that raised the first
  event as return RIP (sections 8.2.9 and 8.2.15).

It checks the guest's logic: its serial lines, that every case of part 2 and
the second INT1 really start their delivery on a page they may not write and
the first INT1 does not, that the guest writes no trap page before the
event, and that its verdict fails when the model loses an event, delivers
one twice, delivers the timer vector at the HLT, completes an interrupted
INT1 with the address of the INT1 itself, changes DR6 at the INT1, takes the
single-step trap before the stepped instruction or reports it with a wrong
DR6, never delivers a page fault, delivers it with a wrong error code, CR2
or RSP, returns past the INT3 after the page fault inside its delivery,
changes APIC_BASE under a same-value write or accepts the cleared enable
bit.
It cannot show what a processor or an outer hypervisor reports in
EXITINTINFO, which RIP it saves or what DR6 holds; that is what the fixture
image is booted for.

Input: the image written by the host control built with the assembled guest
(see lab/tests/event_fixture_test.c):
    event_fixture_test.exe --image build\\event_fixture.img
    python lab/tests/event_fixture_replay.py -v [build\\event_fixture.img]
"""
from pathlib import Path
import re
import struct
import sys
import unittest

import unicorn as uc
from unicorn import x86_const as x

ROOT = Path(__file__).resolve().parents[2]
IMAGE = ROOT / 'build' / 'event_fixture.img'
PAGE = 0x1000
APIC = 0xFEE00000
APIC_BASE_VALUE = 0xFEE00900  # stock_exit_msr.h, row 1Bh
DR6_RESET = 0xFFFF0FF0        # fixed_vmcb.h
MOV_RAX_DR6 = b'\x0f\x21\xf0'
MOV_DR6_RAX = b'\x0f\x23\xf0'
STATE = ('cr0', 'cr3', 'cr4', 'efer', 'rip', 'rsp', 'rflags', 'gdt_base', 'idt_base',
         'gdt_limit', 'idt_limit', 'rbx', 'rcx', 'rsi', 'rdi', 'tr_base', 'tr_limit')
RW, RX, RWX = 'rw', 'rx', 'rwx'


class Stop(Exception):
    """The modelled board stops the run."""


class Board:
    """One run of the guest. `faults` selects deliberate model defects:
    'lose:<vector>', 'twice:<vector>', 'timer-at-hlt', 'msr-changes',
    'accept-disable', 'icebp-rollback' (an interrupted INT1 delivery is
    completed with the address of the INT1 as return RIP, so the INT1
    executes again), 'icebp-at-site' (every INT1 is delivered once, with its
    own address as return RIP), 'dr6-step' (the INT1 sets DR6.BS),
    'wrong-rsp:<vector>' (the frame holds an RSP 8 below the real one),
    'step-early' (the single-step trap is taken before the stepped
    instruction), 'step-b0' (it also sets DR6.B0). 'lose:1' loses the
    single-step trap too and ends the stepping. Page faults: 'lose:e' (the
    faulting store is skipped without a #PF), 'pf-err' (error code 0),
    'pf-cr2' and 'pf-cr2-low' (CR2 eight bytes above or below), 'pf-after'
    (a #PF inside the delivery of an INT3 returns past the INT3, so the
    breakpoint is lost), 'stray-pf' (the first event of the run arrives as
    a #PF with error code 0 that no case asked for)."""

    def __init__(self, image, mode=1, faults=()):
        data = Path(image).read_bytes()
        self.cpu = dict(zip(STATE, struct.unpack_from('<%dQ' % len(STATE), data)))
        self.image = data[len(STATE) * 8:]
        self.base = self.cpu['cr3']  # the PML4 is the first page of the image
        self.faults = set(faults)
        self.text = bytearray()
        self.rights = {}          # guest page -> RW / RX / RWX
        self.interrupted = []     # (kind, vector, pushed rip, stack page)
        self.nested = []          # (vector, address): a delivery that took a guest #PF
        self.stray_writes = []    # guest stores to a read+execute page
        self.delivered = []       # vectors delivered through the IDT
        self.apic = {'svr': 0xFF, 'lvt': 0x10000, 'divide': 0, 'count': 0, 'armed': False, 'isr': None}
        self.apic_base = APIC_BASE_VALUE
        self.dr6 = DR6_RESET
        self.int1_done = set()    # 'icebp-at-site': INT1 addresses already delivered
        self.same_writes = 0
        self.tpr = 0
        self.again = None         # (return rip, vector, kind) for the 'twice' defect
        self.pending = None
        self.stop = None
        m = self.m = uc.Uc(uc.UC_ARCH_X86, uc.UC_MODE_64)
        # The emulator allows every access; the nested rights are kept here
        # and applied by the code and write hooks and by deliver().
        m.mem_map(self.base, len(self.image), uc.UC_PROT_ALL)
        m.mem_write(self.base, self.image)
        for page in range(self.base, self.base + len(self.image), PAGE):
            self.rights[page] = RW
        m.mmio_map(APIC, PAGE, self.apic_read, None, self.apic_write, None)
        c = self.cpu
        m.reg_write(x.UC_X86_REG_GDTR, (0, c['gdt_base'], c['gdt_limit'], 0))
        m.reg_write(x.UC_X86_REG_IDTR, (0, c['idt_base'], c['idt_limit'], 0))
        m.reg_write(x.UC_X86_REG_CR4, c['cr4'])
        m.reg_write(x.UC_X86_REG_CR3, c['cr3'])
        m.msr_write(0xC0000080, c['efer'])
        m.reg_write(x.UC_X86_REG_CR0, c['cr0'])
        for reg in (x.UC_X86_REG_SS, x.UC_X86_REG_DS, x.UC_X86_REG_ES):
            m.reg_write(reg, 0x10)
        m.reg_write(x.UC_X86_REG_CS, 0x08)
        m.reg_write(x.UC_X86_REG_RIP, c['rip'])
        m.reg_write(x.UC_X86_REG_RSP, c['rsp'])
        m.reg_write(x.UC_X86_REG_EFLAGS, c['rflags'])
        m.reg_write(x.UC_X86_REG_RBX, c['rbx'])
        m.reg_write(x.UC_X86_REG_RCX, mode)
        m.reg_write(x.UC_X86_REG_RSI, c['rsi'])
        m.reg_write(x.UC_X86_REG_RDI, c['rdi'])
        m.hook_add(uc.UC_HOOK_MEM_WRITE, self.on_write, None, self.base, self.base + len(self.image) - 1)
        m.hook_add(uc.UC_HOOK_INSN, self.on_out, None, 1, 0, x.UC_X86_INS_OUT)
        m.hook_add(uc.UC_HOOK_INTR, self.on_exception)
        m.hook_add(uc.UC_HOOK_CODE, self.on_code)

    # ---- nested page rights ----
    def on_write(self, m, access, address, size, value, user):
        # A guest instruction stores to a page it has executed: the board
        # would repair it, but outside a delivery. The guest must not do it.
        page = address & ~(PAGE - 1)
        if self.rights[page] == RX:
            self.stray_writes.append((m.reg_read(x.UC_X86_REG_RIP), address))
            self.rights[page] = RWX

    # ---- devices ----
    def on_out(self, m, port, size, value, user):
        if port != 0x3F8 or size != 1:
            raise Stop('IOIO REFUSED %x' % port)
        self.text.append(value & 0xFF)

    def apic_read(self, m, offset, size, user):
        raise Stop('xAPIC read %x' % offset)

    def apic_write(self, m, offset, size, value, user):
        a = self.apic
        if size != 4:
            raise Stop('xAPIC store width %d' % size)
        if offset == 0xF0 and not value & ~0x1FF:
            a['svr'] = value
        elif offset == 0x3E0 and not value & ~0xB:
            a['divide'] = value
        elif offset == 0x320 and not value & ~0x300FF and (a['svr'] & 0x100 or value & 0x10000):
            a['lvt'] = value
        elif offset == 0x380:
            a['count'] = value
            a['armed'] = bool(value)
        elif offset == 0xB0 and value == 0:
            a['isr'] = None
        else:
            raise Stop('xAPIC store %x <- %x' % (offset, value))

    def timer_vector(self):
        a = self.apic
        if a['armed'] and a['svr'] & 0x100 and not a['lvt'] & 0x10000 and a['isr'] is None and \
                (a['lvt'] & 0xF0) > self.tpr:
            return a['lvt'] & 0xFF
        return None

    # ---- instructions Unicorn does not model for this board ----
    def on_code(self, m, address, size, user):
        page = address & ~(PAGE - 1)
        if self.rights[page] == RW:                 # first fetch from the page
            self.rights[page] = RX
        if self.again and address == self.again[0]:
            self.pending = ('again',)
            m.emu_stop()
            return
        code = bytes(m.mem_read(address, min(size, 4)))
        if code[:2] in (b'\x0f\x32', b'\x0f\x30') or code == b'\x44\x0f\x22\xc0' or \
                code[:3] in (MOV_RAX_DR6, MOV_DR6_RAX) or code[:1] == b'\xf1' or \
                (code[:1] == b'\xf4' and 'timer-at-hlt' in self.faults and self.timer_vector() is not None):
            self.pending = ('insn', code)
            m.emu_stop()

    def on_exception(self, m, number, user):
        self.pending = ('exception', number)
        m.emu_stop()

    def reg(self, name, value=None):
        if value is None:
            return self.m.reg_read(name)
        self.m.reg_write(name, value)
        return value

    def mapped(self, va):
        """Whether the guest's own four-level tables map `va` (present at
        every level; 4 KiB, 2 MiB or 1 GiB leaf)."""
        table = self.cpu['cr3'] & ~0xFFF
        for shift in (39, 30, 21, 12):
            entry, = struct.unpack('<Q', self.m.mem_read(table + ((va >> shift) & 511) * 8, 8))
            if not entry & 1:
                return False
            if shift == 12 or entry & 0x80:
                return True
            table = entry & 0x000FFFFFFFFFF000
        return True

    def deliver(self, vector, kind, rip, error=None, restart=None, nested=False):
        """Push the long-mode interrupt frame and enter the handler of
        `vector` (APM Vol. 2 sections 8.9.3 and 8.9.4; interrupt gate, IST 0
        or 1). `error` is the error code of an exception that pushes one.
        `restart` is the address of the instruction that raised the event,
        for the case that its frame cannot be pushed. `nested` marks the
        #PF of such a delivery, which the 'lose' defect does not apply to."""
        if 'stray-pf' in self.faults and not self.delivered and vector != 14:
            self.deliver(14, 'exception', rip, error=0, nested=True)
            return
        if 'lose:%x' % vector in self.faults and not nested:
            self.reg(x.UC_X86_REG_RIP, rip)
            return
        m, c = self.m, self.cpu
        low, high = struct.unpack('<QQ', m.mem_read(c['idt_base'] + 16 * vector, 16))
        ist = (low >> 32) & 7
        if (low >> 16) & 0xFFFF != 0x08 or (low >> 32) & 0xFF00 != 0x8E00 or ist > 1 or high >> 32:
            raise Stop('IDT gate %x' % vector)
        handler = (low & 0xFFFF) | ((low >> 48) << 16) | ((high & 0xFFFFFFFF) << 32)
        old = self.reg(x.UC_X86_REG_RSP)
        top = (struct.unpack('<Q', m.mem_read(c['tr_base'] + 0x24, 8))[0] if ist else old) & ~0xF
        flags = self.reg(x.UC_X86_REG_EFLAGS)
        frame = [rip, 0x08, flags, old - 8 if 'wrong-rsp:%x' % vector in self.faults else old, 0x10]
        if error is not None:
            frame.insert(0, error)
        low_end = top - 8 * len(frame)
        page = (top - 8) & ~(PAGE - 1)
        if not self.mapped(top - 8):
            # The guest's own tables do not map the stack: a #PF inside this
            # delivery. After a benign first event it is delivered, with the
            # instruction that raised that event as its return RIP.
            if vector == 14 or restart is None:
                raise Stop('fault while delivering %x' % vector)
            self.reg(x.UC_X86_REG_CR2, top - 8)
            self.nested.append((vector, top - 8))
            self.deliver(14, 'exception', rip if 'pf-after' in self.faults else restart, error=2, nested=True)
            return
        if self.rights.get(page) == RX:
            # The first push would fault in the nested table: the delivery is
            # interrupted. The page owner makes it writable; the event layer
            # must then complete this delivery exactly once.
            self.interrupted.append((kind, vector, rip, page))
            self.rights[page] = RWX
        if self.rights.get(low_end & ~(PAGE - 1)) not in (RW, RWX) or self.rights.get(page) not in (RW, RWX):
            raise Stop('interrupt frame outside guest memory')
        m.mem_write(low_end, struct.pack('<%dQ' % len(frame), *frame))
        self.reg(x.UC_X86_REG_RSP, low_end)
        self.reg(x.UC_X86_REG_EFLAGS, flags & ~0x10300)  # IF, TF, RF
        self.reg(x.UC_X86_REG_RIP, handler)
        self.delivered.append(vector)
        if kind == 'intr':
            self.apic['armed'] = False
            self.apic['isr'] = vector
        if 'twice:%x' % vector in self.faults and not self.again:
            self.again = (rip, vector, kind)

    def step(self):
        """Handle the reason the emulator stopped. False ends the run."""
        m = self.m
        rip = self.reg(x.UC_X86_REG_RIP)
        pending, self.pending = self.pending, None
        if pending is None:
            if bytes(m.mem_read(rip - 1, 1)) != b'\xf4':
                raise Stop('emulation ended at %x' % rip)
            vector = self.timer_vector()             # HLT retired
            if vector is not None and self.reg(x.UC_X86_REG_EFLAGS) & 0x200:
                self.deliver(vector, 'intr', rip)
                return True
            self.stop = 'GUEST HLT'
            return False
        if pending[0] == 'again':
            _, vector, kind = self.again
            self.again = (None, None, None)
            self.deliver(vector, kind, rip)
            return True
        if pending[0] == 'exception':
            number = pending[1]
            code = bytes(m.mem_read(rip - 2, 2))
            if number == 3 and code[1:] == b'\xcc':
                self.deliver(3, 'exception', rip, restart=rip - 1)  # trap: rip is past the INT3
            elif number in (14, 8) and bytes(m.mem_read(rip, 3)) == b'\xc6\x00\x00' and \
                    not self.mapped(self.reg(x.UC_X86_REG_CR2)):
                # Fault: rip is the store, Unicorn has set CR2. Unicorn never
                # sees this file deliver the first #PF, so it reports the
                # next one as a double fault; it is a plain #PF here.
                if 'lose:e' in self.faults:
                    self.reg(x.UC_X86_REG_RIP, rip + 3)
                    return True
                if 'pf-cr2' in self.faults:
                    self.reg(x.UC_X86_REG_CR2, self.reg(x.UC_X86_REG_CR2) + 8)
                if 'pf-cr2-low' in self.faults:
                    self.reg(x.UC_X86_REG_CR2, self.reg(x.UC_X86_REG_CR2) - 8)
                self.deliver(14, 'exception', rip, error=0 if 'pf-err' in self.faults else 2)
            elif code[:1] == b'\xcd' and code[1] == number:
                self.deliver(number, 'soft', rip)   # trap: rip is past the INT n
            elif number == 6 and bytes(m.mem_read(rip, 2)) == b'\x0f\x0b':
                self.deliver(6, 'exception', rip)   # fault: rip is the UD2
            elif number == 1 and self.reg(x.UC_X86_REG_EFLAGS) & 0x100:
                # Single step: rip is past the stepped instruction.
                self.dr6 |= 0x4001 if 'step-b0' in self.faults else 0x4000
                if 'lose:1' in self.faults:
                    self.reg(x.UC_X86_REG_EFLAGS, self.reg(x.UC_X86_REG_EFLAGS) & ~0x100)
                self.deliver(1, 'exception', rip - 1 if 'step-early' in self.faults else rip)
            else:
                raise Stop('exception %x at %x' % (number, rip))
            return True
        code = pending[1]
        if code[:1] == b'\xf4':                     # defect: vector taken at the HLT, inside the STI shadow
            self.deliver(self.timer_vector(), 'intr', rip)
            return True
        if code[:1] == b'\xf1':                     # INT1: trap, the pushed rip is past it
            if 'icebp-at-site' in self.faults:
                if rip in self.int1_done:
                    self.reg(x.UC_X86_REG_RIP, rip + 1)
                else:
                    self.int1_done.add(rip)
                    self.deliver(1, 'exception', rip)
                return True
            if 'dr6-step' in self.faults:
                self.dr6 |= 0x4000
            stack = ((self.reg(x.UC_X86_REG_RSP) & ~0xF) - 8) & ~(PAGE - 1)
            rollback = 'icebp-rollback' in self.faults and self.rights.get(stack) == RX
            self.deliver(1, 'exception', rip if rollback else rip + 1)
            return True
        if code[:3] == MOV_RAX_DR6:
            self.reg(x.UC_X86_REG_RAX, self.dr6)
            self.reg(x.UC_X86_REG_RIP, rip + 3)
            return True
        if code[:3] == MOV_DR6_RAX:
            self.dr6 = self.reg(x.UC_X86_REG_RAX)
            self.reg(x.UC_X86_REG_RIP, rip + 3)
            return True
        if code == b'\x44\x0f\x22\xc0':             # mov cr8, rax
            self.tpr = (self.reg(x.UC_X86_REG_RAX) & 0xF) << 4
            self.reg(x.UC_X86_REG_RIP, rip + 4)
            return True
        if self.reg(x.UC_X86_REG_RCX) & 0xFFFFFFFF != 0x1B:
            raise Stop('MSR %x' % self.reg(x.UC_X86_REG_RCX))
        if code[:2] == b'\x0f\x32':                 # rdmsr
            self.reg(x.UC_X86_REG_RAX, self.apic_base & 0xFFFFFFFF)
            self.reg(x.UC_X86_REG_RDX, self.apic_base >> 32)
        else:                                       # wrmsr
            value = (self.reg(x.UC_X86_REG_RDX) & 0xFFFFFFFF) << 32 | self.reg(x.UC_X86_REG_RAX) & 0xFFFFFFFF
            if value != APIC_BASE_VALUE and 'accept-disable' not in self.faults:
                self.stop = 'MSR WRITE REFUSED %X' % value
                return False
            self.same_writes += value == APIC_BASE_VALUE
            if 'msr-changes' in self.faults:
                self.apic_base ^= 0x100
        self.reg(x.UC_X86_REG_RIP, rip + 2)
        return True

    def run(self, steps=4000):
        for _ in range(steps):
            try:
                self.m.emu_start(self.reg(x.UC_X86_REG_RIP), 0, 0, 200000)
            except uc.UcError as error:  # Unicorn reports #UD as an error, not through the hook
                if error.errno != uc.UC_ERR_INSN_INVALID:
                    raise
                self.pending = ('exception', 6)
            if not self.step():
                return self
        raise Stop('step budget')

    def lines(self):
        return self.text.decode('ascii').split('\r\n')


def hexes(line):
    return {k: int(v, 16) for k, v in re.findall(r'([A-Z0-9-]+)=([0-9A-F]{16})', line)}


class EventFixtureReplay(unittest.TestCase):
    def run_board(self, **kw):
        return Board(IMAGE, **kw).run()

    def test_every_part_passes_once(self):
        b = self.run_board()
        lines = b.lines()
        sites = hexes(lines[0])
        self.assertTrue(lines[0].startswith('EVENT:FIXTURE:SITES:SOFT='))
        self.assertEqual(lines[1:6], [
            'EVENT:FIXTURE:APICBASE:SAME:OK:A=00000000FEE00900:B=00000000FEE00900',
            'EVENT:FIXTURE:REINJECT:OK:COUNT=1:CASE=SOFT',
            'EVENT:FIXTURE:REINJECT:OK:COUNT=1:CASE=BP',
            'EVENT:FIXTURE:REINJECT:OK:COUNT=1:CASE=UD',
            'EVENT:FIXTURE:REINJECT:OK:COUNT=1:CASE=TIMER'])
        self.assertTrue(lines[6].startswith('EVENT:FIXTURE:SITES:ICEBP='))
        icebp = hexes(lines[6])
        self.assertEqual(lines[7:11], [
            'EVENT:FIXTURE:DR6:OK:CASE=ICEBP:DR6=00000000FFFF0FF0',
            'EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=ICEBP',
            'EVENT:FIXTURE:DR6:OK:CASE=ICEBP-NPF:DR6=00000000FFFF0FF0',
            'EVENT:FIXTURE:REINJECT:OK:COUNT=1:CASE=ICEBP-NPF'])
        self.assertTrue(lines[11].startswith('EVENT:FIXTURE:SITES:STEP='))
        step = hexes(lines[11])['STEP']
        self.assertEqual(lines[12:14], [
            'EVENT:FIXTURE:DR6:OK:CASE=STEP:DR6=00000000FFFF4FF0',
            'EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=STEP'])
        trap = b.cpu['rsi']
        self.assertTrue(lines[14].startswith('EVENT:FIXTURE:SITES:PF='))
        pf = hexes(lines[14])
        bad = pf['BAD']
        self.assertEqual(lines[15:], [
            'EVENT:FIXTURE:PF:OK:CASE=PF:COUNT=%016X:RIP=%016X:RSP=%016X:ERR=%016X:CR2=%016X' % (
                1, pf['PF'], trap + 8 * PAGE, 2, bad),
            'EVENT:FIXTURE:PF:OK:CASE=PF-NPF:COUNT=%016X:RIP=%016X:RSP=%016X:ERR=%016X:CR2=%016X' % (
                1, pf['PF-NPF'], trap + 9 * PAGE, 2, bad),
            'EVENT:FIXTURE:PF:OK:CASE=BP-PF:COUNT=%016X:RIP=%016X:RSP=%016X:ERR=%016X:CR2=%016X' % (
                1, pf['BP-PF'], bad + PAGE, 2, bad + PAGE - 8),
            'EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=BP-PF',
            'EVENT:FIXTURE:PASS', ''])
        # The unmapped address is the 2 MiB boundary above the code and the
        # guest maps nothing there; the TSS follows the last trap page.
        self.assertEqual(bad, (b.cpu['rip'] & ~0x1FFFFF) + 0x200000)
        self.assertFalse(b.mapped(bad) or b.mapped(bad + PAGE - 8) or b.mapped(bad + 0x1FF000))
        self.assertEqual(b.cpu['tr_base'], trap + b.cpu['rdi'] * PAGE)
        self.assertEqual(bytes(b.m.mem_read(pf['PF'], 3)) + bytes(b.m.mem_read(pf['PF-NPF'], 3)) +
                         bytes(b.m.mem_read(pf['BP-PF'], 1)), b'\xc6\x00\x00\xc6\x00\x00\xcc')
        # Only the INT3 of BP-PF had its delivery hit a guest #PF, once.
        self.assertEqual(b.nested, [(3, bad + PAGE - 8)])
        # Each case started its delivery on its own read+execute page. The
        # third field is the return RIP the delivery pushes: past the INT n
        # and the INT3, at the UD2, past the HLT, past the INT1. The first
        # INT1 is not in the list: its page was never fetched from.
        self.assertEqual(b.interrupted, [
            ('soft', 0x41, sites['SOFT'] + 2, trap),
            ('exception', 3, sites['BP'] + 1, trap + PAGE),
            ('exception', 6, sites['UD'], trap + 2 * PAGE),
            ('intr', 0x42, sites['HLT'] + 1, trap + 3 * PAGE),
            ('exception', 1, icebp['ICEBP-NPF'] + 1, trap + 5 * PAGE),
            ('exception', 14, pf['PF-NPF'], trap + 8 * PAGE)])
        self.assertEqual(b.delivered, [0x41, 3, 6, 0x42, 1, 1, 1, 14, 14, 14, 3])
        self.assertEqual(bytes(b.m.mem_read(icebp['ICEBP'], 1)) + bytes(b.m.mem_read(icebp['ICEBP-NPF'], 1)), b'\xf1\xf1')
        self.assertEqual([b.rights[trap + n * PAGE] for n in (4, 6, 7, 9, 10)], [RW] * 5)
        # The stepped instruction is the NOP after the POPFQ; the handler
        # ended the stepping and wrote DR6 back without BS.
        self.assertEqual(bytes(b.m.mem_read(step - 1, 2)), b'\x9d\x90')
        self.assertFalse(b.reg(x.UC_X86_REG_EFLAGS) & 0x100)
        self.assertEqual(b.dr6, DR6_RESET)
        self.assertEqual(b.stray_writes, [])
        self.assertEqual(b.same_writes, 1)
        # Final stop: halted with IF = 0 and no wake source.
        self.assertEqual(b.stop, 'GUEST HLT')
        self.assertFalse(b.reg(x.UC_X86_REG_EFLAGS) & 0x200)
        self.assertTrue(b.apic['lvt'] & 0x10000 and b.apic['isr'] is None and b.tpr == 0xF0)
        # Rights at the end: only the code page and six of the ten trap
        # pages were ever fetched from; the code page was never written.
        code = b.cpu['rip'] & ~(PAGE - 1)
        self.assertEqual(b.rights[code], RX)
        self.assertEqual([p for p, r in b.rights.items() if r == RWX], [trap + n * PAGE for n in (0, 1, 2, 3, 5, 8)])

    def test_negative_mode_stops_at_the_write(self):
        b = self.run_board(mode=2)
        self.assertEqual(b.lines(), ['EVENT:FIXTURE:NEGATIVE:APICBASE:CLEAR-ENABLE', ''])
        self.assertEqual(b.stop, 'MSR WRITE REFUSED FEE00100')
        self.assertEqual((b.interrupted, b.delivered, b.same_writes), ([], [], 0))

    def test_negative_mode_reports_an_accepted_write(self):
        b = self.run_board(mode=2, faults=['accept-disable'])
        self.assertEqual(b.lines(), ['EVENT:FIXTURE:NEGATIVE:APICBASE:CLEAR-ENABLE', 'EVENT:FIXTURE:FAIL:NEGATIVE', ''])
        self.assertEqual(b.stop, 'GUEST HLT')

    def test_unknown_mode_is_refused_by_the_guest(self):
        b = self.run_board(mode=0)
        self.assertEqual(b.lines(), ['EVENT:FIXTURE:FAIL:ENTRY', ''])

    def test_lost_event_fails_its_case(self):
        # A lost #BP also fails BP-PF: its INT3 never reaches a handler, so
        # neither the #PF inside its delivery nor the #BP is seen.
        for vector, cases in ((0x41, ['SOFT']), (3, ['BP', 'BP-PF']), (0x42, ['TIMER'])):
            b = self.run_board(faults=['lose:%x' % vector])
            lines = b.lines()
            bad = [l for l in lines if ':REINJECT:FAIL:' in l]
            self.assertEqual(len(bad), 1, lines)
            self.assertIn('COUNT=0000000000000000:CASE=%s:' % cases[0], bad[0])
            self.assertEqual(lines[-len(cases) - 1:-1], ['EVENT:FIXTURE:FAIL:' + c for c in cases])
            self.assertNotIn('EVENT:FIXTURE:PASS', lines)
        lines = self.run_board(faults=['lose:3']).lines()
        self.assertEqual(len([l for l in lines if l.startswith('EVENT:FIXTURE:DELIVER:FAIL:COUNT=0000000000000000:CASE=BP-PF:')]), 1, lines)
        self.assertEqual(len([l for l in lines if l.startswith('EVENT:FIXTURE:PF:FAIL:CASE=BP-PF:COUNT=0000000000000000:')]), 1, lines)

    def test_double_delivery_fails_its_case(self):
        for vector, case in ((0x41, 'SOFT'), (3, 'BP'), (0x42, 'TIMER')):
            b = self.run_board(faults=['twice:%x' % vector])
            lines = b.lines()
            bad = [l for l in lines if ':REINJECT:FAIL:' in l]
            self.assertEqual(len(bad), 1, lines)
            self.assertIn('COUNT=0000000000000002:CASE=%s:' % case, bad[0])
            self.assertEqual(lines[-2], 'EVENT:FIXTURE:FAIL:' + case)
            self.assertNotIn('EVENT:FIXTURE:PASS', lines)

    def test_lost_int1_fails_both_of_its_cases(self):
        lines = self.run_board(faults=['lose:1']).lines()
        self.assertIn('EVENT:FIXTURE:DR6:FAIL:CASE=ICEBP:DR6=0000000000000000:WANT=00000000FFFF0FF0', lines)
        self.assertIn('EVENT:FIXTURE:DR6:FAIL:CASE=ICEBP-NPF:DR6=0000000000000000:WANT=00000000FFFF0FF0', lines)
        self.assertEqual(len([l for l in lines if l.startswith('EVENT:FIXTURE:DELIVER:FAIL:COUNT=0000000000000000:CASE=ICEBP:')]), 1, lines)
        self.assertEqual(len([l for l in lines if l.startswith('EVENT:FIXTURE:REINJECT:FAIL:COUNT=0000000000000000:CASE=ICEBP-NPF:')]), 1, lines)
        self.assertIn('EVENT:FIXTURE:DR6:FAIL:CASE=STEP:DR6=0000000000000000:WANT=00000000FFFF4FF0', lines)
        self.assertEqual(len([l for l in lines if l.startswith('EVENT:FIXTURE:DELIVER:FAIL:COUNT=0000000000000000:CASE=STEP:')]), 1, lines)
        self.assertEqual(lines[-4:], ['EVENT:FIXTURE:FAIL:ICEBP', 'EVENT:FIXTURE:FAIL:ICEBP-NPF', 'EVENT:FIXTURE:FAIL:STEP', ''])

    def test_int1_delivered_twice_fails_the_plain_case(self):
        lines = self.run_board(faults=['twice:1']).lines()
        self.assertEqual(len([l for l in lines if l.startswith('EVENT:FIXTURE:DELIVER:FAIL:COUNT=0000000000000002:CASE=ICEBP:')]), 1, lines)
        self.assertIn('EVENT:FIXTURE:REINJECT:OK:COUNT=1:CASE=ICEBP-NPF', lines)
        self.assertEqual(lines[-2:], ['EVENT:FIXTURE:FAIL:ICEBP', ''])

    def test_interrupted_int1_completed_at_the_int1_fails_with_two_entries(self):
        b = self.run_board(faults=['icebp-rollback'])
        lines = b.lines()
        site = hexes(lines[6])['ICEBP-NPF']
        # The completed delivery pushed the address of the INT1; the handler
        # returned to it and it raised a second #DB.
        self.assertEqual([e for e in b.interrupted if e[1] == 1], [('exception', 1, site, b.cpu['rsi'] + 5 * PAGE)])
        self.assertEqual(b.delivered.count(1), 4)  # ICEBP, ICEBP-NPF twice, STEP
        self.assertIn('EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=ICEBP', lines)
        bad = [l for l in lines if ':REINJECT:FAIL:' in l]
        self.assertEqual(len(bad), 1, lines)
        self.assertIn('COUNT=0000000000000002:CASE=ICEBP-NPF:RIP=%016X:WANT=%016X:' % (site + 1, site + 1), bad[0])
        self.assertEqual(lines[-2:], ['EVENT:FIXTURE:FAIL:ICEBP-NPF', ''])

    def test_int1_delivered_with_its_own_address_fails_both_cases(self):
        b = self.run_board(faults=['icebp-at-site'])
        lines = b.lines()
        site = hexes(lines[6])
        top = b.cpu['rsi'] + 5 * PAGE  # end of the fifth trap page
        self.assertEqual([l for l in lines if ':FAIL:COUNT=' in l], [
            'EVENT:FIXTURE:DELIVER:FAIL:COUNT=0000000000000001:CASE=ICEBP:RIP=%016X:WANT=%016X:RSP=%016X:WANT=%016X' % (
                site['ICEBP'], site['ICEBP'] + 1, top, top),
            'EVENT:FIXTURE:REINJECT:FAIL:COUNT=0000000000000001:CASE=ICEBP-NPF:RIP=%016X:WANT=%016X:RSP=%016X:WANT=%016X' % (
                site['ICEBP-NPF'], site['ICEBP-NPF'] + 1, top + PAGE, top + PAGE)])
        self.assertEqual(lines[-3:], ['EVENT:FIXTURE:FAIL:ICEBP', 'EVENT:FIXTURE:FAIL:ICEBP-NPF', ''])

    def test_wrong_pushed_rsp_fails_its_case(self):
        for vector, cases in ((0x41, ['SOFT']), (1, ['ICEBP', 'ICEBP-NPF', 'STEP'])):
            b = self.run_board(faults=['wrong-rsp:%x' % vector])
            lines = b.lines()
            bad = [l for l in lines if ':FAIL:COUNT=' in l]
            self.assertEqual(len(bad), len(cases), lines)
            for n, case in enumerate(cases):
                self.assertIn('COUNT=0000000000000001:CASE=%s:' % case, bad[n])
                got = hexes(bad[n].split(':RSP=')[0] + ':X=' + bad[n].split(':RSP=')[1])
                self.assertEqual(got['X'] + 8, got['WANT'])
            self.assertEqual(lines[-len(cases) - 1:-1], ['EVENT:FIXTURE:FAIL:' + c for c in cases])

    def test_dr6_changed_by_the_int1_fails_its_case(self):
        # The handler writes DR6 back without BS, so both INT1 cases see it.
        lines = self.run_board(faults=['dr6-step']).lines()
        self.assertIn('EVENT:FIXTURE:DR6:FAIL:CASE=ICEBP:DR6=00000000FFFF4FF0:WANT=00000000FFFF0FF0', lines)
        self.assertIn('EVENT:FIXTURE:DR6:FAIL:CASE=ICEBP-NPF:DR6=00000000FFFF4FF0:WANT=00000000FFFF0FF0', lines)
        self.assertIn('EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=ICEBP', lines)
        self.assertIn('EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=STEP', lines)
        self.assertEqual(lines[-3:], ['EVENT:FIXTURE:FAIL:ICEBP', 'EVENT:FIXTURE:FAIL:ICEBP-NPF', ''])

    def test_single_step_taken_before_the_instruction_fails_with_its_rip(self):
        lines = self.run_board(faults=['step-early']).lines()
        step = hexes(lines[11])['STEP']
        bad = [l for l in lines if ':FAIL:COUNT=' in l]
        self.assertEqual(len(bad), 1, lines)
        self.assertIn('DELIVER:FAIL:COUNT=0000000000000001:CASE=STEP:RIP=%016X:WANT=%016X:' % (step, step + 1), bad[0])
        self.assertIn('EVENT:FIXTURE:DR6:OK:CASE=STEP:DR6=00000000FFFF4FF0', lines)
        self.assertEqual(lines[-2:], ['EVENT:FIXTURE:FAIL:STEP', ''])

    def test_single_step_with_another_dr6_bit_fails_its_case(self):
        lines = self.run_board(faults=['step-b0']).lines()
        self.assertIn('EVENT:FIXTURE:DR6:FAIL:CASE=STEP:DR6=00000000FFFF4FF1:WANT=00000000FFFF4FF0', lines)
        self.assertIn('EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=STEP', lines)
        self.assertEqual(lines[-2:], ['EVENT:FIXTURE:FAIL:STEP', ''])

    def pf_lines(self, **kw):
        b = self.run_board(**kw)
        lines = b.lines()
        return b, lines, hexes(lines[14]), [l for l in lines if ':PF:FAIL:' in l]

    def test_page_fault_never_delivered_fails_the_store_cases(self):
        b, lines, pf, bad = self.pf_lines(faults=['lose:e'])
        self.assertEqual(bad, [
            'EVENT:FIXTURE:PF:FAIL:CASE=PF:COUNT=%016X:RIP=%016X:RSP=%016X:ERR=%016X:CR2=%016X' % (0, 0, 0, 0, 0),
            'EVENT:FIXTURE:PF:FAIL:CASE=PF-NPF:COUNT=%016X:RIP=%016X:RSP=%016X:ERR=%016X:CR2=%016X' % (0, 0, 0, 0, 0)])
        self.assertEqual(lines[-3:], ['EVENT:FIXTURE:FAIL:PF', 'EVENT:FIXTURE:FAIL:PF-NPF', ''])

    def test_page_fault_with_wrong_error_code_fails(self):
        b, lines, pf, bad = self.pf_lines(faults=['pf-err'])
        self.assertEqual(len(bad), 2, lines)
        for line in bad:
            self.assertIn(':COUNT=0000000000000001:', line)
            self.assertIn(':ERR=0000000000000000:', line)
        self.assertIn('EVENT:FIXTURE:PF:OK:CASE=BP-PF:', lines[17])  # the model's nested #PF keeps its code
        self.assertEqual(lines[-3:], ['EVENT:FIXTURE:FAIL:PF', 'EVENT:FIXTURE:FAIL:PF-NPF', ''])

    def test_page_fault_with_wrong_cr2_fails(self):
        for fault, off in (('pf-cr2', 8), ('pf-cr2-low', -8)):
            b, lines, pf, bad = self.pf_lines(faults=[fault])
            self.assertEqual(len(bad), 2, lines)
            for line in bad:
                self.assertTrue(line.endswith(':ERR=0000000000000002:CR2=%016X' % (pf['BAD'] + off)), line)
            self.assertEqual(lines[-3:], ['EVENT:FIXTURE:FAIL:PF', 'EVENT:FIXTURE:FAIL:PF-NPF', ''])

    def test_page_fault_no_case_asked_for_stops_the_run(self):
        b = self.run_board(faults=['stray-pf'])
        lines = b.lines()
        soft = hexes(lines[0])['SOFT']
        # The handler was not armed: it reports the frame (error code, RIP,
        # CS) and stops without counting the entry or returning.
        self.assertEqual(lines[2:], ['EVENT:FIXTURE:FAIL:TRAP:S0=%016X:S1=%016X:S2=%016X' % (0, soft + 2, 8), ''])
        self.assertEqual(b.delivered, [14])
        self.assertEqual(struct.unpack('<2Q', b.m.mem_read(b.cpu['tr_base'] + 0x80, 16)), (0, 0))  # armed, count
        self.assertEqual(b.stop, 'GUEST HLT')

    def test_page_fault_with_wrong_rsp_fails_all_three(self):
        b, lines, pf, bad = self.pf_lines(faults=['wrong-rsp:e'])
        self.assertEqual([l.split(':COUNT=')[0] for l in bad], ['EVENT:FIXTURE:PF:FAIL:CASE=' + c for c in ('PF', 'PF-NPF', 'BP-PF')])
        self.assertEqual(hexes(bad[2])['RSP'], pf['BAD'] + PAGE - 8)
        # The #BP itself still arrives once: its handler ran on the stack the #PF handler chose.
        self.assertIn('EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=BP-PF', lines)
        self.assertEqual(lines[-4:], ['EVENT:FIXTURE:FAIL:PF', 'EVENT:FIXTURE:FAIL:PF-NPF', 'EVENT:FIXTURE:FAIL:BP-PF', ''])

    def test_page_fault_in_int3_delivery_that_returns_past_it_loses_the_breakpoint(self):
        b, lines, pf, bad = self.pf_lines(faults=['pf-after'])
        # What an injected #BP at an advanced RIP would do: the #PF frame
        # holds the address after the INT3, and the #BP handler never runs.
        self.assertEqual(bad, [
            'EVENT:FIXTURE:PF:FAIL:CASE=BP-PF:COUNT=%016X:RIP=%016X:RSP=%016X:ERR=%016X:CR2=%016X' % (
                1, pf['BP-PF'] + 1, pf['BAD'] + PAGE, 2, pf['BAD'] + PAGE - 8)])
        self.assertEqual(len([l for l in lines if l.startswith('EVENT:FIXTURE:DELIVER:FAIL:COUNT=0000000000000000:CASE=BP-PF:')]), 1, lines)
        self.assertEqual(b.delivered[-2:], [14, 14])
        self.assertEqual(lines[-2:], ['EVENT:FIXTURE:FAIL:BP-PF', ''])

    def test_timer_taken_at_the_hlt_fails_with_its_rip(self):
        b = self.run_board(faults=['timer-at-hlt'])
        lines = b.lines()
        sites = hexes(lines[0])
        bad = [l for l in lines if ':REINJECT:FAIL:' in l]
        self.assertEqual(len(bad), 1, lines)
        self.assertIn('COUNT=0000000000000001:CASE=TIMER:RIP=%016X:WANT=%016X:' % (sites['HLT'], sites['HLT'] + 1), bad[0])
        self.assertEqual(lines[-2:], ['EVENT:FIXTURE:FAIL:TIMER', ''])
        self.assertEqual(b.stop, 'GUEST HLT')

    def test_changed_apic_base_fails_part_one(self):
        b = self.run_board(faults=['msr-changes'])
        lines = b.lines()
        self.assertEqual(lines[1], 'EVENT:FIXTURE:APICBASE:SAME:FAIL:A=00000000FEE00900:B=00000000FEE00800')
        self.assertEqual(lines[-2:], ['EVENT:FIXTURE:FAIL:APICBASE', ''])


if __name__ == '__main__':
    if len(sys.argv) > 1 and not sys.argv[-1].startswith('-'):
        IMAGE = Path(sys.argv.pop())
    unittest.main()
