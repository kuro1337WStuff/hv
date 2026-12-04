option casemap:none
EXTERN W01Switch:PROC
.code
PUBLIC W04SwitchStageVectors
; Microsoft x64: unchanged W01Switch arguments, plus R9 pointing to 80 bytes
; of private L1 state (never a guest EA). The first 20h bytes are call shadow
; space. All moves, here and in the admitted guest, are legacy 128-bit forms:
; no MXCSR access, upper YMM/ZMM access or zero-upper side effect.
W04SwitchStageVectors PROC FRAME
    sub rsp, 78h
    .allocstack 78h
    .endprolog
    mov [rsp+70h], r9
    movups [rsp+20h], xmm0
    movups [rsp+30h], xmm1
    movups [rsp+40h], xmm2
    movups [rsp+50h], xmm3
    movups [rsp+60h], xmm4
    movups xmm0, [r9]
    movups xmm1, [r9+10h]
    movups xmm2, [r9+20h]
    movups xmm3, [r9+30h]
    movups xmm4, [r9+40h]
    call W01Switch
    mov r9, [rsp+70h]
    movups [r9], xmm0
    movups [r9+10h], xmm1
    movups [r9+20h], xmm2
    movups [r9+30h], xmm3
    movups [r9+40h], xmm4
    movups xmm0, [rsp+20h]
    movups xmm1, [rsp+30h]
    movups xmm2, [rsp+40h]
    movups xmm3, [rsp+50h]
    movups xmm4, [rsp+60h]
    add rsp, 78h
    ret
W04SwitchStageVectors ENDP
END
