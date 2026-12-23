option casemap:none

; Debug register probe guest (build.cmd l1-stock-uefi <preset> dr-probe).
; event_fixture.h copies DrpStart..DrpEnd into guest pages and starts the
; board's one vCPU here, with the tables, GDT, IDT and stack it builds for a
; fixture guest. It decides nothing and prints nothing: stock_dr_probe.h does
; both, and describes the cases.
;
; Entry: 64-bit CPL 0, IF = 0, RSI = first trap page (each starts with RET and
; has never been executed), RSP = top of the stack page.
;
; VMMCALL, command in RAX (stock_dr_probe.h):
;   1  RCX = case word. A KEEP case returns RDX = the DR7 to load.
;   2  RCX, RDX, R8, R9 = DR0-DR3 as read back.
;   3  RCX = n, RDX, R8, R9, R10 = RIP, RFLAGS, DR6, DR7 of the n-th entry of
;      the #DB handler.
;   4  RCX = number of its entries, RDX = the RIP a processor pushes.
;   5  done.
;   6  RCX = quadword at the handler's RSP on an unexpected event.
;
; The whole blob lies in one page: no fetch in a case but that of INSN-PAGE
; meets a page that is not executable yet. Nothing is written but the stack.
;
; Registers held over the cases: EBP = 0 or NATIVE, R14 = first trap page,
; R15 = the log, R12 = scratch of one case, R13 = the RIP wanted.
; Log: [R15] = entries of the #DB handler; [R15 + 20h * n], n = 1..4: RIP,
; RFLAGS, DR6, DR7 of the n-th.

CALL_CASE    EQU 1
CALL_KEEP    EQU 2
CALL_HIT     EQU 3
CALL_END     EQU 4
CALL_DONE    EQU 5
CALL_TRAP    EQU 6
NATIVE       EQU 100h
KEEP         EQU 200h
KEEPS        EQU 7
HITS         EQU 4              ; entries logged; the last of them disarms DR7
HITS_MAX     EQU 8              ; more end the run
KEEP_VALUE   EQU 2A0000001000h  ; STOCK_DRP_GUEST(0); the next ones 1000h apart
LOG_BYTES    EQU 100h
LOG_SS       EQU 0C0h           ; in the log area: a data selector for MOV SS
DR6_NONE     EQU 0FFFF0FF0h
DR7_OFF      EQU 400h
DR7_INSN     EQU 000000401h     ; L0; instruction
DR7_WRITE4   EQU 0000D0401h     ; L0; write, 4 bytes
DR7_ACCESS4  EQU 0000F0401h     ; L0; read or write, 4 bytes
DR7_ACCESS2  EQU 000070401h     ; L0; read or write, 2 bytes
DR7_WRITE8   EQU 000090401h     ; L0; write, 8 bytes
DR7_IO1      EQU 000020401h     ; L0; I/O with CR4.DE, 1 byte
DR7_GD       EQU 000002400h
CR4_DE       EQU 8
RFLAGS_RF    EQU 10000h
SEL_DATA     EQU 10h            ; event_fixture.h EF_SEL_DATA
VEC_DB       EQU 1
VEC_SOFT     EQU 50h

drp_begin MACRO number          ;; name the case, empty the log and DR6
    mov ecx, number
    or ecx, ebp
    mov eax, CALL_CASE
    vmmcall
    mov qword ptr [r15], 0
    mov eax, DR6_NONE
    mov dr6, rax
ENDM

drp_arm MACRO control           ;; RAX = address; clobbers RAX
    mov dr0, rax
    mov eax, control
    mov dr7, rax
ENDM

.code
PUBLIC DrpStart, DrpEnd, DrpDb, DrpSoft, DrpTrap, DrpGates, DrpGatesEnd

DrpStart LABEL BYTE
    cld
    sub rsp, LOG_BYTES
    mov r15, rsp
    mov r14, rsi
    mov word ptr [r15+LOG_SS], SEL_DATA

    ; ---- DR0-DR3 over an exit ----
    xor ebp, ebp
drp_keep:
    mov ecx, ebp
    or ecx, KEEP
    mov eax, CALL_CASE
    vmmcall
    mov r11, rdx
    mov rax, KEEP_VALUE
    mov dr0, rax
    add rax, 1000h
    mov dr1, rax
    add rax, 1000h
    mov dr2, rax
    add rax, 1000h
    mov dr3, rax
    mov dr7, r11
    xor eax, eax
    cpuid                       ; the exit
    mov eax, DR7_OFF
    mov dr7, rax
    mov rcx, dr0
    mov rdx, dr1
    mov r8, dr2
    mov r9, dr3
    mov eax, CALL_KEEP
    vmmcall
    inc ebp
    cmp ebp, KEEPS
    jb drp_keep

    ; ---- breakpoints: first with the #DB intercepted, then without ----
    xor ebp, ebp
drp_breaks:
    drp_begin 0                 ; INSN
    lea r13, drp_insn
    mov rax, r13
    drp_arm DR7_INSN
drp_insn:
    nop
    call drp_end

    drp_begin 1                 ; INSN-EXIT
    lea r13, drp_insn_exit
    mov rax, r13
    drp_arm DR7_INSN
    xor eax, eax
drp_insn_exit:
    cpuid
    call drp_end

    drp_begin 2                 ; INSN-PAGE: page 0, NATIVE page 1
    mov r13d, ebp
    shl r13, 4
    add r13, r14
    mov rax, r13
    drp_arm DR7_INSN
    call r13                    ; its RET
    call drp_end

    drp_begin 3                 ; DATA-W
    lea r13, drp_data_w
    lea rax, [r15+LOG_SS+8]
    drp_arm DR7_WRITE4
    mov dword ptr [r15+LOG_SS+8], eax
