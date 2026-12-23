option casemap:none

; Guest of the images breakpoints and breakpoints-negative (build.cmd
; l1-stock-uefi <preset> breakpoints[-negative]): hardware breakpoints and the
; #DB of accesses that the processor makes itself and of accesses that end in an
; exit and are made by the board (firmware/stock_breakpoint.h).
;
; event_fixture.h copies BpStart..BpEnd into guest pages and starts the board's
; one vCPU here, with the tables, GDT, IDT and stack it builds for a fixture
; guest. The guest judges and prints; the board has no part in the verdict. In
; the negative image stock_breakpoint_hits() finds nothing (HV_BREAKPOINTS=2):
; the cases marked "board" must fail there, the others must pass.
;
; Pages are physical pages of the AMD64 APM volumes 1-5 PDF, vol. 2 24593
; Rev. 3.46. Every case checks: the number of #DBs; and for the last one the
; pushed RIP, DR6 with B3-B0, BD and BS, that the pushed RFLAGS.RF is clear
; (pp. 517, 713), and what the instruction had done by then (DONE).
;
;   STACK      a timer interrupt pushes its frame on a watched stack: the
;              interrupt is delivered, the #DB comes at the first instruction
;              of its handler, and the handler runs once.
;   INSN       an instruction breakpoint: before the instruction (p. 869).
;   WRITE      a data write, after the instruction (p. 870).
;   ACCESS     a data read, breakpoint on reads and writes.
;   READ-W     a data read, breakpoint on writes: no #DB.
;   The next four meet a page the board has to change first: a nested page fault
;   that restarts the instruction. VMRUN with TF set traps behind the first
;   guest instruction, and RF of the VMCB covers it (p. 990), so each still
;   gives one #DB.
;   PAGE-WRITE a watched store to a page that has been executed.
;   PAGE-STEP  the same, single-stepped: one #DB with BS and B0.
;   PAGE-FETCH a stepped RET on a page never executed. DR1 watches the return
;              address it reads, DR0 its own byte, for data: one #DB with BS and
;              B1, without B0.
;   PAGE-INSN  an instruction breakpoint on a page never executed. The handler
;              sets RF, and the page fault comes behind it. The manual does not
;              say which RF this #VMEXIT saves (p. 990 refers to 15.7.1, pp.
;              992-993, which is silent): with RF saved clear, COUNT is 2.
;   PORT       board: IN from the watched port (pp. 870-871).
;   PORT-WIDE  board: OUT CF8h of four bytes, CF9h is watched. That a
;              breakpoint of one byte is hit by a wider access is the rule of
;              p. 867; p. 870 can be read otherwise for ports.
;   PORT-MISS  the same OUT, CFCh is watched: no #DB.
;   DEVICE     board: a store to the xAPIC through a linear address that is not
;              the physical one. The linear address is watched.
;   DEVICE-READ board: a load from there, breakpoint on reads and writes.
;   DEVICE-PA  the same store, the physical address is watched: no #DB.
;   FLASH      board: a store to the read-only CODE flash.
;   REP        board: REP INSB of four bytes, the third one in memory is
;              watched: one #DB behind it, RIP still on REP, RCX = 1 (p. 870).
;   STEP       board: a single step and a port breakpoint on one IN: one #DB
;              with BS and B0.
;   GD-MISS    DR7.GD set and a breakpoint enabled that the IN does not hit: the
;              board reads DR0-DR3 during that exit. No #DB for the IN, and GD
;              is still set: the next MOV from DR7 raises the #DB, before it
;              executes, with BD (p. 871).
;   GD-HIT     board: the same with a hit: #DB behind the IN, and GD is clear in
;              the handler (p. 860), whose own MOVs from DR6 and DR7 go through.
;
; Serial lines, each ended by CR LF:
;   BP:FIXTURE:<case>:OK
;   BP:FIXTURE:<case>:FAIL:WHY=<COUNT|RIP|DR6|RF|DONE>:GOT=<16 digits>:WANT=<16 digits>
;   BP:FIXTURE:PASS                      the last line when every case passed
;   BP:FIXTURE:FAIL:CASES=<16 digits>    the last line otherwise
;   BP:FIXTURE:TRAP:S0=<[RSP]>:S1=<[RSP+8]>  a vector without a case, or more than
;       HITS_MAX #DBs in one case; the run ends there
; Then the guest masks its timer and halts with IF = 0: GUEST HLT.
;
; Entry (event_fixture_build): 64-bit mode, CPL 0, IF = 0, RBX = xAPIC base, RSP
; = top of the stack page. RCX, RSI and RDI are not used.
; Registers over the cases: RBX = xAPIC base, R15 = the log below the stack's
; top, R14 = failed cases, R13 = the RIP wanted, R12 = scratch of one case.
; Position independent: relative branches and RIP-relative data only. Never
; returns.

