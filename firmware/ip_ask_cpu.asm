option casemap:none

; The way into the questions of ip_ask_cpu.h and back, the exception gates, and the instructions
; that are asked. Microsoft x64, CPL 0. The offsets of IpQWorld are asserted there. One processor
; at a time: the words below are there once. Page numbers are physical pages of the AMD APM
; volumes 1-5 PDF, vol. 2 (24593 Rev. 3.46) where no other volume is named.

EXTERN ip_q_questions:PROC      ; void ip_q_questions(IpQWorld *)

; IpQWorld
WCr3        EQU 0
WCr4        EQU 8
WTop        EQU 10h
WEnterTop   EQU 18h
WGdtr       EQU 20h
WIdtr       EQU 30h
WStatus     EQU 40h
WDone       EQU 44h
WCame       EQU 48h
KRsp        EQU 50h
KCr0        EQU 58h
KCr3        EQU 60h
KCr4        EQU 68h
KEfer       EQU 70h
KDr         EQU 78h             ; DR0 to DR3, DR6, DR7
KGdtr       EQU 0B0h
KIdtr       EQU 0C0h
KSel        EQU 0D0h            ; ES, CS, SS, DS
KXmm        EQU 0E0h            ; XMM6 to XMM15

EFER        EQU 0C0000080h

.data
ALIGN 8
PUBLIC ip_q_vector, ip_q_error, ip_q_cr2, ip_q_rip, ip_q_db_count, ip_q_db_dr6, ip_q_db_rip, ip_q_ints
ip_q_world      dq 0            ; the one that ip_q_run works for
ip_q_resume     dq 0            ; where an expected exception goes on; 0: none is expected
ip_q_cr2        dq 0
ip_q_rip        dq 0            ; of an exception that was not expected
ip_q_db_dr6     dq 0            ; of the first #DB since ip_q_break began,
ip_q_db_rip     dq 0            ; and its return address. Against the rule of ip_image.h it holds an
                                ; address of this image when that is copied; the copy does not use it
ip_q_vector     dd 0            ; of the last exception, 0 for none
ip_q_error      dd 0            ; its error code
ip_q_db_count   dd 0
ip_q_ints       dd 0            ; how often INT 40h has arrived

.code

; Expect an exception: it goes on at `to`, with every register as at the fault. Clobbers RAX.
EXPECT MACRO to
    lea     rax, to
    mov     ip_q_vector, 0
    mov     ip_q_resume, rax
ENDM
; Return the vector of the exception that came, or 0.
ANSWER MACRO
    mov     ip_q_resume, 0
    mov     eax, ip_q_vector
    ret
ENDM

; One gate for each of the vectors 0 to 31, 16 bytes apart. An error code comes with 8, 10 to 14, 17
; and 21 (vol. 2 pp. 716-724), 29 (p. 1084) and 30 (p. 1050); for the others a 0 takes its place.
gate MACRO vector
    ALIGN 16
    IF (vector NE 8) AND ((vector LT 10) OR (vector GT 14)) AND (vector NE 17) AND (vector NE 21) AND (vector NE 29) AND (vector NE 30)
    push    0
    ENDIF
    push    vector
    jmp     ip_q_trap
ENDM

ALIGN 16
PUBLIC ip_q_gates
ip_q_gates LABEL NEAR
v = 0
REPT 32
    gate %v
    v = v + 1
ENDM

; An expected exception is written down and goes on where ip_q_resume says. Any other one ends the
; questions of this processor: ip_q_run puts everything back and returns 1.
ip_q_trap PROC
    push    rax                 ; vector +8, error code +16, RIP +24
    mov     rax, [rsp+8]
    mov     ip_q_vector, eax
    mov     rax, [rsp+16]
    mov     ip_q_error, eax
    mov     rax, cr2
    mov     ip_q_cr2, rax
    mov     rax, ip_q_resume
    test    rax, rax
    jz      stranger
    mov     ip_q_resume, 0
    mov     [rsp+24], rax
    pop     rax
    add     rsp, 16
    iretq
stranger:
    mov     rax, [rsp+24]
    mov     ip_q_rip, rax
    mov     rbx, ip_q_world
    mov     dword ptr [rbx+WStatus], 1
    jmp     ip_q_leave
ip_q_trap ENDP

