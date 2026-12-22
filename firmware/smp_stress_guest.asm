option casemap:none

; Stress guest for two to eight virtual processors (vCPUs) on the stock board.
; smp_stress.h copies SsStart..SsEnd into guest pages, starts vCPU 0 at SsStart
; in 64-bit mode and writes the start page of the others. Everything else is
; the stock board: its exit handlers, nested page table policy, message router,
; emulated COM1 and local APICs. smp_guest.asm is the functional fixture; this
; guest repeats few operations often and on every vCPU at once.
;
; All vCPUs run one program and meet at barriers. Its parts, each with one
; verdict line; the guest stops at the first that fails:
;   START     INIT and STARTUP to all excluding self, as the OVMF firmware
;             does it: every other vCPU starts at the same moment on one page.
;             Each must arrive once with a number of its own.
;   MESSAGES  Fixed interrupts between all vCPUs. A sender has a vector of its
;             own in each of two lanes and sends it to a target again only
;             after every vCPU has passed a barrier behind the last receipt.
;             So no two equal vectors are ever outstanding at a target, no
;             merge (AMD APM vol. 2, 24593 Rev. 3.46, physical p. 1142) is
;             legal, and each lost or doubled message shows in a count.
;             First SS_LONE_ROUNDS rounds with one sender and one lane at a
;             time: each target is in a loop that never exits and gets one
;             message, so only the board's kick can deliver it. Then
;             SS_RUN_ROUNDS rounds in which every vCPU sends to every other
;             one at once and waits in such a loop. Then every vCPU is
;             SS_SLEEP_TURNS times the one that halts while all others
;             send to it: in the odd turns 2 ms after it announced its HLT, so
;             that it sleeps, in the even ones at once, against its HLT.
;   TOUCH     One vCPU at a time changes the nested table while the others run
;             a loop that never exits. Every vCPU stores into a fresh page,
;             which costs no exit; one vCPU makes the first fetch from it,
;             after which the board has it read+execute; another one stores
;             into it again. That store must exit, which vCPU 0 reads from the
;             board's exit count: without an exit that vCPU still ran on the
;             writable translation from before the change.
;   RACE      SS_RACE_ROUNDS groups of four neighbouring fresh pages. All
;             vCPUs make the first fetch, then the first store, at the same
;             moment: in the same page or each in its own (bits 0 and 1 of the
;             round), then walk the four pages, each from another one, with a
;             fetch and a store in each. Every fetch must run the page's own
;             code and no store may be lost.
; The first change of the nested table after START is the first fetch of TOUCH,
; by vCPU 0, with every other vCPU in its loop. The images smp-stress-nokick,
; -editlive and -noflush take the board's named stop there: PROCESSOR NO
; ANSWER, NPT EDIT WITH PROCESSOR IN GUEST, ENTRY WITH STALE EPOCH.
;
; What a pass cannot show: that two vCPUs were in the same nested page fault
; (the METF and METW fields say only that all were at the access before the
; first was through; the board's HV:NPT:RETRY lines of a debug image show the
; faults that found the page changed already); a kept translation with fewer
; rights, which the board answers with one retry (the EXTRA field counts it);
; anything of timers, exceptions, device interrupts or a disk; INIT to a vCPU
; that runs guest code.
;
; Waits. Every wait is bounded by a count of turns and reads no clock, because
; reading it exits and an exit would hide a missing kick. A barrier has twice
; the count of the other waits, so that the vCPU that misses something
; reports before those that wait for it. No verdict depends on time.
;
; Printing. Only vCPU 0 writes to COM1, and only while the others are in a
; loop without exits or halted, so that no line of the board cuts into its
; own. Another vCPU leaves its failure in the mailbox and sends vCPU 0 an NMI;
; the first failure wins. An NMI without a failure is one itself: the board's
; kicks must not reach the guest.
;
; Entry of vCPU 0 (smp_stress_build; not a callable procedure): 64-bit mode,
;   CPL 0, IF = 0; CR3 maps the first 2 MiB, the two 2 MiB blocks of the guest
;   and the xAPIC page, all identity; GDTR, IDTR and RSP are set.
; Entry of the others (SsApStart): from the start page, 64-bit mode, CS = 18h
;   of that page's table, IF = 0, no stack.
; Register use after START: GS and R10 = the vCPU's own record, RBX = xAPIC
;   base, RBP = number of vCPUs. The handlers preserve every register.
; Never returns. Position independent, as smp_guest.asm.
;
; Serial lines, each ended by CR LF (values are 16 upper-case hex digits):
;   SMP:STRESS:VCPUS=<n>
;   SMP:STRESS:START:PASS
;   SMP:STRESS:MESSAGES:PASS:SENT=<messages>:TAKEN=<handler entries>
;       :HALTS=<HLTs that ended>
;   SMP:STRESS:TOUCH:PASS:CHECKS=<stores that had to exit and did>
;       :EXTRA=<exits where every vCPU's rights were there already>
;   SMP:STRESS:RACE:PASS:ROUNDS=<groups>:METF=<:METW=> of them, those in which
;       every vCPU had reached the first fetch (the first store) before the
;       first one was through
;   SMP:STRESS:PASS                          the last line of a pass
;   SMP:STRESS:<part>:FAIL:CASE=<case>:VCPU=<the one it concerns>:AT=<vector
;       or page, 0 = none>:GOT=<value>:WANT=<value>:ROUND=<round>
;       :BY=<the vCPU that found it>
; Cases: COUNT (WANT = the most it can use), VCPU-ARRIVES, VCPU-NUMBER,
; RUNNING-LOST (one sender), CROSSED-LOST (all send), HALTED-LOST,
; SLEEPER-READY, MESSAGE-EXTRA, BARRIER (VCPU = the lowest one that is behind),
; TRAP (a vector without a case; GOT and WANT = the first two words of its
; frame), STRAY-NMI, EXIT-COUNT (the board refused the count), WRITER,
; OLD-TRANSLATION, CODE, STORE-LOST, SHARED-LOST, HALTS.
; Each reading of the exit count also prints one HV:WIRE line of the board.

