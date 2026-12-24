option casemap:none

; The timed loops of ip_cost.h, one per IpCostKind, all of one shape, so that what the
; empty one takes can be taken off the others. In assembly: the compiler neither moves
; nor drops an instruction, and SWAPGS has no intrinsic.
;
; uint64_t <loop>(uint64_t runs, uint64_t operand, uint64_t value, uint64_t other);
;
; Runs its instruction in `runs` > 0 turns and returns the counts of the time-stamp
; counter from before the first to behind the last. Microsoft x64, CPL 0, leaf functions;
; the nonvolatile registers are kept. Interrupts are the caller's business, but for the
; loops that wait for one of their own: called with IF = 0, they return with IF = 0.
; What a loop needs of the IDT, the page tables and the MSRs stands at the loop; the
; caller (ip_cost_run.h) sets it up and undoes it outside the time.
;
; The reading of the counter: MFENCE, RDTSC, MFENCE. RDTSC is not serializing (AMD APM
; vol. 3, 24594 Rev. 3.39, physical p. 1769). MFENCE is (vol. 2, 24593 Rev. 3.46,
; physical p. 675; vol. 3 p. 1564): it and every instruction before it retire before the
; next one is fetched. So nothing in front of a reading is still under way, and nothing
; behind it has started. It exists where SSE2 does (p. 1564). CPUID serializes as well,
; but it is one of the rows, and a hypervisor below may take it as an exit.
;
; In the loop R10 counts, R9 holds the first reading, R11 the operand, R8 the value and
; RDI the fourth argument; no instruction timed here writes them, unless its loop says so.

READTSC MACRO
    mfence
    rdtsc
    shl     rdx, 32
    or      rax, rdx
    mfence
ENDM

; Up to the first reading; what follows it prepares registers for the loop.
HEAD MACRO fn
PUBLIC fn
fn PROC
    push    rbx
    push    rsi
    push    rdi
    mov     r10, rcx
    mov     r11, rdx
    mov     rdi, r9
    READTSC
    mov     r9, rax
ENDM

; The head of the loop, at the same alignment in every one of them.
TOP MACRO
    ALIGN 16
@@:
ENDM

; The end of a turn and, behind the last one, the second reading: RAX is the result.
BOTTOM MACRO
    dec     r10
    jnz     @B
    READTSC
    sub     rax, r9
ENDM

DONE MACRO fn
    pop     rdi
    pop     rsi
    pop     rbx
    ret
fn ENDP
ENDM

TAIL MACRO fn
    BOTTOM
    DONE fn
ENDM

; SYSRET to 64-bit code: REX.W (vol. 3 p. 1823, OPERAND_SIZE 64).
SYSRETQ_ MACRO
    db      48h, 0fh, 07h
ENDM

.code

HEAD ip_cost_empty
    TOP
    TAIL ip_cost_empty

HEAD ip_cost_rdtsc
    TOP
    rdtsc
    TAIL ip_cost_rdtsc

HEAD ip_cost_rdtscp
    TOP
    rdtscp
    TAIL ip_cost_rdtscp

HEAD ip_cost_cpuid          ; leaf 0: CPUID writes EAX and ECX, so each turn sets them
    TOP
    xor     eax, eax
    xor     ecx, ecx
    cpuid
    TAIL ip_cost_cpuid

HEAD ip_cost_rdmsr          ; operand: the MSR
    mov     ecx, r11d
    TOP
    rdmsr
    TAIL ip_cost_rdmsr

HEAD ip_cost_wrmsr          ; operand: the MSR; value: what is written
    mov     ecx, r11d
    mov     eax, r8d
    mov     rdx, r8
    shr     rdx, 32
    TOP
    wrmsr
    TAIL ip_cost_wrmsr

HEAD ip_cost_from_cr0
    TOP
    mov     rax, cr0
    TAIL ip_cost_from_cr0

HEAD ip_cost_to_cr0
    TOP
    mov     cr0, r8
    TAIL ip_cost_to_cr0

HEAD ip_cost_to_cr3
    TOP
    mov     cr3, r8
    TAIL ip_cost_to_cr3

HEAD ip_cost_two_roots      ; value and other: two values of CR3; it ends with the second
    TOP
    mov     cr3, r8
    mov     cr3, rdi
    TAIL ip_cost_two_roots

HEAD ip_cost_from_cr4
    TOP
    mov     rax, cr4
    TAIL ip_cost_from_cr4

HEAD ip_cost_to_cr4
    TOP
    mov     cr4, r8
    TAIL ip_cost_to_cr4

HEAD ip_cost_from_cr8
    TOP
    mov     rax, cr8
    TAIL ip_cost_from_cr8

HEAD ip_cost_to_cr8
    TOP
    mov     cr8, r8
    TAIL ip_cost_to_cr8

HEAD ip_cost_invlpg         ; operand: an address in the page
    TOP
    invlpg  byte ptr [r11]
    TAIL ip_cost_invlpg

HEAD ip_cost_wbinvd
    TOP
    wbinvd
    TAIL ip_cost_wbinvd

HEAD ip_cost_wbnoinvd       ; F3 0F 09 (vol. 3 p. 1839)
    TOP
    db      0f3h, 0fh, 09h
    TAIL ip_cost_wbnoinvd

HEAD ip_cost_swapgs         ; twice: GS.base and KernelGSbase end where they were
    TOP
    swapgs
    swapgs
    TAIL ip_cost_swapgs

HEAD ip_cost_in             ; operand: the port
    mov     edx, r11d
    TOP
    in      eax, dx
    TAIL ip_cost_in

HEAD ip_cost_read           ; operand: the address of an aligned DWORD
    TOP
    mov     eax, dword ptr [r11]
    TAIL ip_cost_read

