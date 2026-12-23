option casemap:none

; Guest of the images fexit-events, fexit-events-negative and fexit-events-lost
; (build.cmd l1-stock-uefi <preset> fexit-events[-negative|-lost] [+forced-exit]):
; forced exits (firmware/stock_forced_exit.h) that meet events, single steps,
; interrupt shadows and a raised task priority.
;
; event_fixture.h copies FxStart..FxEnd into guest pages and starts the board's
; one vCPU here, with the tables, GDT, IDT, TSS and stack it builds for a
; fixture guest. The guest judges; the board prints its verdicts and counts the
; forced exits of each part (fexit_fixture.h, which also lists the lines).
;
; The timer is a one-shot that is armed again for every tick. So the guest
; knows without a clock how many ticks were due: as many as it armed. A
; periodic timer would not prove that, because its edges coalesce while one is
; pending (stock_xapic.h).
; While the guest waits for a tick it executes nothing that exits. An exit of
; its own would make the board sample its clock and raise the edge before the
; board's own timer does, and no forced exit would be needed.
;
; Parts:
;   1 LOOP    64 ticks, each awaited in a loop without any exit.
;   2 INJECT  128 events: INT 41h, INT3, #PF and #UD in turn. The first three
;             push their frame on an armed page (below), so that the delivery
;             takes a nested page fault and is completed afterwards. Every
;             handler must run once per event, with the right RIP and RSP and,
;             for #PF, error code and CR2. For half of the events the board is
;             asked to hold back the entry that completes the event until its
;             own timer has expired (CALL_PASS); for the other half the event
;             comes at a changing distance from the tick.
;             No handler here exits, nor does the wait behind it. So a held
;             entry ends with the forced exit however late that comes; how close
;             it came to the event is in AT and CUT (fexit_fixture.h).
;   3 STEP    48 times a block of 14 instructions with RFLAGS.TF set: one #DB
;             behind each, at the right RIP, with DR6.BS. CPUID, RDTSC and IN
;             are completed by the board, the others by the processor. The
;             board holds back one of the 14 injections, another one each time.
;             A processor may run on behind the injected #DB although the
;             interrupt is already requested. The handler's first access to DR6
;             then exits before the interrupt does, and that exit raises the
;             tick. So the passes take turns:
;               DR6    every handler reads and clears DR6. The control: up to
;                      that read the handler has as many instructions as the
;                      one of journal trial 291.
;               WAIT   the same, but the handler of the held #DB first sets IF
;                      and waits for the tick without an exit: the forced exit
;                      is the one that ends the held entry, however late it
;                      comes.
;               QUIET  no handler of the block exits; DR6 is read once behind
;                      the block, so BS is judged for the block and not for
;                      each trap. An interrupt that every entry with a #DB
;                      leaves pending can then be taken at a stepped
;                      instruction, with TF set, where the board ends its
;                      interrupt window. The entry that hands on a #DB the
;                      board has intercepted does not intercept the next one
;                      (stock_exit_inject), which the processor then delivers
;                      itself: only 11 entries carry one of the 14 traps, and
;                      one of the first 8 is held back.
;             WAIT alone does not depend on when the interrupt is taken, and so
;             says nothing about it.
;   4 CLI     32 ticks that expire in a stretch with IF = 0: none in it.
;   5 SHADOW  64 ticks in turn in a loop of STI; NOP; CLI and in one of MOV SS;
;             NOP. None may arrive at the instruction behind an STI or a MOV SS.
;             A forced exit may never fall on that instruction: interrupts are
;             not recognized in a shadow (p. 1019), and journal trial 291 saw
;             none there. Then the part shows the tick only, and says NOTSHOWN.
;   6 TPR     32 ticks that expire while CR8 holds the class of their vector:
;             none before CR8 is lowered, one after it.
; In every part ticks = arms: none lost, none twice, none before the count has
; run down. A part ends at its first failure, so that later passes do not run
; with a count that is already wrong.
;
; An armed page holds a RET (C3h) at its start, which the guest calls: the
; board then maps the page read+execute, and the first push of a frame on it is
; a nested page fault (event_fixture.h). A page serves once.
;
; "p. N" is a physical page of the AMD64 APM volumes 1-5 PDF, 24593 Rev. 3.46.
;
; Entry (event_fixture_build): 64-bit mode, CPL 0, IF = 0, RBX = xAPIC base,
; RSP = top of the stack page, the TSS in the page before FxStart. RCX, RSI and
; RDI are not used.
; Registers: R15 = the record in the TSS page (offsets FX_*), R14 = xAPIC base,
; R12 = boot RSP, R13 = next page to arm, RBP = pass of the part. The xAPIC is
; accessed only as MOV [base+index], a form the board's MMIO emulation decodes
; (stock_mmio_exit.h). No store goes to a page with code: that would exit.
; Never returns: the board ends the run at CALL_DONE or CALL_TRAP.
;
; VMMCALL, command in RAX (fexit_fixture.h):
;   1 BEGIN  RCX = part, RDX and R8 = first and last address of the stretch in
;            which its forced exits count (LOOP, CLI, TPR). Returns RDX = turns
;            of a wait before the tick counts as lost, R8 = turns that stand for
;            one tick until part 1 has measured it.
;   2 PASS   RCX = kind of the pass that begins (INJECT, STEP, SHADOW), RDX = n:
;            hold back the entry that completes or injects the n-th event from
;            now until the timer has expired (0 = none), R8 = first instruction
;            of that event's handler.
;   3 END    RCX = part, RDI = reason (0 = passed), R8 = ticks armed, R9 =
;            ticks taken, R10 = events taken, R11 = value found, RSI = value
;            wanted.
;   4 DONE
;   5 TRAP   RCX = quadword at the handler's RSP, for a vector without a case.