HITS_MAX     EQU 4              ; more #DBs in one case end the run
VEC_DB       EQU 1
VEC_TIMER    EQU 42h
SEL_DATA     EQU 10h
CODE_PAGE    EQU 20             ; event_fixture.h EF_P_CODE
PD_PAGE      EQU 2              ; EF_P_PD_RAM
BP_PD        TEXTEQU <BpStart - (CODE_PAGE - PD_PAGE) * 1000h>
TRAP_PAGE    EQU 7              ; EF_P_TRAP: pages that start with RET, not executable yet
BP_TRAP      TEXTEQU <BpStart - (CODE_PAGE - TRAP_PAGE) * 1000h>
STORED       EQU 5A5A1234h
APIC_VA      EQU 1200000h       ; the 2 MiB block of the xAPIC again
FLASH_VA     EQU 1400000h       ; the last 4 MiB of flash start here: FFC00000h
FLASH_AT     EQU FLASH_VA + 90000h ; FFC90000h, CODE flash (W01_CODE_GPA = FFC84000h)
TIMER_COUNT  EQU 2000000        ; one-shot, 2 ms at divide-by-1

DR6_NONE     EQU 0FFFF0FF0h
DR6_B0       EQU 0FFFF0FF1h
DR6_BD       EQU 0FFFF2FF0h
DR6_BS_B0    EQU 0FFFF4FF1h
DR6_BS_B1    EQU 0FFFF4FF2h
DR7_OFF      EQU 400h
DR7_INSN     EQU 000000401h     ; L0; instruction
DR7_WRITE1   EQU 000010401h     ; L0; write, 1 byte
DR7_WRITE4   EQU 0000D0401h     ; L0; write, 4 bytes
DR7_WRITE8   EQU 000090401h     ; L0; write, 8 bytes
DR7_ACCESS4  EQU 0000F0401h     ; L0; read or write, 4 bytes
DR7_IO1      EQU 000020401h     ; L0; I/O with CR4.DE, 1 byte
DR7_FETCH    EQU 000B30405h     ; L0, L1; both read or write; 1 and 8 bytes
DR7_GD       EQU 2000h

LOG_COUNT    EQU 0              ; #DBs of the case
LOG_RIP      EQU 8              ; of the last #DB: the frame, DR6, registers
LOG_FLAGS    EQU 10h
LOG_DR6      EQU 18h
LOG_RAX      EQU 20h
LOG_RCX      EQU 28h
LOG_R12      EQU 30h
LOG_DATA     EQU 38h            ; the quadword DATA at the #DB
LOG_TICKS    EQU 40h            ; timer interrupts of the case
LOG_BAD      EQU 48h            ; DONE: 1 = a value was wrong, and the first one
LOG_GOT      EQU 50h
LOG_WANT     EQU 58h
DATA         EQU 80h            ; what the memory cases access
LOG_BYTES    EQU 100h

bp_text MACRO name, string
name db string
name&_len EQU $ - name
ENDM
bp_say MACRO name               ;; clobbers RAX, RCX, RDX, RSI
    lea rsi, name
    mov ecx, name&_len
    call bp_print
ENDM
;; RAX = address, then the control word; DR7 last. Clobbers RAX.
bp_arm MACRO control
    mov dr0, rax
    mov eax, control
    mov dr7, rax
