option casemap:none

; Event-delivery fixture guest for the stock board
; (build.cmd l1-stock-uefi <debug|release> event-fixture[-negative]).
;
; event_fixture.h copies EfStart..EfEnd into one guest page and starts the
; board's single vCPU there instead of at the OVMF reset vector. Everything
; else is the stock board: its exit handlers, its nested page table policy
; and its emulated COM1 and xAPIC. The blob prints its own verdict lines on
; port 3F8h (one OUT per byte; the board drains the transmitter between
; port exits, so LSR is not polled).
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
;     The same trap on an armed page is not a case: the nested page fault
;     would be taken with TF set in the saved RFLAGS, and the board's lazy
;     write owner refuses that state (stock_lazy_long_profile), which is the
;     board's NESTED PAGE FAULT stop.
;  5. Page faults. The board runs with nested paging and does not intercept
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
;  6. Mode 2 only: WRMSR of APIC_BASE with the enable bit (11) cleared, which
;     the board must refuse with its terminal stop.
;
; Entry (set by event_fixture_build; not a callable procedure):
;   64-bit mode, CPL 0, RFLAGS.IF = 0, DF undefined (cleared here).
;   CR3 maps the fixture's 2 MiB block and the xAPIC page, both identity.
;   GDTR: flat code 08h / data 10h. IDTR: the gates of EfGates below.
;   RSP = top of a private writable stack page.
;   RBX = virtual address of the xAPIC page (FEE00000h).
;   RCX = mode: 1 run parts 1 to 5; 2 run part 6.
;   RSI = virtual address of the first of RDI consecutive 4 KiB trap pages.
;         Each starts with a RET (C3h) and has never been executed or
;         written to through the guest.
;   RDI = number of trap pages; at least EF_TRAP_PAGES.
;   TR addresses a 64-bit TSS that starts (1 + EF_TRAP_PAGES) * 4096 bytes
;         after EfStart; its page is writable and its IST 1 pointer is a
;         usable stack top. Vector 14 uses IST 1.
;   Nothing is mapped at the first 2 MiB boundary above EfStart, nor in the
;         2 MiB that follow it.
; Register use: RBX xAPIC base, R15 boot RSP, R10 current trap page, EBP
; mask of failed parts, R14/R13/R12 handler entry count and the RIP and RSP
; the CPU pushed; in parts 3 and 4 also RDI = DR6 the handler must read and
; R9 = DR6 it read. Clobbers every other general register.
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
;   EVENT:FIXTURE:PASS                       every part passed
;   EVENT:FIXTURE:FAIL:<APICBASE|SOFT|BP|UD|TIMER|ICEBP|ICEBP-NPF|STEP|PF
;       |PF-NPF|BP-PF>                       one line per failed part
;   EVENT:FIXTURE:FAIL:ENTRY                 unknown mode or too few trap pages
;   EVENT:FIXTURE:FAIL:TRAP:S0=<[RSP]>:S1=<[RSP+8]>:S2=<[RSP+10h]>
;       a vector without a case; S0 is the error code or the RIP
;   EVENT:FIXTURE:NEGATIVE:APICBASE:CLEAR-ENABLE     mode 2, before the WRMSR
;   EVENT:FIXTURE:FAIL:NEGATIVE              mode 2: the WRMSR was accepted

EF_VEC_DB     EQU 1
EF_VEC_PF     EQU 14
EF_GATE_IST1  EQU 100h         ; added to a gate's vector: IST 1 (event_fixture.h)
EF_VEC_BP     EQU 3
EF_VEC_UD     EQU 6
EF_VEC_SOFT   EQU 41h
EF_VEC_TIMER  EQU 42h
EF_TRAP_PAGES EQU 10           ; one per case of parts 2 to 5
;; The TSS page: (1 + EF_TRAP_PAGES) pages after EfStart. The blob keeps the
;; record of its #PF handler in the unused part of that page.
EF_TSS_OFFSET EQU (1 + EF_TRAP_PAGES) * 1000h
EF_TSS_IST1   EQU 24h          ; IST 1 pointer in the 64-bit TSS (12.2.5)
EF_PF_AREA    EQU 80h          ; record: quadwords at the offsets below
EF_PF_ARMED   EQU 0            ; 1 while a case expects a #PF
EF_PF_COUNT   EQU 8            ; handler entries
EF_PF_RIP     EQU 10h          ; pushed RIP
EF_PF_RSP     EQU 18h          ; pushed RSP
EF_PF_ERR     EQU 20h          ; pushed error code
EF_PF_CR2     EQU 28h          ; CR2 as the handler read it
EF_TIMER_NS   EQU 2000000      ; one-shot count; the board's virtual APIC bus
                               ; ticks once per nanosecond at divide-by-1