HEAD ip_cost_write          ; operand: the address; value: what is written there
    TOP
    mov     dword ptr [r11], r8d
    TAIL ip_cost_write

HEAD ip_cost_pause
    TOP
    pause
    TAIL ip_cost_pause

; ---- exceptions ----
; The gates below take the frame of an exception at CPL 0 (vol. 2 p. 748) and share the
; registers of the loop that raised it. They know only that one instruction: each is in
; the IDT only while its loop runs.

HEAD ip_cost_ud2            ; vector 6: ip_cost_ud_gate
    TOP
    ud2
    TAIL ip_cost_ud2

PUBLIC ip_cost_ud_gate      ; the saved RIP is that of the UD2 (p. 714), two bytes long
ip_cost_ud_gate PROC
    add     qword ptr [rsp], 2
    iretq
ip_cost_ud_gate ENDP

HEAD ip_cost_int3           ; vector 3: ip_cost_bp_gate
    TOP
    int     3
    TAIL ip_cost_int3

PUBLIC ip_cost_bp_gate      ; the saved RIP is behind the INT3 (p. 713)
ip_cost_bp_gate PROC
    iretq
ip_cost_bp_gate ENDP

; vector 14: ip_cost_pf_gate. operand: the address of a page-table entry; value: the entry
; as it is with the page present; other: an address in that page. It ends present.
HEAD ip_cost_fault
    TOP
    mov     qword ptr [r11], 0
    invlpg  byte ptr [rdi]
    mov     eax, dword ptr [rdi]
    TAIL ip_cost_fault

; The processor loads a translation only where valid entries exist (p. 624): while this one
; is 0 there is none, so that it needs no second INVLPG.
PUBLIC ip_cost_pf_gate
ip_cost_pf_gate PROC
    add     rsp, 8              ; the error code (p. 721)
    mov     qword ptr [r11], r8
    iretq
ip_cost_pf_gate ENDP

; ---- CPL 3 and back ----
; operand: the address of a SYSCALL in a page that CPL 3 may execute. EFER.SCE is 1, LSTAR
; is the label <loop>_in, STAR[47:32] is the CS in use, SFMASK clears IF, and IF is 0.
;
; SYSRET and SYSCALL load no descriptor (vol. 3 pp. 1814 and 1821), so CS ends as it was, and
; SS, which SYSCALL makes CS + 8, is loaded again behind the time. The stack is not used at
; CPL 3. An exception or NMI there would need a TSS with a stack for CPL 0 (vol. 2 p. 748),
; which a firmware may not have: the processor would shut down. None is expected: IF is 0 and
; SYSCALL is the only instruction. RCX and R11 are the instructions' own (p. 1814).

HEAD ip_cost_syscall
    mov     rbx, r11
    mov     edi, ss
    pushfq
    pop     r11
    TOP
    mov     rcx, rbx
    SYSRETQ_
PUBLIC ip_cost_syscall_in
ip_cost_syscall_in::
    swapgs
    swapgs
    BOTTOM
    mov     ss, di
    DONE ip_cost_syscall

; As ip_cost_syscall; besides, value: what SPEC_CTRL has; other: the address of two values
; of CR3, whose tables map this code, the stack and the page alike. It ends with the first,
; which is in use at the call. The order of the steps is ours, not read from a kernel.
HEAD ip_cost_entry
    mov     rbx, r11
    mov     rsi, qword ptr [rdi]
    mov     rdi, qword ptr [rdi+8]
    mov     eax, ss
    push    rax
    pushfq
    pop     r11
    TOP
    mov     rcx, rbx
    SYSRETQ_
PUBLIC ip_cost_entry_in
ip_cost_entry_in::
    swapgs
    mov     cr3, rdi
    mov     ecx, 48h
    mov     eax, r8d
    mov     rdx, r8
    shr     rdx, 32
    wrmsr
    wrmsr                       ; the way back
    mov     cr3, rsi
    swapgs
    BOTTOM
    pop     rcx
    mov     ss, cx
    DONE ip_cost_entry

; ---- interrupts of our own ----
; operand: the address of the local APIC's page; other: that of the register whose write
; makes the interrupt come once; value: what is written. The vector's gate is
; ip_cost_irq_gate, and nothing else has that vector. EBX is 1 until the gate has run.
; The stores are MOVs of a DWORD, the form that the hypervisor carries out (ip_apic_store.h).

; Returns 0 if one did not come within 2^28 looks. That is no time: it only keeps the
; machine from waiting for ever.
HEAD ip_cost_interrupt
    sti
    TOP
    mov     ebx, 1
    mov     esi, 10000000h
    mov     dword ptr [rdi], r8d
irq_wait:
    test    ebx, ebx
    jz      irq_here
    dec     esi
    jnz     irq_wait
    cli
    xor     eax, eax
    jmp     irq_out
irq_here:
    BOTTOM
    cli
irq_out:
    DONE ip_cost_interrupt

; Waits in HLT, without a bound: the caller has seen the same interrupt come before. It is
; held back until HLT, for STI lets one in only behind the instruction that follows it
; (vol. 3 p. 1807), so none is missed. After a foreign one it halts again.
HEAD ip_cost_halt
    TOP
    mov     ebx, 1
    mov     dword ptr [rdi], r8d
hlt_wait:
    sti
    hlt
    cli
    test    ebx, ebx
    jnz     hlt_wait
    TAIL ip_cost_halt

PUBLIC ip_cost_irq_gate     ; EOI is offset B0h, and zero is written there (vol. 2 p. 1146)
ip_cost_irq_gate PROC
    xor     ebx, ebx
    mov     dword ptr [r11+0b0h], ebx
    iretq
ip_cost_irq_gate ENDP

END
