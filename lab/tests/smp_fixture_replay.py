"""Run the fixture guest for two processors (firmware/smp_guest.asm, image
built by firmware/smp_fixture.h) with Unicorn, as two virtual processors over
one memory, against a small model of the stock board.

Run from the worktree root inside a vcvars64 prompt:
    python -B lab/tests/smp_fixture_replay.py [unittest arguments]
Without arguments it runs every test, several at a time in processes of their
own; with any it is unittest.main, one test after another.
The test assembles both variants of the guest with ml64 and builds a small
program with cl that links the guest, calls smp_fixture_build and writes the
image, also those of the four negative images, which differ in their pages
only; without the tools it accepts images that are not older than the
sources. Everything it writes is under build/.

The model: COM1; CPUID leaf 1 and MSR 1Bh per vCPU; one local APIC per vCPU
with INIT, STARTUP, fixed, lowest-priority and NMI messages by AMD APM vol. 2
chapter 16; NMI blocking until IRET; HLT with wake; a one-shot timer; the
guest TSC; nested page rights (writable and not executable until the first
fetch, then read+execute until a write); for a started vCPU before 64-bit mode
the rules of firmware/stock_apstart.h: which pages its fetches get, at most 8
and 4 of them from 1 MiB up, writes to those pages only, no port; the #GP of
the WRMSR that part 11 makes in real mode, delivered through the vector table the
guest loaded with a frame of FLAGS, CS and IP (AMD APM vol. 2, 24593 Rev. 3.46,
section 8.6, physical pp. 733-734). The vCPUs are switched at instruction
boundaries by fixed schedules of (instructions of vCPU 0, instructions of
vCPU 1). A vCPU's INIT, STARTUP and interrupts take
effect at its next instruction boundary.

It cannot show: anything of the hypervisor's own code (its exit handlers,
router, wait, clock and table protocol are replaced by this model, and so is
its MMIO decoder: any access width 4 to the local APIC page is taken); two
processors running at the same time, weak ordering or a lock; the kick and
the world stop (a first fetch only books one exit on every other running
vCPU), the TLB and the epoch, so part 8 only shows that neither loop does
anything that would exit, that the page is fetched while vCPU 1 is in its
loop and that the guest checks vCPU 1's registers across that exit; how late
a real NMI or wake arrives; the nested walk; real time
(one instruction is 2,500 TSC ticks here); that a real processor starts at
vector x 1000h, as the MultiProcessor Specification 1.4 (B.4.2) says.
"""
import ctypes
import io
import os
import shutil
import struct
import subprocess
import sys
import unittest
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

import unicorn as uc
from unicorn import x86_const as x

PAGE = 4096
APIC = 0xFEE00000
BLOCK = 0x1000000
START_PAGE, LATE_PAGE, LOW_PAGES = 0x9000, 0x8000, 3    # with SF_REAL_PAGE, the page of part 11
REAL_TOP, REAL_IP = 0x800, 0x128    # part 11: SP before the #GP, and IP of its WRMSR
EFER, SVME, SCE = 0xC0000080, 0x1000, 1
# Part 12 (smp_fixture.h): its start page, the page above 1 MiB with its word SF_HIGH_SAID, the 2 MiB block of the PEI
# volume, no page of which a started vCPU gets.
FRESH_PAGE, FRESH_PAGES, HIGH_PAGE, HIGH_SAID, PEI_BLOCK = 0x20000, 9, 0x1233000, 0x1233200, 0x800000
FRESH_SAID = 0x20208            # SF_FRESH_SAID in the start page
APSTART_PAGES, APSTART_HIGH = 8, 4      # stock_apstart.h: the limits of one vCPU
MODES = {'': 1, 'absent': 2, 'high': 3, 'pages': 4, 'io': 5, 'real': 6, 'storm': 7, 'fexit': 1}     # smp_fixture.h SF_MODE_
# what build.cmd gives ml64 for the variant
DEFINES = {'absent': 'SMP_FIXTURE_ABSENT', 'storm': 'SMP_FIXTURE_STORM', 'fexit': 'SMP_FIXTURE_FEXIT'}
TICKS = 2500                    # guest TSC ticks per emulated instruction
CLOCK0 = 10 ** 13               # the TSC at the start of a run
# Offsets in the image block (smp_fixture.h SF_P_) and in the mailbox.
P_MAIL, P_TOUCH, P_SPIN, P_CODE = 10, 11, 12, 13
M_AP_HERE, M_READY, M_GO = 0x20, 0xC0, 0xC1
CMD_SPIN = 8                    # smp_guest.asm: the command of part 8
CMD_COMPUTE, CMD_RTC = 10, 11   # of parts 9 and 10
IOAPIC = 0xFEC00000
# 16 periods of the RTC at 1024 Hz; 1 tick = 4 ns. One period is 98 instructions here, of which the schedule (50, 3) gives
# vCPU 1 six: fewer than its handler has, so it would never get back to its loop.
RTC_TICKS = 16 * 976562 // 4
SCHEDULES = [(1, 1), (7, 7), (50, 3), (3, 50), (257, 64), (1000, 1000)]

BUILD = Path('build')
ASM = Path('firmware/smp_guest.asm')
HEADER = Path('firmware/smp_fixture.h')

