option casemap:none

; Event-delivery fixture guest for the stock board
; (build.cmd l1-stock-uefi <debug|release> event-fixture[-negative]).
; The guest of event-fixture-sti is a second blob at the end of this file,
; documented beside EfStiStart.
;
; event_fixture.h copies EfStart..EfEnd into as many consecutive guest pages
; as its size needs ("Size" below) and starts the board's single vCPU there
; instead of at the OVMF reset vector. Everything else is the stock board:
; its exit handlers, its nested page table policy and its emulated COM1 and
; xAPIC. The blob prints its own verdict lines on port 3F8h (one OUT per
; byte; the board drains the transmitter between port exits, so LSR is not
; polled).
;
; What it makes the board do (AMD64 APM Vol. 2, 24593 r3.46):
;  1. RDMSR/WRMSR/RDMSR of APIC_BASE (1Bh) with the value read.
;  2. Four event deliveries that take a #VMEXIT in the middle of delivery
;     (15.7.2), so that EXITINTINFO (Figure 15-1, Table 15-1) is valid and
;     the hypervisor has to complete the delivery (15.7.3, 15.20):
;       SOFT   INT 41h            type 4; not intercepted, re-executes
;       BP     INT3               type 3 vector 3; not intercepted. Saved
;                                 with the rIP of the INT3 as observed,
;                                 journal/trials/233.md (no sentence of
;                                 the manual covers it), and re-executes
;       UD     UD2                type 3 vector 6; #UD is intercepted
;                                 (15.12.7) and injected at the same rIP
;       TIMER  xAPIC one-shot     type 0; taken as a virtual interrupt, whose
;                                 V_IRQ is cleared before the IDT is
;                                 accessed (15.21.4)
;     The exit is a nested page fault on the first stack push of the
;     delivery: before each case the blob executes the RET at the start of
;     a fresh "trap page" and then points RSP at the end of that page. The
;     stock policy admits an executed page read+execute and not writable
;     (stock_lazy_exec_page), and makes it writable again at the write
;     fault (stock_lazy_write_page), so the fault happens once per page and
;     the retried or re-injected delivery then completes. Nothing may be
;     pushed on a trap page between its RET and the event.
;  3. INT1 (ICEBP, opcode F1h), twice. The board does not intercept it, and
;     its #DB does not trigger the #DB exception intercept (15.9 Table 15-7,
;     15.12.2), so the processor delivers it through the IDT:
;       ICEBP      on a writable stack: no exit belongs to the delivery
;       ICEBP-NPF  on an armed trap page: EXITINTINFO type 3 vector 1
;                  (15.7.2), which the event layer has to complete
;     INT1 is trap-like: the pushed RIP is the byte after it (8.2.2). No
;     sentence of the manual states which RIP is saved when its delivery is
;     interrupted, so the event layer decides from the code bytes around
;     the saved RIP (stock_event_int1, stock_event.h). Saved at the INT1,
;     the instruction has not retired: nothing is injected and it executes
;     again (HV:EVT:INT1:REEXEC). Saved after it, as 15.12.2 puts it for a
;     trap-type #DB, it has retired: the #DB is injected again
;     (HV:EVT:INT1:RETIRED). Either way the handler must run once; COUNT=2
;     means the #DB was injected for an INT1 that then executed again.
;     The handler reads DR6. 13.1.1.3 defines a status bit for a breakpoint
;     match, general detect, single step, task switch and bus lock, none for
;     INT1, so the value has to be the one read before the instruction.
;  4. STEP: one single-step trap, a #DB that has a cause. POPF sets
;     RFLAGS.TF and the trap follows the next instruction, a NOP (13.1.4).
;     Unlike the #DB of an INT1 it does trigger the #DB intercept (15.12.2),
;     so the board sees EXITCODE 41h and injects it; the stack is writable
;     and nothing interrupts the delivery. The handler must run once with
;     the byte after the NOP as return RIP and read DR6 with BS (bit 14) set
;     (13.1.1.3, 13.1.4). It clears TF in the pushed RFLAGS, as single
;     stepping would otherwise resume at its IRET (13.1.4), and writes DR6
;     back, since the processor never clears BS (13.1.1.3).
;     The same trap on an armed page is not a case of this guest.
;  5. TPR: the task priority through CR8, which the board does not intercept
;     (15.21.2: with V_INTR_MASKING, MOV to and from CR8 reads and writes
;     V_TPR), and a vector that it masks (15.21.4):
;       RAISE   MOV CR8,4, the class of the timer vector 42h. MOV from CR8
;               must return 4 and the xAPIC TPR (offset 80h, an emulated
;               access) must read 40h: the write reached the board's xAPIC.
;               Then a store of 45h to the xAPIC TPR sets a sub-class,
;               which CR8 cannot carry, and MOV CR8,4 again must clear it
;               (16.6.4): the xAPIC TPR must read 40h. This one MOV is
;               intercepted (EXITCODE 18h); a board that left it to the
;               processor would still show 45h.
;       MASKED  the one-shot timer is started with IF = 1. The guest reads
;               IRR until vector 42h is requested, then ISR and PPR: the
;               vector must be requested, not in service, the handler must
;               not have run, and PPR must be 40h.
;       TPR     MOV CR8,0. The vector must be taken when that instruction
;               completes (8.5.2): the handler runs once with the byte
;               after the MOV as return RIP, on a writable stack, so no
;               exit belongs to the delivery.
;       AFTER   the handler has run once and sent its EOI: IRR and ISR no
;               longer hold the vector and CR8 reads 0.
;       TPR-NPF the same raise, wait and MOV CR8,0, but on a trap page
;               armed like those of part 2, so the delivery of the vector
;               the processor takes is interrupted by a nested page fault
;               and the board has to complete it: once, same return RIP.
;     Of the MOV to and from CR8 of the blob, the one in ef_halt included,
;     only the one after the store of 45h may cause a #VMEXIT: a hypervisor
;     that counts exits by EXITCODE must show one with code 18h and none
;     with code 08h.
;  6. Page faults. The board runs with nested paging and does not intercept
;     #PF, so the processor delivers a guest page fault itself (15.25.7) and
;     writes CR2 (8.2.15). Each case stores to, or pushes on, an address the
;     guest's tables do not map: not present, write, supervisor, error code
;     2 (8.4.2). The #PF gate uses IST 1 (8.9.4) and the blob stores the
;     stack it wants into the TSS before each case.
;       PF      a store, IST 1 stack writable: no exit belongs to the fault
;       PF-NPF  a store, IST 1 stack on an armed trap page: EXITINTINFO type
;               3 vector 14 with the error code (15.7.2), which the event
;               layer injects again; CR2 was written before the delivery
;       BP-PF   INT3 with RSP at an unmapped address: the push of the #BP
;               delivery faults. A #PF after a benign event is delivered,
;               not a #DF (8.2.9 Table 8-3), and its saved rIP is the
;               instruction that caused it (8.2.15), the INT3. The #PF
;               handler repairs RSP and the INT3 executes again: both
;               handlers run once. No exit belongs to any of it.
;     The #PF handler must run once per case with that rIP, RSP, error code
;     and CR2.
;  7. What the virtual CPU does not offer. RSM (0F AA), RDPRU (0F 01 FD),
;     MONITORX (0F 01 FA) and MWAITX (0F 01 FB) must each raise exactly one
;     #UD with the instruction itself as the saved rIP (Vol. 3, RSM, RDPRU,
;     MONITORX, MWAITX). The board intercepts all four and injects the #UD
;     (stock_exit_rsm and its neighbours, stock_cpu_exit.h). A processor
;     without RDPRU or MONITORX raises it by itself, and the board injects
;     that one as any intercepted #UD (EXITCODE 46h): the guest's lines are
;     the same, and the board's lines tell the two apart, HV:RDPRU:UD,
;     HV:MONITOR:UD and HV:MWAIT:UD for the instruction's own intercept,
;     HV:EXC=0000000000000006 (event component) otherwise. The operands
;     are ones a processor that has the instruction accepts (ECX = 0, RAX a
;     mapped address for MONITORX), since it checks them before the
;     intercept (15.9 Table 15-7). Then CPUID with EAX = 20000000h, a leaf
;     outside the policy ranges, must write zero to all of RAX, RBX, RCX and
;     RDX, which hold all ones before it, and the guest goes on.
;     All of it at CPL 0. A user-mode program reaches the same five exits:
;     the board's handlers for the four do not look at the CPL, a #UD has no
;     error code, and the CPUID handler accepts CPL 0 and 3 alike (the host
;     test runs both). Only the delivery differs, a stack switch that is the
;     processor's own.
;     Last, CPUID leaf 1 and leaf 80000001h: the flags the two EDX words
;     share (bits 0-9, 12-17, 23, 24; Vol. 3 E.4.2) must be equal.
;  8. Instructions the board completes for the guest, which must end like
;     ones the processor completed (stock_event_insn_done, stock_event.h).
;       STEP-CPUID  POPF sets TF, then CPUID (leaf 0): one #DB with the byte
;                   after the CPUID as return rIP and DR6.BS set
;       STEP-RDTSC  the same with an RDTSC, which the board intercepts; a NOP
;                   follows, and the trap must report the NOP, not the byte
;                   after it
;       SS-CPUID    MOV SS, then CPUID (leaf 0) in its interrupt shadow: the
;                   largest function read just before, 6 or more, with
;                   "AuthenticAMD", and no stop
;       STEP-IN     the same trap with IN AL,DX from COM1's line status
;                   register, a port the board emulates
;     The three #DB come from the board, not from the processor: it injects
;     them (15.20), so no HV:EXC line appears for them. The handler is the
;     one of part 4.
;  9. WRMSR values the processor does not take as they are. The board checks
;     them itself (stock_exit_msr.h), because the checks of a given MSR come
;     after its intercept (15.11).
;       MSR-ADDR    FS.base = 0000_8000_0000_0000h, the first address that is
;                   not canonical with 48 bits (4.5.3): one #GP with error
;                   code 0 and the WRMSR as saved rIP (8.2.14), and FS.base
;                   still reads the canonical value written just before
;       MSR-SFMASK  ones in bits 63:32, which read as zero (Figure 6-1): no
;                   exception, and only bits 31:0 read back. The value goes
;                   through the processor's own register between the write
;                   and the read (VMLOAD, VMSAVE), which may drop the bits
;                   by itself: a pass does not show that the board did
;       MSR-PAT     the PAT value read before, with the undefined memory type
;                   02h in PA7 (7.8.1): one #GP as for MSR-ADDR, and the old
;                   value reads back. By the manual a board that stores the
;                   value loses the vCPU at its next VMRUN (G_PAT, 15.25.4),
;                   so this case is the last of the three. VMware nested SVM
;                   entered the guest instead (trial 285); the case then
;                   fails with READ = the bad value. No page of the guest is
;                   mapped through PA7
;     The guest writes the first value of each register back afterwards.
; 10. MOV to DR6 and DR7 from ring 0 code in compatibility mode, where the
;     operand is 32 bits (Vol. 3, MOV DRn, physical p. 1754). The guest loads
;     a GDT of its own with one more descriptor (L = 0, D = 1, DPL 0), goes
;     there with a far RET, writes DR6 from EAX and DR7 from ECX and comes back
;     with a far RET. Both registers must read back as the low 32 bits.
;       DR-COMPAT       bits 63:32 of RAX and RCX are zero
;       DR-COMPAT-HIGH  they are ones. The manual lists the #GP for ones there
;                       for 64-bit mode only (p. 1755). VMware raises it here
;                       too (trial 341). One #GP(0) at the MOV to DR6 with both
;                       registers unchanged is the verdict GP, neither OK nor
;                       FAIL. The guest cannot tell who raised it: a debug
;                       image prints HV:EXC=000000000000000D at that RIP when
;                       it came from below the board.
;     The processor executes both. A board that
;     intercepts them and takes 64 bits loses the vCPU at its next VMRUN,
;     which refuses ones in DR6 or DR7 bits 63:32 (15.5.1, p. 989). The DR7 value sets no enable
;     bit and not GD. IF stays 0.
;     What a pass shows depends on the platform. The processor does not
;     preserve bits 63:32 of a GPR across the change of mode, and in
;     compatibility mode they are undefined and may change from cycle to
;     cycle (Vol. 1, 3.1.2.4, p. 70), so no guest code can tell whether they still
;     held ones when the MOV ran. The guest prints RAX and RCX as they are
;     back in 64-bit code, and does not judge them: with bits 63:32 clear
;     there, a pass proves nothing about the board; with ones there, the ones
;     most likely were there at the MOV too.
; 11. Instructions the board completes that start with RFLAGS.RF set. A fault
;     pushes RFLAGS with RF set and the IRET of its handler loads it, so a
;     restarted instruction starts that way; the processor clears RF when the
;     instruction completes (3.1.6, 8.2.2).
;       RF-GP   WRMSR of a non-canonical FS.base: the board injects #GP, the
;               handler repairs the value and returns to the same WRMSR
;       RF-MSR  RDMSR of APIC_BASE, started by an IRETQ that sets RF
;       RF-IN   IN AL,DX from the fw_cfg data port, started the same way.
;               Every read moves on by one byte, so a second IN right after
;               it shows whether the first was performed once
;       RF-PF   a load from an unmapped address, a #PF of the processor; the
;               handler repairs the address, and the load restarts as a read
;               of the xAPIC version register, which the board emulates
;     An INT 41h directly follows each of the four. PUSHF hides RF (Vol. 3,
;     PUSHF), so the guest reads it in the RFLAGS image that INT pushes. The
;     image of an INT 41h that itself starts with RF set is printed first
;     (CONTROL) and not judged: with bit 16 clear there, a clear bit after
;     the four proves nothing. START is not judged either: with bit 16 clear
;     there the instruction did not start with RF set.
;     A board that refuses RF stops at the first instruction that has it:
;     INSTRUCTION EXIT WITH DEBUG STATE for the MSR cases, IOIO REFUSED for
;     RF-IN, NESTED PAGE FAULT for RF-PF.
; 12. Register accesses that a processor with the board's CPUID refuses, each
;     kind with legal neighbours, so that a board that refuses everything fails
;     too (stock_cpu_exit.h). Every case runs with the #GP and #UD handlers
;     armed and prints one REG line with all that came. A refused write of EFER
;     or CR4 also flips every bit that is legal by itself (EF_EFER_LEGAL,
;     EF_CR4_LEGAL): a board that raises the fault and keeps any legal part of
;     the value shows it in the value read back. Every case starts with the
;     RFLAGS EF_REG_START, some status flags set and some clear; the frame must
;     hold them and the SS of the interrupted code. RF is printed and not judged:
;     a fault "normally" sets it in the image (8.2.2, p. 713).
;       EFER-SVME   WRMSR of EFER with SVME (12), a feature not shown, and SCE
;                   and NXE flipped: #GP(0) (3.1.7, p. 518)
;       EFER-SCE    SCE flipped alone: taken
;       CR4-SMEP    MOV CR4 with SMEP (20), not shown, and the legal bits:
;                   #GP(0). The manual states the #GP for a feature that is not
;                   shown for UMIP only (p. 637); the board treats the others
;                   alike
;       CR4-PAE     PAE cleared in long mode, and the legal bits: #GP(0) (Table
;                   14-5, p. 975). A processor raises this one before the
;                   intercept
;       CR4-TSD     TSD set alone: taken
;       TSD-CPL0    RDTSC at CPL 0 with TSD set: a value above the last reading
;       TSD-CPL3    RDTSC at CPL 3 with TSD set: #GP(0) (Vol. 3, RDTSC, p. 1770),
;                   and RAX and RDX keep what they held
;       CR4-TSD-OFF TSD cleared: taken
;       TSC-CPL3    RDTSC at CPL 3 with TSD clear: a value above the last reading
;       APIC-EXTD   WRMSR of APIC_BASE with EXTD (10), x2APIC, not shown: #GP(0).
;                   Its legal neighbour is part 1
;       RDPMC-0     PerfCtr0 written, RDPMC of counter 0 at CPL 0: that value
;                   (Vol. 3, RDPMC, p. 1766: "All processors")
;       RDPMC-4     RDPMC of counter 4, not shown: #GP(0) (p. 1767)
;       PCE-OFF     RDPMC of counter 0 at CPL 3 with CR4.PCE clear: #GP(0)
;                   (p. 1767)
;       CR4-PCE     PCE set: taken
;       PCE-ON      RDPMC of counter 0 at CPL 3 with PCE set: the value
;       SVM-CPL3    CLGI at CPL 3. EFER.SVME reads 0, so it is #UD (3.1.7,
;                   p. 520; Vol. 3, CLGI, p. 1708). The processor under the
;                   board runs the guest with SVME = 1 and raises #GP(0) for the
;                   privilege level, before any intercept (Table 15-7, p. 999)
;       INVLPGB, INVPCID, TLBSYNC   at CPL 0, not shown: #UD (Vol. 3, pp. 1725,
;                   1728, 1825). The operands are legal ones. One of them that
;                   runs through without a fault and changes nothing is RAN,
;                   neither passed nor failed: the board gets no exit it could
;                   answer with #UD when the processor under it runs the
;                   instruction without the intercept the board asked for
;                   (VMCB 014h, Table B-1, p. 1243). The guest cannot tell that
;                   from a board that skips the instruction or never asked. A
;                   debug image shows both: HV:CPU:VECTOR5 what the board asked
;                   for, and a row HV:XPROF:K= A0h, A2h or A4h that it got the
;                   exit
;     The #GP of TSD-CPL3 and PCE-OFF is the processor's own: RDTSC and RDPMC
;     check all exceptions before the intercept (15.9 Table 15-7, p. 998).
;     CPL 3. The guest sets the U/S bit of the three table entries that map its
;     block (all of them must allow it, 5.8, p. 631), loads a GDT with a user
;     code and a user data segment, stores RSP0 into the TSS, where the
;     processor takes RSP from when a fault leaves CPL 3 (8.9.3, pp. 747 and
;     748), and goes to one of two stubs with an IRETQ. A stub is one
;     instruction and a UD2, whose #UD is the way back; the handlers of this
;     part always return to CPL 0. Afterwards the tables, the GDT and the data
;     segments are as before.
; 13. Mode 2 only: WRMSR of APIC_BASE with the enable bit (11) cleared, which
;     the board must refuse with its terminal stop.
;
; Entry (set by event_fixture_build; not a callable procedure):
;   64-bit mode, CPL 0, RFLAGS.IF = 0, DF undefined (cleared here).
;   CR3 maps the fixture's 2 MiB block and the xAPIC page, both identity.
;   GDTR: flat code 08h / data 10h. IDTR: the gates of EfGates below.
;   RSP = top of a private writable stack page.
;   RBX = virtual address of the xAPIC page (FEE00000h).
;   RCX = mode: 1 run parts 1 to 12; 2 run part 13.
;   RSI = virtual address of the first of RDI consecutive 4 KiB trap pages.
;         Each starts with a RET (C3h) and has never been executed or
;         written to through the guest.
;   RDI = number of trap pages; at least EF_TRAP_PAGES.
;   TR addresses a 64-bit TSS in the page before EfStart; that page is
;         writable and its IST 1 pointer is a usable stack top. Vector 14
;         uses IST 1.
;   Nothing is mapped at the first 2 MiB boundary above EfStart, nor in the
;         2 MiB that follow it.
; Size. The blob is code up to ef_code_end, then text. Nothing limits it to
; one page: event_fixture.h gives it the pages EfEnd - EfStart needs, up to
; the end of the 2 MiB block (EF_BLOB_MAX; a larger blob does not assemble).
; The board admits each of those pages for execution at its first fetch, by
; a nested page fault (stock_lazy_long_profile). So that no case
; depends on where a page boundary falls, EfStart first calls ef_touch_all,
; which executes one RET in every page that holds code: the touch points,
; set with ef_touch and ef_touch_here. Two of them, or EfStart and the first,
; or the last and ef_touch_all, are never 4096 bytes apart (it does not
; assemble otherwise), so every page with code has been fetched before part 1,
; with IF = 0, TF = 0 and no shadow. The assembler measures these distances, and the blob's
; size, on its first pass, where a forward branch still counts at its long
; form: it refuses somewhat before 4096 final bytes and never after. Every
; handler of EfGates lies before ef_code_end (the host test checks it).
; Pages that hold only text are never fetched. The second
; blob of this file (EfStiStart) is built the same way, with its own touch
; pass, so that its cases keep the one fetch fault each of them is about.
; Register use: RBX xAPIC base, R15 boot RSP, R10 current trap page, EBP
; mask of failed parts (part 12 has a mask of its own; the first one is then in
; the TSS page), R14/R13/R12 handler entry count and the RIP and RSP
; the CPU pushed; in parts 3 and 4 also RDI = DR6 the handler must read and
; R9 = DR6 it read; in part 5 R8/R9/R11 = the values of the line being
; printed and EDI = IRR reads left; in part 9 RDI = the value an MSR must read
; back and R9 = the error code of its #GP; in part 11 RDI = the value a case
; must end with. Clobbers every other general register.
; Never returns: every path ends in ef_halt (CLI, timer masked, TPR class 15,
; HLT), which the board reports as its "GUEST HLT" stop, except mode 2, which
; is expected to end in the board's "MSR WRITE REFUSED" stop at the WRMSR.
; Position independent: relative branches and RIP-relative data only.
;
; Serial lines, each ended by CR LF (hex fields are 16 upper-case digits):
;   EVENT:FIXTURE:SITES:SOFT=<a>:BP=<a>:UD=<a>:HLT=<a>      addresses of the
;       INT 41h, INT3, UD2 and HLT instructions, to compare with the RIP of
;       the hypervisor's HV:EVT:ID lines (BP and HLT: one byte further)
;   EVENT:FIXTURE:APICBASE:SAME:OK:A=<first read>:B=<read after the write>
;   EVENT:FIXTURE:APICBASE:SAME:FAIL:A=<..>:B=<..>
;   EVENT:FIXTURE:REINJECT:OK:COUNT=1:CASE=<SOFT|BP|UD|TIMER>
;   EVENT:FIXTURE:REINJECT:FAIL:COUNT=<n>:CASE=<..>:RIP=<pushed>:WANT=<..>
;       :RSP=<pushed>:WANT=<..>
;   EVENT:FIXTURE:SITES:ICEBP=<a>:ICEBP-NPF=<a>     addresses of the two INT1
;       bytes; printed after the TIMER case so that the addresses of the
;       first line do not depend on part 3
;   EVENT:FIXTURE:DR6:OK:CASE=<ICEBP|ICEBP-NPF|STEP>:DR6=<read by the handler>
;   EVENT:FIXTURE:DR6:FAIL:CASE=<..>:DR6=<read by the handler>:WANT=<the value
;       read before the event, for STEP with bit 14 set>
;   EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE=<ICEBP|STEP>
;   EVENT:FIXTURE:DELIVER:FAIL:COUNT=<n>:CASE=<..>:RIP=<..>:WANT=<..>
;       :RSP=<..>:WANT=<..>
;   EVENT:FIXTURE:REINJECT:<OK|FAIL>:...:CASE=ICEBP-NPF      as for part 2
;   EVENT:FIXTURE:SITES:STEP=<a>             address of the stepped NOP
;   EVENT:FIXTURE:SITES:TPR=<a>:TPR-NPF=<a>  addresses of the two MOV CR8 that
;                                            lower the priority
;   EVENT:FIXTURE:TPR:RAISE:<OK|FAIL>:CR8=<MOV from CR8>:APIC=<xAPIC TPR>
;       :SUB=<xAPIC TPR after the store of 45h and MOV CR8,4>
;       OK: 4, 40h and 40h
;   EVENT:FIXTURE:TPR:MASKED:<OK|FAIL>:COUNT=<handler entries>:IRR=<xAPIC
;       220h>:ISR=<xAPIC 120h>:PPR=<xAPIC A0h>
;       OK: 0, bit 2 set, 0 and 40h
;   EVENT:FIXTURE:DELIVER:<OK|FAIL>:...:CASE=TPR       as for parts 3 and 4
;   EVENT:FIXTURE:TPR:AFTER:<OK|FAIL>:COUNT=<handler entries>:IRR=<..>:ISR=<..>
;       :CR8=<MOV from CR8>
;       OK: 1, bit 2 clear, 0 and 0
;   EVENT:FIXTURE:REINJECT:<OK|FAIL>:...:CASE=TPR-NPF        as for part 2
;   EVENT:FIXTURE:SITES:PF=<a>:PF-NPF=<a>:BP-PF=<a>:BAD=<b>     addresses of
;       the two stores and of the INT3, and the unmapped address b. The
;       stores write to b; the INT3 runs with RSP = b + 1000h
;   EVENT:FIXTURE:PF:OK:CASE=<PF|PF-NPF|BP-PF>:COUNT=<n>:RIP=<pushed>
;       :RSP=<pushed>:ERR=<error code>:CR2=<read by the handler>
;       n = 1, RIP = the case's site, ERR = 2; PF and PF-NPF: RSP = the end
;       of the case's trap page, CR2 = b; BP-PF: RSP = b + 1000h and
;       b + 1000h - 40 <= CR2 < b + 1000h (the interrupt frame)
;   EVENT:FIXTURE:PF:FAIL:CASE=<..>:...      the same fields, not as above
;   EVENT:FIXTURE:DELIVER:<OK|FAIL>:...:CASE=BP-PF    the #BP handler, as for
;       part 3: once, RIP = the INT3 + 1, on the repaired stack
;   EVENT:FIXTURE:SITES:RSM=<a>:RDPRU=<a>:MONITORX=<a>:MWAITX=<a>
;                                            addresses of the four
;   EVENT:FIXTURE:DELIVER:<OK|FAIL>:...:CASE=<RSM|RDPRU|MONITORX|MWAITX>
;       the #UD handler, as for part 3: once, RIP = the instruction
;   EVENT:FIXTURE:CPUID:<OK|FAIL>:EAX=<..>:EBX=<..>:ECX=<..>:EDX=<..>
;       the four registers after CPUID 20000000h; OK: all zero
;   EVENT:FIXTURE:EDX:<OK|FAIL>:EDX1=<..>:EDX81=<..>   EDX of the leaves 1
;       and 80000001h; OK: equal under 0183F3FFh
;   EVENT:FIXTURE:SITES:STEP-CPUID=<a>:STEP-RDTSC=<a>:SS-CPUID=<a>:STEP-IN=<a>
;                                            addresses of the four of part 8
;   EVENT:FIXTURE:DR6:...:CASE=<STEP-CPUID|STEP-RDTSC|STEP-IN>  as for STEP
;   EVENT:FIXTURE:DELIVER:...:CASE=<STEP-CPUID|STEP-RDTSC|STEP-IN>  as for
;       STEP: once, RIP = the byte after the instruction
;   EVENT:FIXTURE:SSCPUID:<OK|FAIL>:EAX=<..>:EBX=<..>:ECX=<..>:EDX=<..>
;       OK: the largest standard function (the machine's, 6 or more),
;       68747541h, 444D4163h and 69746E65h
;   EVENT:FIXTURE:SITES:MSR-ADDR=<a>:MSR-PAT=<a>     addresses of the two WRMSR
;                                            of part 9 that must fault
;   EVENT:FIXTURE:MSR:<OK|FAIL>:CASE=<MSR-ADDR|MSR-PAT>:ERR=<error code>
;       :OLD=<value before the refused write>:READ=<value after it>
;       OK: ERR = 0 and READ = OLD. ERR is all ones when no #GP came
;   EVENT:FIXTURE:DELIVER:...:CASE=<MSR-ADDR|MSR-PAT>  the #GP handler, as for
;       part 3: once, RIP = the WRMSR
;   EVENT:FIXTURE:MSR:<OK|FAIL>:CASE=MSR-SFMASK:WROTE=<..>:READ=<..>
;       OK: READ = bits 31:0 of WROTE
;   EVENT:FIXTURE:SITES:DR-COMPAT=<a>        address of the MOV to DR6; the
;                                            MOV to DR7 follows it
;   EVENT:FIXTURE:DR:<OK|GP|FAIL>:CASE=<DR-COMPAT|DR-COMPAT-HIGH>:DR6=<..>
;       :DR7=<..>:RAX=<..>:RCX=<..>:GPS=<entries of the #GP handler>
;       DR6 and DR7 as read back; OK: FFFF4FF0h and F0400h. RAX and RCX, the
;       sources, as they are after the return to 64-bit code, see part 10.
;       GP: DR-COMPAT-HIGH only, see there
;   EVENT:FIXTURE:SITES:RF-GP=<a>:RF-MSR=<a>:RF-IN=<a>:RF-PF=<a>
;                                            addresses of the four of part 11
;   EVENT:FIXTURE:RF:CONTROL:IMAGE=<RFLAGS pushed by an INT 41h that starts
;       with RF set>
;   EVENT:FIXTURE:RF:<OK|FAIL>:CASE=<RF-GP|RF-MSR|RF-IN|RF-PF>:START=<RFLAGS
;       the instruction was started with, as in the frame of the IRETQ>
;       :AFTER=<RFLAGS pushed by the INT 41h after it>:FAULTS=<entries of the
;       fault handler>:VALUE=<..>:WANT=<..>
;       OK: bit 16 of AFTER clear, VALUE = WANT, FAULTS = 1 for RF-GP and
;       RF-PF and 0 for the others. VALUE is FS.base; APIC_BASE; the two
;       bytes read, the first in bits 7:0; the version register. AFTER is all
;       ones when the INT 41h did not run
;   EVENT:FIXTURE:DELIVER:...:CASE=<RF-GP|RF-MSR|RF-IN|RF-PF>   the handler of
;       that INT 41h, as for part 3: once, RIP = the byte after the INT
;   EVENT:FIXTURE:REG:<OK|RAN|FAIL>:CASE=<case of part 12>:COUNT=<entries of the
;       two handlers>:VEC=<vector>:ERR=<error code>:RIP=<pushed>:SITE=<RIP it
;       must be>:CS=<pushed>:FLAGS=<pushed>:RSP=<pushed>:SS=<pushed>:VALUE=<..>
;       :WANT=<..>
;       OK for a #GP: 1, 0Dh, 0, SITE, 8 or 23h (CPL 3), EF_REG_START with or
;       without RF, the end of the last trap page, 10h or 1Bh. For a #UD the
;       same with VEC = 6 and ERR all ones: it has no error code. TSC-CPL3 and
;       PCE-ON end in the #UD of their stub's UD2, SVM-CPL3 in the one of its
;       instruction. Without a fault COUNT, VEC, RIP, SITE, CS, FLAGS, RSP and
;       SS are 0 and ERR is all ones. VALUE must be WANT: the register read
;       back; what RDPMC returned; what EDX:EAX held before a refused RDTSC or
;       RDPMC; RAX for CLGI and the three TLB instructions. For a TSC reading
;       WANT is VALUE itself, or one more than the reading before it when VALUE
;       is not above that.
;       RAN: INVLPGB, INVPCID or TLBSYNC with COUNT = 0 and VALUE = WANT; SITE
;       is the instruction
;   EVENT:FIXTURE:PASS                       every part passed
;   EVENT:FIXTURE:PASS[:GP=<cases that are GP>][:RAN=<cases that are RAN>]
;       in place of it when no part failed and a case has one of these verdicts;
;       a count of 0 is left out
;   EVENT:FIXTURE:FAIL:<APICBASE|SOFT|BP|UD|TIMER|ICEBP|ICEBP-NPF|STEP|TPR
;       |TPR-NPF|PF|PF-NPF|BP-PF|RSM|RDPRU|MONITORX|MWAITX|CPUID|EDX
;       |STEP-CPUID|STEP-RDTSC|SS-CPUID|STEP-IN|MSR-ADDR|MSR-SFMASK|MSR-PAT
;       |DR-COMPAT|DR-COMPAT-HIGH|RF-GP|RF-MSR|RF-IN|RF-PF
;       |a case of part 12> one line per
;       failed part
;   EVENT:FIXTURE:FAIL:ENTRY                 unknown mode or too few trap pages
;   EVENT:FIXTURE:FAIL:TRAP:S0=<[RSP]>:S1=<[RSP+8]>:S2=<[RSP+10h]>
;       a vector without a case; S0 is the error code or the RIP
;   EVENT:FIXTURE:NEGATIVE:APICBASE:CLEAR-ENABLE     mode 2, before the WRMSR
;   EVENT:FIXTURE:FAIL:NEGATIVE              mode 2: the WRMSR was accepted

EF_VEC_DB     EQU 1
EF_VEC_GP     EQU 13
EF_VEC_PF     EQU 14
EF_GATE_IST1  EQU 100h         ; added to a gate's vector: IST 1 (event_fixture.h)
EF_VEC_BP     EQU 3
EF_VEC_UD     EQU 6
EF_VEC_SOFT   EQU 41h
EF_VEC_TIMER  EQU 42h
EF_TRAP_PAGES EQU 12           ; one per case of parts 2 to 6
;; The TSS page: the page before EfStart. The blob keeps the record of its
;; #PF handler, two words of part 9, the GDT of part 10, the record of part 11
;; and the data of part 12 in the unused part of that page.
EF_TSS_OFFSET EQU -1000h
EF_TSS_IST1   EQU 24h          ; IST 1 pointer in the 64-bit TSS (12.2.5)
EF_PF_AREA    EQU 80h          ; record: quadwords at the offsets below
EF_PF_ARMED   EQU 0            ; 1 while a case expects a #PF, 2 for RF-PF
EF_PF_COUNT   EQU 8            ; handler entries
EF_PF_RIP     EQU 10h          ; pushed RIP
EF_PF_RSP     EQU 18h          ; pushed RSP
EF_PF_ERR     EQU 20h          ; pushed error code
EF_PF_CR2     EQU 28h          ; CR2 as the handler read it
EF_GP_ARMED   EQU 0B0h         ; 1 while a case of part 9 expects a #GP, 2 for RF-GP, 3 in part 10
EF_MSR_FIRST  EQU 0B8h         ; FS.base as part 9 found it
EF_MSR_PAT    EQU 277h
EF_MSR_SFMASK EQU 0C0000084h
EF_MSR_FS_BASE EQU 0C0000100h
EF_FS_LEGAL   EQU 0000123456789000h
EF_FS_BAD     EQU 0000800000000000h    ; bit 47 set, bits 63:48 clear
EF_SFMASK_WRITE EQU 0FFFFFFFF00047700h
EF_PAT_UNDEFINED EQU 0200000000000000h ; type 02h in PA7
EF_GDT        EQU 0C0h         ; null, 08h and 10h as entered with, 18h
EF_GDTR_FIRST EQU 0E0h         ; GDTR as entered with: limit, then base
EF_GDTR_OWN   EQU 0F0h         ; GDTR for EF_GDT
EF_SEL_CODE64 EQU 08h
EF_SEL_CODE32 EQU 18h
EF_CODE32     EQU 00CF9B000000FFFFh    ; flat, D, P, DPL 0, execute/read, accessed
EF_DR6_KEPT   EQU 0FFFF4FF0h   ; the reset value with BS set (13.1.1.3)
EF_DR7_KEPT   EQU 0F0400h      ; R/W0 and LEN0 set, no enable bit (13.1.1.4)
EF_DR_UPPER   EQU 0FFFFFFFF00000000h
EF_RF_START   EQU 100h         ; RFLAGS image the instruction is started with
EF_RF_AFTER   EQU 108h         ; RFLAGS image of the last INT 41h or INT3
EF_RF_FAULTS  EQU 110h         ; entries of the #GP or #PF handler
EF_DR_GP      EQU 118h         ; cases of part 10 with the verdict GP; 0 at entry
EF_FAIL_FIRST EQU 120h         ; part 12: the mask of parts 1 to 11
EF_REG_ARMED  EQU 128h         ; 1 while a case of part 12 runs
EF_REG_COUNT  EQU 130h         ; what its handlers saw (ef_reg_fault)
EF_REG_VEC    EQU 138h
EF_REG_ERR    EQU 140h
EF_REG_RIP    EQU 148h
EF_REG_CS     EQU 150h
EF_REG_RSP    EQU 158h
EF_REG_WANT_VEC EQU 160h       ; what the case expects (ef_reg_report)
EF_REG_WANT_CS EQU 168h
EF_REG_TSC    EQU 170h         ; the last TSC reading, at first one from the start of part 12
EF_REG_CR4    EQU 178h         ; CR4 and PerfCtr0 as part 12 found them
EF_REG_PMC    EQU 180h
EF_REG_RAN    EQU 188h         ; cases with the verdict RAN; 0 at entry
EF_REG_ZERO   EQU 190h         ; 16 bytes never written: INVPCID's descriptor
EF_GDT_USER   EQU 1A0h         ; null, 08h and 10h as entered with, 18h, 20h
EF_GDTR_USER  EQU 1D0h
EF_GDTR_KEPT  EQU 1E0h
EF_REG_FLAGS  EQU 1F0h         ; also of ef_reg_fault: the pushed RFLAGS and SS
EF_REG_SS     EQU 1F8h
EF_REG_START  EQU 93h          ; RFLAGS a case starts with: CF, AF, SF and bit 1
EF_TSS_RSP0   EQU 4            ; stack pointer for CPL 0 in the TSS (Figure 12-8, p. 842)
EF_SEL_USER_DATA EQU 1Bh       ; 18h with RPL 3
EF_SEL_USER_CODE EQU 23h       ; 20h with RPL 3
EF_USER_DATA  EQU 00CFF3000000FFFFh    ; flat, P, DPL 3, read/write, accessed
EF_USER_CODE  EQU 0020FB0000000000h    ; L, P, DPL 3, execute/read, accessed
EF_MSR_EFER   EQU 0C0000080h
EF_MSR_PERFCTR0 EQU 0C0010004h
EF_EFER_SCE   EQU 1
EF_EFER_SVME  EQU 1000h
EF_EFER_LEGAL EQU 801h         ; SCE and NXE: LME and LMA cannot change here
EF_CR4_TSD    EQU 4
EF_CR4_PAE    EQU 20h
EF_CR4_PCE    EQU 100h
EF_CR4_SMEP   EQU 100000h
EF_CR4_LEGAL  EQU 7DCh         ; TSD, DE, PSE, MCE, PGE, PCE, OSFXSR, OSXMMEXCPT
EF_APIC_EXTD  EQU 400h
EF_PMC_VALUE  EQU 0000123456789ABCh    ; written to PerfCtr0
EF_KEPT_EAX   EQU 5A5AA5A5h    ; EDX:EAX before an instruction that must fault
EF_KEPT_EDX   EQU 0A5A55A5Ah
EF_KEPT       EQU 0A5A55A5A5A5AA5A5h
EF_RF         EQU 10000h
EF_SEL_DATA   EQU 10h
EF_RF_FS_EDX  EQU 8000h        ; not canonical; the handler clears EDX
EF_RF_FS_EAX  EQU 56789000h
EF_APIC_VERSION EQU 30h
EF_FWCFG_SELECT EQU 510h
EF_FWCFG_DATA EQU 511h
EF_FWCFG_QE   EQU 4551h        ; first two bytes of item 0, "QEMU"
EF_TIMER_NS   EQU 2000000      ; one-shot count; the board's virtual APIC bus
                               ; ticks once per nanosecond at divide-by-1
;; What is left of the 2 MiB block for the blob: the block less the pages
;; before it, which are the 7 of event_fixture.h up to the boot stack
;; (EF_P_TRAP), the trap pages and the TSS page. EfBlobMax hands the value
;; to the host test, which compares it with event_fixture.h.
EF_BLOB_MAX   EQU 200000h - (7 + EF_TRAP_PAGES + 1) * 1000h
EF_TPR_CLASS  EQU EF_VEC_TIMER SHR 4   ; CR8 value that masks the timer vector
EF_TPR_SUB    EQU 5            ; a nonzero TPR[3:0] for the xAPIC store
EF_LEAF_OUTSIDE EQU 20000000h  ; a CPUID leaf outside the board's policy ranges
EF_EDX_SHARED EQU 0183F3FFh    ; flags Fn0000_0001_EDX and Fn8000_0001_EDX share
EF_TPR_POLLS  EQU 100000h      ; IRR reads before part 5 gives up waiting for
                               ; the timer; each read is one exit, at which
                               ; the board samples its clock

EF_FAIL_APICBASE EQU 1
EF_FAIL_SOFT     EQU 2
EF_FAIL_BP       EQU 4
EF_FAIL_UD       EQU 8
EF_FAIL_TIMER    EQU 16
EF_FAIL_ICEBP    EQU 32
EF_FAIL_ICEBP_NPF EQU 64
EF_FAIL_STEP     EQU 128
EF_FAIL_TPR      EQU 256
EF_FAIL_TPR_NPF  EQU 512
EF_FAIL_PF       EQU 1024
EF_FAIL_PF_NPF   EQU 2048
EF_FAIL_BP_PF    EQU 4096
EF_FAIL_RSM      EQU 2000h
EF_FAIL_RDPRU    EQU 4000h
EF_FAIL_MONITORX EQU 8000h
EF_FAIL_MWAITX   EQU 10000h
EF_FAIL_CPUID    EQU 20000h
EF_FAIL_STEP_CPUID EQU 40000h
EF_FAIL_STEP_RDTSC EQU 80000h
EF_FAIL_SS_CPUID EQU 100000h
EF_FAIL_STEP_IN  EQU 200000h
EF_FAIL_EDX      EQU 400000h
EF_FAIL_MSR_ADDR EQU 800000h
EF_FAIL_MSR_SFMASK EQU 1000000h
EF_FAIL_MSR_PAT  EQU 2000000h
EF_FAIL_DR_COMPAT EQU 4000000h
EF_FAIL_RF_GP    EQU 8000000h
EF_FAIL_RF_MSR   EQU 10000000h
EF_FAIL_RF_IN    EQU 20000000h
EF_FAIL_RF_PF    EQU 40000000h
EF_FAIL_DR_HIGH  EQU 80000000h
;; Part 12 has its own mask.
EF_FAIL2_EFER_SVME EQU 1
EF_FAIL2_EFER_SCE  EQU 2
EF_FAIL2_CR4_SMEP  EQU 4
EF_FAIL2_CR4_PAE   EQU 8
EF_FAIL2_CR4_TSD   EQU 10h
EF_FAIL2_TSD_CPL0  EQU 20h
EF_FAIL2_TSD_CPL3  EQU 40h
EF_FAIL2_TSD_OFF   EQU 80h
EF_FAIL2_TSC_CPL3  EQU 100h
EF_FAIL2_APIC_EXTD EQU 200h
EF_FAIL2_RDPMC_0   EQU 400h
EF_FAIL2_RDPMC_4   EQU 800h
EF_FAIL2_PCE_OFF   EQU 1000h
EF_FAIL2_CR4_PCE   EQU 2000h
EF_FAIL2_PCE_ON    EQU 4000h
EF_FAIL2_INVLPGB   EQU 8000h
EF_FAIL2_INVPCID   EQU 10000h
EF_FAIL2_TLBSYNC   EQU 20000h
EF_FAIL2_SVM_CPL3  EQU 40000h
EF_FAIL2_TLB       EQU EF_FAIL2_INVLPGB OR EF_FAIL2_INVPCID OR EF_FAIL2_TLBSYNC ; may be RAN

ef_text MACRO name, string     ;; name = text, name_len = its length
name db string
name&_len EQU $ - name
ENDM

ef_say MACRO name              ;; clobbers RAX, RCX, RDX, RSI
    lea rsi, name
    mov ecx, name&_len
    call ef_print
ENDM

ef_apic MACRO register, value  ;; 32-bit store to an xAPIC register
    mov edx, register
    mov eax, value
    call ef_apic_write
ENDM

;; Clear the handler record, then use the end of the current trap page as
;; the stack. Without ef_arm before it the page has never been executed and
;; is writable: the delivery that follows takes no exit.
ef_stack MACRO
    xor r14d, r14d
    xor r13d, r13d
    xor r12d, r12d
    lea rsp, [r10+1000h]
ENDM

;; Make the current trap page read+execute and not writable in the nested
;; table by executing its RET, then ef_stack. The CALL is the last push
;; before the event and it lands on the boot stack.
ef_arm MACRO
    call r10
    ef_stack
ENDM

;; Set RFLAGS.TF with POPF on the current trap page: the #DB follows the
;; instruction after this macro. ef_stack has set RSP and cleared the record.
ef_set_tf MACRO
    pushfq
    or qword ptr [rsp], 100h
    popfq
ENDM

;; Back on the boot stack: print the verdict of one case and move `step`
;; bytes on, by default to the next trap page. want_rip is the RIP the CPU
;; must have pushed. routine is ef_report for a delivery that was interrupted
;; and ef_report_plain for one that was not; they differ in the wording of
;; the line only.
ef_verdict MACRO name, want_rip, fail_bit, routine:=<ef_report>, step:=<1000h>
    mov rsp, r15
    lea r9, want_rip
    lea r11, name
    mov r8d, name&_len
    mov edi, fail_bit
    call routine
    add r10, step
ENDM

;; Before a #DB: RDI = DR6 now, R9 = 0 (no handler has read it yet).
ef_dr6_before MACRO
    mov rax, dr6
    mov rdi, rax
    xor r9d, r9d
ENDM

;; After a #DB, back on the boot stack: print the DR6 line of the case.
ef_dr6_after MACRO name, fail_bit
    mov rsp, r15
    lea r11, name
    mov r8d, name&_len
    mov ecx, fail_bit
    call ef_dr6
ENDM

;; Before a WRMSR of part 9 that must fault, with RAX = its value: split the
;; value into EDX:EAX, arm the #GP handler with `after` as the address to
;; continue at, set R9 to all ones (no handler has read an error code yet)
;; and take the current trap page as the stack. ECX is the caller's.
ef_gp_case MACRO after
    lea rsi, after
    mov rdx, rax
    shr rdx, 32
    mov r9, -1
    mov qword ptr [EfStart + EF_TSS_OFFSET + EF_GP_ARMED], 1
    ef_stack
ENDM

;; After it: back on the boot stack, read the MSR in ECX and print the MSR
;; line of the case. RDI = the value it must still hold.
ef_gp_after MACRO name, fail_bit
    mov rsp, r15
    mov qword ptr [EfStart + EF_TSS_OFFSET + EF_GP_ARMED], 0
    call ef_rdmsr
    lea r11, name
    mov r8d, name&_len
    mov ecx, fail_bit
    call ef_msr
ENDM

;; Part 11: clear its record and the handler record and take the current trap
;; page as the stack. Changes R12, R13 and R14 only.
ef_rf_case MACRO
    mov qword ptr [EfStart + EF_TSS_OFFSET + EF_RF_START], 0
    mov qword ptr [EfStart + EF_TSS_OFFSET + EF_RF_AFTER], -1
    mov qword ptr [EfStart + EF_TSS_OFFSET + EF_RF_FAULTS], 0
    ef_stack
ENDM

;; After ef_rf_case: go to `site` with RFLAGS.RF set and RSP = the end of the
;; trap page, by an IRETQ whose frame lies below that end. Clobbers RAX.
ef_rf_iret MACRO site
    lea rax, [r10+1000h]
    push EF_SEL_DATA
    push rax
    pushfq
    or qword ptr [rsp], EF_RF
    mov rax, [rsp]
    mov qword ptr [EfStart + EF_TSS_OFFSET + EF_RF_START], rax
    push EF_SEL_CODE64
    lea rax, site
    push rax
    iretq
ENDM

;; After a case of part 11, on the boot stack, with RAX = its value and RDI =
;; the value it must have: print both lines of the case.
ef_rf_verdict MACRO name, want_rip, fail_bit, faults
    lea r11, name
    mov r8d, name&_len
    mov r9d, faults
    mov ecx, fail_bit
    call ef_rf
    ef_verdict name, want_rip, fail_bit, ef_report_plain, 0
ENDM

;; Part 12: start a case at CPL 0. Clear and arm the record, RSI = `after`,
;; where the handlers continue, RSP = the end of the current trap page, RFLAGS =
;; EF_REG_START. Changes no other register.
ef_reg_begin MACRO after
    call ef_reg_arm
    lea rsi, after
    lea rsp, [r10+1000h]
ENDM

;; Part 12: the same for a case at CPL 3, and go to `stub` with an IRETQ whose
;; frame lies on the boot stack. RAX, RCX and RDX are the stub's; changes R8.
ef_user_case MACRO stub, after
    call ef_reg_arm
    lea rsi, after
    push EF_SEL_USER_DATA
    lea r8, [r10+1000h]
    push r8
    push EF_REG_START           ;; RFLAGS: IF, TF and IOPL 0
    push EF_SEL_USER_CODE
    lea r8, stub
    push r8
    iretq
ENDM

;; After a case of part 12, on the boot stack, with RAX = the value it ended
;; with and RDI = the value it must be: print its line. vector and selector are
;; the fault it must have raised at `site`, vector 0 for none.
ef_reg_end MACRO name, site, fail_bit, vector, selector
    mov qword ptr [EfStart + EF_TSS_OFFSET + EF_REG_WANT_VEC], vector
    mov qword ptr [EfStart + EF_TSS_OFFSET + EF_REG_WANT_CS], selector
IF vector
    lea r9, site
ELSE
    xor r9d, r9d
ENDIF
    lea r11, name
    mov r8d, name&_len
    mov ecx, fail_bit
    call ef_reg_report
ENDM

;; Print a label and one 16-digit value. Clobbers RAX, RCX, RDX, RSI.
ef_field MACRO name, value
    ef_say name
    mov rax, value
    call ef_hex
ENDM

;; Part 5: print the OK or the FAIL head of a line. `bad` is the label the
;; checks before it jump to. Clobbers RAX, RCX, RDX, RSI; sets the fail bit.
ef_tpr_head MACRO bad, ok_text, fail_text
    LOCAL said
    ef_say ok_text
    jmp short said
bad:
    or ebp, EF_FAIL_TPR
    ef_say fail_text
said:
ENDM

;; Touch points (see "Size" at the top). ef_touches counts them; touch
;; point n is the label ef_touch_n at a RET.
ef_touches = 0
;; The blob being assembled: its first byte, and ef_touches when it began.
ef_touch_origin TEXTEQU <EfStart>
ef_touch_base = 0
ef_touch_define MACRO n
ef_touch_&n LABEL NEAR
ENDM
ef_touch_call MACRO n
    call ef_touch_&n
ENDM
;; Refuse to assemble when a page or more lies between here and touch point
;; n, or the blob's first byte when n is not a touch point of this blob.
ef_touch_span MACRO n
    IF n EQ ef_touch_base
        IF ($ - ef_touch_origin) GE 1000h
            .ERR <EVENT FIXTURE TOUCH GAP: 4096 or more bytes of code from the start of a blob to its first touch point>
        ENDIF
    ELSE
        IF ($ - ef_touch_&n) GE 1000h
            .ERR <EVENT FIXTURE TOUCH GAP: 4096 or more bytes of code after a touch point>
        ENDIF
    ENDIF
ENDM
;; A touch point between two routines, where nothing falls into it.
ef_touch_here MACRO
    ef_touch_span %ef_touches
    ef_touches = ef_touches + 1
    ef_touch_define %ef_touches
    ret
ENDM
;; A touch point in straight-line code, which jumps over it. Changes no
;; register and no flag.
ef_touch MACRO
    LOCAL over
    jmp short over
    ef_touch_here
over:
ENDM

;; Before a case of part 6, on the boot stack: arm the #PF handler with the
;; end of the current trap page as its IST 1 stack (ef_pf_setup), leave RSI
;; = skip, the number of bytes the handler adds to the pushed RIP (the
;; length of the faulting store, or 0 when the instruction has to run
;; again), and RAX = the unmapped address (ef_bad). The two calls are the
;; last pushes before the event and they land on the boot stack.
ef_pf_case MACRO skip
    call ef_pf_setup
    mov esi, skip
    call ef_bad
ENDM

;; After a case of part 6, on the boot stack, with RCX = the RSP the fault
;; must have pushed and RSI..RAX = the range CR2 must lie in (inclusive):
;; print the PF line of the case. want_rip is the faulting instruction.
ef_pf_verdict MACRO name, want_rip, fail_bit
    lea r9, want_rip
    mov edx, 2                  ;; not present, write, supervisor (8.4.2)
    lea r11, name
    mov r8d, name&_len
    mov edi, fail_bit
    call ef_pf_report
ENDM

;; The body of a blob's touch pass: a CALL to each of its touch points. The
;; routine that holds it is the last code of the blob and ends with RET.
ef_touch_calls MACRO
    ef_touch_span %ef_touches
    ef_touch_n = ef_touch_base
    REPEAT ef_touches - ef_touch_base
        ef_touch_n = ef_touch_n + 1
        ef_touch_call %ef_touch_n
    ENDM
ENDM

ef_fail_line MACRO fail_bit, name
    LOCAL passed
    test ebp, fail_bit
    jz short passed
    ef_say name
passed:
ENDM

.code
PUBLIC EfStart, EfEnd, EfGates, EfGatesEnd, EfBlobMax, EfCodeBytes, EfTssBack
PUBLIC EfApicStore, EfSoftSite, EfBpSite, EfUdSite, EfHltSite
PUBLIC EfIcebpSite, EfIcebpNpfSite, EfStepSite
PUBLIC EfApicLoad, EfTprSite, EfTprNpfSite
PUBLIC EfPfSite, EfPfNpfSite, EfBpPfSite
PUBLIC EfRsmSite, EfRdpruSite, EfMonitorxSite, EfMwaitxSite, EfCpuidSite
PUBLIC EfStepCpuidSite, EfStepRdtscSite, EfSsCpuidSite, EfStepInSite
PUBLIC EfMsrAddrSite, EfMsrPatSite, EfDrCompatSite
PUBLIC EfRfGpSite, EfRfMsrSite, EfRfInSite, EfRfPfSite
PUBLIC EfEferSvmeSite, EfCr4SmepSite, EfCr4PaeSite, EfApicExtdSite, EfRdpmcBadSite
PUBLIC EfUserTscSite, EfUserPmcSite, EfUserSvmSite, EfInvlpgbSite, EfInvpcidSite, EfTlbsyncSite

EfStart LABEL BYTE
    cld
    call ef_touch_all           ; every page with code, in the entry state
    mov r15, rsp
    mov r10, rsi
    xor ebp, ebp
    cmp ecx, 2
    je ef_negative
    cmp ecx, 1
    jne ef_bad_entry
    cmp edi, EF_TRAP_PAGES
    jb ef_bad_entry

    ef_say ef_t_sites
    lea rax, EfSoftSite
    call ef_hex
    ef_say ef_t_site_bp
    lea rax, EfBpSite
    call ef_hex
    ef_say ef_t_site_ud
    lea rax, EfUdSite
    call ef_hex
    ef_say ef_t_site_hlt
    lea rax, EfHltSite
    call ef_hex
    call ef_crlf

    ; ---- Part 1: APIC_BASE rewritten with the value read ----
    mov ecx, 1Bh
    rdmsr
    shl rdx, 32
    or rax, rdx
    mov r8, rax                 ; A: first read
    shr rdx, 32
    mov eax, eax
    mov ecx, 1Bh
    wrmsr                       ; the board accepts exactly its own value
    mov ecx, 1Bh
    rdmsr
    shl rdx, 32
    or rax, rdx
    mov r9, rax                 ; B: read after the write
    cmp r8, r9
    jne short ef_apicbase_fail
    ef_say ef_t_same_ok
    jmp short ef_apicbase_values
ef_apicbase_fail:
    or ebp, EF_FAIL_APICBASE
    ef_say ef_t_same_fail
ef_apicbase_values:
    mov rax, r8
    call ef_hex
    ef_say ef_t_b
    mov rax, r9
    call ef_hex
    call ef_crlf

    ; ---- Part 2, SOFT: software interrupt, EXITINTINFO type 4 ----
    ef_arm
EfSoftSite LABEL BYTE
    int EF_VEC_SOFT
ef_soft_after:
    ef_verdict ef_n_soft, ef_soft_after, EF_FAIL_SOFT

    ; ---- BP: INT3, not intercepted; the interrupted INT3 re-executes ----
    ef_arm
EfBpSite LABEL BYTE
    db 0CCh                     ; INT3, the single-byte form
ef_bp_after:
    ef_verdict ef_n_bp, ef_bp_after, EF_FAIL_BP

    ; ---- UD: UD2, intercepted #UD injected at the same rIP ----
    lea rsi, ef_ud_after        ; where EfUd returns to
    ef_arm
EfUdSite LABEL BYTE
    ud2
ef_ud_after:
    ef_verdict ef_n_ud, EfUdSite, EF_FAIL_UD

    ; ---- TIMER: external interrupt from the board's xAPIC, type 0 ----
    ef_apic 0F0h, 1FFh          ; SVR: software enable, spurious vector FFh
    ef_apic 3E0h, 0Bh           ; divide configuration: by 1
    ; A periodic count runs, masked, when the mode changes below, as when
    ; Windows arms its clock in the other mode (section 16.4.1, p. 1130;
    ; trial 378). A board that refuses it stops at the next 320h.
    ef_apic 320h, 30000h OR EF_VEC_TIMER
    ef_apic 380h, 0FFFFFFFFh
    ef_apic 320h, EF_VEC_TIMER  ; LVT timer: one-shot, not masked
    ef_apic 380h, EF_TIMER_NS   ; initial count: starts the one-shot; IF = 0
    ef_arm
    sti                         ; shadow: nothing is taken before the HLT
EfHltSite LABEL BYTE
    hlt                         ; intercepted; the board waits for the timer
ef_timer_after:
    cli
    ef_verdict ef_n_timer, ef_timer_after, EF_FAIL_TIMER
    ef_touch

    ; ---- Part 3: INT1 (ICEBP), not intercepted ----
    ef_say ef_t_sites_icebp
    lea rax, EfIcebpSite
    call ef_hex
    ef_say ef_t_site_icebp_npf
    lea rax, EfIcebpNpfSite
    call ef_hex
    call ef_crlf

    ; ICEBP: the stack is writable, the processor delivers #DB by itself
    ef_dr6_before
    ef_stack
EfIcebpSite LABEL BYTE
    db 0F1h                     ; INT1
ef_icebp_after:
    ef_dr6_after ef_n_icebp, EF_FAIL_ICEBP
    ef_verdict ef_n_icebp, ef_icebp_after, EF_FAIL_ICEBP, ef_report_plain

    ; ICEBP-NPF: the first push of that delivery takes a nested page fault
    ef_dr6_before
    ef_arm
EfIcebpNpfSite LABEL BYTE
    db 0F1h                     ; INT1
ef_icebp_npf_after:
    ef_dr6_after ef_n_icebp_npf, EF_FAIL_ICEBP_NPF
    ef_verdict ef_n_icebp_npf, ef_icebp_npf_after, EF_FAIL_ICEBP_NPF

    ; ---- Part 4, STEP: single-step trap, intercepted #DB injected once ----
    ef_say ef_t_sites_step
    lea rax, EfStepSite
    call ef_hex
    call ef_crlf
    ef_dr6_before
    bts rdi, 14                 ; the handler must read DR6 with BS set
    ef_stack                    ; never executed: writable, also for PUSHFQ
    pushfq
    or qword ptr [rsp], 100h    ; TF
    popfq                       ; the trap follows the next instruction
EfStepSite LABEL BYTE
    nop
ef_step_after:
    ef_dr6_after ef_n_step, EF_FAIL_STEP
    ef_verdict ef_n_step, ef_step_after, EF_FAIL_STEP, ef_report_plain
    ef_touch

    ; ---- Part 5, TPR: CR8 is V_TPR, and it masks a virtual interrupt ----
    ef_say ef_t_sites_tpr
    lea rax, EfTprSite
    call ef_hex
    ef_say ef_t_site_tpr_npf
    lea rax, EfTprNpfSite
    call ef_hex
    call ef_crlf
    ef_stack                    ; never executed: writable. The calls below
                                ; push on it and leave RSP where it is now.
    ; RAISE: no exit for either MOV; the xAPIC read is an emulated access
    mov eax, EF_TPR_CLASS
    mov cr8, rax
    mov rax, cr8
    mov r8, rax
    mov edx, 80h                ; xAPIC TPR
    call ef_apic_read
    mov r9, rax
    ; with a sub-class in the xAPIC TPR the same MOV is intercepted and
    ; has to clear it
    ef_apic 80h, (EF_TPR_CLASS SHL 4) OR EF_TPR_SUB
    mov eax, EF_TPR_CLASS
    mov cr8, rax
    mov edx, 80h
    call ef_apic_read
    mov r11, rax
    cmp r8, EF_TPR_CLASS
    jne short ef_tpr_raise_bad
    cmp r9, EF_TPR_CLASS SHL 4
    jne short ef_tpr_raise_bad
    cmp r11, EF_TPR_CLASS SHL 4
    jne short ef_tpr_raise_bad
    ef_tpr_head ef_tpr_raise_bad, ef_t_tpr_raise_ok, ef_t_tpr_raise_fail
    mov rax, r8
    call ef_hex
    ef_field ef_t_apic, r9
    ef_field ef_t_sub, r11
    call ef_crlf

    ; MASKED: from the STI in ef_tpr_wait on only CR8 holds the vector back
    ef_apic 320h, EF_VEC_TIMER  ; LVT timer: one-shot, not masked
    call ef_tpr_wait
    mov r8, rax
    mov edx, 120h               ; ISR, vectors 40h to 5Fh
    call ef_apic_read
    mov r9, rax
    mov edx, 0A0h               ; PPR
    call ef_apic_read
    mov r11, rax
    test r14d, r14d
    jnz short ef_tpr_masked_bad
    bt r8d, EF_VEC_TIMER AND 31
    jnc short ef_tpr_masked_bad
    test r9, r9
    jnz short ef_tpr_masked_bad
    cmp r11, EF_TPR_CLASS SHL 4
    jne short ef_tpr_masked_bad
    ef_tpr_head ef_tpr_masked_bad, ef_t_tpr_masked_ok, ef_t_tpr_masked_fail
    mov eax, r14d
    call ef_hex
    ef_field ef_t_irr, r8
    ef_field ef_t_isr, r9
    ef_field ef_t_ppr, r11
    call ef_crlf

    ; TPR: lowered with IF = 1; taken before the next instruction
    xor eax, eax
EfTprSite LABEL BYTE
    mov cr8, rax
ef_tpr_after:
    nop                         ; a vector taken late shows its RIP here
    nop
    cli
    ef_verdict ef_n_tpr, ef_tpr_after, EF_FAIL_TPR, ef_report_plain

    ; AFTER: accepted once, EOI sent, CR8 still what the guest wrote
    mov edx, 220h
    call ef_apic_read
    mov r8, rax
    mov edx, 120h
    call ef_apic_read
    mov r9, rax
    mov rax, cr8
    mov r11, rax
    cmp r14d, 1
    jne short ef_tpr_after_bad
    bt r8d, EF_VEC_TIMER AND 31
    jc short ef_tpr_after_bad
    test r9, r9
    jnz short ef_tpr_after_bad
    test r11, r11
    jnz short ef_tpr_after_bad
    ef_tpr_head ef_tpr_after_bad, ef_t_tpr_after_ok, ef_t_tpr_after_fail
    mov eax, r14d
    call ef_hex
    ef_field ef_t_irr, r8
    ef_field ef_t_isr, r9
    ef_field ef_t_cr8, r11
    call ef_crlf

    ; TPR-NPF: the trap page is armed first, with IF = 0 like every armed
    ; page. The wait runs on the boot stack; the page becomes the stack only
    ; for the MOV that lowers CR8, so the first push of the delivery is the
    ; write the nested table denies.
    call r10
    mov eax, EF_TPR_CLASS
    mov cr8, rax
    call ef_tpr_wait
    ef_stack
    xor eax, eax
EfTprNpfSite LABEL BYTE
    mov cr8, rax
ef_tpr_npf_after:
    nop
    nop
    cli
    ef_verdict ef_n_tpr_npf, ef_tpr_npf_after, EF_FAIL_TPR_NPF
    ef_touch

    ; ---- Part 6: page faults, not intercepted ----
    ef_say ef_t_sites_pf
    lea rax, EfPfSite
    call ef_hex
    ef_say ef_t_site_pf_npf
    lea rax, EfPfNpfSite
    call ef_hex
    ef_say ef_t_site_bp_pf
    lea rax, EfBpPfSite
    call ef_hex
    ef_say ef_t_site_bad
    call ef_bad
    call ef_hex
    call ef_crlf

    ; PF: the handler's stack is writable, the processor delivers by itself
    ef_pf_case 3
    ef_stack
EfPfSite LABEL BYTE
    mov byte ptr [rax], 0       ; C6 00 00: the three bytes EfPf skips
    mov rsp, r15
    lea rcx, [r10+1000h]
    call ef_bad
    mov rsi, rax
    ef_pf_verdict ef_n_pf, EfPfSite, EF_FAIL_PF
    add r10, 1000h

    ; PF-NPF: the first push of that delivery takes a nested page fault
    ef_pf_case 3
    ef_arm
EfPfNpfSite LABEL BYTE
    mov byte ptr [rax], 0
    mov rsp, r15
    lea rcx, [r10+1000h]
    call ef_bad
    mov rsi, rax
    ef_pf_verdict ef_n_pf_npf, EfPfNpfSite, EF_FAIL_PF_NPF
    add r10, 1000h

    ; BP-PF: the push of an INT3's own delivery takes a guest page fault
    ef_pf_case 0
    ef_stack
    lea rsp, [rax+1000h]        ; the end of an unmapped page
EfBpPfSite LABEL BYTE
    db 0CCh                     ; INT3
ef_bp_pf_after:
    mov rsp, r15
    call ef_bad
    lea rcx, [rax+1000h]        ; the RSP the #PF must have pushed
    lea rsi, [rcx-40]           ; CR2: inside the frame of the #BP
    lea rax, [rcx-1]
    ef_pf_verdict ef_n_bp_pf, EfBpPfSite, EF_FAIL_BP_PF
    ef_verdict ef_n_bp_pf, ef_bp_pf_after, EF_FAIL_BP_PF, ef_report_plain
    ef_touch

    ; ---- Part 7: instructions and a CPUID leaf the CPU does not offer ----
    ef_say ef_t_sites_rsm
    lea rax, EfRsmSite
    call ef_hex
    ef_say ef_t_site_rdpru
    lea rax, EfRdpruSite
    call ef_hex
    ef_say ef_t_site_monitorx
    lea rax, EfMonitorxSite
    call ef_hex
    ef_say ef_t_site_mwaitx
    lea rax, EfMwaitxSite
    call ef_hex
    call ef_crlf
    ; All four use the last trap page as their stack: BP-PF left it writable
    ; and never executed, and no exit belongs to these deliveries.
    sub r10, 1000h

    lea rsi, ef_rsm_after
    ef_stack
EfRsmSite LABEL BYTE
    db 0Fh, 0AAh                ; RSM
ef_rsm_after:
    ef_verdict ef_n_rsm, EfRsmSite, EF_FAIL_RSM, ef_report_plain, 0

    xor ecx, ecx                ; MPERF
    lea rsi, ef_rdpru_after
    ef_stack
EfRdpruSite LABEL BYTE
    db 0Fh, 01h, 0FDh           ; RDPRU
ef_rdpru_after:
    ef_verdict ef_n_rdpru, EfRdpruSite, EF_FAIL_RDPRU, ef_report_plain, 0

    mov rax, r10                ; a mapped address
    xor ecx, ecx                ; no extensions
    xor edx, edx                ; no hints
    lea rsi, ef_monitorx_after
    ef_stack
EfMonitorxSite LABEL BYTE
    db 0Fh, 01h, 0FAh           ; MONITORX
ef_monitorx_after:
    ef_verdict ef_n_monitorx, EfMonitorxSite, EF_FAIL_MONITORX, ef_report_plain, 0

    xor eax, eax                ; no hints
    xor ecx, ecx                ; no extensions, no timer
    lea rsi, ef_mwaitx_after
    ef_stack
EfMwaitxSite LABEL BYTE
    db 0Fh, 01h, 0FBh           ; MWAITX
ef_mwaitx_after:
    ef_verdict ef_n_mwaitx, EfMwaitxSite, EF_FAIL_MWAITX, ef_report_plain, 0

    ; CPUID: all ones first, so a register the board does not write shows
    mov r12, rbx                ; xAPIC base
    mov eax, EF_LEAF_OUTSIDE
    mov rbx, -1
    mov rcx, rbx
    mov rdx, rbx
EfCpuidSite LABEL BYTE
    cpuid
    mov r8, rax
    mov r9, rbx
    mov r11, rcx
    mov r13, rdx
    mov rbx, r12
    or rax, r9
    or rax, r11
    or rax, r13
    jnz short ef_cpuid_bad
    ef_say ef_t_cpuid_ok
    jmp short ef_cpuid_values
ef_cpuid_bad:
    or ebp, EF_FAIL_CPUID
    ef_say ef_t_cpuid_fail
ef_cpuid_values:
    mov rax, r8
    call ef_hex
    ef_field ef_t_ebx, r9
    ef_field ef_t_ecx, r11
    ef_field ef_t_edx, r13
    call ef_crlf

    ; EDX: the shared flags of the basic and the extended word agree
    mov r12, rbx                ; xAPIC base
    mov eax, 1
    cpuid
    mov r8d, edx
    mov eax, 80000001h
    cpuid
    mov r9d, edx
    mov rbx, r12
    mov eax, r8d
    xor eax, r9d
    test eax, EF_EDX_SHARED
    jnz short ef_edx_bad
    ef_say ef_t_edx_ok
    jmp short ef_edx_values
ef_edx_bad:
    or ebp, EF_FAIL_EDX
    ef_say ef_t_edx_fail
ef_edx_values:
    mov rax, r8
    call ef_hex
    ef_field ef_t_edx81, r9
    call ef_crlf
    ef_touch

    ; ---- Part 8: completed instructions under TF and in a shadow ----
    ef_say ef_t_sites_step_cpuid
    lea rax, EfStepCpuidSite
    call ef_hex
    ef_say ef_t_site_step_rdtsc
    lea rax, EfStepRdtscSite
    call ef_hex
    ef_say ef_t_site_ss_cpuid
    lea rax, EfSsCpuidSite
    call ef_hex
    ef_say ef_t_site_step_in
    lea rax, EfStepInSite
    call ef_hex
    call ef_crlf

    ; STEP-CPUID. R8 keeps the xAPIC base across CPUID; the handler leaves it.
    mov r8, rbx
    ef_dr6_before
    bts rdi, 14
    ef_stack
    xor eax, eax                ; leaf 0
    ef_set_tf
EfStepCpuidSite LABEL BYTE
    cpuid
ef_step_cpuid_after:
    nop
    mov rbx, r8
    ef_dr6_after ef_n_step_cpuid, EF_FAIL_STEP_CPUID
    ef_verdict ef_n_step_cpuid, ef_step_cpuid_after, EF_FAIL_STEP_CPUID, ef_report_plain, 0

    ; STEP-RDTSC
    ef_dr6_before
    bts rdi, 14
    ef_stack
    ef_set_tf
EfStepRdtscSite LABEL BYTE
    rdtsc
ef_step_rdtsc_after:
    nop
    ef_dr6_after ef_n_step_rdtsc, EF_FAIL_STEP_RDTSC
    ef_verdict ef_n_step_rdtsc, ef_step_rdtsc_after, EF_FAIL_STEP_RDTSC, ef_report_plain, 0

    ; SS-CPUID: no #DB, so R12 keeps the xAPIC base. RDI = the largest
    ; standard function as read outside the shadow: it is the machine's, and
    ; the board never shows less than 6.
    mov r12, rbx
    xor eax, eax
    cpuid
    mov edi, eax
    mov cx, ss
    xor eax, eax                ; leaf 0
    mov ss, cx                  ; shadow: covers exactly the CPUID
EfSsCpuidSite LABEL BYTE
    cpuid
    mov r8, rax
    mov r9, rbx
    mov r11, rcx
    mov r13, rdx
    mov rbx, r12
    cmp r8, rdi
    jne short ef_ss_cpuid_bad
    cmp r8, 6
    jb short ef_ss_cpuid_bad
    cmp r9, 68747541h           ; "Auth"
    jne short ef_ss_cpuid_bad
    cmp r11, 444D4163h          ; "cAMD"
    jne short ef_ss_cpuid_bad
    cmp r13, 69746E65h          ; "enti"
    jne short ef_ss_cpuid_bad
    ef_say ef_t_ss_cpuid_ok
    jmp short ef_ss_cpuid_values
ef_ss_cpuid_bad:
    or ebp, EF_FAIL_SS_CPUID
    ef_say ef_t_ss_cpuid_fail
ef_ss_cpuid_values:
    mov rax, r8
    call ef_hex
    ef_field ef_t_ebx, r9
    ef_field ef_t_ecx, r11
    ef_field ef_t_edx, r13
    call ef_crlf

    ; STEP-IN
    ef_dr6_before
    bts rdi, 14
    ef_stack
    mov edx, 3FDh               ; COM1 line status register
    ef_set_tf
EfStepInSite LABEL BYTE
    in al, dx
ef_step_in_after:
    nop
    ef_dr6_after ef_n_step_in, EF_FAIL_STEP_IN
    ef_verdict ef_n_step_in, ef_step_in_after, EF_FAIL_STEP_IN, ef_report_plain, 0
    ef_touch

    ; ---- Part 9: MSR values the processor does not take as they are ----
    ef_say ef_t_sites_msr_addr
    lea rax, EfMsrAddrSite
    call ef_hex
    ef_say ef_t_site_msr_pat
    lea rax, EfMsrPatSite
    call ef_hex
    call ef_crlf

    ; MSR-ADDR: a canonical FS.base first, so that the value that has to
    ; survive is neither zero nor what the board started with
    mov ecx, EF_MSR_FS_BASE
    call ef_rdmsr
    mov qword ptr [EfStart + EF_TSS_OFFSET + EF_MSR_FIRST], rax
    mov rax, EF_FS_LEGAL
    call ef_wrmsr
    mov rdi, rax
    mov rax, EF_FS_BAD
    ef_gp_case ef_msr_addr_after
EfMsrAddrSite LABEL BYTE
    wrmsr
ef_msr_addr_after:
    ef_gp_after ef_n_msr_addr, EF_FAIL_MSR_ADDR
    mov ecx, EF_MSR_FS_BASE
    mov rax, qword ptr [EfStart + EF_TSS_OFFSET + EF_MSR_FIRST]
    call ef_wrmsr
    ef_verdict ef_n_msr_addr, EfMsrAddrSite, EF_FAIL_MSR_ADDR, ef_report_plain, 0

    ; MSR-SFMASK: no exception; the handler is not armed for one
    mov ecx, EF_MSR_SFMASK
    call ef_rdmsr
    mov rdi, rax                ; the first value
    mov rax, EF_SFMASK_WRITE
    call ef_wrmsr
    mov r9, rax
    call ef_rdmsr
    mov r8, rax
    mov rax, rdi
    call ef_wrmsr
    mov eax, r9d                ; bits 63:32 clear
    cmp r8, rax
    jne short ef_msr_sfmask_bad
    ef_say ef_t_msr_ok
    jmp short ef_msr_sfmask_values
ef_msr_sfmask_bad:
    or ebp, EF_FAIL_MSR_SFMASK
    ef_say ef_t_msr_fail
ef_msr_sfmask_values:
    ef_say ef_n_msr_sfmask
    ef_field ef_t_wrote, r9
    ef_field ef_t_read, r8
    call ef_crlf

    ; MSR-PAT: the last, see part 9 at the top
    mov ecx, EF_MSR_PAT
    call ef_rdmsr
    mov rdi, rax                ; the first value, which must survive
    shl rax, 8
    shr rax, 8                  ; PA7 out
    mov rdx, EF_PAT_UNDEFINED
    or rax, rdx
    ef_gp_case ef_msr_pat_after
EfMsrPatSite LABEL BYTE
    wrmsr
ef_msr_pat_after:
    ef_gp_after ef_n_msr_pat, EF_FAIL_MSR_PAT
    mov ecx, EF_MSR_PAT
    mov rax, rdi
    call ef_wrmsr
    ef_verdict ef_n_msr_pat, EfMsrPatSite, EF_FAIL_MSR_PAT, ef_report_plain, 0
    ef_touch

    ; ---- Part 10: DR6 and DR7 written in compatibility mode ----
    ef_say ef_t_sites_dr_compat
    lea rax, EfDrCompatSite
    call ef_hex
    call ef_crlf
    xor edx, edx
    call ef_dr_compat
    mov rdx, EF_DR_UPPER
    call ef_dr_compat
    jmp ef_dr_compat_done

; One case of part 10. In: RDX = bits 63:32 of both sources, 0 for DR-COMPAT
; and ones for DR-COMPAT-HIGH. Prints its line; EBP |= its fail bit. Keeps RBX,
; R10 and R15.
ef_dr_compat:
    ; Everything that has to survive goes on the boot stack: the change of
    ; mode does not preserve the upper half of any GPR.
    push rdx
    push rbx
    push rbp
    push r10
    push r15
    mov rax, dr6
    push rax
    mov rax, dr7
    push rax
    lea rbx, [EfStart + EF_TSS_OFFSET]
    sgdt fword ptr [rbx+EF_GDTR_FIRST]
    mov rdx, qword ptr [rbx+EF_GDTR_FIRST+2]
    xor eax, eax
    mov [rbx+EF_GDT], rax
    mov rax, [rdx+8]
    mov [rbx+EF_GDT+8], rax
    mov rax, [rdx+10h]
    mov [rbx+EF_GDT+10h], rax
    mov rax, EF_CODE32
    mov [rbx+EF_GDT+EF_SEL_CODE32], rax
    mov word ptr [rbx+EF_GDTR_OWN], EF_SEL_CODE32 + 7
    lea rax, [rbx+EF_GDT]
    mov qword ptr [rbx+EF_GDTR_OWN+2], rax
    lgdt fword ptr [rbx+EF_GDTR_OWN]
    mov qword ptr [rbx+EF_GP_ARMED], 3
    xor r14d, r14d
    mov r8, [rsp+30h]           ; RDX as pushed first
    mov edx, EF_SEL_CODE64      ; frame of the 32-bit far RET: EIP, then CS
    shl rdx, 32
    lea rax, ef_dr_compat_back
    or rax, rdx
    push rax
    push EF_SEL_CODE32          ; frame of the 64-bit far RET: RIP, then CS
    lea rax, EfDrCompatSite
    push rax
    mov eax, EF_DR6_KEPT        ; zero-extended
    or rax, r8
    mov ecx, EF_DR7_KEPT
    or rcx, r8
    db 48h, 0CBh                ; RETF, 64-bit operand size
    ; 32-bit code up to the RETF. It must write no register.
EfDrCompatSite LABEL BYTE
    db 0Fh, 23h, 0F0h           ; MOV DR6,EAX
    db 0Fh, 23h, 0F9h           ; MOV DR7,ECX
    db 0CBh                     ; RETF, 32-bit operand size
ef_dr_compat_back:
    mov esp, esp                ; clears bits 63:32; the stack is below 4 GiB
    mov r14d, r14d
    mov qword ptr [EfStart + EF_TSS_OFFSET + EF_GP_ARMED], 0
    mov r8, rax
    mov r9, rcx
    mov rax, dr6
    mov r11, rax
    mov rax, dr7
    mov rdi, rax
    lgdt fword ptr [EfStart + EF_TSS_OFFSET + EF_GDTR_FIRST]
    pop rax
    mov dr7, rax
    mov rsi, rax
    pop rax
    mov dr6, rax
    pop r15
    pop r10
    pop rbp
    pop rbx
    pop rdx
    test r14d, r14d
    jnz short ef_dr_compat_gp
    mov eax, EF_DR6_KEPT        ; zero-extended
    cmp r11, rax
    jne short ef_dr_compat_bad
    cmp rdi, EF_DR7_KEPT
    jne short ef_dr_compat_bad
    lea rsi, ef_t_dr_ok
    mov ecx, ef_t_dr_ok_len
    jmp short ef_dr_compat_say
ef_dr_compat_gp:                ; RAX, RSI = DR6, DR7 before; R12, R13: ef_gp_compat
    test rdx, rdx
    jz short ef_dr_compat_bad
    cmp r14d, 1
    jne short ef_dr_compat_bad
    test r12, r12
    jnz short ef_dr_compat_bad
    cmp r11, rax
    jne short ef_dr_compat_bad
    cmp rdi, rsi
    jne short ef_dr_compat_bad
    lea rax, EfDrCompatSite
    cmp r13, rax
    jne short ef_dr_compat_bad
    inc qword ptr [EfStart + EF_TSS_OFFSET + EF_DR_GP]
    lea rsi, ef_t_dr_gp
    mov ecx, ef_t_dr_gp_len
    jmp short ef_dr_compat_say
ef_dr_compat_bad:
    mov eax, EF_FAIL_DR_COMPAT
    mov ecx, EF_FAIL_DR_HIGH
    test rdx, rdx
    cmovnz eax, ecx
    or ebp, eax
    lea rsi, ef_t_dr_fail
    mov ecx, ef_t_dr_fail_len
ef_dr_compat_say:
    mov r12, rdx
    call ef_print
    test r12, r12
    jz short ef_dr_compat_values
    ef_say ef_t_dr_high
ef_dr_compat_values:
    ef_field ef_t_dr6, r11
    ef_field ef_t_dr7, rdi
    ef_field ef_t_rax, r8
    ef_field ef_t_rcx, r9
    ef_field ef_t_gps, r14
    jmp ef_crlf
ef_dr_compat_done:
    ef_touch

    ; ---- Part 11: completed instructions that start with RFLAGS.RF set ----
    ef_say ef_t_sites_rf_gp
    lea rax, EfRfGpSite
    call ef_hex
    ef_say ef_t_site_rf_msr
    lea rax, EfRfMsrSite
    call ef_hex
    ef_say ef_t_site_rf_in
    lea rax, EfRfInSite
    call ef_hex
    ef_say ef_t_site_rf_pf
    lea rax, EfRfPfSite
    call ef_hex
    call ef_crlf

    ; CONTROL: no exit belongs to it
    ef_rf_case
    ef_rf_iret ef_rf_control
ef_rf_control:
    int EF_VEC_SOFT
    mov rsp, r15
    ef_field ef_t_rf_control, <qword ptr [EfStart + EF_TSS_OFFSET + EF_RF_AFTER]>
    call ef_crlf

    ; RF-GP
    mov ecx, EF_MSR_FS_BASE
    call ef_rdmsr
    mov qword ptr [EfStart + EF_TSS_OFFSET + EF_MSR_FIRST], rax
    ef_rf_case
    mov edx, EF_RF_FS_EDX
    mov eax, EF_RF_FS_EAX
    mov qword ptr [EfStart + EF_TSS_OFFSET + EF_GP_ARMED], 2
EfRfGpSite LABEL BYTE
    wrmsr
    int EF_VEC_SOFT
ef_rf_gp_after:
    mov rsp, r15
    mov qword ptr [EfStart + EF_TSS_OFFSET + EF_GP_ARMED], 0
    call ef_rdmsr
    mov rdi, rax
    mov rax, qword ptr [EfStart + EF_TSS_OFFSET + EF_MSR_FIRST]
    call ef_wrmsr
    mov rax, rdi
    mov edi, EF_RF_FS_EAX       ; EDX repaired to 0
    ef_rf_verdict ef_n_rf_gp, ef_rf_gp_after, EF_FAIL_RF_GP, 1

    ; RF-MSR
    mov ecx, 1Bh
    call ef_rdmsr
    mov rdi, rax
    ef_rf_case
    ef_rf_iret EfRfMsrSite
EfRfMsrSite LABEL BYTE
    rdmsr
    int EF_VEC_SOFT
ef_rf_msr_after:
    mov rsp, r15
    shl rdx, 32
    or rax, rdx
    ef_rf_verdict ef_n_rf_msr, ef_rf_msr_after, EF_FAIL_RF_MSR, 0
    ef_touch

    ; RF-IN
    mov edx, EF_FWCFG_SELECT
    xor eax, eax                ; item 0, from its first byte
    out dx, ax
    mov edx, EF_FWCFG_DATA
    ef_rf_case
    ef_rf_iret EfRfInSite
EfRfInSite LABEL BYTE
    in al, dx
    int EF_VEC_SOFT
ef_rf_in_after:
    mov rsp, r15
    movzx r8d, al
    in al, dx                   ; the next byte
    movzx eax, al
    shl eax, 8
    or r8d, eax
    mov edx, EF_FWCFG_SELECT
    xor eax, eax                ; back to the first byte
    out dx, ax
    mov eax, r8d
    mov edi, EF_FWCFG_QE
    ef_rf_verdict ef_n_rf_in, ef_rf_in_after, EF_FAIL_RF_IN, 0

    ; RF-PF: RBX + RDX is the unmapped address; the handler sets RDX
    mov edx, EF_APIC_VERSION
    call ef_apic_read
    mov rdi, rax
    call ef_pf_setup
    mov qword ptr [EfStart + EF_TSS_OFFSET + EF_PF_AREA + EF_PF_ARMED], 2
    call ef_bad
    mov rdx, rax
    sub rdx, rbx
    xor esi, esi                ; the load runs again
    ef_rf_case
EfRfPfSite LABEL BYTE
    mov eax, dword ptr [rbx+rdx]
    int EF_VEC_SOFT
ef_rf_pf_after:
    mov rsp, r15
    mov qword ptr [EfStart + EF_TSS_OFFSET + EF_PF_AREA + EF_PF_ARMED], 0
    ef_rf_verdict ef_n_rf_pf, ef_rf_pf_after, EF_FAIL_RF_PF, 1
    ef_touch

    ; ---- Part 12: register accesses the virtual CPU refuses, and legal ones ----
    mov qword ptr [EfStart + EF_TSS_OFFSET + EF_FAIL_FIRST], rbp
    xor ebp, ebp
    mov rax, cr4
    mov qword ptr [EfStart + EF_TSS_OFFSET + EF_REG_CR4], rax
    rdtsc
    shl rdx, 32
    or rax, rdx
    mov qword ptr [EfStart + EF_TSS_OFFSET + EF_REG_TSC], rax

    ; EFER-SVME. Here and below the first value is written back after the line,
    ; so that a write that was taken fails its own case only.
    mov ecx, EF_MSR_EFER
    call ef_rdmsr
    mov rdi, rax
    xor rax, EF_EFER_SVME OR EF_EFER_LEGAL
    mov rdx, rax
    shr rdx, 32
    ef_reg_begin ef_efer_svme_after
EfEferSvmeSite LABEL BYTE
    wrmsr
ef_efer_svme_after:
    mov rsp, r15
    call ef_rdmsr
    ef_reg_end ef_n_efer_svme, EfEferSvmeSite, EF_FAIL2_EFER_SVME, EF_VEC_GP, EF_SEL_CODE64
    mov ecx, EF_MSR_EFER
    mov rax, rdi
    call ef_wrmsr

    ; EFER-SCE
    xor rdi, EF_EFER_SCE
    mov rax, rdi
    mov rdx, rax
    shr rdx, 32
    ef_reg_begin ef_efer_sce_after
    wrmsr
ef_efer_sce_after:
    mov rsp, r15
    call ef_rdmsr
    ef_reg_end ef_n_efer_sce, 0, EF_FAIL2_EFER_SCE, 0, 0
    mov ecx, EF_MSR_EFER
    mov rax, rdi
    xor rax, EF_EFER_SCE
    call ef_wrmsr

    ; CR4-SMEP
    mov rdi, qword ptr [EfStart + EF_TSS_OFFSET + EF_REG_CR4]
    mov rax, rdi
    xor rax, EF_CR4_SMEP OR EF_CR4_LEGAL
    ef_reg_begin ef_cr4_smep_after
EfCr4SmepSite LABEL BYTE
    mov cr4, rax
ef_cr4_smep_after:
    mov rsp, r15
    mov rax, cr4
    ef_reg_end ef_n_cr4_smep, EfCr4SmepSite, EF_FAIL2_CR4_SMEP, EF_VEC_GP, EF_SEL_CODE64
    mov rax, rdi
    mov cr4, rax

    ; CR4-PAE
    mov rax, rdi
    xor rax, EF_CR4_PAE OR EF_CR4_LEGAL
    ef_reg_begin ef_cr4_pae_after
EfCr4PaeSite LABEL BYTE
    mov cr4, rax
ef_cr4_pae_after:
    mov rsp, r15
    mov rax, cr4
    ef_reg_end ef_n_cr4_pae, EfCr4PaeSite, EF_FAIL2_CR4_PAE, EF_VEC_GP, EF_SEL_CODE64
    mov rax, rdi
    mov cr4, rax
    ef_touch

    ; CR4-TSD: stays set up to CR4-TSD-OFF
    or rdi, EF_CR4_TSD
    mov rax, rdi
    ef_reg_begin ef_cr4_tsd_after
    mov cr4, rax
ef_cr4_tsd_after:
    mov rsp, r15
    mov rax, cr4
    ef_reg_end ef_n_cr4_tsd, 0, EF_FAIL2_CR4_TSD, 0, 0

    ; TSD-CPL0
    xor eax, eax
    xor edx, edx
    ef_reg_begin ef_tsd_cpl0_after
    rdtsc
ef_tsd_cpl0_after:
    mov rsp, r15
    call ef_reg_tsc
    ef_reg_end ef_n_tsd_cpl0, 0, EF_FAIL2_TSD_CPL0, 0, 0

    ; TSD-CPL3
    call ef_user_on
    mov eax, EF_KEPT_EAX
    mov edx, EF_KEPT_EDX
    ef_user_case EfUserTscSite, ef_tsd_cpl3_after
ef_tsd_cpl3_after:
    mov rsp, r15
    shl rdx, 32
    or rax, rdx
    mov rdi, EF_KEPT
    ef_reg_end ef_n_tsd_cpl3, EfUserTscSite, EF_FAIL2_TSD_CPL3, EF_VEC_GP, EF_SEL_USER_CODE

    ; CR4-TSD-OFF
    mov rdi, qword ptr [EfStart + EF_TSS_OFFSET + EF_REG_CR4]
    mov rax, rdi
    ef_reg_begin ef_cr4_tsd_off_after
    mov cr4, rax
ef_cr4_tsd_off_after:
    mov rsp, r15
    mov rax, cr4
    ef_reg_end ef_n_cr4_tsd_off, 0, EF_FAIL2_TSD_OFF, 0, 0

    ; TSC-CPL3
    xor eax, eax
    xor edx, edx
    ef_user_case EfUserTscSite, ef_tsc_cpl3_after
ef_tsc_cpl3_after:
    mov rsp, r15
    call ef_reg_tsc
    ef_reg_end ef_n_tsc_cpl3, ef_user_tsc_back, EF_FAIL2_TSC_CPL3, EF_VEC_UD, EF_SEL_USER_CODE
    ef_touch

    ; APIC-EXTD
    mov ecx, 1Bh
    call ef_rdmsr
    mov rdi, rax
    xor rax, EF_APIC_EXTD
    mov rdx, rax
    shr rdx, 32
    ef_reg_begin ef_apic_extd_after
EfApicExtdSite LABEL BYTE
    wrmsr
ef_apic_extd_after:
    mov rsp, r15
    call ef_rdmsr
    ef_reg_end ef_n_apic_extd, EfApicExtdSite, EF_FAIL2_APIC_EXTD, EF_VEC_GP, EF_SEL_CODE64

    ; RDPMC-0: PerfCtr0 keeps this value up to PCE-ON
    mov ecx, EF_MSR_PERFCTR0
    call ef_rdmsr
    mov qword ptr [EfStart + EF_TSS_OFFSET + EF_REG_PMC], rax
    mov rax, EF_PMC_VALUE
    call ef_wrmsr
    xor eax, eax
    xor edx, edx
    xor ecx, ecx
    ef_reg_begin ef_rdpmc_0_after
    rdpmc
ef_rdpmc_0_after:
    mov rsp, r15
    shl rdx, 32
    or rax, rdx
    mov rdi, EF_PMC_VALUE
    ef_reg_end ef_n_rdpmc_0, 0, EF_FAIL2_RDPMC_0, 0, 0

    ; RDPMC-4
    mov eax, EF_KEPT_EAX
    mov edx, EF_KEPT_EDX
    mov ecx, 4
    ef_reg_begin ef_rdpmc_4_after
EfRdpmcBadSite LABEL BYTE
    rdpmc
ef_rdpmc_4_after:
    mov rsp, r15
    shl rdx, 32
    or rax, rdx
    mov rdi, EF_KEPT
    ef_reg_end ef_n_rdpmc_4, EfRdpmcBadSite, EF_FAIL2_RDPMC_4, EF_VEC_GP, EF_SEL_CODE64

    ; PCE-OFF
    mov eax, EF_KEPT_EAX
    mov edx, EF_KEPT_EDX
    xor ecx, ecx
    ef_user_case EfUserPmcSite, ef_pce_off_after
ef_pce_off_after:
    mov rsp, r15
    shl rdx, 32
    or rax, rdx
    mov rdi, EF_KEPT
    ef_reg_end ef_n_pce_off, EfUserPmcSite, EF_FAIL2_PCE_OFF, EF_VEC_GP, EF_SEL_USER_CODE
    ef_touch

    ; CR4-PCE
    mov rdi, qword ptr [EfStart + EF_TSS_OFFSET + EF_REG_CR4]
    or rdi, EF_CR4_PCE
    mov rax, rdi
    ef_reg_begin ef_cr4_pce_after
    mov cr4, rax
ef_cr4_pce_after:
    mov rsp, r15
    mov rax, cr4
    ef_reg_end ef_n_cr4_pce, 0, EF_FAIL2_CR4_PCE, 0, 0

    ; PCE-ON
    xor eax, eax
    xor edx, edx
    xor ecx, ecx
    ef_user_case EfUserPmcSite, ef_pce_on_after
ef_pce_on_after:
    mov rsp, r15
    shl rdx, 32
    or rax, rdx
    mov rdi, EF_PMC_VALUE
    ef_reg_end ef_n_pce_on, ef_user_pmc_back, EF_FAIL2_PCE_ON, EF_VEC_UD, EF_SEL_USER_CODE

    ; SVM-CPL3
    mov eax, EF_KEPT_EAX
    ef_user_case EfUserSvmSite, ef_svm_cpl3_after
ef_svm_cpl3_after:
    mov rsp, r15
    mov edi, EF_KEPT_EAX
    ef_reg_end ef_n_svm_cpl3, EfUserSvmSite, EF_FAIL2_SVM_CPL3, EF_VEC_UD, EF_SEL_USER_CODE
    call ef_user_off
    mov rax, qword ptr [EfStart + EF_TSS_OFFSET + EF_REG_CR4]
    mov cr4, rax
    mov ecx, EF_MSR_PERFCTR0
    mov rax, qword ptr [EfStart + EF_TSS_OFFSET + EF_REG_PMC]
    call ef_wrmsr

    ; INVLPGB: no valid bit in RAX, one page, ASID and PCID 0
    xor eax, eax
    xor ecx, ecx
    xor edx, edx
    xor edi, edi
    ef_reg_begin ef_invlpgb_after
EfInvlpgbSite LABEL BYTE
    db 0Fh, 01h, 0FEh           ; INVLPGB
ef_invlpgb_after:
    mov rsp, r15
    ef_reg_end ef_n_invlpgb, EfInvlpgbSite, EF_FAIL2_INVLPGB, EF_VEC_UD, EF_SEL_CODE64

    ; INVPCID: type 2, all entries; the descriptor is zero
    lea rax, [EfStart + EF_TSS_OFFSET + EF_REG_ZERO]
    mov rdi, rax
    mov ecx, 2
    ef_reg_begin ef_invpcid_after
EfInvpcidSite LABEL BYTE
    db 66h, 0Fh, 38h, 82h, 08h  ; INVPCID RCX,[RAX]
ef_invpcid_after:
    mov rsp, r15
    ef_reg_end ef_n_invpcid, EfInvpcidSite, EF_FAIL2_INVPCID, EF_VEC_UD, EF_SEL_CODE64

    ; TLBSYNC
    xor eax, eax
    xor edi, edi
    ef_reg_begin ef_tlbsync_after
EfTlbsyncSite LABEL BYTE
    db 0Fh, 01h, 0FFh           ; TLBSYNC
ef_tlbsync_after:
    mov rsp, r15
    ef_reg_end ef_n_tlbsync, EfTlbsyncSite, EF_FAIL2_TLBSYNC, EF_VEC_UD, EF_SEL_CODE64
    ef_touch

    ; ---- Verdict ----
    mov eax, dword ptr [EfStart + EF_TSS_OFFSET + EF_FAIL_FIRST]
    or eax, ebp
    jnz ef_failed
    cmp qword ptr [EfStart + EF_TSS_OFFSET + EF_DR_GP], 0
    jne ef_passed_gp
    cmp qword ptr [EfStart + EF_TSS_OFFSET + EF_REG_RAN], 0
    jne ef_passed_ran
    ef_say ef_t_pass
    jmp ef_halt
ef_passed_gp:
    ef_field ef_t_pass_gp, <qword ptr [EfStart + EF_TSS_OFFSET + EF_DR_GP]>
    cmp qword ptr [EfStart + EF_TSS_OFFSET + EF_REG_RAN], 0
    je ef_passed_end
    ef_field ef_t_ran, <qword ptr [EfStart + EF_TSS_OFFSET + EF_REG_RAN]>
    jmp ef_passed_end
ef_passed_ran:
    ef_field ef_t_pass_ran, <qword ptr [EfStart + EF_TSS_OFFSET + EF_REG_RAN]>
ef_passed_end:
    call ef_crlf
    jmp ef_halt
ef_failed:
    mov r12d, ebp               ; part 12's mask; the lines of parts 1 to 11 first
    mov ebp, dword ptr [EfStart + EF_TSS_OFFSET + EF_FAIL_FIRST]
    ef_fail_line EF_FAIL_APICBASE, ef_t_fail_apicbase
    ef_fail_line EF_FAIL_SOFT, ef_t_fail_soft
    ef_fail_line EF_FAIL_BP, ef_t_fail_bp
    ef_fail_line EF_FAIL_UD, ef_t_fail_ud
    ef_fail_line EF_FAIL_TIMER, ef_t_fail_timer
    ef_fail_line EF_FAIL_ICEBP, ef_t_fail_icebp
    ef_fail_line EF_FAIL_ICEBP_NPF, ef_t_fail_icebp_npf
    ef_fail_line EF_FAIL_STEP, ef_t_fail_step
    ef_fail_line EF_FAIL_TPR, ef_t_fail_tpr
    ef_fail_line EF_FAIL_TPR_NPF, ef_t_fail_tpr_npf
    ef_fail_line EF_FAIL_PF, ef_t_fail_pf
    ef_fail_line EF_FAIL_PF_NPF, ef_t_fail_pf_npf
    ef_fail_line EF_FAIL_BP_PF, ef_t_fail_bp_pf
    ef_fail_line EF_FAIL_RSM, ef_t_fail_rsm
    ef_fail_line EF_FAIL_RDPRU, ef_t_fail_rdpru
    ef_fail_line EF_FAIL_MONITORX, ef_t_fail_monitorx
    ef_fail_line EF_FAIL_MWAITX, ef_t_fail_mwaitx
    ef_fail_line EF_FAIL_CPUID, ef_t_fail_cpuid
    ef_fail_line EF_FAIL_EDX, ef_t_fail_edx
    ef_fail_line EF_FAIL_STEP_CPUID, ef_t_fail_step_cpuid
    ef_fail_line EF_FAIL_STEP_RDTSC, ef_t_fail_step_rdtsc
    ef_fail_line EF_FAIL_SS_CPUID, ef_t_fail_ss_cpuid
    ef_fail_line EF_FAIL_STEP_IN, ef_t_fail_step_in
    ef_fail_line EF_FAIL_MSR_ADDR, ef_t_fail_msr_addr
    ef_fail_line EF_FAIL_MSR_SFMASK, ef_t_fail_msr_sfmask
    ef_fail_line EF_FAIL_MSR_PAT, ef_t_fail_msr_pat
    ef_fail_line EF_FAIL_DR_COMPAT, ef_t_fail_dr_compat
    ef_fail_line EF_FAIL_DR_HIGH, ef_t_fail_dr_high
    ef_fail_line EF_FAIL_RF_GP, ef_t_fail_rf_gp
    ef_fail_line EF_FAIL_RF_MSR, ef_t_fail_rf_msr
    ef_fail_line EF_FAIL_RF_IN, ef_t_fail_rf_in
    ef_fail_line EF_FAIL_RF_PF, ef_t_fail_rf_pf
    mov ebp, r12d
    ef_fail_line EF_FAIL2_EFER_SVME, ef_t_fail_efer_svme
    ef_fail_line EF_FAIL2_EFER_SCE, ef_t_fail_efer_sce
    ef_fail_line EF_FAIL2_CR4_SMEP, ef_t_fail_cr4_smep
    ef_fail_line EF_FAIL2_CR4_PAE, ef_t_fail_cr4_pae
    ef_fail_line EF_FAIL2_CR4_TSD, ef_t_fail_cr4_tsd
    ef_fail_line EF_FAIL2_TSD_CPL0, ef_t_fail_tsd_cpl0
    ef_fail_line EF_FAIL2_TSD_CPL3, ef_t_fail_tsd_cpl3
    ef_fail_line EF_FAIL2_TSD_OFF, ef_t_fail_cr4_tsd_off
    ef_fail_line EF_FAIL2_TSC_CPL3, ef_t_fail_tsc_cpl3
    ef_fail_line EF_FAIL2_APIC_EXTD, ef_t_fail_apic_extd
    ef_fail_line EF_FAIL2_RDPMC_0, ef_t_fail_rdpmc_0
    ef_fail_line EF_FAIL2_RDPMC_4, ef_t_fail_rdpmc_4
    ef_fail_line EF_FAIL2_PCE_OFF, ef_t_fail_pce_off
    ef_fail_line EF_FAIL2_CR4_PCE, ef_t_fail_cr4_pce
    ef_fail_line EF_FAIL2_PCE_ON, ef_t_fail_pce_on
    ef_fail_line EF_FAIL2_SVM_CPL3, ef_t_fail_svm_cpl3
    ef_fail_line EF_FAIL2_INVLPGB, ef_t_fail_invlpgb
    ef_fail_line EF_FAIL2_INVPCID, ef_t_fail_invpcid
    ef_fail_line EF_FAIL2_TLBSYNC, ef_t_fail_tlbsync
    jmp ef_halt

    ; ---- Part 13 (mode 2): a value the board must refuse ----
ef_negative:
    ef_say ef_t_negative
    mov ecx, 1Bh
    rdmsr
    and eax, NOT 800h           ; APIC enable, bit 11
    wrmsr                       ; expected: terminal stop, no return
    ef_say ef_t_fail_negative
    jmp ef_halt

ef_bad_entry:
    ef_say ef_t_fail_entry
    ; fall through

; Final stop. In: RBX = xAPIC base, a usable stack. No vector may wake or
; re-enter the guest afterwards: the timer is masked and the task priority
; class is 15, so the board's HLT handler finds no wake source.
ef_halt:
    cli
    ef_apic 320h, 10000h        ; LVT timer masked
    mov eax, 0Fh
    mov cr8, rax
    hlt
    jmp ef_halt
    ef_touch_here

; In: R11 = case name, R8D = its length, R9 = RIP the CPU must have pushed,
; R10 = trap page of the case, EDI = fail bit, R14D/R13/R12 = handler record.
; Passes when the handler ran exactly once and the pushed RIP and RSP are
; the expected ones. Out: EBP |= EDI on failure. Clobbers RAX, RCX, RDX, RSI.
; ef_report words the line REINJECT (the delivery was interrupted),
; ef_report_plain words it DELIVER (it was not).
ef_report_plain:
    lea rax, [r10+1000h]
    cmp r12, rax
    jne short ef_plain_bad
    cmp r13, r9
    jne short ef_plain_bad
    cmp r14d, 1
    jne short ef_plain_bad
    ef_say ef_t_deliver_ok
    call ef_name
    jmp ef_crlf
ef_plain_bad:
    or ebp, edi
    ef_say ef_t_deliver_fail
    jmp short ef_report_values
ef_report:
    lea rax, [r10+1000h]
    cmp r12, rax
    jne short ef_report_bad
    cmp r13, r9
    jne short ef_report_bad
    cmp r14d, 1
    jne short ef_report_bad
    ef_say ef_t_reinject_ok
    call ef_name
    jmp ef_crlf
ef_report_bad:
    or ebp, edi
    ef_say ef_t_reinject_fail
ef_report_values:
    mov eax, r14d
    call ef_hex
    ef_say ef_t_case
    call ef_name
    ef_say ef_t_rip
    mov rax, r13
    call ef_hex
    ef_say ef_t_want
    mov rax, r9
    call ef_hex
    ef_say ef_t_rsp
    mov rax, r12
    call ef_hex
    ef_say ef_t_want
    lea rax, [r10+1000h]
    call ef_hex
    jmp ef_crlf

; Out: RAX = the unmapped address, the first 2 MiB boundary above EfStart.
; Preserves every other register.
ef_bad:
    lea rax, EfStart
    and rax, NOT 1FFFFFh
    add rax, 200000h
    ret

; In: R10 = current trap page. The #PF handler gets the end of that page as
; its IST 1 stack; its record is cleared and armed. Clobbers RAX, RCX.
ef_pf_setup:
    lea rax, [EfStart + EF_TSS_OFFSET]
    lea rcx, [r10+1000h]
    mov [rax+EF_TSS_IST1], rcx
    xor ecx, ecx
    mov [rax+EF_PF_AREA+EF_PF_COUNT], rcx
    mov [rax+EF_PF_AREA+EF_PF_RIP], rcx
    mov [rax+EF_PF_AREA+EF_PF_RSP], rcx
    mov [rax+EF_PF_AREA+EF_PF_ERR], rcx
    mov [rax+EF_PF_AREA+EF_PF_CR2], rcx
    mov qword ptr [rax+EF_PF_AREA+EF_PF_ARMED], 1
    ret

; In: R11 = case name, R8D = its length, R9 = RIP, RCX = RSP and RDX = error
; code the #PF must have pushed, RSI..RAX = the range its CR2 must lie in
; (inclusive), EDI = fail bit; the record of EfPf in the TSS page. Disarms
; the handler. Passes when the handler ran exactly once with those values.
; Out: EBP |= EDI on failure. Clobbers RAX, RCX, RDX, RSI, R9.
ef_pf_report:
    xchg rax, r9                ; R9 = upper CR2 bound, RAX = want RIP
    push rbx
    lea rbx, [EfStart + EF_TSS_OFFSET + EF_PF_AREA]
    mov qword ptr [rbx+EF_PF_ARMED], 0
    cmp qword ptr [rbx+EF_PF_COUNT], 1
    jne short ef_pf_bad
    cmp [rbx+EF_PF_RIP], rax
    jne short ef_pf_bad
    cmp [rbx+EF_PF_RSP], rcx
    jne short ef_pf_bad
    cmp [rbx+EF_PF_ERR], rdx
    jne short ef_pf_bad
    cmp [rbx+EF_PF_CR2], rsi
    jb short ef_pf_bad
    cmp [rbx+EF_PF_CR2], r9
    ja short ef_pf_bad
    ef_say ef_t_pf_ok
    jmp short ef_pf_values
ef_pf_bad:
    or ebp, edi
    ef_say ef_t_pf_fail
ef_pf_values:
    call ef_name
    ef_say ef_t_count
    mov rax, [rbx+EF_PF_COUNT]
    call ef_hex
    ef_say ef_t_rip
    mov rax, [rbx+EF_PF_RIP]
    call ef_hex
    ef_say ef_t_rsp
    mov rax, [rbx+EF_PF_RSP]
    call ef_hex
    ef_say ef_t_err
    mov rax, [rbx+EF_PF_ERR]
    call ef_hex
    ef_say ef_t_cr2
    mov rax, [rbx+EF_PF_CR2]
    call ef_hex
    pop rbx
    jmp ef_crlf

; In: R9 = DR6 read by the #DB handler (0 if it never ran), RDI = DR6 it
; must have read, R11 = case name, R8D = its length, ECX = fail bit.
; Out: EBP |= ECX when the two differ. Clobbers RAX, RCX, RDX, RSI.
ef_dr6:
    cmp r9, rdi
    jne short ef_dr6_bad
    ef_say ef_t_dr6_ok
    call ef_name
    ef_say ef_t_dr6
    mov rax, r9
    call ef_hex
    jmp ef_crlf
ef_dr6_bad:
    or ebp, ecx
    ef_say ef_t_dr6_fail
    call ef_name
    ef_say ef_t_dr6
    mov rax, r9
    call ef_hex
    ef_say ef_t_want
    mov rax, rdi
    call ef_hex
    jmp ef_crlf

; In: ECX = MSR. Out: RAX = its 64 bits. Clobbers RDX.
ef_rdmsr:
    rdmsr
    shl rdx, 32
    or rax, rdx
    ret

; In: ECX = MSR, RAX = the 64 bits to write. Clobbers RDX.
ef_wrmsr:
    mov rdx, rax
    shr rdx, 32
    wrmsr
    ret

; In: RAX = value an MSR holds after a refused write, RDI = the value it held
; before, R9 = error code the #GP handler read (all ones if it never ran),
; R11 = case name, R8D = its length, ECX = fail bit. Passes when the value is
; unchanged and the error code is 0. Out: EBP |= ECX on failure. Clobbers
; RAX, RCX, RDX, RSI.
ef_msr:
    push rax
    cmp rax, rdi
    jne short ef_msr_bad
    test r9, r9
    jnz short ef_msr_bad
    ef_say ef_t_msr_ok
    jmp short ef_msr_values
ef_msr_bad:
    or ebp, ecx
    ef_say ef_t_msr_fail
ef_msr_values:
    call ef_name
    ef_field ef_t_err, r9
    ef_field ef_t_old, rdi
    ef_say ef_t_read
    pop rax
    call ef_hex
    jmp ef_crlf

; In: RAX = value a case of part 11 ended with, RDI = the value it must have,
; R9D = entries of the fault handler it must have had, R11 = case name, R8D =
; its length, ECX = fail bit; the record of part 11 in the TSS page. Passes
; when both agree and the INT 41h after the instruction pushed RFLAGS with
; RF clear. Out: EBP |= ECX on failure. Clobbers RAX, RCX, RDX, RSI.
ef_rf:
    push rax
    cmp rax, rdi
    jne short ef_rf_bad
    cmp qword ptr [EfStart + EF_TSS_OFFSET + EF_RF_FAULTS], r9
    jne short ef_rf_bad
    test dword ptr [EfStart + EF_TSS_OFFSET + EF_RF_AFTER], EF_RF
    jnz short ef_rf_bad
    ef_say ef_t_rf_ok
    jmp short ef_rf_values
ef_rf_bad:
    or ebp, ecx
    ef_say ef_t_rf_fail
ef_rf_values:
    call ef_name
    ef_field ef_t_start, <qword ptr [EfStart + EF_TSS_OFFSET + EF_RF_START]>
    ef_field ef_t_after, <qword ptr [EfStart + EF_TSS_OFFSET + EF_RF_AFTER]>
    ef_field ef_t_faults, <qword ptr [EfStart + EF_TSS_OFFSET + EF_RF_FAULTS]>
    ef_say ef_t_value
    pop rax
    call ef_hex
    ef_field ef_t_want, rdi
    jmp ef_crlf

; Clear the record of part 12, arm its handlers and load RFLAGS with
; EF_REG_START. Changes no other register.
ef_reg_arm:
    push rax
    lea rax, [EfStart + EF_TSS_OFFSET]
    mov qword ptr [rax+EF_REG_COUNT], 0
    mov qword ptr [rax+EF_REG_VEC], 0
    mov qword ptr [rax+EF_REG_ERR], -1
    mov qword ptr [rax+EF_REG_RIP], 0
    mov qword ptr [rax+EF_REG_CS], 0
    mov qword ptr [rax+EF_REG_RSP], 0
    mov qword ptr [rax+EF_REG_FLAGS], 0
    mov qword ptr [rax+EF_REG_SS], 0
    mov qword ptr [rax+EF_REG_ARMED], 1
    push EF_REG_START
    popfq                       ; not intercepted
    pop rax
    ret

; In: EDX:EAX = a TSC reading. Out: RAX = its 64 bits, RDI = the same, or one
; more than the reading before it when that is higher: the counter must have
; moved. Keeps the reading for the next call. Changes RDX.
ef_reg_tsc:
    shl rdx, 32
    or rax, rdx
    mov rdi, qword ptr [EfStart + EF_TSS_OFFSET + EF_REG_TSC]
    inc rdi
    cmp rax, rdi
    cmovae rdi, rax
    mov qword ptr [EfStart + EF_TSS_OFFSET + EF_REG_TSC], rax
    ret

; In: RAX = value a case of part 12 ended with, RDI = the value it must be, R9 =
; the instruction that must have faulted (0 = none), R10 = trap page of the
; case, R11 = case name, R8D = its length, ECX = fail bit; the record and the
; expected vector and CS in the TSS page. Disarms the handlers. Passes when the
; values agree and exactly the expected fault came: a #GP with error code 0, a
; #UD without one, or none, with the RFLAGS (but for RF) and the SS of the
; interrupted code in its frame. A case of EF_FAIL2_TLB whose values agree and in
; which no handler was entered is RAN and counted in EF_REG_RAN. Out: EBP |= ECX
; on failure. Clobbers RAX, RCX, RDX, RSI.
ef_reg_report:
    push rbx
    push rax
    lea rbx, [EfStart + EF_TSS_OFFSET]
    mov qword ptr [rbx+EF_REG_ARMED], 0
    cmp rax, rdi
    jne ef_reg_bad
    test ecx, EF_FAIL2_TLB
    jz short ef_reg_must_fault
    cmp qword ptr [rbx+EF_REG_COUNT], 0
    je ef_reg_ran
ef_reg_must_fault:
    cmp [rbx+EF_REG_RIP], r9
    jne ef_reg_bad
    mov rax, [rbx+EF_REG_WANT_CS]
    cmp [rbx+EF_REG_CS], rax
    jne ef_reg_bad
    mov rax, [rbx+EF_REG_WANT_VEC]
    cmp [rbx+EF_REG_VEC], rax
    jne ef_reg_bad
    xor edx, edx                ; the error code
    cmp eax, EF_VEC_GP
    je short ef_reg_code
    dec rdx                     ; none came
ef_reg_code:
    cmp [rbx+EF_REG_ERR], rdx
    jne ef_reg_bad
    xor edx, edx                ; entries and pushed RSP without a fault
    xor eax, eax
    test r9, r9
    jz short ef_reg_none
    inc edx
    lea rax, [r10+1000h]
ef_reg_none:
    cmp [rbx+EF_REG_COUNT], rdx
    jne ef_reg_bad
    cmp [rbx+EF_REG_RSP], rax
    jne ef_reg_bad
    xor edx, edx                ; pushed RFLAGS and SS without a fault
    xor esi, esi
    test r9, r9
    jz short ef_reg_frame
    mov edx, EF_REG_START
    mov esi, EF_SEL_DATA
    cmp qword ptr [rbx+EF_REG_WANT_CS], EF_SEL_USER_CODE
    jne short ef_reg_frame
    mov esi, EF_SEL_USER_DATA
ef_reg_frame:
    cmp [rbx+EF_REG_SS], rsi
    jne ef_reg_bad
    mov rax, [rbx+EF_REG_FLAGS]
    btr rax, 16                 ; RF
    cmp rax, rdx
    jne ef_reg_bad
    ef_say ef_t_reg_ok
    jmp short ef_reg_values
ef_reg_ran:
    inc qword ptr [rbx+EF_REG_RAN]
    ef_say ef_t_reg_ran
    jmp short ef_reg_values
ef_reg_bad:
    or ebp, ecx
    ef_say ef_t_reg_fail
ef_reg_values:
    call ef_name
    ef_field ef_t_count, <qword ptr [rbx+EF_REG_COUNT]>
    ef_field ef_t_vec, <qword ptr [rbx+EF_REG_VEC]>
    ef_field ef_t_err, <qword ptr [rbx+EF_REG_ERR]>
    ef_field ef_t_rip, <qword ptr [rbx+EF_REG_RIP]>
    ef_field ef_t_site, r9
    ef_field ef_t_cs, <qword ptr [rbx+EF_REG_CS]>
    ef_field ef_t_flags, <qword ptr [rbx+EF_REG_FLAGS]>
    ef_field ef_t_rsp, <qword ptr [rbx+EF_REG_RSP]>
    ef_field ef_t_ss, <qword ptr [rbx+EF_REG_SS]>
    ef_say ef_t_value
    pop rax
    call ef_hex
    ef_field ef_t_want, rdi
    pop rbx
    jmp ef_crlf
    ef_touch_here

; Part 12, before its first case at CPL 3: a GDT with two user segments, the
; stack the processor loads when a fault leaves CPL 3 (the boot stack, on which
; nothing is live during a case), and user access to the fixture's block. In:
; R15 = boot RSP. Clobbers RAX, RCX, RDX.
ef_user_on:
    push rbx
    lea rbx, [EfStart + EF_TSS_OFFSET]
    mov [rbx+EF_TSS_RSP0], r15
    sgdt fword ptr [rbx+EF_GDTR_KEPT]
    mov rdx, qword ptr [rbx+EF_GDTR_KEPT+2]
    xor eax, eax
    mov [rbx+EF_GDT_USER], rax
    mov rax, [rdx+8]
    mov [rbx+EF_GDT_USER+8], rax
    mov rax, [rdx+10h]
    mov [rbx+EF_GDT_USER+10h], rax
    mov rax, EF_USER_DATA
    mov [rbx+EF_GDT_USER+18h], rax
    mov rax, EF_USER_CODE
    mov [rbx+EF_GDT_USER+20h], rax
    mov word ptr [rbx+EF_GDTR_USER], 27h
    lea rax, [rbx+EF_GDT_USER]
    mov qword ptr [rbx+EF_GDTR_USER+2], rax
    lgdt fword ptr [rbx+EF_GDTR_USER]
    pop rbx
; Flip U/S (bit 2) in the PML4, PDP and PD entry that map the fixture's block
; and flush the TLB. Clobbers RAX, RCX, RDX.
ef_user_flip:
    mov rax, cr3
    xor qword ptr [rax], 4
    mov rdx, [rax]
    and rdx, -1000h
    xor qword ptr [rdx], 4
    mov rdx, [rdx]
    and rdx, -1000h
    lea rcx, EfStart
    shr rcx, 21
    and ecx, 511
    xor qword ptr [rdx+rcx*8], 4
    mov cr3, rax                ; not intercepted
    ret

; Part 12, after its last case at CPL 3: undo ef_user_on. The IRETQ to CPL 3 has
; loaded null selectors into the data segments, whose DPL is 0 (Vol. 3, IRET,
; p. 1732). Clobbers RAX, RCX, RDX.
ef_user_off:
    lgdt fword ptr [EfStart + EF_TSS_OFFSET + EF_GDTR_KEPT]
    mov eax, EF_SEL_DATA
    mov ds, eax
    mov es, eax
    mov fs, eax
    mov gs, eax
    jmp ef_user_flip

; The code at CPL 3. The UD2 is the way back when the first one did not fault.
EfUserTscSite LABEL BYTE
    rdtsc
ef_user_tsc_back LABEL BYTE
    ud2
EfUserPmcSite LABEL BYTE
    rdpmc
ef_user_pmc_back LABEL BYTE
    ud2
EfUserSvmSite LABEL BYTE
    db 0Fh, 01h, 0DDh           ; CLGI
    ud2

ef_name:                        ; In: R11 = text, R8D = length
    mov rsi, r11
    mov ecx, r8d
    jmp ef_print

ef_crlf:                        ; Clobbers RAX, RDX
    mov edx, 3F8h
    mov al, 13
    out dx, al
    mov al, 10
    out dx, al
    ret

; In: RSI = text, ECX = length > 0, DF = 0. Clobbers RAX, RCX, RDX, RSI.
ef_print:
    mov edx, 3F8h
ef_print_next:
    lodsb
    out dx, al
    dec ecx
    jnz ef_print_next
    ret

; In: RAX = value, printed as 16 hex digits. Clobbers RAX, RCX, RDX, RSI.
ef_hex:
    mov rsi, rax
    mov ecx, 16
    mov edx, 3F8h
ef_hex_next:
    rol rsi, 4
    mov eax, esi
    and eax, 0Fh
    cmp al, 10
    jb short ef_hex_decimal
    add al, 7
ef_hex_decimal:
    add al, 30h
    out dx, al
    dec ecx
    jnz ef_hex_next
    ret

; In: RBX = xAPIC base, EDX = register offset, EAX = value. The only store
; to the xAPIC page: one MOV [base+index], r32, a form the board's MMIO
; emulation decodes (stock_mmio_exit.h). Preserves every register.
ef_apic_write:
EfApicStore LABEL BYTE
    mov dword ptr [rbx+rdx], eax
    ret

; In: RBX = xAPIC base, EDX = register offset. Out: RAX = the register,
; zero-extended. The only load from the xAPIC page: one MOV r32, [base+index],
; a form the board's MMIO emulation decodes (stock_mmio_exit.h). Preserves
; every other register.
ef_apic_read:
EfApicLoad LABEL BYTE
    mov eax, dword ptr [rbx+rdx]
    ret

; Part 5: start the one-shot timer, set IF and read IRR until the timer
; vector is requested or EF_TPR_POLLS reads have passed. The caller has
; raised CR8 to the vector's class and left the LVT unmasked. Out: RAX = the
; last IRR word (vectors 40h to 5Fh), EDI = reads left, IF = 1. Clobbers RDX.
ef_tpr_wait:
    ef_apic 380h, EF_TIMER_NS   ; initial count: starts the one-shot
    sti
    mov edi, EF_TPR_POLLS
ef_tpr_poll:
    mov edx, 220h
    call ef_apic_read
    bt eax, EF_VEC_TIMER AND 31
    jc short ef_tpr_requested
    dec edi
    jnz ef_tpr_poll
ef_tpr_requested:
    ret
    ef_touch_here

; ---- Interrupt handlers. Entered through an interrupt gate with IF = 0 on
; the stack that was current at the event. Frame without error code:
; [RSP] RIP, [RSP+8] CS, [RSP+10h] RFLAGS, [RSP+18h] RSP, [RSP+20h] SS.
; Each counts its entry in R14D and records the pushed RIP in R13 and the
; pushed RSP in R12; all other registers are preserved. ----

; Vector 14 (#PF), entered on the IST 1 stack with an error code below the
; frame: [RSP] error code, [RSP+8] RIP, [RSP+20h] RSP. Records the entry in
; the TSS page (EF_PF_AREA), adds RSI to the pushed RIP and makes the
; interrupted code continue with RSP = the end of the current trap page
; (R10 + 1000h). For RF-PF it also keeps the pushed RFLAGS and sets EDX to
; the offset the load restarts with. A page fault no case armed goes to
; EfTrap, which reports the frame and stops. Clobbers RAX, RCX.
EfPf LABEL BYTE
    lea rcx, [EfStart + EF_TSS_OFFSET + EF_PF_AREA]
    cmp qword ptr [rcx+EF_PF_ARMED], 0
    je ef_trap
    inc qword ptr [rcx+EF_PF_COUNT]
    mov rax, [rsp]
    mov [rcx+EF_PF_ERR], rax
    mov rax, [rsp+8]
    mov [rcx+EF_PF_RIP], rax
    mov rax, [rsp+20h]
    mov [rcx+EF_PF_RSP], rax
    mov rax, cr2                ; not intercepted
    mov [rcx+EF_PF_CR2], rax
    add [rsp+8], rsi
    lea rax, [r10+1000h]
    mov [rsp+20h], rax
    cmp qword ptr [rcx+EF_PF_ARMED], 2
    jne short ef_pf_return
    inc qword ptr [EfStart + EF_TSS_OFFSET + EF_RF_FAULTS]
    mov rax, [rsp+18h]
    mov qword ptr [EfStart + EF_TSS_OFFSET + EF_RF_START], rax
    mov edx, EF_APIC_VERSION
ef_pf_return:
    add rsp, 8
    iretq

; Vectors 3 (#BP) and 41h (INT 41h): the pushed RIP is already past the
; instruction. Keeps the pushed RFLAGS for part 11.
EfTrapStyle LABEL BYTE
    inc r14d
    mov r13, [rsp]
    mov r12, [rsp+18h]
    push rax
    mov rax, [rsp+18h]          ; RFLAGS image, above the saved RAX
    mov qword ptr [EfStart + EF_TSS_OFFSET + EF_RF_AFTER], rax
    pop rax
    iretq

; Vector 1 (#DB): as above, and R9 = DR6 as this handler reads it. It then
; clears TF in the pushed RFLAGS and writes DR6 back with BS clear and the
; other bits as read. That ends a single step and changes nothing after an
; INT1.
EfDb LABEL BYTE
    inc r14d
    mov r13, [rsp]
    mov r12, [rsp+18h]
    push rax
    mov rax, dr6
    mov r9, rax
    and qword ptr [rsp+18h], NOT 100h   ; RFLAGS image, above the saved RAX
    btr eax, 14
    mov dr6, rax
    pop rax
    iretq

; Vector 6 (#UD): the pushed RIP is the faulting instruction. Continues at
; RSI, which every case that raises #UD sets to the byte after its
; instruction, so that a wrong pushed RIP is reported and not followed. While a
; case of part 12 is armed the frame goes to ef_reg_fault.
EfUd LABEL BYTE
    cmp qword ptr [EfStart + EF_TSS_OFFSET + EF_REG_ARMED], 0
    jne short ef_ud_reg
    inc r14d
    mov r13, [rsp]
    mov r12, [rsp+18h]
    mov [rsp], rsi
    iretq
ef_ud_reg:
    push -1                     ; no error code
    push EF_VEC_UD
; Part 12, #UD and #GP: [RSP] vector, [RSP+8] error code, then the frame: RIP,
; CS, RFLAGS, RSP, SS. Records it in the TSS page and continues at RSI at CPL 0,
; on the stack of the interrupted code. Changes no register.
ef_reg_fault:
    push rax
    push rcx
    lea rcx, [EfStart + EF_TSS_OFFSET]
    inc qword ptr [rcx+EF_REG_COUNT]
    mov rax, [rsp+10h]
    mov [rcx+EF_REG_VEC], rax
    mov rax, [rsp+18h]
    mov [rcx+EF_REG_ERR], rax
    mov rax, [rsp+20h]
    mov [rcx+EF_REG_RIP], rax
    mov rax, [rsp+28h]
    mov [rcx+EF_REG_CS], rax
    mov rax, [rsp+30h]
    mov [rcx+EF_REG_FLAGS], rax
    mov rax, [rsp+38h]
    mov [rcx+EF_REG_RSP], rax
    mov rax, [rsp+40h]
    mov [rcx+EF_REG_SS], rax
    mov [rsp+20h], rsi
    mov qword ptr [rsp+28h], EF_SEL_CODE64
    mov qword ptr [rsp+40h], EF_SEL_DATA
    pop rcx
    pop rax
    add rsp, 10h
    iretq

; Vector 13 (#GP), with an error code below the frame: [RSP] error code,
; [RSP+8] RIP, [RSP+20h] RSP. As for #UD, and R9 = the error code. A #GP no
; case armed goes to EfTrap, which reports the frame and stops. For RF-GP it
; does none of that: it keeps the pushed RFLAGS, clears EDX, which makes the
; value canonical, disarms itself and returns to the WRMSR. For part 10 it
; counts in R14D; the first time R12 = the error code, R13 = the RIP, and it
; returns to ef_dr_compat_back in 64-bit code, with the frame of the far RET
; that did not run taken off the stack. It clobbers RDX there. While a case of
; part 12 is armed the frame goes to ef_reg_fault.
EfGp LABEL BYTE
    cmp qword ptr [EfStart + EF_TSS_OFFSET + EF_REG_ARMED], 0
    jne short ef_gp_reg
    cmp qword ptr [EfStart + EF_TSS_OFFSET + EF_GP_ARMED], 0
    je ef_trap
    cmp qword ptr [EfStart + EF_TSS_OFFSET + EF_GP_ARMED], 2
    je short ef_gp_restart
    cmp qword ptr [EfStart + EF_TSS_OFFSET + EF_GP_ARMED], 3
    je short ef_gp_compat
    inc r14d
    mov r9, [rsp]
    mov r13, [rsp+8]
    mov r12, [rsp+20h]
    mov [rsp+8], rsi
    add rsp, 8
    iretq
ef_gp_restart:
    mov rdx, [rsp+18h]
    mov qword ptr [EfStart + EF_TSS_OFFSET + EF_RF_START], rdx
    inc qword ptr [EfStart + EF_TSS_OFFSET + EF_RF_FAULTS]
    mov qword ptr [EfStart + EF_TSS_OFFSET + EF_GP_ARMED], 0
    xor edx, edx
    add rsp, 8
    iretq
ef_gp_reg:
    push EF_VEC_GP
    jmp ef_reg_fault
ef_gp_compat:
    inc r14d
    cmp r14d, 1
    jne short ef_gp_compat_return
    mov r12, [rsp]
    mov r13, [rsp+8]
    lea rdx, ef_dr_compat_back
    mov [rsp+8], rdx
    mov qword ptr [rsp+10h], EF_SEL_CODE64
    mov edx, dword ptr [rsp+20h]
    add edx, 8
    mov [rsp+20h], rdx
ef_gp_compat_return:
    add rsp, 8
    iretq

; Vector 42h (xAPIC timer): end of interrupt. If the vector was taken at
; the HLT itself, inside the STI shadow, the HLT has not executed and
; nothing would wake it: return past it, so the case reports the wrong RIP
; instead of ending the run in a halt.
EfTimer LABEL BYTE
    inc r14d
    mov r13, [rsp]
    mov r12, [rsp+18h]
    push rax
    push rdx
    lea rax, EfHltSite
    cmp r13, rax
    jne short ef_timer_eoi
    inc qword ptr [rsp+10h]
ef_timer_eoi:
    ef_apic 0B0h, 0             ; EOI
    pop rdx
    pop rax
    iretq

; Every other vector: report the top of the frame and stop.
EfTrap LABEL BYTE
ef_trap:
    mov r8, [rsp]
    mov r9, [rsp+8]
    mov r11, [rsp+10h]
    ef_say ef_t_fail_trap
    mov rax, r8
    call ef_hex
    ef_say ef_t_s1
    mov rax, r9
    call ef_hex
    ef_say ef_t_s2
    mov rax, r11
    call ef_hex
    call ef_crlf
    jmp ef_halt

; Called once, first thing at EfStart, on the boot stack with IF = 0, TF = 0
; and no interrupt shadow: executes the RET of every touch point, and by
; running itself fetches the page or pages it lies in, so that every page
; that holds code has been fetched ("Size" at the top). Changes no register
; and no flag.
ef_touch_all:
    ef_touch_calls
    ret
ef_code_end LABEL BYTE          ; text only from here to EfEnd

ef_text ef_t_sites,         <'EVENT:FIXTURE:SITES:SOFT='>
ef_text ef_t_site_bp,       <':BP='>
ef_text ef_t_site_ud,       <':UD='>
ef_text ef_t_site_hlt,      <':HLT='>
ef_text ef_t_same_ok,       <'EVENT:FIXTURE:APICBASE:SAME:OK:A='>
ef_text ef_t_same_fail,     <'EVENT:FIXTURE:APICBASE:SAME:FAIL:A='>
ef_text ef_t_b,             <':B='>
ef_text ef_t_reinject_ok,   <'EVENT:FIXTURE:REINJECT:OK:COUNT=1:CASE='>
ef_text ef_t_reinject_fail, <'EVENT:FIXTURE:REINJECT:FAIL:COUNT='>
ef_text ef_t_case,          <':CASE='>
ef_text ef_t_rip,           <':RIP='>
ef_text ef_t_rsp,           <':RSP='>
ef_text ef_t_want,          <':WANT='>
ef_text ef_n_soft,          <'SOFT'>
ef_text ef_n_bp,            <'BP'>
ef_text ef_n_ud,            <'UD'>
ef_text ef_n_timer,         <'TIMER'>
ef_text ef_n_icebp,         <'ICEBP'>
ef_text ef_n_icebp_npf,     <'ICEBP-NPF'>
ef_text ef_n_step,          <'STEP'>
ef_text ef_n_pf,            <'PF'>
ef_text ef_n_pf_npf,        <'PF-NPF'>
ef_text ef_n_bp_pf,         <'BP-PF'>
ef_text ef_t_sites_pf,      <'EVENT:FIXTURE:SITES:PF='>
ef_text ef_t_site_pf_npf,   <':PF-NPF='>
ef_text ef_t_site_bp_pf,    <':BP-PF='>
ef_text ef_t_site_bad,      <':BAD='>
ef_text ef_t_pf_ok,         <'EVENT:FIXTURE:PF:OK:CASE='>
ef_text ef_t_pf_fail,       <'EVENT:FIXTURE:PF:FAIL:CASE='>
ef_text ef_t_count,         <':COUNT='>
ef_text ef_t_err,           <':ERR='>
ef_text ef_t_cr2,           <':CR2='>
ef_text ef_t_sites_step,    <'EVENT:FIXTURE:SITES:STEP='>
ef_text ef_n_tpr,           <'TPR'>
ef_text ef_t_sites_tpr,     <'EVENT:FIXTURE:SITES:TPR='>
ef_text ef_t_tpr_raise_ok,  <'EVENT:FIXTURE:TPR:RAISE:OK:CR8='>
ef_text ef_t_tpr_raise_fail, <'EVENT:FIXTURE:TPR:RAISE:FAIL:CR8='>
ef_text ef_t_apic,          <':APIC='>
ef_text ef_t_sub,           <':SUB='>
ef_text ef_n_tpr_npf,       <'TPR-NPF'>
ef_text ef_t_site_tpr_npf,  <':TPR-NPF='>
ef_text ef_t_tpr_masked_ok, <'EVENT:FIXTURE:TPR:MASKED:OK:COUNT='>
ef_text ef_t_tpr_masked_fail, <'EVENT:FIXTURE:TPR:MASKED:FAIL:COUNT='>
ef_text ef_t_tpr_after_ok,  <'EVENT:FIXTURE:TPR:AFTER:OK:COUNT='>
ef_text ef_t_tpr_after_fail, <'EVENT:FIXTURE:TPR:AFTER:FAIL:COUNT='>
ef_text ef_t_irr,           <':IRR='>
ef_text ef_t_isr,           <':ISR='>
ef_text ef_t_ppr,           <':PPR='>
ef_text ef_t_cr8,           <':CR8='>
ef_text ef_t_sites_icebp,   <'EVENT:FIXTURE:SITES:ICEBP='>
ef_text ef_t_site_icebp_npf, <':ICEBP-NPF='>
ef_text ef_t_deliver_ok,    <'EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE='>
ef_text ef_t_deliver_fail,  <'EVENT:FIXTURE:DELIVER:FAIL:COUNT='>
ef_text ef_t_dr6_ok,        <'EVENT:FIXTURE:DR6:OK:CASE='>
ef_text ef_t_dr6_fail,      <'EVENT:FIXTURE:DR6:FAIL:CASE='>
ef_text ef_t_dr6,           <':DR6='>
ef_text ef_t_pass,          <'EVENT:FIXTURE:PASS', 13, 10>
ef_text ef_t_pass_gp,       <'EVENT:FIXTURE:PASS:GP='>
ef_text ef_t_pass_ran,      <'EVENT:FIXTURE:PASS:RAN='>
ef_text ef_t_ran,           <':RAN='>
ef_text ef_t_fail_apicbase, <'EVENT:FIXTURE:FAIL:APICBASE', 13, 10>
ef_text ef_t_fail_soft,     <'EVENT:FIXTURE:FAIL:SOFT', 13, 10>
ef_text ef_t_fail_bp,       <'EVENT:FIXTURE:FAIL:BP', 13, 10>
ef_text ef_t_fail_ud,       <'EVENT:FIXTURE:FAIL:UD', 13, 10>
ef_text ef_t_fail_timer,    <'EVENT:FIXTURE:FAIL:TIMER', 13, 10>
ef_text ef_t_fail_icebp,    <'EVENT:FIXTURE:FAIL:ICEBP', 13, 10>
ef_text ef_t_fail_icebp_npf, <'EVENT:FIXTURE:FAIL:ICEBP-NPF', 13, 10>
ef_text ef_t_fail_step,     <'EVENT:FIXTURE:FAIL:STEP', 13, 10>
ef_text ef_t_fail_tpr,      <'EVENT:FIXTURE:FAIL:TPR', 13, 10>
ef_text ef_t_fail_tpr_npf,  <'EVENT:FIXTURE:FAIL:TPR-NPF', 13, 10>
ef_text ef_t_fail_pf,       <'EVENT:FIXTURE:FAIL:PF', 13, 10>
ef_text ef_t_fail_pf_npf,   <'EVENT:FIXTURE:FAIL:PF-NPF', 13, 10>
ef_text ef_t_fail_bp_pf,    <'EVENT:FIXTURE:FAIL:BP-PF', 13, 10>
ef_text ef_t_sites_rsm,     <'EVENT:FIXTURE:SITES:RSM='>
ef_text ef_t_site_rdpru,    <':RDPRU='>
ef_text ef_t_site_monitorx, <':MONITORX='>
ef_text ef_t_site_mwaitx,   <':MWAITX='>
ef_text ef_n_rsm,           <'RSM'>
ef_text ef_n_rdpru,         <'RDPRU'>
ef_text ef_n_monitorx,      <'MONITORX'>
ef_text ef_n_mwaitx,        <'MWAITX'>
ef_text ef_t_cpuid_ok,      <'EVENT:FIXTURE:CPUID:OK:EAX='>
ef_text ef_t_cpuid_fail,    <'EVENT:FIXTURE:CPUID:FAIL:EAX='>
ef_text ef_t_ebx,           <':EBX='>
ef_text ef_t_ecx,           <':ECX='>
ef_text ef_t_edx,           <':EDX='>
ef_text ef_t_fail_rsm,      <'EVENT:FIXTURE:FAIL:RSM', 13, 10>
ef_text ef_t_fail_rdpru,    <'EVENT:FIXTURE:FAIL:RDPRU', 13, 10>
ef_text ef_t_fail_monitorx, <'EVENT:FIXTURE:FAIL:MONITORX', 13, 10>
ef_text ef_t_fail_mwaitx,   <'EVENT:FIXTURE:FAIL:MWAITX', 13, 10>
ef_text ef_t_fail_cpuid,    <'EVENT:FIXTURE:FAIL:CPUID', 13, 10>
ef_text ef_t_edx_ok,        <'EVENT:FIXTURE:EDX:OK:EDX1='>
ef_text ef_t_edx_fail,      <'EVENT:FIXTURE:EDX:FAIL:EDX1='>
ef_text ef_t_edx81,         <':EDX81='>
ef_text ef_t_fail_edx,      <'EVENT:FIXTURE:FAIL:EDX', 13, 10>
ef_text ef_t_sites_step_cpuid, <'EVENT:FIXTURE:SITES:STEP-CPUID='>
ef_text ef_t_site_step_rdtsc, <':STEP-RDTSC='>
ef_text ef_t_site_ss_cpuid, <':SS-CPUID='>
ef_text ef_t_site_step_in,  <':STEP-IN='>
ef_text ef_n_step_cpuid,    <'STEP-CPUID'>
ef_text ef_n_step_rdtsc,    <'STEP-RDTSC'>
ef_text ef_n_step_in,       <'STEP-IN'>
ef_text ef_t_ss_cpuid_ok,   <'EVENT:FIXTURE:SSCPUID:OK:EAX='>
ef_text ef_t_ss_cpuid_fail, <'EVENT:FIXTURE:SSCPUID:FAIL:EAX='>
ef_text ef_t_fail_step_cpuid, <'EVENT:FIXTURE:FAIL:STEP-CPUID', 13, 10>
ef_text ef_t_fail_step_rdtsc, <'EVENT:FIXTURE:FAIL:STEP-RDTSC', 13, 10>
ef_text ef_t_fail_ss_cpuid, <'EVENT:FIXTURE:FAIL:SS-CPUID', 13, 10>
ef_text ef_t_fail_step_in,  <'EVENT:FIXTURE:FAIL:STEP-IN', 13, 10>
ef_text ef_t_sites_msr_addr, <'EVENT:FIXTURE:SITES:MSR-ADDR='>
ef_text ef_t_site_msr_pat,  <':MSR-PAT='>
ef_text ef_n_msr_addr,      <'MSR-ADDR'>
ef_text ef_n_msr_sfmask,    <'MSR-SFMASK'>
ef_text ef_n_msr_pat,       <'MSR-PAT'>
ef_text ef_t_msr_ok,        <'EVENT:FIXTURE:MSR:OK:CASE='>
ef_text ef_t_msr_fail,      <'EVENT:FIXTURE:MSR:FAIL:CASE='>
ef_text ef_t_old,           <':OLD='>
ef_text ef_t_read,          <':READ='>
ef_text ef_t_wrote,         <':WROTE='>
ef_text ef_t_fail_msr_addr, <'EVENT:FIXTURE:FAIL:MSR-ADDR', 13, 10>
ef_text ef_t_fail_msr_sfmask, <'EVENT:FIXTURE:FAIL:MSR-SFMASK', 13, 10>
ef_text ef_t_fail_msr_pat,  <'EVENT:FIXTURE:FAIL:MSR-PAT', 13, 10>
ef_text ef_t_sites_dr_compat, <'EVENT:FIXTURE:SITES:DR-COMPAT='>
ef_text ef_t_dr_ok,         <'EVENT:FIXTURE:DR:OK:CASE=DR-COMPAT'>
ef_text ef_t_dr_fail,       <'EVENT:FIXTURE:DR:FAIL:CASE=DR-COMPAT'>
ef_text ef_t_dr_gp,         <'EVENT:FIXTURE:DR:GP:CASE=DR-COMPAT'>
ef_text ef_t_dr_high,       <'-HIGH'>
ef_text ef_t_gps,           <':GPS='>
ef_text ef_t_dr7,           <':DR7='>
ef_text ef_t_rax,           <':RAX='>
ef_text ef_t_rcx,           <':RCX='>
ef_text ef_t_fail_dr_compat, <'EVENT:FIXTURE:FAIL:DR-COMPAT', 13, 10>
ef_text ef_t_fail_dr_high,  <'EVENT:FIXTURE:FAIL:DR-COMPAT-HIGH', 13, 10>
ef_text ef_t_sites_rf_gp,   <'EVENT:FIXTURE:SITES:RF-GP='>
ef_text ef_t_site_rf_msr,   <':RF-MSR='>
ef_text ef_t_site_rf_in,    <':RF-IN='>
ef_text ef_t_site_rf_pf,    <':RF-PF='>
ef_text ef_n_rf_gp,         <'RF-GP'>
ef_text ef_n_rf_msr,        <'RF-MSR'>
ef_text ef_n_rf_in,         <'RF-IN'>
ef_text ef_n_rf_pf,         <'RF-PF'>
ef_text ef_t_rf_control,    <'EVENT:FIXTURE:RF:CONTROL:IMAGE='>
ef_text ef_t_rf_ok,         <'EVENT:FIXTURE:RF:OK:CASE='>
ef_text ef_t_rf_fail,       <'EVENT:FIXTURE:RF:FAIL:CASE='>
ef_text ef_t_start,         <':START='>
ef_text ef_t_after,         <':AFTER='>
ef_text ef_t_faults,        <':FAULTS='>
ef_text ef_t_value,         <':VALUE='>
ef_text ef_t_fail_rf_gp,    <'EVENT:FIXTURE:FAIL:RF-GP', 13, 10>
ef_text ef_t_fail_rf_msr,   <'EVENT:FIXTURE:FAIL:RF-MSR', 13, 10>
ef_text ef_t_fail_rf_in,    <'EVENT:FIXTURE:FAIL:RF-IN', 13, 10>
ef_text ef_t_fail_rf_pf,    <'EVENT:FIXTURE:FAIL:RF-PF', 13, 10>
ef_text ef_t_reg_ok,        <'EVENT:FIXTURE:REG:OK:CASE='>
ef_text ef_t_reg_ran,       <'EVENT:FIXTURE:REG:RAN:CASE='>
ef_text ef_t_reg_fail,      <'EVENT:FIXTURE:REG:FAIL:CASE='>
ef_text ef_t_vec,           <':VEC='>
ef_text ef_t_site,          <':SITE='>
ef_text ef_t_cs,            <':CS='>
ef_text ef_t_flags,         <':FLAGS='>
ef_text ef_t_ss,            <':SS='>
ef_text ef_n_efer_svme,     <'EFER-SVME'>
ef_text ef_n_efer_sce,      <'EFER-SCE'>
ef_text ef_n_cr4_smep,      <'CR4-SMEP'>
ef_text ef_n_cr4_pae,       <'CR4-PAE'>
ef_text ef_n_cr4_tsd,       <'CR4-TSD'>
ef_text ef_n_tsd_cpl0,      <'TSD-CPL0'>
ef_text ef_n_tsd_cpl3,      <'TSD-CPL3'>
ef_text ef_n_cr4_tsd_off,   <'CR4-TSD-OFF'>
ef_text ef_n_tsc_cpl3,      <'TSC-CPL3'>
ef_text ef_n_apic_extd,     <'APIC-EXTD'>
ef_text ef_n_rdpmc_0,       <'RDPMC-0'>
ef_text ef_n_rdpmc_4,       <'RDPMC-4'>
ef_text ef_n_pce_off,       <'PCE-OFF'>
ef_text ef_n_cr4_pce,       <'CR4-PCE'>
ef_text ef_n_pce_on,        <'PCE-ON'>
ef_text ef_n_svm_cpl3,      <'SVM-CPL3'>
ef_text ef_n_invlpgb,       <'INVLPGB'>
ef_text ef_n_invpcid,       <'INVPCID'>
ef_text ef_n_tlbsync,       <'TLBSYNC'>
ef_text ef_t_fail_efer_svme, <'EVENT:FIXTURE:FAIL:EFER-SVME', 13, 10>
ef_text ef_t_fail_efer_sce, <'EVENT:FIXTURE:FAIL:EFER-SCE', 13, 10>
ef_text ef_t_fail_cr4_smep, <'EVENT:FIXTURE:FAIL:CR4-SMEP', 13, 10>
ef_text ef_t_fail_cr4_pae,  <'EVENT:FIXTURE:FAIL:CR4-PAE', 13, 10>
ef_text ef_t_fail_cr4_tsd,  <'EVENT:FIXTURE:FAIL:CR4-TSD', 13, 10>
ef_text ef_t_fail_tsd_cpl0, <'EVENT:FIXTURE:FAIL:TSD-CPL0', 13, 10>
ef_text ef_t_fail_tsd_cpl3, <'EVENT:FIXTURE:FAIL:TSD-CPL3', 13, 10>
ef_text ef_t_fail_cr4_tsd_off, <'EVENT:FIXTURE:FAIL:CR4-TSD-OFF', 13, 10>
ef_text ef_t_fail_tsc_cpl3, <'EVENT:FIXTURE:FAIL:TSC-CPL3', 13, 10>
ef_text ef_t_fail_apic_extd, <'EVENT:FIXTURE:FAIL:APIC-EXTD', 13, 10>
ef_text ef_t_fail_rdpmc_0,  <'EVENT:FIXTURE:FAIL:RDPMC-0', 13, 10>
ef_text ef_t_fail_rdpmc_4,  <'EVENT:FIXTURE:FAIL:RDPMC-4', 13, 10>
ef_text ef_t_fail_pce_off,  <'EVENT:FIXTURE:FAIL:PCE-OFF', 13, 10>
ef_text ef_t_fail_cr4_pce,  <'EVENT:FIXTURE:FAIL:CR4-PCE', 13, 10>
ef_text ef_t_fail_pce_on,   <'EVENT:FIXTURE:FAIL:PCE-ON', 13, 10>
ef_text ef_t_fail_svm_cpl3, <'EVENT:FIXTURE:FAIL:SVM-CPL3', 13, 10>
ef_text ef_t_fail_invlpgb,  <'EVENT:FIXTURE:FAIL:INVLPGB', 13, 10>
ef_text ef_t_fail_invpcid,  <'EVENT:FIXTURE:FAIL:INVPCID', 13, 10>
ef_text ef_t_fail_tlbsync,  <'EVENT:FIXTURE:FAIL:TLBSYNC', 13, 10>
ef_text ef_t_fail_entry,    <'EVENT:FIXTURE:FAIL:ENTRY', 13, 10>
ef_text ef_t_fail_trap,     <'EVENT:FIXTURE:FAIL:TRAP:S0='>
ef_text ef_t_s1,            <':S1='>
ef_text ef_t_s2,            <':S2='>
ef_text ef_t_negative,      <'EVENT:FIXTURE:NEGATIVE:APICBASE:CLEAR-ENABLE', 13, 10>
ef_text ef_t_fail_negative, <'EVENT:FIXTURE:FAIL:NEGATIVE', 13, 10>
EfEnd LABEL BYTE
IF (EfEnd - EfStart) GT EF_BLOB_MAX
    .ERR <EVENT FIXTURE BLOB TOO LARGE: EfStart to EfEnd must end inside the 2 MiB block (EF_BLOB_MAX)>
ENDIF

; Host-side descriptor, not copied into the guest: the IDT gates
; event_fixture_build installs, as pairs of doublewords {vector, handler
; offset from EfStart}. Vector FFFFFFFFh is the gate of every vector that
; has no pair of its own.
    ALIGN 4
EfGates LABEL DWORD
    dd EF_VEC_DB,    EfDb - EfStart
    dd EF_VEC_PF + EF_GATE_IST1, EfPf - EfStart
    dd EF_VEC_GP,    EfGp - EfStart
    dd EF_VEC_BP,    EfTrapStyle - EfStart
    dd EF_VEC_UD,    EfUd - EfStart
    dd EF_VEC_SOFT,  EfTrapStyle - EfStart
    dd EF_VEC_TIMER, EfTimer - EfStart
    dd 0FFFFFFFFh,   EfTrap - EfStart
EfGatesEnd LABEL DWORD
; Host-side too, for the host test to compare with event_fixture.h and with
; the blob: the bound this file assembled against, where its code ends, and
; how far before EfStart it expects the TSS page.
EfBlobMax dd EF_BLOB_MAX
EfCodeBytes dd ef_code_end - EfStart
EfTssBack dd -EF_TSS_OFFSET

; =====================================================================
; Interrupt-shadow guest (build.cmd l1-stock-uefi <debug|release>
; event-fixture-sti; event_fixture.h EF_MODE_STI). A second blob,
; EfStiStart..EfStiEnd, with its own gate table: event_fixture.h loads it in
; place of the one above, from the same first page, with the same tables,
; stack and trap pages. It shares no code with the first blob.
;
; What it makes the board do (AMD64 APM Vol. 2, 24593 r3.46). The board maps
; guest DRAM writable and not executable and admits a page for execution at
; the first fetch from it (stock_lazy_exec_page). An instruction that crosses
; into such a page takes a nested page fault on the second page with its own
; RIP on the first: EXITINFO1 = present + code read + final translation,
; EXITINFO2 = the base of the second page (15.25.7). The instruction after
; an STI executes in the interrupt shadow, which the #VMEXIT saves in VMCB
; 068h bit 0 and the next VMRUN loads again (15.21.5; Vol. 3, STI). The
; guest puts the two together, behind an access to the xAPIC page of the
; kind an interrupt epilogue makes before it enables interrupts again:
;   PLAIN       crossing MOV RAX,imm64; no shadow, no device. Control: the
;               crossing alone
;   STI-WRITE   MOV [xAPIC EOI],EAX; STI; crossing MOV RAX,imm64. The store
;               is emulated to its end before the STI (stock_mmio_exit.h);
;               the fetch fault is then taken in the shadow
;   STI-READ    the same after MOV ECX,[xAPIC version]
;   STI-STORE   STI; MOV [page],EAX to a page the board holds read+execute:
;               the write fault of stock_lazy_write_page in the shadow
;   STI-IRQ     the xAPIC timer vector is made pending with IF = 0; then
;               STI; crossing MOV RAX,imm64; CLI. The vector may be taken
;               only after the MOV, the instruction the shadow covers, so
;               its handler must see the address of the CLI as return RIP.
;               This is the case that shows the shadow outliving the
;               restart: a board that cleared VMCB 068h, or an outer
;               hypervisor that ignored it at VMRUN, delivers the vector
;               before the MOV, and the first four cases would not notice
;   MMIO-WRITE  a MOV [xAPIC EOI],EAX that itself crosses the boundary, no
;               shadow. Control: the emulation of a crossing instruction
;   MMIO-READ   the same for MOV ECX,[xAPIC version]
; Then three faults with RFLAGS.TF set, no shadow. An IRETQ loads TF, so the
; one #DB is due after the instruction it returns to (13.1.4):
;   STEP-FETCH  that instruction is the RET of a page never fetched from
;   STEP-STORE  it stores to that page, which is read+execute by then
;   STEP-PUSH   it is a NOP, and the stack is the end of a read+execute page:
;               the push of the #DB frame faults, inside the delivery
; Each must enter the #DB handler once, with the address after the
; instruction and DR6.BS. All at CPL 0: the owners take CPL 3 the same way,
; and a user program that a debugger steps meets the first two.
; A board whose lazy owners refuse a fault taken in an interrupt shadow
; stops at STI-WRITE with its NESTED PAGE FAULT stop; PLAIN has passed by
; then. One whose owners refuse RFLAGS.TF stops so at STEP-FETCH, after
; MMIO-READ has passed.
;
; STI-IRQ on the board (stock_event.h). While the vector is pending and
; IF = 0 the event layer requests the VINTR window (15.13.5). The fetch
; fault of the MOV exits with the shadow set; the event layer accepts no
; vector inside a shadow and keeps the window. After the MOV the processor
; takes the VINTR intercept (EXITCODE 64h) at the CLI, the next entry arms
; the vector as V_IRQ (15.21.4) and the processor delivers it there. The
; board prints no line for the window or for that exit.
;
; Stubs. Six 21-byte stubs are copied into the trap pages before any of
; them is fetched from, one per page boundary, bytes 0..13 at offsets
; FF2h..FFFh of page n and bytes 14..20 at offsets 0..6 of page n + 1:
;   0..5    six bytes: a NOP or the xAPIC access before the STI
;   6..7    a two-byte NOP
;   8       STI or NOP; page offset FFAh
;   9..     the crossing instruction; page offset FFBh, so five of its bytes
;           are on page n. MOV RAX,imm64 is 10 bytes; the crossing xAPIC
;           access is 6 and MOV EAX,imm32 follows it
;   19      CLI or NOP, at offset 5 of page n + 1; MOV EAX,imm32 ends here
;   20      RET
; Each stub is called with EAX = ECX = 0 and returns a marker in RAX, and
; in ECX the xAPIC version where it read it. The stub of case n is entered
; on trap page n: page 0 has never been fetched from, pages 1..5 were by the
; tail of the stub before, so every crossing is the first fetch from the
; second page and the only fetch fault of its case. STI-STORE stores to
; trap page 0, which PLAIN has made read+execute by then.
; Apart from STI-IRQ no interrupt is pending at any STI: the timer is the
; only source this guest ever unmasks, as a one-shot that STI-IRQ consumes.
;
; Entry (set by event_fixture_build; not a callable procedure): as for
; EfStart above, with RCX = 3 and at least 9 trap pages.
; Register use: RBX xAPIC base, R14 first trap page, R10 trap page of the
; current stub, R12/R13 case record and count, EBP nonzero once a case has
; failed; in STI-IRQ and the STEP cases also R11D = entries of the handler and
; RDI = the RIP the processor pushed for it; in the STEP cases R8 = DR6 as the
; handler read it and R15 = the boot RSP. Clobbers every other general register.
; Never returns: every path ends in efs_halt (CLI, timer masked, TPR class
; 15, HLT), the board's "GUEST HLT" stop.
; Position independent: relative branches and RIP-relative data only.
; Size: as "Size" of the first blob. EfStiStart first calls efs_touch_all,
; so every page that holds this blob's code is fetched in the entry state
; and the only fetch faults of a case are the ones its stub is about.
;
; Serial lines, each ended by CR LF (hex fields are 16 upper-case digits):
;   EVENT:FIXTURE:STI:SITES:FIRST=<a>:STORE=<a>     address of the crossing
;       instruction of PLAIN (those of STI-WRITE, STI-READ, STI-IRQ,
;       MMIO-WRITE and MMIO-READ follow at 1000h each) and of the store of
;       STI-STORE
;   EVENT:FIXTURE:STI:OK:CASE=<PLAIN|STI-WRITE|STI-READ|STI-STORE|STI-IRQ
;       |MMIO-WRITE|MMIO-READ|STEP-FETCH|STEP-STORE|STEP-PUSH>
;   EVENT:FIXTURE:STI:FAIL:CASE=<..>:RAX=<returned>:WANT=<..>:RCX=<returned>
;       :WANT=<..>              STI-STORE: RAX = the doubleword read back
;   EVENT:FIXTURE:STI:FAIL:CASE=STI-IRQ:COUNT=<handler entries>:RIP=<pushed>
;       :WANT=<address of the CLI>:RAX=<returned>:WANT=<..>
;       RIP = WANT - 10 is the crossing MOV itself: taken inside the shadow
;   EVENT:FIXTURE:STI:FAIL:CASE=STI-IRQ:NO-VECTOR    the timer vector never
;       showed in IRR; the stub was not run
;   EVENT:FIXTURE:STI:FAIL:CASE=<STEP-..>:COUNT=<handler entries>:RIP=<pushed>
;       :WANT=<..>:DR6=<read by the handler>:WANT=<..>
;   EVENT:FIXTURE:STI:PASS      every case passed
;   EVENT:FIXTURE:STI:FAIL      at least one case failed
;   EVENT:FIXTURE:STI:FAIL:ENTRY                 wrong mode or too few trap pages
;   EVENT:FIXTURE:STI:FAIL:TRAP:S0=<[RSP]>:S1=<[RSP+8]>:S2=<[RSP+10h]>
;       a vector other than the timer's and #DB; S0 is the error code or the RIP

PUBLIC EfStiStart, EfStiEnd, EfStiGates, EfStiGatesEnd, EfStiStubs, EfStiStoreSite

EFS_MODE        EQU 3              ; event_fixture.h EF_MODE_STI
EFS_TRAP_PAGES  EQU 9              ; six boundaries: pages 0..6; two for the STEP cases
EFS_DR6_STEP    EQU 0FFFF4FF0h     ; BS and the bits that read as one
EFS_TF          EQU 100h
EFS_STUBS       EQU 6
EFS_STUB_BYTES  EQU 21
EFS_STUB_AT     EQU 0FF2h          ; page offset of a stub's first byte
EFS_CROSS_AT    EQU 0FFBh          ; page offset of its crossing instruction
EFS_AFTER_AT    EQU 1005h          ; the byte after a crossing MOV RAX,imm64
EFS_STORE_AT    EQU 800h           ; address stored to, from the first trap page
EFS_APIC_EOI    EQU 0B0h
EFS_APIC_VERSION EQU 30h
EFS_APIC_IRR    EQU 220h           ; IRR of vectors 40h..5Fh
EFS_VERSION     EQU 00050014h      ; what the board's xAPIC reads there (stock_xapic.h)
EFS_VEC_TIMER   EQU 42h
EFS_TIMER_NS    EQU 100000         ; one-shot count; one tick per nanosecond at divide-by-1
EFS_WAIT_LIMIT  EQU 100000         ; reads of IRR before STI-IRQ gives up
EFS_RAX_PLAIN   EQU 0A1A2A3A4A5A6A7A8h
EFS_RAX_WRITE   EQU 0B1B2B3B4B5B6B7B8h
EFS_RAX_READ    EQU 0C1C2C3C4C5C6C7C8h
EFS_RAX_IRQ     EQU 09192939495969798h
EFS_EAX_MMIO_WRITE EQU 0D1D2D3D4h
EFS_EAX_MMIO_READ  EQU 0E1E2E3E4h
EFS_STORE_VALUE EQU 0F1F2F3F4h

efs_say MACRO name             ;; clobbers RAX, RCX, RDX, RSI
    lea rsi, name
    mov ecx, name&_len
    call efs_print
ENDM

efs_store MACRO register, value ;; 32-bit store to an xAPIC register; clobbers RAX, RDX
    mov edx, register
    mov eax, value
    call efs_apic
ENDM

;; One case record: the RAX and RCX its stub must return, then its name.
efs_case MACRO want_rax, want_rcx, string
    LOCAL first, last
    dq want_rax, want_rcx
    db last - first
first db string
last LABEL BYTE
ENDM

;; Go to `site` with RFLAGS.TF set and RSP = `stack`, by an IRETQ whose frame
;; lies on the boot stack. No handler has run yet: R11D, RDI and R8 are zero.
;; Clobbers RDX.
efs_step MACRO site, stack
    xor r11d, r11d
    xor edi, edi
    xor r8d, r8d
    mov rdx, stack
    push EF_SEL_DATA
    push rdx
    pushfq
    or qword ptr [rsp], EFS_TF
    push EF_SEL_CODE64
    lea rdx, site
    push rdx
    iretq
ENDM

ef_touch_origin TEXTEQU <EfStiStart>
ef_touch_base = ef_touches
EfStiStart LABEL BYTE
    cld
    call efs_touch_all          ; every page with code, in the entry state
    mov r14, rsi
    mov r10, rsi
    xor ebp, ebp
    cmp ecx, EFS_MODE
    jne efs_bad_entry
    cmp edi, EFS_TRAP_PAGES
    jb efs_bad_entry

    ; Every stub is in place before the first fetch from a trap page, so
    ; no store of this copy meets a page the board holds read+execute.
    lea rsi, EfStiStubs
    lea rdi, [r10+EFS_STUB_AT]
    mov edx, EFS_STUBS
efs_copy:
    mov ecx, EFS_STUB_BYTES
    rep movsb
    add rdi, 1000h - EFS_STUB_BYTES
    dec edx
    jnz efs_copy

    efs_say efs_t_sites
    lea rax, [r14+EFS_CROSS_AT]
    call efs_hex
    efs_say efs_t_site_store
    lea rax, EfStiStoreSite
    call efs_hex
    call efs_crlf

    lea r12, efs_cases
    mov r13d, 3                 ; PLAIN, STI-WRITE, STI-READ
    call efs_run

    ; ---- STI-STORE: a store in the shadow to a read+execute page ----
    mov eax, EFS_STORE_VALUE
    sti                         ; shadow: nothing is taken before the store
EfStiStoreSite LABEL BYTE
    mov dword ptr [r14+EFS_STORE_AT], eax
    cli
    mov r8d, dword ptr [r14+EFS_STORE_AT]
    xor r9d, r9d
    lea r12, efs_case_store
    call efs_verdict

    ; ---- STI-IRQ: a pending vector may be taken only after the crossing
    ; instruction that follows the STI ----
    lea r12, efs_case_irq
    efs_store 0F0h, 1FFh        ; SVR: software enable, spurious vector FFh
    efs_store 3E0h, 0Bh         ; divide configuration: by 1
    efs_store 320h, EFS_VEC_TIMER   ; LVT timer: one-shot, not masked
    efs_store 380h, EFS_TIMER_NS    ; initial count: starts the one-shot; IF = 0
    mov r8d, EFS_WAIT_LIMIT
efs_irq_wait:                   ; each read is an exit, so the board's clock advances
    mov ecx, dword ptr [rbx+EFS_APIC_IRR]
    test ecx, 1 SHL (EFS_VEC_TIMER AND 1Fh)
    jnz efs_irq_pending
    dec r8d
    jnz efs_irq_wait
    mov ebp, 1
    efs_say efs_t_fail
    call efs_name
    efs_say efs_t_no_vector
    call efs_crlf
    jmp efs_irq_done
efs_irq_pending:
    xor r11d, r11d
    xor edi, edi
    xor ecx, ecx
    sub eax, eax
    lea rdx, [r10+EFS_STUB_AT]
    call rdx                    ; STI; crossing MOV; CLI; RET
    mov r8, rax
    lea r9, [r10+EFS_AFTER_AT]  ; the CLI: the first boundary outside the shadow
    cmp r11d, 1
    jne efs_irq_bad
    cmp rdi, r9
    jne efs_irq_bad
    cmp r8, [r12]
    jne efs_irq_bad
    efs_say efs_t_ok
    call efs_name
    call efs_crlf
    jmp efs_irq_done
efs_irq_bad:
    mov ebp, 1
    efs_say efs_t_fail
    call efs_name
    efs_say efs_t_count
    mov eax, r11d
    call efs_hex
    efs_say efs_t_rip
    mov rax, rdi
    call efs_hex
    efs_say efs_t_want
    mov rax, r9
    call efs_hex
    efs_say efs_t_rax
    mov rax, r8
    call efs_hex
    efs_say efs_t_want
    mov rax, [r12]
    call efs_hex
    call efs_crlf
efs_irq_done:
    add r10, 1000h

    lea r12, efs_cases_mmio
    mov r13d, 2                 ; MMIO-WRITE, MMIO-READ
    call efs_run

    ; ---- STEP-FETCH: the stepped instruction is the RET of a fresh page ----
    lea r10, [r14+7000h]
    mov r15, rsp
    lea r12, efs_cases_step
    lea r9, efs_step_fetch_after
    push r9                     ; the RET takes it
    efs_step [r10], rsp
efs_step_fetch_after:
    call efs_step_verdict

    ; ---- STEP-STORE: it stores to that page, now read+execute ----
    lea r9, efs_step_store_after
    efs_step efs_step_store, r15
efs_step_store:
    mov dword ptr [r10+EFS_STORE_AT], eax
efs_step_store_after:
    call efs_step_verdict

    ; ---- STEP-PUSH: the frame of the #DB goes to a read+execute page ----
    add r10, 1000h
    call r10                    ; its RET: the page is read+execute
    lea r9, efs_step_push_after
    lea rcx, [r10+1000h]
    efs_step efs_step_push, rcx
efs_step_push:
    nop
efs_step_push_after:
    mov rsp, r15
    call efs_step_verdict

    test ebp, ebp
    jnz short efs_failed
    efs_say efs_t_pass
    jmp short efs_halt
efs_failed:
    efs_say efs_t_fail_any
    jmp short efs_halt

efs_bad_entry:
    efs_say efs_t_fail_entry
    ; fall through

; Final stop. In: RBX = xAPIC base, a usable stack. As ef_halt of the first
; blob: timer masked, task priority class 15, so no vector can wake the HLT.
efs_halt:
    cli
    efs_store 320h, 10000h      ; LVT timer masked
    mov eax, 0Fh
    mov cr8, rax
    hlt
    jmp efs_halt

; Run R13D stubs. In: R12 = first case record, R13D = count > 0, R10 = trap
; page the first of them starts on, RBX = xAPIC base. Each stub is called
; with EAX = ECX = 0, with the status flags as SUB leaves them (ZF and PF
; set, the others clear) and with IF = 0. Out: R10 and R12 advanced past
; the cases run, EBP = 1 if one failed. Clobbers RAX, RCX, RDX, RSI, R8, R9,
; R13.
efs_run:
    xor ecx, ecx
    sub eax, eax
    lea rdx, [r10+EFS_STUB_AT]
    call rdx
    mov r8, rax
    mov r9, rcx
    call efs_verdict
    movzx eax, byte ptr [r12+16]
    lea r12, [r12+rax+17]
    add r10, 1000h
    dec r13d
    jnz efs_run
    ret

; Print the line of one case. In: R12 = its record, R8 = RAX and R9 = RCX
; its stub returned. Out: EBP = 1 if they are not the recorded ones.
; Clobbers RAX, RCX, RDX, RSI.
efs_verdict:
    cmp r8, [r12]
    jne short efs_verdict_bad
    cmp r9, [r12+8]
    jne short efs_verdict_bad
    efs_say efs_t_ok
    call efs_name
    jmp efs_crlf
efs_verdict_bad:
    mov ebp, 1
    efs_say efs_t_fail
    call efs_name
    efs_say efs_t_rax
    mov rax, r8
    call efs_hex
    efs_say efs_t_want
    mov rax, [r12]
    call efs_hex
    efs_say efs_t_rcx
    mov rax, r9
    call efs_hex
    efs_say efs_t_want
    mov rax, [r12+8]
    call efs_hex
    jmp efs_crlf

; Print the line of one STEP case. In: R12 = its record, R9 = the RIP the #DB
; must have pushed, R11D, RDI and R8 as EfStiDb left them. Out: R12 = the next
; record, EBP = 1 if the case failed. Clobbers RAX, RCX, RDX, RSI.
efs_step_verdict:
    cmp r11d, 1
    jne short efs_step_bad
    cmp rdi, r9
    jne short efs_step_bad
    cmp r8, [r12]
    jne short efs_step_bad
    efs_say efs_t_ok
    call efs_name
    jmp efs_step_next
efs_step_bad:
    mov ebp, 1
    efs_say efs_t_fail
    call efs_name
    efs_say efs_t_count
    mov eax, r11d
    call efs_hex
    efs_say efs_t_rip
    mov rax, rdi
    call efs_hex
    efs_say efs_t_want
    mov rax, r9
    call efs_hex
    efs_say efs_t_dr6
    mov rax, r8
    call efs_hex
    efs_say efs_t_want
    mov rax, [r12]
    call efs_hex
efs_step_next:
    movzx eax, byte ptr [r12+16]
    lea r12, [r12+rax+17]
    jmp efs_crlf

efs_name:                       ; In: R12 = case record. Clobbers RAX, RCX, RDX, RSI
    lea rsi, [r12+17]
    movzx ecx, byte ptr [r12+16]
    jmp efs_print

efs_crlf:                       ; Clobbers RAX, RDX
    mov edx, 3F8h
    mov al, 13
    out dx, al
    mov al, 10
    out dx, al
    ret

; In: RSI = text, ECX = length > 0, DF = 0. Clobbers RAX, RCX, RDX, RSI.
efs_print:
    mov edx, 3F8h
efs_print_next:
    lodsb
    out dx, al
    dec ecx
    jnz efs_print_next
    ret

; In: RAX = value, printed as 16 hex digits. Clobbers RAX, RCX, RDX, RSI.
efs_hex:
    mov rsi, rax
    mov ecx, 16
    mov edx, 3F8h
efs_hex_next:
    rol rsi, 4
    mov eax, esi
    and eax, 0Fh
    cmp al, 10
    jb short efs_hex_decimal
    add al, 7
efs_hex_decimal:
    add al, 30h
    out dx, al
    dec ecx
    jnz efs_hex_next
    ret

; In: RBX = xAPIC base, EDX = register offset, EAX = value. One MOV
; [base+index], r32, the form EfApicStore of the first blob uses and the
; board's MMIO emulation decodes. Preserves every register.
efs_apic:
    mov dword ptr [rbx+rdx], eax
    ret

; Vector 42h, the xAPIC timer of STI-IRQ. Entered through an interrupt gate
; with IF = 0 on the boot stack; [RSP] is the pushed RIP. Counts its entry
; in R11D, records that RIP in RDI and writes end of interrupt. Preserves
; every other register.
EfStiTimer LABEL BYTE
    inc r11d
    mov rdi, [rsp]
    push rax
    push rdx
    efs_store EFS_APIC_EOI, 0
    pop rdx
    pop rax
    iretq

; Every other vector: report the top of the frame and stop. Entered through
; an interrupt gate with IF = 0 on the stack that was current at the event.
EfStiTrap LABEL BYTE
    mov r8, [rsp]
    mov r9, [rsp+8]
    mov r11, [rsp+10h]
    efs_say efs_t_fail_trap
    mov rax, r8
    call efs_hex
    efs_say efs_t_s1
    mov rax, r9
    call efs_hex
    efs_say efs_t_s2
    mov rax, r11
    call efs_hex
    call efs_crlf
    jmp efs_halt

; Vector 1, the #DB of the STEP cases. Entered with IF = TF = 0; [RSP] is the
; pushed RIP, [RSP+10h] the pushed RFLAGS. Counts its entry in R11D, records
; that RIP in RDI and DR6 in R8, ends the stepping in the pushed RFLAGS and
; writes DR6 back without BS, which the processor never clears (13.1.1.3).
EfStiDb LABEL BYTE
    inc r11d
    mov rdi, [rsp]
    and qword ptr [rsp+10h], NOT EFS_TF
    push rax
    mov rax, dr6
    mov r8, rax
    btr eax, 14
    mov dr6, rax
    pop rax
    iretq

; The touch pass of this blob (ef_touch_all of the first). Called once,
; first thing at EfStiStart, on the boot stack with IF = 0, TF = 0 and no
; interrupt shadow. Changes no register and no flag.
efs_touch_all:
    ef_touch_calls
    ret

; The stubs, in the order of the trap pages they start on. Data here: only
; the copies in the trap pages execute. Written as bytes because the layout
; above depends on every length (the assembler would shorten the
; displacement 30h).
EfStiStubs LABEL BYTE
    ; PLAIN
    db 66h, 0Fh, 1Fh, 44h, 00h, 00h         ; NOP WORD PTR [RAX+RAX+0]
    db 66h, 90h                             ; NOP
    db 90h                                  ; NOP
    db 48h, 0B8h                            ; MOV RAX, imm64
    dq EFS_RAX_PLAIN
    db 90h                                  ; NOP
    db 0C3h                                 ; RET
    ; STI-WRITE
    db 89h, 83h                             ; MOV [RBX+disp32], EAX
    dd EFS_APIC_EOI
    db 66h, 90h
    db 0FBh                                 ; STI
    db 48h, 0B8h
    dq EFS_RAX_WRITE
    db 0FAh                                 ; CLI
    db 0C3h
    ; STI-READ
    db 8Bh, 8Bh                             ; MOV ECX, [RBX+disp32]
    dd EFS_APIC_VERSION
    db 66h, 90h
    db 0FBh
    db 48h, 0B8h
    dq EFS_RAX_READ
    db 0FAh
    db 0C3h
    ; STI-IRQ: the timer vector is pending when the STI executes
    db 66h, 0Fh, 1Fh, 44h, 00h, 00h
    db 66h, 90h
    db 0FBh                                 ; STI
    db 48h, 0B8h                            ; in the shadow: nothing may be taken before it
    dq EFS_RAX_IRQ
    db 0FAh                                 ; CLI: the vector is taken here, before it executes
    db 0C3h
    ; MMIO-WRITE
    db 66h, 0Fh, 1Fh, 44h, 00h, 00h
    db 66h, 90h
    db 90h
    db 89h, 83h                             ; MOV [RBX+disp32], EAX: one byte on the next page
    dd EFS_APIC_EOI
    db 0B8h                                 ; MOV EAX, imm32
    dd EFS_EAX_MMIO_WRITE
    db 0C3h
    ; MMIO-READ
    db 66h, 0Fh, 1Fh, 44h, 00h, 00h
    db 66h, 90h
    db 90h
    db 8Bh, 8Bh                             ; MOV ECX, [RBX+disp32]: one byte on the next page
    dd EFS_APIC_VERSION
    db 0B8h
    dd EFS_EAX_MMIO_READ
    db 0C3h

efs_cases LABEL BYTE
    efs_case EFS_RAX_PLAIN, 0, <'PLAIN'>
    efs_case EFS_RAX_WRITE, 0, <'STI-WRITE'>
    efs_case EFS_RAX_READ, EFS_VERSION, <'STI-READ'>
efs_cases_mmio LABEL BYTE
    efs_case EFS_EAX_MMIO_WRITE, 0, <'MMIO-WRITE'>
    efs_case EFS_EAX_MMIO_READ, EFS_VERSION, <'MMIO-READ'>
efs_cases_step LABEL BYTE
    efs_case EFS_DR6_STEP, 0, <'STEP-FETCH'>
    efs_case EFS_DR6_STEP, 0, <'STEP-STORE'>
    efs_case EFS_DR6_STEP, 0, <'STEP-PUSH'>
efs_case_store LABEL BYTE
    efs_case EFS_STORE_VALUE, 0, <'STI-STORE'>
efs_case_irq LABEL BYTE
    efs_case EFS_RAX_IRQ, 0, <'STI-IRQ'>

ef_text efs_t_sites,        <'EVENT:FIXTURE:STI:SITES:FIRST='>
ef_text efs_t_site_store,   <':STORE='>
ef_text efs_t_ok,           <'EVENT:FIXTURE:STI:OK:CASE='>
ef_text efs_t_fail,         <'EVENT:FIXTURE:STI:FAIL:CASE='>
ef_text efs_t_rax,          <':RAX='>
ef_text efs_t_rcx,          <':RCX='>
ef_text efs_t_want,         <':WANT='>
ef_text efs_t_count,        <':COUNT='>
ef_text efs_t_rip,          <':RIP='>
ef_text efs_t_dr6,          <':DR6='>
ef_text efs_t_no_vector,    <':NO-VECTOR'>
ef_text efs_t_pass,         <'EVENT:FIXTURE:STI:PASS', 13, 10>
ef_text efs_t_fail_any,     <'EVENT:FIXTURE:STI:FAIL', 13, 10>
ef_text efs_t_fail_entry,   <'EVENT:FIXTURE:STI:FAIL:ENTRY', 13, 10>
ef_text efs_t_fail_trap,    <'EVENT:FIXTURE:STI:FAIL:TRAP:S0='>
ef_text efs_t_s1,           <':S1='>
ef_text efs_t_s2,           <':S2='>
EfStiEnd LABEL BYTE
IF (EfStiEnd - EfStiStart) GT EF_BLOB_MAX
    .ERR <EVENT FIXTURE BLOB TOO LARGE: EfStiStart to EfStiEnd must end inside the 2 MiB block (EF_BLOB_MAX)>
ENDIF

; Host-side descriptor of this blob, as EfGates is of the first: the timer
; vector reaches EfStiTimer, #DB EfStiDb, every other vector EfStiTrap.
    ALIGN 4
EfStiGates LABEL DWORD
    dd EFS_VEC_TIMER, EfStiTimer - EfStiStart
    dd 0FFFFFFFFh,   EfStiTrap - EfStiStart
    dd EF_VEC_DB,    EfStiDb - EfStiStart
EfStiGatesEnd LABEL DWORD
END