ENDM
;; DONE: `got` has to be `want`. Clobbers RAX, RCX.
bp_need MACRO got, want
    mov rax, got
    mov ecx, want
    call bp_same
ENDM
;; Judge the case: `count` #DBs, the last with `dr6` at RIP = R13.
bp_end MACRO name, count, dr6
    lea rsi, name
    mov ecx, name&_len
    mov r8d, count
    mov r9d, dr6
    call bp_judge
ENDM

.code
PUBLIC BpStart, BpEnd, BpCodeEnd, BpDb, BpTimer, BpTrap, BpGates, BpGatesEnd

BpStart LABEL BYTE
    cld
    sub rsp, LOG_BYTES
    mov r15, rsp
    xor r14d, r14d
    ; two more 2 MiB blocks, present and writable
    lea rdi, [BP_PD]
    mov eax, 0FEE00083h
    mov [rdi + 8 * (APIC_VA SHR 21)], rax
    mov eax, 0FFC00083h
    mov [rdi + 8 * (FLASH_VA SHR 21)], rax
    mov rax, cr3
    mov cr3, rax
    mov rax, cr4                ; CR4.DE: I/O breakpoints (p. 859)
    or eax, 8
    mov cr4, rax
    mov dword ptr [rbx+0F0h], 1FFh ; SVR: software enable
    mov dword ptr [rbx+3E0h], 0Bh  ; divide by 1
    mov dword ptr [rbx+320h], VEC_TIMER ; one-shot, not masked

    ; ---- STACK. First: a debug image shows EXITINTINFO of this #DB in its
    ; first HV:EXC line (EI=) ----
    call bp_begin
    lea r13, BpTimer
    mov r12, rsp
    and rsp, -16
    lea rax, [rsp-28h]          ; where the frame's RIP goes
    bp_arm DR7_WRITE8
    mov dword ptr [rbx+380h], TIMER_COUNT
    sti
    hlt
    cli
    mov eax, DR7_OFF
    mov dr7, rax                ; before the next CALL pushes there
    mov rsp, r12
    bp_need [r15+LOG_TICKS], 1
    bp_end bp_n_stack, 1, DR6_B0

    ; ---- INSN ----
    call bp_begin
    lea r13, bp_insn
    mov rax, r13
    bp_arm DR7_INSN
bp_insn:
    inc r12d
    bp_need [r15+LOG_R12], 0    ; at the #DB it has not executed
    bp_need r12, 1
    bp_end bp_n_insn, 1, DR6_B0

    ; ---- WRITE ----
    call bp_begin
    lea r13, bp_write
    lea rax, [r15+DATA]
    bp_arm DR7_WRITE4
    mov dword ptr [r15+DATA], 11223344h
bp_write:
    bp_need [r15+LOG_DATA], 11223344h
    bp_end bp_n_write, 1, DR6_B0

    ; ---- ACCESS ----
    call bp_begin
    mov dword ptr [r15+DATA], 55667788h
    lea r13, bp_access
    lea rax, [r15+DATA]
    bp_arm DR7_ACCESS4
    mov eax, dword ptr [r15+DATA]
bp_access:
    bp_need [r15+LOG_RAX], 55667788h
    bp_end bp_n_access, 1, DR6_B0

    ; ---- READ-W ----
    call bp_begin
    lea rax, [r15+DATA]
    bp_arm DR7_WRITE4
    mov eax, dword ptr [r15+DATA]
    bp_end bp_n_read_w, 0, 0

    ; ---- PAGE-WRITE ----
    call bp_begin
    lea rdi, [BP_TRAP]
    call rdi                    ; from here on it is read+execute
    lea r13, bp_page_write
    lea rax, [rdi+8]
    bp_arm DR7_WRITE4
    mov dword ptr [rdi+8], STORED
bp_page_write:
    mov eax, DR7_OFF
    mov dr7, rax
    mov eax, dword ptr [rdi+8]
    bp_need rax, STORED
    bp_end bp_n_page_write, 1, DR6_B0

    ; ---- PAGE-STEP ----
    call bp_begin
    lea rdi, [BP_TRAP+1000h]
    call rdi
    lea r13, bp_page_step
    lea rax, [rdi+8]
    bp_arm DR7_WRITE4
    pushfq
    or dword ptr [rsp], 100h
    popfq
    mov dword ptr [rdi+8], STORED
