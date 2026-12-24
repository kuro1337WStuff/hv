option casemap:none

; The timed loops of ip_cost.h, one per IpCostKind, all of one shape, so that what the
; empty one takes can be taken off the others. In assembly: the compiler neither moves
; nor drops an instruction, and SWAPGS has no intrinsic.
;
; uint64_t <loop>(uint64_t runs, uint64_t operand, uint64_t value);
;
; Runs its instruction in `runs` > 0 turns and returns the counts of the time-stamp
; counter from before the first to behind the last. Microsoft x64, leaf functions; RBX,
; which CPUID writes, is kept. Interrupts are the caller's business.
;
; The reading of the counter: MFENCE, RDTSC, MFENCE. RDTSC is not serializing (AMD APM
; vol. 3, 24594 Rev. 3.39, physical p. 1769). MFENCE is (vol. 2, 24593 Rev. 3.46,
; physical p. 675; vol. 3 p. 1564): it and every instruction before it retire before the
; next one is fetched. So nothing in front of a reading is still under way, and nothing
; behind it has started. It exists where SSE2 does (p. 1564). CPUID serializes as well,
; but it is one of the rows, and a hypervisor below may take it as an exit.
;
; In the loop R10 counts, R11 holds the operand and R8 the value; no instruction timed
; here writes them.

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
    mov     r10, rcx
    mov     r11, rdx
    READTSC
    mov     r9, rax
ENDM

; The head of the loop, at the same alignment in every one of them.
TOP MACRO
    ALIGN 16
@@:
ENDM

TAIL MACRO fn
    dec     r10
    jnz     @B
    READTSC
    sub     rax, r9
    pop     rbx
    ret
fn ENDP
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

END
