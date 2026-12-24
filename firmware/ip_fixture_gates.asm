option casemap:none

; Interrupt gates and single instructions of the in-place fixture (ip_fixture.c). It runs
; as the guest, at CPL 0. Microsoft x64. Page numbers are physical pages of AMD APM vol. 2,
; 24593 Rev. 3.46.

EXTERN fx_trap:PROC             ; void fx_trap(IpTrap *)
EXTERN fx_recover:QWORD         ; the stack of fx_try, 0 while none runs

.code

; One gate for each vector, 16 bytes apart; the stack of IpTrap (ip_entry.h).
gate MACRO vector
    ALIGN 16
    IF (vector NE 8) AND ((vector LT 10) OR (vector GT 14)) AND (vector NE 17) AND (vector NE 21) AND (vector NE 29) AND (vector NE 30)
    push 0
    ENDIF
    push vector
    jmp fx_common
ENDM

ALIGN 16
PUBLIC fx_gates
fx_gates LABEL NEAR
v = 0
REPT 256
    gate %v
    v = v + 1
ENDM

fx_common PROC
    push r11
    push r10
    push r9
    push r8
    push rdx
    push rcx
    push rax
    cld
    mov rcx, rsp
    sub rsp, 80h                ; shadow space, XMM0 to XMM5; RSP stays a multiple of 16
    movaps [rsp+20h], xmm0
    movaps [rsp+30h], xmm1
    movaps [rsp+40h], xmm2
    movaps [rsp+50h], xmm3
    movaps [rsp+60h], xmm4
    movaps [rsp+70h], xmm5
    call fx_trap
    movaps xmm0, [rsp+20h]
    movaps xmm1, [rsp+30h]
    movaps xmm2, [rsp+40h]
    movaps xmm3, [rsp+50h]
    movaps xmm4, [rsp+60h]
    movaps xmm5, [rsp+70h]
    add rsp, 80h
    pop rax
    pop rcx
    pop rdx
    pop r8
    pop r9
    pop r10
    pop r11
    add rsp, 16                 ; vector, error code
    iretq
fx_common ENDP

; int fx_try(void (*op)(void));
; Runs one of the leaves below. Returns 0, or the vector of the fault it raised:
; fx_trap() sends the return to fx_back with the vector in RAX.
PUBLIC fx_try, fx_back
fx_try PROC
    sub rsp, 28h
    mov [fx_recover], rsp
    call rcx
    xor eax, eax
fx_back::
    mov [fx_recover], 0
    add rsp, 28h
    ret
fx_try ENDP

op MACRO name, body:VARARG
PUBLIC name
name PROC
    xor eax, eax
    xor ecx, ecx
    body
    ret
name ENDP
ENDM
    op fx_vmrun, vmrun rax
    op fx_vmload, vmload rax
    op fx_vmsave, vmsave rax
    op fx_clgi, clgi
    op fx_stgi, stgi
    op fx_skinit, skinit eax
    op fx_invlpga, invlpga rax, ecx
    op fx_vmmcall, vmmcall
    op fx_invd, invd

; A write of EFER with SVME.
PUBLIC fx_svme
fx_svme PROC
    mov ecx, 0C0000080h
    rdmsr
    or eax, 1000h
    wrmsr
    ret
fx_svme ENDP

; void fx_halt(void): enable interrupts and halt; STI holds them back for one instruction.
PUBLIC fx_halt
fx_halt PROC
    sti
    hlt
    cli
    ret
fx_halt ENDP

; void fx_ask(void): a request of ip_call.h, for fx_try().
PUBLIC fx_ask
fx_ask PROC
    mov rax, 4C4C414350495648h  ; IP_CALL_KEY
    mov ecx, 2                  ; IpCallAsk
    xor edx, edx                ; IpAskBlock
    vmmcall
    ret
fx_ask ENDP

; void fx_vector(const uint8_t in[768], uint8_t out[768], uint64_t avx);
; Loads x87, MXCSR and XMM0 to XMM15 from the FXSAVE image at `in`, and with `avx` the
; upper halves of YMM0 to YMM15 from the 256 bytes behind it; asks the hypervisor; stores
; the same at `out`. Both are multiples of 16. The caller's own state comes back, but with
; `avx` the upper halves are zero.
PUBLIC fx_vector
fx_vector PROC
    push rsi
    push rdi
    sub rsp, 208h
    mov rsi, rdx
    mov rdi, r8
    fxsave [rsp]
    fxrstor [rcx]
    test edi, edi
    jz vector_loaded
    n = 512
    IRP x, <0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15>
    vinsertf128 ymm&x&, ymm&x&, xmmword ptr [rcx+n], 1
    n = n + 16
    ENDM
vector_loaded:
    call fx_ask
    fxsave [rsi]
    test edi, edi
    jz vector_stored
    n = 512
    IRP x, <0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15>
    vextractf128 xmmword ptr [rsi+n], ymm&x&, 1
    n = n + 16
    ENDM
    vzeroupper
