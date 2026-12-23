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
;             So no two of these are ever outstanding at a target, no merge
;             (AMD APM vol. 2, 24593 Rev. 3.46, section 16.6.3, physical p.
;             1142) is legal, and each lost or doubled message shows in a count.
;             First SS_LONE_ROUNDS rounds with one sender and one lane at a
;             time: each target is in a loop that never exits and gets one
;             message, so only the board's kick can deliver it. Then
;             SS_RUN_ROUNDS rounds in which every vCPU sends to every other
;             one at once and waits in such a loop. Then every vCPU is
;             SS_SLEEP_TURNS times the one that halts while all others
;             send to it: in the odd turns 2 ms after it announced its HLT, so
;             that it sleeps, in the even ones at once, against its HLT. Last,
;             SS_EQUAL_ROUNDS times each vCPU gets a vector of its own kind
;             twice: the second is sent while the handler of the first runs with
;             IF = 1 and has not written EOI. It has to stay requested (section
;             16.6.3, p. 1142), must not interrupt that handler, whose priority
;             is the same (section 16.6.4, p. 1145), and has to arrive once
;             behind the EOI. A third one is never sent: it would be rejected and
;             retried (pp. 1141-1142), so its count is not defined.
;   TOUCH     One vCPU at a time changes the nested table while the others run
;             a loop that never exits. Every vCPU stores into a fresh page,
;             which costs no exit; one vCPU makes the first fetch from it,
;             after which the board has it read+execute; another one stores
;             into it again. That store must exit, which vCPU 0 reads from the
;             board's exit count: without an exit that vCPU still ran on the
;             writable translation from before the change. The board has to
;             flush on every processor after a change that takes a right away
;             (AMD APM vol. 2, 24593 Rev. 3.46, section 15.16.1, physical p.
;             1014), so each pair of changing and storing vCPU has a turn and a
;             fresh page of its own. Then each vCPU once halts while its
;             neighbour makes the first fetch, 2 ms after the vCPU announced its
;             HLT. A message wakes it, and its handler stores into the page before
;             anything else, so without an exit in between. Entering a guest does
;             not flush by itself (section 15.16, p. 1013): that store must exit
;             too. The same once more with every right given is the control: it
;             must take one exit less, or the wake itself would hide a missing
;             flush.
;   RACE      SS_RACE_ROUNDS groups of four neighbouring fresh pages. All
;             vCPUs make the first fetch, then the first store, at the same
;             moment: in the same page or each in its own (bits 0 and 1 of the
;             round), then walk the four pages, each from another one, with a
;             fetch and a store in each. Every fetch must run the page's own
;             code and no store may be lost.
;   EVENTS    Events that the board injects into one vCPU while the others make
;             it leave the guest. The kick is a physical NMI, which can arrive
;             just before the VMRUN that carries the event. An event is one that
;             does not come back by itself when it is lost: the trap of a single
;             step (RFLAGS.TF, AMD APM vol. 2, 24593 Rev. 3.46, physical p.
;             872), or an NMI the vCPU sends to itself. The steps go over CPUID
;             and NOP in turn, because the board injects the trap of both: it
;             completes the CPUID itself, and the trap of the NOP is an exit.
;             The handler of the step compares each return address with the one
;             that is due, and an NMI is waited for before the next is sent.
;             Four phases, in each of which every vCPU once takes the events
;             with RFLAGS.IF = 0: steps, then NMIs, while all others send it one
;             and the same vector, 1 to 256 turns apart; steps, then NMIs, while one
;             other vCPU changes the nested table with fresh pages. That vector
;             merges legally and has to arrive once, when IF is set again.
;             The board counts the entries with an event that a kick ended
;             (stock_event_kicks.h). Without such an entry of both kinds the part
;             has shown nothing, and says so instead of PASS.
;   INIT      vCPU 0 resets each other vCPU three times and starts it again
;             through a second start page: while it runs a loop that never exits
;             and counts its turns, while it is halted, both with IF = 0, and
;             while it is halted with IF = 1. The count has to stand still before
;             the STARTUP is sent. The third time a message wakes the vCPU, which
;             halts again; behind the INIT the same message must not reach its
;             handler, because in the INIT state a local APIC answers only a
;             STARTUP (section 16.5, physical p. 1137). A board that leaves the
;             whole INIT of a halted vCPU to the STARTUP fails there, because the
;             message still arrives. One that resets only the local APIC at the
;             INIT, and the rest at the STARTUP, passes.
;             Whether that message arrives behind the start is not judged:
;             INIT also clears the APIC's software enable bit (Table 16-2, p.
;             1125), without which it accepts no fixed message (p. 1135). The INIT
;             has a physical destination, which names one local APIC (p. 1137):
;             every other vCPU has to answer before the STARTUP. The vCPU has
;             to arrive once, through the new page, with its registers, CR2 and
;             DR6 reset (AMD APM vol. 2, 24593 Rev. 3.46, Table 14-1, physical
;             pp. 965-966). A vector it was sent before the INIT must be gone,
;             because INIT clears the request register (Table 16-2, p. 1125; the
;             SKINIT protocol of p. 1049 describes such interrupts as held). The
;             proof needs no time: that vector has the higher priority, so it
;             would be taken before the new message that the vCPU waits for
;             (section 16.6.4, pp. 1144-1145; TPR is 0 after INIT). It cannot
;             wake the halted vCPU before the INIT, because IF is 0; an INIT
;             does (vol. 3, 24594 Rev. 3.39, HLT, physical p. 1714).
; The first change of the nested table after START is the first fetch of TOUCH,
; by vCPU 0, with every other vCPU in its loop. The images smp-stress-nokick,
; -editlive and -noflush take the board's named stop there: PROCESSOR NO
; ANSWER, NPT EDIT WITH PROCESSOR IN GUEST, ENTRY WITH STALE EPOCH. In the image
; -nearflush only the vCPU behind the changing one flushes, and the board does not
; notice: with three or more vCPUs the second turn of TOUCH ends in
; OLD-TRANSLATION on the replay. In trial 310 that image passed twice. The old
; translation can be gone for another reason: the processor replaces entries on
; its own (AMD APM vol. 2, 24593 Rev. 3.46, section 5.5.3, physical p. 623), and
; other events flush those of all ASIDs (section 15.16.1, p. 1014).
;
; What a pass cannot show: on VMware nested SVM, that a processor was flushed,
; neither for the pairs of TOUCH nor for its sleepers (see -nearflush above; that
; rests on the host tests and the replay). With two vCPUs the pairs show less
; still, because each change has only one other vCPU to reach. That a sleeper of
; TOUCH had reached its HLT when the page changed: it gets 2 ms.
; Nor does it show that two vCPUs were in the same nested page fault
; (the METF and METW fields say only that all were at the access before the
; first was through; the board's HV:NPT:RETRY lines of a debug image show the
; faults that found the page changed already); a kept translation with fewer
; rights, which the board answers with one retry (the EXTRA field counts it);
; whether a kick that ended an entry with an event came before or after the
; event was delivered; of the state an INIT resets, DR0 to DR3, DR7, RDX, which
; the start page overwrites, and a vector in service; what an INIT leaves alone,
; SSE state and most MSRs (section 15.21.8, physical p. 1020; Table 14-1, pp.
; 965-966, has the exceptions, EFER among them); an NMI that arrives in the INIT
; state, which is held until the STARTUP (section 16.5, p. 1137); anything of
; timers, other exceptions, device interrupts or a disk.
;
; Waits. Every wait is bounded by a count of turns and reads no clock, because
; reading it exits and an exit would hide a missing kick. A barrier has twice
; the count of the other waits, so that the vCPU that misses something
; reports before those that wait for it. So a correct board can fail when a
; processor does not run for that long: read a BARRIER or a LOST case on a loaded
; host with that in mind. Where something must not come, the guest looks after a
; fixed time (2 ms, or SS_EQUAL_GAP turns), and what comes later can be missed.
;
; Printing. Only vCPU 0 writes to COM1, and only while the others are in a
; loop without exits or halted, so that no line of the board cuts into its
; own. Another vCPU leaves its failure in the mailbox and sends vCPU 0 an NMI;
; the first failure wins. An NMI without a failure that the vCPU did not send to
; itself is a failure: the board's kicks must not reach the guest.
;
; Entry of vCPU 0 (smp_stress_build; not a callable procedure): 64-bit mode,
;   CPL 0, IF = 0; CR3 maps the first 2 MiB, the two 2 MiB blocks of the guest
;   and the xAPIC page, all identity; GDTR, IDTR and RSP are set.
; Entry of the others (SsApStart, and SsApLate after the INIT of part INIT): from
;   the start page, 64-bit mode, CS = 18h of that page's table, IF = 0, no stack.
; Register use after START: GS and R10 = the vCPU's own record, RBX = xAPIC
;   base, RBP = number of vCPUs. The handlers preserve every register.
; Never returns. Position independent, as smp_guest.asm.
;
; Serial lines, each ended by CR LF (values are 16 upper-case hex digits):
;   SMP:STRESS:VCPUS=<n>
;   SMP:STRESS:START:PASS
;   SMP:STRESS:MESSAGES:PASS:SENT=<messages>:TAKEN=<handler entries>
;       :HALTS=<HLTs that ended>:EQUAL=<arrivals of the vector that is sent
;       again while it is in service: two for each turn>
;   SMP:STRESS:TOUCH:PASS:CHECKS=<stores that had to exit and did>
;       :ASLEEP=<the same of vCPUs that slept across the change>
;       :EXTRA=<exits where every vCPU's rights were there already, the control
;       of the sleepers included>
;   SMP:STRESS:RACE:PASS:ROUNDS=<groups>:METF=<:METW=> of them, those in which
;       every vCPU had reached the first fetch (the first store) before the
;       first one was through
;   SMP:STRESS:EVENTS:PHASE=<0 to 3, in the order above>:TAKEN=<events, each
;       taken once>:KICKED=<entries with an event that a kick ended>:CUT=<of
;       them, those whose delivery was reported as interrupted>
;       four lines; without KICKED and CUT when the board does not count them
;   SMP:STRESS:EVENTS:PASS                   KICKED is not 0 for steps and NMIs
;   SMP:STRESS:EVENTS:SHOWS-NOTHING          it is 0 for one of the two
;   SMP:STRESS:EVENTS:NOT-COUNTED            an image without the `boot` component
;   SMP:STRESS:INIT:PASS:STARTS=<arrivals through the second start page>
;   SMP:STRESS:PASS                          the last line of a pass
;   SMP:STRESS:NO-VERDICT                    the last line when nothing failed and
;       EVENTS did not pass
;   SMP:STRESS:<part>:FAIL:CASE=<case>:VCPU=<the one it concerns>:AT=<vector
;       or page, 0 = none>:GOT=<value>:WANT=<value>:ROUND=<round>
;       :BY=<the vCPU that found it>
; Cases: COUNT (WANT = the most it can use), VCPU-ARRIVES, VCPU-NUMBER,
; RUNNING-LOST (one sender), CROSSED-LOST (all send), HALTED-LOST,
; SLEEPER-READY, MESSAGE-EXTRA, EQUAL-LOST (the second of two equal vectors),
; EQUAL-NESTED (it came before the EOI of the first), BARRIER (VCPU = the lowest
; one that is behind),
; TRAP (a vector without a case; GOT and WANT = the first two words of its
; frame), STRAY-NMI (also one taken twice), EXIT-COUNT (the board refused the
; count), WRITER, OLD-TRANSLATION, OLD-ASLEEP (the same of a vCPU that slept
; across the change), CODE, STORE-LOST, SHARED-LOST, HALTS,
; STEP-LOST and STEP-EXTRA (GOT = the return address of the trap that came,
; WANT = that of the one due), NMI-LOST, INIT-IGNORED (GOT and WANT = the turns
; counted, or with AT the messages taken), OTHER-RESET (VCPU = one that the INIT
; was not for and that does not answer), START-LOST, START-TWICE, START-PAGE (it
; came through the first one),
; OLD-STATE (AT = 0: GOT = all reset registers ORed, C2h: CR2, D6h: DR6),
; OLD-VECTOR.
; Each question to the board's counters also prints one HV:WIRE line of it.

