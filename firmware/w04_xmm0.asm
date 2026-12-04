option casemap:none
EXTERN W01Switch:PROC
.code
PUBLIC W04SwitchXmm0
; Same first three arguments as W01Switch; R9 points only into L1's private
; witness state. No guest address is accepted here. Only validated legacy
; XORPS XMM0,XMM0 / MOVUPS [R8],XMM0 can execute inside this wrapper.
; Neither instruction uses MXCSR, changes upper YMM lanes or touches x87.
W04SwitchXmm0 PROC FRAME
    sub rsp, 38h
    .allocstack 38h
    .endprolog
    mov [rsp+30h], r9
    movups [rsp+20h], xmm0
    movups xmm0, [r9]
    call W01Switch
    mov r9, [rsp+30h]
    movups [r9], xmm0
    movups xmm0, [rsp+20h]
    add rsp, 38h
    ret
W04SwitchXmm0 ENDP
END
