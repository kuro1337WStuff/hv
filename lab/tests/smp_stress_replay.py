"""Run the stress guest for several processors (firmware/smp_stress_guest.asm,
image built by firmware/smp_stress.h) with Unicorn, as two to eight virtual
processors over one memory, against a small model of the stock board.

Run from the worktree root inside a vcvars64 prompt:
    python -B lab/tests/smp_stress_replay.py
The test assembles the guest with ml64 and builds a small program with cl that
links it, calls smp_stress_build and writes the image. Everything it writes is
under build/.

The model: COM1; CPUID leaf 1 and the board's exit count over the diagnostic
wire; the guest TSC; one local APIC per vCPU with INIT, STARTUP, fixed and NMI
messages, one request bit per vector; HLT with wake; the trap of a single step
and the NMI as events that the next entry of the vCPU carries, a kick that ends
such an entry, and the board's count of them; INIT to a vCPU that runs or is
halted, and its start through either start page; one nested table (a page
is writable and not executable until the first fetch, then read+execute until
a store, then all three) and for each vCPU the rights it has cached: a change
is one exit of every other running vCPU and a flush of all of them, a fault
that the table grants already is flushed and tried again. A fault is handled
in the vCPU's next turn, so that another one can take the same fault before.
An entry with an event is met by a kick when another vCPU sends the vCPU a
message or changes the table between the exit and that entry; every second such
delivery is reported as interrupted and made again at the entry after it.
The vCPUs run in turn, each for a number of instructions the schedule gives or
until it exits; an interrupt is taken where a turn begins.

It cannot show: anything of the hypervisor's own code, which this model
replaces, its MMIO decoder included; two processors running at the same time,
weak ordering or a lock; a real TLB; how late a kick or a wake arrives; real
time; whether a platform loses an event at a kick, or how often the two meet
there. That the board takes its three named stops where the guest's comment says
rests on test_first_change_meets_running_vcpus: there every other vCPU stays in
a loop without an exit.
"""
import ctypes
import itertools
import random
import re
import struct
import sys
import unittest
from pathlib import Path

import unicorn as uc
from unicorn import x86_const as x

from smp_fixture_replay import APIC, PAGE, Stop, run

BLOCK, BLOCKS = 0x1000000, 0x400000     # smp_stress.h: SS_G_BASE, both 2 MiB blocks
LATE_PAGE, START_PAGE = 0x8000, 0x9000  # smp_fixture.h
P_MAIL, P_AREA, P_TOUCH, P_CODE, P_EVENT = 6, 8, 24, 88, 128    # smp_stress.h, SS_P_
RACE = BLOCK + 0x200000
A_STEP, A_ASLEEP, A_AT, A_STARTS = 0x08, 0x28, 0x40, 0x68   # smp_stress_guest.asm: a vCPU's record
M_PART, M_FAILED, M_GO = 0x58, 0x88, 0x100          # and the mailbox
P_SHARED = 0x100
LONE_ROUNDS, RUN_ROUNDS, SLEEP_TURNS, RACE_ROUNDS = 32, 256, 16, 128
EVENT_PAGES, EVENT_RUNS, RUN_STEPS, RUN_NMIS, NUDGE = 0x180, 64, 16, 8, 0x70
EQUAL_ROUNDS, EQUAL, WAKE, AWAY = 16, 0x80, 0x90, 0xA0
DB, NMI = 1, 2                          # the vectors of the two events
DR6_INIT = 0xFFFF0FF0
OLD_STATE = {0: x.UC_X86_REG_R9, 0xC2: x.UC_X86_REG_CR2, 0xD6: x.UC_X86_REG_DR6}    # AT of the OLD-STATE case
TICKS = 25                              # guest TSC ticks per instruction of a turn
REMAP = 64                              # changes of the table between two new mappings, see Board.fault
RWX = {'rw': uc.UC_PROT_READ | uc.UC_PROT_WRITE, 'rx': uc.UC_PROT_READ | uc.UC_PROT_EXEC, 'rwx': uc.UC_PROT_ALL}
WIRE_ASK, WIRE_OK, WIRE_NO = 0x4856523353454E54, 0x4856523341435054, 0x4856523352454A54

BUILD = Path('build')
ASM = Path('firmware/smp_stress_guest.asm')

# Writes the image: rip, rsp, cr3, cr4, cr0, efer, rflags, rbx, gdt base, gdt
# limit, idt base, idt limit, pages, the offsets of SsApStart, SsApLate and
# SsTurns and the blob's size, then the first block and the two start pages. With
# the argument "refuse" it checks that bad arguments write nothing.
DUMPER = r'''
#include <stdio.h>
#include <string.h>
#include <malloc.h>
#include "smp_stress.h"
extern const uint8_t SsStart[], SsEnd[], SsApStart[], SsApLate[], SsTurns[];
extern const SmpFixtureGate SsGates[], SsGatesEnd[];
extern const uint32_t SsBlobMax;
int main(int argc, char **argv)
{
    const size_t bytes=(size_t)(SsEnd-SsStart), count=(size_t)(SsGatesEnd-SsGates);
    const size_t ap=(size_t)(SsApStart-SsStart), late=(size_t)(SsApLate-SsStart), pages=smp_stress_pages(bytes);
    uint8_t *block=_aligned_malloc(pages*SF_PAGE,SF_PAGE), *low=_aligned_malloc(2*SF_PAGE,SF_PAGE);
    SmpFixtureCpu cpu;
    if (argc!=2 || !pages || !block || !low) return 2;
    if (!strcmp(argv[1],"refuse")) {
        SmpFixtureGate two[2]={{SF_GATE_DEFAULT,0},{SF_GATE_DEFAULT,0}}, wide[2]={{256,0},{SF_GATE_DEFAULT,0}};
        memset(block,0xab,pages*SF_PAGE); memset(low,0xab,2*SF_PAGE);
        if (smp_stress_build(block,low,SsStart,bytes,SsGates,count,bytes,late,&cpu) ||
            smp_stress_build(block,low,SsStart,bytes,SsGates,count,ap,bytes,&cpu) ||
            smp_stress_build(block,low,SsStart,bytes,SsGates,count,ap,ap,&cpu) ||
            smp_stress_build(block,low,SsStart,bytes,SsGates,count-1,ap,late,&cpu) ||
            smp_stress_build(block,low,SsStart,bytes,two,2,ap,late,&cpu) ||
            smp_stress_build(block,low,SsStart,bytes,wide,2,ap,late,&cpu) ||
            smp_stress_build(block,low+1,SsStart,bytes,SsGates,count,ap,late,&cpu) ||
            smp_stress_build(block+1,low,SsStart,bytes,SsGates,count,ap,late,&cpu) ||
            smp_stress_build(block,low,SsStart,0,SsGates,count,ap,late,&cpu) ||
            smp_stress_build(block,low,SsStart,SS_BLOB_MAX+1,SsGates,count,ap,late,&cpu)) return 3;
        for (size_t i=0;i<pages*SF_PAGE;++i) if (block[i]!=0xab) return 4;
        for (size_t i=0;i<2*SF_PAGE;++i) if (low[i]!=0xab) return 5;
        return SsBlobMax==SS_BLOB_MAX && smp_stress_pages(SS_BLOB_MAX)==SS_P_EVENT ? 0 : 6;
    }
    if (!smp_stress_build(block,low,SsStart,bytes,SsGates,count,ap,late,&cpu)) return 7;
    const uint64_t head[17]={cpu.rip,cpu.rsp,cpu.cr3,cpu.cr4,cpu.cr0,cpu.efer,cpu.rflags,cpu.rbx,
        cpu.gdt_base,cpu.gdt_limit,cpu.idt_base,cpu.idt_limit,pages,ap,late,(uint64_t)(SsTurns-SsStart),bytes};
    FILE *out=fopen(argv[1],"wb");
    if (!out || fwrite(head,8,17,out)!=17 || fwrite(block,SF_PAGE,pages,out)!=pages ||
        fwrite(low,SF_PAGE,2,out)!=2 || fclose(out)) return 8;
    return 0;
}
'''
HEAD = ('rip', 'rsp', 'cr3', 'cr4', 'cr0', 'efer', 'rflags', 'rbx', 'gdt_base', 'gdt_limit', 'idt_base',
        'idt_limit', 'pages', 'ap', 'late', 'turns', 'bytes')


