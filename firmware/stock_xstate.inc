; Standard format, REX.W offset64 error pointers; never XSAVEOPT on a fresh
; page. EDX:EAX = -1 selects *all* enabled XCR0 user components. base must
; not be RAX/RDX. Both macros clobber EAX/EDX, preserve the base and flags.
stock_save_x MACRO base, displacement
    mov eax, -1
    mov edx, eax
    xsave64 [base+displacement]
ENDM
stock_restore_x MACRO base, displacement
    mov eax, -1
    mov edx, eax
    xrstor64 [base+displacement]
ENDM
