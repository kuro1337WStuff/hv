option casemap:none
; Application-processor (AP) entry for the stock UEFI profile (stock_smp.h).
; "AP" is a logical processor of the machine the hypervisor runs on, started
; by the BSP with INIT + STARTUP (AMD APM vol. 2 §16.5). Linked only when
; HV_STOCK_SMP is non-zero (firmware\build.cmd).

EXTERN StockSmpApMain:PROC

.data
; Filled by the BSP before the first STARTUP IPI, read-only afterwards
; except for the claim bit. StockApTable points to the start table, which the
; BSP allocates with one row for each processor it will start; StockApCount
; is the number of rows. Row n (16 bytes) describes processor slot n+1:
;   +0 DWORD  xAPIC id expected from CPUID Fn0000_0001_EBX[31:24]
;   +4 DWORD  claim bit 0, set once by the arriving processor (lock bts)
;   +8 QWORD  top of that processor's private stack (16-byte aligned)
; StockApMarks[id] is the address of the DWORD in which the processor with
; that 8-bit APIC id leaves the reason of its first fail-stop (1 = host fault,
; 2 = foreign NMI), or 0 for no record. The fail-stops find their processor
; by CPUID because they have no register and no stack to rely on.
; StockNmiBoardStop: see stock_kick.h; written by the stopping processor.
PUBLIC StockApCount, StockApTable, StockApEarlyIdtr, StockApMarks, StockNmiBoardStop
ALIGN 16
StockApTable     QWORD 0
StockApCount     DWORD 0            ; rows in use
StockNmiBoardStop DWORD 0
StockApMarks     QWORD 256 DUP (0)  ; one for each value of an 8-bit APIC id
ALIGN 16
; 10-byte pseudo-descriptor of the shared fail-stop IDT (selector 18h gates,
; IST 0: the handler runs on the interrupted stack) that covers an AP from
; its first stack use until its own TSS is in TR and it loads its own IDT.
StockApEarlyIdtr WORD 0
                 QWORD 0