def build():
    """Assemble, link and write the image: (header dict, first block, both start pages)."""
    BUILD.mkdir(exist_ok=True)
    obj, source, exe, image = (BUILD / ('smp_stress' + end) for end in ('.obj', '_dump.c', '_dump.exe', '.img'))
    run(['ml64', '/nologo', '/c', '/W3', '/WX', '/Fo%s' % obj, str(ASM)])
    source.write_text(DUMPER)
    run(['cl', '/nologo', '/std:c11', '/W4', '/WX', '/D_CRT_SECURE_NO_WARNINGS', '/Ifirmware',
         '/Fo%s\\' % BUILD, '/Fe%s' % exe, '/Tc%s' % source, str(obj)])
    run([str(exe), str(image)])
    run([str(exe), 'refuse'])
    data = image.read_bytes()
    first = 8 * len(HEAD)
    head = dict(zip(HEAD, struct.unpack_from('<%dQ' % len(HEAD), data)))
    end = first + head['pages'] * PAGE
    return head, data[first:end], data[end:]


class Vcpu:
    """One vCPU: its local APIC and, once it runs, its emulator, whose page
    rights are the translations it has cached."""

    def __init__(self, number):
        self.k = number
        self.m = None
        self.life = 'running' if number == 0 else 'wait'
        self.vector = None              # accepted STARTUP not yet applied
        self.halted = False
        self.nmi = self.blocked = False
        self.trap = False               # the trap of a step waits for the next entry
        self.completed = False          # the board completed the stepped instruction: no exit for its trap
        self.kicked = False             # a kick will end that entry
        self.open = None                # for 'idle-kick': the event of the entry that has not ended yet
        self.svr, self.icr_high = 0xFF, 0
        self.irr, self.isr = set(), set()
        self.unseen = set()             # for 'no-kick': vectors it learns of at its next exit
        self.retry = None               # (page, RIP) of a fault that was only tried again
        self.fault = None               # (access, address) of a fault not yet handled
        self.exits = 0
        self.starts = 0
        self.got = 0                    # fixed messages sent to it