SS_VCPUS_MAX  EQU 8

; Data pages, relative to SsStart (smp_stress.h, SS_P_ and SS_G_BASE).
SS_OFF_GDT    EQU -54000h
SS_OFF_MAIL   EQU -52000h
SS_OFF_AREA   EQU -50000h
SS_OFF_TOUCH  EQU -40000h
SS_OFF_EVENT  EQU 28000h        ; behind the largest blob
SS_OFF_RACE   EQU 1A8000h       ; the second block
SS_AREA_STACK EQU 8000h         ; from a record to the same vCPU's stack page
SSM  TEXTEQU <SsStart+SS_OFF_MAIL>
SS_BLOB_MAX   EQU 28000h
SS_EVENT_PAGES EQU 180h         ; half for the steps, half for the NMIs
SS_GDTR       EQU 100h          ; in the GDT page: the operands of LGDT, LIDT
SS_IDTR       EQU 110h

SS_APIC       EQU 0FEE00000h
SS_SEL_DATA   EQU 10h
SS_SEL_NOBODY EQU 20h
SS_SEL_AREA   EQU 28h
SS_START_RET  EQU 90F0h         ; SF_START_PAGE + SF_TR_RET
SS_LATE_RET   EQU 80F0h         ; SF_LATE_PAGE + SF_TR_RET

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
SS_ICR_RESET  EQU 4500h         ; INIT to one vCPU
SS_ICR_LATE   EQU 4608h         ; STARTUP to one vCPU, vector of SF_LATE_PAGE
SS_VEC_BASE   EQU 50h           ; + sender; the second lane 10h above
SS_VEC_NUDGE  EQU 70h           ; the vector of EVENTS
SS_VEC_EQUAL  EQU 80h           ; the one that is sent again while it is in service
SS_VEC_WAKE   EQU 90h           ; wakes the sleeper of TOUCH
SS_VEC_AWAY   EQU 0A0h          ; INIT: wakes the vCPU before its INIT, not behind it

