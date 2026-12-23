"""Run the breakpoint guest (firmware/breakpoint_guest.asm, as ml64 assembles it) in an emulator.

The instructions run as they are. The debug registers, #DB, single stepping, the timer interrupt and
every access that the board makes for the guest are the model below. It proves which line the guest
prints for a given behavior of processor and board, not how either of them behaves.

Checked: the honest model passes all cases; a board that finds no breakpoint (the negative image)
fails exactly the cases of its own accesses; and each defect in DEFECTS fails the cases named there.

Input: build/breakpoint_guest_test.obj, assembled here when ml64 is on PATH:
  ml64 /nologo /c /Fobuild\\breakpoint_guest_test.obj firmware\\breakpoint_guest.asm
Needs unicorn. No firmware image, no VM.
"""
import pathlib
import re
import struct
import sys

from unicorn import (Uc, UcError, UC_ARCH_X86, UC_HOOK_CODE, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE, UC_MODE_64)
from unicorn.x86_const import (UC_X86_REG_CR3, UC_X86_REG_EFLAGS, UC_X86_REG_RAX, UC_X86_REG_RBX, UC_X86_REG_RCX,
                               UC_X86_REG_RDI, UC_X86_REG_RDX, UC_X86_REG_RIP, UC_X86_REG_RSP)

from stock_tsc_probe_guest_test import assemble, load_coff

SRC = pathlib.Path('firmware/breakpoint_guest.asm')
HEADER = pathlib.Path('firmware/event_fixture.h')
OBJ = pathlib.Path('build/breakpoint_guest_test.obj')
BLOCK, CODE, STACK, TRAPS = 0x1000000, 0x1014000, 0x1006000, 0x1007000
APIC, APIC_ALIAS, FLASH = 0xfee00000, 0x1200000, 0x1490000
GD, DE, TF, RF, IF = 0x2000, 8, 0x100, 0x10000, 0x200
B0, B1, BD, BS = 1, 2, 0x2000, 0x4000
WIDTH = {0: 1, 1: 2, 2: 8, 3: 4}
CASES = ('STACK', 'INSN', 'WRITE', 'ACCESS', 'READ-W', 'PAGE-WRITE', 'PAGE-STEP', 'PAGE-FETCH', 'PAGE-INSN', 'PORT',
         'PORT-WIDE', 'PORT-MISS', 'DEVICE', 'DEVICE-READ', 'DEVICE-PA', 'FLASH', 'REP', 'STEP', 'GD-MISS', 'GD-HIT')
BOARD = {'PORT': 'COUNT', 'PORT-WIDE': 'COUNT', 'DEVICE': 'COUNT', 'DEVICE-READ': 'COUNT', 'FLASH': 'COUNT',
         'REP': 'COUNT', 'STEP': 'DR6', 'GD-HIT': 'RIP'}