SS_VCPUS_MAX  EQU 8

; Data pages, relative to SsStart (smp_stress.h, SS_P_ and SS_G_BASE).
SS_OFF_GDT    EQU -1C000h
SS_OFF_MAIL   EQU -1A000h
SS_OFF_AREA   EQU -18000h
SS_OFF_TOUCH  EQU -8000h
SS_OFF_RACE   EQU 1E0000h       ; the second block
SS_AREA_STACK EQU 8000h         ; from a record to the same vCPU's stack page
SSM  TEXTEQU <SsStart+SS_OFF_MAIL>
SS_BLOB_MAX   EQU 1E0000h
SS_GDTR       EQU 100h          ; in the GDT page: the operands of LGDT, LIDT
SS_IDTR       EQU 110h

SS_APIC       EQU 0FEE00000h
SS_SEL_DATA   EQU 10h
SS_SEL_NOBODY EQU 20h
SS_SEL_AREA   EQU 28h
SS_START_RET  EQU 90F0h         ; SF_START_PAGE + SF_TR_RET

;; xAPIC registers and ICR low words, as in smp_guest.asm.
SS_R_EOI      EQU 0B0h
SS_R_SVR      EQU 0F0h
SS_R_ICRL     EQU 300h
SS_R_ICRH     EQU 310h
SS_SVR_ON     EQU 1FFh
SS_ICR_FIXED  EQU 4000h
SS_ICR_NMI    EQU 4400h
SS_ICR_INIT   EQU 0C4500h       ; all excluding self
SS_ICR_SIPI   EQU 0C4609h       ; the same, vector of SF_START_PAGE
SS_VEC_BASE   EQU 50h           ; + sender; the second lane 10h above

SS_LONE_ROUNDS EQU 32
SS_RUN_ROUNDS  EQU 256
SS_SLEEP_TURNS EQU 16
SS_RACE_ROUNDS EQU 128
SS_TURNS       EQU 20000000h    ; turns of a wait, each with one PAUSE
SS_SETTLE      EQU 50000        ; 2 ms of the guest TSC (25 per 100 ns)
SS_SETTLE_MAX  EQU 100000h      ; readings, should that clock stand still

;; A vCPU's record.
A_ME          EQU 0
A_STEP        EQU 8             ; barriers it has reached
A_ROUND       EQU 10h
A_TAKEN       EQU 18h           ; handler entries, all vectors
A_EXPECT      EQU 20h           ; A_TAKEN when it may stop halting
A_ASLEEP      EQU 28h           ; the turn whose HLT comes next
A_HALTS       EQU 30h
A_SENT        EQU 38h
A_HITS        EQU 80h           ; + 8 * (sender + 8 * lane)

;; The mailbox. Words that several vCPUs write have a cache line of their own.
M_ARRIVED     EQU 0             ; arrivals at all barriers so far
M_HERE        EQU 40h           ; vCPUs that arrived from the start page
M_IDS         EQU 48h           ; bit = number of a vCPU that is here
M_COUNT       EQU 50h           ; number of vCPUs
M_PART        EQU 58h           ; the part that runs: 0 to 3
M_CLAIM       EQU 80h           ; bit 0: a failure is being recorded
M_FAILED      EQU 88h           ; it is complete
M_PRINTING    EQU 90h
M_F_CASE      EQU 0C0h
M_F_VCPU      EQU 0C8h
M_F_AT        EQU 0D0h
M_F_GOT       EQU 0D8h
M_F_WANT      EQU 0E0h
M_F_ROUND     EQU 0E8h
M_F_BY        EQU 0F0h
M_GO          EQU 100h          ; TOUCH: the store may be made
M_WROTE       EQU 140h          ; it was made
M_SEQ         EQU 180h          ; sequence number of the next exit count
M_EXITS       EQU 188h
M_EXTRA       EQU 190h
M_HALTED      EQU 1C0h
M_FETCH       EQU 200h          ; RACE: vCPUs at the first fetch, + 40h: through
M_STORE       EQU 280h          ; the same for the first store
M_METF        EQU 300h
M_METW        EQU 308h

;; A fresh page: code at 0, then
P_SHARED      EQU 100h          ; stores of all vCPUs
P_OWN         EQU 140h          ; + 8 * vCPU: its own stores

;; The diagnostic wire of the board (stock_hypercall.h).
SS_WIRE_ASK   EQU 4856523353454E54h
SS_WIRE_OK    EQU 4856523341435054h
SS_WIRE_TAG   EQU 5353h
SS_WIRE_OPEN  EQU 3000000000000000h     ; slot 12
SS_WIRE_COUNT EQU 8000000000000000h     ; slot 32
SS_WIRE_DIAG  EQU 10h
SS_WIRE_V     EQU 5

ss_text MACRO name, string      ;; name = text, name_len = its length
name db string
name&_len EQU $ - name
ENDM

ss_say MACRO name               ;; clobbers RAX, RCX, RDX, RSI
    lea rsi, name
    mov ecx, name&_len
    call ss_print
ENDM

ss_value MACRO name, value      ;; a text and 16 digits; the same registers
    ss_say name
    mov rax, value
    call ss_hex
ENDM

ss_apic MACRO register, value   ;; 32-bit store to an xAPIC register
    mov edx, register
    mov eax, value
    call ss_apic_write
ENDM

;; Report a failure and stop. The operands are read in this order.
ss_fail MACRO case, got, want, at, vcpu
    mov r12, got
    mov r13, want
    mov r14, at
    mov r15, vcpu
    mov edi, case
    jmp ss_failed
ENDM

;; Wait until the quadword at RDI is at least RSI; CF = 1 when the bound passed.
ss_wait MACRO
    mov r8d, dword ptr [SsTurns]
    call ss_spin
ENDM

