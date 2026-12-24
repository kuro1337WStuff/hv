option casemap:none

; void ip_order_call(IpOrderCall *call);
;
; One request of the diagnostic wire by VMMCALL, with every register that an answer can have
; (ip_orders.h). Used by the fixture at CPL 0 and by lab/guest/hvsite.c at CPL 3. Microsoft x64.
; RCX = call: RAX, RCX, RDX, R8, R9, R10, R11, eight bytes each. They are loaded from there and
; stored there behind the instruction. Clobbers what a function call may, keeps the rest.
; Where nobody intercepts VMMCALL it raises #UD (AMD APM vol. 2, 24593 Rev. 3.46, physical
; p. 1015): `call` is unchanged then, and the unwind data restores RBX for a caller that catches it.

.code
PUBLIC ip_order_call
ip_order_call PROC FRAME
    push rbx
    .pushreg rbx
    .endprolog
    mov rbx, rcx
    mov rax, [rbx]
    mov rcx, [rbx+8]
    mov rdx, [rbx+10h]
    mov r8, [rbx+18h]
    mov r9, [rbx+20h]
    mov r10, [rbx+28h]
    mov r11, [rbx+30h]
    db 0fh, 01h, 0d9h           ; VMMCALL
    mov [rbx], rax
    mov [rbx+8], rcx
    mov [rbx+10h], rdx
    mov [rbx+18h], r8
    mov [rbx+20h], r9
    mov [rbx+28h], r10
    mov [rbx+30h], r11
    pop rbx
    ret
ip_order_call ENDP
END
