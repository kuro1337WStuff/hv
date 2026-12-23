"""Run the debug register probe's guest (firmware/dr_probe_guest.asm, as ml64 assembles it) in an emulator.

The instructions run as they are; the debug registers, #DB, RFLAGS.RF, INT, IRETQ, MOV SS and every
instruction that exits are the model below. It proves what the guest reports for a given behavior of
processor and board, not how either of them behaves.

  - a processor as the manual describes it: every breakpoint case reports one #DB at the RIP the guest
    names as wanted, but IO, which the board completes without a match of its own;
  - RF lost at the exit of a nested page fault: INSN-PAGE reports two, nothing else changes;
  - RF without effect: the instruction cases report four and the run goes on, disarmed;
  - debug registers that hold nothing: no #DB, and the KEEP cases hand back zeros;
  - the held trap of MOV SS lost at an exit: SS-EXIT alone reports none;
  - GD still set in the handler: the run ends in the trap command, behind every other case;
  - an unexpected vector: the trap command with the quadword at RSP.

Input: build/dr_probe_guest_test.obj, assembled here when ml64 is on PATH:
  ml64 /nologo /c /Fobuild\\dr_probe_guest_test.obj firmware\\dr_probe_guest.asm
Needs unicorn. No firmware image, no VM.
"""
import pathlib
import re
import struct
import sys

from unicorn import Uc, UcError, UC_ARCH_X86, UC_HOOK_CODE, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE, UC_MODE_64
from unicorn.x86_const import (UC_X86_REG_R8, UC_X86_REG_R9, UC_X86_REG_R10, UC_X86_REG_R15, UC_X86_REG_RAX,
                               UC_X86_REG_RBX, UC_X86_REG_RCX, UC_X86_REG_RDX, UC_X86_REG_RIP, UC_X86_REG_RSI,
                               UC_X86_REG_RSP)

from stock_tsc_probe_guest_test import assemble, load_coff

SRC = pathlib.Path('firmware/dr_probe_guest.asm')
HEADER = pathlib.Path('firmware/stock_dr_probe.h')
OBJ = pathlib.Path('build/dr_probe_guest_test.obj')
CODE, STACK, TRAP_PAGES = 0x1000000, 0x1100000, 0x1200000
CASE, KEEP, HIT, END, DONE, TRAP = 1, 2, 3, 4, 5, 6
NATIVE, KEEP_BIT = 0x100, 0x200
BREAKS = ('INSN', 'INSN-EXIT', 'INSN-PAGE', 'DATA-W', 'DATA-R', 'IO', 'SS-NOP', 'SS-EXIT', 'INT-STACK', 'GD')
RF, GD, BS, BD, DE = 0x10000, 0x2000, 0x4000, 0x2000, 8
LENGTH = {0: 1, 1: 2, 2: 8, 3: 4}
GPR = (UC_X86_REG_RAX, UC_X86_REG_RCX, UC_X86_REG_RDX, UC_X86_REG_RBX)


