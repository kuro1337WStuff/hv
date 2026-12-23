option casemap:none

; The window in which L1 takes its own local APIC timer's interrupt, and the
; gates that serve it (forced exit, HV_FORCED_EXIT=1; assembled into no other
; image). C-facing contract: stock_forced_exit.h (StockFexitCounts,
; StockFexitOps.window) and stock_uefi.h.
;
; AMD APM vol. 2 (24593 Rev. 3.46), physical pages: GIF holds INTR, NMI and
; INIT pending while 0 (Table 15-10, p. 1015); an NMI masks further NMIs
; until an IRET completes (p. 708); long-mode interrupt gates, IF cleared on
; entry, the frame SS, RSP, RFLAGS, CS, RIP and then the error code of a
; vector that has one (pp. 566, 747-748); #SX is vector 30 and pushes an
; error code (p. 1050). APM vol. 3 (24594 Rev. 3.39): STI enables interrupts
; only after the following instruction (p. 1807); STGI (p. 1809). "NMI
; interrupts (and SMIs) may be blocked for one instruction following an STI"
; (vol. 2 p. 1006).

EXTERN L1Halt:PROC
; void StockFexitGateReport(UINT64 vector, UINT64 rip, UINT64 window),
; stock_uefi.h: prints one serial line and returns.
EXTERN StockFexitGateReport:PROC

PUBLIC StockDlWindow, StockDlGateTargets
PUBLIC StockDlW0, StockDlW1, StockDlC0, StockDlC1
PUBLIC StockDlReported, StockDlNmiNext, StockDlFaultNext

.data
; 1 once a gate has begun to report a RIP outside the window.
StockDlReported DWORD 0
ALIGN 8
; Where an NMI goes that is not the window's: entered by a jump, with every
; register and the interrupt frame as the processor left them. As it stands,
; the report below. A board with several vCPUs puts StockNmiGate here
; (stock_kick.asm), which knows the other two windows.
StockDlNmiNext QWORD StockDlNmiReport
; Where a processor halts after an event outside the window: L1Halt, or with
; several vCPUs StockApFault (stock_ap_entry.asm), which leaves its mark.
StockDlFaultNext QWORD L1Halt

.const
; The gate targets in the order stock_fexit_gate_vector gives their vectors:
; F0h the timer, F1h-FEh the other vectors of class F, FFh the spurious
; vector, 2 NMI, 30 #SX.
StockDlGateTargets QWORD StockDlTimerGate
    QWORD StockDlGateF1, StockDlGateF2, StockDlGateF3, StockDlGateF4, StockDlGateF5, StockDlGateF6, StockDlGateF7
    QWORD StockDlGateF8, StockDlGateF9, StockDlGateFA, StockDlGateFB, StockDlGateFC, StockDlGateFD, StockDlGateFE
    QWORD StockDlSpuriousGate, StockDlNmiGate, StockDlSxGate

; Offsets in StockFexitCounts.
CNT_TAKEN    EQU 0
CNT_SPURIOUS EQU 8
CNT_STRAY    EQU 16
CNT_VECTOR   EQU 24
CNT_NMI      EQU 32
CNT_SX       EQU 40
CNT_SELF     EQU 48

.code
; void StockDlWindow(StockFexitCounts *counts)
; Microsoft x64, leaf, no stack use of its own. RCX = the counters of this
; processor. Precondition: GIF = 0, RFLAGS.IF = 0, the gates below installed,
; and room on this stack: a gate that counts uses 72 bytes below RSP (8 to
; align, the frame of 40, three pushes of 8), and an NMI that arrives in it as
; much again where its gate has IST 0. More cannot nest: the gates clear IF
; (vol. 2 p. 747), and an NMI masks the next one until IRETQ (p. 708).
; GIF and IF are both 0 again on return. Clobbers RAX (the gates' counter
; address); every other register and the flags the caller may rely on are
; preserved (RFLAGS.IF is restored to 0 by CLI).
; A pending interrupt that the APIC's priority lets through is taken after the
; NOP, with the CLI as its saved RIP: the gate counts it and returns there.
; The closed range [StockDlW0, StockDlW1] is every saved RIP an event taken
; with GIF = 1 can have here: from the instruction behind STGI (an NMI can
; arrive there) to the CLGI (an NMI can still arrive after the CLI).
StockDlWindow PROC
    mov rax, rcx
    stgi