CALL_BEGIN  EQU 1
CALL_PASS   EQU 2
CALL_END    EQU 3
CALL_DONE   EQU 4
CALL_TRAP   EQU 5

; Reasons, in the order of the names in fexit_fixture.h.
WHY_LOST    EQU 1               ; a tick did not come within the bound
WHY_EXTRA   EQU 2               ; more ticks than were armed
WHY_INSIDE  EQU 3               ; a tick where none may be taken; found = RIP
WHY_EARLY   EQU 4               ; a tick with the count not yet at 0
WHY_EVENT   EQU 5               ; a handler ran too often or not at all
WHY_RIP     EQU 6
WHY_RSP     EQU 7
WHY_ERROR   EQU 8               ; #PF error code
WHY_CR2     EQU 9
WHY_DR6     EQU 10              ; #DB without DR6.BS

PASSES_LOOP   EQU 64
PASSES_INJECT EQU 128
PASSES_STEP   EQU 48
PASSES_CLI    EQU 32
PASSES_SHADOW EQU 64
PASSES_TPR    EQU 32
STEPS         EQU 14            ; instructions of a stepped block
STEP_WAIT     EQU 1             ; kinds of a STEP pass; 0 is DR6
STEP_QUIET    EQU 2
STEP_KINDS    EQU 3

VEC_DB      EQU 1
VEC_BP      EQU 3
VEC_UD      EQU 6
VEC_PF      EQU 14
VEC_SOFT    EQU 41h
VEC_TIMER   EQU 42h
GATE_IST1   EQU 100h            ; event_fixture.h EF_GATE_IST1
TPR_CLASS   EQU VEC_TIMER SHR 4

; Counts of the one-shot; one count is 1 ns at divide-by-1. Longer than the
; board's shortest armed delay (STOCK_FEXIT_FLOOR_NS, 200 us).
TICK_SHORT  EQU 250000
TICK_EVENT  EQU 1000000
TICK_STEP   EQU 4000000         ; outlasts a stepped block with all its exits

TSS_BACK    EQU 1000h           ; the TSS page is the one before FxStart
TSS_IST1    EQU 24h
REC_AT      EQU 80h             ; the record in it, behind the TSS
ARM_PAGE    EQU 64              ; first page to arm, of the 2 MiB block

