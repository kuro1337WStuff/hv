option casemap:none
include stock_xstate.inc
EXTERN RunGprGuest:PROC
.code
PUBLIC StockSwitch
; Microsoft x64, stopped BSP, interrupt-free critical section, no unwind.
; RCX = owned guest VMCB PA, RDX = private 14-qword GPR bank, R8 = distinct
; host VMSAVE page PA, R9 = aligned private StockXstatePair*. All four objects
; disjoint; actual BSP must meet the checked XSAVE contract. Never accept a
; guest pointer. Volatile GPRs/flags scratch, caller nonvolatile registers,
; extended segment/MSR state and enabled vector state restored on return.
; RunGprGuest returns after #VMEXIT (including invalid entry); no C, EFI or
; diagnostic calls between the two contexts. No GDT change or SVM enable here.
StockSwitch PROC FRAME
    sub rsp, 48h
    .allocstack 48h
    .endprolog
    mov [rsp+20h], rcx
    mov [rsp+28h], rdx
    mov [rsp+30h], r8
    mov [rsp+38h], r9
    stock_save_x r9, 0
    stock_restore_x r9, 1000h
    mov rax, r8
    vmsave rax
    mov rax, rcx
    vmload rax
    mov rdx, [rsp+28h]
    call RunGprGuest
    mov rax, [rsp+20h]
    vmsave rax
    mov rax, [rsp+30h]
    vmload rax
    mov r9, [rsp+38h]
    stock_save_x r9, 1000h
    stock_restore_x r9, 0
    add rsp, 48h
    ret
StockSwitch ENDP
END