SS_LONE_ROUNDS EQU 32
SS_RUN_ROUNDS  EQU 256
SS_SLEEP_TURNS EQU 16
SS_EQUAL_ROUNDS EQU 16
SS_EQUAL_GAP  EQU 100h          ; turns in which the second one could interrupt
SS_RACE_ROUNDS EQU 128
SS_EVENT_RUNS EQU 64            ; runs of ss_steps or ss_nmis against messages
SS_EVENT_LONG EQU 4000h         ; at most, against changes of the table
SS_STEP_PAIRS EQU 8             ; CPUID, NOP
SS_NMI_RUN    EQU 8
SS_NUDGES     EQU 40000h        ; messages of one sender in one turn, at most
SS_STILL      EQU 100           ; readings of the count after an INIT, at most
SS_OLD        EQU 5A5A5A5A5A5Ah ; what the registers hold before an INIT
SS_DR6_OLD    EQU 0FFFF4FF0h    ; BS set
SS_DR6_INIT   EQU 0FFFF0FF0h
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
A_AT          EQU 40h           ; EVENTS: the instruction being stepped, or 0
A_STEPS       EQU 48h           ; single-step traps taken
A_NMI_SENT    EQU 50h           ; NMIs to itself
A_NMIS        EQU 58h           ; of them, taken
A_NUDGES      EQU 60h           ; entries of the handler of SS_VEC_NUDGE
A_STARTS      EQU 68h           ; arrivals through the second start page
A_HITS        EQU 80h           ; + 8 * (sender + 8 * lane)
A_EQUAL       EQU 100h          ; entries of the handler of SS_VEC_EQUAL
A_HELD        EQU 108h          ; the round whose first one is in service
A_AGAIN       EQU 110h          ; the round whose second one was sent
A_DUE         EQU 118h          ; the most A_EQUAL may be now
A_PAGE        EQU 120h          ; TOUCH: the page of the sleeper's turn
A_WOKEN       EQU 128h          ; the round whose message has woken it
A_AWAY        EQU 130h          ; entries of the handler of SS_VEC_AWAY
A_ANSWER      EQU 138h          ; the last round in which it answered, see ss_answer

;; The mailbox. Words that several vCPUs write have a cache line of their own.
M_ARRIVED     EQU 0             ; arrivals at all barriers so far
M_HERE        EQU 40h           ; vCPUs that arrived from the start page
M_IDS         EQU 48h           ; bit = number of a vCPU that is here
M_COUNT       EQU 50h           ; number of vCPUs
M_PART        EQU 58h           ; the part that runs: 0 to 5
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
M_ENOUGH      EQU 340h          ; EVENTS: the last turn whose one side is through
M_COUNTED     EQU 380h          ; the board counts entries with an event
M_SHOWN       EQU 388h          ; EVENTS passed
M_ROWS        EQU 400h          ; the totals before EVENTS and after each phase
R_STEPS       EQU 0             ; a row of 20h bytes
R_NMIS        EQU 8
R_KICKED      EQU 10h
R_CUT         EQU 18h
M_TURNS       EQU 500h          ; INIT: turns of the loop that never exits
M_READY       EQU 540h          ; the round whose vCPU waits for its INIT
M_BACK        EQU 580h          ; the round whose vCPU has been started again
M_STARTS      EQU 5C0h          ; the A_STARTS it has to find
M_SLEEPS      EQU 600h          ; TOUCH: the round whose sleeper halts next
M_ASKED       EQU 640h          ; INIT: the round in which the others have to answer
M_FREE        EQU 680h          ; the round whose exits have been read

;; A fresh page: code at 0, then
P_SHARED      EQU 100h          ; stores of all vCPUs
P_OWN         EQU 140h          ; + 8 * vCPU: its own stores

;; The diagnostic wire of the board (stock_hypercall.h).
SS_WIRE_ASK   EQU 4856523353454E54h
SS_WIRE_OK    EQU 4856523341435054h
SS_WIRE_TAG   EQU 5353h
SS_WIRE_OPEN  EQU 3000000000000000h     ; slot 12
SS_WIRE_COUNT EQU 8000000000000000h     ; slot 32
SS_WIRE_KICKS EQU 8C00000000000000h     ; slot 35, + 1 kicked, + 2 cut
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
    op EQUAL,   <'EQUAL-LOST'>
    op NESTED,  <'EQUAL-NESTED'>
    op BARRIER, <'BARRIER'>
    op TRAP,    <'TRAP'>
    op NMI,     <'STRAY-NMI'>
    op EXITS,   <'EXIT-COUNT'>
    op WRITER,  <'WRITER'>
    op OLD,     <'OLD-TRANSLATION'>
    op DOZED,   <'OLD-ASLEEP'>
    op CODE,    <'CODE'>
    op STORE,   <'STORE-LOST'>
    op SHARED,  <'SHARED-LOST'>
    op HALTS,   <'HALTS'>
    op STEP,    <'STEP-LOST'>
    op STEP2,   <'STEP-EXTRA'>
    op OWNNMI,  <'NMI-LOST'>
    op IGNORED, <'INIT-IGNORED'>
    op OTHER,   <'OTHER-RESET'>
    op NOSTART, <'START-LOST'>
    op AGAIN,   <'START-TWICE'>
    op PAGE_,   <'START-PAGE'>
    op STATE,   <'OLD-STATE'>
    op OLDVEC,  <'OLD-VECTOR'>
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
PUBLIC SsStart, SsEnd, SsApStart, SsApLate, SsGates, SsGatesEnd, SsBlobMax, SsTurns

SsStart LABEL QWORD             ; typed: a data word at SsStart+SS_OFF_ is a
    cld                         ; quadword unless an operand says otherwise
    mov eax, SS_SEL_AREA
    mov gs, eax
    lea r10, [SsStart+SS_OFF_AREA]
    ; one fetch from every page of this code, so that no later one changes
    ; the nested table
    call ss_page_1
    call ss_page_2
    call ss_page_3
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
    mov eax, SS_START_RET       ; the board admits both start pages for execution
    call rax                    ; here: the others fetch from them in real mode
    mov eax, SS_LATE_RET
    call rax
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

; After an INIT. The start page has changed only RAX, RCX and RDX of the
; registers that INIT clears: keep the others as R14, CR2 as R13, DR6 as R12.
SsApLate LABEL BYTE
    or rbx, rbp
    or rbx, rsp
    or rbx, rsi
    or rbx, rdi
    or rbx, r8
    or rbx, r9
    or rbx, r10
    or rbx, r11
    or rbx, r12
    or rbx, r13
    or r14, rbx
    or r14, r15
    mov r13, cr2
    mov r12, dr6
    mov r11d, 1
    jmp short ss_arrive
SsApStart LABEL BYTE
    xor r11d, r11d
ss_arrive:                      ; R11 = 1: again, after an INIT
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
    jae ss_number_bad
    lea eax, [r15*8+SS_SEL_AREA]
    mov gs, eax
    mov r10, r15                ; ss_area without a stack
    shl r10, 12
    lea rax, [SsStart+SS_OFF_AREA]
    add r10, rax
    lea rsp, [r10+SS_AREA_STACK+1000h]
    test r11d, r11d
    jnz ss_init_arrived
    lock bts qword ptr [SSM+M_IDS], r15
    jc short ss_number_bad
    mov [r10+A_ME], r15
    ss_apic SS_R_SVR, SS_SVR_ON
    lock inc qword ptr [SSM+M_HERE]
    jmp ss_messages
ss_number_bad:                  ; no stack and no record of its own
    mov eax, SS_SEL_NOBODY
    mov gs, eax
    mov qword ptr gs:[A_ME], 0FFh
    cmp qword ptr [SSM+M_PART], 5
    je short ss_page_bad
    ss_fail SS_C_NUMBER, r15, rbp, 0, r15
