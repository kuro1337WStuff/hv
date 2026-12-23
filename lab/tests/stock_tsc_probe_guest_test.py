"""Run the TSC probe guest (firmware/tsc_probe_guest.asm, as ml64 assembles it) in an emulator.

The test plays the hypervisor: it answers the guest's VMMCALLs, supplies the values RDTSC returns,
records the stores to the local APIC page and delivers the timer interrupt when a scenario says so.
Checked: the commands and their registers, that the value handed back is the fenced first reading
and the pair difference the least of sixteen, that the loop without exits executes nothing that
would exit, that the RDTSC loops end on the handler's flag or on the bound, that a late edge is
taken before the next case, and that any other vector reports its frame.

Input: build/tsc_probe_guest_test.obj, assembled here when ml64 is on PATH:
  ml64 /nologo /c /Fobuild\\tsc_probe_guest_test.obj firmware\\tsc_probe_guest.asm
Needs unicorn. No firmware image, no VM.
"""
import pathlib
import re
import shutil
import struct
import subprocess
import sys

from unicorn import Uc, UcError, UC_ARCH_X86, UC_HOOK_CODE, UC_HOOK_MEM_WRITE, UC_MODE_64
from unicorn.x86_const import (UC_X86_REG_EFLAGS, UC_X86_REG_R8, UC_X86_REG_R9, UC_X86_REG_R15, UC_X86_REG_RAX,
                               UC_X86_REG_RBX, UC_X86_REG_RCX, UC_X86_REG_RDX, UC_X86_REG_RIP, UC_X86_REG_RSP)

SRC = pathlib.Path('firmware/tsc_probe_guest.asm')
HEADER = pathlib.Path('firmware/stock_tsc_probe.h')
OBJ = pathlib.Path('build/tsc_probe_guest_test.obj')
NAMES = ('TscStart', 'TscEnd', 'TscTimer', 'TscTrap', 'TscGates', 'TscGatesEnd')
CODE, STACK, APIC = 0x1000000, 0x1100000, 0xfee00000
READ, READ_DONE, TIMER, TIMER_DONE, DONE, TRAP = 1, 2, 3, 4, 5, 6
VECTOR_LVT = 0x42
IF = 0x200


def assemble(src=SRC, obj=OBJ):
    """Assemble `src`, or accept a current `obj` without ml64; None, or why neither works."""
    if shutil.which('ml64'):
        obj.parent.mkdir(exist_ok=True)
        done = subprocess.run(['ml64', '/nologo', '/c', f'/Fo{obj}', str(src)], capture_output=True, text=True)
        if done.returncode:
            return 'ml64 failed: ' + done.stdout + done.stderr
    elif not obj.is_file() or obj.stat().st_mtime < src.stat().st_mtime:
        return f'{obj} missing or older than {src} and ml64 is not on PATH (see the file comment)'
    return None


def load_coff(blob, first, last):
    """(.text bytes, {name: offset in .text}) of an x64 COFF object. A relocation in .text must be a
    REL32 with both ends between the labels `first` and `last`: that distance is the same in the
    linked image and in the guest's copy. It is resolved here as the linker does it."""
    machine, sections, _, symtab, symbols, optional, _ = struct.unpack_from('<HHIIIHH', blob, 0)
    assert machine == 0x8664 and not optional, 'not an x64 COFF object'
    strings = symtab + 18 * symbols
    text, number, relocations = None, 0, ()
    for index in range(sections):
        header = 20 + 40 * index
        name = blob[header:header + 8].rstrip(b'\0')
        size, raw = struct.unpack_from('<II', blob, header + 16)
        if name.startswith(b'.text'):
            text, number = bytearray(blob[raw:raw + size]), index + 1
            table, count = struct.unpack_from('<I', blob, header + 24)[0], struct.unpack_from('<H', blob, header + 32)[0]
            relocations = [struct.unpack_from('<IIH', blob, table + 10 * n) for n in range(count)]
    names, targets, i = {}, {}, 0
    while i < symbols:
        short, value, section, _, _, aux = struct.unpack_from('<8sIhHBB', blob, symtab + 18 * i)
        if short[:4] == b'\0\0\0\0':
            start = strings + struct.unpack_from('<I', short, 4)[0]
            name = blob[start:blob.index(b'\0', start)].decode()
        else:
            name = short.rstrip(b'\0').decode()
        if section == number:
            names[name] = targets[i] = value
        i += 1 + aux
    low, high = names[first], names[last]
    for at, symbol, kind in relocations:
        assert kind == 4 and low <= at < high and low <= targets.get(symbol, -1) < high, \
            'the blob is copied as it is: this relocation would be wrong in the guest'
        addend = struct.unpack_from('<i', text, at)[0]
        struct.pack_into('<i', text, at, targets[symbol] + addend - (at + 4))
    return bytes(text), names


