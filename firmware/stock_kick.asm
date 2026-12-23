; The two windows in which a processor of a multi-processor board runs with
; GIF = 1, and the NMI gate that serves them. C-facing contract and the two
; symbols the gate needs (StockNmiBoardStop, StockNmiStop): stock_kick.h.
;
; AMD APM vol. 2 (24593 Rev. 3.46): §15.17 Table 15-10 p. 1015 (an NMI at
; GIF = 0 is "Held pending until GIF==1"); §8.1.4 p. 708 (an NMI masks further
; NMIs until an IRET completes). APM vol. 3 (24594 Rev. 3.39): STGI p. 1809;
; HLT p. 1714 ("If an INTR, NMI, or SMI is used to resume execution after a
; HLT instruction, the saved instruction pointer points to the instruction
; following the HLT instruction.").
option casemap:none

EXTERN StockNmiBoardStop:DWORD
EXTERN StockNmiStop:PROC

PUBLIC StockAbsorbA0, StockAbsorbA1, StockSleepS0, StockSleepS2

.code
; void StockAbsorbWindow(volatile int64_t *taken)
; RCX = this processor's StockKick.taken. Leaf function, no stack use of its
; own. GIF = 0 on entry and on return; RFLAGS.IF = 0 throughout.
; Clobbers RAX (the gate increments [RAX]).
; The range [A0, A1] is closed: A1 is where an NMI that was not recognised
; after STGI, or a second one, interrupts.
PUBLIC StockAbsorbWindow
StockAbsorbWindow PROC
    mov rax, rcx
StockAbsorbA0::
    stgi
    nop
StockAbsorbA1::
    clgi
    ret
StockAbsorbWindow ENDP

; void StockSleepWindow(volatile int64_t *taken)
; As StockAbsorbWindow, with HLT: returns after an NMI has been taken. The
; HLT runs with GIF = 1, or the held NMI would not end it.
; The range [S0, S2] is closed: S2 is the saved RIP of the NMI that ends the
; HLT. An NMI taken between STGI and HLT (saved RIP = the HLT) makes the gate
; return to S2, so the processor does not sleep on a request it was already
; told about. S0 cannot be interrupted (GIF = 0 until STGI has executed).
PUBLIC StockSleepWindow
StockSleepWindow PROC
    mov rax, rcx
StockSleepS0::
    stgi
    hlt
StockSleepS2::
    clgi
    ret
StockSleepWindow ENDP

; The vector-2 gate target. Interrupt frame at entry: [RSP] RIP, CS, RFLAGS,
; RSP, SS (64-bit mode, no error code). Runs on the current stack or on the
; gate's IST; uses 8 bytes of it. Preserves every register; RFLAGS comes back
; from the frame.
;   interrupted RIP in [A0, A1]  count the NMI at [RAX], return
;   interrupted RIP in [S0, S2]  count it, return to S2
;   any other RIP                StockNmiBoardStop set: return (a late kick);
;                                clear: jump to StockNmiStop, frame at RSP
; Only the first two paths touch [RAX]: outside the windows RAX is not the
; counter's address. Each return is IRETQ, which also ends the NMI masking.
PUBLIC StockNmiGate
StockNmiGate PROC
    push rcx                        ; [rsp+8] = interrupted RIP
    lea rcx, StockAbsorbA0
    cmp [rsp+8], rcx
    jb sleep_range
    lea rcx, StockAbsorbA1
    cmp [rsp+8], rcx
    jbe count
sleep_range:
    lea rcx, StockSleepS0
    cmp [rsp+8], rcx
    jb elsewhere
    lea rcx, StockSleepS2
    cmp [rsp+8], rcx
    ja elsewhere
    mov [rsp+8], rcx                ; go on at S2
count:
    lock inc qword ptr [rax]
    pop rcx
    iretq
elsewhere:
    cmp StockNmiBoardStop, 0
    pop rcx                         ; POP leaves the flags of the CMP
    je fail_stop
    iretq
fail_stop:
    jmp StockNmiStop
StockNmiGate ENDP
END