vector_stored:
    fxrstor [rsp]
    add rsp, 208h
    pop rdi
    pop rsi
    ret
fx_vector ENDP

; __declspec(noreturn) void fx_shutdown(uint64_t mark): an exception without an IDT. `mark`
; is in RCX then, where the hypervisor's stop line shows it.
PUBLIC fx_shutdown
fx_shutdown PROC
    push 0
    push 0
    lidt fword ptr [rsp]
    ud2
fx_shutdown ENDP

; uint64_t fx_bank(const uint64_t in[48], uint64_t out[48]);
; Loads every register but RAX and RSP from `in`, asks the hypervisor, stores them in `out`
; and returns the answer. RBX, RCX, RDX, RBP, RSI, RDI, R8 to R15 at 0, XMM0 to XMM15 at
; 128. RCX and RDX of `in` are the request.
PUBLIC fx_bank
fx_bank PROC
    push rbx
    push rbp
    push rsi
    push rdi
    push r12
    push r13
    push r14
    push r15
    sub rsp, 0A0h
    movups [rsp+00h], xmm6
    movups [rsp+10h], xmm7
    movups [rsp+20h], xmm8
    movups [rsp+30h], xmm9
    movups [rsp+40h], xmm10
    movups [rsp+50h], xmm11
    movups [rsp+60h], xmm12
    movups [rsp+70h], xmm13
    movups [rsp+80h], xmm14
    movups [rsp+90h], xmm15
    push rdx
    mov rax, rcx
    n = 0
    IRP x, <xmm0,xmm1,xmm2,xmm3,xmm4,xmm5,xmm6,xmm7,xmm8,xmm9,xmm10,xmm11,xmm12,xmm13,xmm14,xmm15>
    movups x, [rax+128+n]
    n = n + 16
    ENDM
    n = 0
    IRP x, <rbx,rcx,rdx,rbp,rsi,rdi,r8,r9,r10,r11,r12,r13,r14,r15>
    mov x, [rax+n]
    n = n + 8
    ENDM
    mov rax, 4C4C414350495648h  ; IP_CALL_KEY
    vmmcall
    xchg rax, [rsp]             ; the answer goes down, `out` comes up
    n = 0
    IRP x, <rbx,rcx,rdx,rbp,rsi,rdi,r8,r9,r10,r11,r12,r13,r14,r15>
    mov [rax+n], x
    n = n + 8
    ENDM
    n = 0
    IRP x, <xmm0,xmm1,xmm2,xmm3,xmm4,xmm5,xmm6,xmm7,xmm8,xmm9,xmm10,xmm11,xmm12,xmm13,xmm14,xmm15>
    movups [rax+128+n], x
    n = n + 16
    ENDM
    pop rax
    movups xmm6, [rsp+00h]
    movups xmm7, [rsp+10h]
    movups xmm8, [rsp+20h]
    movups xmm9, [rsp+30h]
    movups xmm10, [rsp+40h]
    movups xmm11, [rsp+50h]
    movups xmm12, [rsp+60h]
    movups xmm13, [rsp+70h]
    movups xmm14, [rsp+80h]
    movups xmm15, [rsp+90h]
    add rsp, 0A0h
    pop r15
    pop r14
    pop r13
    pop r12
    pop rdi
    pop rsi
    pop rbp
    pop rbx
    ret
fx_bank ENDP

; __declspec(noreturn) void fx_switch(uint64_t cr3, const void *gdtr, const void *idtr,
;                                     uint64_t stack, void (*then)(void));
; Interrupts off. Leaves everything of the firmware but CR0, CR4, EFER and TR; no gate of
; the fixture has an interrupt stack, so TR is not used. The GDT is ip_gdt_build()'s.
PUBLIC fx_switch
fx_switch PROC
    mov r10, [rsp+28h]
    lgdt fword ptr [rdx]
    mov eax, 10h
    mov ds, ax
    mov es, ax
    mov ss, ax
    xor eax, eax
    mov fs, ax
    mov gs, ax
    push 18h
    lea rax, on_own_cs
    push rax
    db 48h, 0cbh                ; retfq
on_own_cs:
    lidt fword ptr [r8]
    mov cr3, rcx
    mov rsp, r9
    sub rsp, 20h
    call r10
    ud2
fx_switch ENDP

; Where the start page (ip_start_page.h) leaves another processor: 64-bit mode, interrupts
; off, no stack, RCX = FxOther of ip_fixture.c. Goes on as fx_switch, on its stack.
PUBLIC fx_join
fx_join PROC
    mov rax, cr0
    or eax, 10022h              ; WP, NE, MP
    mov cr0, rax
    mov rax, cr4
    or eax, 640h                ; OSXMMEXCPT, OSFXSR, MCE
    mov cr4, rax
    mov r9, [rcx+24]
    lea rsp, [r9-30h]
    mov rax, [rcx+32]
    mov [rsp+28h], rax          ; the fifth argument
    mov rdx, [rcx+8]
    mov r8, [rcx+16]
    mov rcx, [rcx]
    jmp fx_switch
fx_join ENDP
END
