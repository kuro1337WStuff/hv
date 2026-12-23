option casemap:none

; RDMSR and WRMSR that survive a #GP, for the MSR accesses hv makes for its
; guest (ip_msr.h). Both processor faults of these instructions are #GP(0): an
; MSR the processor does not implement and a value it refuses (APM vol. 3,
; RDMSR, WRMSR). A fault leaves the instruction's registers and memory as they
; were, and its saved RIP is the instruction itself (vol. 2 §8.2.14).

EXTERN ip_msr_gp_other:PROC

.code

; int ip_msr_read(uint32_t msr, uint64_t *value);
; int ip_msr_write(uint32_t msr, uint64_t value);
;
; Calling convention: Microsoft x64, leaf functions without a frame.
; Clobbers: RAX, RCX, RDX, R8 and the flags; every other register is kept.
; ip_msr_read and ip_msr_write return 0, or 1 when the instruction faulted;
; then *value is not written and the MSR is unchanged. They need
; ip_msr_gp_gate in vector 13 of the IDT that is loaded when they run.

PUBLIC ip_msr_read
ip_msr_read PROC
    mov     r8, rdx
IpMsrReadAt::
    rdmsr                       ; EDX:EAX, upper halves zero
    shl     rdx, 32
    or      rax, rdx
    mov     [r8], rax
    xor     eax, eax
    ret
ip_msr_read ENDP

PUBLIC ip_msr_write
ip_msr_write PROC
    mov     rax, rdx            ; WRMSR takes EAX
    shr     rdx, 32
IpMsrWriteAt::
    wrmsr
    xor     eax, eax
    ret
ip_msr_write ENDP

; The #GP gate (vector 13) of the code that calls the two routines above.
;
; It leaves without IRET. The guest may be inside its NMI handler when it reads
; an MSR that faults here, and an IRET would end the masking of further NMIs
; (vol. 2 p. 708) under it.
;
; Entry: as the processor enters a #GP handler in 64-bit mode (vol. 2
; pp. 746-748): [RSP] the error code, then RIP, CS, RFLAGS, RSP, SS. Any stack,
; an IST one too, with 16 bytes free below the frame.
; The IDT gate is an interrupt gate, and its code selector is the CS that
; ip_msr_read and ip_msr_write run with: nothing here loads CS. No shadow stack.
;
; A fault of the RDMSR or WRMSR above: the routine returns 1 to its caller, with
; RFLAGS and RSP as they were at the fault and the nonvolatile registers
; untouched. RAX is 1; the other volatile registers may hold anything.
;
; Any other #GP is not its own: it jumps to ip_msr_gp_other, which the image
; that links this file defines, with the stack and every general register as the
; processor left them at entry. Only the live flags differ; the interrupted ones
; are in the frame.
PUBLIC ip_msr_gp_gate
ip_msr_gp_gate PROC
    push    rax                 ; the frame: error code +8, RIP +16, RFLAGS +32, RSP +40
    lea     rax, IpMsrReadAt
    cmp     [rsp+16], rax
    je      ours
    lea     rax, IpMsrWriteAt
    cmp     [rsp+16], rax
    je      ours
    pop     rax
    jmp     ip_msr_gp_other
ours:
    push    qword ptr [rsp+32]
    popfq                       ; neither MOV below changes a flag
    mov     rsp, [rsp+40]       ; both routines are leaves: their caller's return address
    mov     eax, 1
    ret
ip_msr_gp_gate ENDP

END