; #DB. The processor writes B3 to B0 of DR6 each time and does not clear bits 15:13 (p. 857), so the
; gate sets DR6 back.
PUBLIC ip_q_db_gate
ip_q_db_gate PROC
    push    rax
    cmp     ip_q_db_count, 0
    jne     again
    mov     rax, dr6
    mov     ip_q_db_dr6, rax
    mov     rax, [rsp+8]
    mov     ip_q_db_rip, rax
again:
    inc     ip_q_db_count
    mov     eax, 0FFFF0FF0h
    mov     dr6, rax
    pop     rax
    iretq
ip_q_db_gate ENDP

; INT 40h of ip_q_break. Its first instruction is where a #DB that MOV SS held back is expected.
PUBLIC ip_q_int_gate
ip_q_int_gate PROC
    inc     ip_q_ints
    iretq
ip_q_int_gate ENDP

; An NMI is dropped: nobody on these tables could handle it.
PUBLIC ip_q_nmi_gate
ip_q_nmi_gate PROC
    iretq
ip_q_nmi_gate ENDP

; uint32_t ip_q_run(IpQWorld *world);
;
; Call ip_q_questions(world) with interrupts off, on the page tables, GDT, IDT, CR4 and stack of
; `world`, with CR0 = 80010033h (CD and NW as found), and put everything back: these, RFLAGS, EFER,
; DR0 to DR3, DR6, DR7, the segment registers, the nonvolatile registers and XMM6 to XMM15. FS, GS,
; TR and LDTR are never loaded, for a TR of 0 could not be put back. CR2 keeps what the last page
; fault left. DebugCtl is not put back: the #DBs of ip_q_break clear its LBR and BTF (pp. 873-874),
; before it is read as a question. A machine check ends the questions as any other exception does,
; but one that comes while an exception is expected is taken for the answer, with VECTOR 12h.
; Between the load of CR3 and LIDT, two instructions, an NMI is a shutdown: the IDT found is not mapped.
; Both sets of page tables map this code, `world` and what the questions use to itself.
; Returns 0; 1 after an exception that no question expected, which ends them, with ip_q_vector,
; ip_q_error and ip_q_rip; 2 if CR4 has LA57, PCIDE or CET, and then nothing was changed.
PUBLIC ip_q_run
ip_q_run PROC
    push    rbx
    push    rbp
    push    rsi
    push    rdi
    push    r12
    push    r13
    push    r14
    push    r15
    pushfq
    cli
    mov     rbx, rcx
    mov     rax, cr4
    mov     ecx, 2
    test    eax, 821000h        ; CET 23, PCIDE 17, LA57 12 (p. 510)
    jnz     back
    mov     ip_q_world, rbx
    mov     ip_q_resume, 0
    mov     [rbx+KCr4], rax
    mov     rax, cr0
    mov     [rbx+KCr0], rax
    mov     rax, cr3
    mov     [rbx+KCr3], rax
    mov     ecx, EFER
    rdmsr
    shl     rdx, 32
    or      rax, rdx
    mov     [rbx+KEfer], rax
    mov     rax, dr0
    mov     [rbx+KDr], rax
    mov     rax, dr1
    mov     [rbx+KDr+8], rax
    mov     rax, dr2
    mov     [rbx+KDr+16], rax
    mov     rax, dr3
    mov     [rbx+KDr+24], rax
    mov     rax, dr6
    mov     [rbx+KDr+32], rax
    mov     rax, dr7
    mov     [rbx+KDr+40], rax
    sgdt    fword ptr [rbx+KGdtr]
    sidt    fword ptr [rbx+KIdtr]
    mov     word ptr [rbx+KSel], es
    mov     word ptr [rbx+KSel+2], cs
    mov     word ptr [rbx+KSel+4], ss
    mov     word ptr [rbx+KSel+6], ds
    mov     [rbx+KRsp], rsp

    mov     eax, 400h
    mov     dr7, rax
    mov     rax, [rbx+WCr4]     ; PGE is 0 in it: a change of PGE empties the TLB (p. 623)
    mov     cr4, rax
    mov     rax, [rbx+KCr0]
    and     eax, 60000000h
    or      eax, 80010033h      ; PG, WP, NE, ET, MP, PE
    mov     cr0, rax
    mov     rax, [rbx+WCr3]
    mov     cr3, rax
    lgdt    fword ptr [rbx+WGdtr]
    lidt    fword ptr [rbx+WIdtr]
    mov     rsp, [rbx+WTop]
    mov     eax, 10h            ; IpSelData
    mov     ds, ax
    mov     es, ax
    mov     ss, ax
    push    18h                 ; IpSelCode
    lea     rax, inside
    push    rax
    DB 48h, 0CBh                ; retf, 64-bit