EF_FAIL_APICBASE EQU 1
EF_FAIL_SOFT     EQU 2
EF_FAIL_BP       EQU 4
EF_FAIL_UD       EQU 8
EF_FAIL_TIMER    EQU 16
EF_FAIL_ICEBP    EQU 32
EF_FAIL_ICEBP_NPF EQU 64
EF_FAIL_STEP     EQU 128
EF_FAIL_PF       EQU 256
EF_FAIL_PF_NPF   EQU 512
EF_FAIL_BP_PF    EQU 1024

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

;; Back on the boot stack: print the verdict of one case and move to the
;; next trap page. want_rip is the RIP the CPU must have pushed. routine is
;; ef_report for a delivery that was interrupted and ef_report_plain for one
;; that was not; they differ in the wording of the line only.
ef_verdict MACRO name, want_rip, fail_bit, routine:=<ef_report>
    mov rsp, r15
    lea r9, want_rip
    lea r11, name
    mov r8d, name&_len
    mov edi, fail_bit
    call routine
    add r10, 1000h
ENDM

;; Before a #DB: RDI = DR6 now, R9 = 0 (no handler has read it yet). The
;; MOV from DR6 is intercepted and answered from the VMCB (stock_exit_dr).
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

;; Before a case of part 5, on the boot stack: arm the #PF handler with the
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

;; After a case of part 5, on the boot stack, with RCX = the RSP the fault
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

ef_fail_line MACRO fail_bit, name
    LOCAL passed
    test ebp, fail_bit
    jz short passed
    ef_say name
passed:
ENDM

.code
PUBLIC EfStart, EfEnd, EfGates, EfGatesEnd
PUBLIC EfApicStore, EfSoftSite, EfBpSite, EfUdSite, EfHltSite
PUBLIC EfIcebpSite, EfIcebpNpfSite, EfStepSite
PUBLIC EfPfSite, EfPfNpfSite, EfBpPfSite

EfStart LABEL BYTE
    cld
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
    ef_arm
EfUdSite LABEL BYTE
    ud2                         ; EfUd skips these two bytes
    ef_verdict ef_n_ud, EfUdSite, EF_FAIL_UD

    ; ---- TIMER: external interrupt from the board's xAPIC, type 0 ----
    ef_apic 0F0h, 1FFh          ; SVR: software enable, spurious vector FFh
    ef_apic 3E0h, 0Bh           ; divide configuration: by 1
    ef_apic 320h, EF_VEC_TIMER  ; LVT timer: one-shot, not masked
    ef_apic 380h, EF_TIMER_NS   ; initial count: starts the one-shot; IF = 0
    ef_arm
    sti                         ; shadow: nothing is taken before the HLT
EfHltSite LABEL BYTE
    hlt                         ; intercepted; the board waits for the timer
ef_timer_after:
    cli
    ef_verdict ef_n_timer, ef_timer_after, EF_FAIL_TIMER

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

    ; ---- Part 5: page faults, not intercepted ----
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

    ; ---- Verdict ----
    test ebp, ebp
    jnz short ef_failed
    ef_say ef_t_pass
    jmp ef_halt
ef_failed:
    ef_fail_line EF_FAIL_APICBASE, ef_t_fail_apicbase
    ef_fail_line EF_FAIL_SOFT, ef_t_fail_soft
    ef_fail_line EF_FAIL_BP, ef_t_fail_bp
    ef_fail_line EF_FAIL_UD, ef_t_fail_ud
    ef_fail_line EF_FAIL_TIMER, ef_t_fail_timer
    ef_fail_line EF_FAIL_ICEBP, ef_t_fail_icebp
    ef_fail_line EF_FAIL_ICEBP_NPF, ef_t_fail_icebp_npf
    ef_fail_line EF_FAIL_STEP, ef_t_fail_step
    ef_fail_line EF_FAIL_PF, ef_t_fail_pf
    ef_fail_line EF_FAIL_PF_NPF, ef_t_fail_pf_npf
    ef_fail_line EF_FAIL_BP_PF, ef_t_fail_bp_pf
    jmp ef_halt

    ; ---- Part 6 (mode 2): a value the board must refuse ----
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

; ---- Interrupt handlers. Entered through an interrupt gate with IF = 0 on
; the stack that was current at the event. Frame without error code:
; [RSP] RIP, [RSP+8] CS, [RSP+10h] RFLAGS, [RSP+18h] RSP, [RSP+20h] SS.
; Each counts its entry in R14D and records the pushed RIP in R13 and the
; pushed RSP in R12; all other registers are preserved. ----

