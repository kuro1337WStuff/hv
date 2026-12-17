option casemap:none

; Guest-hypervisor fixture for the nested SVM profile (build.cmd l1-nested-svm).
;
; Role names as in nested_vmcb.h: this blob is the *guest hypervisor*; the
; eight bytes it stores at guest-physical 10000h are its *nested guest*.
; nested_fixture.h copies NfStart..NfEnd to guest-physical 1000h and enters
; at NfStart in 64-bit mode, CPL 0, identity paging over the first 2 MiB
; (only guest-physical 0..3FFFFh is backed), RSP = 7FF0h, interrupts off,
; an IDT whose vector 6 is NfUd and whose other exception vectors are NfTrap.
; The guest-physical scratch pages listed below are zero at entry.
;
; Fixed guest-physical layout used here:
;   8000h   VMCB12              9000h   host save area (VM_HSAVE_PA)
;   A000h   NPT12 PML4          B000h   NPT12 PDPT
;   C000h   NPT12 PD            D000h   NPT12 PT
;   10000h  nested-guest code   11000h  nested-guest data
; Nested-guest physical: 1000h -> 10000h (read/execute), 2000h -> 11000h
; (read/write, mapped only after the reflected nested page fault).
;
; Register use: R12 = VMCB12 address, R14 = count of #UD taken, EBP = number
; of the failed check. Position independent: only relative branches and
; RIP-relative data inside the blob. No stack use except CALL/RET and the
; #UD frame. Ends in HLT with EAX = 50415353h ("PASS") after writing
; "NESTED:FIXTURE:PASS" to port 3F8h, or EAX = 0BAD00000h + check number
; after "NESTED:FIXTURE:FAIL:nn".
;
; Encodings (AMD64 APM Vol. 3): VMRUN 0F 01 D8, VMLOAD 0F 01 DA, VMSAVE
; 0F 01 DB, STGI 0F 01 DC, CLGI 0F 01 DD, SKINIT 0F 01 DE, INVLPGA 0F 01 DF.

nf_check MACRO n            ;; ZF = 0 -> failure n
    LOCAL passed
    je short passed
    mov ebp, n
    jmp nf_fail
passed:
ENDM
nf_clgi MACRO
    db 0Fh, 01h, 0DDh
ENDM
nf_stgi MACRO
    db 0Fh, 01h, 0DCh
ENDM