# A defect of the model -> the cases that fail and why. None: the run ends with the TRAP line in this case.
DEFECTS = {
    'board-blind': BOARD,
    'physical': {'DEVICE': 'COUNT', 'DEVICE-READ': 'COUNT', 'DEVICE-PA': 'COUNT', 'FLASH': 'COUNT'},
    'loads-lost': {'DEVICE-READ': 'COUNT'},
    'first-byte': {'PORT-WIDE': 'COUNT'},
    'any-port': {'PORT-MISS': 'COUNT', 'GD-MISS': 'RIP'},
    'rep-at-end': {'REP': 'RIP'},
    'rep-every': {'REP': 'COUNT'},
    'step-twice': {'PAGE-STEP': 'COUNT', 'STEP': 'COUNT'},
    'step-lost': {'PAGE-STEP': 'DR6', 'PAGE-FETCH': 'DR6', 'STEP': 'DR6'},
    'page-rf-lost': {'PAGE-INSN': 'COUNT'},
    'page-steps': {'PAGE-STEP': 'COUNT', 'PAGE-FETCH': 'COUNT'},
    'page-hit-lost': {'PAGE-WRITE': 'COUNT', 'PAGE-STEP': 'DR6', 'PAGE-FETCH': 'DR6'},
    'page-skips': {'PAGE-WRITE': 'COUNT', 'PAGE-STEP': 'DR6'},
    'fetch-is-data': {'PAGE-FETCH': 'DR6'},
    'gd-stays': {'GD-HIT': None},
    'gd-cleared': {'GD-MISS': 'COUNT'},
    'not-done': {'PORT': 'DONE', 'DEVICE': 'DONE', 'DEVICE-READ': 'DONE', 'STEP': 'DONE', 'GD-MISS': 'DONE',
                 'GD-HIT': 'DONE'},
    'flash-written': {'FLASH': 'DONE'},
    'rip-before': {'PORT': None},
    'rf-kept': dict.fromkeys(CASES, 'RF'),
    'timer-lost': {'STACK': 'DONE'},
    'timer-twice': {'STACK': 'DONE'},
    'native-lost': {'STACK': 'COUNT', 'INSN': 'COUNT', 'WRITE': 'COUNT', 'ACCESS': 'COUNT', 'PAGE-WRITE': 'COUNT',
                    'PAGE-STEP': 'DR6', 'PAGE-FETCH': 'DR6', 'PAGE-INSN': 'COUNT'},
    'reads-as-writes': {'READ-W': 'COUNT'},
}
DEFECTS['rf-kept'] = {case: 'RF' for case in CASES if case not in ('READ-W', 'PORT-MISS', 'DEVICE-PA')}