class Board:
    """The model with `n` vCPUs. `schedule` gives the length of the next turn
    of vCPU k; `faults` are defects of the model; `turns` replaces the guest's
    bound of a wait."""

    def __init__(self, image, n, schedule, faults=(), turns=1 << 16):
        self.head, block, low = image
        self.n, self.schedule, self.faults = n, schedule, dict(faults)
        self.ticks = 10 ** 13
        self.text = bytearray()
        self.stop = None
        self.exits = 0
        self.kinds = {}                 # (part, kind) -> exits
        self.rights = {}
        self.changes = []               # (vCPU, page, new rights, part, exits of each other running vCPU)
        self.retried = 0
        self.merged = 0
        self.sent = 0                   # fixed messages without NUDGE, EQUAL, WAKE and AWAY
        self.refused = 0                # those to a vCPU in the INIT state, whose APIC is disabled
        self.injected = 0               # entries with a trap or an NMI
        self.met = {DB: 0, NMI: 0}      # of them, ended by a kick
        self.cut = 0                    # of those, with an interrupted delivery
        self.idled = 0                  # for 'idle-kick': kicks to a vCPU that waits without an exit
        self.wire = None                # next sequence number of the open session
        self.trapped = None
        self.memory = (ctypes.c_uint8 * BLOCKS)()
        self.low = (ctypes.c_uint8 * 0x200000)()
        ctypes.memmove(self.memory, block, len(block))
        ctypes.memmove(ctypes.addressof(self.low) + LATE_PAGE, low, 2 * PAGE)
        self.code = BLOCK + P_CODE * PAGE
        struct.pack_into('<I', self.memory, P_CODE * PAGE + self.head['turns'], turns)
        blob = block[P_CODE * PAGE:]
        # The guest's three STI; HLT, its CLI; HLT and its RDTSC: the model stops there.
        self.hlt = [self.code + m.start() + 1 for m in re.finditer(rb'[\xfa\xfb]\xf4', blob)]
        self.rdtsc = [self.code + m.start() for m in re.finditer(rb'\x0f\x31', blob)]
        # IRETQ ends the blocking of NMIs. A match inside another instruction is never reached.
        self.iret = [self.code + m.start() for m in re.finditer(rb'\x48\xcf', blob)]
        assert len(self.hlt) == 4 and len(self.rdtsc) == 1, (self.hlt, self.rdtsc)
        self.shadowed = {address for address in self.hlt if blob[address - self.code - 1] == 0xFB}
        # ss_spin, the loop of every wait: CMP [RDI], RSI; JAE up to its RET.
        spin = [self.code + m.start() for m in re.finditer(rb'\x48\x39\x37\x73', blob)]
        assert len(spin) == 1, spin
        self.spin = range(spin[0], spin[0] + 0x1E)
        # ss_stepped_end, behind the eight pairs of CPUID and NOP of ss_steps.
        steps = [self.code + m.end() for m in re.finditer(rb'(?:\x0f\xa2\x90){8}', blob)]
        assert len(steps) == 1, steps
        self.stepped, self.dropped = steps[0], 0
        self.vcpus = [Vcpu(k) for k in range(n)]
        m = self.engine(self.vcpus[0], self.head['gdt_base'], self.head['gdt_limit'], 8)
        m.reg_write(x.UC_X86_REG_IDTR, (0, self.head['idt_base'], self.head['idt_limit'], 0))
        for reg, name in ((x.UC_X86_REG_RIP, 'rip'), (x.UC_X86_REG_RSP, 'rsp'), (x.UC_X86_REG_EFLAGS, 'rflags'),
                          (x.UC_X86_REG_RBX, 'rbx')):
            m.reg_write(reg, self.head[name])

    # ---- memory ----
    def word(self, address):
        """A quadword of the guest's blocks."""
        return struct.unpack_from('<Q', self.memory, address - BLOCK)[0]

    def mail(self, offset):
        return self.word(BLOCK + P_MAIL * PAGE + offset)

    def area(self, k, offset):
        return self.word(BLOCK + (P_AREA + k) * PAGE + offset)

    def map_memory(self, m, first=0):
        """Give the emulator `m` the shared memory from the address `first` on
        with the table's rights, one region for each run of pages with the same
        ones."""
        for base, memory in ((0, self.low), (BLOCK, self.memory)):
            pages = range(max(base, first), base + len(memory), PAGE)
            for right, run_of in itertools.groupby(pages, lambda page: self.rights.get(page, 'rw')):
                run_of = list(run_of)
                m.mem_map_ptr(run_of[0], len(run_of) * PAGE, RWX[right], ctypes.addressof(memory) + run_of[0] - base)

    def engine(self, v, gdt, limit, cs):
        """A 64-bit emulator for `v` on the guest's tables."""
        m = v.m = uc.Uc(uc.UC_ARCH_X86, uc.UC_MODE_64)
        self.map_memory(m)
        m.mmio_map(APIC, PAGE, lambda m, o, s, u: self.apic_read(o), None,
                   lambda m, o, s, value, u: self.apic_write(v, o, s, value), None)
        m.reg_write(x.UC_X86_REG_GDTR, (0, gdt, limit, 0))
        m.reg_write(x.UC_X86_REG_CR4, self.head['cr4'])
        m.reg_write(x.UC_X86_REG_CR3, self.head['cr3'])
        m.msr_write(0xC0000080, self.head['efer'])
        m.reg_write(x.UC_X86_REG_CR0, self.head['cr0'])
        for reg in (x.UC_X86_REG_SS, x.UC_X86_REG_DS, x.UC_X86_REG_ES):
            m.reg_write(reg, 0x10)
        m.reg_write(x.UC_X86_REG_CS, cs)
        m.hook_add(uc.UC_HOOK_INSN, lambda m, u: self.cpuid(v), None, 1, 0, x.UC_X86_INS_CPUID)
        m.hook_add(uc.UC_HOOK_INSN, lambda m, port, size, value, u: self.out(v, port, size, value), None, 1, 0,
                   x.UC_X86_INS_OUT)
        m.hook_add(uc.UC_HOOK_MEM_WRITE_PROT | uc.UC_HOOK_MEM_FETCH_PROT, self.on_protected)
        m.hook_add(uc.UC_HOOK_INTR, lambda m, number, u: self.on_exception(v, number))
        for address in self.hlt + self.rdtsc:
            m.hook_add(uc.UC_HOOK_CODE, self.on_trapped, None, address, address)
        for address in self.iret:
            m.hook_add(uc.UC_HOOK_CODE, lambda m, a, s, u: self.on_iret(v), None, address, address)
        return m

    def on_protected(self, m, access, address, size, value, user):
        self.trapped = ('fault', 'fetch' if access == uc.UC_MEM_FETCH_PROT else 'store', address)
        return False

    def on_trapped(self, m, address, size, user):
        self.trapped = ('instruction', address)
        m.emu_stop()

    def on_iret(self, v):
        """The IRET of an NMI handler is an exit of the board, which ends the
        entry that carried the NMI."""
        if v.blocked:
            v.blocked, v.open = False, None

    def on_exception(self, v, number):
        """The trap of a step. TF counts as it was when the instruction began,
        so the POPFQ that clears it has a trap too (AMD APM vol. 2, 24593 Rev.
        3.46, section 3.1.6, physical p. 516)."""
        if number == DB:
            if not v.completed:
                self.exit(v, 'db')
            v.trap, v.completed = True, False
            v.m.emu_stop()
            return
        raise Stop('EXCEPTION %d on vCPU %d at %x' % (number, v.k, v.m.reg_read(x.UC_X86_REG_RIP)))

    # ---- exits ----
    def exit(self, v, kind):
        """Book one #VMEXIT of `v`."""
        self.exits += 1
        v.exits += 1
        v.open = None
        key = (self.mail(M_PART), kind)
        self.kinds[key] = self.kinds.get(key, 0) + 1
        self.request(v, v.unseen)
        v.unseen = set()

    def request(self, v, vectors):
        """Set request bits of `v`; two equal ones become one. One in service
        does not count for that (AMD APM vol. 2, 24593 Rev. 3.46, section
        16.6.3, physical p. 1142)."""
        self.merged += len(vectors & (v.irr | v.isr - {EQUAL}) - {NUDGE})
        if 'drop-in-service' in self.faults:
            vectors = vectors - v.isr
        v.irr |= vectors

    def meet(self, v):
        """Whether a kick sent to `v` now meets an entry with an event. With
        'idle-kick' none ever does; but the entry that carried the event lasts
        until the next exit, and the board counts a kick that ends it while the
        vCPU waits at the barrier behind its run."""
        if 'idle-kick' in self.faults:
            if v.m and not v.halted and not self.area(v.k, A_AT) and v.m.reg_read(x.UC_X86_REG_RIP) in self.spin:
                self.idled += 1
                if v.open:
                    self.met[v.open] += 1
            v.open = None
            return False
        v.kicked = v.kicked or v.trap or v.nmi and not v.blocked
        return v.kicked

    def cpuid(self, v):
        m = v.m
        read, write = m.reg_read, m.reg_write
        self.exit(v, 'cpuid')
        v.completed = bool(self.flags(v) & 0x100)
        rax, rcx, r10 = read(x.UC_X86_REG_RAX), read(x.UC_X86_REG_RCX), read(x.UC_X86_REG_R10)
        if rax == 1 and r10 == WIRE_ASK and read(x.UC_X86_REG_R11):
            slot, sequence, good = rcx >> 58, rcx >> 36 & 0x3FFFFF, False
            if slot == 12 and not sequence and read(x.UC_X86_REG_R8) == 5 and read(x.UC_X86_REG_RDX) == 0x10:
                self.wire, value, good = 1, 0x32535348, True
            elif slot == 32 and sequence == self.wire:
                self.wire, value, good = self.wire + 1, self.exits, 'refuse-count' not in self.faults
            elif slot == 35 and sequence == self.wire and 'not-counted' not in self.faults:
                kicked = sum(count for vector, count in self.met.items() if self.faults.get('uncount') != vector)
                self.wire, value, good = self.wire + 1, (self.injected, kicked, self.cut)[rcx & 0xFFFFFFFFF], True
            write(x.UC_X86_REG_R10, WIRE_OK if good else WIRE_NO)
            write(x.UC_X86_REG_RAX, value if good else 2 ** 64 - 0x200)
            return 1
        if rax & 0xFFFFFFFF == 1:
            ident = self.faults.get('same-id', v.k) if v.k else 0
            values = 0xA40F41, ident << 24 | self.n << 16 | 0x800, 0, 1 << 28 | 1 << 9  # EAX: a machine's signature
        else:                           # stock_exit_cpuid.h; nothing reads the vendor's name
            values = {0: 6, 6: 4}.get(rax & 0xFFFFFFFF, 0), 0, 0, 0
        for reg, value in zip((x.UC_X86_REG_RAX, x.UC_X86_REG_RBX, x.UC_X86_REG_RCX, x.UC_X86_REG_RDX), values):
            write(reg, value)
        return 1

    def out(self, v, port, size, value):
        if port != 0x3F8 or size != 1:
            raise Stop('IOIO REFUSED %x' % port)
        if v.k:
            raise Stop('vCPU %d WRITES TO COM1' % v.k)
        self.exit(v, 'serial')
        self.text.append(value & 0xFF)

    def fault(self, v, access, address):
        """A nested page fault: a change of the table, or a second try."""
        page, rip = address & ~(PAGE - 1), v.m.reg_read(x.UC_X86_REG_RIP)
        right = self.rights.get(page, 'rw')
        self.exit(v, 'npf')
        if ('x' if access == 'fetch' else 'w') in right:
            if v.retry == (page, rip):
                raise Stop('NPF UNEXPLAINED REPEAT')
            v.retry = page, rip
            self.retried += 1
            v.m.mem_protect(page, PAGE, RWX[right])
            return
        v.retry = None
        others = [o for o in self.vcpus if o is not v and o.life == 'running' and o.m and not o.halted and not o.fault]
        self.changes.append((v.k, page, 'rx' if access == 'fetch' else 'rwx', self.mail(M_PART), len(others)))
        if 'nokick' in self.faults and others:
            # Nobody is asked to leave guest mode: does any vCPU do so by itself?
            for o in others:
                before, self.trapped = o.exits, None
                o.m.emu_start(o.m.reg_read(x.UC_X86_REG_RIP), 0, count=20000)
                if o.exits == before and not self.trapped:
                    raise Stop('PROCESSOR NO ANSWER %d' % o.k)
        for o in others:
            if not self.meet(o):
                self.exit(o, 'kick')
            if 'kick-nmi' in self.faults:
                o.nmi = True
        if access == 'store' and page >= RACE:
            if 'skip-store' in self.faults:         # retired without being made: both forms have 8 bytes
                del self.faults['skip-store']
                v.m.reg_write(x.UC_X86_REG_RIP, rip + 8)
            if 'undo-shared' in self.faults:
                del self.faults['undo-shared']
                struct.pack_into('<Q', self.memory, page + P_SHARED - BLOCK,
                                 self.word(page + P_SHARED) - 1 & 2 ** 64 - 1)
        self.rights[page] = right = 'rx' if access == 'fetch' else 'rwx'
        for o in self.vcpus:
            if not o.m:
                continue
            wider = right == 'rwx'
            if o is not v and self.faults.get('keep-narrow' if wider else 'keep-wide') == o.k:
                continue                            # it is not flushed
            if 'near-flush' in self.faults and o.k not in (v.k, (v.k + 1) % self.n):
                continue
            if 'no-wake-flush' in self.faults and o.halted:
                continue
            o.m.mem_protect(page, PAGE, RWX[right])
        if self.faults.get('wrong-frame') == v.k and access == 'fetch' and page >= RACE:
            v.m.mem_unmap(page, PAGE)
            v.m.mem_map_ptr(page, PAGE, RWX[right], ctypes.addressof(self.memory) + (page ^ PAGE) - BLOCK)
        # Each changed page is a region of the emulator, and every change costs
        # time for each region. So map the pages of EVENTS and RACE again now and
        # then. Not the pages before them: Unicorn 2.1.4 raises no trap of a
        # single step any more in code that was mapped again.
        if len(self.changes) % REMAP == 0:
            first = BLOCK + P_EVENT * PAGE
            for o in self.vcpus:
                if o.m:
                    o.m.mem_unmap(first, BLOCK + BLOCKS - first)
                    self.map_memory(o.m, first)

    # ---- local APIC ----
    def apic_read(self, offset):
        raise Stop('xAPIC load of %x' % offset)

    def apic_write(self, v, offset, size, value):
        if size != 4:
            raise Stop('xAPIC store width %d' % size)
        self.exit(v, 'apic')
        if offset == 0xB0:
            v.isr.discard(max(v.isr, default=None))
        elif offset == 0xF0:
            v.svr = value
        elif offset == 0x310:
            v.icr_high = value
        elif offset == 0x300:
            self.message(v, value)
        else:
            raise Stop('xAPIC store to %x' % offset)

    def message(self, source, low):
        """One ICR write: AMD APM vol. 2 section 16.5."""
        kind, vector, shorthand = low >> 8 & 7, low & 0xFF, low >> 18 & 3
        if shorthand == 3:
            targets = [v for v in self.vcpus if v is not source]
        elif shorthand == 0:
            targets = [v for v in self.vcpus if v.k == source.icr_high >> 24]
        else:
            raise Stop('SHORTHAND %d' % shorthand)
        if kind == 5 and 'init-all' in self.faults and self.mail(M_PART) == 5:
            targets = [v for v in self.vcpus if v is not source]
        if kind == 0:
            self.sent += vector not in (NUDGE, EQUAL, WAKE, AWAY)
            if vector == AWAY and targets[0].life == 'wait':
                self.refused += 1
                return
            if len(targets) != 1 or not targets[0].svr & 0x100:
                raise Stop('MESSAGE TO NOBODY')
            self.fixed(source, targets[0], vector)
        elif kind == 4:
            for v in targets:
                v.nmi = True
        elif kind == 5:
            for v in targets:
                again = self.mail(M_PART) == 5
                if again and self.faults.get('ignore-init') == ('halted' if v.halted else 'running') or \
                        again and 'init-at-start' in self.faults and v.halted:
                    continue
                self.reset(v)
        elif kind == 6:
            for v in targets:
                if 'init-at-start' in self.faults and self.mail(M_PART) == 5 and v.life == 'running':
                    self.reset(v)
                if v.life == 'wait' and v.vector is None and self.faults.get('no-start') != v.k:
                    old = 'old-page' in self.faults and self.mail(M_PART) == 5
                    v.vector = START_PAGE >> 12 if old else vector
        else:
            raise Stop('MESSAGE TYPE %d' % kind)

    def reset(self, v):
        """Put `v` into the INIT state."""
        if v.m and not v.halted:
            self.exit(v, 'kick')
        v.life, v.vector, v.m, v.halted = 'wait', None, None, False
        v.trap = v.completed = v.kicked = v.blocked = False     # an NMI stays pending
        v.retry = v.fault = None
        v.svr, v.isr = 0xFF, set()
        if 'keep-request' not in self.faults:
            v.irr = set()

    def fixed(self, source, target, vector):
        """Deliver a fixed message, or do what a defect does with it."""
        lose = self.faults.get('lose')          # (vCPU, n): the n-th message to it
        target.got += 1
        if lose == (target.k, target.got) or lose == 'halted' and target.halted:
            return
        self.meet(target)
        if vector == NUDGE:
            if self.faults.get('lose-nudge') != target.k:
                self.request(target, {vector})
            if self.faults.get('nudge-twice') == target.k:
                del self.faults['nudge-twice']
                self.again = target, vector
            return
        if vector == EQUAL:
            again = vector in target.isr
            if self.faults.get('lose-first') != target.k:
                self.request(target, {vector})
            if again and self.faults.get('equal-twice') == target.k:
                del self.faults['equal-twice']
                self.again = target, vector
            return
        if self.faults.get('wrong-vector') == self.sent:
            vector = 0x4F
        if self.faults.get('wrong-target') == self.sent:
            target = self.vcpus[(target.k + 1) % self.n]
        if 'no-kick' in self.faults and not target.halted:
            target.unseen.add(vector)
            return
        self.request(target, {vector})
        if self.faults.get('twice') == self.sent:
            self.again = target, vector
        if self.faults.get('echo') == self.sent:
            self.request(source, {vector})

    # ---- interrupts ----
    def flags(self, v):
        return v.m.reg_read(x.UC_X86_REG_EFLAGS)

    def top(self, v):
        """The vector `v` would take now, or None."""
        vector = max(v.irr, default=None)
        if 'nest-equal' in self.faults and vector == EQUAL:
            return vector
        return vector if vector is not None and vector >> 4 > max(v.isr, default=0) >> 4 else None

    def due(self, v):
        """The vector the next entry of `v` delivers, or None. The trap goes
        first, as on the board (stock_event_insn_done)."""
        if v.trap:
            return DB
        if v.nmi and not v.blocked:
            return NMI
        return self.top(v) if v.irr and self.flags(v) & 0x200 else None

    def inject(self, v, vector):
        """One entry of `v` with a trap or an NMI. True when a kick ended it."""
        self.injected += 1
        kicked, v.kicked = v.kicked, False
        k, count = self.faults.get('lose-last-steps', (None, 0))
        lost = vector == DB and v.k == k and self.dropped < count and \
            (self.dropped > 0 or v.m.reg_read(x.UC_X86_REG_RIP) == self.stepped)
        self.dropped += lost
        if not kicked and not lost:
            self.take(v, vector)
            v.open = vector
            return False
        self.exit(v, 'kick')
        self.met[vector] += 1
        if lost or self.faults.get('lose-event') == vector:
            v.trap, v.nmi = v.trap and vector != DB, v.nmi and vector != NMI
        elif self.faults.get('event-twice') == vector:
            self.take(v, vector)
            v.trap, v.nmi = vector == DB, vector == NMI
        elif sum(self.met.values()) % 2:
            self.cut += 1
        else:
            self.take(v, vector)
        return True

    def take(self, v, vector):
        """Enter the handler of `vector`: long-mode frame, interrupt gate,
        IST 0 (AMD APM vol. 2, 24593 Rev. 3.46, section 8.9.3, physical pp.
        746-747)."""
        if vector == DB:
            v.trap = False
        elif vector == NMI:
            v.nmi, v.blocked = False, True
        else:
            v.irr.remove(vector)
            v.isr.add(vector)
        m = v.m
        base = m.reg_read(x.UC_X86_REG_IDTR)[1]
        low, high = struct.unpack('<QQ', m.mem_read(base + 16 * vector, 16))
        if (low >> 32) & 0xFF07 != 0x8E00 or (low >> 16) & 0xFFFF != 8:
            raise Stop('IDT gate %x' % vector)
        old, flags = m.reg_read(x.UC_X86_REG_RSP), self.flags(v)
        top = (old & ~0xF) - 40
        m.mem_write(top, struct.pack('<5Q', m.reg_read(x.UC_X86_REG_RIP), m.reg_read(x.UC_X86_REG_CS), flags, old, 0x10))
        m.reg_write(x.UC_X86_REG_RSP, top)
        m.reg_write(x.UC_X86_REG_EFLAGS, flags & ~0x10300)
        m.reg_write(x.UC_X86_REG_RIP, low & 0xFFFF | (low >> 48) << 16 | (high & 0xFFFFFFFF) << 32)

    # ---- the run ----
    def start(self, v):
        """Apply an accepted STARTUP: the start page from real mode to its jump
        into the guest's code, then a 64-bit emulator."""
        base, v.vector, v.life, v.halted = v.vector << 12, None, 'running', False
        v.starts += 1
        m = uc.Uc(uc.UC_ARCH_X86, uc.UC_MODE_16)
        self.map_memory(m)
        m.reg_write(x.UC_X86_REG_CS, base >> 4)
        entry, arrived = self.code + self.head['late' if base == LATE_PAGE else 'ap'], []
        m.hook_add(uc.UC_HOOK_CODE, lambda m, address, size, u: (arrived.append(address), m.emu_stop()), None,
                   self.code, self.code + self.head['bytes'])
        try:
            m.emu_start(base, 2 ** 64 - 1, count=64)
        except uc.UcError as error:
            raise Stop('START CODE: %s' % error)
        if arrived[:1] != [entry]:
            raise Stop('START CODE DOES NOT ARRIVE')
        control = [m.reg_read(r) for r in (x.UC_X86_REG_CR0, x.UC_X86_REG_CR3, x.UC_X86_REG_CR4)]
        if control + [m.msr_read(0xC0000080)] != [self.head[name] for name in ('cr0', 'cr3', 'cr4', 'efer')]:
            raise Stop('START CODE CONTROL REGISTERS')
        _, gdt, limit, _ = m.reg_read(x.UC_X86_REG_GDTR)
        self.engine(v, gdt, limit, 0x18)
        v.m.reg_write(x.UC_X86_REG_RIP, entry)
        v.m.reg_write(x.UC_X86_REG_EFLAGS, 2)
        v.m.reg_write(x.UC_X86_REG_DR6, DR6_INIT)
        if 'old-state' in self.faults and v.starts == 2:
            v.m.reg_write(OLD_STATE[self.faults['old-state']], 0x5A5A)
        if self.faults.get('start-twice') == v.k and v.starts == 1 or \
                self.faults.get('start-again') == v.k and v.starts == 2:
            self.second = v, base >> 12

    def step(self, v, quantum):
        """Run `v` for `quantum` instructions or to its next stop; False when
        it cannot run."""
        stalled = self.faults.get('stall')
        if stalled and stalled(self, v):
            return False
        if v.vector is not None:
            self.start(v)
        if v.life != 'running':
            return False
        if v.halted:
            if self.due(v) is None or self.faults.get('no-wake') == v.k and not v.nmi:
                return False
            v.halted = False
            if 'wake-exit' in self.faults:
                self.exit(v, 'window')
        if v.fault:
            (access, address), v.fault = v.fault, None
            self.fault(v, access, address)
            return True
        rip = v.m.reg_read(x.UC_X86_REG_RIP)
        # No interrupt between STI and the HLT behind it.
        vector = self.due(v) if rip not in self.shadowed else None
        if vector is not None:
            if vector not in (DB, NMI):
                self.take(v, vector)
            elif self.inject(v, vector):
                return True
            rip = v.m.reg_read(x.UC_X86_REG_RIP)
        self.trapped = None
        try:
            v.m.emu_start(rip, 0, count=quantum)
        except uc.UcError as error:
            if not self.trapped or self.trapped[0] != 'fault':
                raise Stop('%s on vCPU %d at %x' % (error, v.k, v.m.reg_read(x.UC_X86_REG_RIP)))
            v.fault = self.trapped[1:]
            return True
        if self.trapped:
            address = self.trapped[1]
            if address in self.hlt:
                self.exit(v, 'hlt')
                v.halted = True
                if 'hlt-forgets' in self.faults and self.mail(M_FAILED) == 0:
                    v.irr.clear()
            else:
                self.exit(v, 'rdtsc')
                v.m.reg_write(x.UC_X86_REG_RAX, self.ticks & 0xFFFFFFFF)
                v.m.reg_write(x.UC_X86_REG_RDX, self.ticks >> 32)
            v.m.reg_write(x.UC_X86_REG_RIP, address + (1 if address in self.hlt else 2))
        return True

    def run(self, until, limit=3_000_000):
        """Run until no vCPU can run (stop 'GUEST HLT'), the guest's part
        `until` begins or a stop."""
        self.again = self.second = None
        try:
            for _ in range(limit):
                if self.mail(M_PART) == until:
                    raise Stop('PART %d' % until)
                ran = False
                for v in self.vcpus:
                    quantum = self.schedule(v.k)
                    ran |= self.step(v, quantum)
                    self.ticks += quantum * TICKS
                if self.again and self.again[1] not in self.again[0].irr | self.again[0].isr:
                    self.request(self.again[0], {self.again[1]})
                    self.again = None
                if self.second and self.mail(M_PART) and (self.second[0].starts == 1 or
                                                          self.area(self.second[0].k, A_STARTS)):
                    v, vector = self.second
                    self.second, v.life, v.vector, v.m = None, 'wait', vector, None
                if not ran:
                    raise Stop('GUEST HLT')
            raise Stop('RUN LIMIT')
        except Stop as reason:
            self.stop = str(reason)
        return self

    def lines(self):
        """The serial output split into lines; a final '' after a CR LF."""
        return self.text.decode('ascii').split('\r\n')


