; hvbench.asm - instruction loops and the wire v5 request for
; lab\guest\hvbench.c. Assemble with ml64 (x64 only). The loops are in
; assembly so the compiler cannot change the instruction under test.
;
; What orders each clock comparison of hvbench.c (AMD APM vol. 3, 24594
; rev. 3.39: LFENCE p. 221, RDTSC p. 443, RDTSCP p. 445):
;   comparison                         earlier read        later read
;   sample vs. predecessor (RDTSC)     LFENCE; RDTSC       LFENCE; RDTSC
;   sample vs. predecessor (RDTSCP)    RDTSCP              RDTSCP: waits for all earlier
;                                                          instructions to execute
;   harness chain, edges (TSC)         LFENCE; RDTSC;      LFENCE; RDTSC; LFENCE (harness_tsc),
;                                      LFENCE              or the loop's LFENCE; RDTSC / RDTSCP
;   last sample vs. read after loop    loop's last read    LFENCE; RDTSC; LFENCE (harness_tsc)
;   harness QPC vs. adjacent harness   the earlier one     the later one: harness_tsc is fenced
;   TSC read (batch, run, window)                          on both sides
;   QPC chain, edges, samples          QueryPerformanceCounter, monotonic as Windows defines
;                                      it; above the lab hypervisor an I/O intercept
;   cross-processor handover           publisher: RDTSC, stores, then a locked exchange;
;                                      receiver: load that sees the token, LFENCE, RDTSC
; LFENCE keeps RDTSC from executing before earlier instructions only where
; LFENCE is dispatch serializing; HVBENCH_RUN records CPUID Fn8000_0021_EAX[2]
; as lfence_serializing (unknown where that leaf is not listed). Above the
; lab hypervisor every RDTSC is an intercept: the value is computed by the
; hypervisor from its reference sample at that exit (firmware\stock_cpu_exit.h,
; stock_exit_rdtsc), so there the TSC comparisons test that computation. In
; the other arm they rely on LFENCE being dispatch serializing.

HV_WIRE_SENTINEL equ 4856523353454e54h      ; "HVR3SENT", firmware\stock_hypercall.h

_TEXT segment

; UINT64 hvb_wire(UINT64 rcx_packed, UINT64 rdx_operand, UINT64 r8_operand,
;                 UINT64 r11_tag, UINT64 *out_r10, UINT64 by_vmmcall);
;
; One diagnostic wire v5 request. Calling convention: Windows x64.
;   RCX       = packed header, passed to the instruction unchanged in RCX
;   RDX, R8   = operands (class and version for session control), unchanged
;   R9        = caller tag (must be nonzero), moved to R11
;   [RSP+28h] = out_r10 (fifth argument); receives R10 as left by the instruction:
;               ACCEPTED, REJECTED, or the unchanged sentinel when no
;               hypervisor consumed the request
;   [RSP+30h] = by_vmmcall (sixth argument): 0 executes CPUID, else VMMCALL.
;               The registers are the same for both.
; Returns: RAX as left by the instruction (reply, failure; unanswered: the
;   plain leaf-1 EAX of CPUID, or whatever VMMCALL did to RAX).
; VMMCALL that no hypervisor intercepts raises #UD (AMD APM vol. 3, 24594
; rev. 3.39, VMMCALL, PDF p. 1831; vol. 2, 24593 rev. 3.46, section 15.18,
; PDF p. 1015). Nothing is handled here and out_r10 is then not written: the
; caller catches the exception, and the unwind data restores RBX.
; Clobbers: RAX, RCX, RDX, R9, R10, R11; CPUID also writes RBX, which is
;   saved and restored. Preserved: RBX, RBP, RSI, RDI, R12-R15, XMM6-XMM15,
;   RSP. R8 is not written by this code. Unwind data covers the RBX save.
hvb_wire proc frame
        push    rbx
        .pushreg rbx
        .endprolog
        mov     r11, r9
        mov     r10, HV_WIRE_SENTINEL
        mov     eax, 1
        cmp     qword ptr [rsp + 38h], 0    ; by_vmmcall: 30h + 8
        jne     wire_by_vmm
        cpuid
        jmp     wire_answered
wire_by_vmm:
        db      0Fh, 01h, 0D9h              ; VMMCALL
wire_answered:
        mov     rcx, [rsp + 30h]            ; out_r10: 28h + 8 for the pushed RBX
        mov     [rcx], r10
        pop     rbx
        ret
hvb_wire endp

