; hvnotice.asm - the code pages of hvnotice.c, and the accesses whose addresses its exception handler compares.
; Assemble with ml64 (x64 only). Every routine follows the Windows x64 calling convention.
;
; CODE_PAGE makes the same page twice: `site_`, on which the analysis sets its traps, and `ran_`, which only runs. Each is alone
; in a section of its own, so nothing else of the program runs or reads there. The bytes of both are the same: each address in
; them is a distance within the page.

CODE_PAGE macro p
p&begin label byte
        public p&begin

; UINT64 site(UINT64 x, UINT64 *flags);
; Its first instruction is PUSHFQ and is where the trap is: so what `flags` gets was pushed by the instruction that the
; hypervisor resumes. Returns 3 * x + 1.
        align 16
p&site proc
        pushfq
        pop     rax
        mov     [rdx], rax
        lea     rax, [rcx + rcx * 2 + 1]
        ret
p&site endp

; UINT32 fault(const UINT32 *at);
; Reads `at`, which nobody may read: the first instruction ends in an exception. It has FAULT_BYTES bytes.
        align 16
p&fault proc
        mov     eax, [rcx]
        ret
p&fault endp

; UINT32 value(void);
; Returns the constant in its first instruction, which begins one byte behind the label. hvnotice.c writes others there.
        align 16
p&value proc
        mov     eax, 12345678h
        ret
p&value endp

; void stay(UINT64 x, UINT64 *flags, volatile LONG *inside);
; Calls site(), sets `*inside` to 1 and stays in this page until somebody sets another value.
        align 16
p&stay proc
        sub     rsp, 28h
        call    p&site
        mov     dword ptr [r8], 1
p&staying:
        pause
        cmp     dword ptr [r8], 1
        je      p&staying
        add     rsp, 28h
        ret
p&stay endp

; void copy(void *to, UINT64 x, UINT64 *flags);
; Calls site(), and copies this whole page to `to` with an instruction that lies in it.
        align 16
p&copy proc
        push    rsi
        push    rdi
        sub     rsp, 28h
        mov     rdi, rcx
        mov     rcx, rdx
        mov     rdx, r8
        call    p&site
        lea     rsi, p&begin
        mov     ecx, 1000h
        rep movsb
        add     rsp, 28h
        pop     rdi
        pop     rsi
        ret
p&copy endp

; The rest of the page never runs. hvnotice.c writes into it, far from any line that runs.
        db      1000h - ($ - p&begin) dup (0cch)
endm

SITE segment align(4096) read execute alias(".site") 'CODE'
CODE_PAGE site_
SITE ends

RAN segment align(4096) read execute alias(".ran") 'CODE'
CODE_PAGE ran_
RAN ends

_TEXT segment

; void at_store(UINT32 *to, UINT32 value);      a data breakpoint is reported at at_stored
at_store proc
        mov     dword ptr [rcx], edx
at_stored::
        nop
        ret
at_store endp

; UINT32 at_load(const UINT32 *from);           and here at at_loaded
at_load proc
        mov     eax, dword ptr [rcx]
at_loaded::
        nop
        ret
at_load endp

; void string_read(const void *from, UINT64 bytes);     an interrupt within the string has RIP at at_string
string_read proc
        push    rsi
        mov     rsi, rcx
        mov     rcx, rdx
at_string::
        rep lodsb
        pop     rsi
        ret
string_read endp

public at_stored
public at_loaded
public at_string

_TEXT ends
end