ss_page_bad:                    ; nobody is started through that page any more
    ss_fail SS_C_PAGE_, r15, rbp, 0, r15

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

    ; ---- MESSAGES, two equal ones: R11 is the target ----
    mov qword ptr [r10+A_ROUND], 0
ss_equal_round:
    inc qword ptr [r10+A_ROUND]
    xor r11d, r11d
ss_equal_turn:
    cmp r11, [r10+A_ME]
    je ss_equal_take
    call ss_barrier
    mov rax, [r10+A_ROUND]      ; the sender is another one in each round
    xor edx, edx
    lea rcx, [rbp-1]
    div rcx
    lea rax, [r11+rdx+1]
    cmp rax, rbp
    jb short ss_equal_sender
    sub rax, rbp
ss_equal_sender:
    cmp rax, [r10+A_ME]
    jne ss_equal_done
    mov eax, r11d
    shl eax, 24
    mov edx, SS_R_ICRH
    call ss_apic_write
    ss_apic SS_R_ICRL, SS_ICR_FIXED + SS_VEC_EQUAL
    mov rax, r11
    call ss_area
    mov r9, rax
    lea rdi, [r9+A_HELD]        ; the first one is in service
    mov rsi, [r10+A_ROUND]
    ss_wait
    jc ss_equal_done            ; the target reports it
    ss_apic SS_R_ICRL, SS_ICR_FIXED + SS_VEC_EQUAL
    mov [r9+A_AGAIN], rsi
    jmp short ss_equal_done
ss_equal_take:
    mov rax, [r10+A_ROUND]
    add rax, rax
    mov [r10+A_DUE], rax
    call ss_barrier
    lea rdi, [r10+A_EQUAL]
    mov rsi, [r10+A_DUE]
    ss_wait
    jnc short ss_equal_done
    test byte ptr [rdi], 1
    jnz short ss_equal_second
    ss_fail SS_C_LOST, <qword ptr [rdi]>, rsi, SS_VEC_EQUAL, r11
ss_equal_second:
    ss_fail SS_C_EQUAL, <qword ptr [rdi]>, rsi, SS_VEC_EQUAL, r11
ss_equal_done:
    inc r11d
    cmp r11d, ebp
    jb ss_equal_turn
    cmp qword ptr [r10+A_ROUND], SS_EQUAL_ROUNDS
    jb ss_equal_round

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
    ss_say ss_t_equal
    mov r12d, A_EQUAL
    call ss_sum
    call ss_crlf
    mov qword ptr [SSM+M_PART], 2
    call ss_wire_open

    ; ---- TOUCH: R11 is the vCPU that makes the first fetch, R9 the one whose
    ; store must exit: from the one behind R11 round to the one before it ----
ss_touch:
    mov qword ptr [r10+A_ROUND], 0
    xor r11d, r11d
ss_touch_changer:
    mov r9, r11
ss_touch_next:
    inc r9d
    cmp r9, rbp
    jb short ss_touch_pair
    xor r9d, r9d
ss_touch_pair:
    cmp r9, r11
    je ss_touch_changed
    inc qword ptr [r10+A_ROUND]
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
    ; the store that must exit
    cmp qword ptr [r10+A_ME], 0
    je short ss_touch_count
    cmp r9, [r10+A_ME]
    jne ss_touch_stored
    lea rdi, [SSM+M_GO]
    mov rsi, [r10+A_ROUND]
    ss_wait
    jc ss_writer_late
    call ss_touch_page
    lock inc qword ptr [rdi+P_SHARED]
    mov [SSM+M_WROTE], rsi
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
    mov rsi, [r10+A_ROUND]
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
    jmp ss_touch_next
ss_touch_changed:
    inc r11d
    cmp r11d, ebp
    jb ss_touch_changer

    ; ---- TOUCH, one halted: R9 is the sleeper, R11 the vCPU behind it, which
    ; changes the table, wakes the sleeper and reads the count. The page is the
    ; one of the pair of R9 with itself. R12 = 1: the control, the same again
    ; without a change ----
    xor r9d, r9d
ss_doze_next:
    xor r12d, r12d
ss_doze_pass:
    inc qword ptr [r10+A_ROUND]
    imul eax, r9d, SS_VCPUS_MAX + 1
    shl rax, 12
    lea rdi, [SsStart+SS_OFF_TOUCH]
    add rdi, rax
    mov [r10+A_PAGE], rdi
    lea r11, [r9+1]
    cmp r11, rbp
    jb short ss_doze_changer
    xor r11d, r11d
ss_doze_changer:
    mov rax, [r10+A_ME]
    or rax, r12
    jnz short ss_doze_filled
    call ss_fill
ss_doze_filled:
    call ss_barrier
    call ss_sync
    mov rdi, [r10+A_PAGE]
    lock inc qword ptr [rdi+P_SHARED]
    call ss_barrier
    cmp r9, [r10+A_ME]
    je ss_doze_sleep
    cmp r11, [r10+A_ME]
    je short ss_doze_change
    lea rdi, [SSM+M_GO]         ; neither of the two: back in the guest behind
    call ss_answer              ; the change, so its exit for that is counted
    jmp ss_doze_done
ss_doze_change:
    lea rdi, [SSM+M_SLEEPS]
    mov rsi, [r10+A_ROUND]
    ss_wait
    jnc short ss_doze_asleep
    ss_fail SS_C_READY, <qword ptr [rdi]>, rsi, 0, r9
ss_doze_asleep:
    call ss_delay               ; time to reach the HLT
    mov rdi, [r10+A_PAGE]
    call ss_call
    mov rsi, [r10+A_ROUND]
    mov [SSM+M_GO], rsi
    mov r15, r9
    mov r13d, SS_C_BARRIER
    call ss_answered            ; a later exit of theirs would hide a missing one
    call ss_exits
    mov [SSM+M_EXITS], rax
    mov eax, r9d
    shl eax, 24
    mov edx, SS_R_ICRH
    call ss_apic_write
    ss_apic SS_R_ICRL, SS_ICR_FIXED + SS_VEC_WAKE
    lea rdi, [SSM+M_WROTE]
    mov rsi, [r10+A_ROUND]
    ss_wait
    jnc short ss_doze_counted
    ss_fail SS_C_HALTED, <qword ptr [rdi]>, rsi, SS_VEC_WAKE, r9
ss_doze_counted:
    call ss_exits               ; this reading, two for the message, the store
    mov [SSM+M_FREE], rsi
    sub rax, [SSM+M_EXITS]
    test r12d, r12d
    jnz short ss_doze_control
    cmp rax, 4
    jae short ss_doze_done
    ss_fail SS_C_DOZED, rax, 4, <qword ptr [r10+A_PAGE]>, r9
ss_doze_control:
    sub rax, 3
    add [SSM+M_EXTRA], rax
    jmp short ss_doze_done
ss_doze_sleep:
    cli
    mov rax, [r10+A_ROUND]
    mov [SSM+M_SLEEPS], rax
ss_doze_again:
    cli
    mov rax, [r10+A_ROUND]
    cmp [r10+A_WOKEN], rax
    jae short ss_doze_up
    cmp qword ptr [SSM+M_FAILED], 0
    jne ss_stopped
    sti                         ; its shadow covers the HLT
    hlt
    jmp ss_doze_again
ss_doze_up:
    sti