;; The cases of a FAIL line, each with the name the code uses and its text.
;; `op` is ss_case_number here and ss_case_string behind the code.
ss_case_list MACRO op
    op COUNT,   <'COUNT'>
    op ARRIVES, <'VCPU-ARRIVES'>
    op NUMBER,  <'VCPU-NUMBER'>
    op LOST,    <'RUNNING-LOST'>
    op CROSSED, <'CROSSED-LOST'>
    op HALTED,  <'HALTED-LOST'>
    op READY,   <'SLEEPER-READY'>
    op EXTRA,   <'MESSAGE-EXTRA'>
    op BARRIER, <'BARRIER'>
    op TRAP,    <'TRAP'>
    op NMI,     <'STRAY-NMI'>
    op EXITS,   <'EXIT-COUNT'>
    op WRITER,  <'WRITER'>
    op OLD,     <'OLD-TRANSLATION'>
    op CODE,    <'CODE'>
    op STORE,   <'STORE-LOST'>
    op SHARED,  <'SHARED-LOST'>
    op HALTS,   <'HALTS'>
ENDM
ss_case_number MACRO name, string
SS_C_&name = ss_cases
    ss_cases = ss_cases + 1
ENDM
ss_case_string MACRO name, string
    ss_case_text %SS_C_&name, <string>
ENDM
ss_case_text MACRO n, string
    ss_text ss_c_&n, <string>
ENDM
ss_cases = 0
    ss_case_list ss_case_number
ss_case_entry MACRO n
    dd ss_c_&n - SsStart, ss_c_&n&_len
ENDM
ss_part_entry MACRO n
    dd ss_p_&n - SsStart, ss_p_&n&_len
ENDM

;; The handler of slot k = sender + 8 * lane.
ss_irq_entry MACRO k
ss_irq_&k:
    push rax
    mov eax, k
    jmp ss_irq
ENDM
ss_gate_entry MACRO k
    dd SS_VEC_BASE + (k AND 7) + 2 * (k AND 8), ss_irq_&k - SsStart
ENDM

.code
PUBLIC SsStart, SsEnd, SsApStart, SsGates, SsGatesEnd, SsBlobMax, SsTurns

SsStart LABEL QWORD             ; typed: a data word at SsStart+SS_OFF_ is a
    cld                         ; quadword unless an operand says otherwise
    mov eax, SS_SEL_AREA
    mov gs, eax
    lea r10, [SsStart+SS_OFF_AREA]
    ; one fetch from every page of this code, so that no later one changes
    ; the nested table
    call ss_page_1
    call ss_page_2
    mov eax, 1
    xor ecx, ecx
    cpuid
    shr ebx, 16
    movzx ebp, bl
    mov ebx, SS_APIC
    ss_value ss_t_vcpus, rbp
    call ss_crlf
    cmp ebp, 2
    jb short ss_count_bad
    cmp ebp, SS_VCPUS_MAX
    jbe short ss_count_ok
ss_count_bad:
    ss_fail SS_C_COUNT, rbp, SS_VCPUS_MAX, 0, 0

    ; ---- START ----
ss_count_ok:
    mov [SSM+M_COUNT], rbp
    mov qword ptr [SSM+M_IDS], 1
    ss_apic SS_R_SVR, SS_SVR_ON
    mov eax, SS_START_RET       ; the board admits the start page for execution
    call rax                    ; here: the others fetch from it in real mode
    ss_apic SS_R_ICRL, SS_ICR_INIT
    ss_apic SS_R_ICRL, SS_ICR_SIPI
    lea rdi, [SSM+M_HERE]
    lea rsi, [rbp-1]
    ss_wait
    jnc short ss_all_here
    mov rax, [SSM+M_IDS]
    not rax
    bsf rax, rax
    ss_fail SS_C_ARRIVES, <qword ptr [rdi]>, rsi, 0, rax
ss_all_here:
    ss_say ss_t_start
    mov qword ptr [SSM+M_PART], 1
    jmp ss_messages

SsApStart LABEL BYTE
    cld
    lgdt fword ptr [SsStart+SS_OFF_GDT+SS_GDTR]
    lidt fword ptr [SsStart+SS_OFF_GDT+SS_IDTR]
    mov eax, SS_SEL_DATA
    mov ds, eax
    mov es, eax
    mov ss, eax
    mov eax, 1
    xor ecx, ecx
    cpuid
    shr ebx, 24
    mov r15d, ebx               ; its number: the initial APIC ID
    mov ebx, SS_APIC
    mov rbp, [SSM+M_COUNT]
    cmp r15, rbp
    jae short ss_number_bad
    lock bts qword ptr [SSM+M_IDS], r15
    jc short ss_number_bad
    lea eax, [r15*8+SS_SEL_AREA]
    mov gs, eax
    mov r10, r15                ; ss_area without a stack
    shl r10, 12
    lea rax, [SsStart+SS_OFF_AREA]
    add r10, rax
    lea rsp, [r10+SS_AREA_STACK+1000h]
    mov [r10+A_ME], r15
    ss_apic SS_R_SVR, SS_SVR_ON
    lock inc qword ptr [SSM+M_HERE]
    jmp ss_messages
ss_number_bad:                  ; no stack and no record of its own
    mov eax, SS_SEL_NOBODY
    mov gs, eax
    mov qword ptr gs:[A_ME], 0FFh
    ss_fail SS_C_NUMBER, r15, rbp, 0, r15

    ; ---- MESSAGES, one sender: R11 is its slot (vCPU + 8 * lane) ----
ss_messages:
    sti
ss_lone_round:
    inc qword ptr [r10+A_ROUND] ; from 1
    xor r11d, r11d
ss_lone_slot:
    mov r12d, r11d
    and r12d, SS_VCPUS_MAX - 1
    cmp r12, rbp
    jae short ss_lone_next
    call ss_barrier
    cmp r12, [r10+A_ME]
    je short ss_lone_send
    mov r9, r11
    mov r13d, SS_C_LOST
    call ss_receive
    jmp short ss_lone_next
ss_lone_send:
    mov r9d, r11d
    and r9d, SS_VCPUS_MAX       ; to vCPU 0 and up, in this lane