# Writes the image: rip, rsp, cr3, cr4, cr0, efer, rflags, rbx, gdt base,
# gdt limit, idt base, idt limit, pages, then the offsets of SfApStart,
# SfApLate, SfCodeEnd and SfApFresh and the address of the refused page, then the
# block, the SF_LOW_PAGES low pages, the fresh pages, the high page and the refused page
# (zeros when there is none), for the mode in the second argument. With the
# argument "refuse" it checks that bad arguments write nothing.
DUMPER = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include "smp_fixture.h"
extern const uint8_t SfStart[], SfEnd[], SfApStart[], SfApLate[], SfApFresh[], SfCodeEnd[];
extern const SmpFixtureGate SfGates[], SfGatesEnd[];
extern const uint32_t SfBlobMax;
int main(int argc, char **argv)
{
    const size_t bytes=(size_t)(SfEnd-SfStart), count=(size_t)(SfGatesEnd-SfGates);
    const size_t ap=(size_t)(SfApStart-SfStart), late=(size_t)(SfApLate-SfStart), first=(size_t)(SfApFresh-SfStart);
    const size_t pages=smp_fixture_pages(bytes), rest=SF_LOW_PAGES+SF_FRESH_PAGES+2;
    uint8_t *block=_aligned_malloc(pages*SF_PAGE,SF_PAGE), *low=_aligned_malloc(rest*SF_PAGE,SF_PAGE);
    uint8_t *fresh=low+SF_LOW_PAGES*SF_PAGE, *high=fresh+SF_FRESH_PAGES*SF_PAGE, *refused=high+SF_PAGE;
    SmpFixtureCpu cpu;
    if (argc!=3 || !pages || !block || !low) return 2;
    memset(low,0,rest*SF_PAGE);
    const unsigned mode=(unsigned)atoi(argv[2]);
    if (!strcmp(argv[1],"refuse")) {
        SmpFixtureGate bad[2]={{SF_GATE_DEFAULT,0},{SF_GATE_DEFAULT,0}};
        memset(block,0xab,pages*SF_PAGE); memset(low,0xab,rest*SF_PAGE);
        if (smp_fixture_build(block,low,fresh,high,refused,SfStart,bytes,SfGates,count,ap,ap,first,mode,&cpu) ||
            smp_fixture_build(block,low,fresh,high,refused,SfStart,bytes,SfGates,count,bytes,late,first,mode,&cpu) ||
            smp_fixture_build(block,low,fresh,high,refused,SfStart,bytes,SfGates,count,ap,bytes,first,mode,&cpu) ||
            smp_fixture_build(block,low,fresh,high,refused,SfStart,bytes,SfGates,count,ap,late,bytes,mode,&cpu) ||
            smp_fixture_build(block,low,fresh,high,refused,SfStart,bytes,SfGates,count,ap,late,ap,mode,&cpu) ||
            smp_fixture_build(block,low,fresh,high,refused,SfStart,bytes,SfGates,count,ap,late,first,0,&cpu) ||
            smp_fixture_build(block,low,fresh,high,refused,SfStart,bytes,SfGates,count,ap,late,first,SF_MODE_STORM+1,&cpu) ||
            smp_fixture_build(block,low,fresh,high,refused,SfStart,bytes,SfGates,count-1,ap,late,first,mode,&cpu) ||
            smp_fixture_build(block,low,fresh,high,refused,SfStart,bytes,bad,2,ap,late,first,mode,&cpu) ||
            smp_fixture_build(block,low+1,fresh,high,refused,SfStart,bytes,SfGates,count,ap,late,first,mode,&cpu) ||
            smp_fixture_build(block,low,fresh+1,high,refused,SfStart,bytes,SfGates,count,ap,late,first,mode,&cpu) ||
            smp_fixture_build(block,low,fresh,high+1,refused,SfStart,bytes,SfGates,count,ap,late,first,mode,&cpu) ||
            (smp_fixture_refused(mode) &&
             smp_fixture_build(block,low,fresh,high,refused+1,SfStart,bytes,SfGates,count,ap,late,first,mode,&cpu)) ||
            smp_fixture_build(block+1,low,fresh,high,refused,SfStart,bytes,SfGates,count,ap,late,first,mode,&cpu) ||
            smp_fixture_build(block,low,fresh,high,refused,SfStart,SF_BLOB_MAX+1,SfGates,count,ap,late,first,mode,&cpu)) return 3;
        for (size_t i=0;i<pages*SF_PAGE;++i) if (block[i]!=0xab) return 4;
        for (size_t i=0;i<rest*SF_PAGE;++i) if (low[i]!=0xab) return 5;
        if (SfBlobMax!=SF_BLOB_MAX) return 9;
        return smp_fixture_pages(SF_BLOB_MAX)==SF_BLOCK_PAGES && !smp_fixture_pages(SF_BLOB_MAX+1) &&
               !smp_fixture_pages(0) ? 0 : 6;
    }
    if (!smp_fixture_build(block,low,fresh,high,refused,SfStart,bytes,SfGates,count,ap,late,first,mode,&cpu)) return 7;
    const uint64_t head[18]={cpu.rip,cpu.rsp,cpu.cr3,cpu.cr4,cpu.cr0,cpu.efer,cpu.rflags,cpu.rbx,
        cpu.gdt_base,cpu.gdt_limit,cpu.idt_base,cpu.idt_limit,pages,ap,late,(uint64_t)(SfCodeEnd-SfStart),first,
        smp_fixture_refused(mode)};
    FILE *out=fopen(argv[1],"wb");
    if (!out || fwrite(head,8,18,out)!=18 || fwrite(block,SF_PAGE,pages,out)!=pages ||
        fwrite(low,SF_PAGE,rest,out)!=rest || fclose(out)) return 8;
    return 0;
}
'''
HEAD = ('rip', 'rsp', 'cr3', 'cr4', 'cr0', 'efer', 'rflags', 'rbx', 'gdt_base', 'gdt_limit', 'idt_base',
        'idt_limit', 'pages', 'ap', 'late', 'code_end', 'fresh', 'refused')


def run(command):
    """Run a build tool; raise with its output when it fails."""
    done = subprocess.run(command, capture_output=True, text=True, errors='replace')
    if done.returncode:
        raise RuntimeError('%s: exit %d\n%s%s' % (command[0], done.returncode, done.stdout, done.stderr))


def build(variant):
    """The image of `variant` (a key of MODES) as (header dict, block, the pages
    after it), rebuilt when the tools are on PATH; see the module docstring."""
    name = 'smp_fixture' + ('_' + variant if variant else '')
    image = BUILD / (name + '.img')
    if shutil.which('ml64') and shutil.which('cl'):
        BUILD.mkdir(exist_ok=True)
        obj, source, exe = BUILD / (name + '.obj'), BUILD / (name + '_dump.c'), BUILD / (name + '_dump.exe')
        defines = ['/D' + DEFINES[variant]] if variant in DEFINES else []
        run(['ml64', '/nologo', '/c', '/W3', '/WX', *defines, '/Fo%s' % obj, str(ASM)])
        source.write_text(DUMPER)
        run(['cl', '/nologo', '/std:c11', '/W4', '/WX', '/D_CRT_SECURE_NO_WARNINGS', '/Ifirmware',
             '/Fo%s\\' % BUILD, '/Fe%s' % exe, '/Tc%s' % source, str(obj)])
        run([str(exe), str(image), str(MODES[variant])])
        run([str(exe), 'refuse', str(MODES[variant])])
    elif not image.is_file() or image.stat().st_mtime < max(ASM.stat().st_mtime, HEADER.stat().st_mtime):
        raise RuntimeError('%s missing or older than its sources and ml64/cl are not on PATH' % image)
    data = image.read_bytes()
    head = dict(zip(HEAD, struct.unpack_from('<%dQ' % len(HEAD), data)))
    at = len(HEAD) * 8
    block = data[at:at + head['pages'] * PAGE]
    return head, block, data[at + head['pages'] * PAGE:]


# Instruction bytes the board (or this model in its place) acts on: CPUID,
# RDMSR, WRMSR, RDTSC, OUT DX,AL, IN AL,DX, OUT DX,EAX, HLT, UD2, VMMCALL,
# MOV CR4, MOV CR8, MOV from DR7 and DR0, MOV to DR0 and DR7, RDTSCP, STGI, XSETBV, DIV ECX.
INTERCEPTED = {b'\x0f\xa2', b'\x0f\x32', b'\x0f\x30', b'\x0f\x31', b'\xee', b'\xec', b'\xef', b'\xf4',
               b'\x0f\x0b', b'\x0f\x01\xd9', b'\x0f\x22\xe0', b'\x44\x0f\x22\xc0', b'\x0f\x21\xf8',
               b'\x0f\x23\xc0', b'\x0f\x01\xf9', b'\x0f\x01\xdc', b'\x0f\x01\xd1', b'\xf7\xf1',
               b'\x0f\x21\xc0', b'\x0f\x23\xf8', b'\x0f\x23\xc7'}
# The instructions that do not retire: exit kind and the vector injected.
FAULTING = {b'\x0f\x0b': ('ud', 6), b'\x0f\x01\xd9': ('vmmcall', 6), b'\x0f\x01\xf9': ('rdtscp', 6),
            b'\x0f\x01\xdc': ('stgi', 6), b'\x0f\x01\xd1': ('xsetbv', 6), b'\xf7\xf1': ('de', 0)}

# What the board sees of a start before 64-bit mode besides the fetches: MOV CR4,EAX, RDMSR and WRMSR.
START_EXITS = {b'\x0f\x22\xe0': 'cr4', b'\x0f\x32': 'msr', b'\x0f\x30': 'msr'}
# The same exits of the pinned firmware's first start of a processor and of its second, on the pages it had then
# (trial 293, HV:APSTART lines from STARTUP to LONG).
FIRMWARE_FIRST = ['fetch-real', 'fetch-protected', 'cr4', 'msr', 'msr']
FIRMWARE_AGAIN = ['cr4', 'msr', 'msr']
# The fixture's own exits before those in its first start: RDMSR, the refused WRMSR, RDMSR, in real mode.
REAL_FAULT = ['msr', 'msr', 'msr']

# The kinds of exit part 7 takes on both vCPUs, and the guest's case name.
EXIT_CASES = (('cpuid', 'CPUID'), ('rdmsr', 'RDMSR'), ('wrmsr', 'WRMSR'), ('rdtsc', 'RDTSC'),
              ('in', 'PORT-READ'), ('out', 'PORT-WRITE'), ('apic-read', 'APIC-READ'),
              ('apic-write', 'APIC-WRITE'), ('cr4', 'CR4'), ('cr8', 'CR8'),
              ('ud', 'UD'), ('de', 'DE'), ('vmmcall', 'VMMCALL'),
              ('rdtscp', 'RDTSCP'), ('stgi', 'STGI'), ('xsetbv', 'XSETBV'), ('hlt', 'HLT'))
# The registers of the board's software bank (stock_gpr.h: all but RAX and
# RSP, which are VMCB fields) and the XMM registers, for the 'stale' defects.
BANK = [x.UC_X86_REG_RBX, x.UC_X86_REG_RCX, x.UC_X86_REG_RDX, x.UC_X86_REG_RBP, x.UC_X86_REG_RSI,
        x.UC_X86_REG_RDI, x.UC_X86_REG_R8, x.UC_X86_REG_R9, x.UC_X86_REG_R10, x.UC_X86_REG_R11,
        x.UC_X86_REG_R12, x.UC_X86_REG_R13, x.UC_X86_REG_R14, x.UC_X86_REG_R15]
XMM = [getattr(x, 'UC_X86_REG_XMM%d' % n) for n in range(16)]

# All 16 in register number order, for the 'flip' defects.
GPRS = [x.UC_X86_REG_RAX, x.UC_X86_REG_RCX, x.UC_X86_REG_RDX, x.UC_X86_REG_RBX, x.UC_X86_REG_RSP,
        x.UC_X86_REG_RBP, x.UC_X86_REG_RSI, x.UC_X86_REG_RDI] + BANK[6:]


class Stop(Exception):
    """The board's stop; str() is its reason."""


class Apic:
    """One local APIC in the state after reset (APM vol. 2 Table 16-2)."""

    def __init__(self):
        self.tpr = 0
        self.ldr = 0
        self.svr = 0xFF
        self.icr_high = 0
        self.lvtt = 0x10000
        self.tdcr = 0
        self.ticr = 0
        self.deadline = None      # TSC at which the one-shot timer expires
        self.irr = set()
        self.isr = set()

    def ppr_class(self):
        """Processor priority class (APM vol. 2 section 16.6.4)."""
        return max(self.tpr >> 4, max(self.isr, default=0) >> 4)

    def apr(self):
        """Arbitration priority class (APM vol. 2 section 16.6.2)."""
        return max(self.tpr >> 4, max(self.isr, default=0) >> 4, max(self.irr, default=0) >> 4)

    def top(self):
        """The requested vector the processor priority lets through, or None."""
        vector = max(self.irr, default=None)
        return vector if vector is not None and vector >> 4 > self.ppr_class() else None


class Vcpu:
    """One vCPU: its local APIC, its start state and, once started, its
    emulator in 64-bit mode."""

    def __init__(self, number):
        self.k = number
        self.apic = Apic()
        self.m = None
        self.life = 'running' if number == 0 else 'wait'   # 'wait': for STARTUP
        self.vector = None        # accepted STARTUP not yet applied
        self.halted = False
        self.nmi = False          # latched NMI
        self.blocked = False      # NMI handler entered, IRET not yet executed
        self.iret = False         # the instruction before this one was IRETQ
        self.shadow = False       # the instruction before this one was STI
        self.resume = 0           # its processor does not run before this TSC
        self.arrived = []         # start pages this vCPU ran
        self.granted = []         # pages its fetches got before 64-bit mode
        self.flips = 0            # writes before 64-bit mode to such a page, of this start
        self.steps = []           # per start: the exits before 64-bit mode
        self.bank = None          # BANK and XMM at its last exit, for 'stale'
        self.inited = False       # it has had an INIT, for 'needs-init'
        self.queued = 0           # NMIs sent and not taken, for 'nmi-counted'
        self.again = None         # a vector to request once more, for 'twice'
        self.dr = {0: 0, 7: 0x400}      # DR0 and DR7
        self.trap = False         # breakpoint 0 was hit by a write
        self.debugs = 0           # its #DBs
        self.armed = 0            # its exits up to the last start of its timer


class Board:
    """The model. `n` is the vCPU count the guest is told; only vCPU 0 and 1
    can run, the others stay in the state after reset. `faults` are defects
    of the model; `schedule` the two instruction quanta."""

    def __init__(self, image, n=4, faults=(), schedule=(50, 50), tick=TICKS):
        head, block, low = image
        self.tick = tick
        self.head = head
        self.n = n
        self.faults = set(faults)
        self.stale = any(f.startswith('stale-') for f in faults)
        self.late = None          # vCPU 1's expired timer, for 'late-timer'
        self.seen = 0             # exits counted by 'from-second'
        self.schedule = schedule
        self.ticks = CLOCK0
        self.text = bytearray()
        self.writers = []             # the vCPU of each serial byte
        self.stop = None
        self.drops = []               # (ICR low, ICR high) of messages with no target
        self.sipi_accepted = 0
        self.rights = {}              # guest page -> 'rw', 'rx' or 'rwx'
        self.first_fetch = []         # (vCPU, page)
        self.exits = [[], []]         # per vCPU: kind of each exit
        self.spin = None              # part 8: (exit counts at READY, at GO)
        self.spin_if = None
        self.pending = None
        self.stalled = False          # 'stall-spin' has stopped vCPU 1
        self.ioregsel, self.irq8 = 0, [0, 0]    # I/O APIC: IOREGSEL, the low and high half of IRQ8's entry
        self.cmos, self.rtc = 0, None           # the index of port 70h; TSC of the RTC's next periodic edge
        self.quiet = []               # part 9: exits of a vCPU between the start of its timer and the expiry
        self.rtc_span = None          # part 10: (exit counts when the RTC goes on, at vCPU 0's next exit)
        self.quantum = 0
        self.current = None
        self.low = (ctypes.c_uint8 * 0x200000)()
        self.block = (ctypes.c_uint8 * 0x200000)()
        self.high = (ctypes.c_uint8 * 0x200000)()       # the 2 MiB block of HIGH_PAGE
        self.pei = (ctypes.c_uint8 * 0x200000)()        # PEI_BLOCK
        fresh, high = LOW_PAGES * PAGE, (LOW_PAGES + FRESH_PAGES) * PAGE
        ctypes.memmove(ctypes.addressof(self.low) + LATE_PAGE, low[:fresh], fresh)
        ctypes.memmove(ctypes.addressof(self.low) + FRESH_PAGE, low[fresh:high], high - fresh)
        ctypes.memmove(ctypes.addressof(self.high) + HIGH_PAGE % 0x200000, low[high:high + PAGE], PAGE)
        if head['refused']:
            into = self.low if head['refused'] < 0x200000 else self.pei
            ctypes.memmove(ctypes.addressof(into) + head['refused'] % 0x200000, low[high + PAGE:], PAGE)
        ctypes.memmove(self.block, block, len(block))
        self.code = BLOCK + P_CODE * PAGE
        self.vcpus = [Vcpu(k) for k in range(min(n, 256))]
        self.zero = self.vcpus[0]
        self.zero.m = self.long_mode_engine(self.zero, head['gdt_base'], head['gdt_limit'], 8)
        m = self.zero.m
        m.reg_write(x.UC_X86_REG_IDTR, (0, head['idt_base'], head['idt_limit'], 0))
        m.reg_write(x.UC_X86_REG_RIP, head['rip'])
        m.reg_write(x.UC_X86_REG_RSP, head['rsp'])
        m.reg_write(x.UC_X86_REG_EFLAGS, head['rflags'])
        m.reg_write(x.UC_X86_REG_RBX, head['rbx'])

    # ---- memory and engines ----
    def map_memory(self, m):
        """Give the emulator `m` the first 2 MiB, the fixture's block, that of
        HIGH_PAGE and PEI_BLOCK, the memory both vCPUs share."""
        m.mem_map_ptr(0, len(self.low), uc.UC_PROT_ALL, ctypes.addressof(self.low))
        m.mem_map_ptr(BLOCK, len(self.block), uc.UC_PROT_ALL, ctypes.addressof(self.block))
        m.mem_map_ptr(HIGH_PAGE & ~0x1FFFFF, len(self.high), uc.UC_PROT_ALL, ctypes.addressof(self.high))
        m.mem_map_ptr(PEI_BLOCK, len(self.pei), uc.UC_PROT_ALL, ctypes.addressof(self.pei))

    def long_mode_engine(self, v, gdt, gdt_limit, cs):
        """A 64-bit emulator for `v` on the fixture's tables, with its own
        local APIC and hooks."""
        head = self.head
        m = uc.Uc(uc.UC_ARCH_X86, uc.UC_MODE_64)
        self.map_memory(m)
        m.mmio_map(APIC, PAGE, lambda m, o, s, u: self.apic_read(v, o, s), None,
                   lambda m, o, s, value, u: self.apic_write(v, o, s, value), None)
        m.mmio_map(IOAPIC, PAGE, None, None, lambda m, o, s, value, u: self.ioapic_write(v, o, s, value), None)
        m.reg_write(x.UC_X86_REG_GDTR, (0, gdt, gdt_limit, 0))
        m.reg_write(x.UC_X86_REG_CR4, head['cr4'])
        m.reg_write(x.UC_X86_REG_CR3, head['cr3'])
        m.msr_write(0xC0000080, head['efer'])
        m.reg_write(x.UC_X86_REG_CR0, head['cr0'])
        for reg in (x.UC_X86_REG_SS, x.UC_X86_REG_DS, x.UC_X86_REG_ES):
            m.reg_write(reg, 0x10)
        m.reg_write(x.UC_X86_REG_CS, cs)
        m.hook_add(uc.UC_HOOK_CODE, lambda m, address, size, u: self.on_code(v, address, size))
        m.hook_add(uc.UC_HOOK_MEM_WRITE, lambda m, a, address, size, value, u: self.on_write(v, address, value))
        m.hook_add(uc.UC_HOOK_INTR, lambda m, number, u: self.on_exception(v, number))
        return m

    def kick_others(self, v, kind='kick'):
        """vCPU `v` changes the nested table: one exit on every other running vCPU."""
        for other in self.vcpus[:2]:
            if other is not v and other.life == 'running' and other.m and not other.halted:
                self.exit(other, kind)
                if kind == 'kick-spin' and 'kick-nmi' in self.faults:
                    other.nmi = True    # the kick reaches the guest

    def grant(self, v, page, protected):
        """A fetch before 64-bit mode from a page that is not executable: the
        rules of stock_apstart_page() (firmware/stock_apstart.h), guest paging
        being off, as far as these guests reach them."""
        served = page < 0xA0000 or page >= 0x100000 and (protected or 'real-above-hole' in self.faults)
        if page & ~0x1FFFFF == PEI_BLOCK and 'pei-block' not in self.faults:
            served = False
        if 'no-start-owner' in self.faults or not served:
            raise Stop('NESTED PAGE FAULT fetch %x' % page)
        high = [p for p in v.granted if p >= 0x100000]
        if page not in v.granted:
            if 'no-start-limit' not in self.faults:
                if len(v.granted) >= APSTART_PAGES:
                    raise Stop('AP START PAGE LIMIT %x' % page)
                if page >= 0x100000 and len(high) >= APSTART_HIGH:
                    raise Stop('AP START HIGH PAGE LIMIT %x' % page)
            v.granted.append(page)
        self.rights[page] = 'rx'
        self.first_fetch.append((v.k, page))
        self.kick_others(v)

    def start(self, v):
        """Apply an accepted STARTUP: run the start code from real mode to the
        jump into the blob, then continue in a 64-bit emulator."""
        base = v.vector << 12
        v.vector, v.life, v.halted, v.flips = None, 'running', False, 0
        v.arrived.append(base)
        steps = []
        v.steps.append(steps)
        in_blob = lambda address: self.code <= address < BLOCK + len(self.block)
        fresh = base == FRESH_PAGE
        m = uc.Uc(uc.UC_ARCH_X86, uc.UC_MODE_16)
        self.map_memory(m)
        m.reg_write(x.UC_X86_REG_CS, base >> 4)
        state = {'count': 0, 'fault': False}

        def step(m, address, size, user):
            page = address & ~(PAGE - 1)
            if in_blob(address):
                m.emu_stop()
                return
            if not fresh and page != base or (address + size - 1) & ~(PAGE - 1) != page:
                raise Stop('START CODE LEAVES ITS PAGE %x' % address)
            protected = bool(m.reg_read(x.UC_X86_REG_CR0) & 1)
            if self.rights.get(page) not in ('rx', 'rwx'):
                self.grant(v, page, protected)
                steps.append('fetch-protected' if protected else 'fetch-real')
            code = bytes(m.mem_read(address, size))
            if code in START_EXITS:
                steps.append(START_EXITS[code])
            state['count'] += 1
            if state['count'] > 128:
                raise Stop('START CODE DOES NOT ARRIVE')
            if code == b'\x0f\x30' and m.reg_read(x.UC_X86_REG_EAX) & SVME:
                state['fault'] = True
                m.emu_stop()

        def write(m, access, address, size, value, user):
            page = address & ~(PAGE - 1)
            if self.rights.get(page, 'rw') == 'rx':
                if page not in v.granted:
                    raise Stop('NESTED PAGE FAULT write %x before long mode' % address)
                self.rights[page] = 'rwx'
                v.flips += 1
                steps.append('write')
                self.kick_others(v)

        def port(*args):
            if 'start-port' not in self.faults:
                raise Stop('IOIO REFUSED before long mode')
            return 0

        m.hook_add(uc.UC_HOOK_INSN, port, None, 1, 0, x.UC_X86_INS_IN)
        m.hook_add(uc.UC_HOOK_INSN, port, None, 1, 0, x.UC_X86_INS_OUT)
        m.hook_add(uc.UC_HOOK_CODE, step)
        m.hook_add(uc.UC_HOOK_MEM_WRITE, write)
        m.emu_start(base, 2 ** 64 - 1)
        while state['fault']:
            state['fault'] = False
            m.emu_start(self.refused_in_real_mode(m), 2 ** 64 - 1)
        if 'real-efer' in self.faults:      # the check of the control registers below is not about this defect
            m.msr_write(EFER, m.msr_read(EFER) & ~SCE)
        if 'start-write-lost' in self.faults:
            m.mem_write(HIGH_SAID, bytes(4))
        self.ticks += self.tick * state['count']
        rip = m.reg_read(x.UC_X86_REG_EIP)
        if not m.reg_read(x.UC_X86_REG_CR0) & 0x80000000 or not in_blob(rip):
            raise Stop('START CODE DID NOT REACH LONG MODE')
        # The 64-bit emulator below is set up from the header's values, which
        # are those of vCPU 0: the start code must have set the same.
        control = [m.reg_read(r) for r in (x.UC_X86_REG_CR0, x.UC_X86_REG_CR3, x.UC_X86_REG_CR4)]
        control.append(m.msr_read(0xC0000080))
        if control != [self.head[name] for name in ('cr0', 'cr3', 'cr4', 'efer')]:
            raise Stop('START CODE CONTROL REGISTERS %x %x %x %x' % tuple(control))
        expected = self.code + self.head['late' if base == LATE_PAGE else 'fresh' if fresh else 'ap']
        if rip != expected:
            raise Stop('START CODE ENTRY %x' % rip)
        _, gdt, limit, _ = m.reg_read(x.UC_X86_REG_GDTR)
        v.m = self.long_mode_engine(v, gdt, limit, 0x18)
        v.m.reg_write(x.UC_X86_REG_RIP, rip)
        v.m.reg_write(x.UC_X86_REG_EFLAGS, 2)

    def refused_in_real_mode(self, m):
        """The board's answer to the WRMSR of part 11: #GP in real mode (APM
        vol. 2 section 8.6, Figure 8-7, p. 734). Returns the linear address to go on
        at. The 'real-...' entries of `faults` are its defects."""
        if m.reg_read(x.UC_X86_REG_CR0) & 1:
            raise Stop('EFER WRITE REFUSED outside real mode')
        def words(at, *values):
            m.mem_write(at, struct.pack('<%dH' % len(values), *values))
        ip, cs, sp = (m.reg_read(r) & 0xFFFF for r in (x.UC_X86_REG_IP, x.UC_X86_REG_CS, x.UC_X86_REG_SP))
        flags, ss = m.reg_read(x.UC_X86_REG_EFLAGS) & 0xFFFF, m.reg_read(x.UC_X86_REG_SS) << 4
        if 'real-efer' in self.faults:
            m.msr_write(EFER, m.msr_read(EFER) | SCE)
        if 'real-lose' in self.faults:
            return (cs << 4) + ip + 2
        sp -= 6
        words(ss + sp, ip + 2 if 'real-past' in self.faults else ip, cs ^ 0x100 if 'real-cs' in self.faults else cs,
              flags ^ 0x40 if 'real-flags' in self.faults else flags)
        if 'real-error-code' in self.faults:
            sp -= 2
            words(ss + sp, 0)
        table = m.reg_read(x.UC_X86_REG_IDTR)[1]
        to_ip, to_cs = struct.unpack('<2H', m.mem_read(table + 4 * (6 if 'real-vector' in self.faults else 13), 4))
        m.reg_write(x.UC_X86_REG_SP, sp)
        m.reg_write(x.UC_X86_REG_CS, to_cs)
        m.reg_write(x.UC_X86_REG_EFLAGS, flags & ~0x300 | 2)
        return (to_cs << 4) + to_ip

    def init(self, v):
        """INIT: the vCPU waits for STARTUP; its local APIC is reset; a latched
        NMI stays."""
        v.life, v.vector, v.halted, v.blocked, v.shadow, v.iret = 'wait', None, False, False, False, False
        v.apic = Apic()
        v.m = None
        v.inited, v.trap = True, False
        if 'dr-kept' not in self.faults:
            v.dr = {0: 0, 7: 0x400}
        if self.current is v:
            self.quantum = 0

    # ---- hooks ----
    def on_write(self, v, address, value):
        """A store: makes a read+execute page writable, and records the two
        words of part 8."""
        page = address & ~(PAGE - 1)
        self.watch(v, address, 8)
        if self.rights.get(page) == 'rx':
            self.rights[page] = 'rwx'
            self.exit(v, 'write-fault')
        mail = BLOCK + P_MAIL * PAGE
        if address == mail + M_AP_HERE and v.k == 1:
            if 'count-lost' in self.faults:
                self.low[FRESH_SAID] = 0
            again = {1: 'restart', 2: 'restart-fresh'}.get(len(v.arrived))
            if again in self.faults:
                self.faults.remove(again)       # the board starts it once more
                v.vector = v.arrived[-1] >> 12
        if address == mail + M_READY and v.k == 1:
            self.spin = [[len(e) for e in self.exits], None]
            self.spin_if = bool(v.m.reg_read(x.UC_X86_REG_EFLAGS) & 0x200)
        if address == mail + M_GO and v.k == 0 and self.spin:
            self.spin[1] = [len(e) for e in self.exits]

    def armed(self, v, kind):
        """Whether breakpoint 0, the only one the guest sets, is enabled and of this kind (DR7.R/W0)."""
        return bool(v.dr[7] & 1) and v.dr[7] >> 16 & 3 == kind and not ('storm-once' in self.faults and v.debugs)

    def watch(self, v, address, size):
        """A write of `v`: a hit of its breakpoint makes a #DB due at the next boundary."""
        if 'hits-lost' in self.faults or 'store-hit-lost' in self.faults and size == 8:
            return
        if self.armed(v, 1) and address < v.dr[0] + 8 and v.dr[0] < address + size:
            v.trap = True

    def debug(self, v):
        """The #DB of a breakpoint: an exit, then the board's injection."""
        v.trap, v.debugs = False, v.debugs + 1
        self.quantum -= 1
        self.ticks += self.tick
        self.timers()
        self.exit(v, 'db')
        self.deliver(v, 1, v.m.reg_read(x.UC_X86_REG_RIP))

    def on_exception(self, v, number):
        """An exception the model does not expect stops the run."""
        raise Stop('EXCEPTION %d on vCPU %d at %x' % (number, v.k, v.m.reg_read(x.UC_X86_REG_RIP)))

    def on_code(self, v, address, size):
        """One instruction boundary of vCPU `v`."""
        m = v.m
        if size > 15:       # Unicorn gives a dummy size for UD2 and 0F 01 xx
            size = 3 if bytes(m.mem_read(address, 2)) == b'\x0f\x01' else 2
        for page in (address & ~(PAGE - 1), (address + size - 1) & ~(PAGE - 1)):
            if self.rights.get(page, 'rw') == 'rw':
                self.rights[page] = 'rx'
                self.first_fetch.append((v.k, page))
                self.exit(v, 'fetch')
                self.kick_others(v, 'kick-spin' if self.spin and not self.spin[1] else 'kick')
        if v.iret:
            v.iret, v.blocked = False, False
        if self.quantum <= 0 or v.life != 'running' or v.vector is not None:
            m.emu_stop()
            return
        if v.trap or self.armed(v, 0) and address == v.dr[0]:
            self.pending = ('debug',)
            m.emu_stop()
            return
        if not v.shadow and self.deliverable(v):
            self.pending = ('interrupt',)
            m.emu_stop()
            return
        v.shadow = False
        code = bytes(m.mem_read(address, size))
        if ((self.stalled or 'late-timer' in self.faults) and v.k == 0 and code == b'\xf3\x90' and
                m.reg_read(x.UC_X86_REG_ECX) > 1000):       # PAUSE
            m.reg_write(x.UC_X86_REG_ECX, 1000)     # shorten vCPU 0's count
        if (any(f.startswith(('lose-edges', 'lose-rtc')) for f in self.faults) and code == b'\xf3\x90' and
                self.command() in (CMD_COMPUTE, CMD_RTC) and m.reg_read(x.UC_X86_REG_ECX) > 1000):
            m.reg_write(x.UC_X86_REG_ECX, 1000)     # and both counts of parts 9 and 10
        if code in INTERCEPTED:
            self.pending = ('instruction', code)
            m.emu_stop()
            return
        if code == b'\x48\xcf':
            v.iret = True
        elif code == b'\xfb' and not m.reg_read(x.UC_X86_REG_EFLAGS) & 0x200:
            v.shadow = True
        self.quantum -= 1
        self.ticks += self.tick
        self.timers()

    def exit(self, v, kind):
        """Book one #VMEXIT of `v`; a defect 'clobber:<kind>:<vCPU>' changes R9
        there when it holds a pattern of part 7, 'xmm:...' XMM5."""
        if v.k < 2:
            self.exits[v.k].append(kind)
        if 'clobber:%s:%d' % (kind, v.k) in self.faults:
            value = v.m.reg_read(x.UC_X86_REG_R9)
            if value >> 56 == 0x5A:
                v.m.reg_write(x.UC_X86_REG_R9, value ^ 0x80)
        if 'xmm:%s:%d' % (kind, v.k) in self.faults:
            value = v.m.reg_read(x.UC_X86_REG_XMM5)
            if value >> 56 & 0xFF == 0x5A or value >> 120 & 0xFF == 0xA5:
                v.m.reg_write(x.UC_X86_REG_XMM5, value ^ (1 << 100))
        if 'flags:%s:%d' % (kind, v.k) in self.faults and v.m.reg_read(x.UC_X86_REG_R9) >> 56 == 0x5A:
            v.m.reg_write(x.UC_X86_REG_EFLAGS, v.m.reg_read(x.UC_X86_REG_EFLAGS) ^ 1)      # CF
        if self.stale:
            # 'stale-gpr:<kind>:<vCPU>', 'stale-xmm:...': while the stack pointer
            # is a pattern's (800h into its page, 7F8h once the fetch case has
            # pushed its return address) the board enters with what it saved one
            # exit earlier.
            now = [v.m.reg_read(r) for r in BANK + XMM]
            old, v.bank = v.bank, now
            if old and v.m.reg_read(x.UC_X86_REG_RSP) & 0xFFF in (0x800, 0x7F8):
                for group, regs, values in (('gpr', BANK, old[:14]), ('xmm', XMM, old[14:])):
                    if 'stale-%s:%s:%d' % (group, kind, v.k) in self.faults:
                        for reg, value in zip(regs, values):
                            v.m.reg_write(reg, value)
        if v.k == 0 and self.late is not None:
            self.vcpus[1].apic.irr.add(self.late)
            self.late = None
        # while a pattern of part 7 is loaded: 'flip-gpr:<n>' and 'flip-xmm:<n>'
        # change register n at vCPU 0's WRMSR; 'from-second:<kind>:<vCPU>'
        # changes R9 from the second such exit on
        if v.m.reg_read(x.UC_X86_REG_R9) >> 56 == 0x5A:
            if kind == 'wrmsr' and v.k == 0:
                for n, reg in enumerate(GPRS):
                    if 'flip-gpr:%d' % n in self.faults:
                        v.m.reg_write(reg, v.m.reg_read(reg) ^ 0x80)
                for n, reg in enumerate(XMM):
                    if 'flip-xmm:%d' % n in self.faults:
                        v.m.reg_write(reg, v.m.reg_read(reg) ^ (1 << (64 * (n & 1) + 40)))
            if 'from-second:%s:%d' % (kind, v.k) in self.faults:
                self.seen += 1
                if self.seen > 1:
                    v.m.reg_write(x.UC_X86_REG_R9, v.m.reg_read(x.UC_X86_REG_R9) ^ 0x80)

    # ---- instructions the board intercepts ----
    def instruction(self, v, code):
        """Execute one instruction of INTERCEPTED as the board would."""
        m = v.m
        rip = m.reg_read(x.UC_X86_REG_RIP)
        self.quantum -= 1
        self.ticks += self.tick
        if code in FAULTING:
            kind, vector = FAULTING[code]
            if vector == 0 and m.reg_read(x.UC_X86_REG_ECX):
                raise Stop('DIV by a nonzero ECX')
            if vector == 0 and 'de-as-ud' in self.faults:
                vector = 6
            elif vector == 6 and 'ud-as-de' in self.faults:
                vector = 0
            self.exit(v, kind)
            if 'no-exception:%s:%d' % (kind, v.k) in self.faults:
                m.reg_write(x.UC_X86_REG_RIP, rip + len(code))
                return
            self.deliver(v, vector, rip)
            return
        m.reg_write(x.UC_X86_REG_RIP, rip + len(code))
        rax = m.reg_read(x.UC_X86_REG_RAX)
        ecx = m.reg_read(x.UC_X86_REG_RCX) & 0xFFFFFFFF
        ident = 0 if 'same-id' in self.faults or 'cpuid-id' in self.faults else v.k
        if code == b'\x0f\xa2':
            if rax & 0xFFFFFFFF == 1:
                values = (0xA40F41, ident << 24 | self.n << 16 | 0x800, 0, 1 << 28 | 1 << 9)  # EAX: a machine's signature
            else:
                values = (0, 0, 0, 0)
            for reg, value in zip((x.UC_X86_REG_RAX, x.UC_X86_REG_RBX, x.UC_X86_REG_RCX, x.UC_X86_REG_RDX), values):
                m.reg_write(reg, value)
            self.exit(v, 'cpuid')
        elif code in (b'\x0f\x32', b'\x0f\x30'):
            value = 0xFEE00900 if v.k == 0 or 'ap-is-bsp' in self.faults else 0xFEE00800
            if ecx != 0x1B:
                raise Stop('MSR %x' % ecx)
            if code == b'\x0f\x32':
                m.reg_write(x.UC_X86_REG_RAX, value)
                m.reg_write(x.UC_X86_REG_RDX, 0)
                self.exit(v, 'rdmsr')
            else:
                if m.reg_read(x.UC_X86_REG_RDX) << 32 | rax & 0xFFFFFFFF != value:
                    raise Stop('MSR WRITE REFUSED')
                self.exit(v, 'wrmsr')
        elif code == b'\x0f\x31':
            tsc = self.ticks - (10 ** 12 if 'clock-low:%d' % v.k in self.faults else 0)
            m.reg_write(x.UC_X86_REG_RAX, tsc & 0xFFFFFFFF)
            m.reg_write(x.UC_X86_REG_RDX, tsc >> 32)
            self.exit(v, 'rdtsc')
        elif code in (b'\xee', b'\xec', b'\xef'):
            port = m.reg_read(x.UC_X86_REG_RDX) & 0xFFFF
            if code == b'\xee' and port == 0x3F8:
                if 'stall-line' in self.faults and v.k == 1:
                    # Its processor stops after this byte for longer than
                    # vCPU 0's bound, then goes on.
                    self.faults.remove('stall-line')
                    self.ticks += 3 * 10 ** 9
                    v.resume = self.ticks + 20000 * self.tick
                    self.quantum = 0
                self.text.append(rax & 0xFF)
                self.writers.append(v.k)
                self.exit(v, 'serial')
            elif code == b'\xee' and port in (0x70, 0x71):
                self.cmos_out(v, port, rax & 0xFF)
            elif code == b'\xef' and port == 0xCF8:
                self.exit(v, 'out')
            elif code == b'\xec' and port == 0x3FD:
                m.reg_write(x.UC_X86_REG_RAX, rax & ~0xFF | 0x60)
                self.exit(v, 'in')
            else:
                raise Stop('IOIO REFUSED %x' % port)
        elif code == b'\x0f\x22\xe0':
            if rax != self.head['cr4']:
                raise Stop('CR4 VALUE %x' % rax)
            self.exit(v, 'cr4')
        elif code == b'\x44\x0f\x22\xc0':
            trapped = v.apic.tpr & 15
            v.apic.tpr = (rax & 15) << 4
            if trapped:
                self.exit(v, 'cr8')
        elif code[:2] == b'\x0f\x21':               # MOV DR does not exit
            m.reg_write(x.UC_X86_REG_RAX, v.dr[code[2] >> 3 & 7])
        elif code[:2] == b'\x0f\x23':
            v.dr[code[2] >> 3 & 7] = m.reg_read(x.UC_X86_REG_RDI) if code[2] & 7 == 7 else rax
        else:
            self.exit(v, 'hlt')
            v.halted = True
            v.shadow = False
            if ('spurious-wake' in self.faults and v.k == 1 and v.apic.deadline is None
                    and m.reg_read(x.UC_X86_REG_EFLAGS) & 0x200):
                v.halted = False

    # ---- interrupts ----
    def deliverable(self, v):
        """Whether an NMI or a vector may be delivered at this boundary."""
        if v.nmi and (not v.blocked or 'nmi-nested' in self.faults):
            return True
        return bool(v.apic.top() is not None and v.m.reg_read(x.UC_X86_REG_EFLAGS) & 0x200)

    def deliver(self, v, vector, rip):
        """Push the long-mode frame and enter the handler of `vector` (APM
        vol. 2 sections 8.9.3 and 8.9.4; interrupt gate, IST 0, or 1 for the storm's #DB)."""
        m = v.m
        _, base, _, _ = m.reg_read(x.UC_X86_REG_IDTR)
        low, high = struct.unpack('<QQ', m.mem_read(base + 16 * vector, 16))
        ist = low >> 32 & 7
        if (low >> 40) & 0xFF != 0x8E or ist > (vector == 1) or (low >> 16) & 0xFFFF != 8:
            raise Stop('IDT gate %x' % vector)
        old = m.reg_read(x.UC_X86_REG_RSP)
        flags = m.reg_read(x.UC_X86_REG_EFLAGS)
        top = (old & ~0xF) - 40
        if ist:
            top = struct.unpack('<Q', m.mem_read(m.reg_read(x.UC_X86_REG_TR)[1] + 0x24, 8))[0] - 40
        if 'push-hit-lost' not in self.faults:
            self.watch(v, top, 40)
        m.mem_write(top, struct.pack('<5Q', rip, m.reg_read(x.UC_X86_REG_CS), flags, old, 0x10))
        m.reg_write(x.UC_X86_REG_RSP, top)
        m.reg_write(x.UC_X86_REG_EFLAGS, flags & ~0x10300)
        m.reg_write(x.UC_X86_REG_RIP, (low & 0xFFFF) | (low >> 48) << 16 | (high & 0xFFFFFFFF) << 32)

    def take(self, v):
        """Deliver the NMI, or the highest vector, that is deliverable now."""
        rip = v.m.reg_read(x.UC_X86_REG_RIP)
        if v.nmi and (not v.blocked or 'nmi-nested' in self.faults):
            v.queued = max(v.queued - 1, 0)
            v.nmi, v.blocked = v.queued > 0, True
            self.deliver(v, 2, rip)
            return
        vector = v.apic.top()
        v.apic.irr.remove(vector)
        v.apic.isr.add(vector)
        self.deliver(v, vector, rip)

    def wakes(self, v):
        """Whether the halted vCPU leaves HLT (APM vol. 3 HLT)."""
        if v.nmi and not v.blocked and 'no-nmi-wake' not in self.faults:
            if 'nmi-lost-at-wake' in self.faults:
                v.nmi = False
            return True
        if v.m.reg_read(x.UC_X86_REG_EFLAGS) & 0x200:
            return v.apic.top() is not None
        return 'wake-if0' in self.faults and bool(v.apic.irr)

    def command(self):
        """The last command vCPU 0 gave."""
        return self.block[P_MAIL * PAGE + 8]

    def timers(self):
        """Request the vector of each one-shot timer whose deadline passed, and that of the RTC. A board without the
        forced exit would do it at an exit only: 'lose-edges:<vCPU>' and 'lose-rtc' lose them while both compute."""
        if self.rtc is not None and self.ticks >= self.rtc:
            self.rtc = self.ticks + RTC_TICKS       # from the sample on, as stock_rtc_tick()
            low, high = self.irq8
            if not low & 0x10000 and 'lose-rtc' not in self.faults:
                self.vcpus[high >> 24].apic.irr.add(low & 0xFF)
        for v in self.vcpus[:2]:
            a = v.apic
            if a.deadline is not None and self.ticks >= a.deadline:
                a.deadline = None
                if self.command() == CMD_COMPUTE:
                    self.quiet.append(len(self.exits[v.k]) - v.armed)
                    if 'lose-edges:%d' % v.k in self.faults:
                        continue
                if 'lose-timer:%d' % v.k in self.faults:   # one expiry only
                    self.faults.remove('lose-timer:%d' % v.k)
                elif 'late-timer' in self.faults and v.k == 1:
                    self.late = a.lvtt & 0xFF       # until vCPU 0 exits
                elif not a.lvtt & 0x10000 and 'lose-timers:%d' % v.k not in self.faults:
                    a.irr.add(a.lvtt & 0xFF)

    # ---- RTC and I/O APIC, as far as part 10 uses them ----
    def cmos_out(self, v, port, value):
        """OUT to port 70h or 71h: register B of the RTC, its periodic interrupt at the rate register A has at reset."""
        if port == 0x70:
            if self.rtc is not None:
                self.rtc_span[1] = [len(e) for e in self.exits]
            self.cmos = value
        elif self.cmos != 0x0B:
            raise Stop('CMOS REGISTER %x' % self.cmos)
        else:
            self.rtc = self.ticks + RTC_TICKS if value & 0x40 else None
        self.exit(v, 'cmos')
        if port == 0x71 and self.rtc is not None:
            self.rtc_span = [[len(e) for e in self.exits], None]

    def ioapic_write(self, v, offset, size, value):
        """A store to IOREGSEL or IOWIN: the entry of IRQ8 only."""
        if size != 4 or offset not in (0, 0x10) or offset and self.ioregsel not in (0x20, 0x21):
            raise Stop('I/O APIC store of %d bytes to %x, register %x' % (size, offset, self.ioregsel))
        if offset:
            self.irq8[self.ioregsel - 0x20] = value
        else:
            self.ioregsel = value
        self.exit(v, 'ioapic')

    # ---- local APIC ----
    def apic_read(self, v, offset, size):
        """A load from vCPU `v`'s local APIC page."""
        a = v.apic
        if size != 4:
            raise Stop('xAPIC load width %d' % size)
        self.exit(v, 'apic-read')
        if offset == 0x20:
            if 'id-register:%d' % v.k in self.faults:
                return 5 << 24
            return (0 if 'same-id' in self.faults else v.k) << 24
        if offset == 0x80:
            return a.tpr
        raise Stop('xAPIC load of %x' % offset)

    def apic_write(self, v, offset, size, value):
        """A store to vCPU `v`'s local APIC page."""
        a = v.apic
        if size != 4:
            raise Stop('xAPIC store width %d' % size)
        if offset == 0x80:
            a.tpr = value
        elif offset == 0xB0:
            if a.isr:
                a.isr.remove(max(a.isr))
            if v.again is not None:
                a.irr.add(v.again)
                v.again = None
        elif offset == 0xD0:
            a.ldr = value
        elif offset == 0xF0:
            a.svr = value
        elif offset == 0x300:
            self.message(v, value, a.icr_high)
        elif offset == 0x310:
            a.icr_high = value
        elif offset == 0x320:
            a.lvtt = value
            command = self.block[P_MAIL * PAGE + 8]
            if 'stall-spin' in self.faults and v.k == 1 and command == CMD_SPIN:
                v.resume, self.stalled, self.quantum = self.ticks + 10 ** 15, True, 0
        elif offset == 0x380:
            if a.tdcr != 0xB and value:
                raise Stop('TIMER DIVIDE')
            a.deadline = self.ticks + value // 4 if value else None     # 1 tick = 4 ns
            v.armed = len(self.exits[v.k]) + 1      # this store's exit is booked below
        elif offset == 0x3E0:
            a.tdcr = value
        else:
            raise Stop('xAPIC store to %x' % offset)
        self.exit(v, 'apic-write')

    def addressed(self, to, source, low, high):
        """Whether an ICR write by `source` addresses `to` (APM vol. 2
        sections 16.5 and 16.6.1; flat logical model only)."""
        shorthand = low >> 18 & 3
        if shorthand:
            return (to is source) if shorthand == 1 else (shorthand == 2 or to is not source)
        dest = high >> 24
        if dest == 0xFF:
            return True
        return bool(to.apic.ldr >> 24 & dest) if low & 0x800 else dest == to.k

    def message(self, source, low, high):
        """One ICR write (APM vol. 2 sections 16.5 and 16.6)."""
        kind, vector = low >> 8 & 7, low & 0xFF
        targets = [v for v in self.vcpus if self.addressed(v, source, low, high)]
        if not targets:
            self.drops.append((low, high))
            targets = [v for v in self.vcpus[:2] if 'stray:%d' % v.k in self.faults]
            if not targets:
                return
        accepting = [v for v in targets if v.apic.svr & 0x100]
        if kind == 1:
            if not accepting:
                return
            # A focus processor, with checking enabled (SVR bit 9 = 0), takes
            # it; otherwise all candidates arbitrate (section 16.6.2).
            accepting = [v for v in accepting if not v.apic.svr & 0x200 and
                         (vector in v.apic.irr or vector in v.apic.isr)] or accepting
            if 'lowest-highest' in self.faults:
                accepting = [max(accepting, key=lambda v: (v.apic.apr(), v.k))]
            elif 'lowest-tie' in self.faults:
                accepting = [min(accepting, key=lambda v: (v.apic.apr(), v.k))]
            else:
                accepting = [min(accepting, key=lambda v: (v.apic.apr(), -v.k))]
        if kind in (0, 1):
            if 'lose:%x' % vector in self.faults:
                return
            if 'echo:%x' % vector in self.faults and source not in accepting:
                accepting = accepting + [source]    # the sender takes it too
            for v in accepting:
                v.apic.irr.add(vector)
                if 'twice:%x' % vector in self.faults:
                    v.again = vector
        elif kind == 4:
            for v in targets:
                v.nmi = True
                if 'nmi-counted' in self.faults:
                    v.queued += 1
        elif kind == 5:
            for v in targets:
                lost = 'init-lost' in self.faults or 'second-init-lost' in self.faults and len(v.arrived) == 2
                if v.k and v is not source and not (lost and v.life == 'running'):
                    self.init(v)
        elif kind == 6:
            for v in targets:
                if (v is not source and (v.life == 'wait' or 'second-sipi' in self.faults)
                        and (v.inited or 'needs-init' not in self.faults)):
                    v.life, v.vector = 'running', (8 if 'always-8000' in self.faults else
                                                   9 if 'always-9000' in self.faults else vector)
                    self.sipi_accepted += 1
        else:
            raise Stop('MESSAGE TYPE %d' % kind)

    # ---- the run ----
    def step(self, v, quantum):
        """Run vCPU `v` for up to `quantum` instructions."""
        if self.ticks < v.resume:
            return False
        if v.vector is not None:
            self.start(v)
        if v.life != 'running':
            return False
        if v.halted:
            if not self.wakes(v):
                return False
            v.halted = False
        self.current, self.quantum = v, quantum
        while self.quantum > 0 and v.life == 'running' and v.vector is None and not v.halted:
            self.pending = None
            v.m.emu_start(v.m.reg_read(x.UC_X86_REG_RIP), 2 ** 64 - 1)
            pending, self.pending = self.pending, None
            if pending is None:
                if self.quantum > 0 and v.life == 'running' and v.vector is None:
                    raise Stop('EMULATION STOPPED at %x' % v.m.reg_read(x.UC_X86_REG_RIP))
            elif pending[0] == 'interrupt':
                self.take(v)
            elif pending[0] == 'debug':
                self.debug(v)
            else:
                self.instruction(v, pending[1])
        return True

    def run(self, limit=4_000_000):
        """Run until no vCPU can run (stop 'GUEST HLT') or a stop."""
        try:
            end = self.ticks + self.tick * limit
            while self.ticks < end:
                ran = [self.step(self.vcpus[k], self.schedule[k]) for k in range(min(self.n, 2))]
                if any(ran):
                    continue
                deadlines = [v.apic.deadline for v in self.vcpus[:2] if v.apic.deadline is not None]
                deadlines += [v.resume for v in self.vcpus[:2] if v.life == 'running' and v.resume > self.ticks]
                if not deadlines:
                    raise Stop('GUEST HLT')
                self.ticks = max(self.ticks, min(deadlines))
                self.timers()
            raise Stop('RUN LIMIT')
        except Stop as reason:
            self.stop = str(reason)
        return self

    def lines(self):
        """The serial output split into lines; a final '' after a CR LF."""
        return self.text.decode('ascii').split('\r\n')


IMAGES = {}


def board(variant='', limit=4_000_000, **kw):
    """One run of the image of `variant`, of at most `limit` instructions."""
    return Board(IMAGES[variant], **kw).run(limit)


def parts(lines):
    """The verdict lines without the values that depend on the schedule."""
    return [l.split(':NMI2-DELAY=')[0].split(':EBX1=')[0].split(':SP=')[0] for l in lines]


def passing(novcpu='SMP:FIXTURE:NOVCPU:PASS'):
    """The verdict lines of a pass, as parts() gives them."""
    return ['SMP:FIXTURE:IDENTITY:PASS', 'SMP:FIXTURE:START:PASS', 'SMP:FIXTURE:REALGP:PASS', 'SMP:FIXTURE:MESSAGES:PASS',
            'SMP:FIXTURE:HALT:PASS', novcpu, 'SMP:FIXTURE:CLOCK:PASS', 'SMP:FIXTURE:REGS:PASS',
            'SMP:FIXTURE:SPIN:VCPU=1:OUT', 'SMP:FIXTURE:SPIN:PASS', 'SMP:FIXTURE:APSTART:PASS',
            'SMP:FIXTURE:PASS', '']


class Replay(unittest.TestCase):
    """The guest on the model: passing runs on every schedule, the absent
    variant, and one defect of the model per test that the guest has to
    name."""

    def test_passes_on_every_schedule(self):
        for schedule in SCHEDULES:
            with self.subTest(schedule=schedule):
                b = board(schedule=schedule)
                lines = b.lines()
                self.assertEqual(b.stop, 'GUEST HLT', lines)
                self.assertEqual(lines[:2], [
                    'SMP:FIXTURE:VCPUS=0000000000000004',
                    'SMP:FIXTURE:ID0:APIC=0000000000000000:EBX=0000000000040800:BASE=00000000FEE00900'], lines)
                self.assertEqual(parts(lines[2:]), passing(), lines)
                self.assertEqual(lines[2], 'SMP:FIXTURE:IDENTITY:PASS:EBX1=0000000001040800')
                # the WRMSR lies where the guest expects it; FLAGS is the run's own (the OR before it leaves AF undefined)
                self.assertEqual(bytes(b.low[START_PAGE + REAL_IP:START_PAGE + REAL_IP + 2]), b'\x0f\x30')
                self.assertRegex(lines[4], '^SMP:FIXTURE:REALGP:PASS:SP=%016X:IP=%016X:CS=%016X:FLAGS=0{12}[0-9A-F]{4}$' % (
                    REAL_TOP - 6, REAL_IP, START_PAGE >> 4))
                self.check_end(b)

    def check_end(self, b):
        """The state at the end of a passing run."""
        zero, one = b.vcpus[0], b.vcpus[1]
        # both halted for good; one arrival through the first vector and two on
        # the fresh page, each from one STARTUP; the absent ID dropped once
        self.assertTrue(zero.halted and one.halted)
        for v in (zero, one):
            self.assertFalse(v.m.reg_read(x.UC_X86_REG_EFLAGS) & 0x200)
            self.assertIsNone(v.apic.deadline)
        self.assertEqual((one.arrived, b.sipi_accepted), ([START_PAGE, FRESH_PAGE, FRESH_PAGE], 3))
        self.assertEqual(b.drops, [(0x4057, b.n << 24)])
        # each serial line comes from one vCPU; only the SPIN line from vCPU 1
        start, owners = 0, []
        for line in b.text.split(b'\n')[:-1]:
            end = start + len(line) + 1
            owners.append((line.rstrip(b'\r').decode(), set(b.writers[start:end])))
            start = end
        self.assertEqual([(l, o) for l, o in owners if o != {0}], [('SMP:FIXTURE:SPIN:VCPU=1:OUT', {1})])
        # part 8: vCPU 1 loops with IF = 0; between READY and GO it has only
        # the kick's exit, and vCPU 0 only the first fetch of the page
        self.assertFalse(b.spin_if)
        at_ready, at_go = b.spin
        self.assertEqual(b.exits[1][at_ready[1]:at_go[1]], ['kick-spin'])
        self.assertEqual(b.exits[0][at_ready[0]:at_go[0]], ['fetch'])
        # up to part 12 vCPU 1 never makes a first fetch, so never changes the
        # nested table; vCPU 0 makes the one of part 7. In part 12 vCPU 1 makes
        # two, both before 64-bit mode
        self.assertEqual(b.first_fetch[-3:], [(0, BLOCK + P_SPIN * PAGE), (1, FRESH_PAGE), (1, HIGH_PAGE)])
        self.assertEqual([p for k, p in b.first_fetch if k == 1], [FRESH_PAGE, HIGH_PAGE])
        self.assertIn((0, BLOCK + P_TOUCH * PAGE), b.first_fetch)
        # what HV:SMP:APSTART counts: PAGES=2:HIGH=1:FLIPS=1
        self.assertEqual((one.granted, one.flips, zero.granted), ([FRESH_PAGE, HIGH_PAGE], 1, []))
        # the exits of the starts are the firmware's; the store is the fixture's own
        self.assertEqual(one.steps, [REAL_FAULT + FIRMWARE_AGAIN, FIRMWARE_FIRST, ['write'] + FIRMWARE_AGAIN])
        # the pages written after they were executed are part 7's and the two of part 12
        self.assertEqual((b.rights[START_PAGE], b.rights[LATE_PAGE]), ('rx', 'rx'))
        self.assertEqual(sorted(p for p, r in b.rights.items() if r == 'rwx'),
                         [FRESH_PAGE, BLOCK + P_TOUCH * PAGE, HIGH_PAGE])
        # every kind of exit of part 7 happened on both vCPUs
        for k in (0, 1):
            self.assertLessEqual({'cpuid', 'rdmsr', 'wrmsr', 'rdtsc', 'in', 'out', 'apic-read', 'apic-write',
                                  'cr4', 'cr8', 'ud', 'de', 'vmmcall', 'rdtscp', 'stgi',
                                  'xsetbv', 'hlt'}, set(b.exits[k]))

    def test_both_compute(self):
        """The guest of the images with the forced exit: two more parts, in whose loops no vCPU exits."""
        want = passing()
        want[-3:-3] = ['SMP:FIXTURE:COMPUTE:PASS', 'SMP:FIXTURE:RTC:PASS']
        for schedule in SCHEDULES:
            with self.subTest(schedule=schedule):
                b = board('fexit', schedule=schedule)
                self.assertEqual((parts(b.lines()[2:]), b.stop), (want, 'GUEST HLT'), b.lines())
                self.check_end(b)
                self.assertEqual(b.quiet, [0] * 8)
                on, off = b.rtc_span
                self.assertEqual(b.exits[0][on[0]:off[0]], [])
                self.assertEqual(b.exits[1][on[1]:off[1]][:16], ['apic-write'] * 16)    # its EOIs
                self.assertEqual((b.rtc, b.irq8), (None, [0x10000, 1 << 24]))

    def test_no_exit_while_both_compute(self):
        self.fails('lose-edges:0', 'COMPUTE', 'OWN-TIMER-BOTH-COMPUTE', [(50, 50)], 'fexit')
        self.fails('lose-edges:1', 'COMPUTE', 'VCPU1-CODE', [(50, 50)], 'fexit')
        self.fails('lose-rtc', 'RTC', 'EDGES-BOTH-COMPUTE', [(50, 50)], 'fexit')

    def test_start_pages_the_board_must_refuse(self):
        before = passing()[:-3]     # every verdict line up to SPIN
        for variant, stop, granted in (
                ('high', 'NESTED PAGE FAULT fetch 900000', [FRESH_PAGE]),
                ('real', 'NESTED PAGE FAULT fetch 100000', [FRESH_PAGE]),
                ('pages', 'AP START PAGE LIMIT 28000', [FRESH_PAGE + n * PAGE for n in range(APSTART_PAGES)]),
                ('io', 'IOIO REFUSED before long mode', [FRESH_PAGE])):
            for schedule in SCHEDULES:
                with self.subTest(variant=variant, schedule=schedule):
                    b = board(variant, schedule=schedule)
                    self.assertEqual((parts(b.lines()[2:]), b.stop), (before + [''], stop))
                    self.assertEqual(b.vcpus[1].granted, granted)

    def test_negative_images_pass_without_the_rule(self):
        for variant, fault in (('high', 'pei-block'), ('real', 'real-above-hole'), ('pages', 'no-start-limit'),
                               ('io', 'start-port')):
            b = board(variant, faults=[fault])
            self.assertEqual((parts(b.lines()[2:]), b.stop), (passing(), 'GUEST HLT'), variant)
        # and the board of before, without the owner, stops at the first fetch
        b = board(faults=['no-start-owner'])
        self.assertEqual((b.stop, b.lines()[-2]), ('NESTED PAGE FAULT fetch 20000', 'SMP:FIXTURE:SPIN:PASS'))

    def test_defects_of_the_fresh_starts(self):
        self.fails('init-lost', 'APSTART', 'FRESH-PAGES-ARRIVE', [(50, 50)])
        self.fails('second-init-lost', 'APSTART', 'RESTART-ARRIVES', [(50, 50)])
        self.fails('count-lost', 'APSTART', 'START-PAGE-COUNT', [(50, 50)])
        self.fails('always-9000', 'APSTART', 'ONE-ENTRY-PER-START', [(50, 50)])
        self.fails('restart-fresh', 'APSTART', 'ONE-ENTRY-PER-START', [(50, 50)])
        self.fails('start-write-lost', 'APSTART', 'STORE-BEFORE-LONG-MODE', [(50, 50)])

    def test_storm(self):
        head = ['SMP:FIXTURE:IDENTITY:PASS', 'SMP:FIXTURE:START:PASS', 'SMP:FIXTURE:REALGP:PASS']
        for schedule in SCHEDULES:
            with self.subTest(schedule=schedule):
                b = board('storm', schedule=schedule)
                lines = b.lines()
                self.assertEqual((b.stop, parts(lines[2:5])), ('GUEST HLT', head), lines)
                self.assertGreaterEqual(int(lines[5].removeprefix('SMP:FIXTURE:STORM:CODE:PASS:RAN='), 16), 100)
                self.assertEqual(lines[6:], ['SMP:FIXTURE:STORM:STACK:PASS:RAN=0000000000000000', 'SMP:FIXTURE:PASS', ''])
                self.assertEqual(b.vcpus[1].arrived, [START_PAGE] * 3)
                self.assertTrue(b.vcpus[0].halted and b.vcpus[1].halted)
                self.assertGreater(b.exits[1].count('db'), 200)
        # a processor that does not report the hit of the push: the handler runs once
        lines = board('storm', faults=['push-hit-lost']).lines()
        self.assertEqual(lines[6:], ['SMP:FIXTURE:STORM:STACK:PASS:RAN=0000000000000001', 'SMP:FIXTURE:PASS', ''])

    def test_defects_of_the_storm(self):
        # 'hits-lost', 'store-hit-lost': vCPU 1 runs past its store with no #DB, and RAN = 0 would look like a storm
        for fault, case in (('storm-once', 'BEGINS'), ('hits-lost', 'BEGINS'), ('store-hit-lost', 'BEGINS'),
                            ('dr-kept', 'DR0-AFTER-INIT'), ('lose:52', 'SELF'),
                            ('lose-timers:0', 'VCPU0-TIMER')):
            self.fails(fault, 'STORM', case, [(50, 50)], 'storm')
        # without INIT the storm outlives the verdict: vCPU 0 halts, vCPU 1 never does
        for fault, case in (('init-lost', 'INIT-ENDS-IT'), ('second-init-lost', 'RESTART-ARRIVES')):
            b = board('storm', limit=700_000, faults=[fault], tick=4 * TICKS)
            lines = b.lines()
            self.assertTrue(lines[-2].startswith('SMP:FIXTURE:STORM:FAIL:CASE=%s:' % case), (b.stop, lines))
            self.assertEqual((b.stop, b.vcpus[0].halted, b.vcpus[1].halted), ('RUN LIMIT', True, False))

    def test_defects_of_the_fault_in_real_mode(self):
        for fault, case, got in (('real-lose', 'HANDLER-ONCE', 0), ('real-vector', 'HANDLER-ONCE', 0x100),
                                 ('real-error-code', 'FRAME-6-BYTES', REAL_TOP - 8), ('real-past', 'RETURN-IP', REAL_IP + 2),
                                 ('real-cs', 'RETURN-CS', START_PAGE >> 4 ^ 0x100), ('real-flags', 'RETURN-FLAGS', None),
                                 ('real-efer', 'EFER-KEPT', SCE)):
            self.fails(fault, 'REALGP', case, [(50, 50)])
            line = board(faults=[fault]).lines()[-2]
            if got is not None:
                self.assertIn(':GOT=%016X:' % got, line)

    def test_two_vcpus_only(self):
        b = board(n=2)
        self.assertEqual(parts(b.lines()[2:]), passing(), b.lines())
        self.check_end(b)

    def test_vcpu0_gives_up_while_vcpu1_prints(self):
        # vCPU 0's ten seconds pass at the first byte of vCPU 1's line: the
        # line stays whole and the FAIL line follows it
        for schedule in ((50, 50), (1, 1)):
            with self.subTest(schedule=schedule):
                lines = board(faults=['stall-line'], schedule=schedule).lines()
                self.assertEqual(lines[-3], 'SMP:FIXTURE:SPIN:VCPU=1:OUT', lines)
                self.assertTrue(lines[-2].startswith('SMP:FIXTURE:SPIN:FAIL:CASE=VCPU1-LEAVES:'), lines)

    def test_vcpu1_never_reaches_its_loop(self):
        # vCPU 1's processor stops when it takes the command of part 8
        self.fails('stall-spin', 'SPIN', 'VCPU1-NEVER-SPINS')

    def test_lost_timer_of_a_halted_vcpu0(self):
        self.fails('lose-timer:0', 'REGS', 'HLT-NOT-WOKEN', [(50, 50)])

    def test_count_255_skips_the_absent_id(self):
        b = board(n=255)
        lines = b.lines()
        self.assertEqual(parts(lines[2:]), passing('SMP:FIXTURE:NOVCPU:SKIP:VCPUS=00000000000000FF'), lines)
        self.assertEqual(b.drops, [])

    def test_count_below_two_fails_by_name(self):
        b = board(n=1)
        self.assertEqual(b.lines()[-2:], [
            'SMP:FIXTURE:IDENTITY:FAIL:CASE=COUNT:GOT=0000000000000001:WANT=0000000000000002:AP=0000000000000000', ''])
        self.assertEqual(b.stop, 'GUEST HLT')

    def test_absent_variant_halts_without_pass(self):
        for schedule in SCHEDULES:
            b = board('absent', schedule=schedule)
            self.assertEqual(b.lines()[2:], ['SMP:FIXTURE:ABSENT:SENT:ID=0000000000000004', ''])
            self.assertEqual(b.stop, 'GUEST HLT')
            self.assertEqual((b.sipi_accepted, b.vcpus[1].arrived, b.vcpus[1].life), (0, [], 'wait'))
            self.assertEqual(b.drops, [(0x4500, 4 << 24), (0x4609, 4 << 24)])
            self.assertTrue(b.vcpus[0].halted)
            self.assertFalse(b.vcpus[0].m.reg_read(x.UC_X86_REG_EFLAGS) & 0x200)
        lines = board('absent', n=255).lines()
        self.assertEqual(lines[2:], ['SMP:FIXTURE:ABSENT:SKIP:VCPUS=00000000000000FF', ''])

    def fails(self, fault, part, case, schedules=((50, 50), (1, 1)), variant=''):
        """Under `fault` the guest of `variant` ends with the FAIL line of
        `part` and `case`, without a PASS line."""
        # A lost event is found when a 10 s bound of the guest passes; time
        # runs four times faster here to get there sooner. Only for equal
        # quanta: a skewed schedule would then exceed the bounds by itself.
        for schedule in schedules:
            with self.subTest(fault=fault, schedule=schedule):
                b = board(variant, faults=[fault], schedule=schedule, tick=4 * TICKS)
                lines = b.lines()
                head = 'SMP:FIXTURE:%s:FAIL:CASE=%s:' % (part, case)
                self.assertTrue(len(lines) > 1 and lines[-2].startswith(head), (b.stop, lines))
                self.assertNotIn('SMP:FIXTURE:PASS', lines)
                self.assertEqual(b.stop, 'GUEST HLT', lines)

    def test_lost_fixed_message(self):
        for vector, case in ((0x50, 'FIXED-TO-VCPU1'), (0x51, 'FIXED-TO-VCPU0'), (0x52, 'SELF'),
                             (0x53, 'ALL-EXCLUDING-SELF')):
            self.fails('lose:%x' % vector, 'MESSAGES', case, [(50, 50)])
        self.fails('lose:55', 'HALT', 'IF1-WOKEN-BY-MESSAGE')

    def test_nmi_delivered_nested(self):
        self.fails('nmi-nested', 'MESSAGES', 'NMI-NESTED')

    def test_second_startup_accepted(self):
        for schedule in ((50, 50), (1, 1)):
            b = board(faults=['second-sipi'], schedule=schedule)
            lines = b.lines()
            self.assertTrue(lines[-2].startswith('SMP:FIXTURE:START:FAIL:CASE=SECOND-STARTUP-IGNORED:'), lines)
            self.assertNotIn('SMP:FIXTURE:PASS', lines)

    def test_startup_vector_ignored(self):
        # a board that starts every vCPU at page 8000h takes the late entry
        self.fails('always-8000', 'START', 'SECOND-STARTUP-IGNORED', [(50, 50)])

    def test_flags_lost_across_an_exit(self):
        for kind, case in (('cpuid', 'CPUID'), ('rdtsc', 'RDTSC'), ('apic-write', 'APIC-WRITE'), ('de', 'DE')):
            for k in (0, 1):
                self.fails('flags:%s:%d' % (kind, k), 'REGS', case, [(50, 50)])

    def test_fixed_message_wakes_with_if_clear(self):
        self.fails('wake-if0', 'HALT', 'IF0-WOKEN-BY-FIXED')

    def test_nmi_does_not_wake(self):
        self.fails('no-nmi-wake', 'HALT', 'IF0-WOKEN-BY-NMI')

    def test_same_apic_id(self):
        self.fails('same-id', 'IDENTITY', 'VCPU1-APICID')

    def test_fixed_message_also_in_the_sender(self):
        self.fails('echo:50', 'MESSAGES', 'FIXED-TO-VCPU1')
        self.fails('echo:51', 'MESSAGES', 'FIXED-TO-VCPU0')

    def test_kick_delivered_as_nmi(self):
        self.fails('kick-nmi', 'SPIN', 'NMI-COUNT')

    def test_divide_error_injected_as_invalid_opcode(self):
        self.fails('de-as-ud', 'REGS', 'DE')

    def test_invalid_opcode_injected_as_divide_error(self):
        b = board(faults=['ud-as-de'])
        lines = b.lines()
        self.assertTrue(lines[-2].startswith('SMP:FIXTURE:FAIL:TRAP:S0='), lines)
        self.assertEqual(b.vcpus[1].life, 'wait')       # the INIT of the trap

    def test_wrong_lowest_priority_winner(self):
        self.fails('lowest-highest', 'MESSAGES', 'LOWEST-WINNER-VCPU1')
        self.fails('lowest-tie', 'MESSAGES', 'LOWEST-TIE-HIGHEST-ID')

    def test_clock_below_the_other_vcpu(self):
        for k in (0, 1):
            self.fails('clock-low:%d' % k, 'CLOCK', 'BELOW-THE-OTHER-VCPU')

    def test_identity_of_each_vcpu(self):
        self.fails('id-register:0', 'IDENTITY', 'VCPU0-APICID', [(50, 50)])
        self.fails('cpuid-id', 'IDENTITY', 'VCPU1-EBX', [(50, 50)])
        self.fails('ap-is-bsp', 'IDENTITY', 'VCPU1-BASE', [(50, 50)])

    def test_start_of_vcpu1(self):
        # a board that takes STARTUP only after INIT passes; one that starts
        # vCPU 1 once more does not
        b = board(faults=['needs-init'])
        self.assertEqual(parts(b.lines()[2:]), passing(), b.lines())
        self.fails('restart', 'START', 'ONE-ARRIVAL', [(50, 50)])

    def test_message_delivered_twice_or_to_the_wrong_vcpu(self):
        self.fails('twice:50', 'MESSAGES', 'FIXED-TO-VCPU1', [(50, 50)])
        self.fails('echo:53', 'MESSAGES', 'ALL-EXCLUDING-SELF', [(50, 50)])
        for k in (0, 1):
            self.fails('stray:%d' % k, 'NOVCPU', 'DELIVERED', [(50, 50)])

    def test_nmis_counted_instead_of_latched(self):
        self.fails('nmi-counted', 'MESSAGES', 'NMI-COUNT', [(50, 50)])

    def test_halt_that_ends_wrongly(self):
        self.fails('spurious-wake', 'HALT', 'IF1-AWAKE-WITHOUT-MESSAGE', [(50, 50)])
        self.fails('nmi-lost-at-wake', 'HALT', 'IF0-WOKEN-BY-NMI', [(50, 50)])
        self.fails('late-timer', 'HALT', 'OWN-TIMER-PEER-NEVER-EXITS', [(50, 50)])

    def test_every_register_is_compared(self):
        for n in range(16):
            self.fails('flip-gpr:%d' % n, 'REGS', 'WRMSR', [(50, 50)])
            self.fails('flip-xmm:%d' % n, 'REGS', 'WRMSR', [(50, 50)])

    def test_instruction_that_raises_no_exception(self):
        for kind, case in (('ud', 'UD'), ('de', 'DE'), ('vmmcall', 'VMMCALL'), ('rdtscp', 'RDTSCP'),
                           ('stgi', 'STGI'), ('xsetbv', 'XSETBV')):
            for k in (0, 1):
                self.fails('no-exception:%s:%d' % (kind, k), 'REGS', case, [(50, 50)])

    def test_register_lost_only_on_a_later_pass(self):
        for k in (0, 1):
            self.fails('from-second:cpuid:%d' % k, 'REGS', 'CPUID', [(50, 50)])

    def test_timer_lost_on_every_pass(self):
        # vCPU 1 has to wake vCPU 0 once for each pass
        self.fails('lose-timers:0', 'REGS', 'HLT-NOT-WOKEN', [(50, 50)])

    def test_register_lost_across_an_exit(self):
        # each exit of part 7, on either vCPU, is named by its own case
        for kind, case in EXIT_CASES:
            for k in (0, 1):
                self.fails('clobber:%s:%d' % (kind, k), 'REGS', case, [(50, 50)])
        self.fails('clobber:fetch:0', 'REGS', 'FIRST-FETCH', [(50, 50)])
        self.fails('clobber:write-fault:0', 'REGS', 'WRITE-FAULT', [(50, 50)])
        self.fails('clobber:kick-spin:1', 'SPIN', 'REGS-ACROSS-KICK', [(50, 50), (1, 1)])
        for k in (0, 1):
            self.fails('xmm:cpuid:%d' % k, 'REGS', 'CPUID', [(1, 1)])

    def test_bank_of_an_earlier_exit_is_seen(self):
        # every exit of parts 7 and 8, general registers and XMM registers
        points = [(kind, case, k) for kind, case in EXIT_CASES for k in (0, 1)]
        points += [('fetch', 'FIRST-FETCH', 0), ('write-fault', 'WRITE-FAULT', 0),
                   ('kick-spin', 'REGS-ACROSS-KICK', 1)]
        for kind, case, k in points:
            part = 'SPIN' if kind == 'kick-spin' else 'REGS'
            for group in ('gpr', 'xmm'):
                self.fails('stale-%s:%s:%d' % (group, kind, k), part, case, [(50, 50)])


def setUpModule():
    """Build every variant once; a process of run_all has them already."""
    if not IMAGES:
        for variant in MODES:
            IMAGES[variant] = build(variant)


def take_images(images):
    """Start of a process of run_all: use the images the first process built."""
    IMAGES.update(images)


def run_one(name):
    """Run one test of Replay in this process: (passed, what unittest prints)."""
    if not IMAGES:
        raise RuntimeError('no images: processes that build them write the same files')
    out = io.StringIO()
    done = unittest.TextTestRunner(out).run(unittest.TestSuite([Replay(name)]))
    return done.wasSuccessful() and done.testsRun == 1 and not done.skipped, out.getvalue()


def run_all():
    """Run every test of Replay in processes that share the images built here.
    Print what each failing one prints. True: all passed."""
    setUpModule()
    names = unittest.defaultTestLoader.getTestCaseNames(Replay)
    with ProcessPoolExecutor(min(8, os.cpu_count() or 1), initializer=take_images, initargs=(IMAGES,)) as pool:
        failed = [text for passed, text in pool.map(run_one, names) if not passed]
    print(*failed, sep='\n', end='')
    print('Ran %d tests in processes: %s' % (len(names), 'FAILED (%d)' % len(failed) if failed else 'OK'))
    return bool(names) and not failed


if __name__ == '__main__':
    sys.exit(unittest.main() if len(sys.argv) > 1 else not run_all())
