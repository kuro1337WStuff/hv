option casemap:none
include stock_xstate.inc
EXTERN RunGprGuest:PROC
.code
PUBLIC StockSwitch
; Entry stub of the stock BSP (AMD APM vol. 2 §15.5.1 VMRUN, §15.5.2
; VMSAVE/VMLOAD, §15.6 #VMEXIT, §15.17 GIF).
; Calling convention: Microsoft x64, stopped BSP, no unwind.
; RCX = owned guest VMCB PA, RDX = private 14-qword GPR bank, R8 = distinct
; host VMSAVE page PA, R9 = aligned private StockXstatePair*. Fifth argument
; [rsp+28h] at entry = UINT32 *guest_tpr or 0. All four objects disjoint;
; actual BSP must meet the checked XSAVE contract. Never accept a guest pointer.
;
; GIF discipline: precondition GIF = 0. run_standalone_l2 executes CLGI once
; before the run loop and STGI once after it; this stub executes neither.
; VMRUN sets GIF = 1 for the guest and #VMEXIT clears it again, so every
; instruction of L1 between two guest entries runs with host INTR, NMI, SMI
; and INIT held pending. L1 opens no STGI window between exits because it
; has no interrupt handlers after ExitBootServices. While the guest runs, a
; physical NMI, SMI or INIT exits as 61h-63h and is a named stop; a physical
; INTR stays pending, because the caller enters with host RFLAGS.IF = 0 and
; V_INTR_MASKING = 1 lets that saved host IF gate physical INTR (§15.21.1).
;
; State switched here, in order:
;   1 host x87/SSE/AVX image saved, guest image restored (stock_xstate.inc)
;   2 VMSAVE host -> [R8], VMLOAD guest <- VMCB: FS, GS, TR, LDTR with hidden
;     state, KernelGsBase, STAR, LSTAR, CSTAR, SFMASK, SYSENTER_CS/ESP/EIP.
;     VMRUN itself switches none of these.
;   3 RunGprGuest (vcpu_gpr.asm): 14 GPRs from/to the bank around VMRUN;
;     VMRUN switches RAX, RSP, RIP, RFLAGS, CRs, DR6/DR7 and the other
;     segments through the VMCB and the host save area.
;   4 after the last #VMEXIT: VMSAVE guest -> VMCB, VMLOAD host <- [R8], then
;     the extended-state images swapped back.
; Not switched: DR0-DR3 (guest values are never loaded), CR2 and host
; DR6/DR7 (saved and restored once by run_standalone_l2), XCR0 (fixed).
;
; Consecutive CR8 read/write exits (08h/18h) are retired in a tight loop
; without swapping host/guest XSAVE or VMSAVE/VMLOAD state, because the guest
; remains resident while only its GPR/TPR view changes. The loop returns to C
; on any other exit or after 1023 handled CR8 exits; the next CR8 exit is left
; unmodified in the VMCB for the C handler so RIP/NextRip semantics stay single.
; The loop is the same emulation as stock_exit_cr (stock_cpu_exit.h) for exit
; kind CR access; it retires with RIP <- nRIP (VMCB 0C8h) without the range
; check that stock_exit_retire applies on the C path.
; Volatile GPRs/flags scratch, caller nonvolatile registers, extended
; segment/MSR state and enabled vector state restored on return.
; RunGprGuest returns after #VMEXIT (including invalid entry); no C, EFI or
; diagnostic calls between the two contexts. No GDT change or SVM enable here.
StockSwitch PROC FRAME
    sub rsp, 68h
    .allocstack 68h
    .endprolog
    mov [rsp+20h], rcx
    mov [rsp+28h], rdx
    mov [rsp+30h], r8
    mov [rsp+38h], r9
    mov rax, [rsp+90h]          ; fifth argument: UINT32 *guest_tpr
    mov [rsp+40h], rax
    mov qword ptr [rsp+48h], 0  ; handled CR8 exit count in this batch
    stock_save_x r9, 0
    stock_restore_x r9, 1000h
    mov rax, r8
    vmsave rax
    mov rax, rcx
    vmload rax
    mov rcx, [rsp+20h]
    mov rdx, [rsp+28h]
    call RunGprGuest
fast_again:
    mov rax, [rsp+20h]          ; VMCB PA
    mov r10, [rsp+40h]          ; fast CR8 target
    test r10, r10
    jz fast_done
    mov r10, [rax+70h]          ; ExitCode
    cmp r10, 08h                ; CR8 read
    je fast_cr8
    cmp r10, 18h                ; CR8 write
    jne fast_done
fast_cr8:
    test word ptr [rax+412h], 200h ; Cs+2 L bit: only 64-bit code here
    jz fast_done
    mov r11, [rax+78h]          ; Info1: bit63 + GPR number
    mov r9d, r11d
    and r9d, 15
    mov r8, [rsp+40h]           ; UINT32 *guest_tpr
    cmp r10, 08h
    jne fast_cr8_wr
    mov edx, dword ptr [r8]
    shr edx, 4
    and edx, 15
    jmp fast_store_gpr
fast_cr8_wr:
    cmp r9d, 0
    je fc_wr_rax
    cmp r9d, 4
    je fc_wr_rsp
    mov ecx, r9d
    cmp ecx, 3
    je fc_wr_i0
    jb fc_wr_iok
    sub ecx, 2
    jmp fc_wr_iok
fc_wr_i0:
    xor ecx, ecx
fc_wr_iok:
    mov rdx, [rsp+28h]
    mov rdx, [rdx+rcx*8]
    jmp fc_wr_val
fc_wr_rax:
    mov rdx, [rax+5f8h]
    jmp fc_wr_val
fc_wr_rsp:
    mov rdx, [rax+5d8h]
fc_wr_val:
    and edx, 15
    shl edx, 4
    mov dword ptr [r8], edx
    jmp fast_cr8_next
fast_store_gpr:
    ; rdx is zero-extended from the 32-bit CR8 result
    cmp r9d, 0
    je fc_st_rax
    cmp r9d, 4
    je fc_st_rsp
    mov ecx, r9d
    cmp ecx, 3
    je fc_st_i0
    jb fc_st_iok
    sub ecx, 2
    jmp fc_st_iok
fc_st_i0:
    xor ecx, ecx
fc_st_iok:
    mov r11, [rsp+28h]
    mov [r11+rcx*8], rdx
    jmp fast_cr8_next
fc_st_rax:
    mov [rax+5f8h], rdx
    jmp fast_cr8_next
fc_st_rsp:
    mov [rax+5d8h], rdx
fast_cr8_next:
    inc qword ptr [rsp+48h]
    cmp qword ptr [rsp+48h], 400h  ; leave the 1024th exit for the C handler
    jae fast_done
    mov rcx, [rax+0c8h]         ; NextRip
    mov [rax+578h], rcx         ; resume after the CR8 instruction
    mov rcx, [rsp+20h]
    mov rdx, [rsp+28h]
    call RunGprGuest
    jmp fast_again
fast_done:
    mov rax, [rsp+20h]
    vmsave rax
    mov rax, [rsp+30h]
    vmload rax
    mov r9, [rsp+38h]
    stock_save_x r9, 1000h
    stock_restore_x r9, 0
    add rsp, 68h
    ret
StockSwitch ENDP
END