ss_doze_done:
    call ss_barrier
    cmp qword ptr [r10+A_ME], 0
    jne short ss_doze_stored
    mov rdi, [r10+A_PAGE]
    lea rax, [rbp+1]
    lea rsi, [r12+1]
    imul rsi, rax
    cmp [rdi+P_SHARED], rsi
    je short ss_doze_stored
    ss_fail SS_C_SHARED, <qword ptr [rdi+P_SHARED]>, rsi, rdi, r9
ss_doze_stored:
    call ss_barrier
    inc r12d
    cmp r12d, 2
    jb ss_doze_pass
    inc r9d
    cmp r9d, ebp
    jb ss_doze_next
    cmp qword ptr [r10+A_ME], 0
    jne ss_race
    mov r9, [r10+A_ROUND]       ; the turns without these
    sub r9, rbp
    sub r9, rbp
    ss_value ss_t_touch, r9
    ss_value ss_t_asleep, rbp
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

    ; ---- EVENTS: R12 is the phase (bit 0: NMIs, not steps; bit 1: against
    ; changes of the table, not messages), R11 the vCPU that takes the events ----
    cmp qword ptr [r10+A_ME], 0
    jne short ss_events
    ss_value ss_t_race, <qword ptr [r10+A_ROUND]>
    ss_value ss_t_metf, <qword ptr [SSM+M_METF]>
    ss_value ss_t_metw, <qword ptr [SSM+M_METW]>
    call ss_crlf
    mov qword ptr [SSM+M_PART], 4
    mov qword ptr [SSM+M_COUNTED], 1
    xor r9d, r9d
    call ss_events_book
ss_events:
    mov qword ptr [r10+A_ROUND], 0
    xor r12d, r12d
ss_events_phase:
    xor r11d, r11d
ss_events_turn:
    inc qword ptr [r10+A_ROUND]
    cmp r11, [r10+A_ME]
    je ss_events_take
    call ss_barrier
    test r12d, 2
    jnz ss_events_change
    ; one of the senders, until the other side has had its events
    mov eax, r11d
    shl eax, 24
    mov edx, SS_R_ICRH
    call ss_apic_write
    mov r9d, SS_NUDGES
ss_events_nudge:
    ss_apic SS_R_ICRL, SS_ICR_FIXED + SS_VEC_NUDGE
    call ss_gap
    cmp qword ptr [SSM+M_FAILED], 0
    jne ss_stopped
    mov rax, [r10+A_ROUND]
    cmp [SSM+M_ENOUGH], rax
    jae ss_events_turned
    dec r9d
    jnz ss_events_nudge
    jmp ss_events_turned
    ; the vCPU behind the one with the events: two changes for each page
ss_events_change:
    lea rax, [r11+1]
    cmp rax, rbp
    jb short ss_events_changer
    xor eax, eax
ss_events_changer:
    cmp rax, [r10+A_ME]
    jne ss_events_turned
    mov eax, SS_EVENT_PAGES / 2
    xor edx, edx
    div ebp                     ; this turn's share of the pages: R9 up to R14
    mov r9d, r11d
    imul r9d, eax
    test r12d, 1
    jz short ss_events_share
    add r9d, SS_EVENT_PAGES / 2
ss_events_share:
    lea r14d, [r9+rax]
ss_events_page:
    mov rax, r9
    shl rax, 12
    lea rdi, [SsStart+SS_OFF_EVENT]
    add rdi, rax
    call ss_fill
    call ss_call
    call ss_gap
    call ss_store
    call ss_gap
    inc r9d
    cmp r9d, r14d
    jb ss_events_page
    mov rax, [r10+A_ROUND]
    mov [SSM+M_ENOUGH], rax
    jmp ss_events_turned
    ; the vCPU with the events
ss_events_take:
    cli
    call ss_barrier
    mov r13d, SS_EVENT_RUNS
    test r12d, 2
    jz short ss_events_run
    mov r13d, SS_EVENT_LONG
ss_events_run:
    test r12d, 1
    jnz short ss_events_nmis
    call ss_steps
    jmp short ss_events_ran
ss_events_nmis:
    call ss_nmis
ss_events_ran:
    call ss_sync                ; its exit ends the entry with the last event, or a
                                ; kick during the wait below would count for it
    mov rax, [r10+A_ROUND]      ; only the changer sets it before the end
    cmp [SSM+M_ENOUGH], rax
    jae short ss_events_turned
    dec r13d
    jnz ss_events_run
    test r12d, 2
    jnz short ss_events_turned
    mov [SSM+M_ENOUGH], rax
ss_events_turned:
    call ss_barrier             ; no message and no change any more
    cmp r11, [r10+A_ME]
    jne short ss_events_quiet
    sti
    test r12d, 2
    jnz short ss_events_quiet
    lea rdi, [r10+A_NUDGES]     ; each sender sent one at least: they are one now
    lea esi, [r12+1]
    ss_wait
    jnc short ss_events_quiet
    ss_fail SS_C_LOST, <qword ptr [rdi]>, rsi, SS_VEC_NUDGE, <qword ptr [r10+A_ME]>
ss_events_quiet:
    inc r11d
    cmp r11d, ebp
    jb ss_events_turn
    call ss_barrier
    cmp qword ptr [r10+A_ME], 0
    jne short ss_events_booked
    lea r9d, [r12+1]
    call ss_events_book
ss_events_booked:
    inc r12d
    cmp r12d, 4
    jb ss_events_phase
    cmp qword ptr [r10+A_NUDGES], 2
    je short ss_events_exact
    ss_fail SS_C_EXTRA, <qword ptr [r10+A_NUDGES]>, 2, SS_VEC_NUDGE, <qword ptr [r10+A_ME]>
ss_events_exact:
    call ss_barrier
    cmp qword ptr [r10+A_ME], 0
    jne short ss_events_done
    call ss_events_lines
ss_events_done:
    call ss_barrier

    ; ---- INIT: R12 is the phase (0: the vCPU runs, 1: it is halted, 2: it is
    ; halted with IF = 1), R11 the vCPU that is reset ----
    cmp qword ptr [r10+A_ME], 0
    jne short ss_init
    mov qword ptr [SSM+M_PART], 5
ss_init:
    mov qword ptr [r10+A_ROUND], 0
    mov qword ptr [r10+A_ANSWER], 0
    xor r12d, r12d
ss_init_phase:
    mov r11d, 1
ss_init_turn:
    inc qword ptr [r10+A_ROUND]
    call ss_barrier
    cmp r11, [r10+A_ME]
    je ss_init_victim
    cmp qword ptr [r10+A_ME], 0
    jne ss_init_other
    lea rdi, [SSM+M_READY]
    mov rsi, [r10+A_ROUND]
    ss_wait
    jc short ss_init_not_ready
    test r12d, r12d
    jnz short ss_init_ready
    lea rdi, [SSM+M_TURNS]      ; it counts
    mov rsi, [rdi]
    inc rsi
    ss_wait
    jnc short ss_init_ready
ss_init_not_ready:
    ss_fail SS_C_READY, <qword ptr [rdi]>, rsi, 0, r11
ss_init_ready:
    call ss_delay               ; phases 1 and 2: time to reach the HLT
    mov eax, r11d
    shl eax, 24
    mov edx, SS_R_ICRH
    call ss_apic_write
    cmp r12d, 2
    je short ss_init_wake
    ss_apic SS_R_ICRL, SS_ICR_FIXED + SS_VEC_NUDGE
    jmp short ss_init_sent