ss_lone_target:
    call ss_slot_other
    jc short ss_lone_sent
    call ss_send
ss_lone_sent:
    inc r9d
    test r9d, SS_VCPUS_MAX - 1
    jnz ss_lone_target
ss_lone_next:
    inc r11d
    cmp r11d, 2 * SS_VCPUS_MAX
    jb ss_lone_slot
    cmp qword ptr [r10+A_ROUND], SS_LONE_ROUNDS
    jb ss_lone_round

    ; ---- MESSAGES, all at once ----
ss_run_round:
    call ss_barrier
    inc qword ptr [r10+A_ROUND]
    xor r9d, r9d
ss_run_send:
    call ss_slot_other
    jc short ss_run_sent
    call ss_send
ss_run_sent:
    inc r9d
    cmp r9d, 2 * SS_VCPUS_MAX
    jb ss_run_send
    xor r9d, r9d                ; then one more from each other vCPU and lane
ss_run_wait:
    call ss_slot_other
    jc short ss_run_next
    mov r13d, SS_C_CROSSED
    call ss_receive
ss_run_next:
    inc r9d
    cmp r9d, 2 * SS_VCPUS_MAX
    jb ss_run_wait
    cmp qword ptr [r10+A_ROUND], SS_LONE_ROUNDS + SS_RUN_ROUNDS
    jb ss_run_round

    ; ---- MESSAGES, one halted: R11 is the sleeper ----
    mov qword ptr [r10+A_ROUND], 0
ss_sleep_turn:
    inc qword ptr [r10+A_ROUND]
    xor r11d, r11d
ss_sleep_next:
    cmp r11, [r10+A_ME]
    jne short ss_sleep_send
    cli
    mov rax, [r10+A_TAKEN]
    lea rax, [rax+rbp*2-2]      ; two lanes from each of the others
    mov [r10+A_EXPECT], rax
    call ss_barrier
    mov rax, [r10+A_ROUND]
    mov [r10+A_ASLEEP], rax
ss_sleep_again:
    cli
    mov rax, [r10+A_EXPECT]
    cmp [r10+A_TAKEN], rax
    jae short ss_sleep_awake
    cmp qword ptr [SSM+M_FAILED], 0
    jne ss_stopped
    sti                         ; its shadow covers the HLT
    hlt
    inc qword ptr [r10+A_HALTS]
    jmp ss_sleep_again
ss_sleep_awake:
    sti
    jmp ss_sleep_done
ss_sleep_send:
    call ss_barrier
    mov rax, r11
    call ss_area
    lea rdi, [rax+A_ASLEEP]
    mov rsi, [r10+A_ROUND]
    ss_wait
    jnc short ss_sleep_ready
    ss_fail SS_C_READY, <qword ptr [rdi]>, rsi, 0, r11
ss_sleep_ready:
    test byte ptr [r10+A_ROUND], 1
    jz short ss_sleep_now
    call ss_delay
ss_sleep_now:
    mov r9, r11
    call ss_send
    add r9d, SS_VCPUS_MAX
    call ss_send
    mov rax, r11
    call ss_area
    lea rdi, [rax+A_TAKEN]
    mov rsi, [rax+A_EXPECT]
    ss_wait
    jnc short ss_sleep_done
    ss_fail SS_C_HALTED, <qword ptr [rdi]>, rsi, 0, r11
ss_sleep_done:
    inc r11d
    cmp r11d, ebp
    jb ss_sleep_next
    cmp qword ptr [r10+A_ROUND], SS_SLEEP_TURNS
    jb ss_sleep_turn

    ; every count exact, after time for a late second delivery
    call ss_barrier
    call ss_delay
    xor r9d, r9d
ss_exact:
    xor esi, esi
    call ss_slot_other
    jc short ss_exact_want
    mov esi, SS_LONE_ROUNDS + SS_RUN_ROUNDS + SS_SLEEP_TURNS
ss_exact_want:
    lea rdi, [r10+r9*8+A_HITS]
    cmp [rdi], rsi
    je short ss_exact_next
    call ss_slot_vector
    ss_fail SS_C_EXTRA, <qword ptr [rdi]>, rsi, rax, <qword ptr [r10+A_ME]>
ss_exact_next:
    inc r9d
    cmp r9d, 2 * SS_VCPUS_MAX
    jb ss_exact
    call ss_barrier
    cmp qword ptr [r10+A_ME], 0
    jne ss_touch
    ss_say ss_t_messages
    mov r12d, A_SENT
    call ss_sum
    ss_say ss_t_taken
    mov r12d, A_TAKEN
    call ss_sum
    ss_say ss_t_halts
    mov r12d, A_HALTS
    call ss_sum
    call ss_crlf
    mov qword ptr [SSM+M_PART], 2
    call ss_wire_open

    ; ---- TOUCH: R11 is the vCPU that makes the first fetch ----
ss_touch:
    xor r11d, r11d
ss_touch_next:
    mov [r10+A_ROUND], r11
    cmp qword ptr [r10+A_ME], 0
    jne short ss_touch_filled
    call ss_touch_page
    call ss_fill
ss_touch_filled:
    call ss_barrier
    call ss_sync
    ; every vCPU caches the fresh page's writable translation
    call ss_touch_page
    lock inc qword ptr [rdi+P_SHARED]
    call ss_barrier
    ; the first fetch; the others are in the loop of the next barrier
    cmp r11, [r10+A_ME]
    jne short ss_touch_fetched
    call ss_touch_page
    call ss_call
ss_touch_fetched:
    call ss_barrier
    call ss_barrier             ; the kicked ones have been in the guest again:
                                ; their exits are counted
    ; the store that must exit: R9 is the vCPU behind the fetching one
    lea r9, [r11+1]
    cmp r9, rbp
    jb short ss_touch_writer
    xor r9d, r9d
