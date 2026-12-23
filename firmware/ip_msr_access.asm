option casemap:none

; RDMSR and WRMSR that survive a #GP, for the MSR accesses hv makes for its
; guest (ip_msr.h). Both processor faults of these instructions are #GP(0): an
; MSR the processor does not implement and a value it refuses (APM vol. 3,
; RDMSR, WRMSR). A fault leaves the instruction's registers and memory as they
; were, and its saved RIP is the instruction itself (vol. 2 §8.2.14).

.code

; int ip_msr_read(uint32_t msr, uint64_t *value);
; int ip_msr_write(uint32_t msr, uint64_t value);
; int ip_msr_fault_rip(uint64_t *rip);
;
; Calling convention: Microsoft x64, leaf functions without a frame.
; Clobbers: RAX, RCX, RDX, R8 and the flags; every other register is kept.
; ip_msr_read and ip_msr_write return 0, or 1 when the instruction faulted;
; then *value is not written and the MSR is unchanged.
;
; How the fault handler finds the way back: the #GP gate of the code that calls
; these (CPL 0) passes the RIP of its exception frame to ip_msr_fault_rip().
; Nonzero: that RIP was the RDMSR or WRMSR below and now is the address that
; returns 1; the gate discards the error code and leaves with IRETQ, with the
; frame's RSP and the nonvolatile registers as they were at the fault. The
; volatile ones may hold anything. Zero: the fault is not one of these, the
; RIP is untouched and the gate treats it as its own.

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
IpMsrReadFaulted::
    mov     eax, 1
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
IpMsrWriteFaulted::
    mov     eax, 1
    ret
ip_msr_write ENDP

PUBLIC ip_msr_fault_rip
ip_msr_fault_rip PROC
    lea     rax, IpMsrReadAt
    lea     rdx, IpMsrReadFaulted
    cmp     [rcx], rax
    je      found
    lea     rax, IpMsrWriteAt
    lea     rdx, IpMsrWriteFaulted
    cmp     [rcx], rax
    je      found
    xor     eax, eax
    ret
found:
    mov     [rcx], rdx
    mov     eax, 1
    ret
ip_msr_fault_rip ENDP

END