FX_TICKS    EQU 0
FX_ARMS     EQU 8
FX_SEEN     EQU 10h             ; event handler entries of the part
FX_DUE      EQU 18h             ; events of the part so far
FX_RIP      EQU 20h             ; what the last event handler found
FX_RSP      EQU 28h
FX_ERROR    EQU 30h
FX_CR2      EQU 38h
FX_LOW      EQU 40h             ; a tick with LOW <= RIP <= HIGH, RIP <> BUT is
FX_HIGH     EQU 48h             ; inside
FX_BUT      EQU 50h
FX_WHY      EQU 58h             ; the first failure of the part
FX_FOUND    EQU 60h
FX_WANT     EQU 68h
FX_BOUND    EQU 70h
FX_SPIN     EQU 78h             ; turns of an average wait of part 1
FX_STEP     EQU 80h             ; single-step traps of the block
FX_NEXT     EQU 88h             ; where #UD and #PF go on; 0 = none expected
FX_KIND     EQU 90h             ; of the pass of STEP
FX_HOLD     EQU 98h             ; number of the held trap in the block
FX_BYTES    EQU 0A0h

apic MACRO register, value      ;; 32-bit store to an xAPIC register
    mov edx, register
    mov eax, value
    mov dword ptr [r14+rdx], eax
ENDM

call_board MACRO command
    mov eax, command
    vmmcall
ENDM

;; RCX turns, each as long as one of fx_wait. Clobbers RAX, RCX.
spin MACRO
    LOCAL again, over
    mov rax, -1
again:
    cmp qword ptr [r15+FX_TICKS], rax
    jae over
    dec rcx
    jnz again
over:
ENDM

;; Forbid ticks at RIP low..high, except at `but`.
inside MACRO low, high, but
    lea rax, low
    mov [r15+FX_LOW], rax
    lea rax, high
    mov [r15+FX_HIGH], rax
    lea rax, but
    mov [r15+FX_BUT], rax
ENDM

;; DR6.BS has to be set; clears it. Two exits: both accesses are intercepted
;; and answered from the VMCB. Clobbers RAX, RCX, RDX.
take_dr6 MACRO
    LOCAL is_set
    mov rcx, dr6
    bt ecx, 14                  ;; BS (APM vol. 2 p. 857)
    jc is_set
    mov edx, 4000h
    mov eax, WHY_DR6
    call fx_record
is_set:
    btr rcx, 14                 ;; the processor never clears it
    mov dr6, rcx
ENDM

outside MACRO                   ;; and allow them everywhere again
    mov qword ptr [r15+FX_LOW], 1
    mov qword ptr [r15+FX_HIGH], 0
ENDM

.code
PUBLIC FxStart, FxEnd, FxGates, FxGatesEnd, FxCodeEnd, FxStepTable
PUBLIC FxTimer, FxEvent, FxUd, FxPf, FxDb, FxTrap, FxWait, FxWaitOver
PUBLIC FxSoftSite, FxBpSite, FxPfSite, FxUdSite, FxStepBlock
PUBLIC FxCliLow, FxCliHigh, FxStiLow, FxStiOk, FxStiHigh, FxSsNext, FxTprLow, FxTprHigh

FxStart LABEL BYTE
    cld
    mov r14, rbx
    mov r12, rsp
    lea r15, [FxStart - TSS_BACK + REC_AT]
    lea r13, FxStart
    and r13, -200000h           ; the 2 MiB block
    add r13, ARM_PAGE * 1000h
    mov qword ptr [r15+FX_SPIN], 0
    apic 0F0h, 1FFh             ; SVR: software enable, spurious vector FFh
    apic 3E0h, 0Bh              ; divide configuration: by 1
    apic 320h, VEC_TIMER        ; LVT timer: one-shot, not masked

    ; ---- 1 LOOP ----
    mov ecx, 1
    lea rdx, FxWait
    lea r8, FxWaitOver
    call fx_begin
    xor ebx, ebx                ; turns of all waits