; Vector 14 (#PF), entered on the IST 1 stack with an error code below the
; frame: [RSP] error code, [RSP+8] RIP, [RSP+20h] RSP. Records the entry in
; the TSS page (EF_PF_AREA), adds RSI to the pushed RIP and makes the
; interrupted code continue with RSP = the end of the current trap page
; (R10 + 1000h). A page fault no case armed goes to EfTrap, which reports
; the frame and stops. Clobbers RAX, RCX.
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
    add rsp, 8
    iretq

; Vectors 3 (#BP) and 41h (INT 41h): the pushed RIP is already past the
; instruction.
EfTrapStyle LABEL BYTE
    inc r14d
    mov r13, [rsp]
    mov r12, [rsp+18h]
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
    mov rax, dr6                ; intercepted; answered from the VMCB
    mov r9, rax
    and qword ptr [rsp+18h], NOT 100h   ; RFLAGS image, above the saved RAX
    btr eax, 14
    mov dr6, rax                ; intercepted; stored in the VMCB
    pop rax
    iretq

; Vector 6 (#UD): the pushed RIP is the UD2; return past its two bytes.
EfUd LABEL BYTE
    inc r14d
    mov r13, [rsp]
    mov r12, [rsp+18h]
    add qword ptr [rsp], 2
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
ef_text ef_t_sites_icebp,   <'EVENT:FIXTURE:SITES:ICEBP='>
ef_text ef_t_site_icebp_npf, <':ICEBP-NPF='>
ef_text ef_t_deliver_ok,    <'EVENT:FIXTURE:DELIVER:OK:COUNT=1:CASE='>
ef_text ef_t_deliver_fail,  <'EVENT:FIXTURE:DELIVER:FAIL:COUNT='>
ef_text ef_t_dr6_ok,        <'EVENT:FIXTURE:DR6:OK:CASE='>
ef_text ef_t_dr6_fail,      <'EVENT:FIXTURE:DR6:FAIL:CASE='>
ef_text ef_t_dr6,           <':DR6='>
ef_text ef_t_pass,          <'EVENT:FIXTURE:PASS', 13, 10>
ef_text ef_t_fail_apicbase, <'EVENT:FIXTURE:FAIL:APICBASE', 13, 10>
ef_text ef_t_fail_soft,     <'EVENT:FIXTURE:FAIL:SOFT', 13, 10>
ef_text ef_t_fail_bp,       <'EVENT:FIXTURE:FAIL:BP', 13, 10>
ef_text ef_t_fail_ud,       <'EVENT:FIXTURE:FAIL:UD', 13, 10>
ef_text ef_t_fail_timer,    <'EVENT:FIXTURE:FAIL:TIMER', 13, 10>
ef_text ef_t_fail_icebp,    <'EVENT:FIXTURE:FAIL:ICEBP', 13, 10>
ef_text ef_t_fail_icebp_npf, <'EVENT:FIXTURE:FAIL:ICEBP-NPF', 13, 10>
ef_text ef_t_fail_step,     <'EVENT:FIXTURE:FAIL:STEP', 13, 10>
ef_text ef_t_fail_pf,       <'EVENT:FIXTURE:FAIL:PF', 13, 10>
ef_text ef_t_fail_pf_npf,   <'EVENT:FIXTURE:FAIL:PF-NPF', 13, 10>
ef_text ef_t_fail_bp_pf,    <'EVENT:FIXTURE:FAIL:BP-PF', 13, 10>
ef_text ef_t_fail_entry,    <'EVENT:FIXTURE:FAIL:ENTRY', 13, 10>
ef_text ef_t_fail_trap,     <'EVENT:FIXTURE:FAIL:TRAP:S0='>
ef_text ef_t_s1,            <':S1='>
ef_text ef_t_s2,            <':S2='>
ef_text ef_t_negative,      <'EVENT:FIXTURE:NEGATIVE:APICBASE:CLEAR-ENABLE', 13, 10>
ef_text ef_t_fail_negative, <'EVENT:FIXTURE:FAIL:NEGATIVE', 13, 10>
EfEnd LABEL BYTE

; Host-side descriptor, not copied into the guest: the IDT gates
; event_fixture_build installs, as pairs of doublewords {vector, handler
; offset from EfStart}. Vector FFFFFFFFh is the gate of every vector that
; has no pair of its own.
    ALIGN 4
EfGates LABEL DWORD
    dd EF_VEC_DB,    EfDb - EfStart
    dd EF_VEC_PF + EF_GATE_IST1, EfPf - EfStart
    dd EF_VEC_BP,    EfTrapStyle - EfStart
    dd EF_VEC_UD,    EfUd - EfStart
    dd EF_VEC_SOFT,  EfTrapStyle - EfStart
    dd EF_VEC_TIMER, EfTimer - EfStart
    dd 0FFFFFFFFh,   EfTrap - EfStart
EfGatesEnd LABEL DWORD
END