ss_init_wake:                   ; the control: this message does wake it
    ss_apic SS_R_ICRL, SS_ICR_FIXED + SS_VEC_AWAY
    mov rax, r11
    call ss_area
    lea rdi, [rax+A_AWAY]
    mov esi, 1
    ss_wait
    jnc short ss_init_sent
    ss_fail SS_C_HALTED, <qword ptr [rdi]>, rsi, SS_VEC_AWAY, r11
ss_init_sent:
    call ss_delay               ; the request reaches its request register, or
    ss_apic SS_R_ICRL, SS_ICR_RESET ; the vCPU its HLT again
    mov r9d, SS_STILL           ; a late INIT is no failure, a missing one is
ss_init_still:
    mov r14, [SSM+M_TURNS]
    call ss_delay
    cmp r14, [SSM+M_TURNS]
    je short ss_init_stands
    dec r9d
    jnz ss_init_still
    ss_fail SS_C_IGNORED, <qword ptr [SSM+M_TURNS]>, r14, 0, r11
ss_init_stands:
    mov rax, [r10+A_ROUND]
    mov [SSM+M_ASKED], rax
    mov r15, r11
    mov r13d, SS_C_OTHER
    call ss_answered
    cmp r12d, 2
    jne short ss_init_start
    ss_apic SS_R_ICRL, SS_ICR_FIXED + SS_VEC_AWAY   ; ICR high still names it
    call ss_delay
    mov rax, r11
    call ss_area
    cmp qword ptr [rax+A_AWAY], 1
    je short ss_init_start
    ss_fail SS_C_IGNORED, <qword ptr [rax+A_AWAY]>, 1, SS_VEC_AWAY, r11
ss_init_start:
    lea rax, [r12+1]
    mov [SSM+M_STARTS], rax
    ss_apic SS_R_ICRL, SS_ICR_LATE
    lea rdi, [SSM+M_BACK]
    mov rsi, [r10+A_ROUND]
    ss_wait
    jnc short ss_init_back
    ss_fail SS_C_NOSTART, <qword ptr [rdi]>, rsi, 0, r11
ss_init_back:
    mov r9, r11
    call ss_send
    jmp ss_init_met
ss_init_other:
    lea rdi, [SSM+M_ASKED]
    call ss_answer
    jmp ss_init_met
    ; the vCPU that is reset: nothing here comes back
ss_init_victim:
    cli
    mov eax, SS_DR6_OLD
    mov dr6, rax
    mov rax, [r10+A_ROUND]
    mov [SSM+M_READY], rax
    cmp r12d, 1
    mov rax, SS_OLD             ; no MOV changes the flags
    mov cr2, rax
    mov rbx, rax
    mov rbp, rax
    ja short ss_init_stack      ; phase 2 needs its stack; that RSP is not 0 either
    mov rsp, rax
ss_init_stack:
    mov rsi, rax
    mov rdi, rax
    mov r8, rax
    mov r9, rax
    mov r10, rax
    mov r11, rax
    mov r12, rax
    mov r13, rax
    mov r14, rax
    mov r15, rax
    je ss_dead
    ja short ss_init_enabled
ss_init_loop:
    inc qword ptr [SSM+M_TURNS]
    pause
    cmp qword ptr [SSM+M_FAILED], 0
    je ss_init_loop
    jmp ss_dead                 ; its INIT was ignored: halt like the others
ss_init_enabled:
    sti
ss_init_sleep:
    hlt
    jmp ss_init_sleep
    ; it is back: GS, R10, RSP, RBX and RBP are set, its record is as it was
ss_init_arrived:
    inc qword ptr [r10+A_STARTS]
    mov rax, [r10+A_STARTS]
    cmp rax, [SSM+M_STARTS]
    je short ss_init_once
    ss_fail SS_C_AGAIN, rax, <qword ptr [SSM+M_STARTS]>, 0, r15
ss_init_once:
    test r14, r14
    jz short ss_init_cr2
    ss_fail SS_C_STATE, r14, 0, 0, r15
ss_init_cr2:
    test r13, r13
    jz short ss_init_dr6
    ss_fail SS_C_STATE, r13, 0, 0C2h, r15
ss_init_dr6:
    mov eax, SS_DR6_INIT
    cmp r12, rax
    je short ss_init_reset
    ss_fail SS_C_STATE, r12, rax, 0D6h, r15
ss_init_reset:
    ss_apic SS_R_SVR, SS_SVR_ON
    mov r11, r15                ; the turn's registers again
    mov r12, [r10+A_STARTS]
    dec r12
    sti
    mov rax, [r10+A_ROUND]
    mov [SSM+M_BACK], rax
    lea rdi, [r10+A_HITS]       ; one more of vCPU 0 in the first lane
    lea rsi, [r12+SS_LONE_ROUNDS+SS_RUN_ROUNDS+SS_SLEEP_TURNS+1]
    ss_wait
    jnc short ss_init_told
    ss_fail SS_C_LOST, <qword ptr [rdi]>, rsi, SS_VEC_BASE, <qword ptr [r10+A_ME]>
ss_init_told:
    cmp qword ptr [r10+A_NUDGES], 2     ; as after EVENTS
    je short ss_init_met
    ss_fail SS_C_OLDVEC, <qword ptr [r10+A_NUDGES]>, 2, SS_VEC_NUDGE, <qword ptr [r10+A_ME]>
ss_init_met:
    call ss_barrier
    inc r11d
    cmp r11d, ebp
    jb ss_init_turn
    inc r12d
    cmp r12d, 3
    jb ss_init_phase
    cmp qword ptr [r10+A_ME], 0
    jne short ss_init_done
    ss_say ss_t_init
    mov r12d, A_STARTS
    call ss_sum
    call ss_crlf
ss_init_done:
    call ss_barrier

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
    cmp qword ptr [SSM+M_SHOWN], 0
    je short ss_no_verdict
    ss_say ss_t_pass
    jmp short ss_dead
ss_no_verdict:
    ss_say ss_t_noverdict
ss_dead:
    cli
    hlt
    jmp ss_dead

ss_page_2:                      ; see SsStart
    ret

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

; A vCPU without a task in this turn: waits, as long as at a barrier and without
; an exit, until the word at RDI reaches its round, and answers. Clobbers RSI, R8.
ss_answer:
    mov rsi, [r10+A_ROUND]
    mov r8d, dword ptr [SsTurns]
    add r8d, r8d
    call ss_spin
    jc short ss_answer_out      ; whoever waits for the answer reports it
    mov [r10+A_ANSWER], rsi
ss_answer_out:
    ret

; Waits for the answer of every vCPU but this one and R15, or fails the case
; R13D for the first that has not answered. Clobbers RAX, RDX, RDI, RSI, R8, R14.
ss_answered:
    xor r14d, r14d
ss_answered_next:
    cmp r14, r15
    je short ss_answered_skip
    cmp r14, [r10+A_ME]
    je short ss_answered_skip
    mov rax, r14
    call ss_area
    lea rdi, [rax+A_ANSWER]
    mov rsi, [r10+A_ROUND]
    ss_wait
    jc short ss_answered_late
ss_answered_skip:
    inc r14d
    cmp r14d, ebp
    jb ss_answered_next
    ret