bp_page_step:
    mov eax, DR7_OFF
    mov dr7, rax
    mov eax, dword ptr [rdi+8]
    bp_need rax, STORED
    bp_end bp_n_page_step, 1, DR6_BS_B0

    ; ---- PAGE-FETCH. The return address lies on a multiple of 16, so that the
    ; frame of the #DB, pushed below it, does not hit it again ----
    call bp_begin
    lea rdi, [BP_TRAP+2000h]
    lea r13, bp_page_fetch
    mov r12, rsp
    and rsp, -16
    sub rsp, 8
    push r13                    ; the RET takes it
    mov rax, rsp
    mov dr1, rax
    mov rcx, rax
    mov rax, rdi
    bp_arm DR7_FETCH
    push SEL_DATA
    push rcx
    pushfq
    or dword ptr [rsp], 100h
    push 8                      ; EF_SEL_CODE
    push rdi
    iretq
bp_page_fetch:
    mov eax, DR7_OFF
    mov dr7, rax
    mov rsp, r12
    bp_end bp_n_page_fetch, 1, DR6_BS_B1

    ; ---- PAGE-INSN ----
    call bp_begin
    lea r13, [BP_TRAP+3000h]
    mov rax, r13
    bp_arm DR7_INSN
    call r13
    bp_end bp_n_page_insn, 1, DR6_B0

    ; ---- PORT ----
    call bp_begin
    call bp_lsr                 ; R12 = what the port returns
    lea r13, bp_port
    mov eax, edx
    bp_arm DR7_IO1
    mov eax, 5Ah
    in al, dx
bp_port:
    bp_need [r15+LOG_RAX], r12d
    bp_end bp_n_port, 1, DR6_B0

    ; ---- PORT-WIDE: the PCI address latch, written and read back ----
    call bp_begin
    lea r13, bp_wide
    mov eax, 0CF9h
    bp_arm DR7_IO1
    mov edx, 0CF8h
    mov eax, 80000000h
    out dx, eax
bp_wide:
    mov eax, DR7_OFF
    mov dr7, rax
    in eax, dx
    bp_need rax, 80000000h
    bp_end bp_n_wide, 1, DR6_B0

    ; ---- PORT-MISS ----
    call bp_begin
    mov eax, 0CFCh
    bp_arm DR7_IO1
    mov edx, 0CF8h
    mov eax, 80000000h
    out dx, eax
    bp_end bp_n_miss, 0, 0

    ; ---- DEVICE: the task priority register, read back at the usual address ----
    call bp_begin
    lea r13, bp_device
    mov edi, APIC_VA + 80h
    mov rax, rdi
    bp_arm DR7_WRITE4
    mov eax, 20h
    mov dword ptr [rdi], eax
bp_device:
    mov eax, DR7_OFF
    mov dr7, rax
    mov eax, dword ptr [rbx+80h]
    mov r12, rax
    bp_need r12, 20h
    bp_end bp_n_device, 1, DR6_B0

    ; ---- DEVICE-READ: what DEVICE stored ----
    call bp_begin
    lea r13, bp_device_read
    mov edi, APIC_VA + 80h
    mov rax, rdi
    bp_arm DR7_ACCESS4
    mov eax, dword ptr [rdi]
bp_device_read:
    bp_need [r15+LOG_RAX], 20h
    bp_end bp_n_device_read, 1, DR6_B0

    ; ---- DEVICE-PA ----
    call bp_begin
    mov edi, APIC_VA + 80h
    lea rax, [rbx+80h]
    bp_arm DR7_WRITE4
    xor eax, eax
    mov dword ptr [rdi], eax
    mov eax, DR7_OFF
    mov dr7, rax
    mov eax, dword ptr [rbx+80h]
    mov r12, rax
    bp_need r12, 0
    bp_end bp_n_device_pa, 0, 0

    ; ---- FLASH: nothing changes there ----
    call bp_begin
    lea r13, bp_flash
    mov edi, FLASH_AT
    mov r12d, dword ptr [rdi]
    mov rax, rdi
    bp_arm DR7_WRITE4
    mov eax, r12d
    not eax
    mov dword ptr [rdi], eax
