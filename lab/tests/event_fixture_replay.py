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
  and writes of DR6 and DR7, of which a write in compatibility mode takes
  bits 31:0. CR8 and the xAPIC TPR are one register (APM Vol. 2
  section 16.6.4): a store to the xAPIC TPR sets all eight bits, a MOV to
  CR8 sets the class and clears the sub-class. The one-shot timer has no
  clock here: it expires when the guest halts, or at the third read of IRR
  after it was started, which is where the board would have sampled its
  clock;
- a requested vector that the task priority holds back stays in IRR and is
  taken when a MOV to CR8 with RFLAGS.IF set lowers the priority below its
  class, before the next instruction (sections 8.5.2 and 15.21.4);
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
  event as return RIP (sections 8.2.9 and 8.2.15);
- RSM, RDPRU, MONITORX and MWAITX as a #UD through vector 6 at the
  instruction, which is what the board injects, and CPUID as the board
  answers a leaf outside its policy: zero in all four registers. No other
  CPUID leaf is modelled here; see the next item;
- CPUID leaves 1 and 80000001h: EDX from the board's leaf table, the other
  registers zero;
- the instructions the board completes: CPUID leaf 0 from the leaf table,
  RDTSC and IN AL,DX from COM1's line status register, each followed by the
  single-step trap through vector 1 with DR6.BS set when RFLAGS.TF is set;
- RDMSR and WRMSR of FS.base, SFMASK and PAT with the board's value checks
  (stock_exit_msr.h): a refused value is a #GP(0) through vector 13 at the
  WRMSR and changes nothing; SFMASK keeps bits 31:0;
- RFLAGS.RF (sections 3.1.6 and 8.2.2): set in the image a fault pushes,
  loaded by IRETQ, and clear again once the instruction after that IRETQ has
  completed, whoever completed it. Unicorn does none of this;