class Guest:
    """One run of the blob. `plan` gives per timer case the loop turns to offer and when to interrupt:
    at the `at`-th instruction of kind `on` ('rdtsc' or 'spin'), or None."""

    def __init__(self, text, names, plan, turns, late=(), trap_at=None):
        self.names, self.plan, self.turns, self.late, self.trap_at = names, plan, turns, late, trap_at
        self.blob = text[names['TscStart']:names['TscEnd']]
        self.handler = CODE + names['TscTimer'] - names['TscStart']
        self.calls, self.apic, self.events, self.taken = [], [], [], []
        self.case = self.phase = None
        self.value, self.step = 5000, []
        self.pairs = [50, 40, 30, 90, 41, 7, 12, 99, 8, 60, 33, 9, 70, 21, 11, 45]
        self.count = 0
        uc = self.uc = Uc(UC_ARCH_X86, UC_MODE_64)
        uc.mem_map(CODE, 0x1000)
        uc.mem_map(STACK, 0x1000)
        uc.mem_map(APIC, 0x1000)
        uc.mem_write(CODE, self.blob)
        uc.reg_write(UC_X86_REG_RBX, APIC)
        uc.reg_write(UC_X86_REG_RSP, STACK + 0x1000)
        uc.hook_add(UC_HOOK_CODE, self.instruction)
        uc.hook_add(UC_HOOK_MEM_WRITE, self.store, begin=APIC, end=APIC + 0xfff)

    def store(self, uc, access, address, size, value, data):
        assert size == 4, 'the board decodes a 32-bit store'
        self.apic.append((address - APIC, value & 0xffffffff))
        self.events.append(('apic', address - APIC, self.phase))

    def push(self, value):
        rsp = self.uc.reg_read(UC_X86_REG_RSP) - 8
        self.uc.reg_write(UC_X86_REG_RSP, rsp)
        self.uc.mem_write(rsp, struct.pack('<Q', value))

    def pop(self):
        rsp = self.uc.reg_read(UC_X86_REG_RSP)
        self.uc.reg_write(UC_X86_REG_RSP, rsp + 8)
        return struct.unpack('<Q', self.uc.mem_read(rsp, 8))[0]

    def interrupt(self, target, resume):
        flags, rsp = self.uc.reg_read(UC_X86_REG_EFLAGS), self.uc.reg_read(UC_X86_REG_RSP)
        for value in (0x10, rsp, flags, 0x08, resume):
            self.push(value)
        self.uc.reg_write(UC_X86_REG_EFLAGS, flags & ~IF)
        self.uc.reg_write(UC_X86_REG_RIP, target)
        self.taken.append((self.case, self.phase))

    def rdtsc(self):
        value = self.value
        self.value += self.step.pop(0) if self.step else 100
        self.uc.reg_write(UC_X86_REG_RAX, value & 0xffffffff)
        self.uc.reg_write(UC_X86_REG_RDX, value >> 32)

    def instruction(self, uc, address, size, data):
        self.count += 1
        assert self.count < 200000, 'the guest does not end'
        raw = bytes(uc.mem_read(address, size if size <= 15 else 3))  # no size for VMMCALL: not decoded here
        flags = uc.reg_read(UC_X86_REG_EFLAGS)
        timer = self.plan.get(self.case) if self.phase == 'loop' else None
        if address == self.handler:
            self.events.append(('handler', 0, self.phase))
        if raw == b'\x0f\x01\xd9':                                  # VMMCALL
            self.vmmcall()
            uc.reg_write(UC_X86_REG_RIP, address + 3)
        elif raw == b'\x0f\x31':                                    # RDTSC
            self.events.append(('rdtsc', 0, self.phase))
            self.rdtsc()
            uc.reg_write(UC_X86_REG_RIP, address + 2)
            if timer and timer[0] == 'rdtsc':
                self.seen += 1
                if self.seen == timer[1]:
                    assert flags & IF
                    self.interrupt(self.handler, address + 2)
        elif raw == b'\x48\xcf':                                    # IRETQ
            resume, _, saved, rsp, _ = self.pop(), self.pop(), self.pop(), self.pop(), self.pop()
            uc.reg_write(UC_X86_REG_RSP, rsp)
            uc.reg_write(UC_X86_REG_EFLAGS, saved)
            uc.reg_write(UC_X86_REG_RIP, resume)
        elif raw == b'\xfb':                                        # STI
            self.phase = 'window' if self.phase == 'done' else 'loop'
        elif raw == b'\xfa':                                        # CLI
            self.phase = None if self.phase == 'window' else 'left'
        elif raw == b'\x90' and self.phase == 'window' and self.case in self.late:
            self.late = [c for c in self.late if c != self.case]
            assert flags & IF
            self.interrupt(self.handler, address)
        elif timer and timer[0] == 'spin' and raw[:2] == b'\x48\xff':   # DEC RCX of a loop
            self.seen += 1
            if self.seen == timer[1]:
                self.interrupt(self.handler, address)
        elif self.trap_at == self.count:
            self.trap_rip = address
            self.interrupt(CODE + self.names['TscTrap'] - self.names['TscStart'], address)

    def vmmcall(self):
        uc = self.uc
        command = uc.reg_read(UC_X86_REG_RAX)
        rcx, rdx, r8 = (uc.reg_read(r) for r in (UC_X86_REG_RCX, UC_X86_REG_RDX, UC_X86_REG_R8))
        self.events.append(('vmmcall', command, self.phase))
        if command == READ:
            self.case, self.value, self.step = rcx, 5000 + 1000000 * rcx, [100]
            for difference in self.pairs:
                self.step += [difference, 100]
            self.calls.append((command, rcx))
        elif command == READ_DONE:
            self.calls.append((command, rdx, r8))
        elif command == TIMER:
            self.case, self.seen = rcx, 0
            uc.reg_write(UC_X86_REG_RDX, self.turns)
            uc.reg_write(UC_X86_REG_R8, 700 + rcx)
            uc.reg_write(UC_X86_REG_R9, VECTOR_LVT + 0x100 * rcx)
            self.phase = None
            self.calls.append((command, rcx))
        elif command == TIMER_DONE:
            self.calls.append((command, rcx, rdx))
            self.phase = 'done'
        else:
            self.calls.append((command, rcx) if command == TRAP else (command,))
            if command in (DONE, TRAP):
                uc.emu_stop()

    def run(self):
        self.uc.emu_start(CODE, CODE + len(self.blob))
        return self


