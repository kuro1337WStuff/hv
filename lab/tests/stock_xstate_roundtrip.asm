option casemap:none
include stock_xstate.inc
; Probe each of the three additional AVX-512 XSAVE components, not just
; an XMM alias. All sampled values derive from the authored contexts.
seed_wide MACRO
    kmovw k3, eax
    vpbroadcastd zmm7, eax
    vpbroadcastd zmm16, eax
ENDM
sample_wide MACRO offset_
    kmovw eax, k3
    mov [r10+offset_], eax
    vextracti32x4 xmm0, zmm7, 3
    movd dword ptr [r10+offset_+4], xmm0
    vextracti32x4 xmm0, zmm16, 0
    movd dword ptr [r10+offset_+8], xmm0
ENDM
.code
PUBLIC StockVectorRoundtrip
; User-mode only, RCX = private cold pair, RDX = authored observations,
; R8D = vector tier (0 legacy, 1 AVX, 2 AVX-512F); R9 = private page for the
; authored outer vector state. Save the genuine caller first; exercise both
; sides with known payloads. No VMRUN, privileged register or host disclosure.
StockVectorRoundtrip PROC
    mov r10, rdx
    stock_save_x rcx, 0
    stock_restore_x rcx, 1000h
    stock_save_x r9, 0
    fnstcw word ptr [r10+76]
    movzx eax, byte ptr [r9+4]
    mov [r10+78], ax
    fninit
    fld1
    mov eax, 76543210h
    movd xmm6, eax
    test r8d, r8d
    jz save_outer
    vinsertf128 ymm6, ymm6, xmm6, 1
    cmp r8d, 2
    jne save_outer
    seed_wide
save_outer:
    stock_save_x r9, 0
    stock_restore_x rcx, 1000h
    movd dword ptr [r10], xmm6
    cmp r8d, 2
    jne cold_observed
    sample_wide 64
cold_observed:
    fninit
    fldz
    mov eax, 12345678h
    movd xmm6, eax
    test r8d, r8d
    jz seeded
    vinsertf128 ymm6, ymm6, xmm6, 1
    cmp r8d, 2
    jne seeded
    seed_wide
seeded:
    stock_save_x rcx, 1000h
    pxor xmm6, xmm6
    fninit
    test r8d, r8d
    jz resume_guest
    vzeroall
    cmp r8d, 2
    jne resume_guest
    xor eax, eax
    seed_wide
resume_guest:
    stock_restore_x rcx, 1000h
    movd dword ptr [r10+4], xmm6
    test r8d, r8d
    jz restore_host
    vextractf128 xmm0, ymm6, 1
    movd dword ptr [r10+8], xmm0
    cmp r8d, 2
    jne restore_host
    sample_wide 40
restore_host:
    fstp qword ptr [r10+24]
    stock_restore_x r9, 0
    fstp qword ptr [r10+32]
    movd dword ptr [r10+12], xmm6
    test r8d, r8d
    jz return_caller
    vextractf128 xmm0, ymm6, 1
    movd dword ptr [r10+16], xmm0
    cmp r8d, 2
    jne return_caller
    sample_wide 52
return_caller:
    stock_restore_x rcx, 0
    ret
StockVectorRoundtrip ENDP
END