inside:
    movaps  [rbx+KXmm], xmm6
    movaps  [rbx+KXmm+10h], xmm7
    movaps  [rbx+KXmm+20h], xmm8
    movaps  [rbx+KXmm+30h], xmm9
    movaps  [rbx+KXmm+40h], xmm10
    movaps  [rbx+KXmm+50h], xmm11
    movaps  [rbx+KXmm+60h], xmm12
    movaps  [rbx+KXmm+70h], xmm13
    movaps  [rbx+KXmm+80h], xmm14
    movaps  [rbx+KXmm+90h], xmm15
    mov     dword ptr [rbx+WStatus], 0
    mov     rcx, rbx
    sub     rsp, 20h            ; shadow space; a multiple of 16 before the call
    call    ip_q_questions
ip_q_leave::                    ; RBX = world, on the page tables and the IDT of `world`
    mov     rsp, [rbx+WTop]
    mov     eax, 400h
    mov     dr7, rax
    movaps  xmm6, [rbx+KXmm]
    movaps  xmm7, [rbx+KXmm+10h]
    movaps  xmm8, [rbx+KXmm+20h]
    movaps  xmm9, [rbx+KXmm+30h]
    movaps  xmm10, [rbx+KXmm+40h]
    movaps  xmm11, [rbx+KXmm+50h]
    movaps  xmm12, [rbx+KXmm+60h]
    movaps  xmm13, [rbx+KXmm+70h]
    movaps  xmm14, [rbx+KXmm+80h]
    movaps  xmm15, [rbx+KXmm+90h]
    mov     eax, dword ptr [rbx+KEfer]
    mov     edx, dword ptr [rbx+KEfer+4]
    mov     ecx, EFER
    wrmsr                       ; before CR3: the tables found may hold NX bits
    mov     rax, [rbx+KCr3]
    mov     cr3, rax
    mov     rax, [rbx+KCr0]
    mov     cr0, rax
    mov     rax, [rbx+KCr4]
    mov     cr4, rax
    lgdt    fword ptr [rbx+KGdtr]
    lidt    fword ptr [rbx+KIdtr]
    mov     es, word ptr [rbx+KSel]
    mov     ds, word ptr [rbx+KSel+6]
    mov     ss, word ptr [rbx+KSel+4]
    mov     rsp, [rbx+KRsp]
    movzx   eax, word ptr [rbx+KSel+2]
    push    rax
    lea     rax, outside
    push    rax
    DB 48h, 0CBh                ; retf, 64-bit
outside:
    mov     rax, [rbx+KDr]
    mov     dr0, rax
    mov     rax, [rbx+KDr+8]
    mov     dr1, rax
    mov     rax, [rbx+KDr+16]
    mov     dr2, rax
    mov     rax, [rbx+KDr+24]
    mov     dr3, rax
    mov     rax, [rbx+KDr+32]
    mov     dr6, rax
    mov     rax, [rbx+KDr+40]
    mov     dr7, rax
    mov     ecx, dword ptr [rbx+WStatus]
back:
    mov     eax, ecx
    popfq
    pop     r15
    pop     r14
    pop     r13
    pop     r12
    pop     rdi
    pop     rsi
    pop     rbp
    pop     rbx
    ret
ip_q_run ENDP

; Where the start page of ip_start_page.h jumps to: 64-bit mode, interrupts off, no stack,
; RCX = IpQWorld. Says that it came, asks, leaves the answer of ip_q_run in the world, says that
; it is done, and halts.
PUBLIC ip_q_enter
ip_q_enter PROC
    mov     dword ptr [rcx+WCame], 1
    mov     rsp, [rcx+WEnterTop]
    mov     rbx, rcx
    sub     rsp, 20h
    call    ip_q_run
    mov     dword ptr [rbx+WStatus], eax
    mov     dword ptr [rbx+WDone], 1
forever:
    cli
    hlt
    jmp     forever
ip_q_enter ENDP

; The instructions. Each routine returns the vector of the exception, or 0 when the instruction was
; carried out. They run inside ip_q_run only, for the gates are the IDT's there.

