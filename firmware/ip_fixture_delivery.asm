option casemap:none

; The entry, the gates and the way into a chain of ip_fixture_delivery.c, or into a program of
; ip_fixture_breakpoint.c, ip_fixture_serial.c, ip_fixture_view.c, ip_fixture_track.c, ip_fixture_trap.c or
; ip_fixture_call.c. Microsoft x64, CPL 0. The offsets are asserted in ip_fixture_blocks.h.

EXTERN dl_trap:PROC             ; void dl_trap(DlTrap *)
EXTERN dl_main:PROC             ; void dl_main(DlHead *), does not return

; DlHead
DlBack      EQU 0
DlTop       EQU 8
DlCpuBytes  EQU 8000h

.code

; The gates of the chains, 16 bytes apart, in the order of dl_prepare(). No vector of them has
; an error code. The stack is that of DlTrap. Nothing is saved here: what runs behind dl_go()
; may use only registers that a function call keeps, and dl_go() saves those of its caller.
gate MACRO vector
    ALIGN 16
    push vector
    jmp dl_common
ENDM

ALIGN 16
PUBLIC dl_gates
dl_gates LABEL NEAR
    gate 1
    gate 3
    gate 4
    gate 6
    gate 60h

; An interrupt stack begins at a multiple of 16 and holds six quadwords here.
dl_common PROC
    cld
    mov rcx, rsp
    sub rsp, 20h
    call dl_trap
    add rsp, 28h                ; and the vector
    iretq
dl_common ENDP

; void dl_go(DlHead *cpu, const uint64_t frame[5]);
; Run a chain: IRETQ to RIP, CS, RFLAGS, RSP, SS of `frame`, with RBX = `cpu`: an interrupt that
; waits comes before the first instruction, and the gates keep RBX. Returns when the INT behind
; the chain arrives at dl_end, the gate of that vector, on an interrupt stack inside the block of
; the processor. Interrupts are off then, and DS, ES and SS may be null.
PUBLIC dl_go, dl_end
dl_go PROC
    push rbx
    push rbp
    push rsi
    push rdi
    push r12
    push r13
    push r14
    push r15
    mov [rcx+DlBack], rsp
    mov rbx, rcx
    push qword ptr [rdx+32]
    push qword ptr [rdx+24]
    push qword ptr [rdx+16]
    push qword ptr [rdx+8]
    push qword ptr [rdx]
    iretq
dl_end::
    mov rax, rsp
    and rax, -DlCpuBytes
    mov rsp, [rax+DlBack]
    pop r15
    pop r14
    pop r13
    pop r12
    pop rdi
    pop rsi
    pop rbp
    pop rbx
    cld
    ret
dl_go ENDP

; Where the start page of ip_start_page.h jumps to: 64-bit mode, interrupts off, no stack,
; RCX = the DlHead of this processor.
PUBLIC dl_enter
dl_enter PROC
    mov rsp, [rcx+DlTop]        ; a multiple of 16
    mov eax, 620h               ; PAE; OSFXSR and OSXMMEXCPT for the compiler's code
    mov cr4, rax
    sub rsp, 20h
    call dl_main
    ud2
dl_enter ENDP
END