class Guest:
    """One run. `defects`: names used in instruction() and deliver()."""

    def __init__(self, text, names, defects=(), stray=None):
        self.at = {name: CODE + value - names['DrpStart'] for name, value in names.items()}
        self.defects, self.stray = defects, stray
        self.dr = [0x1111, 0x2222, 0x3333, 0x4444, 0, 0, 0xffff0ff0, 0x400]
        self.cr4, self.rf, self.pending, self.held = 0x20, False, 0, False
        self.executable, self.calls, self.exits, self.count = set(), [], [], 0
        self.error = None
        uc = self.uc = Uc(UC_ARCH_X86, UC_MODE_64)
        for base in (CODE, STACK):
            uc.mem_map(base, 0x1000)
        uc.mem_map(TRAP_PAGES, 0xc000)
        for page in range(12):
            uc.mem_write(TRAP_PAGES + 0x1000 * page, b'\xc3')
        uc.mem_write(CODE, text[names['DrpStart']:names['DrpEnd']])
        uc.reg_write(UC_X86_REG_RSP, STACK + 0x1000)
        uc.reg_write(UC_X86_REG_RSI, TRAP_PAGES)
        uc.hook_add(UC_HOOK_CODE, self.instruction)
        uc.hook_add(UC_HOOK_MEM_WRITE, lambda uc, a, address, size, v, d: self.data(address, size, True))
        uc.hook_add(UC_HOOK_MEM_READ, lambda uc, a, address, size, v, d: self.data(address, size, False))

    def run(self):
        try:
            self.uc.emu_start(CODE, 0)
        except UcError as error:
            raise self.error or error
        if self.error:
            raise self.error
        return self

    def get(self, *registers):
        return tuple(self.uc.reg_read(r) for r in registers)

    def go(self, rip):
        self.uc.reg_write(UC_X86_REG_RIP, rip)

    def push(self, value):
        rsp = self.uc.reg_read(UC_X86_REG_RSP) - 8
        self.uc.reg_write(UC_X86_REG_RSP, rsp)
        self.uc.mem_write(rsp, struct.pack('<Q', value))
        self.data(rsp, 8, True)

    def armed(self, *kinds):
        """Whether breakpoint 0, the only one the guest uses in a case that hits, is on and of a kind."""
        return bool(self.dr[7] & 1) and (self.dr[7] >> 16 & 3) in kinds

    def data(self, address, size, write):
        length = LENGTH[self.dr[7] >> 18 & 3]
        if self.armed(*((1, 3) if write else (3,))) and address < self.dr[0] + length and self.dr[0] < address + size:
            self.pending |= 1

    def frame(self, target, rip, flags):
        rsp = self.uc.reg_read(UC_X86_REG_RSP)
        self.uc.reg_write(UC_X86_REG_RSP, rsp & ~15)
        for value in (0x10, rsp, flags, 0x08, rip):
            self.push(value)
        self.go(target)

    def debug(self, rip, cause):
        self.pending = 0
        self.dr[6] = self.dr[6] & ~0xf | cause
        if 'gd-stays' not in self.defects:
            self.dr[7] &= ~GD
        self.rf = False
        self.frame(self.at['DrpDb'], rip, 2)

    def leave(self, address, code):
        """An exit: what the board sees and what is lost there."""
        self.exits.append((code, address, self.rf))
        if code == 0x400 and 'rf-lost' in self.defects:
            self.rf = False
        if self.held and 'held-lost' in self.defects:
            self.pending = 0

    def instruction(self, uc, address, size, data):
        try:
            self.step(address, bytes(uc.mem_read(address, size if 0 < size <= 15 else 3)))
        except Exception as error:  # an exception must not vanish in the callback
            self.error = error
            uc.emu_stop()

    def step(self, address, raw):
        self.count += 1
        assert self.count < 20000, 'the guest does not end'
        if self.pending and not self.held:
            return self.debug(address, self.pending)
        if self.armed(0) and address == self.dr[0] and (not self.rf or 'rf-ignored' in self.defects):
            return self.debug(address, 1)
        if TRAP_PAGES <= address < TRAP_PAGES + 0xc000 and address & ~0xfff not in self.executable:
            self.leave(address, 0x400)
            self.executable.add(address & ~0xfff)
            if self.armed(0) and address == self.dr[0] and not self.rf:
                return self.debug(address, 1)
        if self.stray == self.count:
            self.stray_rip = address
            return self.frame(self.at['DrpTrap'], address, 2)
        rax = self.uc.reg_read(UC_X86_REG_RAX)
        was_held, self.held = self.held, False
        flags, self.rf = self.rf, False
        if raw[:2] in (b'\x0f\x21', b'\x0f\x23'):                        # MOV RAX.. from DR, MOV DR from RAX..
            if self.dr[7] & GD:
                return self.debug(address, BD)
            number, register = raw[2] >> 3 & 7, raw[2] & 7
            if raw[1] == 0x23:
                if 'dr-lost' not in self.defects or number > 3:
                    self.dr[number] = self.uc.reg_read(GPR[register]) if register < 4 else self.other(raw)
            else:
                assert register < 4, raw.hex()
                self.uc.reg_write(GPR[register], self.dr[number] if 'dr-lost' not in self.defects or number > 3 else 0)
            return self.go(address + 3)
        if raw[:1] in (b'\x41', b'\x44', b'\x45', b'\x49') and raw[1:3] in (b'\x0f\x21', b'\x0f\x23'):
            assert not self.dr[7] & GD
            number, register = raw[3] >> 3 & 7, UC_X86_REG_R8 + (raw[3] & 7)
            assert raw[0] in (0x41, 0x49), raw.hex()                     # REX.B: the general register is R8..R15
            if raw[2] == 0x23:
                if 'dr-lost' not in self.defects or number > 3:
                    self.dr[number] = self.uc.reg_read(register)
            else:
                self.uc.reg_write(register, self.dr[number] if 'dr-lost' not in self.defects or number > 3 else 0)
            return self.go(address + 4)
        if raw == b'\x0f\x20\xe0':                                       # MOV RAX, CR4
            self.leave(address, 0x04)
            self.uc.reg_write(UC_X86_REG_RAX, self.cr4)
            return self.go(address + 3)
        if raw == b'\x0f\x22\xe0':                                       # MOV CR4, RAX
            self.leave(address, 0x14)
            self.cr4 = rax
            return self.go(address + 3)
        if raw == b'\x0f\xa2':                                           # CPUID
            self.held, self.rf = was_held, flags
            self.leave(address, 0x72)
            self.held = self.rf = False
            for register in GPR:
                self.uc.reg_write(register, 0)
            return self.go(address + 2)
        if raw == b'\xec':                                               # IN AL, DX: completed by the board
            assert self.armed(2) and self.cr4 & DE and self.uc.reg_read(UC_X86_REG_RDX) == 0x3fd
            assert self.dr[0] == 0x3fd or 'dr-lost' in self.defects
            self.leave(address, 0x7b)
            return self.go(address + 1)
        if raw[:2] == b'\x41\x8e':                                       # MOV SS, [R15+disp32]
            assert raw[2] == 0x97, raw.hex()
            selector = self.uc.reg_read(UC_X86_REG_R15) + struct.unpack_from('<i', raw, 3)[0]
            assert struct.unpack('<H', self.uc.mem_read(selector, 2))[0] == 0x10
            self.data(selector, 2, False)
            self.held = True
            return self.go(address + 7)
        if raw == b'\xcd\x50':                                           # INT 50h
            return self.frame(self.at['DrpSoft'], address + 2, 2)
        if raw == b'\x48\xcf':                                           # IRETQ
            rsp = self.uc.reg_read(UC_X86_REG_RSP)
            rip, _, saved, back, _ = struct.unpack('<5Q', self.uc.mem_read(rsp, 40))
            self.uc.reg_write(UC_X86_REG_RSP, back)
            self.rf = bool(saved & RF)
            return self.go(rip)
        if raw == b'\x0f\x01\xd9':                                       # VMMCALL
            return self.vmmcall(address)
        return None

    def other(self, raw):
        raise AssertionError('MOV DR from an unexpected register: ' + raw.hex())

    def vmmcall(self, address):
        command, rcx, rdx, r8, r9, r10 = self.get(UC_X86_REG_RAX, UC_X86_REG_RCX, UC_X86_REG_RDX, UC_X86_REG_R8,
                                                  UC_X86_REG_R9, UC_X86_REG_R10)
        assert not self.dr[7] & 0xff or command == TRAP, 'a command with a breakpoint armed'
        if command == CASE:
            self.exits.clear()
            if rcx & KEEP_BIT:
                self.uc.reg_write(UC_X86_REG_RDX, 0x455 if self.arm_keep(rcx) else 0x400)
        self.calls.append((command, rcx, rdx, r8, r9, r10))
        if command in (DONE, TRAP):
            self.uc.emu_stop()
        self.go(address + 3)

    @staticmethod
    def arm_keep(word):
        return (word & 0xff) in (2, 4, 6)

    def results(self):
        """{case word: (count, wanted RIP, [(RIP, RFLAGS, DR6, DR7)..])} of the breakpoint cases."""
        out, word, hits = {}, None, []
        for command, rcx, rdx, r8, r9, r10 in self.calls:
            if command == CASE:
                word, hits = rcx, []
            elif command == HIT:
                hits.append((rdx, r8, r9, r10))
                assert rcx == len(hits)
            elif command == END:
                out[word] = (rcx, rdx, hits)
        return out