bp_flash:
    mov eax, DR7_OFF
    mov dr7, rax
    mov eax, dword ptr [rdi]
    bp_need rax, r12d
    bp_end bp_n_flash, 1, DR6_B0

    ; ---- REP: fw_cfg item 0 is "QEMU" ----
    call bp_begin
    mov dword ptr [r15+DATA], 0
    mov edx, 510h
    xor eax, eax
    out dx, ax
    lea r13, bp_rep
    lea rdi, [r15+DATA]
    lea rax, [rdi+2]
    bp_arm DR7_WRITE1
    mov edx, 511h
    mov ecx, 4
bp_rep:
    rep insb
    mov eax, DR7_OFF
    mov dr7, rax
    bp_need [r15+LOG_RCX], 1
    bp_need [r15+LOG_DATA], 4D4551h ; "QEM"
    mov eax, dword ptr [r15+DATA]
    bp_need rax, 554D4551h
    bp_end bp_n_rep, 1, DR6_B0

    ; ---- STEP ----
    call bp_begin
    call bp_lsr
    lea r13, bp_step
    mov eax, edx
    bp_arm DR7_IO1
    mov eax, 5Ah
    pushfq
    or dword ptr [rsp], 100h
    popfq                       ; the trap is due behind the next instruction
    in al, dx
bp_step:
    bp_need [r15+LOG_RAX], r12d
    bp_end bp_n_step, 1, DR6_BS_B0

    ; ---- GD-MISS ----
    call bp_begin
    call bp_lsr
    lea r13, bp_gd
    mov eax, 21h                ; not the port that is read
    bp_arm <DR7_IO1 + DR7_GD>
    mov eax, 5Ah
    in al, dx
    mov rdi, rax
    mov rcx, [r15+LOG_COUNT]    ; none so far
bp_gd:
    mov rax, dr7
    mov esi, ecx
    bp_need rsi, 0
    bp_need rdi, r12d
    bp_end bp_n_gd_miss, 1, DR6_BD

    ; ---- GD-HIT ----
    call bp_begin
    call bp_lsr
    lea r13, bp_gd_hit
    mov eax, edx
    bp_arm <DR7_IO1 + DR7_GD>
    mov eax, 5Ah
    in al, dx
bp_gd_hit:
    ; In the negative image GD is still set here: this MOV is then the first
    ; #DB, with BD and at another RIP.
    mov eax, DR7_OFF
    mov dr7, rax
    bp_need [r15+LOG_RAX], r12d
    bp_end bp_n_gd_hit, 1, DR6_B0

    ; ---- Verdict ----
    test r14, r14
    jnz short bp_failed
    bp_say bp_t_pass
    jmp short bp_halt
bp_failed:
    bp_say bp_t_failed
    mov rax, r14
    call bp_hex
    call bp_crlf
bp_halt:
    cli
    mov dword ptr [rbx+320h], 10000h ; LVT timer masked
bp_halted:
    hlt
    jmp bp_halted

; A case begins: DR7 off, DR6 and the log empty, R12 = 0. Clobbers RAX.
bp_begin:
    mov eax, DR7_OFF
    mov dr7, rax
    mov eax, DR6_NONE
    mov dr6, rax
    xor eax, eax
    mov [r15+LOG_COUNT], rax
    mov [r15+LOG_RIP], rax
    mov [r15+LOG_FLAGS], rax
    mov [r15+LOG_DR6], rax
    mov [r15+LOG_RAX], rax
    mov [r15+LOG_RCX], rax
    mov [r15+LOG_R12], rax
    mov [r15+LOG_DATA], rax
    mov [r15+LOG_TICKS], rax
    mov [r15+LOG_BAD], rax
    mov [r15+DATA], rax
    xor r12d, r12d
    ret

