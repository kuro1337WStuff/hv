option casemap:none
include stock_xstate.inc
EXTERN RunGprGuest:PROC

; Exit-profile build switch, the same macro as the C side
; (stock_exit_profile.h): 1 when not given on the ml64 command line.
; With /DHV_WITH_EXIT_PROFILE=0 every conditional block and hook macro
; below assembles to nothing and the object code is that of the stub without
; them. The two builds export different entry names, so a C object and a
; stub built with different values fail to link instead of disagreeing on
; the argument list.
IFNDEF HV_WITH_EXIT_PROFILE
HV_WITH_EXIT_PROFILE EQU 1
ENDIF

; Timestamp hooks of the CR8 loop (profile builds only). The pair brackets
; the handling of one CR8 exit that the stub retires itself:
;   stock_fast_begin  first instruction after the exit is known to be a CR8
;                     exit in 64-bit code that this loop emulates;
;   stock_fast_end    last instructions before the argument reload and the
;                     call that re-enters the guest.
; RDTSC loads the counter into EDX:EAX, is not serializing and leaves rFLAGS
; alone (AMD APM vol. 3, RDTSC); in 64-bit mode the two doubleword results
; are zero-extended into RAX and RDX (APM vol. 1 section 3.1.2), so the
; shift-and-or below needs no masking. It is the same unfenced clock the C
; hooks read. Neither hook makes a call or touches the VMCB or the GPR
; bank, and neither adds a guest exit: a retired CR8 instruction still
; costs exactly one #VMEXIT.
; Frame slots: [rsp+50h] TSC at stock_fast_begin, [rsp+58h] StockSwitchFast*.
;
; In: RAX = VMCB PA. Out: RAX = VMCB PA again. Clobbers RDX and flags; every
; other register, including the ExitCode in R10, is preserved.
stock_fast_begin MACRO
IF HV_WITH_EXIT_PROFILE
    rdtsc
    shl rdx, 20h
    or rdx, rax
    mov [rsp+50h], rdx
    mov rax, [rsp+20h]
ENDIF
ENDM

; Out: fast->retired incremented; fast->cycles increased by the TSC ticks
; since stock_fast_begin, or fast->backward incremented instead when the
; counter read lower than at stock_fast_begin (nothing is added then).
; Clobbers RAX, RCX, RDX and flags; the caller reloads all three registers.
stock_fast_end MACRO
    LOCAL fast_backward, fast_booked
IF HV_WITH_EXIT_PROFILE
    rdtsc
    shl rdx, 20h
    or rdx, rax
    mov rcx, [rsp+58h]
    inc qword ptr [rcx]         ; StockSwitchFast.retired
    sub rdx, [rsp+50h]
    jb fast_backward
    add [rcx+8], rdx            ; StockSwitchFast.cycles
    jmp fast_booked
fast_backward:
    inc qword ptr [rcx+10h]     ; StockSwitchFast.backward
fast_booked:
ENDIF
ENDM

.code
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
;
; HV_WITH_EXIT_PROFILE=1 assembles this body as StockSwitchProfiled with one
; more argument: sixth argument [rsp+30h] at entry = StockSwitchFast *fast
; (stock_exit_profile.h: three UINT64 at offsets 0, 8, 10h), a private L1
; object disjoint from the other four, never null and never a guest
; pointer. The stub zeroes it on entry; on return it holds, for this call
; only, the number of CR8 exits retired in the loop (0..1023), the summed
; TSC ticks from stock_fast_begin to stock_fast_end of those exits, and the
; number of them whose pair read a counter that ran backwards. An exit that
; is handed to C (any non-CR8 exit, and the 1024th CR8 exit of a batch) is
; not in these numbers. Guest-visible behaviour is that of StockSwitch.
IF HV_WITH_EXIT_PROFILE
PUBLIC StockSwitchProfiled
StockSwitchProfiled PROC FRAME
ELSE
PUBLIC StockSwitch
StockSwitch PROC FRAME
ENDIF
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
IF HV_WITH_EXIT_PROFILE
    mov rax, [rsp+98h]          ; sixth argument: StockSwitchFast *fast
    mov [rsp+58h], rax
    mov qword ptr [rax], 0      ; retired
    mov qword ptr [rax+8], 0    ; cycles
    mov qword ptr [rax+10h], 0  ; backward
ENDIF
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
    stock_fast_begin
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
    stock_fast_end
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
IF HV_WITH_EXIT_PROFILE
StockSwitchProfiled ENDP
ELSE
StockSwitch ENDP
ENDIF
END