def armed_vector():
    """STOCK_TSC_VECTOR: what the board puts into the guest's LVT timer register."""
    found = re.search(r'^#define STOCK_TSC_VECTOR\s+0x([0-9A-Fa-f]+)u', HEADER.read_text(encoding='utf-8'), re.M)
    assert found, 'STOCK_TSC_VECTOR not found in the header'
    return int(found.group(1), 16)


def check(text, names):
    gates = struct.unpack_from('<4I', text, names['TscGates'])
    assert names['TscGatesEnd'] - names['TscGates'] == 16
    # the guest's one timer gate is the vector the board arms: any other would end in TSC PROBE TRAP
    assert gates == (armed_vector(), names['TscTimer'] - names['TscStart'],
                     0xffffffff, names['TscTrap'] - names['TscStart']), gates
    assert names['TscEnd'] - names['TscStart'] <= 4096, 'one code page'

    turns = 40
    # honest board: the handler runs only in the trapped loop, at the fifth exit
    guest = Guest(text, names, {1: ('rdtsc', 5)}, turns).run()
    reads = [(READ, 0), (READ_DONE, 5000, 7), (READ, 1), (READ_DONE, 1005000, 7), (READ, 2), (READ_DONE, 2005000, 7)]
    assert guest.calls[:6] == reads, guest.calls[:6]
    assert guest.calls[6:] == [(TIMER, 0), (TIMER_DONE, 0, 0), (TIMER, 1), (TIMER_DONE, 1, turns - 4),
                               (TIMER, 2), (TIMER_DONE, 0, 0), (DONE,)], guest.calls[6:]
    assert guest.apic == [(0xf0, 0x1ff), (0x3e0, 0xb),
                          (0x320, 0x42), (0x380, 700), (0x380, 0),
                          (0x320, 0x142), (0x380, 701), (0xb0, 0), (0x380, 0),
                          (0x320, 0x242), (0x380, 702), (0x380, 0)], guest.apic
    looped = [event for event in guest.events if event[2] == 'loop']
    assert [e[0] for e in looped] == ['rdtsc'] * 5 + ['handler', 'apic'] + ['rdtsc'] * turns, looped

    # the loop without exits: from STI to CLI nothing that would leave guest mode
    spin = Guest(text, names, {}, turns)
    spin.run()
    first = spin.events.index(('vmmcall', TIMER, None))
    second = spin.events.index(('vmmcall', TIMER_DONE, 'left'))
    assert [e[:2] for e in spin.events[first + 1:second]] == [('apic', 0x320), ('apic', 0x380)], \
        spin.events[first:second]

    # an edge inside the spin loop is seen there; a late one is taken before the next case, whose flag starts at 0
    guest = Guest(text, names, {0: ('spin', 3)}, turns, late=[1]).run()
    done = [c for c in guest.calls if c[0] == TIMER_DONE]
    assert done == [(TIMER_DONE, 1, turns - 3), (TIMER_DONE, 0, 0), (TIMER_DONE, 0, 0)], done
    assert guest.taken == [(0, 'loop'), (1, 'window')], guest.taken

    # any other vector: the frame's top (the interrupted RIP) comes back, and nothing follows
    guest = Guest(text, names, {}, turns, trap_at=4)
    guest.run()
    assert guest.calls == [(TRAP, guest.trap_rip)], guest.calls


def main():
    failure = assemble()
    if failure:
        print('FAIL: ' + failure)
        return 1
    text, names = load_coff(OBJ.read_bytes(), 'TscStart', 'TscEnd')
    missing = [name for name in NAMES if name not in names]
    if missing:
        print(f'FAIL: symbols missing: {missing}')
        return 1
    try:
        check(text, names)
    except (AssertionError, UcError) as error:
        import traceback
        traceback.print_exc()
        print(f'FAIL: {error}')
        return 1
    print('TSC probe guest: PASS (reads, pair difference, three timer loops, late edge, unexpected vector)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