.code
PUBLIC NfStart, NfUd, NfTrap, NfEnd
; Standalone entry, not a callable procedure. No input registers besides
; RSP; clobbers RAX, RBX, RCX, RDX, RSI, RBP, R12, R14 and flags. Never returns.
NfStart LABEL BYTE
    cld
    xor r14d, r14d
    mov r12d, 8000h

    ; Control A: VMRUN with EFER.SVME = 0 is #UD (APM 15.5.1).
    mov rax, r12
    vmrun rax
    cmp r14d, 1
    nf_check 1

    ; Admission: SVM, nested paging and NRIPS are advertised.
    mov eax, 80000001h
    xor ecx, ecx
    cpuid
    and ecx, 4
    cmp ecx, 4
    nf_check 2
    mov eax, 8000000Ah
    xor ecx, ecx
    cpuid
    and edx, 9
    cmp edx, 9
    nf_check 3

    ; EFER.SVME = 1 and VM_HSAVE_PA read back.
    mov ecx, 0C0000080h
    rdmsr
    or eax, 1000h
    wrmsr
    xor eax, eax
    rdmsr
    and eax, 1000h
    cmp eax, 1000h
    nf_check 4
    mov ecx, 0C0010117h
    mov eax, 9000h
    xor edx, edx
    wrmsr
    xor eax, eax
    rdmsr
    cmp eax, 9000h
    nf_check 5

    ; SKINIT stays #UD with SVM enabled.
    db 0Fh, 01h, 0DEh
    cmp r14d, 2
    nf_check 6

    ; NPT12: nested-guest physical 1000h -> 10000h, present + user, read-only.
    mov edx, 0A000h
    mov qword ptr [rdx], 0B007h
    mov edx, 0B000h
    mov qword ptr [rdx], 0C007h
    mov edx, 0C000h
    mov qword ptr [rdx], 0D007h
    mov edx, 0D000h
    mov qword ptr [rdx+8], 10005h
    ; Nested guest (real mode): mov ax,4C32h / hlt / mov [2000h],al / hlt
    mov edx, 10000h
    mov dword ptr [rdx], 0F44C32B8h
    mov dword ptr [rdx+4], 0F42000A2h

    ; VMCB12 (APM Appendix B). ASID stays 0 for control B.
    mov dword ptr [r12+00Ch], 01000000h     ; intercept HLT
    mov dword ptr [r12+010h], 1             ; intercept VMRUN
    mov dword ptr [r12+060h], 01000000h     ; V_INTR_MASKING
    mov qword ptr [r12+090h], 1             ; NP_ENABLE
    mov qword ptr [r12+0B0h], 0A000h        ; N_CR3
    mov word ptr [r12+402h], 93h            ; ES
    mov dword ptr [r12+404h], 0FFFFh
    mov word ptr [r12+412h], 9Bh            ; CS
    mov dword ptr [r12+414h], 0FFFFh
    mov word ptr [r12+422h], 93h            ; SS
    mov dword ptr [r12+424h], 0FFFFh
    mov word ptr [r12+432h], 93h            ; DS
    mov dword ptr [r12+434h], 0FFFFh
    mov qword ptr [r12+4D0h], 1000h         ; EFER.SVME
    mov qword ptr [r12+558h], 10h           ; CR0.ET, real mode
    mov qword ptr [r12+560h], 400h          ; DR7
    mov eax, 0FFFF0FF0h
    mov qword ptr [r12+568h], rax           ; DR6
    mov qword ptr [r12+570h], 2             ; RFLAGS
    mov qword ptr [r12+578h], 1000h         ; RIP
    mov qword ptr [r12+5D8h], 0FF0h         ; RSP
    mov rax, 0007040600070406h
    mov qword ptr [r12+668h], rax           ; G_PAT

    ; Control B: illegal VMCB12 (ASID 0) -> VMEXIT_INVALID, no entry.
    nf_clgi
    mov rax, r12
    vmrun rax
    cmp qword ptr [r12+070h], -1
    nf_check 7
    nf_stgi

    ; Run the nested guest to its first HLT.
    mov dword ptr [r12+058h], 1             ; ASID 1
    mov qword ptr [r12+070h], 0
    mov rax, r12
    vmsave rax
    vmload rax
    nf_clgi
    vmrun rax
    cmp rax, r12                            ; host RAX reloaded by #VMEXIT
    nf_check 8
    cmp qword ptr [r12+070h], 78h           ; EXITCODE = VMEXIT_HLT
    nf_check 9
    cmp qword ptr [r12+5F8h], 4C32h         ; nested guest's RAX
    nf_check 10
    cmp qword ptr [r12+578h], 1003h         ; its RIP at the HLT
    nf_check 11
    nf_stgi
    xor eax, eax
    mov ecx, 1
    db 0Fh, 01h, 0DFh                       ; invlpga rax, ecx
    cmp r14d, 2
    nf_check 12

    ; Resume it: the store to 2000h is not mapped by NPT12 -> reflected NPF.
    mov rax, qword ptr [r12+0C8h]           ; nRIP of the HLT
    cmp rax, 1004h
    nf_check 13
    mov qword ptr [r12+578h], rax
    mov rax, r12
    nf_clgi
    vmrun rax
    cmp qword ptr [r12+070h], 400h          ; EXITCODE = VMEXIT_NPF
    nf_check 14
    cmp qword ptr [r12+080h], 2000h         ; EXITINFO2 = faulting address
    nf_check 15
    mov rax, qword ptr [r12+078h]
    and eax, 0Fh
    cmp eax, 6                              ; EXITINFO1: not present, write, user
    nf_check 16
    nf_stgi

    ; Map 2000h -> 11000h read/write and retry the same instruction.
    mov edx, 0D000h
    mov qword ptr [rdx+10h], 11007h
    mov rax, r12
    nf_clgi
    vmrun rax
    cmp qword ptr [r12+070h], 78h
    nf_check 17
    cmp qword ptr [r12+578h], 1007h
    nf_check 18
    mov edx, 11000h
    cmp byte ptr [rdx], 32h                 ; the nested guest's store arrived
    nf_check 19
    mov edx, 0D000h
    mov rax, qword ptr [rdx+10h]
    and eax, 60h
    cmp eax, 60h                            ; Accessed and Dirty set in NPT12
    nf_check 20
    nf_stgi

    lea rsi, nf_pass_text
    mov ecx, nf_pass_len
    call nf_print
    mov eax, 50415353h
    hlt

nf_fail:
    lea rsi, nf_fail_text
    mov ecx, nf_fail_len
    call nf_print
    mov eax, ebp
    shr eax, 4
    call nf_digit
    mov eax, ebp
    call nf_digit
    mov al, 13
    out dx, al
    mov al, 10
    out dx, al
    mov eax, 0BAD00000h
    or eax, ebp
    hlt

nf_digit:                   ; AL low nibble -> one hex digit on port 3F8h
    and eax, 0Fh
    cmp al, 10
    jb short nf_decimal
    add al, 7
nf_decimal:
    add al, 30h
    mov edx, 3F8h
    out dx, al
    ret

nf_print:                   ; RSI = text, ECX = length (> 0)
    mov edx, 3F8h
nf_next:
    lodsb
    out dx, al
    dec ecx
    jnz nf_next
    ret

; #UD handler: interrupt frame without error code at [RSP]. Counts the fault
; and skips the three-byte SVM instruction that raised it.
NfUd LABEL BYTE
    inc r14d
    add qword ptr [rsp], 3
    iretq

; Any other exception vector: failure EEh.
NfTrap LABEL BYTE
    mov ebp, 0EEh
    jmp nf_fail

nf_pass_text db 'NESTED:FIXTURE:PASS', 13, 10
nf_pass_len EQU $ - nf_pass_text
nf_fail_text db 'NESTED:FIXTURE:FAIL:'
nf_fail_len EQU $ - nf_fail_text
NfEnd LABEL BYTE
END
