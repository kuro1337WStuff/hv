option casemap:none

; TSC probe guest (build.cmd l1-stock-uefi <preset> tsc-probe[-negative]).
; event_fixture.h copies TscStart..TscEnd into guest pages and starts the
; board's one vCPU here, with the tables, GDT, IDT and stack it builds for a
; fixture guest. Everything the guest sees of the machine is the stock board.
; It decides nothing and prints nothing: stock_tsc_probe.h does both.
;
; Entry: 64-bit CPL 0, IF = 0, RBX = xAPIC base (identity mapped), RSP = top
; of the stack page. RCX (the fixture mode) is not used.
;
; VMMCALL, command in RAX (stock_tsc_probe.h):
;   1  RCX = case. The next VMRUN is measured: read the TSC.
;   2  RDX = the value read, R8 = least difference of 16 back-to-back pairs.
;   3  RCX = case. Returns RDX = turns, R8 = timer count, R9 = LVT timer.
;   4  RCX = 1 if the timer handler ran in the loop, RDX = turns left.
;   5  done.
;   6  RCX = quadword at the handler's RSP on an unexpected event: the
;      interrupted RIP, or the error code for a vector that pushes one.
;
; The handler's flag is a stack slot: a write into the code page would cause a
; nested page fault (the board's write-xor-execute owner), an exit in a loop
; that must have none. The xAPIC is accessed only as MOV [base+index], r32,
; the form the board's MMIO emulation decodes (stock_mmio_exit.h).

CALL_READ       EQU 1
CALL_READ_DONE  EQU 2
CALL_TIMER      EQU 3
CALL_TIMER_DONE EQU 4
CALL_DONE       EQU 5
CALL_TRAP       EQU 6
CASES           EQU 3
PAIRS           EQU 16
VEC_TIMER       EQU 42h         ; STOCK_TSC_VECTOR

apic MACRO register, value      ;; 32-bit store to an xAPIC register
    mov edx, register
    mov eax, value
    mov dword ptr [rbx+rdx], eax
ENDM

tsc64 MACRO                     ;; RAX = TSC; clobbers RDX
    rdtsc
    shl rdx, 32
    or rax, rdx
ENDM

.code
PUBLIC TscStart, TscEnd, TscTimer, TscTrap, TscGates, TscGatesEnd

TscStart LABEL BYTE
    cld
    sub rsp, 64
    mov r15, rsp                ; [r15] = the timer handler's flag
    apic 0F0h, 1FFh             ; SVR: software enable, spurious vector FFh
    apic 3E0h, 0Bh              ; divide configuration: by 1

    xor ebp, ebp
read_case:
    mov eax, CALL_READ
    mov ecx, ebp
    vmmcall
    lfence                      ; the value judged: read in the measured VMRUN
    tsc64
    lfence
    mov r9, rax
    mov r8, -1                  ; least difference of two reads in a row
    mov ecx, PAIRS
read_pair:
    tsc64
    mov rsi, rax
    tsc64
    sub rax, rsi
    cmp rax, r8
    cmovb r8, rax
    dec ecx
    jnz read_pair
    mov rdx, r9
    mov eax, CALL_READ_DONE
    vmmcall
    inc ebp
    cmp ebp, CASES
    jb read_case

    xor ebp, ebp
timer_case:
    mov qword ptr [r15], 0
    mov eax, CALL_TIMER
    mov ecx, ebp
    vmmcall
    mov rsi, rdx                ; turns
    apic 320h, r9d              ; LVT timer
    apic 380h, r8d              ; initial count: starts the one-shot
    mov rcx, rsi
    sti
    test ebp, ebp
    jnz rdtsc_loop
spin_loop:                      ; case 0: nothing here exits
    cmp qword ptr [r15], 0
    jne timer_done
    dec rcx
    jnz spin_loop
    jmp timer_done
rdtsc_loop:                     ; cases 1 and 2: the intercept is the host's choice
    rdtsc
    cmp qword ptr [r15], 0
    jne timer_done
    dec rcx
    jnz rdtsc_loop
timer_done:
    cli
    mov rdx, rcx                ; turns left
    mov rcx, qword ptr [r15]    ; read before anything that exits
    mov eax, CALL_TIMER_DONE
    vmmcall
    apic 380h, 0                ; stop the timer
    sti
    nop                         ; an edge of this case still pending is taken
    nop                         ; here, not in the next case
    cli
    inc ebp
    cmp ebp, CASES
    jb timer_case

    mov eax, CALL_DONE
    vmmcall
finished:
    hlt
    jmp finished

TscTimer LABEL BYTE
    push rax
    push rdx
    mov qword ptr [r15], 1
    apic 0B0h, 0                ; EOI
    pop rdx
    pop rax
    iretq

; Every other vector.
TscTrap LABEL BYTE
    mov rcx, qword ptr [rsp]
    mov eax, CALL_TRAP
    vmmcall
    jmp finished
TscEnd LABEL BYTE

; IDT gate table (event_fixture.h: EventFixtureGate): vector, offset from
; TscStart. FFFFFFFFh is every vector without a pair of its own.
    ALIGN 4
TscGates LABEL DWORD
    dd VEC_TIMER,  TscTimer - TscStart
    dd 0FFFFFFFFh, TscTrap - TscStart
TscGatesEnd LABEL DWORD
END
