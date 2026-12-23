option casemap:none

; Fixture guest for two and more virtual processors (vCPUs) on the stock
; board. smp_fixture.h copies SfStart..SfEnd into guest pages, starts vCPU 0
; at SfStart in 64-bit mode and writes the two start pages through which the
; guest starts vCPU 1. Everything else is the stock board: its exit handlers,
; nested page table policy, message router, emulated COM1 and local APICs.
;
; The guest reads the vCPU count n from CPUID Fn0000_0001_EBX[23:16]. It uses
; vCPU 0 and vCPU 1; vCPUs 2 to n-1 are never started. The APIC ID that does
; not exist is n; when n is 255 that value is the broadcast destination and
; the cases that need an absent ID are skipped with a line.
;
; Parts, each with one verdict line:
;   1 IDENTITY  APIC ID register, CPUID leaf 1 EBX and MSR 1Bh on both vCPUs.
;               vCPU 0's values are read first and printed (ID0 line); the
;               verdict follows the start of vCPU 1.
;   2 START     INIT, STARTUP and a second STARTUP with another vector to APIC
;               ID 1. vCPU 1 must arrive once, through the first vector.
;   3 MESSAGES  fixed, self and all excluding self (each from either vCPU),
;               lowest priority
;               with the task priorities set so that AMD APM vol. 2 section
;               16.6.2 names the winner, and NMIs: two sent back to back and a
;               third while the first one's handler is running. The handler
;               must be entered twice and never nested.
;   4 HALT      HLT with IF = 1 and no timer, woken by a message; CLI; HLT, not
;               woken by a fixed message and woken by an NMI; a halted vCPU
;               woken by its own timer while the other one runs a loop that
;               never exits.
;   5 NOVCPU    a fixed message to APIC ID n: nothing happens (the board prints
;               its NO SUCH VCPU drop).
;   6 CLOCK     a token handed between the vCPUs, each TSC read compared with
;               the other's last one.
;   7 REGS      both vCPUs hold different patterns in the 16 general registers,
;               XMM0 to XMM15 and the status flags across exits. Only vCPU 0
;               makes a first fetch from a page here, and then stores into it:
;               between its start and part 12 vCPU 1 never changes the nested
;               table, so that the board's table stops and their lines name
;               vCPU 0 as the one that changes it.
;   8 SPIN      "spin and touch": vCPU 1 runs a loop that cannot exit while
;               vCPU 0 makes the first fetch from a page. vCPU 1 holds the
;               patterns of part 7 in its registers across that loop, so the
;               exit of the board's kick is checked as well, and that the
;               kick reached vCPU 1 as no NMI.
;  11 REALGP    judged right after part 2: the first start of vCPU 1 writes EFER
;               with SVME set while it is in real mode (smp_fixture.h, "The #GP
;               in real mode"). Its #GP handler must run once with a frame of
;               three words, IP, CS and FLAGS, and no error code: SP six bytes
;               below where it was, IP at the WRMSR, FLAGS as before it, and
;               EFER as before it.
;  12 APSTART   vCPU 1 is started twice more, on two pages that nobody has
;               executed: real-mode code on a page below 1 MiB, then 32-bit and
;               64-bit code on a page above (smp_fixture.h, "Fresh pages"). The
;               first INIT meets it at its last HLT, the second in the loop
;               that waits for a command. The second start also stores into
;               its own page before 64-bit mode.
;               What the board admitted for this is in its line
;               HV:SMP:APSTART:VCPU=, which a guest cannot read. The images
;               apstart-high, apstart-real, apstart-pages and apstart-io have
;               this guest and other pages, and the board must stop in the
;               first of these starts.
; Parts 9 and 10 exist only with SMP_FIXTURE_FEXIT. The guest stops at the
; first part that fails.
;
; SMP_FIXTURE_FEXIT (ml64 /DSMP_FIXTURE_FEXIT, the images with +forced-exit
; except the absent and the storm one) adds two parts behind part 8. Only a
; board that ends a guest run by itself can pass them, so no other image has
; them:
;   9 COMPUTE   both vCPUs run loops that never exit, each until its own timer
;               has interrupted it, several times.
;  10 RTC       the periodic interrupt of the RTC goes to vCPU 1 while both
;               vCPUs run loops that never exit. Its handler does not read
;               register C: the board raises every edge without that.
; Their loops are bounded by a count of turns (SF_NOEXIT). vCPU 1 reports a
; loop that nothing ended with the AP code 700h.
;
; SMP_FIXTURE_ABSENT (ml64 /DSMP_FIXTURE_ABSENT, the image
; smp-fixture-absent): after part 1 vCPU 0 sends INIT and STARTUP to APIC ID
; n, masks its timer and halts with IF = 0. No other vCPU is started, so no
; vCPU can run and the board takes its GUEST HLT stop. No PASS line.
;
; SMP_FIXTURE_STORM (ml64 /DSMP_FIXTURE_STORM, the image smp-fixture-storm):
; after parts 2 and 11 come two #DB storms on vCPU 1 instead of the other parts,
; each without an end of its own.
;   CODE   the #DB handler has an instruction breakpoint behind its second
;          instruction, so each #DB leads to the next. The handler counts.
;   STACK  the #DB is delivered to a stack (IST 1) whose RIP slot has a write
;          breakpoint: the push of each #DB is the next one's cause, and the
;          handler never gets to an instruction, nor vCPU 1 behind the first
;          store. Where the processor does not report the hit of the push the
;          handler runs once and vCPU 1 halts; RAN says so. Where it reports no
;          hit at all vCPU 1 goes on with RAN = 0: that fails as BEGINS.
; Meanwhile vCPU 0 makes a first fetch, which needs vCPU 1 out of guest mode,
; and takes a message and its timer. Then it ends the storm with INIT, sees
; that the count stands still, starts vCPU 1 again and has it read DR0 and DR7,
; which INIT has reset (AMD APM vol. 2 Table 14-1, p. 966).
;
; Printing. Only vCPU 0 writes to COM1, except for one line of part 8, which
; vCPU 1 writes while vCPU 0 waits for vCPU 1 to finish that command; vCPU 0
; writes nothing in between. A failure can make vCPU 0 print at any time, so
; the word M_COM says who may: vCPU 1 sets its bit before its line and writes
; nothing when the bit was set; vCPU 0 sets it before a FAIL line and, when
; vCPU 1 has it, waits for the end of that line, ten seconds at most
; (sf_own_com). COM1 is written with one OUT per byte and LSR is not polled,
; as in event_guest.asm.
;
; Waits. Every wait is bounded and fails by name: waits for memory by the
; guest TSC (vCPU 0 ten seconds, vCPU 1 twenty, so that vCPU 0 reports first),
; the held NMI handler by a count of CPUID exits, the loop of part 4 that must
; not exit by a count of iterations. vCPU 1 cannot print: a failure of its
; own it records in the mailbox (the AP field of vCPU 0's FAIL line: 100h + k
; = part 7 lost a value in case k, 200h = a vector without a case, 300h = the
; held NMI handler was never released, 500h = no command arrived in time,
; 600h = part 6 read below vCPU 0's last value) and halts.
; A halted vCPU 1 is bounded by vCPU 0's wait for it. A halted vCPU 0 occurs
; only in part 7, waiting for its own timer: vCPU 1 watches it and sends an
; NMI when part 7 of vCPU 0 has not ended in ten seconds, and vCPU 0 then
; fails with CASE=HLT-NOT-WOKEN. When both lose their timer there, no vCPU
; can run: the board takes GUEST HLT and there is no FAIL line.
; In part 8 vCPU 0 bounds its wait for `ready` by a count of turns, so that a
; vCPU 1 that never gets to its loop fails with CASE=VCPU1-NEVER-SPINS: with
; both running without an exit the board would take no stop. The loop of vCPU
; 1 itself is not bounded, as a loop that leaves by itself would hide a board
; that does not make it. It ends when the board serves vCPU 0's first fetch:
; vCPU 0 stores `go` right after it. If the board does not serve that fetch
; correctly, the board stops there itself: PROCESSOR NO ANSWER when vCPU 1 is
; not made to leave guest mode, NPT EDIT WITH PROCESSOR IN GUEST when the
; table is edited while it runs, ENTRY WITH STALE EPOCH when it enters again
; without the flush. So the three hypervisor fault images smp-fixture-nokick,
; -editlive and -noflush reach their stops in part 8 at the latest, with
; nothing from the guest.
;
; Entry of vCPU 0 (set by smp_fixture_build; not a callable procedure):
;   64-bit mode, CPL 0, RFLAGS.IF = 0. CR3 maps the first 2 MiB, the
;   fixture's 2 MiB block and the xAPIC page, all identity. GDTR: smp_fixture.h
;   SF_SEL_. IDTR: the gates of SfGates. CR4 has OSFXSR. RSP = top of vCPU 0's
;   stack. RBX = FEE00000h.
; Entry of vCPU 1 (SfApStart, SfApLate, SfApFresh): from the start page, 64-bit
;   mode, CS = 18h of the start page's table, IF = 0, no stack.
; Register use: GS = the vCPU's own record; RBX = xAPIC base except where a
; register case of part 7 or 8 has loaded the patterns.
; Never returns.
; Position independent: relative branches and RIP-relative data only; the
; data pages are addressed relative to SfStart (SF_OFF_).
;
; Serial lines, each ended by CR LF (values are 16 upper-case hex digits):
;   SMP:FIXTURE:VCPUS=<n>
;   SMP:FIXTURE:ID0:APIC=<ID register>:EBX=<leaf 1 EBX>:BASE=<MSR 1Bh>
;   SMP:FIXTURE:IDENTITY:PASS:EBX1=<vCPU 1's leaf 1 EBX>
;   SMP:FIXTURE:START:PASS
;   SMP:FIXTURE:REALGP:PASS:SP=<at the handler>:IP=<pushed>:CS=<pushed>
;       :FLAGS=<pushed>      SP = 7FAh, IP = 128h, CS = 900h
;   SMP:FIXTURE:MESSAGES:PASS:NMI2-DELAY=<TSC ticks from the end of the first
;       NMI handler to the start of the second>
;   SMP:FIXTURE:HALT:PASS
;   SMP:FIXTURE:NOVCPU:PASS   or   SMP:FIXTURE:NOVCPU:SKIP:VCPUS=<n>
;   SMP:FIXTURE:CLOCK:PASS
;   SMP:FIXTURE:REGS:PASS
;   SMP:FIXTURE:SPIN:VCPU=1:OUT
;   SMP:FIXTURE:SPIN:PASS
;   SMP:FIXTURE:COMPUTE:PASS                  with SMP_FIXTURE_FEXIT only
;   SMP:FIXTURE:RTC:PASS                      the same
;   SMP:FIXTURE:APSTART:PASS
;   SMP:FIXTURE:PASS                          the last line of a pass
;   SMP:FIXTURE:<part>:FAIL:CASE=<case>:GOT=<value>:WANT=<value>:AP=<vCPU 1's
;       failure code, 0 = none>
;   SMP:FIXTURE:FAIL:TRAP:S0=<[RSP]>:S1=<[RSP+8]>   vCPU 0 took a vector
;       without a case; S0 is the error code or the RIP
;   SMP:FIXTURE:STORM:CODE:PASS:RAN=<entries of the #DB handler>   the storm
;   SMP:FIXTURE:STORM:STACK:PASS:RAN=<the same; 0 = no instruction ran>  variant
;   SMP:FIXTURE:ABSENT:SENT:ID=<n>            the absent variant, before HLT
;   SMP:FIXTURE:ABSENT:SKIP:VCPUS=<n>         the absent variant with n = 255
; The cases of REALGP: HANDLER-ONCE (GOT = entries of the #GP handler, + 100h for
; each other vector), FRAME-6-BYTES (GOT = SP; 7F8h: an error code was pushed),
; RETURN-IP, RETURN-CS, RETURN-FLAGS, EFER-KEPT.
; The cases of REGS: CPUID, RDMSR, WRMSR, RDTSC, RDTSCP, PORT-READ,
; PORT-WRITE, APIC-READ, APIC-WRITE, CR4, CR8, DR-READ, DR-WRITE, UD, DE,
; VMMCALL, STGI, XSETBV, HLT, FIRST-FETCH, WRITE-FAULT. RDTSCP, VMMCALL, STGI
; (one of the SVM instructions) and XSETBV end in an injected #UD, DE is an
; intercepted exception that is injected again. Not made: WBINVD, which the board retires only under
; VMware, RDPMC, and the instructions it answers with a stop (INVD, RSM,
; MONITOR, MWAIT).

; Data pages, relative to SfStart (smp_fixture.h, SF_P_ and SF_G_BASE).
SF_OFF_GDT    EQU -9000h
SF_OFF_IDT    EQU -8000h
SF_OFF_STACK0 EQU -7000h
SF_OFF_STACK1 EQU -6000h
SF_OFF_AREA0  EQU -5000h
SF_OFF_AREA1  EQU -4000h
SF_OFF_MAIL   EQU -3000h
SF_OFF_TOUCH  EQU -2000h
SF_OFF_SPIN   EQU -1000h
SFM  TEXTEQU <SfStart+SF_OFF_MAIL>
SFA0 TEXTEQU <SfStart+SF_OFF_AREA0>
SFA1 TEXTEQU <SfStart+SF_OFF_AREA1>
;; The blob's bound: the 2 MiB block less the SF_P_CODE pages before it.
SF_BLOB_MAX   EQU 200000h - 13 * 1000h

SF_APIC       EQU 0FEE00000h
SF_SEL_DATA   EQU 10h
SF_SEL_AREA0  EQU 20h
SF_SEL_AREA1  EQU 28h
SF_GDT_LIMIT  EQU 2Fh
SF_CR4        EQU 620h
SF_START_RET  EQU 90F0h        ; SF_START_PAGE + SF_TR_RET
SF_LATE_RET   EQU 80F0h        ; SF_LATE_PAGE + SF_TR_RET
SF_FRESH_ASK  EQU 20200h       ; SF_FRESH_PAGE + SF_FRESH_ASK
SF_FRESH_SAID EQU 20208h       ; SF_FRESH_PAGE + SF_FRESH_SAID
SF_HIGH_SAID  EQU 1233200h     ; SF_HIGH_PAGE + SF_HIGH_SAID
SF_ASKED      EQU 5AA5h        ; part 12: what the second start stores
;; Part 11: the record of smp_fixture_real in SF_REAL_PAGE, and what it must hold.
SF_REAL_BEFORE EQU 0A100h      ; EFER before the WRMSR
SF_REAL_AFTER EQU 0A108h       ; and after it
SF_REAL_FLAGS EQU 0A110h       ; FLAGS before the WRMSR
SF_REAL_COUNT EQU 0A118h       ; handler entries
SF_REAL_SP    EQU 0A120h       ; SP at the handler
SF_REAL_IP    EQU 0A128h       ; the three words pushed
SF_REAL_CS    EQU 0A130h
SF_REAL_PUSHED EQU 0A138h
SF_REAL_WANT_SP EQU 7FAh       ; SF_REAL_TOP - 6
SF_REAL_WANT_IP EQU 128h       ; the WRMSR in SF_START_PAGE
SF_REAL_WANT_CS EQU 900h       ; SF_START_PAGE >> 4

;; xAPIC registers (APM vol. 2 Table 16-2).
SF_R_ID       EQU 20h
SF_R_TPR      EQU 80h
SF_R_EOI      EQU 0B0h
SF_R_LDR      EQU 0D0h
SF_R_SVR      EQU 0F0h
SF_R_ICRL     EQU 300h
SF_R_ICRH     EQU 310h
SF_R_LVTT     EQU 320h
SF_R_TICR     EQU 380h
SF_R_TDCR     EQU 3E0h
SF_SVR_ON     EQU 1FFh
SF_LVT_MASKED EQU 10000h

;; ICR low words (APM vol. 2 section 16.5): message type in bits 10:8, level
;; assert (bit 14), logical destination (bit 11), shorthand in bits 19:18.
SF_ICR_FIXED  EQU 4000h
SF_ICR_LOWEST EQU 4900h        ; lowest priority, logical
SF_ICR_NMI    EQU 4400h
SF_ICR_INIT   EQU 4500h
SF_ICR_SIPI   EQU 4600h
SF_ICR_SELF   EQU 40000h
SF_ICR_OTHERS EQU 0C0000h
SF_DEST_1     EQU 1000000h     ; APIC ID 1 in ICR high
SF_DEST_BOTH  EQU 3000000h     ; logical IDs 01h and 02h
SF_VEC_START  EQU 9            ; the STARTUP vector of SF_START_PAGE
SF_VEC_LATE   EQU 8            ; of SF_LATE_PAGE
SF_VEC_FRESH  EQU 20h          ; of SF_FRESH_PAGE

;; Waits, in guest TSC ticks (the board gives 25 per 100 ns).
SF_BOUND0     EQU 2500000000   ; 10 s
SF_BOUND1     EQU 5000000000   ; 20 s
SF_SETTLE     EQU 25000000     ; 100 ms
SF_SPINS      EQU 256          ; memory polls between two TSC reads

;; The vCPU's record, addressed through GS.
A_ME          EQU 0            ; 0 or 1
A_N           EQU 8            ; vCPU 0: the count
A_EBX         EQU 18h          ; vCPU 0: its leaf 1 EBX

;; The mailbox (quadwords unless named otherwise).
M_SEQ         EQU 0            ; command sequence number, written by vCPU 0
M_CMD         EQU 8
M_ARG         EQU 10h
M_DONE        EQU 18h          ; sequence number of the last command finished
M_AP_HERE     EQU 20h
M_ARRIVALS    EQU 28h          ; entries of vCPU 1 from a start page
M_LATE        EQU 30h          ; entries through the late page
M_AP_FAIL     EQU 38h
M_ID1_APIC    EQU 40h          ; vCPU 1's APIC ID register, leaf 1 EBX, MSR 1Bh
M_ID1_EBX     EQU 48h
M_ID1_BASE    EQU 50h
M_STARTED     EQU 90h          ; vCPU 0 has sent STARTUP
M_ZERO        EQU 98h          ; never written
M_TURN        EQU 80h          ; part 6: the token; even = vCPU 0's turn
M_LAST        EQU 88h          ; the TSC the last holder read
M_CLK_GOT     EQU 0A0h         ; vCPU 1's read below M_LAST, and that value
M_CLK_WANT    EQU 0A8h

M_ASLEEP      EQU 58h          ; vCPU 1 executes HLT next
M_WOKE        EQU 60h          ; it came back from that HLT
M_NMI_HOLD    EQU 68h          ; vCPU 1's first NMI handler stays while nonzero
M_HELD        EQU 70h          ; it is staying

A_SEQ         EQU 10h          ; vCPU 1: the command it waits for
A_NMI         EQU 28h          ; NMI handler entries
A_DEPTH       EQU 30h          ; NMI handlers running
A_NESTED      EQU 38h          ; entries with another NMI handler running
A_ENTER2      EQU 40h          ; TSC at the second entry
A_LEFT        EQU 48h          ; TSC at the end of the held handler
A_HITS        EQU 80h          ; + 8 k: handler entries of vector 50h + k

A_CALLS       EQU 0D0h         ; part 7: calls of sf_pattern so far
A_FLAGS       EQU 0D8h         ; part 7: the pattern of the status flags
A_GOTF        EQU 0E0h         ; and RFLAGS as the instruction left them
SF_FLAGS_ODD  EQU 893h         ; CF, AF, SF, OF; bit 1 is always set
SF_FLAGS_EVEN EQU 46h          ; PF, ZF
SF_FLAGS_MASK EQU 0ED5h        ; what is compared: those, and IF and DF (both 0)
SF_SKIP_FLAGS EQU 10000h       ; in the skip bits: the flags are not compared
A_UDSKIP      EQU 70h          ; part 7: length of the instruction whose #UD
                               ; is expected, 0 = none is
A_SKIP        EQU 78h          ; registers the case may change, bit = number
A_KIND        EQU 50h          ; part 7: the case that runs
A_STUB        EQU 58h          ; its instruction
A_RSP         EQU 60h          ; the real stack while the patterns are loaded
A_PASSES      EQU 68h          ; passes left
A_PAT         EQU 100h         ; 16 quadwords, in register number order
A_GOT         EQU 180h
A_PATX        EQU 200h         ; 16 x 16 bytes, XMM0 to XMM15
A_GOTX        EQU 300h

SF_REG_PASSES EQU 4
SF_HLT_NS     EQU 1000000      ; part 7: the timer that ends its HLT, 1 ms

M_AP_GOT      EQU 0B0h         ; vCPU 1's lost value of part 7, and the right one
M_AP_WANT     EQU 0B8h
M_READY       EQU 0C0h         ; byte: vCPU 1 is in the loop of part 8
M_GO          EQU 0C1h         ; byte: it may leave
M_OUT         EQU 0C8h         ; it has printed its line
M_HALTING     EQU 0D0h         ; vCPU 1 halts for good
M_REGS0       EQU 0D8h         ; vCPU 0 has ended its cases of part 7
M_COM         EQU 0E0h         ; bit 0: COM1 is taken (sf_own_com)
M_FRESH       EQU 0E8h         ; entries of vCPU 1 from the pages of part 12

M_STORMING    EQU 0F0h         ; storm: vCPU 1 has begun
M_DBS         EQU 0F8h         ; entries of the #DB handler
M_LEFT        EQU 100h         ; it got past the breakpoint
M_DR0         EQU 108h         ; after the restart
M_DR7         EQU 110h

SF_VEC_BASE   EQU 50h          ; k: 0 to vCPU 1, 1 to vCPU 0, 2 self, 3 all
SF_HOLD_EXITS EQU 1000000h     ; excluding self, 4 lowest priority

;; Commands of vCPU 0 to vCPU 1.
CMD_SEND      EQU 1            ; argument: ICR high in bits 63:32, low in 31:0
CMD_TPR       EQU 2            ; argument: the task priority
CMD_HLT1      EQU 3            ; HLT with IF = 1 and no timer
CMD_HLT0      EQU 4            ; CLI; HLT
CMD_TIMER     EQU 5            ; HLT until the own timer
CMD_CLOCK     EQU 6            ; take the odd turns of the token
CMD_REGS      EQU 7            ; part 7
CMD_SPIN      EQU 8            ; part 8
CMD_HALT      EQU 9            ; CLI; HLT for good
CMD_STORM     EQU 10           ; #DB storm; argument: 0 CODE, 1 STACK
CMD_DRS       EQU 11           ; store DR0 and DR7 in the mailbox
SF_STORM_DBS  EQU 100          ; #DBs that make a storm
SF_AREA_TSS   EQU 800h         ; in vCPU 1's record page: its TSS; IST 1 is the page's end
SF_SEL_TSS    EQU 30h
SF_CASE_DE    EQU 18           ; the DE case of part 7
SF_CASE_SPIN  EQU 21           ; the register case of part 8, after part 7's
SF_ROUNDS     EQU 256          ; reads of each vCPU in part 6

SF_TIMER_NS   EQU 20000000     ; one-shot count: 20 ms at divide-by-1
SF_NOEXIT     EQU 40000000h    ; bound of a loop that must not exit, in turns
IFDEF SMP_FIXTURE_FEXIT
SF_OFF_PD_APIC EQU -0A000h     ; SF_P_PD_APIC: the page directory of the APIC block
SF_IOAPIC     EQU 0FEC00000h
SF_IOAPIC_PDE EQU 502 * 8      ; its entry in that directory
SF_COMPUTES   EQU 4            ; part 9: timers of each vCPU
SF_RTC_EDGES  EQU 16           ; part 10: interrupts vCPU 1 waits for
M_BUSY        EQU 0F0h         ; vCPU 1 computes; in part 10 the count it waits for
CMD_COMPUTE   EQU 10           ; part 9
CMD_RTC       EQU 11           ; part 10
AP_COMPUTE    EQU 700h         ; parts 9 and 10: nothing ended the loop
ENDIF

;; Failure codes vCPU 1 leaves in M_AP_FAIL.
AP_NOCMD      EQU 500h         ; no command arrived in time
AP_TRAP       EQU 200h         ; a vector without a case
AP_REGS       EQU 100h         ; + case number of part 7: a register was lost
AP_HOLD       EQU 300h         ; the held NMI handler was never released
AP_CLOCK      EQU 600h         ; part 6: a read below the other vCPU's last

sf_text MACRO name, string     ;; name = text, name_len = its length
name db string
name&_len EQU $ - name
ENDM

sf_say MACRO name              ;; clobbers RAX, RCX, RDX, RSI
    lea rsi, name
    mov ecx, name&_len
    call sf_print
ENDM

sf_apic MACRO register, value  ;; 32-bit store to an xAPIC register; RBX = base
    mov edx, register
    mov eax, value
    call sf_apic_write
ENDM

sf_ipi MACRO high, low         ;; ICR high, then ICR low; RBX = base
    sf_apic SF_R_ICRH, high
    sf_apic SF_R_ICRL, low
ENDM

sf_do MACRO command, argument  ;; vCPU 0: hand a command to vCPU 1
    mov rdx, argument
    mov eax, command
    call sf_cmd
ENDM

;; vCPU 0: wait until vCPU 1 has finished the last command.
sf_done MACRO part, case
    mov rsi, [SFM+M_SEQ]
    sf_expect [SFM+M_DONE], rsi, part, case
ENDM

;; The handler of vector SF_VEC_BASE + k: count and EOI.
sf_irq MACRO k
sf_irq_&k:
    inc qword ptr gs:[A_HITS + 8*k]
    jmp sf_eoi
ENDM

;; Part 7: the value register `reg` (0 RAX, 1 RCX, 2 RDX, 3 RBX) carries into
;; the next case.
sf_input MACRO reg, value
    mov eax, value
    mov gs:[A_PAT + 8*reg], rax
ENDM

;; Part 7: run the instruction at `stub` with every register loaded from the
;; pattern; the registers in `skip` (bit = register number) are the
;; instruction's outputs.
sf_case MACRO kind, stub, skip
    mov qword ptr gs:[A_KIND], kind
    lea rax, stub
    mov r15d, skip
    call sf_regs_run
ENDM

;; Report a failed case and stop. got and want are read in this order.
sf_fail MACRO part, case, got, want
    mov r12, got
    mov r13, want
    lea r14, part
    mov r15d, part&_len
    lea rdi, case
    mov ebp, case&_len
    jmp sf_failed
ENDM

;; Fail the case unless got = want. Clobbers RAX, RCX.
sf_want MACRO got, want, part, case
    LOCAL ok
    mov rax, got
    mov rcx, want
    cmp rax, rcx
    je ok
    sf_fail part, case, rax, rcx
ok:
ENDM

;; vCPU 0: wait until the quadword at `address` is at least `value`, or fail
;; the case. Clobbers RAX, RCX, RDX, RSI, RDI, R8, R9.
sf_expect MACRO address, value, part, case
    LOCAL ok
    lea rdi, address
    mov rsi, value
    mov r8d, SF_BOUND0
    call sf_wait
    jnc ok
    sf_fail part, case, <qword ptr [rdi]>, rsi
ok:
ENDM

;; Touch points, as in event_guest.asm: one RET in every page that holds
;; code, so that vCPU 0 admits every code page for execution before anything
;; else happens, and no later fetch of the blob changes the nested table.
sf_touches = 0
sf_touch_define MACRO n
sf_touch_&n LABEL NEAR
ENDM
sf_touch_call MACRO n
    call sf_touch_&n
ENDM
sf_touch_span MACRO n
    IF n EQ 0
        IF ($ - SfStart) GE 1000h
            .ERR <SMP FIXTURE TOUCH GAP: 4096 or more bytes of code before the first touch point>
        ENDIF
    ELSE
        IF ($ - sf_touch_&n) GE 1000h
            .ERR <SMP FIXTURE TOUCH GAP: 4096 or more bytes of code after a touch point>
        ENDIF
    ENDIF
ENDM
;; A touch point between two routines, where nothing falls into it.
sf_touch_here MACRO
    sf_touch_span %sf_touches
    sf_touches = sf_touches + 1
    sf_touch_define %sf_touches
    ret
ENDM
;; A touch point in straight-line code, which jumps over it.
sf_touch MACRO
    LOCAL over
    jmp short over
    sf_touch_here
over:
ENDM
sf_touch_calls MACRO
    sf_touch_span %sf_touches
    sf_touch_n = 0
    REPEAT sf_touches
        sf_touch_n = sf_touch_n + 1
        sf_touch_call %sf_touch_n
    ENDM
ENDM

sf_xmm_load MACRO n
    movdqu xmm&n, xmmword ptr gs:[A_PATX + 16*n]
ENDM
sf_xmm_save MACRO n
    movdqu xmmword ptr gs:[A_GOTX + 16*n], xmm&n
ENDM
sf_kind_entry MACRO n
    dd sf_k_&n - SfStart, sf_k_&n&_len
ENDM

.code
PUBLIC SfStart, SfEnd, SfApStart, SfApLate, SfApFresh, SfGates, SfGatesEnd, SfCodeEnd
PUBLIC SfBlobMax

SfStart LABEL QWORD             ; typed so that a data word SfStart+SF_OFF_ is
    cld                         ; a quadword unless an operand says otherwise
    mov eax, SF_SEL_AREA0
    mov gs, eax
    mov ebx, SF_APIC
    call sf_touch_all

    ; ---- Part 1: identity of vCPU 0 ----
    mov eax, 1
    xor ecx, ecx
    cpuid
    mov r12d, ebx               ; leaf 1 EBX
    mov gs:[A_EBX], r12
    mov ebx, SF_APIC
    mov eax, r12d
    shr eax, 16
    and eax, 0FFh
    mov gs:[A_N], rax
    sf_say sf_t_vcpus
    mov rax, gs:[A_N]
    call sf_hex
    call sf_crlf
    mov edx, SF_R_ID
    call sf_apic_read
    mov r14, rax
    mov ecx, 1Bh
    rdmsr
    shl rdx, 32
    or rax, rdx
    mov r15, rax
    sf_say sf_t_id0
    mov rax, r14
    call sf_hex
    sf_say sf_t_ebx
    mov rax, r12
    call sf_hex
    sf_say sf_t_base
    mov rax, r15
    call sf_hex
    call sf_crlf
    cmp qword ptr gs:[A_N], 2
    jae sf_count_ok
    sf_fail sf_p_identity, sf_c_count, <qword ptr gs:[A_N]>, 2
sf_count_ok:
    sf_want r14, 0, sf_p_identity, sf_c_id0
    shr r12d, 24
    sf_want r12, 0, sf_p_identity, sf_c_ebx0
    mov r12d, 0FEE00900h
    sf_want r15, r12, sf_p_identity, sf_c_base0

IFDEF SMP_FIXTURE_ABSENT
    ; The absent variant: INIT and STARTUP to the APIC ID that does not
    ; exist, then nothing can run.
    cmp qword ptr gs:[A_N], 255
    je sf_absent_skip
    mov r12, gs:[A_N]
    shl r12d, 24
    sf_ipi r12d, SF_ICR_INIT
    sf_apic SF_R_ICRL, SF_ICR_SIPI + SF_VEC_START
    sf_say sf_t_absent
    jmp short sf_absent_n
sf_absent_skip:
    sf_say sf_t_absent_skip
sf_absent_n:
    mov rax, gs:[A_N]
    call sf_hex
    call sf_crlf
    jmp sf_halt
ENDIF

    ; ---- Parts 1 and 2: start vCPU 1 ----
    sf_apic SF_R_SVR, SF_SVR_ON ; software enable: fixed messages are accepted
    sf_apic SF_R_LDR, 1000000h  ; logical ID 01h, flat model
    ; First fetch of both start pages, in long mode: the board admits them
    ; for execution, which vCPU 1 cannot do from real mode.
    mov eax, SF_START_RET
    call rax
    mov eax, SF_LATE_RET
    call rax
    mov qword ptr [SFM+M_STARTED], 1
    sf_apic SF_R_ICRH, SF_DEST_1
    sf_apic SF_R_ICRL, SF_ICR_INIT
    sf_apic SF_R_ICRL, SF_ICR_SIPI + SF_VEC_START
    sf_apic SF_R_ICRL, SF_ICR_SIPI + SF_VEC_LATE   ; to be ignored
    sf_expect [SFM+M_AP_HERE], 1, sf_p_start, sf_c_arrive
    call sf_delay               ; time for a wrong second start to show
    sf_want <qword ptr [SFM+M_LATE]>, 0, sf_p_start, sf_c_late
    sf_want <qword ptr [SFM+M_ARRIVALS]>, 1, sf_p_start, sf_c_twice
    sf_want <qword ptr [SFM+M_ID1_APIC]>, 1000000h, sf_p_identity, sf_c_id1
    mov eax, dword ptr gs:[A_EBX]
    and eax, 0FFFFFFh
    or eax, 1000000h
    mov r12, rax
    sf_want <qword ptr [SFM+M_ID1_EBX]>, r12, sf_p_identity, sf_c_ebx1
    mov eax, 0FEE00800h
    mov r12, rax
    sf_want <qword ptr [SFM+M_ID1_BASE]>, r12, sf_p_identity, sf_c_base1
    sf_say sf_t_identity
    mov rax, [SFM+M_ID1_EBX]
    call sf_hex
    call sf_crlf
    sf_say sf_t_start

    ; ---- Part 11: the #GP vCPU 1 took in real mode ----
    mov edi, SF_REAL_COUNT
    sf_want <qword ptr [rdi]>, 1, sf_p_realgp, sf_c_real_once
    mov edi, SF_REAL_SP
    sf_want <qword ptr [rdi]>, SF_REAL_WANT_SP, sf_p_realgp, sf_c_real_frame
    mov edi, SF_REAL_IP
    sf_want <qword ptr [rdi]>, SF_REAL_WANT_IP, sf_p_realgp, sf_c_real_ip
    mov edi, SF_REAL_CS
    sf_want <qword ptr [rdi]>, SF_REAL_WANT_CS, sf_p_realgp, sf_c_real_cs
    mov edi, SF_REAL_FLAGS
    mov rsi, [rdi]
    mov edi, SF_REAL_PUSHED
    sf_want <qword ptr [rdi]>, rsi, sf_p_realgp, sf_c_real_flags
    mov edi, SF_REAL_BEFORE
    mov rsi, [rdi]
    mov edi, SF_REAL_AFTER
    sf_want <qword ptr [rdi]>, rsi, sf_p_realgp, sf_c_real_efer
    sf_say sf_t_realgp
    mov edi, SF_REAL_SP
    mov rax, [rdi]
    call sf_hex
    sf_say sf_t_ip
    mov edi, SF_REAL_IP
    mov rax, [rdi]
    call sf_hex
    sf_say sf_t_cs
    mov edi, SF_REAL_CS
    mov rax, [rdi]
    call sf_hex
    sf_say sf_t_flags
    mov edi, SF_REAL_PUSHED
    mov rax, [rdi]
    call sf_hex
    call sf_crlf
    sf_touch

IFDEF SMP_FIXTURE_STORM
    ; ---- The storm variant. R14 = 0 CODE, 1 STACK ----
    sti
    sf_apic SF_R_TDCR, 0Bh      ; divide by 1
    xor r14d, r14d
sf_storm_next:
    mov qword ptr [SFM+M_DBS], 0
    mov qword ptr [SFM+M_LEFT], 0
    mov qword ptr [SFM+M_STORMING], 0
    sf_do CMD_STORM, r14
    sf_expect [SFM+M_STORMING], 1, sf_p_storm, sf_c_begins
    test r14d, r14d
    jnz sf_storm_on
    sf_expect [SFM+M_DBS], SF_STORM_DBS, sf_p_storm, sf_c_begins
sf_storm_on:
    call sf_delay
    ; vCPU 0 goes on: a first fetch, a message, the timer
    lea rax, [SfStart+SF_OFF_SPIN]
    lea rcx, [SfStart+SF_OFF_TOUCH]
    test r14d, r14d
    cmovnz rax, rcx
    call rax
    lea r13, [r14+1]
    sf_apic SF_R_ICRL, SF_ICR_SELF + SF_ICR_FIXED + SF_VEC_BASE + 2
    sf_expect [SFA0+A_HITS+16], r13, sf_p_storm, sf_c_self
    sf_apic SF_R_LVTT, SF_VEC_BASE + 8
    sf_apic SF_R_TICR, SF_TIMER_NS
    sf_expect [SFA0+A_HITS+64], r13, sf_p_storm, sf_c_mytimer
    test r14d, r14d
    jnz sf_storm_stack
    mov r13, [SFM+M_DBS]
    call sf_delay
    mov rax, [SFM+M_DBS]
    cmp rax, r13
    ja sf_storm_rises
    sf_fail sf_p_storm, sf_c_rises, rax, r13
sf_storm_rises:
    sf_want <qword ptr [SFM+M_LEFT]>, 0, sf_p_storm, sf_c_rises
    jmp sf_storm_init
sf_storm_stack:
    cmp qword ptr [SFM+M_DBS], 0
    jne sf_storm_init
    sf_want <qword ptr [SFM+M_LEFT]>, 0, sf_p_storm, sf_c_begins
sf_storm_init:
    mov qword ptr [SFM+M_AP_HERE], 0
    sf_ipi SF_DEST_1, SF_ICR_INIT
    call sf_delay
    mov r13, [SFM+M_DBS]
    call sf_delay
    sf_want <qword ptr [SFM+M_DBS]>, r13, sf_p_storm, sf_c_ends
    sf_apic SF_R_ICRL, SF_ICR_SIPI + SF_VEC_START
    sf_expect [SFM+M_AP_HERE], 1, sf_p_storm, sf_c_second
    sf_do CMD_DRS, 0
    sf_done sf_p_storm, sf_c_second
    sf_want <qword ptr [SFM+M_DR0]>, 0, sf_p_storm, sf_c_dr0
    sf_want <qword ptr [SFM+M_DR7]>, 400h, sf_p_storm, sf_c_dr7
    sf_want <qword ptr [SFM+M_AP_FAIL]>, 0, sf_p_storm, sf_c_vcpu1
    test r14d, r14d
    jnz sf_storm_say_stack
    sf_say sf_t_storm_code
    jmp sf_storm_say
sf_storm_say_stack:
    sf_say sf_t_storm_stack
sf_storm_say:
    mov rax, [SFM+M_DBS]
    call sf_hex
    call sf_crlf
    inc r14d
    cmp r14d, 2
    jb sf_storm_next
    sf_do CMD_HALT, 0
    sf_expect [SFM+M_HALTING], 1, sf_p_storm, sf_c_halt
    sf_say sf_t_pass
    jmp sf_halt
    sf_touch_here
ENDIF

    ; ---- Part 3: messages ----
    sti
    ; fixed, both ways, self, all excluding self
    sf_ipi SF_DEST_1, SF_ICR_FIXED + SF_VEC_BASE
    sf_expect [SFA1+A_HITS], 1, sf_p_msg, sf_c_to1
    sf_do CMD_SEND, SF_ICR_FIXED + SF_VEC_BASE + 1     ; ICR high 0: vCPU 0
    sf_expect [SFA0+A_HITS+8], 1, sf_p_msg, sf_c_to0
    sf_done sf_p_msg, sf_c_to0
    sf_apic SF_R_ICRL, SF_ICR_SELF + SF_ICR_FIXED + SF_VEC_BASE + 2
    sf_expect [SFA0+A_HITS+16], 1, sf_p_msg, sf_c_self
    sf_apic SF_R_ICRL, SF_ICR_OTHERS + SF_ICR_FIXED + SF_VEC_BASE + 3
    sf_expect [SFA1+A_HITS+24], 1, sf_p_msg, sf_c_others
    call sf_delay               ; time for a second delivery to show
    sf_want <qword ptr [SFA1+A_HITS]>, 1, sf_p_msg, sf_c_to1
    sf_want <qword ptr [SFA0+A_HITS+8]>, 1, sf_p_msg, sf_c_to0
    sf_want <qword ptr [SFA0+A_HITS]>, 0, sf_p_msg, sf_c_to1    ; the senders'
    sf_want <qword ptr [SFA1+A_HITS+8]>, 0, sf_p_msg, sf_c_to0  ; own counts
    sf_want <qword ptr [SFA0+A_HITS+16]>, 1, sf_p_msg, sf_c_self
    sf_want <qword ptr [SFA1+A_HITS+16]>, 0, sf_p_msg, sf_c_self
    sf_want <qword ptr [SFA1+A_HITS+24]>, 1, sf_p_msg, sf_c_others
    sf_want <qword ptr [SFA0+A_HITS+24]>, 0, sf_p_msg, sf_c_others
    ; self and all excluding self the other way
    sf_do CMD_SEND, SF_ICR_SELF + SF_ICR_FIXED + SF_VEC_BASE + 2
    sf_expect [SFA1+A_HITS+16], 1, sf_p_msg, sf_c_self1
    sf_done sf_p_msg, sf_c_self1
    sf_do CMD_SEND, SF_ICR_OTHERS + SF_ICR_FIXED + SF_VEC_BASE + 3
    sf_expect [SFA0+A_HITS+24], 1, sf_p_msg, sf_c_others1
    sf_done sf_p_msg, sf_c_others1
    call sf_delay
    sf_want <qword ptr [SFA1+A_HITS+16]>, 1, sf_p_msg, sf_c_self1
    sf_want <qword ptr [SFA0+A_HITS+16]>, 1, sf_p_msg, sf_c_self1
    sf_want <qword ptr [SFA0+A_HITS+24]>, 1, sf_p_msg, sf_c_others1
    sf_want <qword ptr [SFA1+A_HITS+24]>, 1, sf_p_msg, sf_c_others1
    sf_touch
    ; Lowest priority, logical destination 03h (both), flat model. Nothing
    ; is requested or in service, so the arbitration priority of each is its
    ; task priority and there is no focus processor. TPR 20h does not mask
    ; the vector. The lower priority wins; a tie goes to the higher APIC ID.
    sf_apic SF_R_TPR, 20h
    sf_do CMD_TPR, 0
    sf_done sf_p_msg, sf_c_low1
    sf_ipi SF_DEST_BOTH, SF_ICR_LOWEST + SF_VEC_BASE + 4
    sf_expect [SFA1+A_HITS+32], 1, sf_p_msg, sf_c_low1
    call sf_delay
    sf_want <qword ptr [SFA1+A_HITS+32]>, 1, sf_p_msg, sf_c_low1
    sf_want <qword ptr [SFA0+A_HITS+32]>, 0, sf_p_msg, sf_c_low1
    sf_apic SF_R_TPR, 0
    sf_do CMD_TPR, 20h
    sf_done sf_p_msg, sf_c_low0
    sf_ipi SF_DEST_BOTH, SF_ICR_LOWEST + SF_VEC_BASE + 4
    sf_expect [SFA0+A_HITS+32], 1, sf_p_msg, sf_c_low0
    call sf_delay
    sf_want <qword ptr [SFA0+A_HITS+32]>, 1, sf_p_msg, sf_c_low0
    sf_want <qword ptr [SFA1+A_HITS+32]>, 1, sf_p_msg, sf_c_low0
    sf_do CMD_TPR, 0
    sf_done sf_p_msg, sf_c_tie
    sf_ipi SF_DEST_BOTH, SF_ICR_LOWEST + SF_VEC_BASE + 4
    sf_expect [SFA1+A_HITS+32], 2, sf_p_msg, sf_c_tie
    call sf_delay
    sf_want <qword ptr [SFA1+A_HITS+32]>, 2, sf_p_msg, sf_c_tie
    sf_want <qword ptr [SFA0+A_HITS+32]>, 1, sf_p_msg, sf_c_tie
    sf_touch
    ; NMIs: two back to back, a third into the held first handler. The
    ; processor holds one pending NMI, so the handler is entered twice, the
    ; second time after the first one's IRET.
    mov qword ptr [SFM+M_NMI_HOLD], 1
    sf_ipi SF_DEST_1, SF_ICR_NMI
    sf_apic SF_R_ICRL, SF_ICR_NMI
    sf_expect [SFM+M_HELD], 1, sf_p_msg, sf_c_nmi1
    sf_apic SF_R_ICRL, SF_ICR_NMI
    call sf_delay
    sf_want <qword ptr [SFA1+A_NESTED]>, 0, sf_p_msg, sf_c_nested
    mov qword ptr [SFM+M_NMI_HOLD], 0
    sf_expect [SFA1+A_NMI], 2, sf_p_msg, sf_c_nmi2
    call sf_delay
    sf_want <qword ptr [SFA1+A_NMI]>, 2, sf_p_msg, sf_c_nmicount
    sf_want <qword ptr [SFA1+A_NESTED]>, 0, sf_p_msg, sf_c_nested
    sf_want <qword ptr [SFM+M_AP_FAIL]>, 0, sf_p_msg, sf_c_vcpu1
    sf_say sf_t_messages
    mov rax, [SFA1+A_ENTER2]
    sub rax, [SFA1+A_LEFT]
    call sf_hex
    call sf_crlf
    sf_touch

    ; ---- Part 4: halt and wake ----
    ; HLT with IF = 1, no timer: a message wakes
    call sf_halt_words
    sf_do CMD_HLT1, 0
    sf_expect [SFM+M_ASLEEP], 1, sf_p_halt, sf_c_if1
    call sf_delay
    sf_want <qword ptr [SFM+M_WOKE]>, 0, sf_p_halt, sf_c_if1early
    sf_ipi SF_DEST_1, SF_ICR_FIXED + SF_VEC_BASE + 5
    sf_done sf_p_halt, sf_c_if1
    sf_want <qword ptr [SFA1+A_HITS+40]>, 1, sf_p_halt, sf_c_if1
    ; CLI; HLT: a fixed message does not wake, an NMI does; the fixed vector
    ; stays requested and is taken after vCPU 1's STI
    call sf_halt_words
    sf_do CMD_HLT0, 0
    sf_expect [SFM+M_ASLEEP], 1, sf_p_halt, sf_c_if0nmi
    call sf_delay
    sf_ipi SF_DEST_1, SF_ICR_FIXED + SF_VEC_BASE + 6
    call sf_delay
    sf_want <qword ptr [SFM+M_WOKE]>, 0, sf_p_halt, sf_c_if0fixed
    sf_want <qword ptr [SFA1+A_HITS+48]>, 0, sf_p_halt, sf_c_if0fixed
    sf_apic SF_R_ICRL, SF_ICR_NMI
    sf_done sf_p_halt, sf_c_if0nmi
    sf_want <qword ptr [SFA1+A_NMI]>, 3, sf_p_halt, sf_c_if0nmi
    sf_want <qword ptr [SFA1+A_HITS+48]>, 1, sf_p_halt, sf_c_if0kept
    sf_touch
    ; vCPU 1 halted with a timer while vCPU 0 runs a loop that never exits:
    ; only the board's own clock sampling can wake vCPU 1
    call sf_halt_words
    sf_do CMD_TIMER, 0
    mov ecx, SF_NOEXIT
sf_noexit:
    pause
    cmp qword ptr [SFM+M_WOKE], 0
    jne short sf_noexit_done
    dec ecx
    jnz short sf_noexit
sf_noexit_done:
    sf_want <qword ptr [SFM+M_WOKE]>, 1, sf_p_halt, sf_c_timer
    sf_done sf_p_halt, sf_c_timer
    sf_want <qword ptr [SFA1+A_HITS+64]>, 1, sf_p_halt, sf_c_timer
    sf_say sf_t_halt
    sf_touch

    ; ---- Part 5: a message to the APIC ID that does not exist ----
    cmp qword ptr gs:[A_N], 255
    je sf_novcpu_skip
    mov rax, gs:[A_N]
    shl eax, 24
    mov edx, SF_R_ICRH
    call sf_apic_write
    sf_apic SF_R_ICRL, SF_ICR_FIXED + SF_VEC_BASE + 7
    call sf_delay
    sf_want <qword ptr [SFA0+A_HITS+56]>, 0, sf_p_novcpu, sf_c_delivered
    sf_want <qword ptr [SFA1+A_HITS+56]>, 0, sf_p_novcpu, sf_c_delivered
    sf_say sf_t_novcpu
    jmp sf_clock
sf_novcpu_skip:
    sf_say sf_t_novcpu_skip
    mov rax, gs:[A_N]
    call sf_hex
    call sf_crlf

    ; ---- Part 6: one clock. A token goes back and forth; each holder reads
    ; its TSC, which must not be below what the other read last. ----
sf_clock:
    mov qword ptr [SFM+M_TURN], 0
    mov qword ptr [SFM+M_LAST], 0
    sf_do CMD_CLOCK, 0
    xor r15d, r15d
sf_clock_turn:
    sf_expect [SFM+M_TURN], r15, sf_p_clock, sf_c_token
    call sf_tsc
    mov rcx, [SFM+M_LAST]
    cmp rax, rcx
    jae sf_clock_kept
    sf_fail sf_p_clock, sf_c_lower, rax, rcx
sf_clock_kept:
    mov [SFM+M_LAST], rax
    inc r15
    mov [SFM+M_TURN], r15
    inc r15
    cmp r15, 2 * SF_ROUNDS
    jb sf_clock_turn
    sf_done sf_p_clock, sf_c_token
    cmp qword ptr [SFM+M_AP_FAIL], AP_CLOCK
    jne sf_clock_ap
    sf_fail sf_p_clock, sf_c_lower, <qword ptr [SFM+M_CLK_GOT]>, <qword ptr [SFM+M_CLK_WANT]>
sf_clock_ap:
    sf_want <qword ptr [SFM+M_AP_FAIL]>, 0, sf_p_clock, sf_c_vcpu1
    sf_say sf_t_clock
    sf_touch

    ; ---- Part 7: registers. Both vCPUs run the cases at the same time, each
    ; with its own patterns. ----
    sf_do CMD_REGS, 0
    cli
    call sf_regs
    mov ebx, SF_APIC
    mov qword ptr [SFM+M_REGS0], 1
    sti
    sf_done sf_p_regs, sf_c_vcpu1
    sf_want <qword ptr [SFA0+A_NMI]>, 0, sf_p_regs, sf_c_hlt
    mov rax, [SFM+M_AP_FAIL]
    cmp rax, AP_REGS
    jb short sf_regs_ap_ok
    cmp rax, AP_REGS + 100h
    jae short sf_regs_ap_ok
    sub eax, AP_REGS
    call sf_kind_name           ; RDI/EBP = the case vCPU 1 lost a value in
    mov r12, [SFM+M_AP_GOT]
    mov r13, [SFM+M_AP_WANT]
    lea r14, sf_p_regs
    mov r15d, sf_p_regs_len
    jmp sf_failed
sf_regs_ap_ok:
    sf_want <qword ptr [SFM+M_AP_FAIL]>, 0, sf_p_regs, sf_c_vcpu1
    sf_say sf_t_regs
    sf_touch

    ; ---- Part 8: spin and touch. vCPU 1 runs a loop that nothing but its
    ; processor's kick can leave; the first fetch from the SPIN page is a
    ; table change, which the board must not make while vCPU 1 is in guest
    ; mode. vCPU 1's loop is not bounded, vCPU 0's by a count; neither holds
    ; an instruction that exits (header comment). ----
    sf_do CMD_SPIN, 0
    mov ecx, SF_NOEXIT          ; a count: the TSC cannot be read without exit
sf_ready_wait:
    pause
    cmp byte ptr [SFM+M_READY], 0
    jne short sf_ready
    dec ecx
    jnz short sf_ready_wait
    sf_fail sf_p_spin, sf_c_never, 0, 1
sf_ready:
    lea rax, [SfStart+SF_OFF_SPIN]
    call rax
    mov byte ptr [SFM+M_GO], 1
    sf_done sf_p_spin, sf_c_out
    cmp qword ptr [SFM+M_AP_FAIL], AP_REGS + SF_CASE_SPIN
    jne sf_spin_kept
    sf_fail sf_p_spin, sf_c_kick, <qword ptr [SFM+M_AP_GOT]>, <qword ptr [SFM+M_AP_WANT]>
sf_spin_kept:
    sf_want <qword ptr [SFM+M_OUT]>, 1, sf_p_spin, sf_c_out
    ; the three NMIs of parts 3 and 4: the board's kick is none
    sf_want <qword ptr [SFA1+A_NMI]>, 3, sf_p_spin, sf_c_nmicount
    sf_say sf_t_spin

IFDEF SMP_FIXTURE_FEXIT
    sf_touch
    ; ---- Part 9: both vCPUs compute, each with its own timer. Between the
    ; store that starts a timer and its interrupt neither loop exits. ----
    mov qword ptr [SFM+M_BUSY], 0
    sf_do CMD_COMPUTE, 0
    lea rdi, [SFM+M_BUSY]
    mov esi, 1
    call sf_compute
    jnc sf_compute_both
    sf_fail sf_p_compute, sf_c_computes, 0, 1
sf_compute_both:
    lea rdi, [SFA0+A_HITS+64]
    call sf_computes
    jnc sf_compute_ended
    sf_fail sf_p_compute, sf_c_own, r14, rsi
sf_compute_ended:
    sf_done sf_p_compute, sf_c_vcpu1
    sf_want <qword ptr [SFM+M_AP_FAIL]>, 0, sf_p_compute, sf_c_vcpu1
    sf_say sf_t_compute

    ; ---- Part 10: the RTC while both compute. vCPU 0 makes its last exit when
    ; it turns the periodic interrupt on; vCPU 1's only exits are its EOIs. ----
    mov eax, SF_IOAPIC + 83h    ; present, writable, 2 MiB, as the APIC's leaf
    mov [SfStart+SF_OFF_PD_APIC+SF_IOAPIC_PDE], rax
    mov qword ptr [SFM+M_BUSY], 0
    sf_do CMD_RTC, 0
    lea rdi, [SFM+M_BUSY]
    mov esi, 1
    call sf_compute
    jnc sf_rtc_both
    sf_fail sf_p_rtc, sf_c_computes, 0, 1
sf_rtc_both:
    mov ebx, SF_IOAPIC          ; IRQ8: registers 21h and 20h through IOREGSEL
    sf_apic 0, 21h              ; and IOWIN; fixed, edge, to APIC ID 1
    sf_apic 10h, SF_DEST_1
    sf_apic 0, 20h
    sf_apic 10h, SF_VEC_BASE + 5
    mov ebx, SF_APIC
    mov al, 42h                 ; PIE; register A keeps its 1024 Hz
    call sf_rtc_b
    lea rdi, [SFM+M_DONE]
    mov rsi, [SFM+M_SEQ]
    call sf_compute
    mov r14, [SFA1+A_HITS+40]   ; the verdict: vCPU 1's bound may have ended both loops
    mov al, 2
    call sf_rtc_b
    mov ebx, SF_IOAPIC
    sf_apic 10h, SF_LVT_MASKED  ; IOREGSEL still names register 20h
    mov ebx, SF_APIC
    cmp r14, [SFM+M_BUSY]
    jae sf_rtc_ended
    sf_fail sf_p_rtc, sf_c_edges, r14, <qword ptr [SFM+M_BUSY]>
sf_rtc_ended:
    sf_want <qword ptr [SFM+M_AP_FAIL]>, 0, sf_p_rtc, sf_c_vcpu1
    sf_say sf_t_rtc
    sf_touch
ENDIF

    sf_do CMD_HALT, 0
    sf_expect [SFM+M_HALTING], 1, sf_p_spin, sf_c_halt
    sf_touch

    ; ---- Part 12: two starts on pages nobody has executed. The first one goes
    ; the firmware's way. vCPU 1 then waits for a command in 64-bit code, where
    ; the INIT of the second one meets it. ----
    call sf_fresh_start
    sf_expect [SFM+M_AP_HERE], 1, sf_p_apstart, sf_c_first
    call sf_delay               ; time for a second arrival to show
    sf_want <qword ptr [SFM+M_FRESH]>, 1, sf_p_apstart, sf_c_entry
    sf_want <qword ptr [SFM+M_ARRIVALS]>, 2, sf_p_apstart, sf_c_entry
    mov edi, SF_FRESH_SAID
    sf_want <qword ptr [rdi]>, 1, sf_p_apstart, sf_c_count64
    mov edi, SF_HIGH_SAID
    sf_want <qword ptr [rdi]>, 0, sf_p_apstart, sf_c_store
    mov edi, SF_FRESH_ASK
    mov qword ptr [rdi], SF_ASKED
    call sf_fresh_start
    sf_expect [SFM+M_AP_HERE], 1, sf_p_apstart, sf_c_second
    call sf_delay
    sf_want <qword ptr [SFM+M_FRESH]>, 2, sf_p_apstart, sf_c_entry
    sf_want <qword ptr [SFM+M_ARRIVALS]>, 3, sf_p_apstart, sf_c_entry
    mov edi, SF_FRESH_SAID
    sf_want <qword ptr [rdi]>, 2, sf_p_apstart, sf_c_count64
    mov edi, SF_HIGH_SAID
    sf_want <qword ptr [rdi]>, SF_ASKED, sf_p_apstart, sf_c_store
    ; it takes commands again, and this one is the last
    mov qword ptr [SFM+M_HALTING], 0
    sf_do CMD_HALT, 0
    sf_expect [SFM+M_HALTING], 1, sf_p_apstart, sf_c_halt
    sf_want <qword ptr [SFM+M_AP_FAIL]>, 0, sf_p_apstart, sf_c_vcpu1
    sf_say sf_t_apstart

    ; ---- Verdict: vCPU 1 has halted; the last line, then vCPU 0 halts ----
    sf_say sf_t_pass
    jmp sf_halt
    sf_touch_here

; Part 12: INIT and STARTUP for vCPU 1, which then reports in M_AP_HERE. In:
; RBX = xAPIC base. Clobbers RAX, RDX.
sf_fresh_start:
    mov qword ptr [SFM+M_AP_HERE], 0
    sf_ipi SF_DEST_1, SF_ICR_INIT
    sf_apic SF_R_ICRL, SF_ICR_SIPI + SF_VEC_FRESH
    ret

; In: EAX = command, RDX = argument. Hands the command to vCPU 1. Out: RSI =
; its sequence number. Clobbers RAX.
sf_cmd:
    mov [SFM+M_CMD], rax
    mov [SFM+M_ARG], rdx
    mov rsi, [SFM+M_SEQ]
    inc rsi
    mov [SFM+M_SEQ], rsi
    ret

; Before a command that halts vCPU 1: clear the two words it reports with.
; Clobbers nothing.
sf_halt_words:
    mov qword ptr [SFM+M_ASLEEP], 0
    mov qword ptr [SFM+M_WOKE], 0
    ret

; The gate of every vector without a case.
sf_trap:
    cli
    cmp qword ptr gs:[A_ME], 0
    jne sf_ap_trap
    mov r12, [rsp]
    mov r13, [rsp+8]
    mov ebx, SF_APIC
    call sf_own_com
    cmp qword ptr [SFM+M_STARTED], 0
    je short sf_trap_print
    sf_apic SF_R_ICRH, SF_DEST_1
    sf_apic SF_R_ICRL, SF_ICR_INIT
sf_trap_print:
    sf_say sf_t_trap
    mov rax, r12
    call sf_hex
    sf_say sf_t_s1
    mov rax, r13
    call sf_hex
    call sf_crlf
    jmp sf_halt
sf_ap_trap:
    mov qword ptr [SFM+M_AP_FAIL], AP_TRAP
    jmp sf_ap_halt
    sf_touch_here

; ---- vCPU 1 ----
; Entry from the pages of part 12: counted, also with a locked store into the
; start page, as the firmware's start code does it; then the same way.
SfApFresh LABEL BYTE
    lock inc qword ptr [SFM+M_FRESH]
    mov eax, SF_FRESH_SAID
    lock inc qword ptr [rax]
    jmp sf_ap_start
; Entry from the late start page: counted, then the same way.
SfApLate LABEL BYTE
    lock inc qword ptr [SFM+M_LATE]
; Entry from the start page: 64-bit mode, CS = 18h, IF = 0, no stack.
SfApStart LABEL BYTE
sf_ap_start:
    cld
    lock inc qword ptr [SFM+M_ARRIVALS]
    lea rsp, [SfStart+SF_OFF_STACK1+1000h]
    sub rsp, 16
    mov word ptr [rsp+6], SF_GDT_LIMIT
    lea rax, [SfStart+SF_OFF_GDT]
    mov [rsp+8], rax
    lgdt fword ptr [rsp+6]      ; CS = 18h names 64-bit code here too
    mov word ptr [rsp+6], 0FFFh
    lea rax, [SfStart+SF_OFF_IDT]
    mov [rsp+8], rax
    lidt fword ptr [rsp+6]
    add rsp, 16
    mov eax, SF_SEL_DATA
    mov ds, eax
    mov es, eax
    mov ss, eax
    mov eax, SF_SEL_AREA1
    mov gs, eax
    mov qword ptr gs:[A_ME], 1
    mov rax, [SFM+M_SEQ]        ; the commands given to an earlier start are
    mov gs:[A_SEQ], rax         ; not for this one
    mov ebx, SF_APIC
    mov edx, SF_R_ID
    call sf_apic_read
    mov [SFM+M_ID1_APIC], rax
    mov eax, 1
    xor ecx, ecx
    cpuid
    mov [SFM+M_ID1_EBX], rbx
    mov ebx, SF_APIC
    mov ecx, 1Bh
    rdmsr
    shl rdx, 32
    or rax, rdx
    mov [SFM+M_ID1_BASE], rax
    sf_apic SF_R_SVR, SF_SVR_ON
    sf_apic SF_R_LDR, 2000000h  ; logical ID 02h
    mov qword ptr [SFM+M_AP_HERE], 1

; Commands of vCPU 0, one at a time, taken with IF = 1. Each sf_ap_ branch
; below is entered with RDX = the command's argument and ends at sf_ap_done
; (sf_ap_stop and a lost command end in sf_ap_halt); it may change every
; register but RSP and GS.
sf_ap_next:
    inc qword ptr gs:[A_SEQ]
    sti
    lea rdi, [SFM+M_SEQ]
    mov rsi, gs:[A_SEQ]
    mov r8, SF_BOUND1
    call sf_wait
    jc sf_ap_lost
    mov rax, [SFM+M_CMD]
    mov rdx, [SFM+M_ARG]
    cmp eax, CMD_SEND
    je sf_ap_send
    cmp eax, CMD_TPR
    je sf_ap_tpr
    cmp eax, CMD_HLT1
    je sf_ap_hlt1
    cmp eax, CMD_HLT0
    je sf_ap_hlt0
    cmp eax, CMD_TIMER
    je sf_ap_timer
    cmp eax, CMD_CLOCK
    je sf_ap_clock
    cmp eax, CMD_REGS
    je sf_ap_regs
    cmp eax, CMD_SPIN
    je sf_ap_spin
    cmp eax, CMD_HALT
    je sf_ap_stop
IFDEF SMP_FIXTURE_STORM
    cmp eax, CMD_STORM
    je sf_ap_storm
    cmp eax, CMD_DRS
    je sf_ap_drs
ENDIF
IFDEF SMP_FIXTURE_FEXIT
    cmp eax, CMD_COMPUTE
    je sf_ap_compute
    cmp eax, CMD_RTC
    je sf_ap_rtc
ENDIF
sf_ap_lost:
    mov qword ptr [SFM+M_AP_FAIL], AP_NOCMD
sf_ap_halt:
    cli
    hlt
    jmp sf_ap_halt
sf_ap_done:                     ; a command jumps here when it has finished
    mov rax, gs:[A_SEQ]
    mov [SFM+M_DONE], rax
    jmp sf_ap_next
    sf_touch_here

sf_ap_send:                     ; RDX = ICR high : low
    mov r8d, edx
    shr rdx, 32
    mov eax, edx
    mov edx, SF_R_ICRH
    call sf_apic_write
    sf_apic SF_R_ICRL, r8d
    jmp sf_ap_done
sf_ap_tpr:                      ; EDX = the task priority
    mov eax, edx
    mov edx, SF_R_TPR
    call sf_apic_write
    jmp sf_ap_done
sf_ap_hlt1:
    cli                         ; nothing is taken before the HLT
    mov qword ptr [SFM+M_ASLEEP], 1
    sti
    hlt
    mov qword ptr [SFM+M_WOKE], 1
    jmp sf_ap_done
sf_ap_hlt0:
    cli
    mov qword ptr [SFM+M_ASLEEP], 1
    hlt                         ; only an NMI may end this
    mov qword ptr [SFM+M_WOKE], 1
    sti                         ; the fixed vector sent meanwhile is taken here
    nop
    nop
    jmp sf_ap_done
sf_ap_timer:
    cli
    sf_apic SF_R_TDCR, 0Bh      ; divide by 1
    sf_apic SF_R_LVTT, SF_VEC_BASE + 8
    sf_apic SF_R_TICR, SF_TIMER_NS
    sti
    hlt
    mov qword ptr [SFM+M_WOKE], 1
    sf_apic SF_R_LVTT, SF_LVT_MASKED
    jmp sf_ap_done
sf_ap_clock:
    mov r15d, 1
sf_ap_turn:
    lea rdi, [SFM+M_TURN]
    mov rsi, r15
    mov r8, SF_BOUND1
    call sf_wait
    jc sf_ap_lost
    call sf_tsc
    mov rcx, [SFM+M_LAST]
    cmp rax, rcx
    jae short sf_ap_kept
    mov [SFM+M_CLK_GOT], rax
    mov [SFM+M_CLK_WANT], rcx
    mov qword ptr [SFM+M_AP_FAIL], AP_CLOCK
sf_ap_kept:
    mov [SFM+M_LAST], rax
    inc r15
    mov [SFM+M_TURN], r15
    inc r15
    cmp r15, 2 * SF_ROUNDS
    jb short sf_ap_turn
    jmp sf_ap_done
sf_ap_regs:
    cli
    call sf_regs
    mov ebx, SF_APIC
    mov r15d, SF_REG_PASSES     ; one NMI for each HLT vCPU 0 may hang in
sf_ap_watch:
    lea rdi, [SFM+M_REGS0]
    mov esi, 1
    mov r8d, SF_BOUND0
    call sf_wait
    jnc sf_ap_done
    sf_ipi 0, SF_ICR_NMI
    dec r15d
    jnz sf_ap_watch
    jmp sf_ap_done
sf_ap_spin:                     ; part 8
    cli
    sf_apic SF_R_LVTT, SF_LVT_MASKED
    call sf_pattern
    sf_case SF_CASE_SPIN, sf_stub_spin, SF_SKIP_FLAGS
    lock bts qword ptr [SFM+M_COM], 0
    jc sf_ap_done               ; vCPU 0 is printing a failure
    sf_say sf_t_spin_out        ; the one line vCPU 1 prints
    mov qword ptr [SFM+M_OUT], 1
    jmp sf_ap_done
IFDEF SMP_FIXTURE_FEXIT
sf_ap_compute:                  ; part 9
    mov ebx, SF_APIC            ; part 8 left a pattern's remains in it
    mov qword ptr [SFM+M_BUSY], 1
    lea rdi, [SFA1+A_HITS+64]
    call sf_computes
    jnc sf_ap_done
sf_ap_not_ended:
    mov qword ptr [SFM+M_AP_FAIL], AP_COMPUTE
    jmp sf_ap_done
sf_ap_rtc:                      ; part 10
    lea rdi, [SFA1+A_HITS+40]
    mov rsi, [rdi]
    add rsi, SF_RTC_EDGES
    mov [SFM+M_BUSY], rsi
    call sf_compute
    jc sf_ap_not_ended
    jmp sf_ap_done
ENDIF
sf_ap_stop:
    mov rax, gs:[A_SEQ]
    mov [SFM+M_DONE], rax
    mov qword ptr [SFM+M_HALTING], 1
    jmp sf_ap_halt
    sf_touch_here

IFDEF SMP_FIXTURE_STORM
sf_ap_drs:
    mov rax, dr0
    mov [SFM+M_DR0], rax
    mov rax, dr7
    mov [SFM+M_DR7], rax
    jmp sf_ap_done
sf_ap_storm:                    ; EDX = 0 CODE, 1 STACK
    cli
    mov qword ptr [SFM+M_STORMING], 1
    test edx, edx
    jnz short sf_ap_storm_stack
    lea rax, sf_db_again
    mov dr0, rax
    mov eax, 401h               ; L0; instruction
    mov dr7, rax
    jmp sf_db_again
sf_ap_storm_stack:
    ; a TSS with IST 1, its descriptor (available 64-bit TSS) and the gate
    lea rdi, [SFA1+SF_AREA_TSS]
    lea rax, [SFA1+1000h]
    mov [rdi+24h], rax
    mov eax, edi
    and eax, 0FFFFFFh
    shl rax, 16
    mov rcx, 890000000067h
    or rax, rcx
    mov ecx, edi
    shr ecx, 24
    shl rcx, 56
    or rax, rcx
    lea rdi, [SfStart+SF_OFF_GDT]
    mov [rdi+SF_SEL_TSS], rax
    mov qword ptr [rdi+SF_SEL_TSS+8], 0
    sub rsp, 16
    mov word ptr [rsp+6], SF_SEL_TSS + 15
    mov [rsp+8], rdi
    lgdt fword ptr [rsp+6]
    add rsp, 16
    mov eax, SF_SEL_TSS
    ltr ax
    lea rdi, [SfStart+SF_OFF_IDT]
    mov byte ptr [rdi+16+4], 1  ; vector 1: IST 1
    lea rdi, [SFA1+1000h-28h]   ; where the frame's RIP goes
    mov dr0, rdi
    mov eax, 90401h             ; L0; write, 8 bytes
    mov dr7, rax
    mov [rdi], rax              ; the first hit
    jmp sf_db_again
; #DB of the storms. Does not return.
sf_db:
    inc qword ptr [SFM+M_DBS]
    lea rsp, [SfStart+SF_OFF_STACK1+1000h]
sf_db_again:                    ; CODE: the breakpoint
    nop
    mov qword ptr [SFM+M_LEFT], 1
    jmp sf_ap_halt
    sf_touch_here
ENDIF

; ---- Part 7 ----
; Run the cases SF_REG_PASSES times. In: GS = the vCPU's record, IF = 0.
; Clobbers every general register but RSP, and XMM0 to XMM15. Returns when
; every value was kept; otherwise it goes to sf_regs_lost.
sf_regs:
    mov qword ptr gs:[A_PASSES], SF_REG_PASSES
sf_regs_pass:
    call sf_pattern
    sf_input 0, 1
    sf_input 1, 0
    sf_case 0, sf_stub_cpuid, 0Fh
    call sf_pattern
    sf_input 1, 1Bh
    sf_case 1, sf_stub_rdmsr, 5
    call sf_pattern
    sf_input 1, 1Bh
    mov ecx, 1Bh
    rdmsr
    mov gs:[A_PAT], rax         ; the value read, both halves zero-extended
    mov gs:[A_PAT + 16], rdx
    sf_case 2, sf_stub_wrmsr, 0
    call sf_pattern
    sf_case 3, sf_stub_rdtsc, 5
    call sf_pattern
    sf_input 2, 3FDh            ; COM1 line status
    sf_case 4, sf_stub_in, 0
    call sf_pattern
    sf_input 2, 0CF8h           ; PCI configuration address latch
    sf_input 0, 0
    sf_case 15, sf_stub_out, 0
    call sf_pattern
    sf_input 3, SF_APIC
    sf_input 2, SF_R_ID
    sf_case 5, sf_stub_read, 1
    call sf_pattern
    sf_input 3, SF_APIC
    sf_input 2, SF_R_TPR
    sf_input 0, 0
    sf_case 6, sf_stub_write, 0
    call sf_pattern
    sf_input 0, SF_CR4
    sf_case 7, sf_stub_cr4, 0
    ; a sub-class in the xAPIC TPR makes the MOV to CR8 an exit
    mov ebx, SF_APIC
    sf_apic SF_R_TPR, 5
    call sf_pattern
    sf_input 0, 0
    sf_case 8, sf_stub_cr8, 0
    call sf_pattern
    sf_case 9, sf_stub_dr7, 1
    call sf_pattern
    sf_case 14, sf_stub_drw, 0  ; does not exit; nothing enables DR0
    call sf_pattern
    mov qword ptr gs:[A_UDSKIP], 2
    sf_case 10, sf_stub_ud, 0
    ; VMMCALL exits and the board injects #UD: no interface is offered
    call sf_pattern
    mov qword ptr gs:[A_UDSKIP], 3
    sf_case 13, sf_stub_vmmcall, 0
    call sf_pattern
    mov qword ptr gs:[A_UDSKIP], 3
    sf_case 16, sf_stub_rdtscp, 0
    call sf_pattern
    mov qword ptr gs:[A_UDSKIP], 3
    sf_case 17, sf_stub_stgi, 0
    call sf_pattern
    sf_input 1, 0               ; XCR0
    mov qword ptr gs:[A_UDSKIP], 3
    sf_case 20, sf_stub_xsetbv, 0
    call sf_pattern
    sf_input 1, 0               ; the divisor
    mov qword ptr gs:[A_UDSKIP], 2
    sf_case SF_CASE_DE, sf_stub_de, 0
    ; the own timer ends the HLT; its handler preserves every register
    mov ebx, SF_APIC
    sf_apic SF_R_TDCR, 0Bh
    sf_apic SF_R_LVTT, SF_VEC_BASE + 9
    sf_apic SF_R_TICR, SF_HLT_NS
    call sf_pattern
    sf_case 11, sf_stub_hlt, 0
    mov ebx, SF_APIC
    sf_apic SF_R_LVTT, SF_LVT_MASKED
    ; vCPU 0 alone: its first pass makes the first fetch from the touch page
    ; and then the first store into it
    cmp qword ptr gs:[A_ME], 0
    jne sf_regs_counted
    call sf_pattern
    lea rax, [SfStart+SF_OFF_TOUCH]
    mov gs:[A_PAT], rax
    sf_case 12, sf_stub_fetch, 0
    call sf_pattern
    lea rax, [SfStart+SF_OFF_TOUCH]
    mov gs:[A_PAT], rax
    sf_case 19, sf_stub_store, 0
sf_regs_counted:
    dec qword ptr gs:[A_PASSES]
    jnz sf_regs_pass
    ret
    sf_touch_here

; Fill the patterns: a value says which vCPU, which call of this routine and
; which register it belongs to, so that the values of an earlier call do not
; match. The stack pointer's pattern is an address inside the vCPU's own stack
; page. Clobbers RAX, RCX, RDX, RDI, R8.
sf_pattern:
    mov rdx, 5A00000000000000h
    mov rax, gs:[A_ME]
    shl rax, 40
    or rdx, rax
    inc qword ptr gs:[A_CALLS]  ; bits 39:32; far fewer than 256 calls
    mov rax, gs:[A_CALLS]
    shl rax, 32
    or rdx, rax
    mov eax, SF_FLAGS_ODD       ; the status flags take two patterns by turns
    test byte ptr gs:[A_CALLS], 1
    jnz short sf_pattern_flags
    mov eax, SF_FLAGS_EVEN
sf_pattern_flags:
    mov gs:[A_FLAGS], rax
    xor ecx, ecx
sf_pattern_next:
    mov eax, ecx
    inc eax
    imul rax, rax, 1010101h
    or rax, rdx
    mov gs:[rcx*8 + A_PAT], rax
    lea edi, [rcx + rcx]
    mov r8, rax
    bts r8, 48
    mov gs:[rdi*8 + A_PATX], r8
    not r8
    mov gs:[rdi*8 + A_PATX + 8], r8
    inc ecx
    cmp ecx, 16
    jb short sf_pattern_next
    lea rax, [SfStart+SF_OFF_STACK0+800h]
    mov rcx, gs:[A_ME]
    shl rcx, 12
    add rax, rcx
    mov gs:[A_PAT + 8*4], rax
    ret

; In: RAX = the instruction's stub, R15D = the registers it may change
; (bit 16: the status flags). Loads every register and the status flags from
; the patterns, runs the stub, which ends at sf_regs_back, and compares.
; Returns when every other value was kept.
sf_regs_run:
    mov gs:[A_STUB], rax
    mov dword ptr gs:[A_SKIP], r15d
    mov gs:[A_RSP], rsp
sf_n = 0
REPEAT 16
    sf_xmm_load %sf_n
    sf_n = sf_n + 1
ENDM
    mov rax, gs:[A_PAT]
    mov rcx, gs:[A_PAT + 8]
    mov rdx, gs:[A_PAT + 16]
    mov rbx, gs:[A_PAT + 24]
    mov rsp, gs:[A_PAT + 32]
    mov rbp, gs:[A_PAT + 40]
    mov rsi, gs:[A_PAT + 48]
    mov rdi, gs:[A_PAT + 56]
    mov r8, gs:[A_PAT + 64]
    mov r9, gs:[A_PAT + 72]
    mov r10, gs:[A_PAT + 80]
    mov r11, gs:[A_PAT + 88]
    mov r12, gs:[A_PAT + 96]
    mov r13, gs:[A_PAT + 104]
    mov r14, gs:[A_PAT + 112]
    mov r15, gs:[A_PAT + 120]
    push qword ptr gs:[A_FLAGS] ; on the pattern's stack, inside its page
    popfq
    jmp qword ptr gs:[A_STUB]
sf_regs_back:
    mov gs:[A_GOT], rax
    mov gs:[A_GOT + 8], rcx
    mov gs:[A_GOT + 16], rdx
    mov gs:[A_GOT + 24], rbx
    mov gs:[A_GOT + 32], rsp
    mov gs:[A_GOT + 40], rbp
    mov gs:[A_GOT + 48], rsi
    mov gs:[A_GOT + 56], rdi
    mov gs:[A_GOT + 64], r8
    mov gs:[A_GOT + 72], r9
    mov gs:[A_GOT + 80], r10
    mov gs:[A_GOT + 88], r11
    mov gs:[A_GOT + 96], r12
    mov gs:[A_GOT + 104], r13
    mov gs:[A_GOT + 112], r14
    mov gs:[A_GOT + 120], r15
sf_n = 0
REPEAT 16
    sf_xmm_save %sf_n
    sf_n = sf_n + 1
ENDM
    mov rsp, gs:[A_RSP]
    pushfq                      ; nothing above has changed a flag
    pop qword ptr gs:[A_GOTF]
    mov edx, dword ptr gs:[A_SKIP]
    xor ebx, ebx                ; register number
sf_regs_gpr:
    bt edx, ebx
    jc short sf_regs_next
    mov rax, gs:[rbx*8 + A_GOT]
    mov rcx, gs:[rbx*8 + A_PAT]
    cmp rax, rcx
    jne sf_regs_lost
sf_regs_next:
    inc ebx
    cmp ebx, 16
    jb short sf_regs_gpr
    xor ebx, ebx                ; quadword of XMM0 to XMM15
sf_regs_xmm:
    mov rax, gs:[rbx*8 + A_GOTX]
    mov rcx, gs:[rbx*8 + A_PATX]
    cmp rax, rcx
    jne sf_regs_lost
    inc ebx
    cmp ebx, 32
    jb short sf_regs_xmm
    bt edx, 16
    jc short sf_regs_noflags
    mov rax, gs:[A_GOTF]
    and eax, SF_FLAGS_MASK
    mov rcx, gs:[A_FLAGS]
    and ecx, SF_FLAGS_MASK
    cmp rax, rcx
    jne sf_regs_lost
sf_regs_noflags:
    cmp qword ptr gs:[A_UDSKIP], 0
    jne short sf_regs_noud
    ret
sf_regs_noud:                   ; the case's #UD or #DE did not arrive
    mov eax, 1
    xor ecx, ecx
; In: RAX = the value found, RCX = the value that was loaded, GS:[A_KIND] =
; the case. vCPU 0 prints the FAIL line; vCPU 1 leaves it to vCPU 0 and
; finishes the command.
sf_regs_lost:
    mov r12, rax
    mov r13, rcx
    mov ebx, SF_APIC
    cmp qword ptr gs:[A_ME], 0
    jne short sf_regs_lost_ap
    mov eax, dword ptr gs:[A_KIND]
    call sf_kind_name
    lea r14, sf_p_regs
    mov r15d, sf_p_regs_len
    jmp sf_failed
sf_regs_lost_ap:
    mov [SFM+M_AP_GOT], r12
    mov [SFM+M_AP_WANT], r13
    mov rax, gs:[A_KIND]
    add rax, AP_REGS
    mov [SFM+M_AP_FAIL], rax
    lea rsp, [SfStart+SF_OFF_STACK1+1000h]
    jmp sf_ap_done

; In: EAX = case number of part 7. Out: RDI = its name, EBP = the length.
; Clobbers RAX.
sf_kind_name:
    lea rdi, sf_kind_table
    mov ebp, dword ptr [rdi + rax*8 + 4]
    mov eax, dword ptr [rdi + rax*8]
    lea rdi, SfStart
    add rdi, rax
    ret
    sf_touch_here

; The instructions of part 7, one stub each. In: the registers of the case.
; Each leaves through sf_regs_back with RSP as loaded.
sf_stub_cpuid:
    cpuid
    jmp sf_regs_back
sf_stub_rdmsr:
    rdmsr
    jmp sf_regs_back
sf_stub_wrmsr:
    wrmsr
    jmp sf_regs_back
sf_stub_rdtsc:
    rdtsc
    jmp sf_regs_back
sf_stub_in:
    in al, dx                   ; one byte: bits 63:8 of RAX stay
    mov al, byte ptr gs:[A_PAT]
    jmp sf_regs_back
sf_stub_out:
    out dx, eax
    jmp sf_regs_back
sf_stub_drw:
    mov dr0, rax
    jmp sf_regs_back
sf_stub_vmmcall:
    vmmcall
    jmp sf_regs_back
sf_stub_rdtscp:
    rdtscp
    jmp sf_regs_back
sf_stub_stgi:
    stgi
    jmp sf_regs_back
sf_stub_xsetbv:
    xsetbv                      ; CR4.OSXSAVE = 0: #UD
    jmp sf_regs_back
sf_stub_de:
    div ecx                     ; ECX = 0
    jmp sf_regs_back
sf_stub_read:
    mov eax, dword ptr [rbx+rdx]
    jmp sf_regs_back
sf_stub_write:
    mov dword ptr [rbx+rdx], eax
    jmp sf_regs_back
sf_stub_cr4:
    mov cr4, rax
    jmp sf_regs_back
sf_stub_cr8:
    mov cr8, rax
    jmp sf_regs_back
sf_stub_dr7:
    mov rax, dr7
    jmp sf_regs_back
sf_stub_ud:
    ud2
    jmp sf_regs_back
sf_stub_hlt:
    sti                         ; shadow: the timer is taken after the HLT
    hlt
    cli
    jmp sf_regs_back
sf_stub_fetch:
    call rax
    jmp sf_regs_back
sf_stub_spin:                   ; part 8: READY, then the loop that never exits
    cmp byte ptr [SFM+M_GO], 0  ; the loop's page is touched before the loop
    mov byte ptr [SFM+M_READY], 1
sf_spinning:
    pause
    cmp byte ptr [SFM+M_GO], 0
    je short sf_spinning
    jmp sf_regs_back
sf_stub_store:
    mov dword ptr [rax+8], ebx  ; behind the RET of the page just executed
    jmp sf_regs_back
    sf_touch_here

; #UD and #DE: expected once per armed case of part 7; the handler steps over
; the instruction and clears the word. Each vector has its own gate. A #UD in
; the DE case (a #DE injected as #UD) is stepped over but leaves the word set,
; so that the case fails; a #DE in any other case traps. Both preserve every
; register.
sf_de:
    cmp qword ptr gs:[A_KIND], SF_CASE_DE
    jne sf_trap
    cmp qword ptr gs:[A_UDSKIP], 0
    je sf_trap
    push rax
    mov rax, gs:[A_UDSKIP]
    add qword ptr [rsp+8], rax
    mov qword ptr gs:[A_UDSKIP], 0
    pop rax
    iretq
sf_ud:
    cmp qword ptr gs:[A_UDSKIP], 0
    je sf_trap
    push rax
    mov rax, gs:[A_UDSKIP]
    add qword ptr [rsp+8], rax
    pop rax
    cmp qword ptr gs:[A_KIND], SF_CASE_DE
    je short sf_ud_kept
    mov qword ptr gs:[A_UDSKIP], 0
sf_ud_kept:
    iretq
    sf_touch_here

; ---- Handlers. Each preserves every register; IST 0, no privilege change. ----
    sf_irq 0
    sf_irq 1
    sf_irq 2
    sf_irq 3
    sf_irq 4
    sf_irq 5
    sf_irq 6
    sf_irq 7
    sf_irq 8
    sf_irq 9
sf_eoi:
    push rax
    push rbx
    push rdx
    mov ebx, SF_APIC
    sf_apic SF_R_EOI, 0
    pop rdx
    pop rbx
    pop rax
    iretq

; NMI. Counts the entry and whether another NMI handler was running. vCPU 1's
; handler stays while M_NMI_HOLD is set, leaving guest mode with CPUID, so
; that an NMI sent meanwhile meets a processor that is in the handler.
sf_nmi:
    push rax
    push rbx
    push rcx
    push rdx
    inc qword ptr gs:[A_DEPTH]
    cmp qword ptr gs:[A_DEPTH], 1
    je short sf_nmi_counted
    inc qword ptr gs:[A_NESTED]
sf_nmi_counted:
    inc qword ptr gs:[A_NMI]
    cmp qword ptr gs:[A_NMI], 2
    jne short sf_nmi_hold
    call sf_tsc
    mov gs:[A_ENTER2], rax
sf_nmi_hold:
    cmp qword ptr gs:[A_ME], 1
    jne short sf_nmi_out
    cmp qword ptr gs:[A_DEPTH], 1
    jne short sf_nmi_out
    cmp qword ptr [SFM+M_NMI_HOLD], 0
    je short sf_nmi_out
    mov qword ptr [SFM+M_HELD], 1
    mov ecx, SF_HOLD_EXITS
sf_nmi_wait:
    push rcx
    xor eax, eax
    cpuid
    pop rcx
    cmp qword ptr [SFM+M_NMI_HOLD], 0
    je short sf_nmi_released
    dec ecx
    jnz short sf_nmi_wait
    mov qword ptr [SFM+M_AP_FAIL], AP_HOLD
sf_nmi_released:
    call sf_tsc
    mov gs:[A_LEFT], rax
sf_nmi_out:
    dec qword ptr gs:[A_DEPTH]
    pop rdx
    pop rcx
    pop rbx
    pop rax
    iretq
    sf_touch_here

; Final stop of vCPU 0. In: RBX = xAPIC base, a usable stack. IF = 0 and the
; timer masked: with no vCPU able to run the board takes GUEST HLT.
sf_halt:
    cli
    sf_apic SF_R_LVTT, SF_LVT_MASKED
    hlt
    jmp sf_halt

; In: R14/R15D = part name and length, RDI/EBP = case name and length,
; R12 = got, R13 = want. Stops vCPU 1 with INIT when it was started, prints
; the FAIL line and halts.
sf_failed:
    cli
    mov ebx, SF_APIC
    call sf_own_com
    cmp qword ptr [SFM+M_STARTED], 0
    je sf_failed_print
    sf_apic SF_R_ICRH, SF_DEST_1
    sf_apic SF_R_ICRL, SF_ICR_INIT
sf_failed_print:
    sf_say sf_t_head
    mov rsi, r14
    mov ecx, r15d
    call sf_print
    sf_say sf_t_fail_case
    mov rsi, rdi
    mov ecx, ebp
    call sf_print
    sf_say sf_t_got
    mov rax, r12
    call sf_hex
    sf_say sf_t_want
    mov rax, r13
    call sf_hex
    sf_say sf_t_ap
    mov rax, [SFM+M_AP_FAIL]
    call sf_hex
    call sf_crlf
    jmp sf_halt

; vCPU 0, before it prints a failure: after the return vCPU 1 writes nothing.
; Either vCPU 0 takes M_COM, which vCPU 1 then cannot, or vCPU 1 has it and
; vCPU 0 waits for the end of its line (M_OUT), ten seconds at most. Clobbers
; RAX, RCX, RDX, RSI, R8, R9.
sf_own_com:
    lock bts qword ptr [SFM+M_COM], 0
    jnc short sf_own_done
    push rdi
    lea rdi, [SFM+M_OUT]
    mov esi, 1
    mov r8d, SF_BOUND0
    call sf_wait
    pop rdi
sf_own_done:
    ret

; In: RDI = address of a quadword, RSI = value, R8 = bound in TSC ticks.
; Waits until the quadword is at least the value. Out: CF = 1 when the bound
; passed first. Preserves RDI, RSI, R8; clobbers RAX, RCX, RDX, R9. RFLAGS.IF
; is the caller's.
sf_wait:
    call sf_tsc
    lea r9, [rax+r8]
sf_wait_round:
    mov ecx, SF_SPINS
sf_wait_spin:
    cmp [rdi], rsi
    jae sf_wait_done
    pause
    dec ecx
    jnz sf_wait_spin
    call sf_tsc
    cmp rax, r9
    jb sf_wait_round
    cmp [rdi], rsi
    jae sf_wait_done
    stc
    ret
sf_wait_done:
    clc
    ret

; About 100 ms of the guest TSC. Clobbers RAX, RCX, RDX, RSI, RDI, R8, R9.
sf_delay:
    lea rdi, [SFM+M_ZERO]
    mov esi, 1
    mov r8d, SF_SETTLE
    jmp sf_wait

IFDEF SMP_FIXTURE_FEXIT
; In: RDI = address of a quadword, RSI = value. Computes, with no instruction
; that exits, until the quadword is at least the value. Out: CF = 1 when
; SF_NOEXIT turns passed first. Clobbers RCX.
sf_compute:
    mov ecx, SF_NOEXIT
sf_compute_turn:
    cmp [rdi], rsi
    jae short sf_compute_done   ; CF = 0
    pause
    dec ecx
    jnz short sf_compute_turn
    stc
sf_compute_done:
    ret

; In: RDI = address of the vCPU's own count of vector 58h, RBX = xAPIC base,
; IF = 1. SF_COMPUTES times: start the own one-shot timer and compute until its
; interrupt has come. Out: CF = 1 when one did not come, then R14 = the count at
; the end of that loop, before any exit, and RSI = the count it waited for.
; Clobbers RAX, RCX, RDX, RSI, R14, R15.
sf_computes:
    mov r15d, SF_COMPUTES
    sf_apic SF_R_TDCR, 0Bh      ; divide by 1
    sf_apic SF_R_LVTT, SF_VEC_BASE + 8
sf_computes_next:
    mov rsi, [rdi]
    inc rsi
    sf_apic SF_R_TICR, SF_TIMER_NS
    call sf_compute
    mov r14, [rdi]
    jc short sf_computes_end
    dec r15d                    ; keeps CF
    jnz short sf_computes_next
sf_computes_end:
    sf_apic SF_R_LVTT, SF_LVT_MASKED    ; changes no flag
    ret

; In: AL = value for register B of the RTC. Clobbers RAX, RDX; keeps the flags.
sf_rtc_b:
    mov ah, al
    mov edx, 70h
    mov al, 0Bh
    out dx, al
    mov edx, 71h
    mov al, ah
    out dx, al
    ret
ENDIF

; Out: RAX = TSC. Clobbers RDX.
sf_tsc:
    rdtsc
    shl rdx, 32
    or rax, rdx
    ret

sf_crlf:                        ; Clobbers RAX, RDX
    mov edx, 3F8h
    mov al, 13
    out dx, al
    mov al, 10
    out dx, al
    ret

; In: RSI = text, ECX = length > 0, DF = 0. Clobbers RAX, RCX, RDX, RSI.
sf_print:
    mov edx, 3F8h
sf_print_next:
    lodsb
    out dx, al
    dec ecx
    jnz sf_print_next
    ret

; In: RAX = value, printed as 16 hex digits. Clobbers RAX, RCX, RDX, RSI.
sf_hex:
    mov rsi, rax
    mov ecx, 16
    mov edx, 3F8h
sf_hex_next:
    rol rsi, 4
    mov eax, esi
    and eax, 0Fh
    cmp al, 10
    jb short sf_hex_decimal
    add al, 7
sf_hex_decimal:
    add al, 30h
    out dx, al
    dec ecx
    jnz sf_hex_next
    ret

; In: RBX = xAPIC base, EDX = register offset, EAX = value. MOV [base+index],
; r32, a form the board's MMIO emulation decodes (stock_mmio_exit.h).
; Preserves every register.
sf_apic_write:
    mov dword ptr [rbx+rdx], eax
    ret

; In: RBX = xAPIC base, EDX = register offset. Out: RAX = the register.
sf_apic_read:
    mov eax, dword ptr [rbx+rdx]
    ret

; One RET in every page that holds code. Clobbers nothing.
sf_touch_all:
    sf_touch_calls
    ret
SfCodeEnd LABEL BYTE            ; text only from here to SfEnd

sf_text sf_t_head,      <'SMP:FIXTURE:'>
sf_text sf_t_vcpus,     <'SMP:FIXTURE:VCPUS='>
sf_text sf_t_id0,       <'SMP:FIXTURE:ID0:APIC='>
sf_text sf_t_ebx,       <':EBX='>
sf_text sf_t_base,      <':BASE='>
sf_text sf_t_pass,      <'SMP:FIXTURE:PASS', 13, 10>
sf_text sf_t_fail_case, <':FAIL:CASE='>
sf_text sf_t_got,       <':GOT='>
sf_text sf_t_want,      <':WANT='>
sf_text sf_t_ap,        <':AP='>
sf_text sf_p_identity,  <'IDENTITY'>
sf_text sf_c_count,     <'COUNT'>
sf_text sf_c_id0,       <'VCPU0-APICID'>
sf_text sf_c_ebx0,      <'VCPU0-EBX'>
sf_text sf_c_base0,     <'VCPU0-BASE'>
sf_text sf_p_start,     <'START'>
sf_text sf_c_arrive,    <'VCPU1-ARRIVES'>
sf_text sf_c_late,      <'SECOND-STARTUP-IGNORED'>
sf_text sf_c_twice,     <'ONE-ARRIVAL'>
sf_text sf_c_id1,       <'VCPU1-APICID'>
sf_text sf_c_ebx1,      <'VCPU1-EBX'>
sf_text sf_c_base1,     <'VCPU1-BASE'>
sf_text sf_t_identity,  <'SMP:FIXTURE:IDENTITY:PASS:EBX1='>
sf_text sf_t_start,     <'SMP:FIXTURE:START:PASS', 13, 10>
sf_text sf_p_realgp,    <'REALGP'>
sf_text sf_c_real_once, <'HANDLER-ONCE'>
sf_text sf_c_real_frame, <'FRAME-6-BYTES'>
sf_text sf_c_real_ip,   <'RETURN-IP'>
sf_text sf_c_real_cs,   <'RETURN-CS'>
sf_text sf_c_real_flags, <'RETURN-FLAGS'>
sf_text sf_c_real_efer, <'EFER-KEPT'>
sf_text sf_t_realgp,    <'SMP:FIXTURE:REALGP:PASS:SP='>
sf_text sf_t_ip,        <':IP='>
sf_text sf_t_cs,        <':CS='>
sf_text sf_t_flags,     <':FLAGS='>
sf_text sf_t_trap,      <'SMP:FIXTURE:FAIL:TRAP:S0='>
sf_text sf_t_s1,        <':S1='>
sf_text sf_p_msg,       <'MESSAGES'>
sf_text sf_c_to1,       <'FIXED-TO-VCPU1'>
sf_text sf_c_to0,       <'FIXED-TO-VCPU0'>
sf_text sf_c_self,      <'SELF'>
sf_text sf_c_others,    <'ALL-EXCLUDING-SELF'>
sf_text sf_c_self1,     <'VCPU1-SELF'>
sf_text sf_c_others1,   <'VCPU1-ALL-EXCLUDING-SELF'>
sf_text sf_c_low1,      <'LOWEST-WINNER-VCPU1'>
sf_text sf_c_low0,      <'LOWEST-WINNER-VCPU0'>
sf_text sf_c_tie,       <'LOWEST-TIE-HIGHEST-ID'>
sf_text sf_c_nmi1,      <'NMI-FIRST'>
sf_text sf_c_nmi2,      <'NMI-SECOND'>
sf_text sf_c_nmicount,  <'NMI-COUNT'>
sf_text sf_c_nested,    <'NMI-NESTED'>
sf_text sf_c_vcpu1,     <'VCPU1-CODE'>
sf_text sf_t_messages,  <'SMP:FIXTURE:MESSAGES:PASS:NMI2-DELAY='>
sf_text sf_p_halt,      <'HALT'>
sf_text sf_c_if1,       <'IF1-WOKEN-BY-MESSAGE'>
sf_text sf_c_if1early,  <'IF1-AWAKE-WITHOUT-MESSAGE'>
sf_text sf_c_if0fixed,  <'IF0-WOKEN-BY-FIXED'>
sf_text sf_c_if0nmi,    <'IF0-WOKEN-BY-NMI'>
sf_text sf_c_if0kept,   <'IF0-FIXED-KEPT'>
sf_text sf_c_timer,     <'OWN-TIMER-PEER-NEVER-EXITS'>
sf_text sf_t_halt,      <'SMP:FIXTURE:HALT:PASS', 13, 10>
sf_text sf_p_novcpu,    <'NOVCPU'>
sf_text sf_c_delivered, <'DELIVERED'>
sf_text sf_t_novcpu,    <'SMP:FIXTURE:NOVCPU:PASS', 13, 10>
sf_text sf_t_novcpu_skip, <'SMP:FIXTURE:NOVCPU:SKIP:VCPUS='>
sf_text sf_p_clock,     <'CLOCK'>
sf_text sf_c_token,     <'TOKEN'>
sf_text sf_c_lower,     <'BELOW-THE-OTHER-VCPU'>
sf_text sf_t_clock,     <'SMP:FIXTURE:CLOCK:PASS', 13, 10>
sf_text sf_p_regs,      <'REGS'>
sf_text sf_t_regs,      <'SMP:FIXTURE:REGS:PASS', 13, 10>
sf_text sf_c_hlt,       <'HLT-NOT-WOKEN'>
sf_text sf_k_0,         <'CPUID'>
sf_text sf_k_1,         <'RDMSR'>
sf_text sf_k_2,         <'WRMSR'>
sf_text sf_k_3,         <'RDTSC'>
sf_text sf_k_4,         <'PORT-READ'>
sf_text sf_k_5,         <'APIC-READ'>
sf_text sf_k_6,         <'APIC-WRITE'>
sf_text sf_k_7,         <'CR4'>
sf_text sf_k_8,         <'CR8'>
sf_text sf_k_9,         <'DR-READ'>
sf_text sf_k_10,        <'UD'>
sf_text sf_k_11,        <'HLT'>
sf_text sf_k_12,        <'FIRST-FETCH'>
sf_text sf_k_13,        <'VMMCALL'>
sf_text sf_k_14,        <'DR-WRITE'>
sf_text sf_k_15,        <'PORT-WRITE'>
sf_text sf_k_16,        <'RDTSCP'>
sf_text sf_k_17,        <'STGI'>
sf_text sf_k_18,        <'DE'>
sf_text sf_k_19,        <'WRITE-FAULT'>
sf_text sf_k_20,        <'XSETBV'>
    ALIGN 4
sf_kind_table LABEL DWORD       ; name offset from SfStart and length per case
sf_n = 0
REPEAT 21
    sf_kind_entry %sf_n
    sf_n = sf_n + 1
ENDM
sf_text sf_p_spin,      <'SPIN'>
sf_text sf_c_out,       <'VCPU1-LEAVES'>
sf_text sf_c_never,     <'VCPU1-NEVER-SPINS'>
sf_text sf_c_kick,      <'REGS-ACROSS-KICK'>
sf_text sf_c_halt,      <'VCPU1-HALTS'>
sf_text sf_t_spin_out,  <'SMP:FIXTURE:SPIN:VCPU=1:OUT', 13, 10>
sf_text sf_t_spin,      <'SMP:FIXTURE:SPIN:PASS', 13, 10>
sf_text sf_p_apstart,   <'APSTART'>
sf_text sf_c_first,     <'FRESH-PAGES-ARRIVE'>
sf_text sf_c_second,    <'RESTART-ARRIVES'>
sf_text sf_c_entry,     <'ONE-ENTRY-PER-START'>
sf_text sf_c_count64,   <'START-PAGE-COUNT'>
sf_text sf_c_store,     <'STORE-BEFORE-LONG-MODE'>
sf_text sf_t_apstart,   <'SMP:FIXTURE:APSTART:PASS', 13, 10>
IFDEF SMP_FIXTURE_STORM
sf_text sf_p_storm,     <'STORM'>
sf_text sf_c_begins,    <'BEGINS'>
sf_text sf_c_mytimer,   <'VCPU0-TIMER'>
sf_text sf_c_rises,     <'GOES-ON'>
sf_text sf_c_ends,      <'INIT-ENDS-IT'>
sf_text sf_c_dr0,       <'DR0-AFTER-INIT'>
sf_text sf_c_dr7,       <'DR7-AFTER-INIT'>
sf_text sf_t_storm_code, <'SMP:FIXTURE:STORM:CODE:PASS:RAN='>
sf_text sf_t_storm_stack, <'SMP:FIXTURE:STORM:STACK:PASS:RAN='>
ENDIF
IFDEF SMP_FIXTURE_FEXIT
sf_text sf_p_compute,   <'COMPUTE'>
sf_text sf_c_computes,  <'VCPU1-COMPUTES'>
sf_text sf_c_own,       <'OWN-TIMER-BOTH-COMPUTE'>
sf_text sf_t_compute,   <'SMP:FIXTURE:COMPUTE:PASS', 13, 10>
sf_text sf_p_rtc,       <'RTC'>
sf_text sf_c_edges,     <'EDGES-BOTH-COMPUTE'>
sf_text sf_t_rtc,       <'SMP:FIXTURE:RTC:PASS', 13, 10>
ENDIF
IFDEF SMP_FIXTURE_ABSENT
sf_text sf_t_absent,    <'SMP:FIXTURE:ABSENT:SENT:ID='>
sf_text sf_t_absent_skip, <'SMP:FIXTURE:ABSENT:SKIP:VCPUS='>
ENDIF
SfEnd LABEL BYTE

IF (SfEnd - SfStart) GT SF_BLOB_MAX
    .ERR <SMP FIXTURE BLOB TOO LARGE: SfStart to SfEnd must end inside the 2 MiB block (SF_BLOB_MAX)>
ENDIF

; Host-side descriptor, not copied into the guest: the IDT gates
; smp_fixture_build installs, as pairs of doublewords {vector, handler offset
; from SfStart}. Vector FFFFFFFFh is the gate of every vector that has no pair
; of its own.
    ALIGN 4
SfGates LABEL DWORD
    dd 0,               sf_de - SfStart
IFDEF SMP_FIXTURE_STORM
    dd 1,               sf_db - SfStart
ENDIF
    dd 2,               sf_nmi - SfStart
    dd 6,               sf_ud - SfStart
    dd SF_VEC_BASE,     sf_irq_0 - SfStart
    dd SF_VEC_BASE + 1, sf_irq_1 - SfStart
    dd SF_VEC_BASE + 2, sf_irq_2 - SfStart
    dd SF_VEC_BASE + 3, sf_irq_3 - SfStart
    dd SF_VEC_BASE + 4, sf_irq_4 - SfStart
    dd SF_VEC_BASE + 5, sf_irq_5 - SfStart
    dd SF_VEC_BASE + 6, sf_irq_6 - SfStart
    dd SF_VEC_BASE + 7, sf_irq_7 - SfStart
    dd SF_VEC_BASE + 8, sf_irq_8 - SfStart
    dd SF_VEC_BASE + 9, sf_irq_9 - SfStart
    dd 0FFFFFFFFh,      sf_trap - SfStart
SfGatesEnd LABEL DWORD
; Host-side too: the bound this file assembled against, for the host test to
; compare with smp_fixture.h.
SfBlobMax LABEL DWORD
    dd SF_BLOB_MAX

END