def expect(guest, **counts):
    """Every breakpoint case ran and reported the count of the honest processor or the one named here."""
    results = guest.results()
    assert set(results) == {n | how for n in range(len(BREAKS)) for how in (0, NATIVE)}, sorted(results)
    for word, (count, want, hits) in results.items():
        name = BREAKS[word & 0xff]
        wanted = counts.get(name.replace('-', '_'), 0 if name == 'IO' else 1)
        assert count == wanted, (name, word, count, wanted)
        assert len(hits) == min(count, 4), (name, hits)
        for rip, flags, dr6, dr7 in hits:
            assert rip == want, (name, hex(rip), hex(want))
            assert not flags & RF and dr6 & 0x600f == (BD if name == 'GD' else 1), (name, hex(flags), hex(dr6))
            assert dr7 & 0xff == (0 if name == 'GD' else 1), (name, hex(dr7))
    assert guest.calls[-1][0] == DONE


def main():
    why = assemble(SRC, OBJ)
    if why:
        print(why)
        return 1
    text, names = load_coff(OBJ.read_bytes(), 'DrpStart', 'DrpEnd')
    header, source = HEADER.read_text(encoding='utf-8'), SRC.read_text(encoding='ascii')
    listed = re.search(r'stock_drp_break_names\[StockDrpBreaks\] = \{([^}]*)\}', header).group(1)
    assert tuple(re.findall(r'"([^"]+)"', listed)) == BREAKS
    assert re.search(r'KEEP_VALUE\s+EQU\s+2A0000001000h', source) and 'STOCK_DRP_GUEST(n) (UINT64_C(0x2a0000001000)' in header
    assert re.search(r'StockDrpKeeps = 7\b', header) and re.search(r'KEEPS\s+EQU\s+7\b', source)

    honest = Guest(text, names).run()
    expect(honest)
    order = [call[1] for call in honest.calls if call[0] == CASE]
    assert order == ([KEEP_BIT | n for n in range(7)] + list(range(9)) + [NATIVE | n for n in range(9)] + [NATIVE | 9, 9])
    kept = [call[1:5] for call in honest.calls if call[0] == KEEP]
    assert kept == [tuple(0x2a0000001000 + 0x1000 * n for n in range(4))] * 7
    assert honest.cr4 == 0x20 and honest.dr[7] == 0x400

    lost = Guest(text, names, ['rf-lost']).run()
    expect(lost, INSN_PAGE=2)
    expect(Guest(text, names, ['rf-ignored']).run(), INSN=4, INSN_EXIT=4, INSN_PAGE=4)
    expect(Guest(text, names, ['held-lost']).run(), SS_EXIT=0)
    empty = Guest(text, names, ['dr-lost']).run()
    assert [call[1:5] for call in empty.calls if call[0] == KEEP] == [(0, 0, 0, 0)] * 7
    assert all(not count for word, (count, _, _) in empty.results().items() if word & 0xff != 9)

    stuck = Guest(text, names, ['gd-stays']).run()
    assert stuck.calls[-1][0] == TRAP and [c[1] for c in stuck.calls if c[0] == CASE][-1] == NATIVE | 9
    assert len(stuck.results()) == 18
    stray = Guest(text, names, stray=200).run()
    assert stray.calls[-1][:2] == (TRAP, stray.stray_rip)
    print('stock dr probe guest: PASS')
    return 0


if __name__ == '__main__':
    sys.exit(main())
