option casemap:none

; Event-delivery fixture guest for the stock board
; (build.cmd l1-stock-uefi <debug|release> event-fixture[-negative]).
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
;       BP     INT3               type 3 vector 3; #BP is intercepted with
;                                 the rIP of the INT3 (15.12.4) and injected
;                                 with the next rIP (15.7.1)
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
; Size. The blob is code up to ef_code_end, then text. Nothing limits it to
; one page: event_fixture.h gives it the pages EfEnd - EfStart needs, up to
; the end of the 2 MiB block (EF_BLOB_MAX; a larger blob does not assemble).
; The board admits each of those pages for execution at its first fetch, by
; a nested page fault that its owner refuses in an interrupt shadow or with
; RFLAGS.TF set (stock_lazy_long_profile). So that no case depends on where
; a page boundary falls, EfStart first calls ef_touch_all, which executes
; one RET in every page that holds code: the touch points, set with ef_touch
; and ef_touch_here. Two of them, or EfStart and the first, or the last and
; ef_touch_all, are never 4096 bytes apart (it does not assemble otherwise),
; so every page with code has been fetched before part 1, with IF = 0, TF =
; 0 and no shadow. Pages that hold only text are never fetched.
; Register use: RBX xAPIC base, R15 boot RSP, R10 current trap page, EBP
; mask of failed parts, R14/R13/R12 handler entry count and the RIP and RSP
; the CPU pushed; in parts 3 and 4 also RDI = DR6 the handler must read and
; R9 = DR6 it read; in part 5 R8/R9/R11 = the values of the line being
; printed and EDI = IRR reads left. Clobbers every other general register.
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
;   EVENT:FIXTURE:PASS                       every part passed
;   EVENT:FIXTURE:FAIL:<APICBASE|SOFT|BP|UD|TIMER|ICEBP|ICEBP-NPF|STEP|TPR
;       |TPR-NPF>                            one line per failed part
;   EVENT:FIXTURE:FAIL:ENTRY                 unknown mode or too few trap pages
;   EVENT:FIXTURE:FAIL:TRAP:S0=<[RSP]>:S1=<[RSP+8]>:S2=<[RSP+10h]>
;       a vector without a case; S0 is the error code or the RIP
;   EVENT:FIXTURE:NEGATIVE:APICBASE:CLEAR-ENABLE     mode 2, before the WRMSR
;   EVENT:FIXTURE:FAIL:NEGATIVE              mode 2: the WRMSR was accepted

EF_VEC_DB     EQU 1
EF_VEC_BP     EQU 3
EF_VEC_UD     EQU 6
EF_VEC_SOFT   EQU 41h
EF_VEC_TIMER  EQU 42h
EF_TRAP_PAGES EQU 9            ; one per case of parts 2 to 5
EF_TIMER_NS   EQU 2000000      ; one-shot count; the board's virtual APIC bus
                               ; ticks once per nanosecond at divide-by-1
;; What is left of the 2 MiB block for the blob: the block less the pages
;; before it, which are the 7 of event_fixture.h up to the boot stack
;; (EF_P_TRAP) and the trap pages. EfBlobMax hands the value to the host
;; test, which compares it with event_fixture.h.
EF_BLOB_MAX   EQU 200000h - (7 + EF_TRAP_PAGES) * 1000h
EF_TPR_CLASS  EQU EF_VEC_TIMER SHR 4   ; CR8 value that masks the timer vector
EF_TPR_SUB    EQU 5            ; a nonzero TPR[3:0] for the xAPIC store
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
ef_touch_define MACRO n
ef_touch_&n LABEL NEAR
ENDM
ef_touch_call MACRO n
    call ef_touch_&n
ENDM
;; Refuse to assemble when a page or more lies between here and touch point
;; n, or EfStart for n = 0.
ef_touch_span MACRO n
    IF n EQ 0
        IF ($ - EfStart) GE 1000h
            .ERR <EVENT FIXTURE TOUCH GAP: 4096 or more bytes of code from EfStart to the first touch point>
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

ef_fail_line MACRO fail_bit, name
    LOCAL passed
    test ebp, fail_bit
    jz short passed
    ef_say name
passed:
ENDM

.code
PUBLIC EfStart, EfEnd, EfGates, EfGatesEnd, EfBlobMax, EfCodeBytes
PUBLIC EfApicStore, EfSoftSite, EfBpSite, EfUdSite, EfHltSite
PUBLIC EfIcebpSite, EfIcebpNpfSite, EfStepSite
PUBLIC EfApicLoad, EfTprSite, EfTprNpfSite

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

    ; ---- BP: INT3, intercepted #BP injected with the next rIP ----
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
    ef_fail_line EF_FAIL_TPR, ef_t_fail_tpr
    ef_fail_line EF_FAIL_TPR_NPF, ef_t_fail_tpr_npf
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
    ef_touch_span %ef_touches
    ef_touch_n = 0
    REPEAT ef_touches
        ef_touch_n = ef_touch_n + 1
        ef_touch_call %ef_touch_n
    ENDM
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
    dd EF_VEC_BP,    EfTrapStyle - EfStart
    dd EF_VEC_UD,    EfUd - EfStart
    dd EF_VEC_SOFT,  EfTrapStyle - EfStart
    dd EF_VEC_TIMER, EfTimer - EfStart
    dd 0FFFFFFFFh,   EfTrap - EfStart
EfGatesEnd LABEL DWORD
; Host-side too: the bound this file assembled against, and where its code
; ends, both for the host test.
EfBlobMax dd EF_BLOB_MAX
EfCodeBytes dd ef_code_end - EfStart
END
