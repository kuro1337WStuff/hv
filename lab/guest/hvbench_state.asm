; hvbench_state.asm - the register loop of hvbench's row vcpu_state_isolation.
; Assemble with ml64 (x64 only). It is a file of its own so that the host test
; (lab\tests\hvbench_wire_test.c), which replaces the loops of hvbench.asm,
; runs this one as it is.
;
; The loop holds a pattern in every register a user-mode thread can hold one
; in and moves it in place. Every step is a permutation of the register's own
; bits or of the register stack, so a value that is wrong once stays wrong to
; the end, and STATE_ROUNDS rounds give back the values the loop was given:
;   15 general registers  ROL by 1, period 64 (RSP holds the stack)
;   XMM0-XMM15            PSHUFD 39h, a rotation by one doubleword, period 4
;   ST(0)-ST(7)           FCHS, then FINCSTP: the stack turns by one, so each
;                         register changes sign once in 8 rounds, period 16
;   MXCSR, x87 control    loaded once and stored at the end; no instruction of
;                         the loop changes them
; The counters are on the stack, so no register has to be spared for them.
; AMD APM, physical pages of the combined PDF of volumes 1-5 (40332):
; vol. 2 (24593 rev. 3.46) Table 15-7, RDTSC and CPUID intercepts 998;
; vol. 3 (24594 rev. 3.39) CPUID 1498, ROL 1645, RDTSC 1769 (#GP in user mode
; when CR4.TSD = 1, 1770); vol. 4 (26568 rev. 3.27) PSHUFD 2696,
; LDMXCSR 2318, STMXCSR 2847; vol. 5 (26569 rev. 3.16) FCHS 4246,
; FINCSTP 4271, FINIT 4273, FLD 4280, FLDCW 4283, FSTP 4319,
; FNSTCW 4321.

; HvbState in hvbench.c; hvbench.c asserts these offsets.
S_GPR    equ 0          ; 15 quadwords: RAX RCX RDX RBX RBP RSI RDI R8-R15
S_BLOCKS equ 120
S_XMM    equ 128        ; 16 x 16 bytes
S_X87    equ 384        ; 8 x 10 bytes, ST(0) first
S_MXCSR  equ 464
S_FCW    equ 468

STATE_ROUNDS equ 16384  ; rounds between two exits; a multiple of 64

L_BLOCKS equ 00h        ; blocks left
L_ROUNDS equ 08h        ; rounds left in this block
L_OUT    equ 10h
L_RAX    equ 18h        ; the four registers CPUID writes, across the exit
L_RDX    equ 20h
L_RCX    equ 28h
L_RBX    equ 30h
L_MXCSR  equ 38h        ; the caller's
L_FCW    equ 3ch
L_XMM    equ 40h        ; the caller's XMM6-XMM15

public hvb_state_first
public hvb_state_last

_TEXT segment

; void hvb_state_loop(const HvbState *in, HvbState *out);
;
; Loads the registers from in, runs in->blocks blocks (at least 1) of
; STATE_ROUNDS rounds and stores the registers to out (out->blocks is not
; written). Each block ends with one instruction that a hypervisor below may
; intercept: RDTSC when the number of blocks left is odd, CPUID leaf 0 when it
; is even. RAX and RDX (and for CPUID RBX and RCX) are on the stack across it,
; because the instruction writes them; all other registers hold their pattern.
; Leaf 0 is never a wire request (firmware\stock_hypercall.h wants leaf 1).
; Calling convention: Windows x64. Clobbers: RAX, RCX, RDX, R8-R11,
; XMM0-XMM5 and the x87 registers, whose stack is left empty. Preserved: the
; other registers, MXCSR and the x87 control word. The x87 values must be
; numbers in extended format; the control words must mask every exception.
; Unwind data covers all pushes and XMM saves.
; Between the labels hvb_state_first and hvb_state_last every register but
; RSP holds a pattern, or for the four above is on the stack.
hvb_state_loop proc frame
        push    rbx
        .pushreg rbx
        push    rbp
        .pushreg rbp
        push    rsi
        .pushreg rsi
        push    rdi
        .pushreg rdi
        push    r12
        .pushreg r12
        push    r13
        .pushreg r13
        push    r14
        .pushreg r14
        push    r15
        .pushreg r15
        sub     rsp, 0e8h
        .allocstack 0e8h
        n = 6
        repeat 10
        movdqa  xmmword ptr [rsp + L_XMM + 16 * (n - 6)], @CatStr(xmm, %n)
        .savexmm128 @CatStr(xmm, %n), L_XMM + 16 * (n - 6)
        n = n + 1
        endm
        .endprolog

        mov     rax, [rcx + S_BLOCKS]
        mov     [rsp + L_BLOCKS], rax
        mov     [rsp + L_OUT], rdx
        stmxcsr dword ptr [rsp + L_MXCSR]
        fnstcw  word ptr [rsp + L_FCW]
        fninit
        n = 7
        repeat 8                            ; the last value loaded is ST(0)
        fld     tbyte ptr [rcx + S_X87 + 10 * n]
        n = n - 1
        endm
        fldcw   word ptr [rcx + S_FCW]
        ldmxcsr dword ptr [rcx + S_MXCSR]
        n = 0
        repeat 16
        movdqu  @CatStr(xmm, %n), xmmword ptr [rcx + S_XMM + 16 * n]
        n = n + 1
        endm
        mov     rax, [rcx + S_GPR]
        mov     rdx, [rcx + S_GPR + 10h]
        mov     rbx, [rcx + S_GPR + 18h]
        mov     rbp, [rcx + S_GPR + 20h]
        mov     rsi, [rcx + S_GPR + 28h]
        mov     rdi, [rcx + S_GPR + 30h]
        n = 8
        repeat 8
        mov     @CatStr(r, %n), [rcx + S_GPR + 38h + 8 * (n - 8)]
        n = n + 1
        endm
        mov     rcx, [rcx + S_GPR + 8]      ; last: it was the pointer