ss_touch_writer:
    cmp qword ptr [r10+A_ME], 0
    je short ss_touch_count
    cmp r9, [r10+A_ME]
    jne ss_touch_stored
    lea rdi, [SSM+M_GO]
    lea rsi, [r11+1]
    ss_wait
    jc ss_writer_late
    call ss_touch_page
    lock inc qword ptr [rdi+P_SHARED]
    lea rax, [r11+1]
    mov [SSM+M_WROTE], rax
    jmp ss_touch_stored
ss_touch_count:
    call ss_exits
    mov [SSM+M_EXITS], rax
    test r9, r9
    jnz short ss_touch_other
    call ss_touch_page
    lock inc qword ptr [rdi+P_SHARED]
    jmp short ss_touch_counted
ss_touch_other:
    lea rsi, [r11+1]
    mov [SSM+M_GO], rsi
    lea rdi, [SSM+M_WROTE]
    ss_wait
    jnc short ss_touch_counted
ss_writer_late:
    ss_fail SS_C_WRITER, <qword ptr [rdi]>, rsi, 0, r9
ss_touch_counted:
    call ss_exits               ; one exit is this reading, one the store
    sub rax, [SSM+M_EXITS]
    cmp rax, 2
    jae short ss_touch_stored
    mov rsi, rax
    call ss_touch_page
    ss_fail SS_C_OLD, rsi, 2, rdi, r9
ss_touch_stored:
    call ss_barrier
    call ss_barrier
    ; now the page has every right: no vCPU may exit for it
    cmp qword ptr [r10+A_ME], 0
    jne short ss_touch_all
    call ss_exits
    mov [SSM+M_EXITS], rax
ss_touch_all:
    call ss_barrier
    call ss_touch_page
    call ss_call
    lock inc qword ptr [rdi+P_SHARED]
    call ss_barrier
    cmp qword ptr [r10+A_ME], 0
    jne short ss_touch_done
    call ss_exits
    sub rax, [SSM+M_EXITS]
    dec rax
    add [SSM+M_EXTRA], rax
    call ss_touch_page
    lea rsi, [rbp*2+1]
    cmp [rdi+P_SHARED], rsi
    je short ss_touch_done
    ss_fail SS_C_SHARED, <qword ptr [rdi+P_SHARED]>, rsi, rdi, 0
ss_touch_done:
    call ss_barrier
    inc r11d
    cmp r11d, ebp
    jb ss_touch_next
    cmp qword ptr [r10+A_ME], 0
    jne ss_race
    ss_value ss_t_touch, rbp
    ss_value ss_t_extra, <qword ptr [SSM+M_EXTRA]>
    call ss_crlf
    mov qword ptr [SSM+M_PART], 3
    jmp ss_race

ss_page_1:                      ; see SsStart
    ret

    ; ---- RACE ----
ss_race:
    mov qword ptr [r10+A_ROUND], 0
ss_race_round:
    call ss_race_filler
    jne short ss_race_filled
    xor r9d, r9d
ss_race_fill:
    mov rax, r9
    call ss_race_page
    call ss_fill
    inc r9d
    cmp r9d, 4
    jb ss_race_fill
    xor eax, eax
    mov [SSM+M_FETCH], rax
    mov [SSM+M_FETCH+40h], rax
    mov [SSM+M_STORE], rax
    mov [SSM+M_STORE+40h], rax
ss_race_filled:
    call ss_barrier
    call ss_sync
    call ss_barrier
    ; the first fetch, all at once
    mov ecx, 1
    call ss_race_choice
    lock inc qword ptr [SSM+M_FETCH]
    call ss_call
    mov eax, 1
    lock xadd qword ptr [SSM+M_FETCH+40h], rax
    test rax, rax               ; the first one through: were all there?
    jnz short ss_race_fetched
    cmp [SSM+M_FETCH], rbp
    jne short ss_race_fetched
    inc qword ptr [SSM+M_METF]
ss_race_fetched:
    call ss_barrier
    ; the first store, all at once
    mov ecx, 2
    call ss_race_choice
    lock inc qword ptr [SSM+M_STORE]
    call ss_store
    mov eax, 1
    lock xadd qword ptr [SSM+M_STORE+40h], rax
    test rax, rax
    jnz short ss_race_stored
    cmp [SSM+M_STORE], rbp
    jne short ss_race_stored
    inc qword ptr [SSM+M_METW]
ss_race_stored:
    call ss_barrier
    ; all four, each vCPU from another one: fetches against stores
    xor r9d, r9d
ss_race_walk:
    mov rax, [r10+A_ME]
    add rax, r9
    call ss_race_page
    call ss_call
    call ss_store
    inc r9d
    cmp r9d, 4
    jb ss_race_walk
    call ss_barrier
    ; one own store in each page, one more where the store phase was
    mov ecx, 2
    call ss_race_choice
    mov r11, rdi
    xor r9d, r9d
    xor r12d, r12d
ss_race_check:
    mov rax, r9
    call ss_race_page
    mov esi, 1
    cmp rdi, r11
    jne short ss_race_once
    inc esi
ss_race_once:
    mov rax, [r10+A_ME]
    mov rax, [rdi+rax*8+P_OWN]
    cmp rax, rsi
    je short ss_race_own
    ss_fail SS_C_STORE, rax, rsi, rdi, <qword ptr [r10+A_ME]>
ss_race_own:
    add r12, [rdi+P_SHARED]
    inc r9d
    cmp r9d, 4
    jb ss_race_check
    lea rsi, [rbp+rbp*4]
    cmp r12, rsi
    je short ss_race_shared
    xor eax, eax
    call ss_race_page
    ss_fail SS_C_SHARED, r12, rsi, rdi, <qword ptr [r10+A_ME]>
ss_race_shared:
    call ss_barrier
    inc qword ptr [r10+A_ROUND]
    cmp qword ptr [r10+A_ROUND], SS_RACE_ROUNDS
    jb ss_race_round

    ; ---- Verdict: the others halt, then the last line, then vCPU 0 halts ----
    cmp qword ptr [r10+A_ME], 0
    je short ss_verdict
    cli
    lock inc qword ptr [SSM+M_HALTED]
    jmp ss_dead
