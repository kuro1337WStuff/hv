; hvwire.asm - one diagnostic wire v5 request (see firmware\stock_hypercall.h),
; carried by CPUID or by VMMCALL.
; Assemble with ml64 (x64 only).

HV_WIRE_SENTINEL equ 4856523353454e54h      ; "HVR3SENT"

_TEXT segment

; UINT64 hv_wire(UINT64 rcx_packed, UINT64 rdx_class, UINT64 r8_version,
;                UINT64 r11_tag, UINT64 *out_r10, UINT64 by_vmmcall);
;
; Calling convention: Windows x64.
;   RCX       = packed header, passed to the instruction unchanged in RCX
;   RDX       = class, passed unchanged in RDX
;   R8        = wire version, passed unchanged in R8
;   R9        = caller tag (must be nonzero), moved to R11
;   [RSP+28h] = out_r10 (fifth argument, above the 32-byte home space);
;               receives R10 as left by the instruction: ACCEPTED, REJECTED, or the
;               unchanged sentinel when no hypervisor consumed the request
;   [RSP+30h] = by_vmmcall (sixth argument): 0 executes CPUID, else VMMCALL.
;               The registers are the same for both.
; Returns: RAX as left by the instruction (ack, counter, failure; unanswered:
;   the plain leaf-1 EAX of CPUID, or whatever VMMCALL did to RAX).
; VMMCALL that no hypervisor intercepts raises #UD (AMD APM vol. 3, 24594
; rev. 3.39, VMMCALL, PDF p. 1831; vol. 2, 24593 rev. 3.46, section 15.18,
; PDF p. 1015). Nothing is handled here and out_r10 is then not written: the
; caller catches the exception, and the unwind data below restores RBX.
; A VMM that consumes VMMCALL without knowing the request returns here with
; R10 still the sentinel.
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
        cmp     qword ptr [rsp + 38h], 0    ; by_vmmcall: 30h + 8
        jne     by_vmm
        cpuid
        jmp     answered
by_vmm:
        db      0Fh, 01h, 0D9h              ; VMMCALL
answered:
        mov     rcx, [rsp + 30h]            ; out_r10: 28h + 8 for the pushed RBX
        mov     [rcx], r10
        pop     rbx
        ret
hv_wire endp

_TEXT ends
        end
