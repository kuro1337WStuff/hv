; userprobe.asm - the instructions of userprobe.c whose addresses it has to know.
; Assemble with ml64 (x64 only). Every routine follows the Windows x64 calling
; convention. The labels with two colons are addresses that the exception handler
; in userprobe.c compares.
;
; POPFQ that sets RFLAGS.TF traps after the instruction BEHIND it (AMD APM vol. 2
; section 13.1.4, physical p. 872), so the first trap reports the jump or store.

TF equ 100h

_TEXT segment

; void up_step_jump(const void *code, UINT64 *back);
; Sets TF and jumps to `code`, which ends in RET and so returns to the caller.
; Stores that return address in `*back` first. The exception handler ends the
; stepping there. Clobbers RAX and flags, and what `code` changes.
up_step_jump proc
        mov     rax, [rsp]
        mov     [rdx], rax
        pushfq
        or      dword ptr [rsp], TF
        popfq
        jmp     rcx
up_step_jump endp

; void up_step_store(void *to, UINT32 value);
; Stores `value` with TF set: one trap, at up_step_stored.
up_step_store proc
        pushfq
        or      dword ptr [rsp], TF
        popfq
        mov     dword ptr [rcx], edx
up_step_stored::
        nop
        ret
up_step_store endp

; UINT32 up_insn(void);
; Returns 3 if the instruction at up_insn_at was executed exactly once.
up_insn proc
        mov     eax, 1
up_insn_at::
        add     eax, 2
        ret
up_insn endp

; UINT32 up_data(volatile UINT32 *at);
; Reads, writes, reads, then adds in place; a label behind each access.
; Leaves 7 in `*at` and returns the 5 that it read back.
up_data proc
        mov     eax, [rcx]
up_data_read1::
        mov     dword ptr [rcx], 5
up_data_write1::
        mov     eax, [rcx]
up_data_read2::
        add     dword ptr [rcx], 2
up_data_write2::
        nop
        ret
up_data endp

; void up_store(volatile UINT64 *to, UINT64 value);
up_store proc
        mov     [rcx], rdx
up_store_after::
        nop
        ret
up_store endp

; void up_ss_ud2(void);
; UD2 in the interrupt shadow of MOV SS. The handler goes on behind the UD2.
up_ss_ud2 proc
        mov     ax, ss
        mov     ss, ax
up_ud2_at::
        ud2
        ret
up_ss_ud2 endp

; void up_compat(UINT32 eip, void *low_stack, UINT64 *saved_rsp);
; Jumps to 32-bit code at 23h:eip with EAX = ECX = 0 and the stack `low_stack`,
; which must lie below 4 GiB: Windows cuts RSP to 32 bits when it delivers an
; exception of 32-bit code. The code must end in an exception, whose handler
; resumes at up_compat_back in 64-bit code with RSP = `*saved_rsp`. The upper
; halves of the registers are not kept in 32-bit code, so all nonvolatile ones
; are saved here.
up_compat proc
        push    rbx
        push    rbp
        push    rsi
        push    rdi
        push    r12
        push    r13
        push    r14
        push    r15
        mov     [r8], rsp
        mov     rsp, rdx
        mov     eax, ecx
        push    23h
        push    rax
        xor     eax, eax
        xor     ecx, ecx
        db      48h, 0CBh                   ; RETFQ
up_compat_back::
        pop     r15
        pop     r14
        pop     r13
        pop     r12
        pop     rdi
        pop     rsi
        pop     rbp
        pop     rbx
        ret
up_compat endp

public up_step_stored, up_insn_at, up_data_read1, up_data_write1, up_data_read2, up_data_write2
public up_store_after, up_ud2_at, up_compat_back

_TEXT ends
        end