; Out: EDX = COM1's line status port, R12 = its value, which the PORT cases
; read again. Clobbers RAX.
bp_lsr:
    mov edx, 3FDh
    xor eax, eax
    in al, dx
    mov r12d, eax
    ret

; In: RAX = value found, RCX = value wanted. Keeps the first difference.
bp_same:
    cmp rax, rcx
    je short bp_same_yes
    cmp qword ptr [r15+LOG_BAD], 0
    jne short bp_same_yes
    mov qword ptr [r15+LOG_BAD], 1
    mov [r15+LOG_GOT], rax
    mov [r15+LOG_WANT], rcx
bp_same_yes:
    ret

; In: RSI/ECX = the case's name, R8 = #DBs wanted, R9 = DR6 wanted, R13 = RIP
; wanted. Disarms, prints the verdict and counts a failure in R14. Clobbers RAX,
; RCX, RDX, RSI, RDI, R8-R12.
bp_judge:
    mov eax, DR7_OFF
    mov dr7, rax
    push rsi
    push rcx
    bp_say bp_t_head
    pop rcx
    pop rsi
    call bp_print
    lea rdi, bp_w_count
    mov r10, [r15+LOG_COUNT]
    mov r11, r8
    cmp r10, r11
    jne short bp_judge_fail
    test r8, r8
    jz short bp_judge_done
    lea rdi, bp_w_rip
    mov r10, [r15+LOG_RIP]
    mov r11, r13
    cmp r10, r11
    jne short bp_judge_fail
    lea rdi, bp_w_dr6
    mov r10, [r15+LOG_DR6]
    mov r11, r9
    cmp r10, r11
    jne short bp_judge_fail
    lea rdi, bp_w_rf
    mov r10, [r15+LOG_FLAGS]
    and r10d, 10000h
    xor r11d, r11d
    cmp r10, r11
    jne short bp_judge_fail
bp_judge_done:
    lea rdi, bp_w_done
    mov r10, [r15+LOG_GOT]
    mov r11, [r15+LOG_WANT]
    cmp qword ptr [r15+LOG_BAD], 0
    jne short bp_judge_fail
    bp_say bp_t_ok
    ret
bp_judge_fail:
    inc r14
    bp_say bp_t_fail
    movzx ecx, byte ptr [rdi]
    lea rsi, [rdi+1]
    call bp_print
    bp_say bp_t_got
    mov rax, r10
    call bp_hex
    bp_say bp_t_want
    mov rax, r11
    call bp_hex
    jmp bp_crlf

; #DB. Counts before it touches a debug register: with GD still set the first MOV
; would fault into this handler again. Records with DR7 off, because it reads
; what ACCESS watches; clears DR6, sets RF in the frame for an instruction
; breakpoint, ends single stepping and puts DR7 back.
BpDb LABEL BYTE
    push rax
    push rcx
    inc qword ptr [r15+LOG_COUNT]
    cmp qword ptr [r15+LOG_COUNT], HITS_MAX
    ja short bp_db_many
    mov [r15+LOG_RCX], rcx
    mov [r15+LOG_RAX], rax
    mov [r15+LOG_R12], r12
    mov rcx, dr7
    mov eax, DR7_OFF
    mov dr7, rax
    mov rax, [r15+DATA]
    mov [r15+LOG_DATA], rax
    mov rax, [rsp+10h]
    mov [r15+LOG_RIP], rax
    mov rax, [rsp+20h]
    mov [r15+LOG_FLAGS], rax
    mov rax, dr6
    mov [r15+LOG_DR6], rax
    mov eax, DR6_NONE
    mov dr6, rax
    and dword ptr [rsp+20h], NOT 100h
    or dword ptr [rsp+20h], 10000h
    mov dr7, rcx
    pop rcx
    pop rax
    iretq
bp_db_many:
    pop rcx
    pop rax

; Every other vector, and too many #DBs.
BpTrap LABEL BYTE
    mov r12, [rsp]
    mov r13, [rsp+8]
    bp_say bp_t_trap
    mov rax, r12
    call bp_hex
    bp_say bp_t_s1
    mov rax, r13
    call bp_hex
    call bp_crlf
    jmp bp_halt