StockDlW0::
    sti
    nop
    cli
StockDlW1::
    clgi
    ret
StockDlWindow ENDP

; A gate of a vector without an error code. No caller: the processor enters it
; through the IDT, on the interrupted stack (IST 0). Pushes the vector and the
; offset of its counter and goes to StockDlCount, which documents what is
; preserved and where it resumes.
; [StockDlC0, StockDlC1] holds these gates and StockDlCount as far as its
; IRETQ. GIF is 1 there and an NMI does not depend on IF (vol. 2 p. 708), so
; every instruction in it can be the saved RIP of an NMI: StockDlNmiGate.
dl_gate MACRO name, vector, counter
name PROC
    push vector
    push counter
    jmp StockDlCount
name ENDP
ENDM

StockDlC0 LABEL NEAR
dl_gate StockDlTimerGate, 0F0h, CNT_TAKEN          ; the board's own timer; C writes the EOI
dl_gate StockDlGateF1, 0F1h, CNT_STRAY
dl_gate StockDlGateF2, 0F2h, CNT_STRAY
dl_gate StockDlGateF3, 0F3h, CNT_STRAY
dl_gate StockDlGateF4, 0F4h, CNT_STRAY
dl_gate StockDlGateF5, 0F5h, CNT_STRAY
dl_gate StockDlGateF6, 0F6h, CNT_STRAY
dl_gate StockDlGateF7, 0F7h, CNT_STRAY
dl_gate StockDlGateF8, 0F8h, CNT_STRAY
dl_gate StockDlGateF9, 0F9h, CNT_STRAY
dl_gate StockDlGateFA, 0FAh, CNT_STRAY
dl_gate StockDlGateFB, 0FBh, CNT_STRAY
dl_gate StockDlGateFC, 0FCh, CNT_STRAY
dl_gate StockDlGateFD, 0FDh, CNT_STRAY
dl_gate StockDlGateFE, 0FEh, CNT_STRAY
dl_gate StockDlSpuriousGate, 0FFh, CNT_SPURIOUS    ; no EOI (vol. 2 p. 1134)

; #SX (vector 30): the processor has pushed an error code (vol. 2 p. 1050), so
; it is dropped and the gate goes on as the others do. With VM_CR.R_INIT set,
; a held INIT that the window releases arrives here instead of resetting the
; processor. ADD changes flags only until IRETQ reloads them.
StockDlSxGate PROC
    add rsp, 8
    push 30
    push CNT_SX
    jmp StockDlCount
StockDlSxGate ENDP

; Common end of every gate but the NMI's. Entered by JMP, never called.
; Stack: [rsp] counter offset, [rsp+8] vector, [rsp+16] the interrupt frame
; (RIP, CS, RFLAGS, RSP, SS). RAX = the counters only when the saved RIP is in
; the window; otherwise it is not used as an address, and the gate reports the
; vector and that RIP and halts (StockDlOutside).
; Preserves every register; RFLAGS, RSP and RIP come back from the frame.
; Resumes at the interrupted instruction (IRETQ, which also ends NMI masking).
StockDlCount PROC
    push rcx                        ; [rsp+24] = interrupted RIP
    lea rcx, StockDlW0
    cmp [rsp+24], rcx
    jb StockDlOutside
    lea rcx, StockDlW1
    cmp [rsp+24], rcx
    ja StockDlOutside
    cmp qword ptr [rsp+8], CNT_STRAY
    jne count
    mov rcx, [rsp+16]
    mov [rax+CNT_VECTOR], rcx       ; which stray vector it was