ss_answered_late:
    mov r12, [rdi]
    mov edi, r13d
    mov r13, rsi
    mov r15, r14
    xor r14d, r14d
    jmp ss_failed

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

; Out: RDI = the page of TOUCH for the changing vCPU R11 and the storing one R9.
; Clobbers RAX.
ss_touch_page:
    lea rax, [r9+r11*SS_VCPUS_MAX]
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

; One run of single steps, 2 * SS_STEP_PAIRS traps. IF = 0. CPUID's leaf is the
; EAX of the one before, from 0: the board answers 0, 6 and 4 in turn. Clobbers
; RAX, RCX, RDX.
ss_steps:
    lea rax, ss_stepped
    mov [r10+A_AT], rax
    xor eax, eax
    pushfq
    or dword ptr [rsp], 100h
    popfq                       ; TF: the first trap follows the next instruction
ss_stepped:
REPEAT SS_STEP_PAIRS
    cpuid
    nop
ENDM
ss_stepped_end:                 ; the trap that returns here has cleared TF
    pushfq                      ; unless it was lost. Then TF ends here, while
    and dword ptr [rsp], NOT 100h ; A_AT still names the step that is due: each
    popfq                       ; trap up to that of the POPFQ is STEP-LOST
    mov ebx, SS_APIC
    lea rcx, ss_stepped_end
    mov rax, [r10+A_AT]
    mov qword ptr [r10+A_AT], 0
    cmp rax, rcx
    jne short ss_steps_short
    ret
ss_steps_short:
    ss_fail SS_C_STEP, rcx, rax, 0, <qword ptr [r10+A_ME]>

; SS_NMI_RUN NMIs to itself, one at a time, with its own APIC ID as physical
; destination. Clobbers RAX, RDX, RDI, RSI, R8, R9.
ss_nmis:
    mov eax, dword ptr [r10+A_ME]
    shl eax, 24
    mov edx, SS_R_ICRH
    call ss_apic_write
    mov r9d, SS_NMI_RUN
ss_nmis_next:
    inc qword ptr [r10+A_NMI_SENT]
    ss_apic SS_R_ICRL, SS_ICR_NMI
    lea rdi, [r10+A_NMIS]
    mov rsi, [r10+A_NMI_SENT]
    ss_wait
    jc short ss_nmis_lost
    dec r9d
    jnz ss_nmis_next
    ret
ss_nmis_lost:
    ss_fail SS_C_OWNNMI, <qword ptr [rdi]>, rsi, 2, <qword ptr [r10+A_ME]>

; 1 to 256 turns, another number for the next R9. No exit. Clobbers RCX.
ss_gap:
    imul ecx, r9d, 37
    and ecx, 0FFh
    inc ecx
ss_gap_turn:
    pause
    dec ecx
    jnz ss_gap_turn
    ret

; vCPU 0, the others at a barrier: write row R9 of M_ROWS, the totals so far.
; Clobbers RAX, RCX, RDX, RDI, R9, R13.
ss_events_book:
    shl r9d, 5
    lea rdi, [SSM+M_ROWS]
    add rdi, r9
    push r12
    mov r12d, A_STEPS
    call ss_total
    mov [rdi+R_STEPS], rax
    mov r12d, A_NMIS
    call ss_total
    mov [rdi+R_NMIS], rax
    pop r12
    cmp qword ptr [SSM+M_COUNTED], 0
    je short ss_events_uncounted
    mov rax, SS_WIRE_KICKS + 1
    call ss_kicks
    jc short ss_events_uncounted
    mov [rdi+R_KICKED], rax
    mov rax, SS_WIRE_KICKS + 2
    call ss_kicks
    jc short ss_events_uncounted
    mov [rdi+R_CUT], rax
    ret
ss_events_uncounted:
    mov qword ptr [SSM+M_COUNTED], 0
    ret

; vCPU 0, the others at a barrier: print the four phases and the verdict of
; EVENTS. Clobbers RAX, RCX, RDX, RSI, RDI, R9, R12, R13.
ss_events_lines:
    lea rdi, [SSM+M_ROWS]
    xor r9d, r9d
    xor r12d, r12d              ; kicked entries of the steps
    xor r13d, r13d              ; and of the NMIs
ss_events_line:
    ss_value ss_t_phase, r9
    ss_say ss_t_taken
    mov eax, r9d
    and eax, 1                  ; R_STEPS or R_NMIS
    mov rcx, [rdi+rax*8+20h]
    sub rcx, [rdi+rax*8]
    mov rax, rcx
    call ss_hex
    cmp qword ptr [SSM+M_COUNTED], 0
    je short ss_events_line_end
    ss_say ss_t_kicked
    mov rax, [rdi+R_KICKED+20h]
    sub rax, [rdi+R_KICKED]
    test r9d, 1
    jnz short ss_events_line_nmi
    add r12, rax
    jmp short ss_events_line_kicked
ss_events_line_nmi:
    add r13, rax
ss_events_line_kicked:
    call ss_hex
    ss_say ss_t_cut
    mov rax, [rdi+R_CUT+20h]
    sub rax, [rdi+R_CUT]
    call ss_hex
ss_events_line_end:
    call ss_crlf
    add rdi, 20h
    inc r9d
    cmp r9d, 4
    jb ss_events_line
    cmp qword ptr [SSM+M_COUNTED], 0
    je short ss_events_not_counted
    test r12, r12
    jz short ss_events_nothing
    test r13, r13
    jz short ss_events_nothing
    mov qword ptr [SSM+M_SHOWN], 1
    ss_say ss_t_events
    ret
ss_events_nothing:
    ss_say ss_t_nothing
    ret
ss_events_not_counted:
    ss_say ss_t_uncounted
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
    call ss_wire_ask
    jne short ss_wire_refused
    ret
ss_wire_refused:
    mov rcx, SS_WIRE_OK
    ss_fail SS_C_EXITS, rdx, rcx, 0, 0
; In: RAX = SS_WIRE_KICKS + a count. Out: RAX = it, or CF = 1 when the board
; refuses, which leaves the sequence number as it is. Clobbers RCX, RDX.
ss_kicks:
    mov rcx, [SSM+M_SEQ]
    shl rcx, 36
    or rcx, rax
    call ss_wire_ask
    jne short ss_kicks_refused
    inc qword ptr [SSM+M_SEQ]
    clc
    ret
ss_kicks_refused:
    stc
    ret
; In: RCX = a request. Out: ZF = 1 when it was accepted, RAX = the reply, RDX =
; the answer. Clobbers RCX.
ss_wire_ask:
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
    ret

; vCPU 0: print the sum of the word R12 of all records. Clobbers RAX, RCX,
; RDX, RSI, R13.
ss_sum:
    call ss_total
    jmp ss_hex
; Out: RAX = that sum. Clobbers RCX, RDX, R13.
ss_total:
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
    ret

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
ss_irq_end:
    mov ebx, SS_APIC
    ss_apic SS_R_EOI, 0
    pop rdx
    pop rbx
    pop rax
    iretq

; The vector of EVENTS.
ss_nudge:
    push rax
    push rbx
    push rdx
    inc qword ptr gs:[A_NUDGES]
    jmp ss_irq_end

; The vector of INIT's third phase.
ss_away:
    push rax
    push rbx
    push rdx
    inc qword ptr gs:[A_AWAY]
    jmp ss_irq_end

