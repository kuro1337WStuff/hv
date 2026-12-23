option casemap:none

; uint64_t ip_call(uint64_t op, uint64_t a, uint64_t b, uint64_t c, uint64_t d);
;
; One request to the in-place hypervisor from its own loader or its fixture, which run
; as its guest (ip_call.h). Microsoft x64, a leaf without a frame.
; VMMCALL with RAX = the key, RCX = op, RDX = a, R8 = b, R9 = c, R10 = d.
; Returns the answer in RAX; every other register is as the calling convention has it.
; Where nobody intercepts VMMCALL it raises #UD (AMD APM vol. 2, 24593 Rev. 3.46,
; physical p. 1015): call it as a guest only.

.code
PUBLIC ip_call
ip_call PROC
    mov r10, [rsp+28h]
    mov rax, 4C4C414350495648h  ; "HVIPCALL", IP_CALL_KEY
    db 0fh, 01h, 0d9h           ; VMMCALL
    ret
ip_call ENDP

; void ip_selectors(uint16_t out[8]);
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