loop_pass:
    imul eax, ebp, 8000
    add eax, TICK_SHORT
    call fx_arm
    call FxWait
    add rbx, rax
    call fx_check
    jc loop_done
    inc ebp
    cmp ebp, PASSES_LOOP
    jb loop_pass
    mov eax, ebp                ; the average, so that one tick that came at
    xchg rax, rbx               ; once or very late does not decide
    xor edx, edx
    div rbx
    inc rax
    mov [r15+FX_SPIN], rax
loop_done:
    mov ecx, 1
    call fx_end

    ; ---- 2 INJECT ----
    mov ecx, 2
    call fx_begin
inject_pass:
    inc qword ptr [r15+FX_DUE]
    mov ebx, ebp
    and ebx, 3                  ; kind: 0 INT 41h, 1 INT3, 2 #PF, 3 #UD
    cmp ebx, 3
    je inject_no_page
    mov byte ptr [r13], 0C3h
    call r13                    ; armed: read+execute in the nested table
inject_no_page:
    lea r8, FxEvent
    lea rax, FxPf
    lea rcx, FxUd
    cmp ebx, 2
    cmove r8, rax
    cmova r8, rcx
    mov ecx, ebx
    xor edx, edx
    test ebp, 4
    setz dl                     ; held: the entry with the next event
    call_board CALL_PASS
    test ebp, 4
    jnz inject_moving
    mov eax, TICK_EVENT
    call fx_arm
    jmp inject_event
inject_moving:                  ; 0 to 15 sixteenths of a wait before the event
    mov eax, TICK_SHORT
    call fx_arm
    mov rcx, rbp
    shr rcx, 3
    imul rcx, [r15+FX_SPIN]
    shr rcx, 4
    inc rcx
    spin
inject_event:
    cmp ebx, 1
    jb inject_soft
    je inject_bp
    cmp ebx, 3
    je inject_ud

    lea rax, [r13+1000h]        ; #PF: IST 1 stack on the armed page
    mov [r15-REC_AT+TSS_IST1], rax
    lea rax, inject_pf_after
    mov [r15+FX_NEXT], rax
    call fx_unmapped
FxPfSite LABEL BYTE
    mov byte ptr [rax], 0
inject_pf_after:
    lea rcx, FxPfSite
    mov rdx, r12
    call fx_event
    mov rcx, [r15+FX_ERROR]
    mov edx, 2                  ; not present, write, supervisor (APM vol. 2 p. 727)
    mov eax, WHY_ERROR
    call fx_same
    call fx_unmapped
    mov rdx, rax
    mov rcx, [r15+FX_CR2]
    mov eax, WHY_CR2
    call fx_same
    jmp inject_page_used

inject_soft:
    lea rsp, [r13+1000h]
FxSoftSite LABEL BYTE
    int VEC_SOFT
inject_soft_after:
    mov rsp, r12
    lea rcx, inject_soft_after
    lea rdx, [r13+1000h]
    call fx_event
    jmp inject_page_used

inject_bp:
    lea rsp, [r13+1000h]
FxBpSite LABEL BYTE
    db 0CCh                     ; INT3
inject_bp_after:
    mov rsp, r12
    lea rcx, inject_bp_after
    lea rdx, [r13+1000h]
    call fx_event
    jmp inject_page_used

inject_ud:
    lea rax, inject_ud_after
    mov [r15+FX_NEXT], rax
FxUdSite LABEL BYTE
    ud2
inject_ud_after:
    lea rcx, FxUdSite
    mov rdx, r12
    call fx_event
    jmp inject_wait

inject_page_used:
    add r13, 1000h
inject_wait:
    call FxWait
    call fx_check
    jc inject_done
    inc ebp
    cmp ebp, PASSES_INJECT
    jb inject_pass
inject_done:
    mov ecx, 2
    call fx_end

    ; ---- 3 STEP ----
    mov ecx, 3
    call fx_begin