; The timer interrupt of STACK.
BpTimer LABEL BYTE
    inc qword ptr [r15+LOG_TICKS]
    mov dword ptr [rbx+0B0h], 0 ; EOI
    iretq

bp_crlf:                        ; clobbers RAX, RDX
    mov edx, 3F8h
    mov al, 13
    out dx, al
    mov al, 10
    out dx, al
    ret

; In: RSI = text, ECX = length > 0, DF = 0. Clobbers RAX, RCX, RDX, RSI.
bp_print:
    mov edx, 3F8h
bp_print_next:
    lodsb
    out dx, al
    dec ecx
    jnz short bp_print_next
    ret

; In: RAX, printed as 16 hex digits. Clobbers RAX, RCX, RDX, RSI.
bp_hex:
    mov rsi, rax
    mov ecx, 16
    mov edx, 3F8h
bp_hex_next:
    rol rsi, 4
    mov eax, esi
    and eax, 0Fh
    cmp al, 10
    jb short bp_hex_decimal
    add al, 7
bp_hex_decimal:
    add al, 30h
    out dx, al
    dec ecx
    jnz short bp_hex_next
    ret
BpCodeEnd LABEL BYTE            ; text only from here to BpEnd
; The first fetch from a page exits. Between an access and its #DB that could
; lose the trap (stock_breakpoint.h, limits), so all code lies in one page.
IF (BpCodeEnd - BpStart) GT 1000h
    .ERR <breakpoint_guest.asm: the code is larger than one page>
ENDIF

bp_text bp_t_head,      <'BP:FIXTURE:'>
bp_text bp_t_ok,        <':OK', 13, 10>
bp_text bp_t_fail,      <':FAIL:WHY='>
bp_text bp_t_got,       <':GOT='>
bp_text bp_t_want,      <':WANT='>
bp_text bp_t_pass,      <'BP:FIXTURE:PASS', 13, 10>
bp_text bp_t_failed,    <'BP:FIXTURE:FAIL:CASES='>
bp_text bp_t_trap,      <'BP:FIXTURE:TRAP:S0='>
bp_text bp_t_s1,        <':S1='>
; Reasons: length, text.
bp_w_count   db 5, 'COUNT'
bp_w_rip     db 3, 'RIP'
bp_w_dr6     db 3, 'DR6'
bp_w_rf      db 2, 'RF'
bp_w_done    db 4, 'DONE'
bp_text bp_n_stack,     <'STACK'>
bp_text bp_n_insn,      <'INSN'>
bp_text bp_n_write,     <'WRITE'>
bp_text bp_n_access,    <'ACCESS'>
bp_text bp_n_read_w,    <'READ-W'>
bp_text bp_n_page_write, <'PAGE-WRITE'>
bp_text bp_n_page_step, <'PAGE-STEP'>
bp_text bp_n_page_fetch, <'PAGE-FETCH'>
bp_text bp_n_page_insn, <'PAGE-INSN'>
bp_text bp_n_port,      <'PORT'>
bp_text bp_n_wide,      <'PORT-WIDE'>
bp_text bp_n_miss,      <'PORT-MISS'>
bp_text bp_n_device,    <'DEVICE'>
bp_text bp_n_device_read, <'DEVICE-READ'>
bp_text bp_n_device_pa, <'DEVICE-PA'>
bp_text bp_n_flash,     <'FLASH'>
bp_text bp_n_rep,       <'REP'>
bp_text bp_n_step,      <'STEP'>
bp_text bp_n_gd_miss,   <'GD-MISS'>
bp_text bp_n_gd_hit,    <'GD-HIT'>
BpEnd LABEL BYTE

; IDT gate table (event_fixture.h: EventFixtureGate): vector, offset from
; BpStart. FFFFFFFFh is every vector without a pair of its own.
    ALIGN 4
BpGates LABEL DWORD
    dd VEC_DB,     BpDb - BpStart
    dd VEC_TIMER,  BpTimer - BpStart
    dd 0FFFFFFFFh, BpTrap - BpStart
BpGatesEnd LABEL DWORD
END