class Guest:
    """One run of the blob; `defect` is a key of DEFECTS or ''."""

    def __init__(self, text, names, defect=''):
        self.at = {name: CODE + value - names['BpStart'] for name, value in names.items()}
        self.defect = defect
        self.dr, self.cr4 = [0, 0, 0, 0, 0, 0, 0xffff0ff0, 0x400], 0x20
        self.rf = self.stepping = False
        self.pending, self.count, self.text = 0, 0, bytearray()
        self.apic = {0x80: 0}
        self.flash, self.latch, self.item = 0x12345678, 0, b''
        self.error, self.halted, self.stopped = None, False, False
        self.executable, self.writable, self.faults = set(), set(), []   # of the trap pages
        self.missed = self.tf = False       # tf: RFLAGS.TF, kept here because Unicorn would trap by itself
        uc = self.uc = Uc(UC_ARCH_X86, UC_MODE_64)
        uc.mem_map(BLOCK, 0x20000)
        for base in (APIC, APIC_ALIAS, FLASH):
            uc.mem_map(base, 0x1000)
        uc.mem_write(CODE, text[names['BpStart']:names['BpEnd']])
        uc.mem_write(FLASH, struct.pack('<I', self.flash))
        for page in range(12):
            uc.mem_write(TRAPS + 0x1000 * page, b'\xc3')
        uc.reg_write(UC_X86_REG_RSP, STACK + 0x1000)
        uc.reg_write(UC_X86_REG_RBX, APIC)
        uc.reg_write(UC_X86_REG_EFLAGS, 2)
        uc.hook_add(UC_HOOK_CODE, self.instruction)
        uc.hook_add(UC_HOOK_MEM_WRITE, lambda uc, a, address, size, value, d: self.data(address, size, value))
        uc.hook_add(UC_HOOK_MEM_READ, lambda uc, a, address, size, value, d: self.data(address, size, None))

    def run(self):
        try:
            self.uc.emu_start(CODE, 0)
        except UcError as error:
            raise self.error or error
        if self.error:
            raise self.error
        assert self.halted or self.stopped
        return self

    def reg(self, register, value=None):
        if value is None:
            return self.uc.reg_read(register)
        self.uc.reg_write(register, value)
        return value

    def hits(self, kind, at, size):
        """DR6.B1 and B0: which of the breakpoints 0 and 1 are hit; the guest uses no other."""
        kinds = {'write': (1, 3), 'read': (3,), 'port': (2,), 'fetch': (0,)}[kind]
        if kind == 'read' and self.defect == 'reads-as-writes':
            kinds = (1, 3)
        found = 0
        for n in (0, 1):
            control = self.dr[7] >> 16 + 4 * n & 15
            if not self.dr[7] >> 2 * n & 1 or control & 3 not in kinds or kind == 'port' and not self.cr4 & DE:
                continue
            width = WIDTH[control >> 2]
            base = self.dr[n] & ~(width - 1)
            found |= int(at < base + width and base < at + size) << n
        return found

    def emulated(self, kind, at, size, physical=None):
        """The hits the board finds for an access that ended in an exit."""
        if self.defect == 'board-blind' or self.defect == 'loads-lost' and kind == 'read':
            return 0
        if self.defect == 'physical' and physical is not None:
            at = physical
        if self.defect == 'first-byte':
            size = 1
        if self.defect == 'any-port' and kind == 'port':
            return int(bool(self.dr[7] & 1) and self.dr[7] >> 16 & 3 == 2)
        return self.hits(kind, at, size)

    def data(self, address, size, value):
        """A memory access of the running instruction: device, flash or DRAM."""
        page, offset = address & ~0xfff, address & 0xfff
        kind = 'read' if value is None else 'write'
        if page in (APIC, APIC_ALIAS):
            assert size == 4
            if value is None:
                self.uc.mem_write(address, struct.pack('<I', self.apic.get(offset, 0)))
            elif not (self.defect == 'not-done' and page == APIC_ALIAS):
                self.apic[offset] = value & 0xffffffff
            self.pending |= self.emulated(kind, address, size, APIC + offset)
        elif page == FLASH and value is not None:
            if self.defect != 'flash-written':
                self.restore = True
            self.pending |= self.emulated(kind, address, size, 0xffc90000 + offset)
        elif self.defect != 'native-lost' and not self.missed:
            self.pending |= self.hits(kind, address, size)

    def page_fault(self, address, raw):
        """The nested page fault of this instruction, if it has one: a first fetch from a trap page, or a store
        to one that is executable and not writable. The board changes the page and the instruction starts
        again. True when the instruction must not run now."""
        page, rdi = address & ~0xfff, self.reg(UC_X86_REG_RDI)
        if TRAPS <= page < TRAPS + 0xc000 and page not in self.executable:
            kind = 'fetch'
            self.executable.add(page)
        elif raw[:3] == b'\xc7\x47\x08' and rdi in self.executable and rdi not in self.writable:
            kind = 'store'
            self.writable.add(rdi)
        else:
            return False
        stepped = self.tf
        self.faults.append((kind, stepped, bool(self.dr[7] & 0xff)))
        if self.defect == 'page-refused' and (stepped or self.dr[7] & 0xff):
            self.stopped = True
            self.uc.emu_stop()
            return True
        if self.defect == 'page-rf-lost' and self.hits('fetch', address, 1):
            self.debug(address, B0)
            return True
        if self.defect == 'page-steps' and stepped:
            self.debug(address, BS)
            return True
        if self.defect == 'page-skips' and kind == 'store':
            self.uc.mem_write(rdi + 8, raw[3:7])
            self.stepping = stepped
            self.reg(UC_X86_REG_RIP, address + 7)
            return True
        self.missed = self.defect == 'page-hit-lost'
        if self.defect == 'fetch-is-data' and kind == 'fetch':
            self.pending |= self.hits('read', address, 1)
        return False

    def push(self, value):
        rsp = self.reg(UC_X86_REG_RSP) - 8
        self.reg(UC_X86_REG_RSP, rsp)
        self.uc.mem_write(rsp, struct.pack('<Q', value))
        if self.defect != 'native-lost':
            self.pending |= self.hits('write', rsp, 8)

    def frame(self, target, rip, flags):
        rsp = self.reg(UC_X86_REG_RSP)
        self.reg(UC_X86_REG_RSP, rsp & ~15)
        for value in (0x10, rsp, flags, 8, rip):
            self.push(value)
        self.tf = False
        self.reg(UC_X86_REG_EFLAGS, flags & ~(TF | IF | RF))
        self.reg(UC_X86_REG_RIP, target)

    def debug(self, rip, cause):
        """Enter the #DB handler: DR6 gains `cause`, GD goes, RF is pushed clear."""
        self.pending = 0
        self.dr[6] = self.dr[6] & ~0xf | cause
        if self.defect != 'gd-stays' or cause == BD and self.text.endswith(b'STEP:OK\r\n'):
            self.dr[7] &= ~GD
        self.rf = False
        flags = self.reg(UC_X86_REG_EFLAGS) & ~RF | (RF if self.defect == 'rf-kept' else 0) | (TF if self.tf else 0)
        self.frame(self.at['BpDb'], rip, flags)

    def instruction(self, uc, address, size, data):
        try:
            self.step(address, bytes(uc.mem_read(address, size if 0 < size <= 15 else 3)))
        except Exception as error:  # an exception must not vanish in the callback
            self.error = error
            uc.emu_stop()

    def step(self, address, raw):
        self.count += 1
        assert self.count < 60000, 'the guest does not end'
        if getattr(self, 'restore', False):
            self.uc.mem_write(FLASH, struct.pack('<I', self.flash))
            self.restore = False
        if self.stepping:
            self.stepping = False
            if self.defect != 'step-lost':
                self.pending |= BS
        if self.pending:
            twice = self.defect == 'step-twice' and self.pending == BS | B0
            cause = self.pending
            self.debug(address, BS if twice else cause)
            if twice:
                self.pending = B0
            return
        if self.defect != 'native-lost' and not self.rf and self.hits('fetch', address, 1):
            return self.debug(address, B0)
        self.missed = False
        if self.page_fault(address, raw):
            return
        self.rf = False
        if self.tf:
            self.stepping = True
        if raw[:1] == b'\x9d':                                           # POPFQ
            rsp = self.reg(UC_X86_REG_RSP)
            flags = struct.unpack('<Q', self.uc.mem_read(rsp, 8))[0]
            self.reg(UC_X86_REG_RSP, rsp + 8)
            self.tf = bool(flags & TF)
            self.reg(UC_X86_REG_EFLAGS, flags & ~TF)
            return self.reg(UC_X86_REG_RIP, address + 1)
        rax, rdx = self.reg(UC_X86_REG_RAX), self.reg(UC_X86_REG_RDX) & 0xffff
        if raw[:2] in (b'\x0f\x21', b'\x0f\x23'):                        # MOV from DR, MOV to DR
            if self.dr[7] & GD:
                return self.debug(address, BD)
            number, register = raw[2] >> 3 & 7, {0: UC_X86_REG_RAX, 1: UC_X86_REG_RCX}[raw[2] & 7]
            if raw[1] == 0x23:
                self.dr[number] = self.reg(register) | (0x400 if number == 7 else 0)
            else:
                self.reg(register, self.dr[number])
            return self.reg(UC_X86_REG_RIP, address + 3)
        if raw[:2] in (b'\x0f\x20', b'\x0f\x22'):                        # MOV from and to CR3, CR4
            if raw[2] >> 3 & 7 == 4:
                if raw[1] == 0x22:
                    self.cr4 = rax
                self.reg(UC_X86_REG_RAX, self.cr4)
            return self.reg(UC_X86_REG_RIP, address + 3)
        if raw in (b'\xec', b'\xed', b'\xee', b'\xef', b'\x66\xef', b'\xf3\x6c'):
            return self.port(address, raw, rax, rdx)
        if raw == b'\xf4':
            return self.halt(address)
        if raw == b'\x48\xcf':                                           # IRETQ
            rsp = self.reg(UC_X86_REG_RSP)
            rip, _, flags, back, _ = struct.unpack('<5Q', self.uc.mem_read(rsp, 40))
            self.reg(UC_X86_REG_RSP, back)
            self.rf, self.tf = bool(flags & RF), bool(flags & TF)
            self.reg(UC_X86_REG_EFLAGS, flags & ~(RF | TF))
            return self.reg(UC_X86_REG_RIP, rip)
        return None

    def port(self, address, raw, rax, port):
        """IN, OUT and REP INSB, which the board makes and completes."""
        size = {b'\xec': 1, b'\xee': 1, b'\x66\xef': 2, b'\xf3\x6c': 1}.get(raw, 4)
        after = address + len(raw)
        if raw == b'\xf3\x6c':
            assert port == 0x511
            rdi, rcx = self.reg(UC_X86_REG_RDI), self.reg(UC_X86_REG_RCX)
            assert 0 < rcx <= 4
            self.uc.mem_write(rdi, self.item[:1])
            self.item = self.item[1:]
            self.reg(UC_X86_REG_RDI, rdi + 1)
            self.reg(UC_X86_REG_RCX, rcx - 1)
            hit = self.emulated('port', port, 1) | self.emulated('write', rdi, 1)
            if self.defect == 'rep-every':
                hit = 1
            if self.defect == 'rep-at-end':
                self.late = getattr(self, 'late', 0) | hit
                hit = self.late if rcx == 1 else 0
            if rcx > 1:
                self.reg(UC_X86_REG_RIP, address)
                if hit:
                    self.debug(address, hit)
                return
            self.pending |= hit
            return self.reg(UC_X86_REG_RIP, after)
        if raw in (b'\xec', b'\xed'):
            value = {0x3fd: 0x60, 0xcf8: self.latch}[port]
            if self.defect != 'not-done' or not self.dr[7] & 1:
                self.reg(UC_X86_REG_RAX, rax & ~0xff | value if size == 1 else value)
        elif port == 0x3f8:
            self.text.append(rax & 0xff)
        elif port == 0xcf8:
            assert size == 4
            self.latch = rax & 0xffffffff
        else:
            assert (port, size, rax & 0xffff) == (0x510, 2, 0), hex(port)
            self.item = b'QEMU'
        hit = self.emulated('port', port, size)
        if self.defect == 'gd-cleared' and self.dr[7] & 0xff:
            self.dr[7] &= ~GD
        if self.defect == 'rip-before' and hit:
            return self.debug(address, hit)
        self.pending |= hit
        return self.reg(UC_X86_REG_RIP, after)

    def halt(self, address):
        """HLT: the end, or the wait of the case STACK for the timer interrupt."""
        if not self.reg(UC_X86_REG_EFLAGS) & IF:
            self.halted = True
            assert self.apic[0x320] == 0x10000, 'the timer is not masked'
            return self.uc.emu_stop()
        assert self.apic[0x320] == 0x42 and self.apic[0x380] and self.apic[0xf0] == 0x1ff
        self.apic[0x380] = 0
        flags = self.reg(UC_X86_REG_EFLAGS)
        if self.defect == 'timer-lost':
            # The #DB of the push arrives, the interrupt's handler does not run.
            self.pending = 0
            self.dr[6] |= B0
            self.push(0x10)
            return self.lost_timer(address + 1, flags)
        self.frame(self.at['BpTimer'], address + 1, flags)
        if self.defect == 'timer-twice':
            hit, self.pending = self.pending, 0
            armed, self.dr[7] = self.dr[7], 0x400
            self.frame(self.at['BpTimer'], self.at['BpTimer'], flags & ~IF)
            self.dr[7], self.pending = armed, hit
        return None

    def lost_timer(self, after, flags):
        """The frame of a #DB at the timer handler, whose IRETQ skips that handler."""
        self.reg(UC_X86_REG_RSP, self.reg(UC_X86_REG_RSP) + 8)
        self.dr[6] = 0xffff0ff0
        self.frame(self.at['BpTimer'], after, flags)
        self.pending = 0
        self.debug(self.at['BpTimer'], B0)
        frame = self.reg(UC_X86_REG_RSP)
        self.skip = frame
        self.uc.hook_add(UC_HOOK_CODE, self.skip_timer, begin=self.at['BpTimer'], end=self.at['BpTimer'])

    def skip_timer(self, uc, address, size, data):
        """In place of the timer handler's first instruction: its IRETQ."""
        rsp = self.reg(UC_X86_REG_RSP)
        rip, _, flags, back, _ = struct.unpack('<5Q', uc.mem_read(rsp, 40))
        self.reg(UC_X86_REG_RSP, back)
        self.reg(UC_X86_REG_EFLAGS, flags)
        self.reg(UC_X86_REG_RIP, rip)

    def verdict(self):
        """({case: '' or why it failed}, the last line)."""
        lines = self.text.decode('ascii').split('\r\n')
        assert lines.pop() == ''
        out = {}
        for line in lines[:-1]:
            match = re.fullmatch(r'BP:FIXTURE:([A-Z0-9-]+):(?:OK|FAIL:WHY=(COUNT|RIP|DR6|RF|DONE):'
                                 r'GOT=[0-9A-F]{16}:WANT=[0-9A-F]{16})', line)
            assert match, line
            out[match.group(1)] = match.group(2) or ''
        return out, lines[-1]