- the xAPIC version register, and fw_cfg item 0 through ports 510h and 511h;
- the register accesses of part 12 as the board answers them: EFER, CR4,
  APIC_BASE and PerfCtr0, RDPMC, INVLPGB, INVPCID and TLBSYNC, and RDTSC and
  RDPMC at CPL 3 by CR4.TSD and CR4.PCE, and CLGI there as #UD
  (stock_svm_ud.h). A fault at CPL 3 is delivered on the stack RSP0 of the TSS
  names, with the user CS and SS in its frame (AMD APM vol. 2, 24593 Rev. 3.46,
  section 8.9.3, physical pp. 746-748). The processor loads a null SS then; here
  SS stays what it was at CPL 0, which the guest does not read. Unicorn runs the
  code at CPL 3 on the guest's own GDT and tables.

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
bit, and when the model lets CR8 and the xAPIC TPR disagree, keeps the
sub-class across a MOV to CR8, shows a masked vector in service, takes it
while it is masked, or takes it late, twice or never once CR8 is lowered,
and when the model drops the #UD of an instruction the CPU does not offer,
delivers it twice or with the address after the instruction, leaves a CPUID
register or an upper half unwritten, omits a shared flag from the extended
EDX or adds one to it that leaf 1 lacks, completes an instruction without
its single-step trap (so that the trap comes one instruction late, or
never), delivers that trap twice or without DR6.BS, or answers CPUID leaf 0
wrongly, and when it stores a refused MSR value, with or without the #GP,
loses that #GP, delivers it twice, with the address after the WRMSR or with
another error code, or keeps SFMASK bits 63:32, and when it takes 64 bits of
a DR6 or DR7 write in compatibility mode or drops the write, and when it
leaves RF set after an instruction that started with it, loses that
instruction or performs its port read twice, and when it takes a register
access of part 12 that must be refused, or a part of it, swallows its fault,
delivers it twice, past the instruction, with another error code or as another
vector, with changed RFLAGS or SS in the frame, or refuses a legal one, and when
the TSC stands still. A TLB instruction of part 12 that runs through
without a fault gets the verdict RAN, and only when it changed nothing. It also shows
where the guest gets to on a board without those value checks: by the manual
to the PAT write, after which VMRUN refuses the VMCB; on a platform that does
not refuse it, as VMware nested SVM in trial 285, to its end with both #GP
cases failed. On a board that takes 64 bits of a DR write it gets to the DR6
write, or, when the change of mode cleared the upper halves, past it with a
pass that proves nothing. On a board that refuses RF it gets to the first
instruction that starts with it; where no pushed image shows RF, the CONTROL
line says that the passes of part 11 prove nothing.
It cannot show what a processor or an outer hypervisor reports in
EXITINTINFO, which RIP it saves, what DR6 holds, whether a MOV CR8 exits or
when a virtual interrupt is taken; that is what the fixture image is booted
for.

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
FS_BASE, SFMASK, PAT = 0xC0000100, 0xC0000084, 0x277
PERFCTR0, EFER = 0xC0010004, 0xC0000080
MSR_RESET = {FS_BASE: 0, SFMASK: 0, PAT: 0x0007040600070406, PERFCTR0: 0}  # event_fixture.h, w01_cold.h
CHECKED = {FS_BASE: 'addr', PAT: 'pat'}  # the MSRs of part 9 whose bad value is a #GP
FS_LEGAL, FS_BAD = 0x0000123456789000, 0x0000800000000000  # event_guest.asm EF_FS_LEGAL, EF_FS_BAD
PAT_BAD = MSR_RESET[PAT] & (1 << 56) - 1 | 2 << 56
SFMASK_WRITE = 0xFFFFFFFF00047700                          # event_guest.asm EF_SFMASK_WRITE
DR7_RESET = 0x400             # fixed_vmcb.h
DR_KEPT = {6: 0xFFFF4FF0, 7: 0xF0400}  # event_guest.asm EF_DR6_KEPT, EF_DR7_KEPT
DR_UPPER = 0xFFFFFFFF00000000  # event_guest.asm EF_DR_UPPER
MOV_RAX_DR6 = b'\x0f\x21\xf0'
MOV_DR6_RAX = b'\x0f\x23\xf0'
MOV_RAX_DR7 = b'\x0f\x21\xf8'
MOV_DR7_RAX = b'\x0f\x23\xf8'
MOV_DR7_RCX = b'\x0f\x23\xf9'
MOV_CR8_RAX = b'\x44\x0f\x22\xc0'
MOV_RAX_CR8 = b'\x44\x0f\x20\xc0'
IRETQ = b'\x48\xcf'
MOV_RAX_CR4 = b'\x0f\x20\xe0'
MOV_CR4_RAX = b'\x0f\x22\xe0'
RDPMC = b'\x0f\x33'
UD2 = b'\x0f\x0b'
CLGI = b'\x0f\x01\xdd'
# Told apart by their first three bytes: the emulator does not know INVPCID and reports no more of it.
TLB_INSNS = {'INVLPGB': b'\x0f\x01\xfe', 'INVPCID': b'\x66\x0f\x38\x82\x08', 'TLBSYNC': b'\x0f\x01\xff'}
SCE, SVME, TSD, PAE, PCE, SMEP, EXTD = 1, 0x1000, 4, 0x20, 0x100, 0x100000, 0x400
EFER_LEGAL, CR4_LEGAL = 0x801, 0x7DC  # event_guest.asm EF_EFER_LEGAL, EF_CR4_LEGAL
REG_START = 0x93              # event_guest.asm EF_REG_START
CR4_SHOWN = 0x7FC             # stock_cr4.h
PMC_VALUE = 0x0000123456789ABC  # event_guest.asm EF_PMC_VALUE
KEPT = 0xA5A55A5A5A5AA5A5     # event_guest.asm EF_KEPT
REG_ARMED = 0x128             # event_guest.asm EF_REG_ARMED, in the TSS page
NONE = 0xFFFFFFFFFFFFFFFF     # an error code that did not come
LOAD = b'\x8b\x04\x13'        # MOV EAX,[RBX+RDX]
RF = 0x10000
RF_INSN = {b'\x0f\x30': 'gp', b'\x0f\x32': 'msr', b'\xec': 'in', LOAD: 'pf'}  # the instructions of part 11
RF_FS = 0x56789000            # event_guest.asm EF_RF_FS_EAX
APIC_VERSION = 0x00050014     # stock_xapic.h
FW_CFG = b'QEMU'              # item 0, stock_pei_ports.h
TIMER_READS = 3               # IRR reads after which a started one-shot has expired
ABSENT = {'rsm': b'\x0f\xaa', 'rdpru': b'\x0f\x01\xfd', 'monitorx': b'\x0f\x01\xfa', 'mwaitx': b'\x0f\x01\xfb'}
LEAF_OUTSIDE = 0x20000000     # event_guest.asm EF_LEAF_OUTSIDE
LEAF_EDX = {1: 0x0789F3FD, 0x80000001: 0x2191FBFD}  # stock_exit_cpuid.h
SHARED_EDX = 0x0183F3FF       # event_guest.asm EF_EDX_SHARED
LEAF0 = {'eax': 0x10, 'ebx': 0x68747541, 'ecx': 0x444D4163, 'edx': 0x69746E65}  # stock_exit_cpuid.h; EAX is a machine's, 6 or more
LSR_EMPTY = 0x60              # COM1 line status: transmitter empty
CPUID_REGS = {'eax': x.UC_X86_REG_RAX, 'ebx': x.UC_X86_REG_RBX, 'ecx': x.UC_X86_REG_RCX, 'edx': x.UC_X86_REG_RDX}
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
    a #PF with error code 0 that no case asked for).
    Task priority: 'cr8-stale' (MOV from CR8 reads 0), 'tpr-split' (the
    xAPIC TPR and PPR do not see CR8), 'subclass-kept' (a MOV to CR8 leaves
    TPR[3:0] as it was), 'isr-at-request' (a requested vector
    shows in ISR before it is taken), 'tpr-ignored' (the timer vector is
    taken when it is requested although CR8 masks it), 'tpr-never' (lowering
    CR8 takes nothing), 'tpr-late' (the vector is taken one instruction
    after the MOV to CR8), 'tpr-twice' (it is taken again when its handler
    returns). Absent instructions, <name> a key of ABSENT: 'ud-lose:<name>'
    (retired without the #UD), 'ud-twice:<name>' (delivered again when the
    handler returns), 'ud-past:<name>' (the frame holds the address after
    the instruction). CPUID: 'cpuid-keeps:<register>' (the register is not
    written), 'cpuid-low' (only the low halves are cleared), 'ext-edx-lacks:<bit>'
    and 'ext-edx-adds:<bit>' (leaf 80000001h answers EDX without or with that
    bit), 'leaf0-wrong' (leaf 0 answers 7 behind a MOV SS only), 'leaf0-below'
    (it answers 5 everywhere). Completed instructions, <name> one of 'cpuid', 'rdtsc', 'in':
    'trap-late:<name>' (no trap from the board, so the processor's own comes
    after the next instruction), 'trap-never:<name>' (TF is dropped),
    'trap-twice:<name>', 'trap-nobs:<name>' (DR6.BS clear). MSR value checks,
    <name> a value of CHECKED: 'msr-open:<name>' (the refused value is stored
    and no #GP comes), 'msr-stored:<name>' (it is stored and the #GP comes),
    'gp-lose:<name>' (neither), 'gp-twice:<name>', 'gp-past:<name>' (the frame
    holds the address after the WRMSR), 'gp-err:<name>' (error code 8),
    'sfmask-wide' (SFMASK keeps bits 63:32), 'pat-invalid' (a refused PAT is
    stored and the next VMRUN refuses the VMCB). MOV to DR<n> in
    compatibility mode, <n> 6 or 7: 'dr-wide:<n>' (all 64 bits are stored and
    read back), 'dr-lost:<n>' (nothing is stored), 'dr-invalid' (all 64 bits
    are stored and the next VMRUN refuses ones in bits 63:32). 'dr-gp' is what
    VMware does (trial 341): one #GP(0) at the MOV to DR6 when bits 63:32 are
    ones. Its wrong forms: 'dr-gp-all' (also when they are zero), 'dr-gp-late'
    (at the MOV to DR7), 'dr-gp-stored' (DR6 is written all the same),
    'dr-gp-err' (error code 8), 'dr-gp-twice'. In the MSR
    entries the name 'rf' is the refused WRMSR of case RF-GP.
    Instructions that start with RFLAGS.RF set, <name> a value of RF_INSN:
    'refuse-rf:<name>' (the board stops there), 'rf-kept:<name>' (RF is still
    set after it), 'rf-lost:<name>' (it is skipped), 'rf-twice:in' (two bytes
    are read, the second is returned).
    Register accesses of part 12, <case> a name of its REG lines. One that must
    be refused: 'reg-open:<case>' (taken, no fault), 'reg-part:<case>:<mask>'
    (the fault comes, the bits of the value in the hexadecimal mask are kept),
    'reg-flags:<case>' (CF and IOPL of the pushed RFLAGS changed),
    'reg-ss:<case>' (another SS pushed), 'reg-lose:<case>'
    (neither), 'reg-twice:<case>', 'reg-past:<case>', 'reg-err:<case>' (error
    code 8), 'reg-vector:<case>' (#UD for #GP and the reverse). A legal one:
    'reg-refuse:<case>' (#GP, nothing taken), 'reg-zero:<case>' (a reading of 0).
    'reg-lose' of a TLB instruction is also what a platform does that ignores
    its intercept; 'reg-change:<case>' runs it and changes RAX. 'tsc-stands':
    every RDTSC of a case gives the same reading, above the one from the start
    of the part.

    Two entries are no defects but what a processor may do to bits 63:32 of
    the registers at the change to compatibility mode (APM Vol. 1 section
    3.1.2.4): 'upper-clear' (zero in all of them) and 'upper-junk' (junk in
    all but RAX and RCX). Two more are what a platform may show: 'rf-hidden'
    (no pushed image has RF set, and IRETQ loads it all the same) and
    'rf-no-fault' (only the image of a fault lacks it)."""

    # The board before the value checks, with the VMRUN the manual describes.
    NO_MSR_CHECKS = ('msr-open:addr', 'sfmask-wide', 'pat-invalid')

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
        self.apic = {'svr': 0xFF, 'lvt': 0x10000, 'divide': 0, 'count': 0, 'armed': False, 'isr': None,
                     'irr': None, 'reads': 0}
        self.at = None            # (address, reason): stop before that instruction
        self.cr8_traps = 0        # MOV to CR8 with a sub-class set: the ones the board intercepts
        self.first_fetch = {}     # guest page -> (serial bytes printed, RFLAGS IF|TF) at its first fetch
        self.apic_base = APIC_BASE_VALUE
        self.msrs = dict(MSR_RESET)
        self.efer, self.cr4 = self.cpu['efer'], self.cpu['cr4']
        self.tsc = 0x1000
        self.cpl0 = None          # the emulator's state at the last IRETQ to CPL 3
        self.dr6 = DR6_RESET
        self.dr7 = DR7_RESET
        self.dr_writes = []       # (n, 64-bit source) of each MOV to DR<n> in compatibility mode
        self.returned = False     # the instruction before this one was an IRETQ
        self.rf_at = None         # address of the instruction that starts with RFLAGS.RF set
        self.rf_run = []          # names (RF_INSN) of the instructions of part 11 that did
        self.fw_cfg = None        # next byte of fw_cfg item 0, once it is selected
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
        if port == 0x510 and size == 2 and value & 0xFFFF == 0:
            self.fw_cfg = 0
            return
        if port != 0x3F8 or size != 1:
            raise Stop('IOIO REFUSED %x' % port)
        self.text.append(value & 0xFF)

    @staticmethod
    def bit(vector):
        """`vector` in the 32-bit IRR/ISR word of vectors 40h to 5Fh."""
        return 1 << (vector & 31) if vector is not None and 0x40 <= vector < 0x60 else 0

    def apic_read(self, m, offset, size, user):
        a = self.apic
        if size != 4:
            raise Stop('xAPIC load width %d' % size)
        tpr = 0 if 'tpr-split' in self.faults else self.tpr
        if offset == 0x30:
            return APIC_VERSION
        if offset == 0x80:
            return tpr
        if offset == 0xA0:                          # PPR, section 16.6.4
            return tpr if tpr >> 4 >= (a['isr'] or 0) >> 4 else a['isr'] & 0xF0
        if offset == 0x220:
            a['reads'] += 1
            if a['armed'] and a['reads'] >= TIMER_READS and a['svr'] & 0x100 and not a['lvt'] & 0x10000:
                a['irr'], a['armed'] = a['lvt'] & 0xFF, False
                if 'tpr-ignored' in self.faults and m.reg_read(x.UC_X86_REG_EFLAGS) & 0x200:
                    self.at = (None, 'early')       # before the next instruction
            return self.bit(a['irr'])
        if offset == 0x120:
            return self.bit(a['irr'] if a['isr'] is None and 'isr-at-request' in self.faults else a['isr'])
        raise Stop('xAPIC read %x' % offset)

    def apic_write(self, m, offset, size, value, user):
        a = self.apic
        if size != 4:
            raise Stop('xAPIC store width %d' % size)
        if offset == 0xF0 and not value & ~0x1FF:
            a['svr'] = value
        elif offset == 0x80 and not value & ~0xFF:
            self.tpr = value
        elif offset == 0x3E0 and not value & ~0xB:
            a['divide'] = value
        elif offset == 0x320 and not value & ~0x300FF and (a['svr'] & 0x100 or value & 0x10000):
            a['lvt'] = value
        elif offset == 0x380:
            a['count'] = value
            a['armed'] = bool(value)
            a['reads'] = 0
        elif offset == 0xB0 and value == 0:
            a['isr'] = None
        else:
            raise Stop('xAPIC store %x <- %x' % (offset, value))

    def requested(self):
        """The vector in IRR, if the processor may take it: nothing in
        service and its class above the task priority."""
        a = self.apic
        if a['irr'] is not None and a['isr'] is None and (a['irr'] & 0xF0) > self.tpr:
            return a['irr']
        return None

    def timer_vector(self):
        """The vector a halted guest wakes with: the requested one, or the
        timer's once its started one-shot expires."""
        a = self.apic
        if self.requested() is not None:
            return self.requested()
        if a['armed'] and a['svr'] & 0x100 and not a['lvt'] & 0x10000 and a['isr'] is None and \
                (a['lvt'] & 0xF0) > self.tpr:
            return a['lvt'] & 0xFF
        return None

    # ---- instructions Unicorn does not model for this board ----
    def on_code(self, m, address, size, user):
        page = address & ~(PAGE - 1)
        if self.rights[page] == RW:                 # first fetch from the page
            self.rights[page] = RX
            self.first_fetch[page] = (len(self.text), m.reg_read(x.UC_X86_REG_EFLAGS) & 0x300)
        # An IRETQ may load RF; it holds for one completed instruction, and an
        # instruction that has not completed is met here again.
        if self.returned:
            self.rf_at = address if m.reg_read(x.UC_X86_REG_EFLAGS) & RF else None
        elif address != self.rf_at:
            self.rf_at = None
        self.returned = bytes(m.mem_read(address, 2)) == IRETQ
        if self.returned and struct.unpack('<Q', m.mem_read(m.reg_read(x.UC_X86_REG_RSP) + 8, 8))[0] & 3:
            self.cpl0 = m.context_save()
        if self.again and address == self.again[0]:
            self.pending = ('again',)
            m.emu_stop()
            return
        if self.at and self.at[0] in (None, address):
            self.pending, self.at = ('taken', self.at[1]), None
            m.emu_stop()
            return
        code = bytes(m.mem_read(address, min(size, 4)))
        if code[:2] in (b'\x0f\x32', b'\x0f\x30', b'\x0f\xa2', b'\x0f\x31', RDPMC) or code in (MOV_CR8_RAX, MOV_RAX_CR8) or \
                code[:3] in (MOV_RAX_DR6, MOV_DR6_RAX, MOV_RAX_DR7, MOV_DR7_RAX, MOV_DR7_RCX, MOV_RAX_CR4, MOV_CR4_RAX) or \
                code[:1] in (b'\xf1', b'\xec') or \
                any(code.startswith(v[:3]) for v in (*ABSENT.values(), *TLB_INSNS.values())) or \
                ((code[:2] == UD2 or code[:3] == CLGI) and self.cpl()) or \
                (code == LOAD and (address == self.rf_at or not self.mapped(self.load_address()))) or \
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

    def cpl(self):
        return self.reg(x.UC_X86_REG_CS) & 3

    def leave_user(self):
        """Go to CPL 0 as an interrupt does. Unicorn has no call for it and a
        write of CS does not change the privilege level it works with, so its
        state before the IRETQ to CPL 3 comes back, with today's registers."""
        names = ('RAX', 'RCX', 'RDX', 'RBX', 'RBP', 'RSI', 'RDI', *('R%d' % n for n in range(8, 16)))
        kept = {getattr(x, 'UC_X86_REG_' + n): self.reg(getattr(x, 'UC_X86_REG_' + n)) for n in names}
        self.m.context_restore(self.cpl0)
        for register, value in kept.items():
            self.reg(register, value)

    def load_address(self):
        """The address LOAD reads."""
        return (self.reg(x.UC_X86_REG_RBX) + self.reg(x.UC_X86_REG_RDX)) & 0xFFFFFFFFFFFFFFFF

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

    def deliver(self, vector, kind, rip, error=None, restart=None, nested=False, wrong_ss=0):
        """Push the long-mode interrupt frame and enter the handler of
        `vector` (APM Vol. 2 sections 8.9.3 and 8.9.4; interrupt gate, IST 0
        or 1). `error` is the error code of an exception that pushes one.
        `restart` is the address of the instruction that raised the event,
        for the case that its frame cannot be pushed. `nested` marks the
        #PF of such a delivery, which the 'lose' defect does not apply to.
        `wrong_ss` is flipped in the pushed SS."""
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
        user = self.cpl()
        cs, ss = self.reg(x.UC_X86_REG_CS), 0x1B if user else 0x10
        top = (struct.unpack('<Q', m.mem_read(c['tr_base'] + (0x24 if ist else 4), 8))[0] if ist or user else old) & ~0xF
        flags = self.reg(x.UC_X86_REG_EFLAGS) & ~RF
        if user:
            self.leave_user()
        # RF in the image: a fault sets it, INT n pushes it as it started.
        if kind == 'exception' and vector in (6, 13, 14):
            image = 0 if 'rf-no-fault' in self.faults else RF
        else:
            image = RF if kind == 'soft' and rip - 2 == self.rf_at else 0
        image = flags | (0 if 'rf-hidden' in self.faults else image)
        frame = [rip, cs, image, old - 8 if 'wrong-rsp:%x' % vector in self.faults else old, ss ^ wrong_ss]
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
        if not user and cs != 0x08:
            # From the compatibility code of part 10. Writing CS leaves Unicorn
            # decoding 32-bit code, so its own 32-bit far RET, the one behind
            # the two MOVs, changes the mode. It needs 8 bytes of stack.
            below = bytes(m.mem_read(low_end - 8, 8))
            m.mem_write(low_end - 8, struct.pack('<II', handler, 0x08))
            self.reg(x.UC_X86_REG_RSP, low_end - 8)
            m.emu_start(rip + bytes(m.mem_read(rip, 7)).index(b'\xcb'), 0, 0, 1)
            m.mem_write(low_end - 8, below)
            if (self.reg(x.UC_X86_REG_RIP), self.reg(x.UC_X86_REG_CS)) != (handler, 0x08):
                raise Stop('no way out of compatibility mode')
        self.reg(x.UC_X86_REG_RSP, low_end)
        self.reg(x.UC_X86_REG_EFLAGS, flags & ~0x300)  # IF, TF; RF is out already
        self.reg(x.UC_X86_REG_RIP, handler)
        self.delivered.append(vector)
        if kind == 'intr':
            self.apic['armed'] = False
            self.apic['irr'] = None
            self.apic['isr'] = vector
        if 'twice:%x' % vector in self.faults and not self.again:
            self.again = (rip, vector, kind)

    def step(self):
        """Handle the reason the emulator stopped. False ends the run."""
        m = self.m
        rip = self.reg(x.UC_X86_REG_RIP)
        pending, self.pending = self.pending, None
        if pending is None:
            # With TF already set when emu_start began, Unicorn returns after
            # one instruction and reports nothing: that is the processor's own
            # single-step trap.
            if self.reg(x.UC_X86_REG_EFLAGS) & 0x100:
                self.single_step(rip)
                return True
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
            self.deliver(vector, kind, rip, error=0 if vector == 13 else None)
            return True
        if pending[0] == 'taken':                   # defects: masked, or one instruction late
            vector = self.apic['irr'] if pending[1] == 'early' else self.requested()
            if vector is not None:
                self.deliver(vector, 'intr', rip)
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
                self.single_step(rip)
            else:
                raise Stop('exception %x at %x' % (number, rip))
            return True
        code = pending[1]
        name = RF_INSN.get(code) if rip == self.rf_at else None
        if name:
            self.rf_run.append(name)
            if 'refuse-rf:' + name in self.faults:
                self.stop = {'in': 'IOIO REFUSED', 'pf': 'NESTED PAGE FAULT'}.get(name, 'INSTRUCTION EXIT WITH DEBUG STATE')
                return False
            if 'rf-lost:' + name in self.faults:
                self.reg(x.UC_X86_REG_RIP, rip + len(code))
                return True
            if 'rf-twice:' + name in self.faults:
                self.fw_cfg += 1
            if 'rf-kept:' + name in self.faults:
                self.rf_at = rip + len(code)
        if code == LOAD:                            # RF-PF
            address = self.load_address()
            if self.mapped(address):                # restarted: a device read
                self.reg(x.UC_X86_REG_RAX, self.apic_read(m, address - APIC, 4, None))
                return self.completed('load', rip + 3)
            # Raised here: Unicorn would call its third #PF a triple fault
            # (see the store above) and end without a word.
            if 'lose:e' in self.faults:
                self.reg(x.UC_X86_REG_RIP, rip + 3)
                return True
            self.reg(x.UC_X86_REG_CR2, address)
            self.deliver(14, 'exception', rip, error=0)  # a read, not present
            return True
        if code[:2] == UD2:                         # at CPL 3 the emulator reports none
            self.deliver(6, 'exception', rip)
            return True
        if code[:3] == MOV_RAX_CR4:
            self.reg(x.UC_X86_REG_RAX, self.cr4)
            self.reg(x.UC_X86_REG_RIP, rip + 3)
            return True
        if code[:3] == MOV_CR4_RAX:
            return self.write_cr4(rip, self.reg(x.UC_X86_REG_RAX))
        if code[:2] == RDPMC:
            index, user = self.reg(x.UC_X86_REG_RCX) & 0xFFFFFFFF, self.cpl()
            name = 'RDPMC-4' if index == 4 else 'RDPMC-0' if not user else 'PCE-ON' if self.cr4 & PCE else 'PCE-OFF'
            return self.access(name, rip, 2, index > 3 or user and not self.cr4 & PCE,
                               lambda: self.read_pair(name, self.msrs[PERFCTR0] if index == 0 else 0))
        if code[:3] == CLGI:
            return self.access('SVM-CPL3', rip, 3, True, lambda: None, vector=6)
        for name, insn in TLB_INSNS.items():
            if code.startswith(insn[:3]):
                return self.access(name, rip, len(insn), True, lambda: None, vector=6)
        for name, insn in ABSENT.items():           # not offered: #UD at the instruction
            if not code.startswith(insn):
                continue
            if 'ud-lose:' + name in self.faults:
                self.reg(x.UC_X86_REG_RIP, rip + len(insn))
                return True
            self.deliver(6, 'exception', rip + len(insn) if 'ud-past:' + name in self.faults else rip)
            if 'ud-twice:' + name in self.faults:
                self.again = (rip + len(insn), 6, 'exception')
            return True
        if code[:2] == b'\x0f\xa2':                 # CPUID
            leaf = self.reg(x.UC_X86_REG_RAX) & 0xFFFFFFFF
            if leaf in LEAF_EDX:
                edx = LEAF_EDX[leaf]
                for bit in range(32):
                    if leaf == 0x80000001 and 'ext-edx-lacks:%d' % bit in self.faults:
                        edx &= ~(1 << bit)
                    if leaf == 0x80000001 and 'ext-edx-adds:%d' % bit in self.faults:
                        edx |= 1 << bit
                for register in CPUID_REGS.values():
                    self.reg(register, 0)
                self.reg(x.UC_X86_REG_RDX, edx)
                return self.completed('cpuid', rip + 2)
            if leaf == 0:
                shadowed = bytes(self.m.mem_read(rip - 2, 2)) == b'\x8e\xd1'  # MOV SS,CX
                largest = 5 if 'leaf0-below' in self.faults else 7 if shadowed and 'leaf0-wrong' in self.faults else LEAF0['eax']
                for name, register in CPUID_REGS.items():
                    self.reg(register, largest if name == 'eax' else LEAF0[name])
                return self.completed('cpuid', rip + 2)
            if leaf != LEAF_OUTSIDE:
                raise Stop('CPUID leaf %x' % leaf)
            for name, register in CPUID_REGS.items():
                if 'cpuid-keeps:' + name not in self.faults:
                    self.reg(register, self.reg(register) & ~0xFFFFFFFF if 'cpuid-low' in self.faults else 0)
            return self.completed('cpuid', rip + 2)
        if code[:2] == b'\x0f\x31':                 # RDTSC
            self.tsc = 0x7FFFFFFF if self.armed() and 'tsc-stands' in self.faults else self.tsc + 0x100
            if self.armed():
                user = self.cpl()
                name = 'TSD-CPL0' if not user else 'TSD-CPL3' if self.cr4 & TSD else 'TSC-CPL3'
                return self.access(name, rip, 2, user and self.cr4 & TSD, lambda: self.read_pair(name, self.tsc))
            self.read_pair(None, self.tsc)
            return self.completed('rdtsc', rip + 2)
        if code[:1] == b'\xec':                     # IN AL,DX
            port = self.reg(x.UC_X86_REG_RDX) & 0xFFFF
            if port == 0x511 and self.fw_cfg is not None:
                value = FW_CFG[self.fw_cfg] if self.fw_cfg < len(FW_CFG) else 0
                self.fw_cfg += 1
            elif port == 0x3FD:
                value = LSR_EMPTY
            else:
                raise Stop('IOIO REFUSED %x' % port)
            self.reg(x.UC_X86_REG_RAX, self.reg(x.UC_X86_REG_RAX) & ~0xFF | value)
            return self.completed('in', rip + 1)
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
        if code[:3] == MOV_RAX_DR7:
            self.reg(x.UC_X86_REG_RAX, self.dr7)
            self.reg(x.UC_X86_REG_RIP, rip + 3)
            return True
        if code[:3] in (MOV_DR6_RAX, MOV_DR7_RAX, MOV_DR7_RCX):
            return self.write_dr(rip, 6 if code[:3] == MOV_DR6_RAX else 7,
                                 x.UC_X86_REG_RCX if code[:3] == MOV_DR7_RCX else x.UC_X86_REG_RAX)
        if code == MOV_RAX_CR8:
            self.reg(x.UC_X86_REG_RAX, 0 if 'cr8-stale' in self.faults else self.tpr >> 4)
            self.reg(x.UC_X86_REG_RIP, rip + 4)
            return True
        if code == MOV_CR8_RAX:
            self.cr8_traps += bool(self.tpr & 0xF)
            self.tpr = (self.reg(x.UC_X86_REG_RAX) & 0xF) << 4 | (self.tpr & 0xF if 'subclass-kept' in self.faults else 0)
            rip = self.reg(x.UC_X86_REG_RIP, rip + 4)
            vector = self.requested()
            if vector is None or not self.reg(x.UC_X86_REG_EFLAGS) & 0x200 or 'tpr-never' in self.faults:
                return True
            if 'tpr-late' in self.faults:
                self.at = (rip + 1, 'late')         # after the NOP that follows
                return True
            self.deliver(vector, 'intr', rip)       # taken when the MOV completes
            if 'tpr-twice' in self.faults and not self.again:
                self.again = (rip, vector, 'intr')
            return True
        if self.reg(x.UC_X86_REG_RCX) & 0xFFFFFFFF == EFER:
            return self.efer_access(rip, code[:2] == b'\x0f\x30')
        if self.reg(x.UC_X86_REG_RCX) & 0xFFFFFFFF in self.msrs:
            return self.checked_msr(rip, self.reg(x.UC_X86_REG_RCX) & 0xFFFFFFFF, code[:2] == b'\x0f\x30')
        if self.reg(x.UC_X86_REG_RCX) & 0xFFFFFFFF != 0x1B:
            raise Stop('MSR %x' % self.reg(x.UC_X86_REG_RCX))
        if code[:2] == b'\x0f\x32':                 # rdmsr
            self.reg(x.UC_X86_REG_RAX, self.apic_base & 0xFFFFFFFF)
            self.reg(x.UC_X86_REG_RDX, self.apic_base >> 32)
        else:                                       # wrmsr
            value = (self.reg(x.UC_X86_REG_RDX) & 0xFFFFFFFF) << 32 | self.reg(x.UC_X86_REG_RAX) & 0xFFFFFFFF
            if value & EXTD:
                return self.access('APIC-EXTD', rip, 2, True, lambda: setattr(self, 'apic_base', value))
            if value != APIC_BASE_VALUE and 'accept-disable' not in self.faults:
                self.stop = 'MSR WRITE REFUSED %X' % value
                return False
            self.same_writes += value == APIC_BASE_VALUE
            if 'msr-changes' in self.faults:
                self.apic_base ^= 0x100
        self.reg(x.UC_X86_REG_RIP, rip + 2)
        return True

    # ---- part 12 ----
    def armed(self):
        """Whether a case of part 12 runs: the writes between them put the
        first values back and belong to no case."""
        return bool(self.m.mem_read(self.cpu['tr_base'] + REG_ARMED, 1)[0])

    def access(self, name, rip, size, refused, take, part=None, vector=13):
        """One register access. `refused`: the fault `vector` at the
        instruction and nothing taken; otherwise `take` performs it. `part`
        keeps the bits of a refused value in a mask, for 'reg-part'."""
        def defect(kind):
            return self.armed() and 'reg-%s:%s' % (kind, name) in self.faults
        if refused and not defect('open') and not defect('lose') and not defect('change'):
            for fault in self.faults:
                if fault.startswith('reg-part:%s:' % name) and self.armed():
                    part(int(fault.rsplit(':', 1)[1], 16))
            if defect('vector'):
                vector = 19 - vector
            if defect('flags'):
                self.reg(x.UC_X86_REG_EFLAGS, self.reg(x.UC_X86_REG_EFLAGS) ^ 0x3001)
            self.deliver(vector, 'exception', rip + size if defect('past') else rip,
                         error=None if vector == 6 else 8 if defect('err') else 0, wrong_ss=8 if defect('ss') else 0)
            if defect('twice'):
                self.again = (self.reg(x.UC_X86_REG_RSI), vector, 'exception')
            return True
        if not refused and defect('refuse'):
            self.deliver(13, 'exception', rip, error=0)
            return True
        if not defect('lose'):
            take()
        if defect('change'):
            self.reg(x.UC_X86_REG_RAX, self.reg(x.UC_X86_REG_RAX) ^ 1)
        self.reg(x.UC_X86_REG_RIP, rip + size)
        return True

    def read_pair(self, name, value):
        """EDX:EAX = `value`."""
        if 'reg-zero:%s' % name in self.faults:
            value = 0
        self.reg(x.UC_X86_REG_RAX, value & 0xFFFFFFFF)
        self.reg(x.UC_X86_REG_RDX, value >> 32)

    def write_cr4(self, rip, value):
        name = ('CR4-SMEP' if value & SMEP else 'CR4-PAE' if not value & PAE else 'CR4-PCE' if value & PCE else
                'CR4-TSD' if value & TSD else 'CR4-TSD-OFF')
        return self.access(name, rip, 3, value & ~CR4_SHOWN or not value & PAE, lambda: setattr(self, 'cr4', value),
                           lambda mask: setattr(self, 'cr4', self.cr4 & ~mask | value & mask))

    def efer_access(self, rip, write):
        if not write:
            self.read_pair(None, self.efer)
            self.reg(x.UC_X86_REG_RIP, rip + 2)
            return True
        value = (self.reg(x.UC_X86_REG_RDX) & 0xFFFFFFFF) << 32 | self.reg(x.UC_X86_REG_RAX) & 0xFFFFFFFF
        return self.access('EFER-SVME' if value & SVME else 'EFER-SCE', rip, 2, value & ~0xD01 or (value ^ self.efer) & 0x500,
                           lambda: setattr(self, 'efer', value),
                           lambda mask: setattr(self, 'efer', self.efer & ~mask | value & mask))

    def write_dr(self, rip, n, source):
        """MOV to DR6 or DR7. The L bit of the descriptor CS selects tells
        compatibility mode from 64-bit code. False ends the run."""
        cs, gdt = self.reg(x.UC_X86_REG_CS), self.reg(x.UC_X86_REG_GDTR)[1]
        narrow = not struct.unpack('<Q', self.m.mem_read(gdt + (cs & ~7), 8))[0] >> 53 & 1
        if narrow and n == 6:                       # the first instruction there
            for name in ('RAX', 'RCX', 'RDX', 'RBX', 'RSP', 'RBP', 'RSI', 'RDI', *('R%d' % r for r in range(8, 16))):
                register = getattr(x, 'UC_X86_REG_' + name)
                if 'upper-clear' in self.faults:
                    self.reg(register, self.reg(register) & 0xFFFFFFFF)
                elif 'upper-junk' in self.faults and name not in ('RAX', 'RCX'):
                    self.reg(register, self.reg(register) & 0xFFFFFFFF | 0xA5A5A5A5 << 32)
        value = self.reg(source)
        fault = next((f for f in self.faults if f.startswith('dr-gp')), None)
        if narrow and fault and n == (7 if fault == 'dr-gp-late' else 6) and (value >> 32 or fault == 'dr-gp-all'):
            if fault == 'dr-gp-stored':
                self.dr6 = value & 0xFFFFFFFF
            self.deliver(13, 'exception', rip, error=8 if fault == 'dr-gp-err' else 0)
            if fault == 'dr-gp-twice':
                self.again = (rip + 7, 13, 'exception')  # behind the two MOVs and the RETF
            return True
        if narrow:
            self.dr_writes.append((n, value))
            if 'dr-wide:%d' % n not in self.faults and 'dr-invalid' not in self.faults:
                value &= 0xFFFFFFFF
        elif value >> 32:
            raise Stop('#GP: MOV DR%d in 64-bit code' % n)
        if narrow and value >> 32 and 'dr-invalid' in self.faults:
            self.stop = 'INVALID VMCB'
            return False
        if not (narrow and 'dr-lost:%d' % n in self.faults):
            if n == 6:
                self.dr6 = value
            else:
                self.dr7 = value
        self.reg(x.UC_X86_REG_RIP, rip + 3)
        return True

    def checked_msr(self, rip, msr, write):
        """RDMSR or WRMSR of a register of part 9; RF-GP of part 11 writes
        one of them too. False ends the run."""
        name = CHECKED.get(msr)
        if not write:
            self.reg(x.UC_X86_REG_RAX, self.msrs[msr] & 0xFFFFFFFF)
            self.reg(x.UC_X86_REG_RDX, self.msrs[msr] >> 32)
            self.reg(x.UC_X86_REG_RIP, rip + 2)
            return True
        value = (self.reg(x.UC_X86_REG_RDX) & 0xFFFFFFFF) << 32 | self.reg(x.UC_X86_REG_RAX) & 0xFFFFFFFF
        if msr == FS_BASE and value == 0x8000 << 32 | RF_FS:
            name = 'rf'
        if msr == SFMASK and 'sfmask-wide' not in self.faults:
            value &= 0xFFFFFFFF
        if msr == FS_BASE:
            refused = value >> 47 not in (0, 0x1FFFF)
        else:
            refused = msr == PAT and any(b not in (0, 1, 4, 5, 6, 7) for b in value.to_bytes(8, 'little'))
        if refused and msr == PAT and 'pat-invalid' in self.faults:
            self.stop = 'INVALID VMCB'
            return False
        if not refused or 'msr-open:' + name in self.faults or 'msr-stored:' + name in self.faults:
            self.msrs[msr] = value
        if not refused or 'msr-open:' + name in self.faults or 'gp-lose:' + name in self.faults:
            self.reg(x.UC_X86_REG_RIP, rip + 2)
            return True
        self.deliver(13, 'exception', rip + 2 if 'gp-past:' + name in self.faults else rip,
                     error=8 if 'gp-err:' + name in self.faults else 0)
        if 'gp-twice:' + name in self.faults:
            self.again = (rip + 2, 13, 'exception')
        return True

    def single_step(self, rip):
        """The single-step trap after an instruction the processor executed
        itself: `rip` is past it. 'lose:1' loses the delivery and ends the
        stepping."""
        self.dr6 |= 0x4001 if 'step-b0' in self.faults else 0x4000
        if 'lose:1' in self.faults:
            self.reg(x.UC_X86_REG_EFLAGS, self.reg(x.UC_X86_REG_EFLAGS) & ~0x100)
        self.deliver(1, 'exception', rip - 1 if 'step-early' in self.faults else rip)

    def completed(self, name, after):
        """The board completes an intercepted or emulated instruction: RIP
        moves to `after`, and with RFLAGS.TF set the single-step trap follows
        at once (stock_event_insn_done)."""
        self.reg(x.UC_X86_REG_RIP, after)
        flags = self.reg(x.UC_X86_REG_EFLAGS)
        if not flags & 0x100 or 'trap-late:' + name in self.faults:
            return True
        if 'trap-never:' + name in self.faults:
            self.reg(x.UC_X86_REG_EFLAGS, flags & ~0x100)
            return True
        self.dr6 |= 0 if 'trap-nobs:' + name in self.faults else 0x4000
        if 'lose:1' in self.faults:
            self.reg(x.UC_X86_REG_EFLAGS, flags & ~0x100)
        self.deliver(1, 'exception', after)
        if 'trap-twice:' + name in self.faults:
            self.again = (after, 1, 'exception')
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
        self.assertTrue(lines[14].startswith('EVENT:FIXTURE:SITES:TPR='))
        lower = hexes(lines[14])  # keys TPR and TPR-NPF
        self.assertEqual(lines[15:20], [
            'EVENT:FIXTURE:TPR:RAISE:OK:CR8=0000000000000004:APIC=0000000000000040:SUB=0000000000000040',
            'EVENT:FIXTURE:TPR:MASKED:OK:COUNT=0000000000000000:IRR=0000000000000004'
            ':ISR=0000000000000000:PPR=0000000000000040',
            'EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=TPR',
            'EVENT:FIXTURE:TPR:AFTER:OK:COUNT=0000000000000001:IRR=0000000000000000'
            ':ISR=0000000000000000:CR8=0000000000000000',
            'EVENT:FIXTURE:REINJECT:OK:COUNT=1:CASE=TPR-NPF'])
        trap = b.cpu['rsi']
        self.assertTrue(lines[20].startswith('EVENT:FIXTURE:SITES:PF='))
        pf = hexes(lines[20])
        bad = pf['BAD']
        self.assertEqual(lines[21:25], [
            'EVENT:FIXTURE:PF:OK:CASE=PF:COUNT=%016X:RIP=%016X:RSP=%016X:ERR=%016X:CR2=%016X' % (
                1, pf['PF'], trap + 10 * PAGE, 2, bad),
            'EVENT:FIXTURE:PF:OK:CASE=PF-NPF:COUNT=%016X:RIP=%016X:RSP=%016X:ERR=%016X:CR2=%016X' % (
                1, pf['PF-NPF'], trap + 11 * PAGE, 2, bad),
            'EVENT:FIXTURE:PF:OK:CASE=BP-PF:COUNT=%016X:RIP=%016X:RSP=%016X:ERR=%016X:CR2=%016X' % (
                1, pf['BP-PF'], bad + PAGE, 2, bad + PAGE - 8),
            'EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=BP-PF'])
        self.assertTrue(lines[25].startswith('EVENT:FIXTURE:SITES:RSM='))
        absent = hexes(lines[25])
        self.assertEqual(lines[49:], self.rf_lines(b, lines) + self.reg_lines(b, lines) + ['EVENT:FIXTURE:PASS', ''])
        # Part 12 put everything back: registers, GDT (below), user access.
        self.assertEqual((b.efer, b.cr4, b.apic_base), (b.cpu['efer'], b.cpu['cr4'], APIC_BASE_VALUE))
        self.assertFalse(b.armed())
        table = b.cpu['cr3']
        for shift in (39, 30, 21):
            entry, = struct.unpack('<Q', b.m.mem_read(table + (b.cpu['rip'] >> shift & 511) * 8, 8))
            self.assertFalse(entry & 4)
            table = entry & 0x000FFFFFFFFFF000
        self.assertEqual(b.rf_run, list(self.RF_CASES))
        self.assertEqual(lines[26:49], [
            'EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=RSM',
            'EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=RDPRU',
            'EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=MONITORX',
            'EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=MWAITX',
            'EVENT:FIXTURE:CPUID:OK:EAX=%016X:EBX=%016X:ECX=%016X:EDX=%016X' % (0, 0, 0, 0),
            'EVENT:FIXTURE:EDX:OK:EDX1=000000000789F3FD:EDX81=000000002191FBFD',
            lines[32],
            'EVENT:FIXTURE:DR6:OK:CASE=STEP-CPUID:DR6=00000000FFFF4FF0',
            'EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=STEP-CPUID',
            'EVENT:FIXTURE:DR6:OK:CASE=STEP-RDTSC:DR6=00000000FFFF4FF0',
            'EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=STEP-RDTSC',
            'EVENT:FIXTURE:SSCPUID:OK:EAX=%016X:EBX=%016X:ECX=%016X:EDX=%016X' % (
                0x10, 0x68747541, 0x444D4163, 0x69746E65),
            'EVENT:FIXTURE:DR6:OK:CASE=STEP-IN:DR6=00000000FFFF4FF0',
            'EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=STEP-IN',
            lines[40],
            'EVENT:FIXTURE:MSR:OK:CASE=MSR-ADDR:ERR=%016X:OLD=%016X:READ=%016X' % (0, FS_LEGAL, FS_LEGAL),
            'EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=MSR-ADDR',
            'EVENT:FIXTURE:MSR:OK:CASE=MSR-SFMASK:WROTE=%016X:READ=%016X' % (SFMASK_WRITE, SFMASK_WRITE & 0xFFFFFFFF),
            'EVENT:FIXTURE:MSR:OK:CASE=MSR-PAT:ERR=%016X:OLD=%016X:READ=%016X' % (0, MSR_RESET[PAT], MSR_RESET[PAT]),
            'EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=MSR-PAT',
            lines[46],
            self.dr_line('OK', high=False), self.dr_line('OK')])
        self.assertTrue(lines[46].startswith('EVENT:FIXTURE:SITES:DR-COMPAT='))
        self.assertEqual(bytes(b.m.mem_read(hexes(lines[46])['DR-COMPAT'], 7)), MOV_DR6_RAX + MOV_DR7_RCX + b'\xcb')
        self.assertEqual(b.dr_writes, [(n, upper | DR_KEPT[n]) for upper in (0, DR_UPPER) for n in (6, 7)])
        self.assertEqual(b.dr7, DR7_RESET)   # DR6 is checked with the single step below
        self.assertEqual((b.reg(x.UC_X86_REG_CS), b.reg(x.UC_X86_REG_GDTR)[1:3]), (8, (b.cpu['gdt_base'], b.cpu['gdt_limit'])))
        self.assertTrue(lines[40].startswith('EVENT:FIXTURE:SITES:MSR-ADDR='))
        for site in hexes(lines[40]).values():
            self.assertEqual(bytes(b.m.mem_read(site, 2)), b'\x0f\x30')
        self.assertEqual(b.msrs, MSR_RESET)  # every register of part 9 written back
        self.assertTrue(lines[32].startswith('EVENT:FIXTURE:SITES:STEP-CPUID='))
        done = hexes(lines[32])
        for name, insn in (('STEP-CPUID', b'\x0f\xa2'), ('STEP-RDTSC', b'\x0f\x31\x90'),
                           ('SS-CPUID', b'\x0f\xa2'), ('STEP-IN', b'\xec\x90')):
            self.assertEqual(bytes(b.m.mem_read(done[name], len(insn))), insn, name)
        self.assertEqual(bytes(b.m.mem_read(done['SS-CPUID'] - 2, 2)), b'\x8e\xd1')  # MOV SS,CX
        for name, insn in ABSENT.items():
            self.assertEqual(bytes(b.m.mem_read(absent[name.upper()], len(insn))), insn)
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
            ('intr', 0x42, lower['TPR-NPF'] + len(MOV_CR8_RAX), trap + 8 * PAGE),
            ('exception', 14, pf['PF-NPF'], trap + 10 * PAGE)])
        self.assertEqual(b.delivered, [0x41, 3, 6, 0x42, 1, 1, 1, 0x42, 0x42, 14, 14, 14, 3, 6, 6, 6, 6, 1, 1, 1, 13, 13,
                                       *self.RF_DELIVERED, *self.REG_DELIVERED])
        self.assertEqual(bytes(b.m.mem_read(icebp['ICEBP'], 1)) + bytes(b.m.mem_read(icebp['ICEBP-NPF'], 1)), b'\xf1\xf1')
        # Never fetched from: the trap pages of ICEBP, STEP, TPR, PF and
        # BP-PF, and the TSS page after the last trap page.
        self.assertEqual([b.rights[trap + n * PAGE] for n in (4, 6, 7, 9, 11, 12)], [RW] * 6)
        # Each MOV that lowers CR8 follows XOR EAX,EAX; the two NOPs and the
        # CLI after it are where a late vector would show. Of the guest's
        # MOVs to CR8 exactly one found a sub-class to clear.
        for site in (lower['TPR'], lower['TPR-NPF']):
            self.assertEqual(bytes(b.m.mem_read(site - 2, 9)), b'\x33\xc0' + MOV_CR8_RAX + b'\x90\x90\xfa')
        self.assertEqual(b.cr8_traps, 1)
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
        # Rights at the end: only the blob and seven of the twelve trap
        # pages were ever fetched from; the blob was never written.
        code = b.cpu['rip'] & ~(PAGE - 1)
        self.assertEqual(b.rights[code], RX)
        # The blob is the last thing in the image and may be longer than a
        # page. Each of its pages that was ever fetched from was first
        # fetched before the guest printed anything, with IF and TF clear:
        # by the touch pass at its entry, not in the middle of a case.
        blob = {page: state for page, state in b.first_fetch.items() if page >= code}
        self.assertIn(code, blob)
        self.assertEqual(set(blob.values()), {(0, 0)})
        self.assertTrue(all(b.rights[p] == RW for p in b.rights if p >= code and p not in blob))  # text only
        self.assertTrue(all(b.rights[p] == RX for p in blob))
        self.assertEqual([p for p, r in b.rights.items() if r == RWX], [trap + n * PAGE for n in (0, 1, 2, 3, 5, 8, 10)])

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

    # Vector 42h is delivered in three cases, TIMER, TPR and TPR-NPF: a
    # defect that loses every delivery of it fails all three, one that
    # repeats the first delivery fails that one.
    def test_lost_event_fails_its_case(self):
        # A lost #BP also fails BP-PF: its INT3 never reaches a handler, so
        # neither the #PF inside its delivery nor the #BP is seen.
        # Part 11 reads RF through the INT 41h, so all its cases need vector 41h.
        for vector, cases in ((0x41, ['SOFT', *self.RF_CASES.values()]), (3, ['BP', 'BP-PF']), (0x42, ['TIMER', 'TPR', 'TPR-NPF'])):
            b = self.run_board(faults=['lose:%x' % vector])
            lines = b.lines()
            bad = [l for l in lines if ':REINJECT:FAIL:' in l]
            self.assertEqual(len(bad), 2 if vector == 0x42 else 1, lines)  # TIMER and TPR-NPF
            self.assertIn('COUNT=0000000000000000:CASE=%s:' % cases[0], bad[0])
            self.assertEqual([l for l in lines if l.startswith('EVENT:FIXTURE:FAIL:')], ['EVENT:FIXTURE:FAIL:' + c for c in cases])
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
            self.assertEqual([l for l in lines if l.startswith('EVENT:FIXTURE:FAIL:')], ['EVENT:FIXTURE:FAIL:' + case])
            self.assertNotIn('EVENT:FIXTURE:PASS', lines)

    def test_lost_int1_fails_both_of_its_cases(self):
        lines = self.run_board(faults=['lose:1']).lines()
        self.assertIn('EVENT:FIXTURE:DR6:FAIL:CASE=ICEBP:DR6=0000000000000000:WANT=00000000FFFF0FF0', lines)
        self.assertIn('EVENT:FIXTURE:DR6:FAIL:CASE=ICEBP-NPF:DR6=0000000000000000:WANT=00000000FFFF0FF0', lines)
        self.assertEqual(len([l for l in lines if l.startswith('EVENT:FIXTURE:DELIVER:FAIL:COUNT=0000000000000000:CASE=ICEBP:')]), 1, lines)
        self.assertEqual(len([l for l in lines if l.startswith('EVENT:FIXTURE:REINJECT:FAIL:COUNT=0000000000000000:CASE=ICEBP-NPF:')]), 1, lines)
        self.assertIn('EVENT:FIXTURE:DR6:FAIL:CASE=STEP:DR6=0000000000000000:WANT=00000000FFFF4FF0', lines)
        self.assertEqual(len([l for l in lines if l.startswith('EVENT:FIXTURE:DELIVER:FAIL:COUNT=0000000000000000:CASE=STEP:')]), 1, lines)
        for case in self.CASES.values():
            self.assertEqual(len([l for l in lines if l.startswith('EVENT:FIXTURE:DELIVER:FAIL:COUNT=0000000000000000:CASE=%s:' % case)]), 1, lines)
        self.assertEqual(lines[-7:], ['EVENT:FIXTURE:FAIL:' + c for c in ('ICEBP', 'ICEBP-NPF', 'STEP', *self.CASES.values())] + [''])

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
        self.assertEqual(b.delivered.count(1), 7)  # ICEBP, ICEBP-NPF twice, STEP, the three of part 8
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
        for vector, cases in ((0x41, ['SOFT', *self.RF_CASES.values()]), (1, ['ICEBP', 'ICEBP-NPF', 'STEP', 'STEP-CPUID', 'STEP-RDTSC', 'STEP-IN'])):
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
        return b, lines, hexes(lines[20]), [l for l in lines if ':PF:FAIL:' in l]

    def test_page_fault_never_delivered_fails_the_store_cases(self):
        b, lines, pf, bad = self.pf_lines(faults=['lose:e'])
        self.assertEqual(bad, [
            'EVENT:FIXTURE:PF:FAIL:CASE=PF:COUNT=%016X:RIP=%016X:RSP=%016X:ERR=%016X:CR2=%016X' % (0, 0, 0, 0, 0),
            'EVENT:FIXTURE:PF:FAIL:CASE=PF-NPF:COUNT=%016X:RIP=%016X:RSP=%016X:ERR=%016X:CR2=%016X' % (0, 0, 0, 0, 0)])
        self.assertEqual(lines[-4:], ['EVENT:FIXTURE:FAIL:PF', 'EVENT:FIXTURE:FAIL:PF-NPF', 'EVENT:FIXTURE:FAIL:RF-PF', ''])

    def test_page_fault_with_wrong_error_code_fails(self):
        b, lines, pf, bad = self.pf_lines(faults=['pf-err'])
        self.assertEqual(len(bad), 2, lines)
        for line in bad:
            self.assertIn(':COUNT=0000000000000001:', line)
            self.assertIn(':ERR=0000000000000000:', line)
        self.assertIn('EVENT:FIXTURE:PF:OK:CASE=BP-PF:', lines[23])  # the model's nested #PF keeps its code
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
        follow = [14, 14, 6, 6, 6, 6, 1, 1, 1, 13, 13, *self.RF_DELIVERED, *self.REG_DELIVERED]     # parts 7 to 12
        self.assertEqual(b.delivered[-len(follow):], follow)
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

    # ---- part 5: the task priority ----
    def tpr_lines(self, fault, failed=('TPR',)):
        """One run under one defect of the task priority model. Every part
        before part 5 and part 6 after it pass, and the run ends with the
        FAIL lines of `failed`. Returns the board, the return RIPs the two
        deliveries must push (TPR, TPR-NPF) and the five lines RAISE,
        MASKED, DELIVER, AFTER and REINJECT."""
        b = self.run_board(faults=[fault])
        lines = b.lines()
        start = [n for n, l in enumerate(lines) if l.startswith('EVENT:FIXTURE:SITES:TPR=')]
        self.assertEqual(len(start), 1, lines)
        self.assertEqual([l for l in lines[:start[0]] if ':FAIL:' in l], [], lines)
        self.assertTrue(lines[start[0] + 6].startswith('EVENT:FIXTURE:SITES:PF='), lines)
        verdict = ['EVENT:FIXTURE:FAIL:' + part for part in failed]
        self.assertEqual([l for l in lines[start[0] + 6:] if ':FAIL:' in l], verdict, lines)
        self.assertEqual(lines[-len(verdict) - 1:], verdict + [''], lines)
        self.assertEqual(b.stop, 'GUEST HLT')
        sites = hexes(lines[start[0]])
        return b, [sites[k] + len(MOV_CR8_RAX) for k in ('TPR', 'TPR-NPF')], lines[start[0] + 1:start[0] + 6]

    RAISE_OK = 'EVENT:FIXTURE:TPR:RAISE:OK:CR8=0000000000000004:APIC=0000000000000040:SUB=0000000000000040'
    MASKED_OK = ('EVENT:FIXTURE:TPR:MASKED:OK:COUNT=0000000000000000:IRR=0000000000000004'
                 ':ISR=0000000000000000:PPR=0000000000000040')
    AFTER_OK = ('EVENT:FIXTURE:TPR:AFTER:OK:COUNT=0000000000000001:IRR=0000000000000000'
                ':ISR=0000000000000000:CR8=0000000000000000')
    TAKEN_OK = 'EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=TPR'
    NPF_OK = 'EVENT:FIXTURE:REINJECT:OK:COUNT=1:CASE=TPR-NPF'

    def test_stale_cr8_read_fails_the_tpr_case(self):
        _, _, lines = self.tpr_lines('cr8-stale')
        self.assertEqual(lines, [
            'EVENT:FIXTURE:TPR:RAISE:FAIL:CR8=0000000000000000:APIC=0000000000000040:SUB=0000000000000040',
            self.MASKED_OK, self.TAKEN_OK, self.AFTER_OK, self.NPF_OK])

    def test_xapic_tpr_that_misses_cr8_fails_the_tpr_case(self):
        _, _, lines = self.tpr_lines('tpr-split')
        self.assertEqual(lines, [
            'EVENT:FIXTURE:TPR:RAISE:FAIL:CR8=0000000000000004:APIC=0000000000000000:SUB=0000000000000000',
            'EVENT:FIXTURE:TPR:MASKED:FAIL:COUNT=0000000000000000:IRR=0000000000000004'
            ':ISR=0000000000000000:PPR=0000000000000000',
            self.TAKEN_OK, self.AFTER_OK, self.NPF_OK])

    def test_sub_class_kept_by_a_cr8_write_fails_the_tpr_case(self):
        b, _, lines = self.tpr_lines('subclass-kept')
        self.assertEqual(lines, [
            'EVENT:FIXTURE:TPR:RAISE:FAIL:CR8=0000000000000004:APIC=0000000000000040:SUB=0000000000000045',
            'EVENT:FIXTURE:TPR:MASKED:FAIL:COUNT=0000000000000000:IRR=0000000000000004'
            ':ISR=0000000000000000:PPR=0000000000000045',
            self.TAKEN_OK, self.AFTER_OK, self.NPF_OK])
        self.assertGreater(b.cr8_traps, 1)  # every later MOV to CR8 still finds the sub-class

    def test_masked_vector_shown_in_service_fails_the_tpr_case(self):
        _, _, lines = self.tpr_lines('isr-at-request')
        self.assertEqual(lines, [
            self.RAISE_OK,
            'EVENT:FIXTURE:TPR:MASKED:FAIL:COUNT=0000000000000000:IRR=0000000000000004'
            ':ISR=0000000000000004:PPR=0000000000000040',
            self.TAKEN_OK, self.AFTER_OK, self.NPF_OK])

    def test_vector_taken_while_masked_fails_both_tpr_cases(self):
        b, after, lines = self.tpr_lines('tpr-ignored', failed=('TPR', 'TPR-NPF'))
        self.assertEqual(lines[0], self.RAISE_OK)
        # Taken right after the read of IRR that showed it, with CR8 still
        # 4: the handler ran before the guest looked at its count, and
        # nothing is left to take when CR8 drops.
        self.assertEqual(lines[1], 'EVENT:FIXTURE:TPR:MASKED:FAIL:COUNT=0000000000000001:IRR=0000000000000004'
                                   ':ISR=0000000000000000:PPR=0000000000000040')
        self.assertTrue(lines[2].startswith('EVENT:FIXTURE:DELIVER:FAIL:COUNT=0000000000000001:CASE=TPR:RIP='), lines)
        self.assertNotEqual(hexes(lines[2].split(':WANT=')[0])['RIP'], after[0])
        self.assertEqual(lines[3], self.AFTER_OK)
        # TPR-NPF: taken during the wait on the boot stack, so the armed
        # page sees no delivery at all.
        self.assertTrue(lines[4].startswith('EVENT:FIXTURE:REINJECT:FAIL:COUNT=0000000000000000:CASE=TPR-NPF:'), lines)
        self.assertEqual(b.delivered.count(0x42), 3)
        self.assertEqual([i for i in b.interrupted if i[1] == 0x42 and i[3] == b.cpu['rsi'] + 8 * PAGE], [])

    def test_vector_never_taken_fails_both_tpr_cases(self):
        _, _, lines = self.tpr_lines('tpr-never', failed=('TPR', 'TPR-NPF'))
        self.assertEqual(lines[:2], [self.RAISE_OK, self.MASKED_OK])
        self.assertTrue(lines[2].startswith('EVENT:FIXTURE:DELIVER:FAIL:COUNT=0000000000000000:CASE=TPR:'), lines)
        self.assertEqual(lines[3], 'EVENT:FIXTURE:TPR:AFTER:FAIL:COUNT=0000000000000000:IRR=0000000000000004'
                                   ':ISR=0000000000000000:CR8=0000000000000000')
        self.assertTrue(lines[4].startswith('EVENT:FIXTURE:REINJECT:FAIL:COUNT=0000000000000000:CASE=TPR-NPF:'), lines)

    def test_vector_taken_one_instruction_late_fails_with_its_rip(self):
        b, after, lines = self.tpr_lines('tpr-late', failed=('TPR', 'TPR-NPF'))
        self.assertEqual(lines[:2], [self.RAISE_OK, self.MASKED_OK])
        self.assertTrue(lines[2].startswith(
            'EVENT:FIXTURE:DELIVER:FAIL:COUNT=0000000000000001:CASE=TPR:RIP=%016X:WANT=%016X:' % (after[0] + 1, after[0])), lines)
        self.assertEqual(lines[3], self.AFTER_OK)
        self.assertTrue(lines[4].startswith(
            'EVENT:FIXTURE:REINJECT:FAIL:COUNT=0000000000000001:CASE=TPR-NPF:RIP=%016X:WANT=%016X:' % (after[1] + 1, after[1])), lines)
        self.assertIn(('intr', 0x42, after[1] + 1, b.cpu['rsi'] + 8 * PAGE), b.interrupted)

    def test_vector_taken_twice_fails_the_tpr_case(self):
        # The model repeats one delivery per run: the first lowering's.
        _, after, lines = self.tpr_lines('tpr-twice')
        self.assertEqual(lines[:2], [self.RAISE_OK, self.MASKED_OK])
        self.assertTrue(lines[2].startswith(
            'EVENT:FIXTURE:DELIVER:FAIL:COUNT=0000000000000002:CASE=TPR:RIP=%016X:WANT=%016X:' % (after[0], after[0])), lines)
        self.assertEqual(lines[3:], ['EVENT:FIXTURE:TPR:AFTER:FAIL:COUNT=0000000000000002:IRR=0000000000000000'
                                     ':ISR=0000000000000000:CR8=0000000000000000', self.NPF_OK])

    # ---- part 7: what the virtual CPU does not offer ----
    def absent_run(self, fault, case):
        """One run under one defect of part 7: only `case` fails and the run
        reaches its end. Returns the case's site and its verdict line."""
        b = self.run_board(faults=[fault])
        lines = b.lines()
        self.assertEqual([l for l in lines if l.startswith('EVENT:FIXTURE:FAIL:')], ['EVENT:FIXTURE:FAIL:' + case], lines)
        self.assertNotIn('EVENT:FIXTURE:PASS', lines)
        self.assertEqual(b.stop, 'GUEST HLT')
        sites = hexes(next(l for l in lines if l.startswith('EVENT:FIXTURE:SITES:RSM=')))
        bad = [l for l in lines if ':FAIL:' in l and not l.startswith('EVENT:FIXTURE:FAIL:')]
        self.assertEqual(len(bad), 1, lines)
        return sites.get(case), bad[0]

    def test_ud_never_delivered_fails_its_case(self):
        for name in ABSENT:
            case = name.upper()
            site, line = self.absent_run('ud-lose:' + name, case)
            self.assertTrue(line.startswith('EVENT:FIXTURE:DELIVER:FAIL:COUNT=0000000000000000:CASE=%s:RIP=%016X:WANT=%016X:' %
                                            (case, 0, site)), line)

    def test_ud_delivered_twice_fails_its_case(self):
        for name in ABSENT:
            case = name.upper()
            _, line = self.absent_run('ud-twice:' + name, case)
            self.assertTrue(line.startswith('EVENT:FIXTURE:DELIVER:FAIL:COUNT=0000000000000002:CASE=%s:' % case), line)

    def test_ud_at_a_wrong_rip_fails_its_case(self):
        for name, insn in ABSENT.items():
            case = name.upper()
            site, line = self.absent_run('ud-past:' + name, case)
            self.assertTrue(line.startswith('EVENT:FIXTURE:DELIVER:FAIL:COUNT=0000000000000001:CASE=%s:RIP=%016X:WANT=%016X:' %
                                            (case, site + len(insn), site)), line)

    def test_cpuid_register_left_unwritten_fails_its_case(self):
        for n, name in enumerate(CPUID_REGS):
            want = [0, 0, 0, 0]
            want[n] = LEAF_OUTSIDE if name == 'eax' else 0xFFFFFFFFFFFFFFFF
            _, line = self.absent_run('cpuid-keeps:' + name, 'CPUID')
            self.assertEqual(line, 'EVENT:FIXTURE:CPUID:FAIL:EAX=%016X:EBX=%016X:ECX=%016X:EDX=%016X' % tuple(want))

    def test_cpuid_upper_halves_left_fails_its_case(self):
        _, line = self.absent_run('cpuid-low', 'CPUID')
        self.assertEqual(line, 'EVENT:FIXTURE:CPUID:FAIL:EAX=%016X:EBX=%016X:ECX=%016X:EDX=%016X' % (
            0, *[0xFFFFFFFF00000000] * 3))

    def test_shared_flag_missing_from_the_extended_word_fails(self):
        for bit in range(32):
            if (LEAF_EDX[1] & SHARED_EDX) >> bit & 1:
                _, line = self.absent_run('ext-edx-lacks:%d' % bit, 'EDX')
                self.assertEqual(line, 'EVENT:FIXTURE:EDX:FAIL:EDX1=000000000789F3FD:EDX81=%016X' %
                                 (LEAF_EDX[0x80000001] & ~(1 << bit)))

    def test_shared_flag_only_the_extended_word_has_fails(self):
        for bit in (1, 17):  # VME and PSE36: shared flags that neither word has
            _, line = self.absent_run('ext-edx-adds:%d' % bit, 'EDX')
            self.assertEqual(line, 'EVENT:FIXTURE:EDX:FAIL:EDX1=000000000789F3FD:EDX81=%016X' %
                             (LEAF_EDX[0x80000001] | 1 << bit))

    # ---- part 8: completed instructions under TF and in a shadow ----
    CASES = {'cpuid': 'STEP-CPUID', 'rdtsc': 'STEP-RDTSC', 'in': 'STEP-IN'}

    def done_run(self, fault, case):
        """One run under one defect of part 8: only `case` fails. Returns the
        case's site and its failed lines. Under 'trap-*:cpuid' the defect
        touches only the stepped CPUID: no other CPUID runs with TF."""
        b = self.run_board(faults=[fault])
        lines = b.lines()
        self.assertEqual([l for l in lines if l.startswith('EVENT:FIXTURE:FAIL:')], ['EVENT:FIXTURE:FAIL:' + case], lines)
        self.assertEqual(b.stop, 'GUEST HLT')
        sites = hexes(next(l for l in lines if l.startswith('EVENT:FIXTURE:SITES:STEP-CPUID=')))
        return sites[case], [l for l in lines if ':FAIL:' in l and not l.startswith('EVENT:FIXTURE:FAIL:')]

    def test_trap_one_instruction_late_fails_with_its_rip(self):
        for name, size in (('cpuid', 2), ('rdtsc', 2), ('in', 1)):
            case = self.CASES[name]
            site, bad = self.done_run('trap-late:' + name, case)
            self.assertEqual(len(bad), 1, bad)
            self.assertTrue(bad[0].startswith('EVENT:FIXTURE:DELIVER:FAIL:COUNT=0000000000000001:CASE=%s:RIP=%016X:WANT=%016X:' %
                                              (case, site + size + 1, site + size)), bad)

    def test_trap_never_delivered_fails_its_case(self):
        for name, case in self.CASES.items():
            _, bad = self.done_run('trap-never:' + name, case)
            self.assertTrue(any(l.startswith('EVENT:FIXTURE:DELIVER:FAIL:COUNT=0000000000000000:CASE=%s:' % case)
                                for l in bad), bad)

    def test_trap_delivered_twice_fails_its_case(self):
        for name, case in self.CASES.items():
            _, bad = self.done_run('trap-twice:' + name, case)
            self.assertTrue(any(l.startswith('EVENT:FIXTURE:DELIVER:FAIL:COUNT=0000000000000002:CASE=%s:' % case)
                                for l in bad), bad)

    def test_trap_without_bs_fails_its_case(self):
        for name, case in self.CASES.items():
            _, bad = self.done_run('trap-nobs:' + name, case)
            self.assertEqual(bad, ['EVENT:FIXTURE:DR6:FAIL:CASE=%s:DR6=00000000FFFF0FF0:WANT=00000000FFFF4FF0' % case])

    def test_wrong_leaf_in_the_shadow_fails_its_case(self):
        _, bad = self.done_run('leaf0-wrong', 'SS-CPUID')
        self.assertEqual(bad, ['EVENT:FIXTURE:SSCPUID:FAIL:EAX=%016X:EBX=%016X:ECX=%016X:EDX=%016X' % (
            7, 0x68747541, 0x444D4163, 0x69746E65)])

    def test_largest_function_below_the_boards_own_fails_its_case(self):
        _, bad = self.done_run('leaf0-below', 'SS-CPUID')
        self.assertEqual(bad, ['EVENT:FIXTURE:SSCPUID:FAIL:EAX=%016X:EBX=%016X:ECX=%016X:EDX=%016X' % (
            5, 0x68747541, 0x444D4163, 0x69746E65)])

    # ---- part 9: MSR values the processor does not take as they are ----
    MSR_CASES = {'addr': ('MSR-ADDR', FS_LEGAL, FS_BAD), 'pat': ('MSR-PAT', MSR_RESET[PAT], PAT_BAD)}

    def msr_run(self, fault, case):
        """One run under one defect of part 9: only `case` fails and every
        register ends with its first value. Returns the address of the
        WRMSR of the case (None for MSR-SFMASK) and its failed lines."""
        b = self.run_board(faults=[fault])
        lines = b.lines()
        self.assertEqual([l for l in lines if l.startswith('EVENT:FIXTURE:FAIL:')], ['EVENT:FIXTURE:FAIL:' + case], lines)
        self.assertNotIn('EVENT:FIXTURE:PASS', lines)
        self.assertEqual((b.stop, b.msrs), ('GUEST HLT', MSR_RESET))
        sites = hexes(next(l for l in lines if l.startswith('EVENT:FIXTURE:SITES:MSR-ADDR=')))
        return sites.get(case), [l for l in lines if ':FAIL:' in l and not l.startswith('EVENT:FIXTURE:FAIL:')]

    @staticmethod
    def msr_line(case, error, old, read):
        return 'EVENT:FIXTURE:MSR:FAIL:CASE=%s:ERR=%016X:OLD=%016X:READ=%016X' % (case, error, old, read)

    def test_refused_msr_value_stored_without_the_gp_fails_its_case(self):
        for name, (case, old, bad) in self.MSR_CASES.items():
            _, lines = self.msr_run('msr-open:' + name, case)
            self.assertEqual(lines[0], self.msr_line(case, 0xFFFFFFFFFFFFFFFF, old, bad))
            self.assertTrue(lines[1].startswith('EVENT:FIXTURE:DELIVER:FAIL:COUNT=0000000000000000:CASE=%s:' % case), lines)

    def test_refused_msr_value_stored_behind_the_gp_fails_its_case(self):
        for name, (case, old, bad) in self.MSR_CASES.items():
            _, lines = self.msr_run('msr-stored:' + name, case)
            self.assertEqual(lines, [self.msr_line(case, 0, old, bad)])

    def test_gp_never_delivered_fails_its_case(self):
        for name, (case, old, _) in self.MSR_CASES.items():
            _, lines = self.msr_run('gp-lose:' + name, case)
            self.assertEqual(lines[0], self.msr_line(case, 0xFFFFFFFFFFFFFFFF, old, old))
            self.assertTrue(lines[1].startswith('EVENT:FIXTURE:DELIVER:FAIL:COUNT=0000000000000000:CASE=%s:' % case), lines)

    def test_gp_with_another_count_or_rip_fails_its_case(self):
        for name, (case, _, _) in self.MSR_CASES.items():
            site, lines = self.msr_run('gp-past:' + name, case)
            self.assertEqual(len(lines), 1, lines)
            self.assertTrue(lines[0].startswith('EVENT:FIXTURE:DELIVER:FAIL:COUNT=0000000000000001:CASE=%s:RIP=%016X:WANT=%016X:' %
                                                (case, site + 2, site)), lines)
            _, lines = self.msr_run('gp-twice:' + name, case)
            self.assertEqual(len(lines), 1, lines)
            self.assertTrue(lines[0].startswith('EVENT:FIXTURE:DELIVER:FAIL:COUNT=0000000000000002:CASE=%s:' % case), lines)

    def test_gp_with_another_error_code_fails_its_case(self):
        for name, (case, old, _) in self.MSR_CASES.items():
            _, lines = self.msr_run('gp-err:' + name, case)
            self.assertEqual(lines, [self.msr_line(case, 8, old, old)])

    def test_sfmask_upper_half_kept_fails_its_case(self):
        _, lines = self.msr_run('sfmask-wide', 'MSR-SFMASK')
        self.assertEqual(lines, ['EVENT:FIXTURE:MSR:FAIL:CASE=MSR-SFMASK:WROTE=%016X:READ=%016X' % (SFMASK_WRITE, SFMASK_WRITE)])

    def test_board_without_the_msr_checks_ends_at_the_pat_write(self):
        b = self.run_board(faults=Board.NO_MSR_CHECKS)
        lines = b.lines()
        self.assertEqual(b.stop, 'INVALID VMCB')
        start = [n for n, l in enumerate(lines) if l.startswith('EVENT:FIXTURE:SITES:MSR-ADDR=')][0]
        self.assertEqual([l for l in lines[:start] if ':FAIL' in l], [], lines)
        self.assertEqual(b.reg(x.UC_X86_REG_RIP), hexes(lines[start])['MSR-PAT'])
        self.assertEqual(lines[start + 1], self.msr_line('MSR-ADDR', 0xFFFFFFFFFFFFFFFF, FS_LEGAL, FS_BAD))
        self.assertTrue(lines[start + 2].startswith('EVENT:FIXTURE:DELIVER:FAIL:COUNT=0000000000000000:CASE=MSR-ADDR:'), lines)
        self.assertEqual(lines[start + 3:], ['EVENT:FIXTURE:MSR:FAIL:CASE=MSR-SFMASK:WROTE=%016X:READ=%016X' %
                                             (SFMASK_WRITE, SFMASK_WRITE), ''])

    def test_platform_that_enters_with_the_undefined_pat_type_fails_both_cases(self):
        b = self.run_board(faults=['msr-open:addr', 'msr-open:pat', 'msr-open:rf'])
        self.assertEqual([l for l in b.lines() if l.startswith('EVENT:FIXTURE:FAIL:')],
                         ['EVENT:FIXTURE:FAIL:MSR-ADDR', 'EVENT:FIXTURE:FAIL:MSR-PAT', 'EVENT:FIXTURE:FAIL:RF-GP'])
        self.assertEqual((b.stop, b.msrs), ('GUEST HLT', MSR_RESET))

    def test_gp_no_case_asked_for_stops_the_run(self):
        # One more #GP, raised while the guest prints the line of MSR-SFMASK
        # and the handler is not armed: it reports the frame and stops.
        b = Board(IMAGE)
        raised = []

        def outside(m, port, size, value, user):
            if not raised and b.text.endswith(b'CASE=MSR-SFMASK'):
                raised.append(m.reg_read(x.UC_X86_REG_RIP))
                b.pending = ('gp',)
                m.emu_stop()
        b.m.hook_add(uc.UC_HOOK_INSN, outside, None, 1, 0, x.UC_X86_INS_OUT)
        step = b.step

        def stepped():
            if b.pending == ('gp',):
                b.pending = None
                b.deliver(13, 'exception', b.reg(x.UC_X86_REG_RIP), error=0)
                return True
            return step()
        b.step = stepped
        lines = b.run().lines()
        self.assertEqual(len(raised), 1)
        self.assertTrue(any('EVENT:FIXTURE:FAIL:TRAP:S0=0000000000000000:S1=' in l for l in lines), lines)
        self.assertEqual(b.stop, 'GUEST HLT')

    # ---- part 10: DR6 and DR7 written in compatibility mode ----
    @staticmethod
    def dr_line(verdict, dr6=DR_KEPT[6], dr7=DR_KEPT[7], high=True, upper=DR_UPPER, gps=0):
        """The line of DR-COMPAT-HIGH, or with high=False that of DR-COMPAT."""
        upper = upper if high else 0
        return 'EVENT:FIXTURE:DR:%s:CASE=DR-COMPAT%s:DR6=%016X:DR7=%016X:RAX=%016X:RCX=%016X:GPS=%016X' % (
            verdict, '-HIGH' if high else '', dr6, dr7, upper | DR_KEPT[6], upper | DR_KEPT[7], gps)

    def dr_run(self, *faults):
        """One run; a guest that reached its end has restored DR6 and DR7.
        Returns the board, its lines without those of parts 11 and 12, which
        must pass, and the index of the SITES line."""
        b = self.run_board(faults=faults)
        lines = b.lines()
        if b.stop == 'GUEST HLT':
            start = [n for n, l in enumerate(lines) if l.startswith('EVENT:FIXTURE:SITES:RF-GP=')][0]
            rest = self.rf_lines(b, lines) + self.reg_lines(b, lines)
            self.assertEqual(lines[start:start + len(rest)], rest)
            del lines[start:start + len(rest)]
            self.assertEqual((b.dr6, b.dr7), (DR6_RESET, DR7_RESET))
        return b, lines, [n for n, l in enumerate(lines) if l.startswith('EVENT:FIXTURE:SITES:DR-COMPAT=')][0]

    def test_wide_or_lost_dr_write_fails_its_case(self):
        for n, reset in ((6, DR6_RESET), (7, DR7_RESET)):
            # 64 bits taken: only the case with ones there can see it.
            b, lines, start = self.dr_run('dr-wide:%d' % n)
            self.assertEqual([l for l in lines[:start] if ':FAIL' in l], [], lines)
            self.assertEqual(lines[start + 1:], [
                self.dr_line('OK', high=False), self.dr_line('FAIL', **{'dr%d' % n: DR_UPPER | DR_KEPT[n]}),
                'EVENT:FIXTURE:FAIL:DR-COMPAT-HIGH', ''])
            self.assertEqual(b.stop, 'GUEST HLT')
            b, lines, start = self.dr_run('dr-lost:%d' % n)
            self.assertEqual(lines[start + 1:], [
                self.dr_line('FAIL', **{'dr%d' % n: reset}, high=False), self.dr_line('FAIL', **{'dr%d' % n: reset}),
                'EVENT:FIXTURE:FAIL:DR-COMPAT', 'EVENT:FIXTURE:FAIL:DR-COMPAT-HIGH', ''])

    def test_platform_gp_for_the_upper_halves_has_its_own_verdict(self):
        b, lines, start = self.dr_run('dr-gp')      # dr_run has seen part 11 pass behind it
        self.assertEqual(lines[start + 1:], [
            self.dr_line('OK', high=False), self.dr_line('GP', DR6_RESET, DR7_RESET, gps=1),
            'EVENT:FIXTURE:PASS:GP=0000000000000001', ''])
        self.assertEqual([l for l in lines if ':FAIL' in l], [])
        self.assertEqual((b.stop, b.reg(x.UC_X86_REG_CS)), ('GUEST HLT', 8))
        # MSR-ADDR, MSR-PAT, this one, RF-GP and those of part 12
        self.assertEqual(b.delivered.count(13), 4 + sum(vector == 13 for vector, *_ in self.REG_CASES.values()))

    def test_any_other_gp_of_part_ten_fails(self):
        high = 'EVENT:FIXTURE:FAIL:DR-COMPAT-HIGH'
        for fault, dr6, gps in (('dr-gp-late', DR_KEPT[6], 1), ('dr-gp-stored', DR_KEPT[6], 1),
                                ('dr-gp-err', DR6_RESET, 1), ('dr-gp-twice', DR6_RESET, 2)):
            with self.subTest(fault=fault):
                b, lines, start = self.dr_run(fault)
                self.assertEqual(lines[start + 1:], [
                    self.dr_line('OK', high=False), self.dr_line('FAIL', dr6, DR7_RESET, gps=gps), high, ''])
        b, lines, start = self.dr_run('dr-gp-all')
        self.assertEqual(lines[start + 1:], [
            self.dr_line('FAIL', DR6_RESET, DR7_RESET, high=False, gps=1), self.dr_line('GP', DR6_RESET, DR7_RESET, gps=1),
            'EVENT:FIXTURE:FAIL:DR-COMPAT', ''])

    def test_board_without_the_dr_fix_ends_at_the_dr6_write(self):
        b, lines, start = self.dr_run('dr-invalid')
        self.assertEqual(b.stop, 'INVALID VMCB')
        self.assertEqual([l for l in lines if ':FAIL' in l], [], lines)
        self.assertEqual(lines[start + 1:], [self.dr_line('OK', high=False), ''])
        self.assertEqual(b.reg(x.UC_X86_REG_RIP), hexes(lines[start])['DR-COMPAT'])

    def test_cleared_upper_halves_show_in_the_line_and_hide_the_defect(self):
        # The limit of the case: with the upper halves gone before the MOV a
        # board without the fix passes too, and the line says so.
        for faults in (('upper-clear',), ('upper-clear', 'dr-invalid')):
            b, lines, start = self.dr_run(*faults)
            self.assertEqual(lines[start + 1:], [self.dr_line('OK', high=False), self.dr_line('OK', upper=0),
                                                 'EVENT:FIXTURE:PASS', ''])

    def test_junk_in_the_other_upper_halves_changes_nothing(self):
        b, lines, start = self.dr_run('upper-junk')
        self.assertEqual(lines[start + 1:], [self.dr_line('OK', high=False), self.dr_line('OK'), 'EVENT:FIXTURE:PASS', ''])
        self.assertEqual(b.stop, 'GUEST HLT')

    # ---- part 11: completed instructions that start with RFLAGS.RF set ----
    RF_CASES = {'gp': 'RF-GP', 'msr': 'RF-MSR', 'in': 'RF-IN', 'pf': 'RF-PF'}
    RF_VALUE = {'gp': RF_FS, 'msr': APIC_BASE_VALUE, 'in': 0x4551, 'pf': APIC_VERSION}
    RF_DELIVERED = [0x41, 13, 0x41, 0x41, 0x41, 14, 0x41]  # CONTROL, RF-GP, RF-MSR, RF-IN, RF-PF

    def rf_lines(self, b, lines):
        """The ten lines of part 11 when every case passes and the images
        show RF. The other flag bits are the run's own: no instruction of the
        four changes one, so AFTER is START without RF."""
        start = [n for n, l in enumerate(lines) if l.startswith('EVENT:FIXTURE:SITES:RF-GP=')][0]
        sites = hexes(lines[start])
        self.assertEqual(list(sites), list(self.RF_CASES.values()))
        for insn, name in RF_INSN.items():
            at = sites[self.RF_CASES[name]]
            self.assertEqual(bytes(b.m.mem_read(at, len(insn) + 2)), insn + b'\xcd\x41')
        self.assertTrue(lines[start + 1].startswith('EVENT:FIXTURE:RF:CONTROL:IMAGE='), lines)
        self.assertTrue(hexes(lines[start + 1])['IMAGE'] & RF)
        want = lines[start:start + 2]
        for n, (name, case) in enumerate(self.RF_CASES.items()):
            flags = hexes(lines[start + 2 + 2 * n])['START']
            self.assertTrue(flags & RF, case)
            want += [self.rf_line('OK', name, flags, flags & ~RF, self.RF_VALUE[name]),
                     'EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=' + case]
        return want

    def rf_line(self, verdict, name, start, after, value, faults=None):
        return 'EVENT:FIXTURE:RF:%s:CASE=%s:START=%016X:AFTER=%016X:FAULTS=%016X:VALUE=%016X:WANT=%016X' % (
            verdict, self.RF_CASES[name], start, after, name in ('gp', 'pf') if faults is None else faults,
            value, self.RF_VALUE[name])

    def rf_run(self, fault, name):
        """One run under one defect of part 11: only the case of `name`
        fails, through its RF line. Returns the values of that line."""
        b = self.run_board(faults=[fault])
        lines = b.lines()
        case = self.RF_CASES[name]
        self.assertEqual([l for l in lines if l.startswith('EVENT:FIXTURE:FAIL:')], ['EVENT:FIXTURE:FAIL:' + case], lines)
        self.assertEqual((b.stop, b.msrs), ('GUEST HLT', MSR_RESET))
        bad = [l for l in lines if ':FAIL:' in l and not l.startswith('EVENT:FIXTURE:FAIL:')]
        self.assertEqual(len(bad), 1, lines)
        self.assertTrue(bad[0].startswith('EVENT:FIXTURE:RF:FAIL:CASE=%s:' % case), bad)
        return hexes(bad[0])

    def test_rf_left_set_after_the_instruction_fails_its_case(self):
        for name in self.RF_CASES:
            line = self.rf_run('rf-kept:' + name, name)
            self.assertEqual((line['AFTER'], line['VALUE']), (line['START'], line['WANT']), name)
            self.assertTrue(line['AFTER'] & RF)

    def test_instruction_lost_under_rf_fails_its_case(self):
        for name in self.RF_CASES:
            line = self.rf_run('rf-lost:' + name, name)
            self.assertNotEqual(line['VALUE'], line['WANT'], name)
            self.assertFalse(line['AFTER'] & RF)

    def test_port_read_twice_under_rf_fails_its_case(self):
        self.assertEqual(self.rf_run('rf-twice:in', 'in')['VALUE'], 0x4D45)  # "EM" for "QE"

    def test_gp_of_the_restarted_write_missing_or_past_it_fails_its_case(self):
        for fault, faults, value in (('msr-open:rf', 0, 0x8000 << 32 | RF_FS), ('gp-lose:rf', 0, 0), ('gp-past:rf', 1, 0)):
            line = self.rf_run(fault, 'gp')
            self.assertEqual((line['FAULTS'], line['VALUE']), (faults, value), fault)

    def test_board_that_refuses_rf_stops_at_the_first_instruction_with_it(self):
        # Each gate on its own, then the board without the fix: all of them.
        ends = {'gp': 'INSTRUCTION EXIT WITH DEBUG STATE', 'msr': 'INSTRUCTION EXIT WITH DEBUG STATE',
                'in': 'IOIO REFUSED', 'pf': 'NESTED PAGE FAULT'}
        passed = self.run_board()
        whole = self.rf_lines(passed, passed.lines())
        for names in (*((n,) for n in ends), ('in', 'pf'), tuple(ends)):
            b = self.run_board(faults=['refuse-rf:' + n for n in names])
            lines = b.lines()
            start = [n for n, l in enumerate(lines) if l.startswith('EVENT:FIXTURE:SITES:RF-GP=')][0]
            self.assertEqual((b.stop, b.reg(x.UC_X86_REG_RIP)),
                             (ends[names[0]], hexes(lines[start])[self.RF_CASES[names[0]]]))
            self.assertEqual(lines[start:], whole[:2 + 2 * list(ends).index(names[0])] + [''])
            self.assertEqual([l for l in lines if ':FAIL' in l], [])

    def test_platform_that_hides_rf_shows_it_and_hides_the_defect(self):
        # The limit of part 11: without RF in the images the cases pass on a
        # board that leaves RF set too, and CONTROL has bit 16 clear.
        for faults in (('rf-hidden',), ('rf-hidden', *('rf-kept:' + n for n in self.RF_CASES))):
            lines = self.run_board(faults=faults).lines()
            control = next(l for l in lines if l.startswith('EVENT:FIXTURE:RF:CONTROL:IMAGE='))
            self.assertFalse(hexes(control)['IMAGE'] & RF)
            self.assertEqual(lines[-2:], ['EVENT:FIXTURE:PASS', ''])

    def test_fault_image_without_rf_shows_in_start(self):
        # Then the two restarted instructions do not start with RF set, and a
        # board that refuses it gets past them.
        b = self.run_board(faults=['rf-no-fault', 'refuse-rf:gp', 'refuse-rf:pf'])
        lines = b.lines()
        starts = {k: hexes(next(l for l in lines if ':RF:OK:CASE=%s:' % c in l))['START'] & RF for k, c in self.RF_CASES.items()}
        self.assertEqual(starts, {'gp': 0, 'msr': RF, 'in': RF, 'pf': 0})
        self.assertEqual((b.rf_run, lines[-2:]), (['msr', 'in'], ['EVENT:FIXTURE:PASS', '']))

    # ---- part 12: register accesses the virtual CPU refuses, and legal ones ----
    # case -> (vector or 0, code at SITE, CPL, VALUE; None: a TSC reading)
    REG_CASES = {
        'EFER-SVME': (13, b'\x0f\x30', 0, 0x500), 'EFER-SCE': (0, b'', 0, 0x501),
        'CR4-SMEP': (13, MOV_CR4_RAX, 0, 0x20), 'CR4-PAE': (13, MOV_CR4_RAX, 0, 0x20), 'CR4-TSD': (0, b'', 0, 0x24),
        'TSD-CPL0': (0, b'', 0, None), 'TSD-CPL3': (13, b'\x0f\x31\x0f\x0b', 3, KEPT), 'CR4-TSD-OFF': (0, b'', 0, 0x20),
        'TSC-CPL3': (6, b'\x0f\x0b', 3, None), 'APIC-EXTD': (13, b'\x0f\x30', 0, APIC_BASE_VALUE),
        'RDPMC-0': (0, b'', 0, PMC_VALUE), 'RDPMC-4': (13, RDPMC, 0, KEPT),
        'PCE-OFF': (13, RDPMC + b'\x0f\x0b', 3, KEPT), 'CR4-PCE': (0, b'', 0, 0x120),
        'PCE-ON': (6, b'\x0f\x0b', 3, PMC_VALUE), 'SVM-CPL3': (6, CLGI + b'\x0f\x0b', 3, KEPT & 0xFFFFFFFF),
        'INVLPGB': (6, TLB_INSNS['INVLPGB'], 0, 0),
        'INVPCID': (6, TLB_INSNS['INVPCID'], 0, 'zero'), 'TLBSYNC': (6, TLB_INSNS['TLBSYNC'], 0, 0)}
    REG_DELIVERED = [vector for vector, *_ in REG_CASES.values() if vector]
    REG_WRITES = {'EFER-SVME': EFER_LEGAL, 'CR4-SMEP': CR4_LEGAL, 'CR4-PAE': CR4_LEGAL}   # the legal bits of refused values
    REG_REFUSED = ('EFER-SVME', 'CR4-SMEP', 'CR4-PAE', 'TSD-CPL3', 'APIC-EXTD', 'RDPMC-4', 'PCE-OFF', 'SVM-CPL3',
                   'INVLPGB', 'INVPCID', 'TLBSYNC')
    REG_LEGAL = ('EFER-SCE', 'CR4-TSD', 'TSD-CPL0', 'CR4-TSD-OFF', 'TSC-CPL3', 'RDPMC-0', 'CR4-PCE', 'PCE-ON')

    @staticmethod
    def reg_line(verdict, case, count, vector, error, rip, site, cs, rsp, value, want):
        flags, ss = (REG_START | RF, {8: 0x10, 0x23: 0x1B}[cs]) if cs else (0, 0)
        return ('EVENT:FIXTURE:REG:%s:CASE=%s:COUNT=%016X:VEC=%016X:ERR=%016X:RIP=%016X:SITE=%016X:CS=%016X:FLAGS=%016X'
                ':RSP=%016X:SS=%016X:VALUE=%016X:WANT=%016X' % (
                    verdict, case, count, vector, error, rip, site, cs, flags, rsp, ss, value, want))

    def reg_lines(self, b, lines):
        """The 19 lines of part 12 when every case passes. The addresses are the
        run's own; the bytes there are checked."""
        found = [l for l in lines if l.startswith('EVENT:FIXTURE:REG:')]
        self.assertEqual(len(found), len(self.REG_CASES), lines)
        top, want, tsc = b.cpu['rsi'] + 12 * PAGE, [], 0
        for line, (case, (vector, code, cpl, value)) in zip(found, self.REG_CASES.items()):
            got = hexes(line)
            if value is None:
                value = got['VALUE']
                self.assertGreater(value, tsc)
                tsc = value
            elif value == 'zero':       # RAX: the descriptor of INVPCID
                value = got['VALUE']
                self.assertEqual(bytes(b.m.mem_read(value, 16)), bytes(16))
            site = got['SITE'] if vector else 0
            self.assertEqual(bytes(b.m.mem_read(site, len(code))) if vector else b'', code, case)
            want.append(self.reg_line('OK', case, int(vector > 0), vector, 0 if vector == 13 else NONE, site, site,
                                      (0x23 if cpl else 8) if vector else 0, top if vector else 0, value, value))
        return want

    def reg_run(self, kind, case, more=''):
        """One run under one defect of part 12: only `case` fails, and the
        registers end with their first values. Returns the values of its line."""
        b = self.run_board(faults=['reg-%s:%s%s' % (kind, case, more)])
        lines = b.lines()
        self.assertEqual([l for l in lines if l.startswith('EVENT:FIXTURE:FAIL:')], ['EVENT:FIXTURE:FAIL:' + case], lines)
        self.assertFalse([l for l in lines if l.startswith('EVENT:FIXTURE:PASS') or ':REG:RAN:' in l], lines)
        self.assertEqual((b.stop, b.msrs, b.efer, b.cr4), ('GUEST HLT', MSR_RESET, b.cpu['efer'], b.cpu['cr4']))
        bad = [l for l in lines if ':FAIL:' in l and not l.startswith('EVENT:FIXTURE:FAIL:')]
        self.assertEqual(len(bad), 1, lines)
        self.assertTrue(bad[0].startswith('EVENT:FIXTURE:REG:FAIL:CASE=%s:' % case), bad)
        return hexes(bad[0])

    def test_refused_access_taken_without_the_fault_fails_its_case(self):
        for case in self.REG_REFUSED:
            if case in ('APIC-EXTD', 'SVM-CPL3') or case in TLB_INSNS:
                continue        # the guest does not write APIC_BASE back; a TLB instruction is RAN; CLGI has no value: all below
            line = self.reg_run('open', case)
            user = self.REG_CASES[case][2]      # the stub's UD2 is the way back
            self.assertEqual((line['COUNT'], line['VEC']), (1, 6) if user else (0, 0), case)
            self.assertNotEqual(line['VALUE'], line['WANT'], case)

    def test_apic_base_write_taken_fails_its_case(self):
        b = self.run_board(faults=['reg-open:APIC-EXTD'])
        self.assertEqual(b.lines()[-2:], ['EVENT:FIXTURE:FAIL:APIC-EXTD', ''])
        self.assertEqual(b.apic_base, APIC_BASE_VALUE | EXTD)

    def test_any_legal_bit_of_a_refused_value_kept_fails_its_case(self):
        for case, legal in self.REG_WRITES.items():
            for bit in (1 << n for n in range(32) if legal >> n & 1):
                line = self.reg_run('part', case, ':%x' % bit)
                self.assertEqual((line['COUNT'], line['VEC'], line['ERR'], line['RIP'] - line['SITE']), (1, 13, 0, 0), case)
                self.assertEqual(line['VALUE'], line['WANT'] | bit)

    def test_changed_flags_or_stack_selector_in_the_frame_fail_the_case(self):
        for case in self.REG_REFUSED:
            self.assertEqual(self.reg_run('flags', case)['FLAGS'], RF | REG_START ^ 0x3001, case)
            self.assertEqual(self.reg_run('ss', case)['SS'], 0x13 if self.REG_CASES[case][2] else 0x18, case)

    def test_a_platform_that_shows_no_rf_passes(self):
        lines = self.run_board(faults=['rf-no-fault']).lines()
        self.assertEqual(lines[-2:], ['EVENT:FIXTURE:PASS', ''])
        self.assertEqual({hexes(l)['FLAGS'] for l in lines if ':REG:OK:' in l}, {0, REG_START})

    def test_standing_tsc_fails_the_second_reading(self):
        lines = self.run_board(faults=['tsc-stands']).lines()
        self.assertEqual([l for l in lines if l.startswith('EVENT:FIXTURE:FAIL:')], ['EVENT:FIXTURE:FAIL:TSC-CPL3'], lines)
        self.assertEqual([hexes(l)['WANT'] - hexes(l)['VALUE'] for l in lines if ':REG:FAIL:' in l], [1])

    def test_fault_swallowed_fails_its_case(self):
        for case in self.REG_REFUSED:
            if case in TLB_INSNS:
                continue        # RAN: the next test
            line = self.reg_run('lose', case)
            self.assertEqual((line['COUNT'], line['VEC']), (1, 6) if self.REG_CASES[case][2] else (0, 0), case)
            self.assertEqual(line['VALUE'], line['WANT'], case)

    def test_tlb_instruction_that_runs_through_has_a_verdict_of_its_own(self):
        for cases in (['INVLPGB'], ['INVPCID'], ['TLBSYNC'], list(TLB_INSNS)):
            b = self.run_board(faults=['reg-lose:' + c for c in cases])
            lines = b.lines()
            self.assertEqual(lines[-2:], ['EVENT:FIXTURE:PASS:RAN=%016X' % len(cases), ''])
            self.assertNotIn('EVENT:FIXTURE:PASS', lines)
            self.assertFalse([l for l in lines if ':FAIL' in l], lines)
            ran = [l for l in lines if ':REG:RAN:' in l]
            self.assertEqual((len(ran), sum(':REG:OK:' in l for l in lines)), (len(cases), len(self.REG_CASES) - len(cases)))
            for case, line in zip(cases, ran):
                got = hexes(line)
                self.assertEqual(bytes(b.m.mem_read(got['SITE'], len(TLB_INSNS[case]))), TLB_INSNS[case])
                self.assertEqual(line, self.reg_line('RAN', case, 0, 0, NONE, 0, got['SITE'], 0, 0, got['WANT'], got['WANT']))

    def test_both_verdicts_that_are_no_pass_share_the_last_line(self):
        lines = self.run_board(faults=['dr-gp', 'reg-lose:INVPCID']).lines()
        self.assertEqual(lines[-2:], ['EVENT:FIXTURE:PASS:GP=0000000000000001:RAN=0000000000000001', ''])
        self.assertFalse([l for l in lines if ':FAIL' in l], lines)

    def test_tlb_instruction_that_runs_and_changes_a_register_fails_its_case(self):
        for case in TLB_INSNS:
            line = self.reg_run('change', case)
            self.assertEqual((line['COUNT'], line['VALUE'] ^ line['WANT']), (0, 1), case)

    def test_a_failure_beside_an_instruction_that_ran_is_no_pass(self):
        # The image `wrongfault` on a platform that ignores the intercept of INVPCID.
        lines = self.run_board(faults=['reg-part:EFER-SVME:1', 'reg-lose:APIC-EXTD', 'reg-lose:INVPCID']).lines()
        self.assertEqual(lines[-3:], ['EVENT:FIXTURE:FAIL:EFER-SVME', 'EVENT:FIXTURE:FAIL:APIC-EXTD', ''])
        self.assertFalse([l for l in lines if l.startswith('EVENT:FIXTURE:PASS')], lines)
        self.assertEqual([l.split(':COUNT=')[0] for l in lines if ':REG:RAN:' in l], ['EVENT:FIXTURE:REG:RAN:CASE=INVPCID'])

    def test_fault_twice_past_or_with_another_code_fails_its_case(self):
        for case in self.REG_REFUSED:
            vector, code, _, _ = self.REG_CASES[case]
            self.assertEqual(self.reg_run('twice', case)['COUNT'], 2, case)
            line = self.reg_run('past', case)
            size = len(code) - 2 if self.REG_CASES[case][2] else len(code)      # without the stub's UD2
            self.assertEqual((line['COUNT'], line['RIP'] - line['SITE']), (1, size), case)
            line = self.reg_run('vector', case)
            self.assertEqual((line['COUNT'], line['VEC']), (1, 19 - vector), case)
            if vector == 13:
                self.assertEqual(self.reg_run('err', case)['ERR'], 8, case)

    def test_legal_access_refused_fails_its_case(self):
        # Every one of them, so that a board that refuses everything fails.
        for case in self.REG_LEGAL:
            if case in ('CR4-TSD', 'CR4-TSD-OFF', 'CR4-PCE'):
                continue        # later cases need the bit: below
            line = self.reg_run('refuse', case)
            self.assertEqual((line['COUNT'], line['VEC'], line['ERR']), (1, 13, 0), case)
        for case, others in (('CR4-TSD', ['TSD-CPL3']), ('CR4-TSD-OFF', ['TSC-CPL3']), ('CR4-PCE', ['PCE-ON'])):
            lines = self.run_board(faults=['reg-refuse:' + case]).lines()
            self.assertEqual([l for l in lines if l.startswith('EVENT:FIXTURE:FAIL:')],
                             ['EVENT:FIXTURE:FAIL:' + c for c in (case, *others)], lines)

    def test_wrong_reading_fails_its_case(self):
        for case in ('TSD-CPL0', 'TSC-CPL3', 'RDPMC-0', 'PCE-ON'):
            line = self.reg_run('zero', case)
            self.assertEqual(line['VALUE'], 0, case)
            self.assertGreater(line['WANT'], 0, case)

    def test_the_wrongfault_image_names_two_cases(self):
        # hv_config.h, HV_FAULT_REG: SCE of the refused EFER value is kept, and
        # the refused write of APIC_BASE raises nothing.
        b = self.run_board(faults=['reg-part:EFER-SVME:1', 'reg-lose:APIC-EXTD'])
        lines = b.lines()
        self.assertEqual(lines[-3:], ['EVENT:FIXTURE:FAIL:EFER-SVME', 'EVENT:FIXTURE:FAIL:APIC-EXTD', ''])
        bad = [l for l in lines if ':REG:FAIL:' in l]
        top, site = b.cpu['rsi'] + 12 * PAGE, hexes(bad[0])['SITE']
        self.assertEqual(bad[0], self.reg_line('FAIL', 'EFER-SVME', 1, 13, 0, site, site, 8, top, 0x501, 0x500))
        site = hexes(bad[1])['SITE']
        self.assertEqual(bad[1], self.reg_line('FAIL', 'APIC-EXTD', 0, 0, NONE, 0, site, 0, 0, APIC_BASE_VALUE, APIC_BASE_VALUE))
        self.assertEqual((len(bad), b.stop), (2, 'GUEST HLT'))

    def test_changed_apic_base_fails_part_one(self):
        b = self.run_board(faults=['msr-changes'])
        lines = b.lines()
        self.assertEqual(lines[1], 'EVENT:FIXTURE:APICBASE:SAME:FAIL:A=00000000FEE00900:B=00000000FEE00800')
        self.assertEqual(lines[-2:], ['EVENT:FIXTURE:FAIL:APICBASE', ''])


if __name__ == '__main__':
    if len(sys.argv) > 1 and not sys.argv[-1].startswith('-'):
        IMAGE = Path(sys.argv.pop())
    unittest.main()
