option casemap:none

; Accesses to PCI configuration space by memory (ip_pci_hide.h, ip_pci_way.h). The processor
; takes them only as a MOV with AL, AX or EAX and one memory operand; with another register the
; result is undefined (PPR 57896 Rev. 3.00, Family 1Ah Model 44h, physical pp. 40-41). A C
; compiler chooses the register itself.
;
; uint32_t ip_mmcfg_read(uint64_t at);
; void ip_mmcfg_write8(uint64_t at, uint32_t value);
; void ip_mmcfg_write16(uint64_t at, uint32_t value);
; void ip_mmcfg_write32(uint64_t at, uint32_t value);
;
; Calling convention: Microsoft x64, leaf functions without a frame. They clobber RAX only.
; `at` is mapped UC (p. 40) and is a multiple of the width. The upper bits of a shorter value
; are not looked at.

.code

PUBLIC ip_mmcfg_read
ip_mmcfg_read PROC
    mov     eax, [rcx]
    ret
ip_mmcfg_read ENDP

PUBLIC ip_mmcfg_write8
ip_mmcfg_write8 PROC
    mov     eax, edx
    mov     [rcx], al
    ret
ip_mmcfg_write8 ENDP

PUBLIC ip_mmcfg_write16
ip_mmcfg_write16 PROC
    mov     eax, edx
    mov     [rcx], ax
    ret
ip_mmcfg_write16 ENDP

PUBLIC ip_mmcfg_write32
ip_mmcfg_write32 PROC
    mov     eax, edx
    mov     [rcx], eax
    ret
ip_mmcfg_write32 ENDP

END