.code
; StockApEntry: jump target of the real-mode start page (stock_smp_tramp.h).
; Not a C function; never called, never returns.
; Entry: 64-bit mode, CS = 18h and DS/ES/SS = 10h of the start page's GDT,
;   BSP's CR3, CR0 and EFER (LME, NXE, SCE), CR4 subset; interrupts off;
;   RSP undefined; no IDT loaded. Reached by any number of processors.
; Does:  finds the caller's row by its own CPUID initial APIC id, claims it,
;   switches to that row's stack, loads the early fail-stop IDT and calls
;   StockSmpApMain(slot) with Microsoft x64 conventions (RCX = slot >= 1,
;   32 bytes of shadow space, RSP 16-byte aligned at the CALL).
; A processor with no row, or whose row is already claimed, halts here with
;   interrupts off and touches no memory other than the table. It halts in
;   the state of window 1 below (no usable IDT, no stack) and stays there:
;   an NMI that wakes it cannot be delivered.
; Clobbers: everything; nothing is preserved.
;
; Exception and NMI coverage of an AP, in order (maskable interrupts are
; off throughout; SMI and INIT are not covered by any IDT):
;  1. STARTUP IPI .. the LIDT below: no usable IDT and no stack. IDTR is
;     what INIT left (base 0, limit FFFFh, APM vol. 2 Table 14-1) and RSP
;     is 0.
;     - Real-mode part of the start page: that IDTR is the real-mode
;       vector table at address 0. An NMI held while the processor was in
;       the INIT state ("All other interrupts (including SMI and NMI) are
;       held pending until the STARTUP IPI has been accepted", §16.5) is
;       taken here through the vector at 0000:0008 with SS:SP = 0:0, into
;       whatever the firmware left there.
;     - Protected- and long-mode part: address 0 does not hold gates of
;       the current mode, so an exception or NMI cannot be delivered; "if
;       a third interrupting event occurs while transferring control to
;       the #DF handler, the processor shuts down" (§8.2.9).
;     This window cannot be closed from here: a handler needs a stack, and
;     a stack is only known after the row is claimed. It is kept short: the
;     start page and the instructions up to the LIDT, which touch only the
;     start page (checked mapped by the BSP), this file's data and the start
;     table in the processor block (checked mapped by the BSP, both written
;     through the same page tables before the first STARTUP IPI). The BSP
;     sees such a processor only as TIMEOUT:NO START. What
;     the machine underneath does on an AP shutdown is not known from
;     reading.
;  2. the LIDT below .. the LIDT in StockApLoadTables: StockApEarlyIdtr.
;     Its gates have IST = 0, so a handler needs no TSS and runs on the
;     row's stack. Selector 18h is the 64-bit code descriptor in both the
;     start page's GDT and the processor's own GDT.
;  3. after the LIDT in StockApLoadTables: the processor's own IDT, whose
;     gates use IST1 of its own TSS. That IDT is loaded only after LTR.
PUBLIC StockApEntry
StockApEntry PROC
    mov eax, 1
    cpuid
    shr ebx, 24
    mov rsi, qword ptr [StockApTable]
    mov ecx, dword ptr [StockApCount]
ap_next:
    test ecx, ecx
    jz ap_stop
    cmp dword ptr [rsi], ebx
    je ap_found
    add rsi, 16
    dec ecx
    jmp ap_next
ap_found:
    lock bts dword ptr [rsi+4], 0
    jc ap_stop
    mov rsp, qword ptr [rsi+8]
    lidt fword ptr [StockApEarlyIdtr]
    sub rsi, qword ptr [StockApTable]
    shr rsi, 4
    lea rcx, [rsi+1]
    sub rsp, 20h
    call StockSmpApMain
ap_stop:
    cli
    hlt
    jmp ap_stop
StockApEntry ENDP

; void StockApLoadTables(const UINT8 gdtr[10], const UINT8 idtr[10], UINT16 tss)
; Microsoft x64. RCX, RDX = 10-byte pseudo-descriptors (limit, 64-bit base)
; of this processor's own GDT and IDT; R8W = selector of its 64-bit TSS.
; The GDT must hold a flat data descriptor at 10h and a 64-bit code
; descriptor at 18h (same selectors as the start page, so the return
; address and the early IDT's gates stay valid), and an available 64-bit
; TSS at the selector in R8W. Loads GDTR, DS/ES/SS = 10h, FS/GS = 0, TR,
; then IDTR, and CS = 18h through a far return. Clobbers RAX; preserves
; all else.
; Precondition: interrupts off, called once per processor on its own
; stack, with the early fail-stop IDT (IST 0 gates) loaded.
; Order: the caller's IDT may name IST stacks, and an IST gate takes its
; stack pointer from the TSS that TR selects (APM vol. 2 §8.9.4, §12.2.5).
; Until LTR has run, TR is what INIT left: selector 0, base 0, limit FFFFh
; (Table 14-1), typed "Busy 16-Bit TSS" (Table 14-2). A gate with IST
; index 1 would then take RSP from offset 24h of that base, i.e. from
; linear address 24h, which is not a stack pointer of ours. The new IDT is
; therefore loaded only after LTR; up to that LIDT an exception or NMI
; still goes through the early IDT on this stack.
PUBLIC StockApLoadTables
StockApLoadTables PROC
    lgdt fword ptr [rcx]
    mov eax, 10h
    mov ds, ax
    mov es, ax
    mov ss, ax
    xor eax, eax
    mov fs, ax
    mov gs, ax
    ltr r8w
    lidt fword ptr [rdx]        ; IST gates only now that TR names the TSS
    pop rax
    push 18h
    push rax
    db 48h, 0cbh                ; retfq: 64-bit far return (ml64 has no mnemonic)
StockApLoadTables ENDP

; The fail-stop of one processor: target of every gate in an AP's IDT except
; an AP's vector-2 gate with HV_STOCK_SMP = 2, and of the first processor's
; other exception vectors there (stock_smp_first_gates). An exception or
; interrupt is a stop for that processor only. During bring-up the BSP sees the
; processor's last stage and reports a timeout; later a waiter finds it silent.
; Not a C function: entered through a gate, never returns, never executes
; IRET. Uses no stack beyond the gate's frame. Clobbers RAX, RBX, RCX, RDX,
; RSI. Leaves mark 1 (host fault) through StockMarkAndHalt.
PUBLIC StockApFault
StockApFault PROC
    cli
    mov esi, 1
    jmp StockMarkAndHalt
StockApFault ENDP

; The fail-stop of a processor that took an NMI outside the windows while the
; board was not stopped (stock_kick.h). Entered by a jump from StockNmiGate
; with the interrupt frame at RSP and NMIs masked; never returns, never
; executes IRET. Uses no stack. Clobbers RAX, RBX, RCX, RDX, RSI.
; Leaves mark 2 (foreign NMI) through StockMarkAndHalt.
PUBLIC StockNmiStop
StockNmiStop PROC
    mov esi, 2
    jmp StockMarkAndHalt
StockNmiStop ENDP

; The common end of the two fail-stops; jumped to, never called, never
; returns. ESI = the mark. Stores it in the DWORD StockApMarks names for this
; processor's APIC id, if any, and only while that DWORD is 0: the first
; reason stays when a processor already stopped on one is reached by the
; other (an NMI after a host fault, the #SX of a redirected INIT after a
; foreign NMI). Then halts, again after every wake. Uses no stack. Clobbers
; RAX, RBX, RCX, RDX.
StockMarkAndHalt PROC PRIVATE
    mov eax, 1
    cpuid
    shr ebx, 24                     ; 0..255: zero-extends into RBX
    lea rax, StockApMarks
    mov rcx, qword ptr [rax+rbx*8]
    test rcx, rcx
    jz mark_stop
    xor eax, eax
    lock cmpxchg dword ptr [rcx], esi
mark_stop:
    hlt
    jmp mark_stop
StockMarkAndHalt ENDP

; __declspec(noreturn) void StockApPark(void)
; Final state of an AP in this profile: interrupts off, halted. If the
; caller executed CLGI, INIT, NMI, INTR and SMI stay held pending while
; GIF = 0 (APM vol. 2 §15.17 Table 15-10), so nothing wakes it until RESET.
PUBLIC StockApPark
StockApPark PROC
    cli
park_stop:
    hlt
    jmp park_stop
StockApPark ENDP
END
