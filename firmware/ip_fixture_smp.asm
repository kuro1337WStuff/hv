option casemap:none

; The entry, the interrupt gates and single instructions of the guest for all processors
; (ip_fixture_smp.c). Microsoft x64, CPL 0. The offsets are asserted there. Page numbers are
; physical pages of AMD APM vol. 2, 24593 Rev. 3.46.

EXTERN sg_trap:PROC             ; void sg_trap(SgTrap *)
EXTERN sg_main:PROC             ; void sg_main(SgCpu *), does not return

; SgBoard
SgBlocks    EQU 0
SgStrangers EQU 8
SgIndex     EQU 12
; SgCpu
SgTop       EQU 8
SgGdtr      EQU 16
SgIdtr      EQU 32
SgArrived   EQU 48
SgCpuBytes  EQU 8000h

.code

; One gate for each vector, 16 bytes apart; the stack of SgTrap.
gate MACRO vector
    ALIGN 16
    IF (vector NE 8) AND ((vector LT 10) OR (vector GT 14)) AND (vector NE 17) AND (vector NE 21) AND (vector NE 29) AND (vector NE 30)
    push 0
    ENDIF
    push vector
    jmp sg_common
ENDM

ALIGN 16
PUBLIC sg_gates
sg_gates LABEL NEAR
v = 0
REPT 256
    gate %v
    v = v + 1
ENDM

sg_common PROC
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
    call sg_trap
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
sg_common ENDP

; Where the start page of ip_start_page.h jumps to: 64-bit mode, interrupts off, no stack,
; RCX = SgBoard. Several processors can be here at once. Each finds its own block by its
; APIC ID and counts that it came before it writes anything else. One that the board does
; not know is counted there and halts.
PUBLIC sg_enter
sg_enter PROC
    mov r8, rcx
    mov eax, 1
    cpuid                       ; EBX[31:24]: the initial APIC ID
    shr ebx, 24
    movzx eax, byte ptr [r8+rbx+SgIndex]
    cmp eax, 0FFh
    je stranger
    imul rax, rax, SgCpuBytes
    add rax, [r8+SgBlocks]
    mov r9, rax
    lock inc dword ptr [r9+SgArrived]
    mov rsp, [r9+SgTop]
    lgdt fword ptr [r9+SgGdtr]
    lidt fword ptr [r9+SgIdtr]
    mov eax, 20h                ; IpSelTss
    ltr ax
    mov eax, 620h               ; PAE; OSFXSR and OSXMMEXCPT for the compiler's code
    mov cr4, rax
    mov rcx, r9
    sub rsp, 20h                ; shadow space; a multiple of 16 before the call
    call sg_main
stranger:
    lock inc dword ptr [r8+SgStrangers]
forever:
    cli
    hlt
    jmp forever
sg_enter ENDP

; void sg_load(const uint8_t *gdtr, const uint8_t *idtr, uint64_t tss);
; Load the tables and the selectors of ip_gdt_build(), and TR when `tss` is not 0.
PUBLIC sg_load
sg_load PROC
    lgdt fword ptr [rcx]
    lidt fword ptr [rdx]
    mov eax, 10h                ; IpSelData
    mov ds, ax
    mov es, ax
    mov ss, ax
    test r8d, r8d
    jz tables
    ltr r8w
tables:
    pop rax
    push 18h                    ; IpSelCode
    push rax
    DB 48h, 0CBh                ; retf, 64-bit
sg_load ENDP

; void sg_halt(const volatile uint32_t *count, uint32_t old);
; Halt with interrupts enabled until one arrives, but not if *count is no longer `old`.
; Called and left with interrupts off. STI holds them back for one instruction; an NMI is
; not held back, so sg_trap() moves an RIP from sg_halt to sg_halt_at, the HLT itself, to
; sg_halt_out: a count that the NMI changed behind the comparison would be slept over.
PUBLIC sg_halt, sg_halt_at, sg_halt_out
sg_halt PROC
    cmp [rcx], edx
    jne sg_halt_out
    sti
sg_halt_at::
    hlt
sg_halt_out::
    cli
    ret
sg_halt ENDP

; __declspec(noreturn) void sg_switch(uint64_t cr3, uint64_t stack, void (*then)(void));
PUBLIC sg_switch
sg_switch PROC
    mov cr3, rcx
    mov rsp, rdx                ; a multiple of 16
    sub rsp, 20h
    call r8
    ud2
sg_switch ENDP

END
