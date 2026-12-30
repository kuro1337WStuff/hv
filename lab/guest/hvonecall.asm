; hvonecall.asm - the two code pages of hvonecall.c. Assemble with ml64 (x64 only), Windows x64 calling convention.
;
; CODE_PAGE makes the same page twice: `site_`, on whose function an analysis sets a trap, and `ran_`, which only runs. Each is alone
; in a section of its own, so nothing else of the program runs or reads there.

CODE_PAGE macro p
p&begin label byte
        public p&begin

; UINT64 call(UINT64 x);        Returns 3 * x + 1. The trap is at its first instruction.
        align 16
p&call proc
        lea     rax, [rcx + rcx * 2 + 1]
        ret
p&call endp

; The rest of the page never runs. hvonecall.c writes one byte there, far from the function.
        db      1000h - ($ - p&begin) dup (0cch)
endm

SITE segment align(4096) read execute alias(".site") 'CODE'
CODE_PAGE site_
SITE ends

RAN segment align(4096) read execute alias(".ran") 'CODE'
CODE_PAGE ran_
RAN ends
end