step_pass:
    mov eax, ebp
    xor edx, edx
    mov ecx, STEPS
    div ecx
    mov [r15+FX_HOLD], rdx      ; the trap whose injection is held back
    mov eax, ebp                ; 3 kinds and 14 traps: each kind holds each
    xor edx, edx
    mov ecx, STEP_KINDS
    div ecx
    mov [r15+FX_KIND], rdx
    mov ecx, edx
    mov rdx, [r15+FX_HOLD]
    cmp ecx, STEP_QUIET
    jne step_hold
    and edx, 7                  ; an entry that comes in every QUIET block
step_hold:
    inc edx
    lea r8, FxDb
    call_board CALL_PASS
    add qword ptr [r15+FX_DUE], STEPS
    mov qword ptr [r15+FX_STEP], 0
    mov eax, TICK_STEP
    call fx_arm
    pushfq
    or qword ptr [rsp], 100h    ; TF; FxDb clears it behind the last step
    popfq                       ; the first trap follows the next instruction
FxStepBlock LABEL BYTE
    nop
step_1:
    xor eax, eax
step_2:
    cpuid                       ; clobbers RAX, RBX, RCX, RDX
step_3:
    nop
step_4:
    rdtsc
step_5:
    mov edx, 3FDh               ; COM1 line status
step_6:
    in al, dx
step_7:
    inc ecx
step_8:
    xor eax, eax
step_9:
    cpuid
step_10:
    rdtsc
step_11:
    rdtsc
step_12:
    nop
step_13:
    nop
step_14:
    call FxWait
    cmp qword ptr [r15+FX_KIND], STEP_QUIET
    jne step_check
    take_dr6
step_check:
    call fx_check
    jc step_done
    inc ebp
    cmp ebp, PASSES_STEP
    jb step_pass
step_done:
    mov ecx, 3
    call fx_end

    ; ---- 4 CLI ----
    mov ecx, 4
    lea rdx, FxCliLow
    lea r8, FxCliHigh
    call fx_begin
cli_pass:
    mov eax, TICK_SHORT
    call fx_arm
    inside FxCliLow, FxCliHigh, FxStart
    mov rcx, [r15+FX_SPIN]
    shl rcx, 2
    cli
FxCliLow LABEL BYTE
    spin
    sti
FxCliHigh LABEL BYTE
    nop                         ; the shadow of the STI
    call FxWait
    outside
    call fx_check
    jc cli_done
    inc ebp
    cmp ebp, PASSES_CLI
    jb cli_pass
cli_done:
    mov ecx, 4
    call fx_end

    ; ---- 5 SHADOW ----
    mov ecx, 5
    call fx_begin
shadow_pass:
    mov ecx, ebp
    and ecx, 1                  ; kind: 0 STI, 1 MOV SS
    xor edx, edx
    call_board CALL_PASS
    mov eax, TICK_SHORT
    call fx_arm
    test ebp, 1
    jnz shadow_ss

    inside FxStiLow, FxStiHigh, FxStiOk
    mov rcx, [r15+FX_BOUND]
    shr rcx, 4                  ; a turn is slower here; FxWait has the last word
    mov rax, [r15+FX_ARMS]
    cli
FxStiLow LABEL NEAR
    sti
    nop
FxStiOk LABEL BYTE              ; the only place in this loop for a tick
    cli
    cmp qword ptr [r15+FX_TICKS], rax
    jae shadow_sti_out
    dec rcx
    jnz FxStiLow
shadow_sti_out:
    sti
FxStiHigh LABEL BYTE
    nop
    jmp shadow_wait

shadow_ss:
    inside FxSsNext, FxSsNext, FxStart
    mov rcx, [r15+FX_BOUND]
    shr rcx, 4
    mov rax, [r15+FX_ARMS]
    mov esi, 10h                ; the data selector SS has already
shadow_ss_next:
    mov ss, si
FxSsNext LABEL BYTE
    nop
    cmp qword ptr [r15+FX_TICKS], rax
    jae shadow_wait
    dec rcx
    jnz shadow_ss_next