; The vector that wakes the sleeper of TOUCH. The store comes first; this vCPU
; makes no exit of its own before the count has been read.
ss_wake:
    push rax
    push rbx
    push rdx
    mov rax, gs:[A_PAGE]
    lock inc qword ptr [rax+P_SHARED]
    push rdi
    push rsi
    push r8
    mov rsi, gs:[A_ROUND]
    mov gs:[A_WOKEN], rsi
    mov [SSM+M_WROTE], rsi
    lea rdi, [SSM+M_FREE]
    ss_wait
    pop r8
    pop rsi
    pop rdi
    jmp ss_irq_end

; The vector that is sent twice. The first of a round, an odd one, lets the
; sender send it again and stays in service until that is done, with IF = 1: the
; second one must not come before the EOI. One more than is due is a failure at
; once, whenever it comes. R10 is valid while one is due.
ss_equal:
    push rax
    push rbx
    push rdx
    mov rax, gs:[A_EQUAL]
    inc rax
    mov gs:[A_EQUAL], rax
    cmp rax, gs:[A_DUE]
    ja ss_equal_extra
    test al, 1
    jz ss_irq_end
    push rdi
    push rsi
    push r8
    mov rsi, gs:[A_DUE]
    shr rsi, 1                  ; the round
    sti
    mov gs:[A_HELD], rsi
    lea rdi, [r10+A_AGAIN]
    ss_wait                     ; when the bound passes, the count shows it
    mov r8d, SS_EQUAL_GAP
ss_equal_gap:
    pause
    dec r8d
    jnz ss_equal_gap
    cli
    lea rsi, [rsi*2-1]
    cmp gs:[A_EQUAL], rsi
    je short ss_equal_alone
    ss_fail SS_C_NESTED, <qword ptr gs:[A_EQUAL]>, rsi, SS_VEC_EQUAL, <qword ptr gs:[A_ME]>
ss_equal_alone:
    pop r8
    pop rsi
    pop rdi
    jmp ss_irq_end
ss_equal_extra:
    ss_fail SS_C_EXTRA, rax, <qword ptr gs:[A_DUE]>, SS_VEC_EQUAL, <qword ptr gs:[A_ME]>

; #DB: the trap of a single step. Its return address is the end of the
; instruction at A_AT: NOP has one byte, CPUID two. One behind that end shows
; that a trap was lost. One before it shows that a trap came twice, and so does
; the first instruction of this handler, where a second one arrives that follows
; the first without an instruction between them. The last step of a run ends the
; stepping in the RFLAGS image.
ss_step:
    push rax
    push rcx
    mov rax, gs:[A_AT]
    test rax, rax
    jz short ss_step_none
    cmp byte ptr [rax], 90h
    setne cl
    movzx ecx, cl
    lea rax, [rax+rcx+1]
    mov rcx, [rsp+10h]
    cmp rcx, rax
    jne short ss_step_wrong
    mov gs:[A_AT], rax
    inc qword ptr gs:[A_STEPS]
    lea rcx, ss_stepped_end
    cmp rax, rcx
    jne short ss_step_out
    and dword ptr [rsp+20h], NOT 100h
ss_step_out:
    pop rcx
    pop rax
    iretq
ss_step_none:                   ; nobody steps
    pop rcx
    pop rax
    jmp ss_trap
ss_step_wrong:
    jb short ss_step_extra
    lea rdx, ss_step
    cmp rcx, rdx
    je short ss_step_extra
    ss_fail SS_C_STEP, rcx, rax, 0, <qword ptr gs:[A_ME]>
ss_step_extra:
    ss_fail SS_C_STEP2, rcx, rax, 0, <qword ptr gs:[A_ME]>

; NMI: to vCPU 0 the notice of a failure; to any vCPU the one it has sent to
; itself; everything else is a failure.
ss_nmi:
    cmp qword ptr gs:[A_ME], 0
    jne short ss_nmi_own
    cmp qword ptr [SSM+M_PRINTING], 0
    jne short ss_nmi_out        ; the line is being written: go on with it
    cmp qword ptr [SSM+M_FAILED], 0
    jne ss_report
ss_nmi_own:
    push rax
    mov rax, gs:[A_NMIS]
    cmp rax, gs:[A_NMI_SENT]
    pop rax
    jae short ss_nmi_stray
    inc qword ptr gs:[A_NMIS]
    iretq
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
ss_page_3:                      ; the last instruction: text only from here on
    ret

IF (ss_page_1 - SsStart) GE 1000h OR (ss_page_2 - ss_page_1) GE 1000h OR (ss_page_3 - ss_page_2) GE 1000h
    .ERR <SMP STRESS TOUCH GAP: a page of code that SsStart does not fetch from first>
ENDIF

ss_text ss_t_vcpus,    <'SMP:STRESS:VCPUS='>
ss_text ss_t_start,    <'SMP:STRESS:START:PASS', 13, 10>
ss_text ss_t_messages, <'SMP:STRESS:MESSAGES:PASS:SENT='>
ss_text ss_t_taken,    <':TAKEN='>
ss_text ss_t_halts,    <':HALTS='>
ss_text ss_t_equal,    <':EQUAL='>
ss_text ss_t_touch,    <'SMP:STRESS:TOUCH:PASS:CHECKS='>
ss_text ss_t_asleep,   <':ASLEEP='>
ss_text ss_t_extra,    <':EXTRA='>
ss_text ss_t_race,     <'SMP:STRESS:RACE:PASS:ROUNDS='>
ss_text ss_t_metf,     <':METF='>
ss_text ss_t_metw,     <':METW='>
ss_text ss_t_phase,    <'SMP:STRESS:EVENTS:PHASE='>
ss_text ss_t_kicked,   <':KICKED='>
ss_text ss_t_cut,      <':CUT='>
ss_text ss_t_events,   <'SMP:STRESS:EVENTS:PASS', 13, 10>
ss_text ss_t_nothing,  <'SMP:STRESS:EVENTS:SHOWS-NOTHING', 13, 10>
ss_text ss_t_uncounted, <'SMP:STRESS:EVENTS:NOT-COUNTED', 13, 10>
ss_text ss_t_init,     <'SMP:STRESS:INIT:PASS:STARTS='>
ss_text ss_t_pass,     <'SMP:STRESS:PASS', 13, 10>
ss_text ss_t_noverdict, <'SMP:STRESS:NO-VERDICT', 13, 10>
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
ss_text ss_p_4,        <'EVENTS'>
ss_text ss_p_5,        <'INIT'>
    ss_case_list ss_case_string
    ALIGN 4
ss_part_table LABEL DWORD       ; name offset from SsStart and length
ss_n = 0
REPEAT 6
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
    .ERR <SMP STRESS BLOB TOO LARGE: SsStart to SsEnd must end before the pages of EVENTS (SS_BLOB_MAX)>
ENDIF

; Host-side descriptor, not copied into the guest: the IDT gates, as in
; smp_guest.asm.
    ALIGN 4
SsGates LABEL DWORD
    dd 1,               ss_step - SsStart
    dd 2,               ss_nmi - SsStart
    dd SS_VEC_NUDGE,    ss_nudge - SsStart
    dd SS_VEC_EQUAL,    ss_equal - SsStart
    dd SS_VEC_WAKE,     ss_wake - SsStart
    dd SS_VEC_AWAY,     ss_away - SsStart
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