def fixed(*quanta):
    """A schedule: the same turn lengths again and again."""
    return lambda k: quanta[k % len(quanta)]


def drawn(seed):
    """A schedule: turn lengths from a seeded generator, short ones often."""
    source = random.Random(seed)
    return lambda k: source.choice((1, 1, 2, 3, 5, 9, 20, 60, 200))


def touch_page(changer, writer):
    """The page of TOUCH in which the first fetch of `changer` takes the right
    that `writer` has cached."""
    return BLOCK + (P_TOUCH + 8 * changer + writer) * PAGE


IMAGE = None
SCHEDULES = {'equal': lambda: fixed(40), 'single': lambda: fixed(1), 'odd': lambda: fixed(11, 13, 17, 19),
             'skewed': lambda: fixed(300, 9, 60, 25), **{'drawn %d' % s: (lambda s=s: drawn(s)) for s in range(3)}}


def board(n=4, schedule='equal', turns=1 << 18, until=None, **faults):
    """One run."""
    return Board(IMAGE, n, SCHEDULES[schedule](), {k.replace('_', '-'): v for k, v in faults.items()}, turns).run(until)


FAIL = re.compile(r'SMP:STRESS:(\w+):FAIL:CASE=([\w-]+):VCPU=(\w{16}):AT=(\w{16}):GOT=(\w{16}):WANT=(\w{16})'
                  r':ROUND=(\w{16}):BY=(\w{16})\Z')