shadow_wait:
    call FxWait
    outside
    call fx_check
    jc shadow_done
    inc ebp
    cmp ebp, PASSES_SHADOW
    jb shadow_pass
shadow_done:
    mov ecx, 5
    call fx_end

    ; ---- 6 TPR ----
    mov ecx, 6
    lea rdx, FxTprLow
    lea r8, FxTprHigh
    call fx_begin
tpr_pass:
    inside FxTprLow, FxTprHigh, FxStart
    mov eax, TPR_CLASS
    mov cr8, rax
FxTprLow LABEL BYTE
    mov eax, TICK_SHORT
    inc qword ptr [r15+FX_ARMS]
    mov edx, 380h
    mov dword ptr [r14+rdx], eax
    mov rcx, [r15+FX_SPIN]
    shl rcx, 2
    spin
    xor eax, eax
FxTprHigh LABEL BYTE
    mov cr8, rax
    nop
    call FxWait
    outside
    call fx_check
    jc tpr_done
    inc ebp
    cmp ebp, PASSES_TPR
    jb tpr_pass
tpr_done:
    mov ecx, 6
    call fx_end

    call_board CALL_DONE
fx_stop:
    hlt
    jmp fx_stop

; ---- Routines. Boot stack. ----

; In: ECX = part, RDX and R8 = the stretch of BEGIN. Clears the part's record,
; RBP = 0, IF = 1.
fx_begin:
    call_board CALL_BEGIN
    mov [r15+FX_BOUND], rdx
    cmp qword ptr [r15+FX_SPIN], 0
    jne fx_begin_spin
    mov [r15+FX_SPIN], r8
fx_begin_spin:
    xor ebp, ebp
    mov [r15+FX_TICKS], rbp
    mov [r15+FX_ARMS], rbp
    mov [r15+FX_SEEN], rbp
    mov [r15+FX_DUE], rbp
    mov [r15+FX_WHY], rbp
    mov [r15+FX_FOUND], rbp
    mov [r15+FX_WANT], rbp
    mov [r15+FX_STEP], rbp
    mov [r15+FX_NEXT], rbp
    outside
    sti
    ret

; In: ECX = part. Two more ticks' time without an exit, so that a tick or an
; event too many shows; then the verdict. A tick that did not come may arrive
; at the store that stops the timer: it is no longer reported. IF = 0 after it.
fx_end:
    mov rdi, rcx
    mov rcx, [r15+FX_SPIN]
    add rcx, rcx
    spin
    call fx_check
    mov rcx, rdi
    mov rdi, [r15+FX_WHY]
    mov r8, [r15+FX_ARMS]
    mov r9, [r15+FX_TICKS]
    mov r10, [r15+FX_SEEN]
    mov r11, [r15+FX_FOUND]
    mov rsi, [r15+FX_WANT]
    apic 380h, 0
    nop
    nop
    cli
    call_board CALL_END
    ret

; In: EAX = count. One tick is due from here on. Clobbers RDX.
fx_arm:
    inc qword ptr [r15+FX_ARMS]
    mov edx, 380h
    mov dword ptr [r14+rdx], eax
    ret

; Wait until every tick armed has been taken, without an exit. Out: RAX = turns
; taken. Records WHY_LOST at the bound. Clobbers RCX, RDX.
FxWait LABEL NEAR
    mov rcx, [r15+FX_BOUND]
    mov rax, [r15+FX_ARMS]
fx_wait_turn:
    cmp qword ptr [r15+FX_TICKS], rax
    jae FxWaitOver
    dec rcx
    jnz fx_wait_turn
    mov rdx, rax
    mov rcx, [r15+FX_TICKS]
    mov eax, WHY_LOST
    call fx_record
    xor ecx, ecx
FxWaitOver LABEL NEAR
    mov rax, [r15+FX_BOUND]
    sub rax, rcx
    ret

; Ticks against arms, handler entries against events. Out: CF = 1 when the part
; has failed, which ends it. Clobbers RAX, RCX, RDX.
fx_check:
    mov rcx, [r15+FX_TICKS]
    mov rdx, [r15+FX_ARMS]
    cmp rcx, rdx
    jbe fx_check_events
    mov eax, WHY_EXTRA
    call fx_record
