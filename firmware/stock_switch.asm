option casemap:none
include stock_xstate.inc
EXTERN RunGprGuest:PROC
.code
PUBLIC StockSwitch
; Microsoft x64, stopped BSP, interrupt-free critical section, no unwind.
; RCX = owned guest VMCB PA, RDX = private 14-qword GPR bank, R8 = distinct
; host VMSAVE page PA, R9 = aligned private StockXstatePair*. Fifth argument
; [rsp+28h] at entry = UINT32 *guest_tpr or 0. All four objects disjoint;
; actual BSP must meet the checked XSAVE contract. Never accept a guest pointer.
;
; Consecutive CR8 read/write exits (08h/18h) are retired in a tight loop
; without swapping host/guest XSAVE or VMSAVE/VMLOAD state, because the guest
; remains resident while only its GPR/TPR view changes. The loop returns to C
; on any other exit or after 1023 handled CR8 exits; the next CR8 exit is left
; unmodified in the VMCB for the C handler so RIP/NextRip semantics stay single.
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
