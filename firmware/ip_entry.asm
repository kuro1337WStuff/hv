option casemap:none

; The in-place hypervisor's way into guest mode, its run loop and its gates.
; C side and the layout of IpStart: ip_entry.h. Page numbers are physical pages of
; AMD APM vol. 2, 24593 Rev. 3.46.

EXTERN IpPrepare:PROC           ; const char *IpPrepare(IpStart *)
EXTERN IpHostStart:PROC         ; void IpHostStart(IpStart *)
EXTERN IpExit:PROC              ; void IpExit(IpStart *)
EXTERN IpFault:PROC             ; void IpFault(const IpTrap *), does not return
EXTERN ip_msr_fault_rip:PROC    ; int ip_msr_fault_rip(uint64_t *rip)

; IpStart (ip_entry.h asserts each offset).
S_VMCB   EQU 0
S_HOST   EQU 8
S_BANK   EQU 16
S_CR3    EQU 24
S_CR0    EQU 32
S_CR4    EQU 40
S_EFER   EQU 48
S_STACK  EQU 56
S_ARRIVE EQU 64
S_GDTR   EQU 72
S_IDTR   EQU 88
S_LIVE   EQU 104
; IpLive (ip_state.h), from S_LIVE on.
L_CR0    EQU S_LIVE+0
L_CR2    EQU S_LIVE+8
L_CR3    EQU S_LIVE+16
L_CR4    EQU S_LIVE+24
L_EFER   EQU S_LIVE+32
L_DR6    EQU S_LIVE+40
L_DR7    EQU S_LIVE+48
L_FLAGS  EQU S_LIVE+56
L_PAT    EQU S_LIVE+64
L_RIP    EQU S_LIVE+72
L_RSP    EQU S_LIVE+80
L_GDT    EQU S_LIVE+88
L_IDT    EQU S_LIVE+96
L_GDTLIM EQU S_LIVE+104
L_IDTLIM EQU S_LIVE+106
L_ES     EQU S_LIVE+108
L_CS     EQU S_LIVE+110
L_SS     EQU S_LIVE+112
L_DS     EQU S_LIVE+114

.code

; const char *IpTakeOver(IpStart *start);
; Microsoft x64, called once in the ORIGINAL image, on the firmware's tables. Returns
; twice in effect but once to its caller: with a name when IpPrepare refused, and
; then nothing was changed; or with NULL as a guest, behind the first VMRUN.
; Everything the caller expects back is on its own stack above the captured RSP, so
; the register bank of the guest may start as zero. XMM6 to XMM15 are never touched.
; The page of this code has to be mapped, executable, in the tables of S_CR3 too: the
; instructions between MOV CR3 and JMP are fetched through them.
PUBLIC IpTakeOver
IpTakeOver PROC
    pushfq
    push rbx
    push rbp
    push rsi
    push rdi
    push r12
    push r13
    push r14
    push r15
    sub rsp, 30h                ; shadow space, one slot, 16-byte alignment
    cli
    cld
    mov rbx, rcx
    mov rax, cr0
    mov [rbx+L_CR0], rax
    mov rax, cr2
    mov [rbx+L_CR2], rax
    mov rax, cr3
    mov [rbx+L_CR3], rax
    mov rax, cr4
    mov [rbx+L_CR4], rax
    mov rax, dr6
    mov [rbx+L_DR6], rax
    mov rax, dr7
    mov [rbx+L_DR7], rax
    mov ecx, 0C0000080h
    rdmsr
    mov dword ptr [rbx+L_EFER], eax
    mov dword ptr [rbx+L_EFER+4], edx
    mov ecx, 277h
    rdmsr
    mov dword ptr [rbx+L_PAT], eax
    mov dword ptr [rbx+L_PAT+4], edx
    pushfq
    pop qword ptr [rbx+L_FLAGS]
    lea rax, resumed
    mov [rbx+L_RIP], rax
    mov [rbx+L_RSP], rsp
    sgdt fword ptr [rsp+20h]
    mov ax, word ptr [rsp+20h]
    mov word ptr [rbx+L_GDTLIM], ax
    mov rax, qword ptr [rsp+22h]
    mov [rbx+L_GDT], rax
    sidt fword ptr [rsp+20h]
    mov ax, word ptr [rsp+20h]
    mov word ptr [rbx+L_IDTLIM], ax
    mov rax, qword ptr [rsp+22h]
    mov [rbx+L_IDT], rax
    mov word ptr [rbx+L_ES], es
    mov word ptr [rbx+L_CS], cs
    mov word ptr [rbx+L_SS], ss
    mov word ptr [rbx+L_DS], ds
    mov rcx, rbx
    call IpPrepare              ; fills the VMCB; reads the firmware's GDT
    test rax, rax
    jnz leave_it
    ; From here on there is no way back. EFER first: SVME for VMSAVE and CLGI, NXE
    ; for the NX bits in the tables below.
    mov ecx, 0C0000080h
    mov eax, dword ptr [rbx+S_EFER]
    mov edx, dword ptr [rbx+S_EFER+4]
    wrmsr
    clgi                        ; no NMI between two sets of tables (p. 1015)
    mov rax, [rbx+S_VMCB]
    vmsave rax                  ; the guest's FS, GS, TR, LDTR, SYSCALL MSRs (p. 990)
    mov rax, [rbx+S_CR4]
    mov cr4, rax                ; PGE goes to 0: global translations are flushed
    mov rax, [rbx+S_CR0]
    mov cr0, rax
    mov rcx, rbx
    mov rdx, [rbx+S_ARRIVE]
    mov rax, [rbx+S_CR3]
    mov cr3, rax
    jmp rdx                     ; IpArrive of the copy
