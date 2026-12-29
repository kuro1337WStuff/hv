option casemap:none

; The gate of vector 14 of ip_fixture_trap.c. Those of ip_fixture_delivery.asm have no error code.
; Microsoft x64, CPL 0.

EXTERN pt_fault:PROC            ; void pt_fault(PtFault *)

.code

; The stack is that of PtFault: the error code, and above it RIP, CS, RFLAGS, RSP, SS. An interrupt
; stack begins at a multiple of 16 and holds these six quadwords here. The program behind it goes on
; with all its registers, as the instruction that has raised the fault runs again.
ALIGN 16
PUBLIC pt_gate
pt_gate PROC
    push rax
    push rcx
    push rdx
    push r8
    push r9
    push r10
    push r11
    cld
    lea rcx, [rsp+56]
    sub rsp, 28h                ; shadow space, and RSP is a multiple of 16
    call pt_fault
    add rsp, 28h
    pop r11
    pop r10
    pop r9
    pop r8
    pop rdx
    pop rcx
    pop rax
    add rsp, 8                  ; the error code
    iretq
pt_gate ENDP
END