ss_verdict:
    lea rdi, [SSM+M_HALTED]
    lea rsi, [rbp-1]
    ss_wait
    jnc short ss_passed
    ss_fail SS_C_HALTS, <qword ptr [rdi]>, rsi, 0, 0
ss_passed:
    ss_value ss_t_race, <qword ptr [r10+A_ROUND]>
    ss_value ss_t_metf, <qword ptr [SSM+M_METF]>
    ss_value ss_t_metw, <qword ptr [SSM+M_METW]>
    call ss_crlf
    ss_say ss_t_pass
ss_dead:
    cli
    hlt
    jmp ss_dead

; Meet the other vCPUs. The arrivals are never reset: barrier number s is
; complete at s times the number of vCPUs, and no vCPU can reach the next one
; before that. No exit. Clobbers RAX, RDX, RDI, RSI, R8.
ss_barrier:
    inc qword ptr [r10+A_STEP]
    mov rsi, [r10+A_STEP]
    imul rsi, rbp
    lea rdi, [SSM+M_ARRIVED]
    lock inc qword ptr [rdi]
    mov r8d, dword ptr [SsTurns]
    add r8d, r8d
    call ss_spin
    jc short ss_barrier_late
    ret
ss_barrier_late:
    xor ecx, ecx                ; the lowest vCPU that is behind
ss_barrier_who:
    mov rax, rcx
    call ss_area
    mov rax, [rax+A_STEP]
    cmp rax, [r10+A_STEP]
    jb short ss_barrier_found
    inc ecx
    cmp ecx, ebp
    jb ss_barrier_who
ss_barrier_found:
    ss_fail SS_C_BARRIER, <qword ptr [rdi]>, rsi, 0, rcx

; In: RDI = address of a quadword, RSI = value, R8D = turns. Waits without an
; exit until it is at least the value. Out: CF = 1 when the bound passed.
; Leaves the caller for good when a failure was recorded. Clobbers R8.
ss_spin:
    cmp [rdi], rsi
    jae short ss_spin_out       ; CF = 0
    cmp qword ptr [SSM+M_FAILED], 0
    jne ss_stopped
    pause
    dec r8d
    jnz ss_spin
    cmp [rdi], rsi
ss_spin_out:
    ret

; In: RAX = a vCPU. Out: RAX = its record. Clobbers RDX.
ss_area:
    shl rax, 12
    lea rdx, [SsStart+SS_OFF_AREA]
    add rax, rdx
    ret

; In: R9 = slot. Out: CF = 1 when its vCPU is not another one. Clobbers RAX.
ss_slot_other:
    mov eax, r9d
    and eax, SS_VCPUS_MAX - 1
    cmp rax, rbp
    cmc
    jc short ss_slot_out
    cmp rax, [r10+A_ME]
    clc
    jne short ss_slot_out
    stc
ss_slot_out:
    ret

; In: R9 = slot. Out: RAX = its vector. Clobbers RDX.
ss_slot_vector:
    mov eax, r9d
    and eax, SS_VCPUS_MAX - 1
    mov edx, r9d
    and edx, SS_VCPUS_MAX
    lea eax, [rax+rdx*2+SS_VEC_BASE]
    ret

; In: R9 = slot of a sender, R13D = case. Waits until as many of its messages
; have arrived as rounds began, or fails the case. Clobbers RAX, RDI, RSI, R8.
ss_receive:
    lea rdi, [r10+r9*8+A_HITS]
    mov rsi, [r10+A_ROUND]
    ss_wait
    jc short ss_receive_lost
    ret
ss_receive_lost:
    call ss_slot_vector
    mov r14, rax
    mov r12, [rdi]
    mov edi, r13d
    mov r13, rsi
    mov r15, [r10+A_ME]
    jmp ss_failed

; In: R9 = slot of the target. Sends the own vector of that lane. Clobbers
; RAX, RDX.
ss_send:
    mov eax, r9d
    and eax, SS_VCPUS_MAX - 1
    shl eax, 24
    mov edx, SS_R_ICRH
    call ss_apic_write
    mov eax, r9d
    and eax, SS_VCPUS_MAX
    lea eax, [rax*2+SS_ICR_FIXED+SS_VEC_BASE]
    add eax, dword ptr [r10+A_ME]
    mov edx, SS_R_ICRL
    call ss_apic_write
    inc qword ptr [r10+A_SENT]
    ret

; In: RBX = xAPIC base, EDX = register, EAX = value: the one form of a store
; the guest uses, which the board decodes. Preserves every register.
ss_apic_write:
    mov dword ptr [rbx+rdx], eax
    ret

; 2 ms of the guest TSC. Exits. Clobbers RAX, RCX, RDX, RDI, R8.
ss_delay:
    call ss_tsc
    lea rdi, [rax+SS_SETTLE]
    mov r8d, SS_SETTLE_MAX
ss_delay_turn:
    mov ecx, 64
ss_delay_pause:
    pause
    dec ecx
    jnz ss_delay_pause
    call ss_tsc
    cmp rax, rdi
    jae short ss_delay_out
    dec r8d
    jnz ss_delay_turn
ss_delay_out:
    ret

; Out: RAX = TSC. Clobbers RDX.
ss_tsc:
    rdtsc
    shl rdx, 32
    or rax, rdx
    ret

; Serialize, so that code another vCPU stored is not run from an older fetch.
; Exits. Clobbers RAX, RCX, RDX.
ss_sync:
    xor eax, eax
    xor ecx, ecx
    cpuid
    mov ebx, SS_APIC
    ret

; Out: RDI = the page of TOUCH's turn R11. Clobbers RAX.
ss_touch_page:
    mov rax, r11
    shl rax, 12
    lea rdi, [SsStart+SS_OFF_TOUCH]
    add rdi, rax
    ret

; Out: ZF = 1 for the vCPU that fills the pages of this round. Clobbers RAX,
; RDX.
ss_race_filler:
    mov rax, [r10+A_ROUND]
    xor edx, edx
    div rbp
    cmp rdx, [r10+A_ME]
    ret

