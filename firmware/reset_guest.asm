option casemap:none

; Guest of the images reset-fixture[-kbc|-port92|-shutdown|-poweroff]
; (build.cmd l1-stock-uefi <preset> reset-fixture..., HV_RESET_FIXTURE = 1 to 5):
; it says on COM1 which way it takes and asks the machine for a reset, or a
; power-off, that way. event_fixture.h copies RfStart..RfEnd into guest pages
; and starts the board's one vCPU here.
;
;   RESET:FIXTURE:WAY=<1 CF9 | 2 KBC | 3 PORT92 | 4 SHUTDOWN | 5 POWEROFF>
;   RESET:FIXTURE:FAIL:STILL RUNNING   the request did nothing
;   RESET:FIXTURE:FAIL:TRAP            an exception the guest did not ask for
;
; The guest cannot tell one start from the next: its memory and its clock chip
; are new each time, and nothing of it is kept outside. So it does the same at
; every start, and whoever runs the image counts the starts in the serial log
; and ends the run at the second.
;
; Entry (event_fixture_build): 64-bit mode, CPL 0, IF = 0, RSP = top of the
; stack page. RCX = the way. Never returns.
;
; "p. N" is a physical page: of Intel's ICH9 datasheet, 316972-004, for the
; ports, of the AMD64 APM volumes 1-5 PDF otherwise (vol. 2, 24593 Rev. 3.46;
; pp. 1401 and 1741 are vol. 3, 24594 Rev. 3.39).

COM1 EQU 3F8h

.code
PUBLIC RfStart, RfEnd, RfTrap, RfGates, RfGatesEnd

RfStart LABEL BYTE
    cld
    mov r12d, ecx
    lea rsi, text_way
    call print
    lea eax, [r12+30h]
    out dx, al
    call crlf
    cmp r12d, 1
    je way_cf9
    cmp r12d, 2
    je way_kbc
    cmp r12d, 3
    je way_port92
    cmp r12d, 4
    je way_shutdown
    cmp r12d, 5
    je way_poweroff
still_running:
    lea rsi, text_still
say_and_halt:
    call print
    call crlf
halt:
    hlt                         ; IF = 0 and no timer: the board stops
    jmp halt

way_cf9:                        ; bit 1 chooses the hard reset, bit 2 going to 1 asks for it (p. 486)
    mov edx, 0CF9h
    mov al, 2
    out dx, al
    mov al, 6
    out dx, al
    jmp still_running

way_kbc:                        ; keyboard controller command: pulse the reset line
    mov al, 0FEh
    out 64h, al
    jmp still_running

way_port92:                     ; INIT_NOW, bit 0 going to 1 (p. 485)
    in al, 92h
    or al, 1
    out 92h, al
    jmp still_running

way_shutdown:
    ; An IDT of 12 interrupt gates with P = 0 (pp. 554, 565). INT3 meets a gate
    ; that is not present: #NP (pp. 718, 1401). Its gate is not present either:
    ; #DF (p. 716), whose gate is not, and the processor shuts down (p. 716).
    ; LIDT reads 10 bytes here: limit, then base (p. 1741).
    sub rsp, 0D0h
    mov rax, 00000E0000080000h  ; selector 08h, type Eh, DPL 0, P = 0
    xor ecx, ecx
next_gate:
    mov [rsp+rcx], rax
    mov qword ptr [rsp+rcx+8], 0
    add ecx, 16
    cmp ecx, 0C0h
    jne next_gate
    mov word ptr [rsp+0C0h], 0BFh
    mov [rsp+0C2h], rsp
    lidt fword ptr [rsp+0C0h]
    int 3
    jmp still_running

way_poweroff:
    ; The ACPI registers at 600h, decoded: PMBASE and ACPI_CNTL of the LPC
    ; bridge, bus 0 device 31 function 0 (pp. 432, 433), through the PCI
    ; configuration ports CF8h and CFCh (UEFI 2.11, physical p. 2295).
    mov edx, 0CF8h
    mov eax, 8000F840h
    out dx, eax
    mov edx, 0CFCh
    mov eax, 600h
    out dx, eax
    mov edx, 0CF8h
    mov eax, 8000F844h
    out dx, eax
    mov edx, 0CFCh
    mov al, 80h
    out dx, al
    mov edx, 604h               ; PM1_CNT: sleep type 7, then SLP_EN with it (p. 507)
    mov ax, 1C00h
    out dx, ax
    mov ax, 3C00h
    out dx, ax
    jmp still_running

RfTrap LABEL BYTE
    lea rsi, text_trap
    jmp say_and_halt

; In: RSI = text, ends with 0. Out: DX = COM1. Clobbers RAX, RSI.
print:
    mov edx, COM1
print_next:
    lodsb
    test al, al
    jz print_done
    out dx, al
    jmp print_next
print_done:
    ret

; In: DX = COM1. Clobbers RAX.
crlf:
    mov al, 13
    out dx, al
    mov al, 10
    out dx, al
    ret

text_way   DB "RESET:FIXTURE:WAY=", 0
text_still DB "RESET:FIXTURE:FAIL:STILL RUNNING", 0
text_trap  DB "RESET:FIXTURE:FAIL:TRAP", 0
RfEnd LABEL BYTE

; IDT gate table (event_fixture.h: EventFixtureGate).
    ALIGN 4
RfGates LABEL DWORD
    dd 0FFFFFFFFh, RfTrap - RfStart
RfGatesEnd LABEL DWORD
END