hvb_state_first label near
state_block:
        mov     qword ptr [rsp + L_ROUNDS], STATE_ROUNDS
state_round:
        irp     reg, <rax, rcx, rdx, rbx, rbp, rsi, rdi, r8, r9, r10, r11, r12, r13, r14, r15>
        rol     reg, 1
        endm
        n = 0
        repeat 16
        pshufd  @CatStr(xmm, %n), @CatStr(xmm, %n), 39h
        n = n + 1
        endm
        fchs
        fincstp
        dec     qword ptr [rsp + L_ROUNDS]
        jnz     state_round

        mov     [rsp + L_RAX], rax
        mov     [rsp + L_RDX], rdx
        mov     [rsp + L_RCX], rcx
        mov     [rsp + L_RBX], rbx
        test    byte ptr [rsp + L_BLOCKS], 1
        jz      state_cpuid
        rdtsc
        jmp     state_exited
state_cpuid:
        xor     eax, eax
        xor     ecx, ecx
        cpuid
state_exited:
        mov     rax, [rsp + L_RAX]
        mov     rdx, [rsp + L_RDX]
        mov     rcx, [rsp + L_RCX]
        mov     rbx, [rsp + L_RBX]
        dec     qword ptr [rsp + L_BLOCKS]
        jnz     state_block
hvb_state_last label near

        mov     [rsp + L_RCX], rcx
        mov     rcx, [rsp + L_OUT]
        mov     [rcx + S_GPR], rax
        mov     rax, [rsp + L_RCX]
        mov     [rcx + S_GPR + 8], rax
        mov     [rcx + S_GPR + 10h], rdx
        mov     [rcx + S_GPR + 18h], rbx
        mov     [rcx + S_GPR + 20h], rbp
        mov     [rcx + S_GPR + 28h], rsi
        mov     [rcx + S_GPR + 30h], rdi
        n = 8
        repeat 8
        mov     [rcx + S_GPR + 38h + 8 * (n - 8)], @CatStr(r, %n)
        n = n + 1
        endm
        n = 0
        repeat 16
        movdqu  xmmword ptr [rcx + S_XMM + 16 * n], @CatStr(xmm, %n)
        n = n + 1
        endm
        n = 0
        repeat 8                            ; ST(0) first; the stack is empty after the eighth
        fstp    tbyte ptr [rcx + S_X87 + 10 * n]
        n = n + 1
        endm
        fnstcw  word ptr [rcx + S_FCW]
        stmxcsr dword ptr [rcx + S_MXCSR]
        fldcw   word ptr [rsp + L_FCW]
        ldmxcsr dword ptr [rsp + L_MXCSR]
        n = 6
        repeat 10
        movdqa  @CatStr(xmm, %n), xmmword ptr [rsp + L_XMM + 16 * (n - 6)]
        n = n + 1
        endm
        add     rsp, 0e8h
        pop     r15
        pop     r14
        pop     r13
        pop     r12
        pop     rdi
        pop     rsi
        pop     rbp
        pop     rbx
        ret
hvb_state_loop endp

_TEXT ends
        end