; In: RAX = index, taken modulo 4. Out: RDI = that page of this round's group.
; Clobbers RAX.
ss_race_page:
    and eax, 3
    mov rdi, [r10+A_ROUND]
    lea rax, [rax+rdi*4]
    shl rax, 12
    lea rdi, [SsStart+SS_OFF_RACE]
    add rdi, rax
    ret

; In: ECX = a bit of the round. Out: RDI = the group's first page, or with the
; bit set the vCPU's own. Clobbers RAX.
ss_race_choice:
    xor eax, eax
    test [r10+A_ROUND], rcx
    jz short ss_race_page
    mov rax, [r10+A_ME]
    jmp ss_race_page

; In: RDI = a fresh page. Writes MOV EAX, 5A000000h + page number; RET and
; clears its counts. Clobbers RAX, RDX.
ss_fill:
    mov rax, rdi
    shr rax, 12
    add eax, 5A000000h
    shl rax, 8
    mov al, 0B8h
    mov rdx, 0CCCCC30000000000h
    or rax, rdx
    mov [rdi], rax
    xor eax, eax
    mov [rdi+P_SHARED], rax
ss_n = 0
REPEAT SS_VCPUS_MAX
    mov [rdi+P_OWN+8*ss_n], rax
    ss_n = ss_n + 1
ENDM
    ret

; In: RDI = a filled page. Runs its code and fails unless it was that page's.
; Clobbers RAX, RSI.
ss_call:
    call rdi
    mov rsi, rdi
    shr rsi, 12
    add esi, 5A000000h
    cmp rax, rsi
    je short ss_call_out
    ss_fail SS_C_CODE, rax, rsi, rdi, <qword ptr [r10+A_ME]>
ss_call_out:
    ret

; In: RDI = a filled page. One store of this vCPU. Clobbers RAX.
ss_store:
    mov rax, [r10+A_ME]
    inc qword ptr [rdi+rax*8+P_OWN]
    lock inc qword ptr [rdi+P_SHARED]
    ret

; vCPU 0: open the board's diagnostic session, whose count of exits of all
; vCPUs ss_exits reads. Each prints one HV:WIRE line. Clobbers RAX, RCX, RDX.
ss_wire_open:
    mov qword ptr [SSM+M_SEQ], 1
    mov rcx, SS_WIRE_OPEN
    jmp short ss_wire
; Out: RAX = that count, this reading's exit included.
ss_exits:
    mov rcx, [SSM+M_SEQ]
    inc qword ptr [SSM+M_SEQ]
    shl rcx, 36
    mov rax, SS_WIRE_COUNT
    or rcx, rax
ss_wire:
    push r8
    push r10
    push r11
    mov eax, 1
    mov edx, SS_WIRE_DIAG
    mov r8d, SS_WIRE_V
    mov r10, SS_WIRE_ASK
    mov r11d, SS_WIRE_TAG
    cpuid
    mov ebx, SS_APIC
    mov rcx, SS_WIRE_OK
    cmp r10, rcx
    mov rdx, r10
    pop r11
    pop r10
    pop r8
    jne short ss_wire_refused
    ret
ss_wire_refused:
    ss_fail SS_C_EXITS, rdx, rcx, 0, 0

; vCPU 0: print the sum of the word R12 of all records. Clobbers RAX, RCX,
; RDX, RSI, R13.
ss_sum:
    xor ecx, ecx
    xor r13d, r13d
ss_sum_next:
    mov rax, rcx
    call ss_area
    add r13, [rax+r12]
    inc ecx
    cmp ecx, ebp
    jb ss_sum_next
    mov rax, r13
    jmp ss_hex

; ---- Handlers. Each preserves every register. ----
ss_n = 0
REPEAT 2 * SS_VCPUS_MAX
    ss_irq_entry %ss_n
    ss_n = ss_n + 1
ENDM
ss_irq:                         ; RAX = slot; the interrupted RAX is pushed
    push rbx
    push rdx
    inc qword ptr gs:[rax*8+A_HITS]
    inc qword ptr gs:[A_TAKEN]
    mov ebx, SS_APIC
    ss_apic SS_R_EOI, 0
    pop rdx
    pop rbx
    pop rax
    iretq

; NMI: to vCPU 0 the notice of a failure, everything else is a failure.
ss_nmi:
    cmp qword ptr gs:[A_ME], 0
    jne short ss_nmi_stray
    cmp qword ptr [SSM+M_PRINTING], 0
    jne short ss_nmi_out        ; the line is being written: go on with it
    cmp qword ptr [SSM+M_FAILED], 0
    jne ss_report
ss_nmi_stray:
    ss_fail SS_C_NMI, <qword ptr [rsp]>, 0, 0, <qword ptr gs:[A_ME]>
ss_nmi_out:
    iretq

; The gate of every vector without a case.
ss_trap:
    ss_fail SS_C_TRAP, <qword ptr [rsp]>, <qword ptr [rsp+8]>, 0, <qword ptr gs:[A_ME]>

; In: EDI = case, R12 = got, R13 = want, R14 = place, R15 = vCPU concerned; GS.
; The first failure is recorded; vCPU 0 prints it. Uses no stack before that.
ss_failed:
    cli
    mov ebx, SS_APIC
    lock bts qword ptr [SSM+M_CLAIM], 0
    jc short ss_stopped
    mov [SSM+M_F_CASE], rdi
    mov [SSM+M_F_VCPU], r15
    mov [SSM+M_F_AT], r14
    mov [SSM+M_F_GOT], r12
    mov [SSM+M_F_WANT], r13
    mov rax, gs:[A_ROUND]
    mov [SSM+M_F_ROUND], rax
    mov rax, gs:[A_ME]
    mov [SSM+M_F_BY], rax
    mov qword ptr [SSM+M_FAILED], 1
    test rax, rax
    jz short ss_report
    mov edx, SS_R_ICRH          ; an NMI to APIC ID 0
    xor eax, eax
    mov dword ptr [rbx+rdx], eax
    mov edx, SS_R_ICRL
    mov eax, SS_ICR_NMI
    mov dword ptr [rbx+rdx], eax
    jmp ss_dead