fx_check_events:
    mov rcx, [r15+FX_SEEN]
    mov rdx, [r15+FX_DUE]
    mov eax, WHY_EVENT
    call fx_same
    xor eax, eax
    cmp rax, [r15+FX_WHY]       ; CF = 1 unless the reason is 0
    ret

; Behind an event. In: RCX = RIP and RDX = RSP its handler must have found.
; The number of entries comes first: an extra event has a RIP of its own.
; Clobbers RAX, RCX, RDX, RSI, RDI.
fx_event:
    mov rsi, rcx
    mov rdi, rdx
    mov qword ptr [r15+FX_NEXT], 0
    mov rcx, [r15+FX_SEEN]
    mov rdx, [r15+FX_DUE]
    mov eax, WHY_EVENT
    call fx_same
    mov rcx, [r15+FX_RIP]
    mov rdx, rsi
    mov eax, WHY_RIP
    call fx_same
    mov rcx, [r15+FX_RSP]
    mov rdx, rdi
    mov eax, WHY_RSP

; In: RCX = found, RDX = wanted, EAX = reason if they differ.
fx_same:
    cmp rcx, rdx
    je fx_record_no

; In: EAX = reason, RCX = found, RDX = wanted. Keeps the part's first one.
fx_record:
    cmp qword ptr [r15+FX_WHY], 0
    jne fx_record_no
    mov [r15+FX_WHY], rax
    mov [r15+FX_FOUND], rcx
    mov [r15+FX_WANT], rdx
fx_record_no:
    ret

; Out: RAX = the first address behind the 2 MiB block, which nothing maps.
fx_unmapped:
    lea rax, FxStart
    and rax, -200000h
    add rax, 200000h
    ret

; ---- Handlers. Interrupt gates: IF = 0 and TF = 0. ----

; 42h, the timer. The RIP it interrupted, the count, then the EOI.
FxTimer LABEL BYTE
    push rax
    push rcx
    push rdx
    inc qword ptr [r15+FX_TICKS]
    mov rcx, [rsp+18h]
    cmp rcx, [r15+FX_LOW]
    jb timer_place_ok
    cmp rcx, [r15+FX_HIGH]
    ja timer_place_ok
    cmp rcx, [r15+FX_BUT]
    je timer_place_ok
    mov rdx, [r15+FX_HIGH]
    mov eax, WHY_INSIDE
    call fx_record
timer_place_ok:
    mov edx, 390h               ; current count
    mov eax, dword ptr [r14+rdx]
    test eax, eax
    jz timer_count_ok
    mov ecx, eax
    xor edx, edx
    mov eax, WHY_EARLY
    call fx_record
timer_count_ok:
    apic 0B0h, 0                ; EOI
    pop rdx
    pop rcx
    pop rax
    iretq

; 3 and 41h: the pushed RIP is behind the instruction.
FxEvent LABEL BYTE
    push rax
    inc qword ptr [r15+FX_SEEN]
    mov rax, [rsp+8]
    mov [r15+FX_RIP], rax
    mov rax, [rsp+20h]
    mov [r15+FX_RSP], rax
    pop rax
    iretq

; 6: goes on at FX_NEXT, so that a wrong RIP is reported and not followed.
FxUd LABEL BYTE
    cmp qword ptr [r15+FX_NEXT], 0
    je FxTrap
    push rax
    inc qword ptr [r15+FX_SEEN]
    mov rax, [rsp+8]
    mov [r15+FX_RIP], rax
    mov rax, [rsp+20h]
    mov [r15+FX_RSP], rax
    mov rax, [r15+FX_NEXT]
    mov [rsp+8], rax
    pop rax
    iretq