; uint32_t ip_q_rdmsr(uint32_t msr, uint64_t *value);
PUBLIC ip_q_rdmsr
ip_q_rdmsr PROC
    mov     r8, rdx
    EXPECT  rdmsr_out
    rdmsr
    shl     rdx, 32
    or      rax, rdx
    mov     [r8], rax
rdmsr_out:
    ANSWER
ip_q_rdmsr ENDP

; uint32_t ip_q_wrmsr(uint32_t msr, uint64_t value);
PUBLIC ip_q_wrmsr
ip_q_wrmsr PROC
    mov     r8, rdx
    EXPECT  wrmsr_out
    mov     rax, r8
    shr     rdx, 32
    wrmsr
wrmsr_out:
    ANSWER
ip_q_wrmsr ENDP

; uint32_t ip_q_vmmcall(uint64_t rax, uint64_t rcx, uint64_t rdx, uint64_t *answer);
; The other general registers are 0 at the instruction. *answer is RAX behind it.
PUBLIC ip_q_vmmcall
ip_q_vmmcall PROC
    push    rbx
    push    rbp
    push    rsi
    push    rdi
    push    r9
    mov     r10, rcx
    EXPECT  vmmcall_fault
    mov     rax, r10
    mov     rcx, rdx
    mov     rdx, r8
    xor     ebx, ebx
    xor     ebp, ebp
    xor     esi, esi
    xor     edi, edi
    xor     r8d, r8d
    xor     r9d, r9d
    xor     r10d, r10d
    xor     r11d, r11d
    DB 0Fh, 01h, 0D9h           ; VMMCALL
    pop     r9
    mov     [r9], rax
    jmp     vmmcall_out
vmmcall_fault:
    pop     r9
vmmcall_out:
    pop     rdi
    pop     rsi
    pop     rbp
    pop     rbx
    ANSWER
ip_q_vmmcall ENDP

; uint32_t <routine>(uint64_t page);  RAX = page for the instruction, ECX = 1 for the ASID.
SVM MACRO routine, last
    LOCAL   out_of
PUBLIC routine
routine PROC
    mov     r8, rcx
    EXPECT  out_of
    mov     rax, r8
    mov     ecx, 1
    DB 0Fh, 01h, last
out_of:
    ANSWER
routine ENDP
ENDM
    SVM ip_q_vmrun, 0D8h        ; vol. 3 p. 1832
    SVM ip_q_vmload, 0DAh       ; p. 1829
    SVM ip_q_vmsave, 0DBh       ; p. 1837
    SVM ip_q_clgi, 0DDh         ; p. 1708
    SVM ip_q_invlpga, 0DFh      ; p. 1722

; uint32_t ip_q_xgetbv(uint32_t index, uint64_t *value);
PUBLIC ip_q_xgetbv
ip_q_xgetbv PROC
    mov     r8, rdx
    EXPECT  xgetbv_out
    xgetbv
    shl     rdx, 32
    or      rax, rdx
    mov     [r8], rax
xgetbv_out:
    ANSWER
ip_q_xgetbv ENDP

; uint32_t ip_q_xsetbv(uint32_t index, uint64_t value);
PUBLIC ip_q_xsetbv
ip_q_xsetbv PROC
    mov     r8, rdx
    EXPECT  xsetbv_out
    mov     rax, r8
    shr     rdx, 32
    xsetbv
xsetbv_out:
    ANSWER
ip_q_xsetbv ENDP

; uint32_t ip_q_dr4(uint64_t *value);  and ip_q_dr5. In bytes: the assembler has no name for them.
PUBLIC ip_q_dr4
ip_q_dr4 PROC
    EXPECT  dr4_out
    DB 0Fh, 21h, 0E0h           ; mov rax, dr4
    mov     [rcx], rax
dr4_out:
    ANSWER
ip_q_dr4 ENDP
PUBLIC ip_q_dr5
ip_q_dr5 PROC
    EXPECT  dr5_out
    DB 0Fh, 21h, 0E8h           ; mov rax, dr5
    mov     [rcx], rax
dr5_out:
    ANSWER
ip_q_dr5 ENDP

; uint32_t ip_q_to_dr6(uint64_t value);  and ip_q_to_dr7.
PUBLIC ip_q_to_dr6
ip_q_to_dr6 PROC
    EXPECT  dr6_out
    mov     dr6, rcx