PARTS = ('START', 'MESSAGES', 'TOUCH', 'RACE', 'EVENTS', 'INIT')
LINES = {'EVENTS': 5}                   # lines of a passed part, else one


def values(line):
    """The numbers of a line's fields, by name."""
    return {name: int(value, 16) for name, value in re.findall(r':(\w+)=([0-9A-F]{16})', line)}


class Replay(unittest.TestCase):
    """Passing runs on every schedule, and one defect of the model per case,
    which the guest has to name."""

    def check_pass(self, b, n):
        """The lines and the end state of a passing run of `n` vCPUs."""
        lines = b.lines()
        self.assertEqual(b.stop, 'GUEST HLT', lines)
        self.assertEqual([re.sub(r'=[0-9A-F]{16}', '=', line) for line in lines],
                         ['SMP:STRESS:VCPUS=', 'SMP:STRESS:START:PASS',
                          'SMP:STRESS:MESSAGES:PASS:SENT=:TAKEN=:HALTS=:EQUAL=',
                          'SMP:STRESS:TOUCH:PASS:CHECKS=:ASLEEP=:EXTRA=', 'SMP:STRESS:RACE:PASS:ROUNDS=:METF=:METW=',
                          *['SMP:STRESS:EVENTS:PHASE=:TAKEN=:KICKED=:CUT='] * 4, 'SMP:STRESS:EVENTS:PASS',
                          'SMP:STRESS:INIT:PASS:STARTS=', 'SMP:STRESS:PASS', ''])
        self.assertEqual(values(lines[0]), {'VCPUS': n})
        said = values(lines[2])
        messages = 2 * n * (n - 1) * (LONE_ROUNDS + RUN_ROUNDS + SLEEP_TURNS)
        again = values(lines[10])['STARTS']         # each with one message more
        self.assertEqual((again, b.refused), (3 * (n - 1), n - 1))
        self.assertEqual((said['SENT'], said['TAKEN'], b.sent), (messages, messages, messages + again))
        self.assertEqual(b.merged, 0)               # no merge was ever possible
        self.assertEqual(said['EQUAL'], 2 * n * EQUAL_ROUNDS)
        # each odd turn's sleeper is halted before anybody sends to it
        self.assertGreaterEqual(said['HALTS'], n * SLEEP_TURNS // 2)
        pairs = [(k, (k + d) % n) for k in range(n) for d in range(1, n)]
        self.assertEqual((values(lines[3])['CHECKS'], values(lines[3])['ASLEEP']), (len(pairs), n))
        self.assertEqual(values(lines[4])['ROUNDS'], RACE_ROUNDS)
        phases = [values(line) for line in lines[5:9]]
        self.assertEqual([phase['PHASE'] for phase in phases], [0, 1, 2, 3])
        self.assertEqual([phase['TAKEN'] for phase in phases[:2]],
                         [n * EVENT_RUNS * RUN_STEPS, n * EVENT_RUNS * RUN_NMIS])
        for phase, run in zip(phases[2:], (RUN_STEPS, RUN_NMIS)):   # until the changes are made: whole runs
            self.assertTrue(phase['TAKEN'] >= n * run and phase['TAKEN'] % run == 0, phase)
        self.assertEqual([phases[k]['KICKED'] + phases[k + 2]['KICKED'] for k in (0, 1)], [b.met[DB], b.met[NMI]])
        self.assertTrue(b.met[DB] and b.met[NMI] and b.cut, (b.met, b.cut))
        self.assertEqual(sum(phase['CUT'] for phase in phases), b.cut)
        for v in b.vcpus:
            self.assertTrue(v.halted and not b.flags(v) & 0x300 and not v.irr | v.isr and not v.nmi and not v.trap)
            self.assertEqual(v.starts, 4 if v.k else 0)
        # the table changes twice for each fresh page and for nothing else
        # once the other vCPUs run
        late = [change for change in b.changes if change[3] >= 2]
        self.assertFalse([change for change in b.changes if change[3] < 2 and change[4]])
        self.assertEqual([(k, page, right) for k, page, right, part, _ in late if part == 2],
                         [entry for pair in pairs
                          for entry in ((pair[0], touch_page(*pair), 'rx'), (pair[1], touch_page(*pair), 'rwx'))] +
                         [entry for k in range(n)
                          for entry in (((k + 1) % n, touch_page(k, k), 'rx'), (k, touch_page(k, k), 'rwx'))])
        self.assertEqual(sorted((page, right) for _, page, right, part, _ in late if part == 3),
                         sorted((RACE + p * PAGE, right) for p in range(4 * RACE_ROUNDS) for right in ('rx', 'rwx')))
        share = EVENT_PAGES // 2 // n
        self.assertEqual([(k, page, right) for k, page, right, part, _ in late if part == 4],
                         [((turn + 1) % n, BLOCK + (P_EVENT + half + turn * share + p) * PAGE, right)
                          for half in (0, EVENT_PAGES // 2) for turn in range(n) for p in range(share)
                          for right in ('rx', 'rwx')])
        self.assertFalse([change for change in late if change[3] == 5])
        return lines

    def test_passes_on_every_schedule(self):
        met, retried = [0, 0], 0
        for name in SCHEDULES:
            with self.subTest(schedule=name):
                b = board(schedule=name)
                said = values(self.check_pass(b, 4)[4])
                met = [met[0] + said['METF'], met[1] + said['METW']]
                retried += b.retried
        # some run lets all vCPUs meet at the page, and some fault finds the
        # page changed already
        self.assertTrue(met[0] and met[1] and retried, (met, retried))

    def test_two_three_and_eight_vcpus(self):
        for n, name in ((2, 'equal'), (2, 'drawn 1'), (3, 'equal'), (3, 'drawn 1'), (8, 'drawn 1')):
            with self.subTest(n=n, schedule=name):
                self.check_pass(board(n=n, schedule=name), n)

    def test_waits_do_not_exit(self):
        # In MESSAGES nobody but the senders and the delays before a sleeper
        # exits; the running receivers do not, or a lost kick would not show.
        b = board()
        self.assertEqual({kind for part, kind in b.kinds if part == 1}, {'apic', 'rdtsc', 'hlt', 'serial'})
        self.assertEqual({kind for part, kind in b.kinds if part == 3}, {'cpuid', 'npf', 'kick', 'serial'})
        self.assertEqual({kind for part, kind in b.kinds if part == 4},
                         {'cpuid', 'db', 'apic', 'npf', 'kick', 'serial'})
        self.assertEqual({kind for part, kind in b.kinds if part == 5},
                         {'cpuid', 'apic', 'rdtsc', 'kick', 'serial', 'hlt'})

    def test_no_page_starts_like_an_image(self):
        _, block, low = IMAGE
        self.assertFalse([p for pages in (block, low) for p in range(0, len(pages), PAGE) if pages[p:p + 2] == b'MZ'])

    def test_first_change_meets_running_vcpus(self):
        # the place of the three hypervisor fault images
        for n in (2, 3, 4):
            for name in ('equal', 'odd', 'drawn 2'):
                with self.subTest(n=n, schedule=name):
                    b = board(n=n, schedule=name, nokick=True)
                    self.assertEqual(b.stop, 'PROCESSOR NO ANSWER 1')
                    self.assertEqual(b.changes[-1], (0, touch_page(0, 1), 'rx', 2, n - 1))
                    self.assertFalse([change for change in b.changes[:-1] if change[4]])
                    self.assertTrue(b.lines()[-2].startswith('SMP:STRESS:MESSAGES:PASS:'), b.lines())

    def fails(self, part, case, vcpu=None, schedules=('equal', 'odd'), n=4, stop='GUEST HLT', turns=1 << 13, more=(),
              **faults):
        """Under `faults` the guest passes the parts before `part` and ends
        with the FAIL line of `case`; `more` are the parts of further lines
        before that one. Returns the fields of the last one."""
        fields = {}
        for name in schedules:
            with self.subTest(case=case, schedule=name, faults=faults):
                b = board(n=n, schedule=name, turns=turns, **faults)
                lines = b.lines()
                match = FAIL.match(lines[-2]) if len(lines) > 1 else None
                self.assertTrue(match, (b.stop, lines))
                self.assertEqual(match.group(1, 2), (part, case), lines)
                self.assertEqual([line.split(':')[2] for line in lines[1:-2]],
                                 [p for p in PARTS[:PARTS.index(part)] for _ in range(LINES.get(p, 1))] + [*more], lines)
                self.assertEqual(b.stop, stop, lines)
                fields = values(lines[-2])
                if vcpu is not None:
                    self.assertEqual(fields['VCPU'], vcpu, lines)
        return fields

    def test_count(self):
        for n in (1, 9):
            fields = self.fails('START', 'COUNT', n=n)
            self.assertEqual((fields['GOT'], fields['WANT']), (n, 8))

    def test_start(self):
        for k in (1, 2, 3):
            self.fails('START', 'VCPU-ARRIVES', k, no_start=k)
        self.fails('START', 'VCPU-NUMBER', 1, same_id=1)
        self.fails('START', 'VCPU-NUMBER', 4, same_id=4)
        self.fails('MESSAGES', 'VCPU-NUMBER', 2, start_twice=2)

    def test_message_to_a_running_vcpu_lost(self):
        # a round of one sender at a time: lane 1 of each other vCPU, then lane 2
        for k in range(4):
            others = [s for s in range(4) if s != k]
            for nth in (1, 5, 6 * LONE_ROUNDS):
                fields = self.fails('MESSAGES', 'RUNNING-LOST', k, lose=(k, nth))
                turn, place = divmod(nth - 1, 6)
                self.assertEqual((fields['AT'], fields['GOT'], fields['WANT'], fields['BY']),
                                 (0x50 + others[place % 3] + 0x10 * (place // 3), turn, turn + 1, k))
            for nth in (6 * LONE_ROUNDS + 1, 6 * (LONE_ROUNDS + RUN_ROUNDS)):
                self.fails('MESSAGES', 'CROSSED-LOST', k, schedules=('equal',), lose=(k, nth))

    def test_message_without_a_kick(self):
        # set in the request register, but a running vCPU learns of it only at
        # an exit of its own: the first message of all shows it. Not with the
        # skewed schedule, where vCPU 0 is through its barrier's bound before
        # the slow target is through its own.
        for name in SCHEDULES:
            if name != 'skewed':
                fields = self.fails('MESSAGES', 'RUNNING-LOST', schedules=(name,), no_kick=True)
                self.assertEqual((fields['AT'], fields['ROUND']), (0x50, 1))

    def test_message_to_a_halted_vcpu_lost(self):
        self.fails('MESSAGES', 'HALTED-LOST', 0, lose='halted')
        for k in range(4):
            self.fails('MESSAGES', 'HALTED-LOST', k, no_wake=k)

    def test_message_that_meets_the_hlt_lost(self):
        # what is requested when the HLT executes is forgotten. In turns of one
        # instruction no message ever arrives between the sleeper's last look
        # and its HLT, so that schedule cannot show it.
        for name in SCHEDULES:
            if name != 'single':
                self.fails('MESSAGES', 'HALTED-LOST', schedules=(name,), hlt_forgets=True)

    def test_message_delivered_wrongly(self):
        self.fails('MESSAGES', 'MESSAGE-EXTRA', twice=100)
        self.fails('MESSAGES', 'MESSAGE-EXTRA', echo=100)
        self.fails('MESSAGES', 'RUNNING-LOST', wrong_target=101)
        fields = self.fails('MESSAGES', 'TRAP', wrong_vector=100)
        self.assertEqual(fields['VCPU'], fields['BY'])

    def test_equal_vector_while_the_first_is_in_service(self):
        # dropped instead of kept as a request
        for n in (2, 4):
            fields = self.fails('MESSAGES', 'EQUAL-LOST', 0, n=n, drop_in_service=True)
            self.assertEqual((fields['AT'], fields['GOT'], fields['WANT'], fields['ROUND']), (EQUAL, 1, 2, 1))
        # delivered into the handler of the first, before its EOI
        fields = self.fails('MESSAGES', 'EQUAL-NESTED', 0, nest_equal=True)
        self.assertEqual((fields['AT'], fields['GOT'], fields['WANT'], fields['ROUND']), (EQUAL, 2, 1, 1))
        # delivered once more; and the first one lost
        fields = self.fails('MESSAGES', 'MESSAGE-EXTRA', 2, equal_twice=2)
        self.assertEqual((fields['AT'], fields['GOT'], fields['WANT']), (EQUAL, 3, 2))
        fields = self.fails('MESSAGES', 'RUNNING-LOST', 3, lose_first=3)
        self.assertEqual((fields['AT'], fields['GOT'], fields['WANT']), (EQUAL, 0, 2))

    def test_vcpu_that_stops_running(self):
        # while vCPU 0 is the sender: the others miss vCPU k at the next barrier
        for k in (1, 3):
            self.fails('MESSAGES', 'BARRIER', k,
                       stall=lambda b, v, k=k: v.k == k and b.mail(M_PART) == 1 and b.area(k, A_STEP) == 1)
        # the sleeper between the barrier and its HLT: one barrier for each
        # sender and lane, one for each round of all, one for each sleeper
        self.fails('MESSAGES', 'SLEEPER-READY', 2,
                   stall=lambda b, v: v.k == 2 and b.area(2, A_STEP) == 8 * LONE_ROUNDS + RUN_ROUNDS + 3
                   and b.area(2, A_ASLEEP) == 0)
        # the vCPU that has to store
        self.fails('TOUCH', 'WRITER', 1, stall=lambda b, v: v.k == 1 and b.mail(M_GO) == 1)
        # in the last barrier, where it waits while vCPU 0 prints
        self.fails('INIT', 'HALTS', 0, n=2, turns=1 << 16, more=['INIT'],
                   stall=lambda b, v: v.k == 1 and b'INIT:PASS' in b.text)

    def test_kick_that_reaches_the_guest(self):
        self.fails('TOUCH', 'STRAY-NMI', kick_nmi=True)

    def test_exit_count_refused(self):
        self.fails('TOUCH', 'EXIT-COUNT', 0, refuse_count=True)

    def test_translation_kept_after_a_right_was_taken(self):
        for k in range(4):
            fields = self.fails('TOUCH', 'OLD-TRANSLATION', k, keep_wide=k)
            self.assertEqual((fields['GOT'], fields['WANT']), (1, 2))
            self.assertEqual(fields['AT'], touch_page(0, k) if k else touch_page(1, 0))

    def test_change_flushed_by_the_neighbour_only(self):
        # the defect of the image nearflush: with two vCPUs it is none
        for n in (3, 4):
            fields = self.fails('TOUCH', 'OLD-TRANSLATION', 2, n=n, near_flush=True)
            self.assertEqual((fields['AT'], fields['GOT'], fields['WANT'], fields['ROUND'], fields['BY']),
                             (touch_page(0, 2), 1, 2, 2, 0))
        self.check_pass(board(n=2, near_flush=True), 2)

    def test_change_while_a_vcpu_sleeps(self):
        # a board that flushes only the vCPUs that were awake
        for n in (2, 4):
            fields = self.fails('TOUCH', 'OLD-ASLEEP', 0, n=n, no_wake_flush=True)
            self.assertEqual((fields['AT'], fields['GOT'], fields['WANT'], fields['ROUND'], fields['BY']),
                             (touch_page(0, 0), 3, 4, n * (n - 1) + 1, 1))
        # a vCPU that is not back in the guest behind the change
        fields = self.fails('TOUCH', 'BARRIER', 2, n=3, stall=lambda b, v: v.k == 2 and b.mail(M_GO) == 7)
        self.assertEqual((fields['WANT'], fields['BY']), (7, 1))
        # a board whose wake costs one more exit hides that defect, and says so
        b = board(n=2, no_wake_flush=True, wake_exit=True)
        self.assertEqual(values(b.lines()[3])['EXTRA'], 2, b.lines())

    def test_translation_kept_after_a_right_was_given(self):
        # legal: one more fault, which the count shows
        for k in range(4):
            b = board(until=4, keep_narrow=k)
            self.assertEqual(b.stop, 'PART 4', b.lines())
            self.assertGreater(values(b.lines()[3])['EXTRA'], 0, b.lines())
        b = board(n=2, keep_narrow=1)
        self.assertGreater(values(b.lines()[3])['EXTRA'], 0, b.lines())
        self.assertEqual(b.lines()[-2], 'SMP:STRESS:PASS')
        self.assertEqual(values(board(until=3).lines()[3])['EXTRA'], 0)

    def test_event_lost_at_a_kick(self):
        # a lost trap shows at the next instruction: NOP, CPUID, or the PUSHFQ behind the last step
        fields = self.fails('EVENTS', 'STEP-LOST', lose_event=DB)
        self.assertIn(fields['GOT'] - fields['WANT'], (1, 2))
        self.assertEqual((fields['VCPU'], fields['ROUND']), (fields['BY'], fields['BY'] + 1))
        fields = self.fails('EVENTS', 'NMI-LOST', lose_event=NMI)
        self.assertEqual((fields['GOT'] + 1, fields['VCPU']), (fields['WANT'], fields['BY']))

    def test_last_steps_of_a_run_lost(self):
        # The last trap ends the stepping. When it is lost, TF stays set and the
        # instructions behind the run trap too: PUSHFQ, AND and the POPFQ that
        # clears TF, 1, 7 and 1 bytes long. However many of these are lost as
        # well, the case and its line stay the same. From the fourth on no trap
        # is left, and the guest finds the step missing itself.
        for k in range(2):
            for count, distance in ((1, 1), (3, 9), (4, 1), (15, 1), (16, 1)):
                fields = self.fails('EVENTS', 'STEP-LOST', k, n=2, lose_last_steps=(k, count))
                self.assertEqual((fields['GOT'] - fields['WANT'], fields['AT'], fields['ROUND'], fields['BY']),
                                 (distance, 0, k + 1, k))

    def test_event_twice_at_a_kick(self):
        self.fails('EVENTS', 'STEP-EXTRA', event_twice=DB)
        self.fails('EVENTS', 'STRAY-NMI', event_twice=NMI)

    def test_event_and_kick_never_counted_together(self):
        # nothing failed, and yet no PASS: for one kind of event, or without the counter
        for faults, verdict in (({'uncount': DB}, 'SHOWS-NOTHING'), ({'uncount': NMI}, 'SHOWS-NOTHING'),
                                ({'not_counted': True}, 'NOT-COUNTED')):
            with self.subTest(**faults):
                b = board(n=2, **faults)
                self.assertEqual((b.stop, b.lines()[-4], b.lines()[-2]),
                                 ('GUEST HLT', 'SMP:STRESS:EVENTS:' + verdict, 'SMP:STRESS:NO-VERDICT'))
                self.assertFalse([line for line in b.lines() if line in ('SMP:STRESS:EVENTS:PASS', 'SMP:STRESS:PASS')])
                self.assertEqual({'KICKED' in line for line in b.lines()[5:9]}, {verdict != 'NOT-COUNTED'})

    def test_kick_only_while_the_vcpu_idles(self):
        # Kicks that end an entry long after its event show nothing. The guest
        # leaves the entry of its last event before it waits at the barrier.
        for n, name in ((4, 'equal'), (4, 'odd'), (3, 'drawn 1'), (2, 'equal')):
            with self.subTest(n=n, schedule=name):
                b = board(n=n, schedule=name, idle_kick=True)
                self.assertEqual((b.stop, b.lines()[-4], b.lines()[-2]),
                                 ('GUEST HLT', 'SMP:STRESS:EVENTS:SHOWS-NOTHING', 'SMP:STRESS:NO-VERDICT'))
                self.assertEqual([values(line)['KICKED'] for line in b.lines()[5:9]], [0] * 4)
                self.assertTrue(b.injected and b.idled, (b.injected, b.idled))

    def test_merged_message_of_events(self):
        for k in (0, 2):
            fields = self.fails('EVENTS', 'RUNNING-LOST', k, n=3, lose_nudge=k)
            self.assertEqual((fields['AT'], fields['GOT'], fields['WANT']), (NUDGE, 0, 1))
        self.fails('EVENTS', 'MESSAGE-EXTRA', 1, n=2, turns=1 << 16, nudge_twice=1)

    def init_fails(self, case, vcpu=1, n=2, **faults):
        """`fails` for the INIT part, whose turns need the longer waits."""
        return self.fails('INIT', case, vcpu, n=n, turns=1 << 16, **faults)

    def test_init_ignored(self):
        fields = self.init_fails('INIT-IGNORED', ignore_init='running')
        self.assertGreater(fields['GOT'], fields['WANT'])
        fields = self.init_fails('START-LOST', ignore_init='halted')
        self.assertEqual((fields['GOT'], fields['WANT']), (1, 2))
        # ignored while the vCPU is halted, and made up for at the STARTUP
        for n in (2, 3):
            fields = self.init_fails('INIT-IGNORED', n=n, init_at_start=True)
            self.assertEqual((fields['AT'], fields['GOT'], fields['WANT'], fields['ROUND']), (AWAY, 2, 1, 2 * n - 1))

    def test_init_resets_another_vcpu(self):
        for n in (3, 4):
            fields = self.init_fails('OTHER-RESET', 2, n=n, init_all=True)
            self.assertEqual((fields['GOT'], fields['WANT'], fields['ROUND'], fields['BY']), (0, 1, 1, 0))

    def test_started_wrongly_after_an_init(self):
        self.init_fails('START-PAGE', old_page=True)
        for k in (1, 2):
            fields = self.init_fails('START-TWICE', k, n=3, start_again=k)
            self.assertEqual((fields['GOT'], fields['WANT']), (2, 1))

    def test_old_state_after_an_init(self):
        for place in OLD_STATE:
            fields = self.init_fails('OLD-STATE', old_state=place)
            self.assertEqual((fields['AT'], fields['GOT'], fields['WANT']),
                             (place, 0x5A5A, DR6_INIT if place == 0xD6 else 0))

    def test_old_request_after_an_init(self):
        # the defect of the image keepvector
        for n in (2, 4):
            fields = self.init_fails('OLD-VECTOR', n=n, keep_request=True)
            self.assertEqual((fields['AT'], fields['GOT'], fields['WANT'], fields['ROUND']), (NUDGE, 3, 2, 1))

    def test_code_of_another_page(self):
        fields = self.fails('RACE', 'CODE', wrong_frame=1)
        self.assertEqual((fields['GOT'], fields['WANT']),
                         (0x5A000000 + (fields['AT'] >> 12 ^ 1), 0x5A000000 + (fields['AT'] >> 12)))

    def test_store_lost(self):
        self.fails('RACE', 'STORE-LOST', skip_store=True)
        fields = self.fails('RACE', 'SHARED-LOST', undo_shared=True)
        self.assertEqual((fields['GOT'], fields['WANT']), (19, 20))


def setUpModule():
    """Build the image once."""
    global IMAGE
    IMAGE = build()


if __name__ == '__main__':
    sys.exit(unittest.main())
