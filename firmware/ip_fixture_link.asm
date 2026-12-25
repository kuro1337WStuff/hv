option casemap:none

; Writes of C001_0058h by the in-place fixture (ip_fixture_link.h), for fx_try() of
; ip_fixture_gates.asm: void f(void), leaves without a frame, which clobber RAX, RCX and RDX. CPL 0.
; RDMSR has no exit there, and the loader has read the register without a fault.

.code

; The value that the register has.
PUBLIC fx_link_base
fx_link_base PROC
    mov ecx, 0C0010058h
    rdmsr
    wrmsr
    ret
fx_link_base ENDP

; The same with bit 20 changed, the lowest one of the base (PPR 57896 Rev. 3.00, physical p. 210).
PUBLIC fx_link_base_move
fx_link_base_move PROC
    mov ecx, 0C0010058h
    rdmsr
    xor eax, 100000h
    wrmsr
    ret
fx_link_base_move ENDP

END