count:
    mov rcx, [rsp+8]
    lock inc qword ptr [rax+rcx]
    pop rcx
    add rsp, 16
StockDlC1::
    iretq
StockDlCount ENDP

; The saved RIP is not in the window: an event was delivered where L1 has
; GIF = 0, or an #SX arrived while a gate ran (GIF is 1 there). There is no way
; back: report vector and RIP through C, once, then halt. Entered by JMP with
; the stack of StockDlCount behind its PUSH.
; Stack: the processor aligns RSP to 16 before it pushes the frame (vol. 2
; p. 748). The frame of 5 quadwords (#SX has dropped its error code), the
; gate's two pushes and RCX are 8 quadwords, so RSP is a multiple of 16 here.
; SUB 20h reserves the shadow space of the callee and keeps RSP a multiple of
; 16 at the CALL, as Microsoft x64 asks. The callee runs on the interrupted
; stack (IST 0), below everything the interrupted code owns.
; CLD: C expects DF = 0, and delivery does not clear it (vol. 2 p. 747, step 7
; names TF, NT and RF only). Volatile registers and vector state are lost;
; nothing returns to the interrupted code. That can be the entry stub with the
; guest's FS and GS loaded, so the callee may use neither.
; Once: an NMI or #SX can still arrive here (neither depends on IF), and its
; gate would come here again in the middle of the line. The second only halts,
; as every processor behind the first one that reports does.
StockDlOutside PROC
    mov ecx, 1
    xchg ecx, StockDlReported
    test ecx, ecx
    jnz halt
    cld
    mov rcx, [rsp+16]               ; the vector
    mov rdx, [rsp+24]               ; interrupted RIP
    lea r8, StockDlW0               ; where this image was loaded
    sub rsp, 20h
    call StockFexitGateReport
halt:
    jmp qword ptr [StockDlFaultNext]
StockDlOutside ENDP

; Vector 2 has one gate on a processor, for the window above and for whatever
; other windows the board has. Interrupt frame at entry: [RSP] RIP, CS, RFLAGS,
; RSP, SS. Runs on the interrupted stack or on the gate's IST and uses 8 bytes
; of it. Preserves every register; RFLAGS comes back from the frame.
;   interrupted RIP in [W0, W1]  RAX = the counters: count the NMI, return
;   interrupted RIP in [C0, C1]  the same if RAX is the counters. The gate that
;                                was interrupted keeps RAX, and that is the
;                                window's if the gate came from there. The
;                                counters hold their own address to tell.
;   anything else                jump to [StockDlNmiNext], frame untouched
; A gate entered from outside the window has a foreign RAX, and that processor
; is about to halt. Reading through it can only fault (#PF, or #GP and #SS for
; an address that is not canonical: vol. 2 pp. 718-720), which halts too;
; nothing is written through it.
; IRETQ also ends the NMI masking (p. 708).
StockDlNmiGate PROC
    push rcx                        ; [rsp+8] = interrupted RIP
    lea rcx, StockDlW0
    cmp [rsp+8], rcx
    jb elsewhere
    lea rcx, StockDlW1
    cmp [rsp+8], rcx
    jbe count
    lea rcx, StockDlC0
    cmp [rsp+8], rcx
    jb elsewhere
    lea rcx, StockDlC1
    cmp [rsp+8], rcx
    ja elsewhere
    cmp [rax+CNT_SELF], rax
    jne elsewhere
count:
    lock inc qword ptr [rax+CNT_NMI]
    pop rcx
    iretq
elsewhere:
    pop rcx
    jmp qword ptr [StockDlNmiNext]
StockDlNmiGate ENDP

; An NMI outside the window where no other window exists: the report of
; StockDlOutside, on the stack that StockDlCount would leave it.
StockDlNmiReport PROC
    push 2
    push CNT_NMI
    push rcx
    jmp StockDlOutside
StockDlNmiReport ENDP
END
