option casemap:none

.code

; void ip_selectors(uint16_t out[8]);  Microsoft x64, a leaf without a frame.
; ES, CS, SS, DS, FS, GS, TR and LDTR of the caller, in this order (ip_selectors.h).
PUBLIC ip_selectors
ip_selectors PROC
    mov word ptr [rcx+0], es
    mov word ptr [rcx+2], cs
    mov word ptr [rcx+4], ss
    mov word ptr [rcx+6], ds
    mov word ptr [rcx+8], fs
    mov word ptr [rcx+10], gs
    str word ptr [rcx+12]
    sldt word ptr [rcx+14]
    ret
ip_selectors ENDP
END