; UINT64 hvb_cpuid_loop(UINT32 leaf, UINT64 count);
;
; Executes CPUID(leaf, subleaf 0) count times. Calling convention: Windows x64.
;   ECX = leaf, RDX = count (0 executes nothing).
; R11 is zero for every CPUID, so even leaf 1 can never be taken for a wire
; request (the wire needs a nonzero R11 tag).
; Returns: RAX = sum of the EAX results modulo 2^64 (same work => same sum).
; Clobbers: RAX, RCX, RDX, R8-R11; RBX is saved and restored (unwind data
;   emitted). Preserved: all nonvolatile registers, RSP.
hvb_cpuid_loop proc frame
        push    rbx
        .pushreg rbx
        .endprolog
        mov     r8d, ecx                    ; leaf
        mov     r9, rdx                     ; remaining
        xor     r10, r10                    ; sum of EAX
        xor     r11, r11                    ; never a wire tag
        test    r9, r9
        jz      cpuid_done
cpuid_again:
        mov     eax, r8d
        xor     ecx, ecx
        cpuid
        add     r10, rax                    ; CPUID zero-extends EAX into RAX
        dec     r9
        jnz     cpuid_again
cpuid_done:
        mov     rax, r10
        pop     rbx
        ret
hvb_cpuid_loop endp

; UINT64 hvb_rdtsc_lfence_loop(UINT64 count, UINT64 first_last[2]);
;
; Executes LFENCE; RDTSC count times. Calling convention: Windows x64, leaf.
;   RCX = count (0 executes nothing and writes nothing).
;   RDX = first_last: for count > 0 receives the first sample at [RDX] and
;         the last at [RDX+8]. The pointer is moved to R11 at entry because
;         RDTSC writes EDX. The caller compares them with its own clock reads
;         before and after the call (lab\guest\hvbench.c, run_batch).
; Returns: RAX = number of samples that were lower than their predecessor
;   (0 for a monotonic counter; the first sample is never counted).
; Clobbers: RAX, RDX, R8-R11. RCX is read, not written. Writes 16 bytes at
; first_last. Preserved: all nonvolatile registers, RCX, RSP.
; LFENCE needs SSE2, which every x64 processor has.
hvb_rdtsc_lfence_loop proc
        mov     r11, rdx                    ; first_last
        mov     r9, rcx                     ; remaining
        xor     r8, r8                      ; previous sample
        xor     r10, r10                    ; backward steps
        test    r9, r9
        jz      rdtsc_done
        lfence
        rdtsc
        shl     rdx, 32
        or      rax, rdx
        mov     [r11], rax                  ; first sample
        jmp     rdtsc_compare
rdtsc_again:
        lfence
        rdtsc
        shl     rdx, 32
        or      rax, rdx
rdtsc_compare:
        cmp     rax, r8
        jae     rdtsc_forward
        inc     r10
rdtsc_forward:
        mov     r8, rax
        dec     r9
        jnz     rdtsc_again
        mov     [r11 + 8], r8               ; last sample
rdtsc_done:
        mov     rax, r10
        ret
hvb_rdtsc_lfence_loop endp

; UINT64 hvb_rdtscp_loop(UINT64 count, UINT64 first_last[2]);
;
; Executes RDTSCP count times. Calling convention: Windows x64, leaf.
;   RCX = count (0 executes nothing and writes nothing).
;   RDX = first_last: for count > 0 receives the first sample at [RDX] and
;         the last at [RDX+8]. The pointer is moved to R11 at entry because
;         RDTSCP writes EDX.
; Returns: RAX = number of samples that were lower than their predecessor
;   (0 for a monotonic counter; the first sample is never counted).
; Clobbers: RAX, RCX (RDTSCP loads TSC_AUX into ECX), RDX, R8-R11. Writes
; 16 bytes at first_last. Preserved: all nonvolatile registers, RSP.
; The caller must have seen CPUID Fn8000_0001_EDX[27] = 1: without that
; feature RDTSCP raises #UD (AMD APM vol. 3, RDTSCP).
hvb_rdtscp_loop proc
        mov     r11, rdx                    ; first_last
        mov     r9, rcx                     ; remaining
        xor     r8, r8                      ; previous sample
        xor     r10, r10                    ; backward steps
        test    r9, r9
        jz      rdtscp_done
        rdtscp
        shl     rdx, 32
        or      rax, rdx
        mov     [r11], rax                  ; first sample
        jmp     rdtscp_compare
rdtscp_again:
        rdtscp
        shl     rdx, 32
        or      rax, rdx
rdtscp_compare:
        cmp     rax, r8
        jae     rdtscp_forward
        inc     r10
rdtscp_forward:
        mov     r8, rax
        dec     r9
        jnz     rdtscp_again
        mov     [r11 + 8], r8               ; last sample
rdtscp_done:
        mov     rax, r10
        ret
hvb_rdtscp_loop endp

_TEXT ends
        end
