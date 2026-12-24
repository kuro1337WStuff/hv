option casemap:none

; Accesses to PCI configuration space by memory (ip_pci_hide.h). The processor takes them only
; as a MOV with AL, AX or EAX and one memory operand; with another register the result is
; undefined (PPR 57896 Rev. 3.00, Family 1Ah Model 44h, physical pp. 40-41). A C compiler
; chooses the register itself.
;
; uint32_t ip_mmcfg_read(uint64_t at);
;
; Calling convention: Microsoft x64, a leaf function without a frame. It clobbers RAX only.
; `at` is mapped UC (p. 40) and is a multiple of 4.

.code

PUBLIC ip_mmcfg_read
ip_mmcfg_read PROC
    mov     eax, [rcx]
    ret
ip_mmcfg_read ENDP

END