def main():
    why = assemble(SRC, OBJ)
    if why:
        print(why)
        return 1
    text, names = load_coff(OBJ.read_bytes(), 'BpStart', 'BpEnd')
    header, source = HEADER.read_text(encoding='utf-8'), SRC.read_text(encoding='ascii')
    assert 'EF_TRAP_PAGES=12' in header and CODE == BLOCK + (7 + 12 + 1) * 0x1000
    assert re.search(r'CODE_PAGE\s+EQU 20\b', source) and re.search(r'PD_PAGE\s+EQU 2\b', source)

    honest = Guest(text, names).run()
    assert honest.verdict() == (dict.fromkeys(CASES, ''), 'BP:FIXTURE:PASS'), honest.text.decode()
    # Each PAGE case meets its page fault, with the breakpoint and, in two of them, the single step.
    assert honest.faults == [('fetch', False, False), ('store', False, True), ('fetch', False, False),
                             ('store', True, True), ('fetch', True, True), ('fetch', False, True)], honest.faults
    # A board whose page owners refuse TF or an armed breakpoint stops in the first of them.
    refused = Guest(text, names, 'page-refused').run()
    assert refused.stopped and refused.text.endswith(b'READ-W:OK\r\n'), refused.text.decode()
    tables = struct.unpack('<2Q', honest.uc.mem_read(BLOCK + 0x2000 + 8 * 9, 16))
    assert tables == (0xfee00083, 0xffc00083)
    for defect, wanted in DEFECTS.items():
        guest = Guest(text, names, defect).run()
        cases, last = guest.verdict()
        failed = {case: why for case, why in cases.items() if why}
        trapped = [case for case, why in wanted.items() if why is None]
        if trapped:
            assert last.startswith('BP:FIXTURE:TRAP:S0=') and not failed, (defect, failed, last)
            assert tuple(cases) == CASES[:CASES.index(trapped[0])], (defect, tuple(cases))
        else:
            assert (failed, last) == (wanted, f'BP:FIXTURE:FAIL:CASES={len(wanted):016X}'), (defect, failed, last)
            assert tuple(cases) == CASES
    print(f'breakpoint guest: PASS ({len(CASES)} cases, {len(DEFECTS)} defects named)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