; 14, on the IST 1 stack, with an error code below the frame.
FxPf LABEL BYTE
    cmp qword ptr [r15+FX_NEXT], 0
    je FxTrap
    push rax
    inc qword ptr [r15+FX_SEEN]
    mov rax, [rsp+8]
    mov [r15+FX_ERROR], rax
    mov rax, [rsp+10h]
    mov [r15+FX_RIP], rax
    mov rax, [rsp+28h]
    mov [r15+FX_RSP], rax
    mov rax, cr2
    mov [r15+FX_CR2], rax
    mov rax, [r15+FX_NEXT]
    mov [rsp+10h], rax
    pop rax
    add rsp, 8
    iretq

; 1, the single-step trap. TF stays set in the pushed RFLAGS until the last
; trap of the block, which clears it; a trap behind that is one too many.
; No exit before db_dr6, and none at all in a QUIET pass. In a DR6 pass 21
; instructions run before the first exit, 22 at the last trap, as in trial 291:
; whatever only the other kinds need stands behind db_kind.
FxDb LABEL BYTE
    push rax
    push rcx
    push rdx
    push rbx
    inc qword ptr [r15+FX_SEEN]
    mov rbx, [r15+FX_STEP]
    inc qword ptr [r15+FX_STEP]
    cmp rbx, STEPS
    jae db_last                 ; fx_check finds the number too high
    lea rax, FxStepTable
    mov edx, dword ptr [rax+rbx*4]
    lea rax, FxStart
    add rdx, rax
    mov rcx, [rsp+20h]
    mov eax, WHY_RIP
    cmp rcx, rdx
    jne db_wrong_rip
db_rip_judged:
    cmp qword ptr [r15+FX_KIND], 0
    jne db_kind
db_go_on:
    cmp rbx, STEPS-1
    jb db_dr6
db_last:
    and qword ptr [rsp+30h], NOT 100h
db_dr6:
    take_dr6
db_out:
    pop rbx
    pop rdx
    pop rcx
    pop rax
    iretq

db_wrong_rip:
    call fx_record
    jmp db_rip_judged
db_kind:
    cmp qword ptr [r15+FX_KIND], STEP_QUIET
    je db_quiet
    cmp rbx, [r15+FX_HOLD]      ; WAIT
    jne db_go_on
    sti
    call FxWait
    cli
    jmp db_go_on
db_quiet:
    cmp rbx, STEPS-1
    jb db_out
    and qword ptr [rsp+30h], NOT 100h
    jmp db_out

; Every other vector.
FxTrap LABEL NEAR
    mov rcx, [rsp]
    call_board CALL_TRAP
    jmp fx_stop

; RIP behind each stepped instruction, as offsets from FxStart.
    ALIGN 4
FxStepTable LABEL DWORD
    dd step_1 - FxStart, step_2 - FxStart, step_3 - FxStart, step_4 - FxStart, step_5 - FxStart
    dd step_6 - FxStart, step_7 - FxStart, step_8 - FxStart, step_9 - FxStart, step_10 - FxStart
    dd step_11 - FxStart, step_12 - FxStart, step_13 - FxStart, step_14 - FxStart
FxCodeEnd LABEL BYTE
FxEnd LABEL BYTE
; One page, fetched at FxStart: no part meets the nested page fault of a first
; fetch, which the board refuses with RFLAGS.TF set (stock_lazy_long_profile).
IF (FxEnd - FxStart) GT 1000h
    .ERR <FEXIT GUEST TOO LARGE: FxStart to FxEnd must fit into one page>
ENDIF

; IDT gate table (event_fixture.h: EventFixtureGate): vector, offset from
; FxStart. FFFFFFFFh is every vector without a pair of its own.
    ALIGN 4
FxGates LABEL DWORD
    dd VEC_DB,    FxDb - FxStart
    dd VEC_BP,    FxEvent - FxStart
    dd VEC_UD,    FxUd - FxStart
    dd VEC_PF + GATE_IST1, FxPf - FxStart
    dd VEC_SOFT,  FxEvent - FxStart
    dd VEC_TIMER, FxTimer - FxStart
    dd 0FFFFFFFFh, FxTrap - FxStart
FxGatesEnd LABEL DWORD
END
