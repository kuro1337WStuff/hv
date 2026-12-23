; hvbench_wire_regs.asm - holds the kept registers around one call of a wire
; request routine, for lab\tests\hvbench_wire_test.c. Assemble with ml64.

_DATA segment align(16)
xmm_pattern     qword   0A6A6A6A6A6A6A601h, 0A6A6A6A6A6A6A602h, 0A7A7A7A7A7A7A701h, 0A7A7A7A7A7A7A702h
                qword   0A8A8A8A8A8A8A801h, 0A8A8A8A8A8A8A802h, 0A9A9A9A9A9A9A901h, 0A9A9A9A9A9A9A902h
                qword   0AAAAAAAAAAAAAA01h, 0AAAAAAAAAAAAAA02h, 0ABABABABABABAB01h, 0ABABABABABABAB02h
                qword   0ACACACACACACAC01h, 0ACACACACACACAC02h, 0ADADADADADADAD01h, 0ADADADADADADAD02h
                qword   0AEAEAEAEAEAEAE01h, 0AEAEAEAEAEAEAE02h, 0AFAFAFAFAFAFAF01h, 0AFAFAFAFAFAFAF02h
_DATA ends

_TEXT segment

; Sets bit `bit` of R11 if `reg` no longer holds `value`.
gpr_check macro reg, value, bit
        local   same
        mov     rdx, value
        cmp     reg, rdx
        je      same
        bts     r11, bit
same:
endm

; Sets bit `bit` of R11 if XMM register `n` no longer holds its pattern.
xmm_check macro n, bit
        local   same
        movdqa  xmm0, xmmword ptr [xmm_pattern + (n - 6) * 16]
        pcmpeqb xmm0, xmm&n
        pmovmskb edx, xmm0
        cmp     edx, 0FFFFh
        je      same
        bts     r11, bit
same:
endm

; UINT64 hvt_keeps(const void *routine, const UINT64 args[6], UINT64 *rax);
;
; Calls `routine` with the six arguments of `args`, with patterns in RBX, RBP,
; RSI, RDI, R12-R15 and XMM6-XMM15, and stores what it left in RAX in `*rax`.
; Returns a bit for each of those registers that is different afterwards:
; 0-7 the general ones in the order above, 8-17 XMM6-XMM15. Windows x64; keeps
; all nonvolatile registers of its caller and has unwind data for them, so
; `routine` may be left by an exception.
hvt_keeps proc frame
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
        sub     rsp, 0E8h       ; 32 home, 2 arguments, 10 XMM, &rax; RSP is then 16-aligned
        .allocstack 0E8h
        n = 6
        repeat 10
        movdqa  xmmword ptr [rsp + 30h + (n - 6) * 16], @CatStr(<xmm>, %n)
        .savexmm128 @CatStr(<xmm>, %n), 30h + (n - 6) * 16
        n = n + 1
        endm
        .endprolog
        mov     [rsp + 0D0h], r8
        mov     rax, rcx        ; routine
        mov     rcx, [rdx + 20h]
        mov     [rsp + 20h], rcx
        mov     rcx, [rdx + 28h]
        mov     [rsp + 28h], rcx
        n = 6
        repeat 10
        movdqa  @CatStr(<xmm>, %n), xmmword ptr [xmm_pattern + (n - 6) * 16]
        n = n + 1
        endm
        mov     rbx, 0B1B1B1B1B1B1B1B1h
        mov     rbp, 0B2B2B2B2B2B2B2B2h
        mov     rsi, 0B3B3B3B3B3B3B3B3h
        mov     rdi, 0B4B4B4B4B4B4B4B4h
        mov     r12, 0C5C5C5C5C5C5C5C5h
        mov     r13, 0C6C6C6C6C6C6C6C6h
        mov     r14, 0C7C7C7C7C7C7C7C7h
        mov     r15, 0C8C8C8C8C8C8C8C8h
        mov     rcx, [rdx]
        mov     r8, [rdx + 10h]
        mov     r9, [rdx + 18h]
        mov     rdx, [rdx + 8]
        call    rax
        mov     rcx, [rsp + 0D0h]
        mov     [rcx], rax
        xor     r11d, r11d
        gpr_check rbx, 0B1B1B1B1B1B1B1B1h, 0
        gpr_check rbp, 0B2B2B2B2B2B2B2B2h, 1
        gpr_check rsi, 0B3B3B3B3B3B3B3B3h, 2
        gpr_check rdi, 0B4B4B4B4B4B4B4B4h, 3
        gpr_check r12, 0C5C5C5C5C5C5C5C5h, 4
        gpr_check r13, 0C6C6C6C6C6C6C6C6h, 5
        gpr_check r14, 0C7C7C7C7C7C7C7C7h, 6
        gpr_check r15, 0C8C8C8C8C8C8C8C8h, 7
        n = 6
        repeat 10
        xmm_check %n, %(n + 2)
        n = n + 1
        endm
        mov     rax, r11
        n = 6
        repeat 10
        movdqa  @CatStr(<xmm>, %n), xmmword ptr [rsp + 30h + (n - 6) * 16]
        n = n + 1
        endm
        add     rsp, 0E8h
        pop     r15
        pop     r14
        pop     r13
        pop     r12
        pop     rdi
        pop     rsi
        pop     rbp
        pop     rbx
        ret
hvt_keeps endp

_TEXT ends
        end