; Another vCPU has recorded a failure, or is about to.
ss_stopped:
    cli
    cmp qword ptr gs:[A_ME], 0
    jne ss_dead
ss_report:
    mov qword ptr [SSM+M_PRINTING], 1
    mov ebx, SS_APIC
    mov r8d, dword ptr [SsTurns]
ss_report_wait:
    cmp qword ptr [SSM+M_FAILED], 0
    jne short ss_report_line
    pause
    dec r8d
    jnz ss_report_wait
ss_report_line:
    ss_say ss_t_head
    mov rax, [SSM+M_PART]
    lea rdi, ss_part_table
    call ss_name
    ss_say ss_t_fail
    mov rax, [SSM+M_F_CASE]
    lea rdi, ss_case_table
    call ss_name
    ss_value ss_t_vcpu, <qword ptr [SSM+M_F_VCPU]>
    ss_value ss_t_at, <qword ptr [SSM+M_F_AT]>
    ss_value ss_t_got, <qword ptr [SSM+M_F_GOT]>
    ss_value ss_t_want, <qword ptr [SSM+M_F_WANT]>
    ss_value ss_t_round, <qword ptr [SSM+M_F_ROUND]>
    ss_value ss_t_by, <qword ptr [SSM+M_F_BY]>
    call ss_crlf
    jmp ss_dead

; In: RAX = entry, RDI = table. Prints the name. Clobbers RAX, RCX, RDX, RSI.
ss_name:
    mov ecx, dword ptr [rdi+rax*8+4]
    mov eax, dword ptr [rdi+rax*8]
    lea rsi, SsStart
    add rsi, rax

; In: RSI = text, ECX = length > 0, DF = 0. Clobbers RAX, RCX, RDX, RSI.
ss_print:
    mov edx, 3F8h
ss_print_next:
    lodsb
    out dx, al
    dec ecx
    jnz ss_print_next
    ret

ss_crlf:                        ; Clobbers RAX, RDX
    mov edx, 3F8h
    mov al, 13
    out dx, al
    mov al, 10
    out dx, al
    ret

; In: RAX = value, printed as 16 hex digits. Clobbers RAX, RCX, RDX, RSI.
ss_hex:
    mov rsi, rax
    mov ecx, 16
    mov edx, 3F8h
ss_hex_next:
    rol rsi, 4
    mov eax, esi
    and eax, 0Fh
    cmp al, 10
    jb short ss_hex_decimal
    add al, 7
ss_hex_decimal:
    add al, 30h
    out dx, al
    dec ecx
    jnz ss_hex_next
    ret
ss_page_2:                      ; the last instruction: text only from here on
    ret

IF (ss_page_1 - SsStart) GE 1000h OR (ss_page_2 - ss_page_1) GE 1000h
    .ERR <SMP STRESS TOUCH GAP: a page of code that SsStart does not fetch from first>
ENDIF

ss_text ss_t_vcpus,    <'SMP:STRESS:VCPUS='>
ss_text ss_t_start,    <'SMP:STRESS:START:PASS', 13, 10>
ss_text ss_t_messages, <'SMP:STRESS:MESSAGES:PASS:SENT='>
ss_text ss_t_taken,    <':TAKEN='>
ss_text ss_t_halts,    <':HALTS='>
ss_text ss_t_touch,    <'SMP:STRESS:TOUCH:PASS:CHECKS='>
ss_text ss_t_extra,    <':EXTRA='>
ss_text ss_t_race,     <'SMP:STRESS:RACE:PASS:ROUNDS='>
ss_text ss_t_metf,     <':METF='>
ss_text ss_t_metw,     <':METW='>
ss_text ss_t_pass,     <'SMP:STRESS:PASS', 13, 10>
ss_text ss_t_head,     <'SMP:STRESS:'>
ss_text ss_t_fail,     <':FAIL:CASE='>
ss_text ss_t_vcpu,     <':VCPU='>
ss_text ss_t_at,       <':AT='>
ss_text ss_t_got,      <':GOT='>
ss_text ss_t_want,     <':WANT='>
ss_text ss_t_round,    <':ROUND='>
ss_text ss_t_by,       <':BY='>
ss_text ss_p_0,        <'START'>
ss_text ss_p_1,        <'MESSAGES'>
ss_text ss_p_2,        <'TOUCH'>
ss_text ss_p_3,        <'RACE'>
    ss_case_list ss_case_string
    ALIGN 4
ss_part_table LABEL DWORD       ; name offset from SsStart and length
ss_n = 0
REPEAT 4
    ss_part_entry %ss_n
    ss_n = ss_n + 1
ENDM
ss_case_table LABEL DWORD
ss_n = 0
REPEAT ss_cases
    ss_case_entry %ss_n
    ss_n = ss_n + 1
ENDM
SsTurns LABEL DWORD             ; the bound of every wait; the replay, which
    dd SS_TURNS                 ; runs far fewer instructions, makes it smaller
SsEnd LABEL BYTE

IF (SsEnd - SsStart) GT SS_BLOB_MAX
    .ERR <SMP STRESS BLOB TOO LARGE: SsStart to SsEnd must end inside the 2 MiB block (SS_BLOB_MAX)>
ENDIF

; Host-side descriptor, not copied into the guest: the IDT gates, as in
; smp_guest.asm.
    ALIGN 4
SsGates LABEL DWORD
    dd 2,               ss_nmi - SsStart
ss_n = 0
REPEAT 2 * SS_VCPUS_MAX
    ss_gate_entry %ss_n
    ss_n = ss_n + 1
ENDM
    dd 0FFFFFFFFh,      ss_trap - SsStart
SsGatesEnd LABEL DWORD
; Host-side too: the bound this file assembled against, for the host test to
; compare with smp_stress.h.
SsBlobMax LABEL DWORD
    dd SS_BLOB_MAX

END