drp_data_w:
    call drp_end

    drp_begin 4                 ; DATA-R
    lea r13, drp_data_r
    lea rax, [r15+LOG_SS+8]
    drp_arm DR7_ACCESS4
    mov eax, dword ptr [r15+LOG_SS+8]
drp_data_r:
    call drp_end

    drp_begin 5                 ; IO
    mov rax, cr4
    or eax, CR4_DE
    mov cr4, rax
    lea r13, drp_io
    mov edx, 3FDh               ; COM1 line status: reading it changes nothing here
    mov eax, edx
    drp_arm DR7_IO1
    in al, dx
drp_io:
    mov eax, DR7_OFF
    mov dr7, rax                ; before CR4.DE changes what DR7 means
    mov rax, cr4
    and eax, NOT CR4_DE
    mov cr4, rax
    call drp_end

    drp_begin 6                 ; SS-NOP
    lea r13, drp_ss_nop
    lea rax, [r15+LOG_SS]
    drp_arm DR7_ACCESS2
    mov ss, word ptr [r15+LOG_SS]
    nop
drp_ss_nop:
    call drp_end

    drp_begin 7                 ; SS-EXIT
    lea r13, drp_ss_exit
    lea rax, [r15+LOG_SS]
    drp_arm DR7_ACCESS2
    xor eax, eax
    mov ss, word ptr [r15+LOG_SS]
    cpuid
drp_ss_exit:
    call drp_end

    drp_begin 8                 ; INT-STACK
    lea r13, DrpSoft
    mov r12, rsp
    and rsp, -16
    lea rax, [rsp-28h]          ; where the frame's RIP goes
    drp_arm DR7_WRITE8
    int VEC_SOFT
    mov eax, DR7_OFF
    mov dr7, rax                ; before the CALL below pushes there
    mov rsp, r12
    call drp_end

    add ebp, NATIVE
    cmp ebp, NATIVE
    je drp_breaks

    ; GD last, NATIVE before INTERCEPTED: if GD is still set in the handler,
    ; its own MOV from DR6 faults and the run ends there.
    mov ebp, NATIVE
drp_gd_next:
    drp_begin 9
    lea r13, drp_gd
    xor eax, eax
    drp_arm DR7_GD
drp_gd:
    mov rax, dr0
    call drp_end
    sub ebp, NATIVE
    jz drp_gd_next

    mov eax, CALL_DONE
    vmmcall
drp_finished:
    hlt
    jmp drp_finished

; Disarm and hand the log over. In: R13 = the RIP wanted. Clobbers all but
; EBP, R12-R15 and RSP.
drp_end:
    mov eax, DR7_OFF
    mov dr7, rax
    xor ebx, ebx
drp_end_next:
    inc ebx
    cmp rbx, [r15]
    ja short drp_end_all
    cmp ebx, HITS
    ja short drp_end_all
    mov rdi, rbx
    shl rdi, 5
    add rdi, r15
    mov rcx, rbx
    mov rdx, [rdi]
    mov r8, [rdi+8]
    mov r9, [rdi+10h]
    mov r10, [rdi+18h]
    mov eax, CALL_HIT
    vmmcall
    jmp drp_end_next
drp_end_all:
    mov rcx, [r15]
    mov rdx, r13
    mov eax, CALL_END
    vmmcall
    ret

; #DB. Counts before it touches a debug register: with GD still set the first
; MOV would fault into this handler again. Sets RF in the frame, so that the
; instruction of an instruction breakpoint runs when the frame is returned to.
DrpDb LABEL BYTE
    push rax
    push rcx
    inc qword ptr [r15]
    mov rcx, [r15]
    cmp ecx, HITS_MAX
    ja short drp_db_many
    cmp ecx, HITS
    ja short drp_db_logged
    shl ecx, 5
    mov rax, [rsp+10h]          ; pushed RIP
    mov [r15+rcx], rax
    mov rax, [rsp+20h]          ; pushed RFLAGS
    mov [r15+rcx+8], rax
    mov rax, dr6
    mov [r15+rcx+10h], rax
    mov rax, dr7
    mov [r15+rcx+18h], rax
drp_db_logged:
    cmp qword ptr [r15], HITS
    jb short drp_db_armed
    mov eax, DR7_OFF
    mov dr7, rax
drp_db_armed:
    mov eax, DR6_NONE
    mov dr6, rax
    or dword ptr [rsp+20h], RFLAGS_RF
    pop rcx
    pop rax
    iretq
drp_db_many:
    pop rcx
    pop rax

; Every other vector.
DrpTrap LABEL BYTE
    mov rcx, qword ptr [rsp]
    mov eax, CALL_TRAP
    vmmcall
    jmp drp_finished

; The INT of INT-STACK.
DrpSoft LABEL BYTE
    iretq
DrpEnd LABEL BYTE
IF (DrpEnd - DrpStart) GT 1000h
    .ERR <dr_probe_guest.asm: the blob is larger than one page>
ENDIF

; IDT gate table (event_fixture.h: EventFixtureGate): vector, offset from
; DrpStart. FFFFFFFFh is every vector without a pair of its own.
    ALIGN 4
DrpGates LABEL DWORD
    dd VEC_DB,     DrpDb - DrpStart
    dd VEC_SOFT,   DrpSoft - DrpStart
    dd 0FFFFFFFFh, DrpTrap - DrpStart
DrpGatesEnd LABEL DWORD
END
