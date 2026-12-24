; inventory.asm - runs a few bytes of machine code with known registers and gives them back.
; Assemble with ml64 (x64 only). The C side is attempt() in inv_cpu.c.

_TEXT segment

; void inv_run(const void *code, InvRegs *r);
;
; Calling convention: Windows x64.
;   RCX = code that ends in RET. It may change every general register but RSP and RBP.
;   RDX = InvRegs (inventory.h): in, the registers the code starts with; out, those it left.
;         r->rsp is written before the code runs.
; An exception in the code does not return here by itself. The vectored handler sets
; RIP = inv_run_back and RSP = r->rsp in the context it continues, and leaves the other
; registers as the exception found them, so that they are stored below like after a RET.
; Clobbers: the volatile registers and the flags; DF is 0 at the end.
; Preserved: RBX, RBP, RSI, RDI, R12-R15, and XMM registers unless the code changes them.
inv_run proc frame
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
        sub     rsp, 28h
        .allocstack 28h
        .endprolog
        mov     [rsp + 18h], rcx            ; the code
        mov     [rsp + 20h], rdx            ; r
        mov     [rdx + 70h], rsp
        mov     rax, [rdx]
        mov     rbx, [rdx + 08h]
        mov     rcx, [rdx + 10h]
        mov     rsi, [rdx + 20h]
        mov     rdi, [rdx + 28h]
        mov     r8,  [rdx + 30h]
        mov     r9,  [rdx + 38h]
        mov     r10, [rdx + 40h]
        mov     r11, [rdx + 48h]
        mov     r12, [rdx + 50h]
        mov     r13, [rdx + 58h]
        mov     r14, [rdx + 60h]
        mov     r15, [rdx + 68h]
        mov     rdx, [rdx + 18h]
        call    qword ptr [rsp + 18h]
inv_run_back label near
        mov     [rsp + 10h], rdx
        mov     rdx, [rsp + 20h]
        mov     [rdx], rax
        mov     [rdx + 08h], rbx
        mov     [rdx + 10h], rcx
        mov     rax, [rsp + 10h]
        mov     [rdx + 18h], rax
        mov     [rdx + 20h], rsi
        mov     [rdx + 28h], rdi
        mov     [rdx + 30h], r8
        mov     [rdx + 38h], r9
        mov     [rdx + 40h], r10
        mov     [rdx + 48h], r11
        mov     [rdx + 50h], r12
        mov     [rdx + 58h], r13
        mov     [rdx + 60h], r14
        mov     [rdx + 68h], r15
        cld
        add     rsp, 28h
        pop     r15
        pop     r14
        pop     r13
        pop     r12
        pop     rdi
        pop     rsi
        pop     rbp
        pop     rbx
        ret
inv_run endp

public inv_run_back

_TEXT ends
        end
