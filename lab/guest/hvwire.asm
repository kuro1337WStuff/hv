; hvwire.asm - one diagnostic wire v5 CPUID request (see firmware\stock_hypercall.h).
; Assemble with ml64 (x64 only).

HV_WIRE_SENTINEL equ 4856523353454e54h      ; "HVR3SENT"

_TEXT segment

; UINT64 hv_wire(UINT64 rcx_packed, UINT64 rdx_class, UINT64 r8_version,
;                UINT64 r11_tag, UINT64 *out_r10);
;
; Calling convention: Windows x64.
;   RCX       = packed header, passed to CPUID unchanged in RCX
;   RDX       = class, passed unchanged in RDX
;   R8        = wire version, passed unchanged in R8
;   R9        = caller tag (must be nonzero), moved to R11
;   [RSP+28h] = out_r10 (fifth argument, above the 32-byte home space);
;               receives R10 as left by CPUID: ACCEPTED, REJECTED, or the
;               unchanged sentinel when no hypervisor consumed the request
; Returns: RAX as left by CPUID (ack, counter, failure, or plain leaf-1 EAX).
; Clobbers: RAX, RCX, RDX, R9, R10, R11 (all volatile in this ABI); CPUID
;   also writes RBX, which is saved and restored here.
; Preserved: RBX, RBP, RSI, RDI, R12-R15, XMM6-XMM15, RSP; R8 is not written
;   by this code. No stack locals; leaf function apart from the RBX save,
;   with unwind data emitted for it.
hv_wire proc frame
        push    rbx
        .pushreg rbx
        .endprolog
        mov     r11, r9
        mov     r10, HV_WIRE_SENTINEL
        mov     eax, 1
        cpuid
        mov     rcx, [rsp + 30h]            ; out_r10: 28h + 8 for the pushed RBX
        mov     [rcx], r10
        pop     rbx
        ret
hv_wire endp

_TEXT ends
        end