resumed::                       ; the guest's first instruction; RAX = 0 from the VMCB
leave_it:
    add rsp, 30h
    pop r15
    pop r14
    pop r13
    pop r12
    pop rdi
    pop rsi
    pop rbp
    pop rbx
    popfq
    ret
IpTakeOver ENDP

; Entered by the JMP above, in the COPY, never called. RCX = IpStart. GIF = 0, IF = 0,
; our CR0, CR3 and CR4; still the firmware's descriptor tables, which are not mapped
; any more. Loads ours, and then runs the guest until C stops the machine.
PUBLIC IpArrive
IpArrive PROC
    mov rsp, [rcx+S_STACK]
    lgdt fword ptr [rcx+S_GDTR]
    mov eax, 10h
    mov ds, ax
    mov es, ax
    mov ss, ax
    xor eax, eax
    mov fs, ax
    mov gs, ax
    lldt ax
    push 18h
    lea rax, on_our_cs
    push rax
    db 48h, 0cbh                ; retfq
on_our_cs:
    mov eax, 20h
    ltr ax
    lidt fword ptr [rcx+S_IDTR] ; IST gates only now that TR names our TSS
    mov rax, [rcx+S_HOST]
    vmsave rax                  ; the host's side of VMLOAD
    sub rsp, 30h
    mov [rsp+20h], rcx
    call IpHostStart
run:
    mov rax, [rsp+20h]
    mov rdx, [rax+S_BANK]
    mov rax, [rax+S_VMCB]
    vmload rax
    movaps xmm0, [rdx+112]
    movaps xmm1, [rdx+128]
    movaps xmm2, [rdx+144]
    movaps xmm3, [rdx+160]
    movaps xmm4, [rdx+176]
    movaps xmm5, [rdx+192]
    mov rbx, [rdx+0]
    mov rcx, [rdx+8]
    mov rbp, [rdx+24]
    mov rsi, [rdx+32]
    mov rdi, [rdx+40]
    mov r8,  [rdx+48]
    mov r9,  [rdx+56]
    mov r10, [rdx+64]
    mov r11, [rdx+72]
    mov r12, [rdx+80]
    mov r13, [rdx+88]
    mov r14, [rdx+96]
    mov r15, [rdx+104]
    mov rdx, [rdx+16]           ; last: it was the pointer
PUBLIC IpVmrunAt
IpVmrunAt LABEL NEAR
    vmrun rax
    mov rax, [rsp+20h]          ; VMRUN brought back the host's RSP (p. 986)
    mov rax, [rax+S_BANK]
    mov [rax+0], rbx
    mov [rax+8], rcx
    mov [rax+16], rdx
    mov [rax+24], rbp
    mov [rax+32], rsi
    mov [rax+40], rdi
    mov [rax+48], r8
    mov [rax+56], r9
    mov [rax+64], r10
    mov [rax+72], r11
    mov [rax+80], r12
    mov [rax+88], r13
    mov [rax+96], r14
    mov [rax+104], r15
    movaps [rax+112], xmm0
    movaps [rax+128], xmm1
    movaps [rax+144], xmm2
    movaps [rax+160], xmm3
    movaps [rax+176], xmm4
    movaps [rax+192], xmm5
    mov rcx, [rsp+20h]
    mov rax, [rcx+S_VMCB]
    vmsave rax
    mov rax, [rcx+S_HOST]
    vmload rax
    cld
    call IpExit                 ; C keeps XMM6 to XMM15, which are still the guest's
    jmp run
IpArrive ENDP

; One gate for each vector, 16 bytes apart. The stack is made the same for all:
; vector, error code (0 where the processor pushes none), then the frame.
gate MACRO vector
    ALIGN 16
    IF (vector NE 8) AND ((vector LT 10) OR (vector GT 14)) AND (vector NE 17) AND (vector NE 21) AND (vector NE 29) AND (vector NE 30)
    push 0
    ENDIF
    push vector
    jmp gate_common
ENDM

ALIGN 16
PUBLIC IpGates
IpGates LABEL NEAR
v = 0
REPT 256
    gate %v
    v = v + 1
ENDM

; IpTrap at the lowest address: RAX, RCX, RDX, R8 to R11, vector, error code, RIP, CS,
; RFLAGS, RSP, SS. The processor has aligned RSP to 16 before its frame of five
; quadwords (p. 748), so behind error code, vector and seven registers, 14 quadwords,
; it is a multiple of 16 again.
gate_common PROC
    push r11
    push r10
    push r9
    push r8
    push rdx
    push rcx
    push rax
    cld
    cmp qword ptr [rsp+56], 13  ; vector; GIF is 0 here, so no other one is expected
    jne fatal
    lea rcx, [rsp+72]           ; the RIP of the frame
    sub rsp, 20h
    call ip_msr_fault_rip       ; an RDMSR or WRMSR made for the guest?
    add rsp, 20h
    test eax, eax
    jz fatal
    pop rax
    pop rcx
    pop rdx
    pop r8
    pop r9
    pop r10
    pop r11
    add rsp, 16
    iretq
fatal:
    mov rcx, rsp
    sub rsp, 20h
    call IpFault
stay:
    cli
    hlt
    jmp stay
gate_common ENDP
END