dr6_out:
    ANSWER
ip_q_to_dr6 ENDP
PUBLIC ip_q_to_dr7
ip_q_to_dr7 PROC
    EXPECT  dr7_out
    mov     dr7, rcx
dr7_out:
    ANSWER
ip_q_to_dr7 ENDP

; uint32_t ip_q_nx(const uint64_t *page, uint64_t efer, uint64_t *value);
; Read a page whose entry has the NX bit, with EFER.NXE clear. EFER is `efer` again behind the one
; access, whether it faulted or not. The manual does not list a change of NXE among the events that
; empty the TLB (pp. 623-624), so CR3 is loaded behind each one; there are no global pages here.
PUBLIC ip_q_nx
ip_q_nx PROC
    mov     r9, rcx
    mov     r10, rdx
    EXPECT  nx_out
    mov     rax, r10
    and     eax, 0FFFFF7FFh     ; NXE, bit 11
    shr     rdx, 32
    mov     ecx, EFER
    wrmsr
    mov     rax, cr3
    mov     cr3, rax
    mov     rax, [r9]
    mov     [r8], rax
nx_out:
    mov     rax, r10
    mov     rdx, r10
    shr     rdx, 32
    mov     ecx, EFER
    wrmsr
    mov     rax, cr3
    mov     cr3, rax
    ANSWER
ip_q_nx ENDP

; void ip_q_break(const uint16_t *selector, uint32_t plain);
; A breakpoint of 2 bytes on reads and writes of *selector, which is IpSelData and aligned; then
; MOV SS from there, or with `plain` MOV EAX, and INT 40h right behind it. ip_q_db_count,
; ip_q_db_dr6, ip_q_db_rip and ip_q_ints say what came of it. DR7 is 400h behind it.
PUBLIC ip_q_break, ip_q_int_ss, ip_q_int_plain
ip_q_break PROC
    xor     eax, eax
    mov     ip_q_db_count, eax
    mov     ip_q_ints, eax
    mov     ip_q_db_dr6, rax
    mov     ip_q_db_rip, rax
    mov     dr0, rcx
    mov     eax, 0FFFF0FF0h
    mov     dr6, rax
    mov     eax, 70401h         ; LEN0 = 01b, R/W0 = 11b, bit 10, L0 (pp. 859-861)
    test    edx, edx
    jnz     plain
    mov     dr7, rax
    mov     ss, word ptr [rcx]
ip_q_int_ss::
    int     40h
    jmp     off
plain:
    mov     dr7, rax
    movzx   eax, word ptr [rcx]
ip_q_int_plain::
    int     40h
off:
    mov     eax, 400h
    mov     dr7, rax
    ret
ip_q_break ENDP

; void ip_q_store(uint64_t out[12]);
; SMSW, STR and SLDT, four each: to a 16-bit register, a 32-bit one, a 64-bit one and to memory.
; What an operand does not cover keeps A5h bytes.
STORE MACRO reads, first
    mov     rax, r8
    reads   ax
    mov     [rcx+first], rax
    mov     rax, r8
    reads   eax
    mov     [rcx+first+8], rax
    mov     rax, r8
    reads   rax
    mov     [rcx+first+16], rax
    mov     [rcx+first+24], r8
    reads   word ptr [rcx+first+24]
ENDM
PUBLIC ip_q_store
ip_q_store PROC
    mov     r8, 0A5A5A5A5A5A5A5A5h
    STORE   smsw, 0
    STORE   str, 32
    STORE   sldt, 64
    ret
ip_q_store ENDP

; void ip_q_tsc(uint64_t out[3]);
; RDTSC, RDMSR 10h, RDTSC. MFENCE is serializing (vol. 2 p. 675), so none of them starts early.
PUBLIC ip_q_tsc
ip_q_tsc PROC
    mov     r8, rcx
    mfence
    rdtsc
    mfence
    shl     rdx, 32
    or      rax, rdx
    mov     [r8], rax
    mov     ecx, 10h
    mfence
    rdmsr
    mfence
    shl     rdx, 32
    or      rax, rdx
    mov     [r8+8], rax
    mfence
    rdtsc
    mfence
    shl     rdx, 32
    or      rax, rdx
    mov     [r8+16], rax
    ret
ip_q_tsc ENDP

END
