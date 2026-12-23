option casemap:none
include stock_xstate.inc
EXTERN RunGprGuest:PROC

.code
; Entry stub of the stock BSP (AMD APM vol. 2 §15.5.1 VMRUN, §15.5.2
; VMSAVE/VMLOAD, §15.6 #VMEXIT, §15.17 GIF).
; Calling convention: Microsoft x64, stopped BSP, no unwind.
; RCX = owned guest VMCB PA, RDX = private 14-qword GPR bank, R8 = distinct
; host VMSAVE page PA, R9 = aligned private StockXstatePair*. All four
; objects disjoint; actual BSP must meet the checked XSAVE contract. Never
; accept a guest pointer.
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
; A forced-exit image (HV_FORCED_EXIT) is the exception: its caller enters
; with host RFLAGS.IF = 1 (STI before the call, CLI after it; with GIF = 0
; nothing is delivered in L1), so a physical INTR ends the guest's run as
; 60h, and L1 takes it in the one window it then opens, StockDlWindow
; (stock_forced_exit.asm), with gates of its own. This stub is the same.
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
; Not switched: DR0-DR3 (the guest's stay in its processor; the host's, like
; CR2 and host DR6/DR7, are saved and restored once by run_standalone_l2),
; XCR0 (fixed).
;
; One VMRUN per call: every #VMEXIT returns to C and the stub emulates
; nothing. Guest MOV to and from CR8 normally accesses V_TPR directly
; (APM vol. 2 §15.21.2). A write with a nonzero xAPIC TPR sub-class
; exits to C to clear the sub-class (§16.6.4, stock_event.h).
; Volatile GPRs/flags scratch, caller nonvolatile registers, extended
; segment/MSR state and enabled vector state restored on return.
; RunGprGuest returns after #VMEXIT (including invalid entry); no C, EFI or
; diagnostic calls between the two contexts. No GDT change or SVM enable here.
;
; The exit profile (stock_exit_profile.h) has no hook here: one object
; serves builds with and without it.
; Frame: 20h home space for RunGprGuest, then the four arguments at
; [rsp+20h..38h]; 48h keeps RSP 16-byte aligned at the call.
PUBLIC StockSwitch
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
    mov rcx, [rsp+20h]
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
