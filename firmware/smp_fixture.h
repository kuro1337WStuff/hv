/** @file Fixture guest for two and more virtual processors on the stock
 * board: the guest's memory image and the start state of its virtual
 * processors (vCPUs). The guest is smp_guest.asm, which documents its parts,
 * serial lines and waits.
 *
 * vCPU 0 starts in 64-bit mode at SfStart, as the single vCPU of the event
 * fixture does (event_fixture.h). vCPU 1 is started by the guest itself with
 * INIT and STARTUP messages and runs from a start page in low DRAM. No
 * other vCPU is started. Everything else is the stock board: its exit
 * handlers, its nested page table policy, its message router and its
 * emulated COM1 and local APICs. The fixture relaxes no stop.
 *
 * Start pages. A STARTUP message with vector V starts the target in real mode
 * at CS:IP = V00h:0000h, physical address V x 1000h (Intel MultiProcessor
 * Specification 1.4, B.4.2; AMD APM vol. 2 section 16.5 says only that the
 * processor starts "the platform firmware boot-strap routine whose address
 * is specified by the Vector field"). There are two pages with the same code:
 * SF_START_PAGE, whose vector the guest sends first, and SF_LATE_PAGE, whose
 * vector it sends in a second STARTUP that has to be ignored. They differ only
 * in the 64-bit address the code jumps to, so that a vCPU that took the second
 * message says so. The late page is the lower one, 8000h, so that a board
 * that ignores the vector and always starts there says so as well.
 *
 * The nested table maps cold DRAM writable and not executable. So that parts 1
 * to 8 do not depend on the owner that admits a started vCPU's first fetch
 * (part 12 is for that one), vCPU 0 first calls the one-byte routine at
 * SF_TR_RET of each start page in long mode; stock_lazy_exec_page accepts a
 * page of the first 2 MiB and makes it read+execute, and the real-mode fetch
 * of vCPU 1 finds it executable. The page is then not writable. Hence the
 * conditions of the layout:
 *  - both pages lie in low DRAM below the legacy hole (asserted below);
 *  - no instruction of vCPU 1 before long mode lies on or runs into another
 *    page: the code, the descriptor table and the routine lie in one page,
 *    and the last instruction before the jump to the blob ends below
 *    SF_TR_GDT (asserted below);
 *  - vCPU 1 does not write the start page: the page's descriptor table has
 *    the Accessed bit of every descriptor set already (asserted below), since
 *    the processor otherwise writes it into the descriptor when it loads
 *    the segment register (AMD APM vol. 2, code- and data-segment Accessed
 *    bit), and the code itself stores nothing;
 *  - vCPU 1 does no port I/O and no local APIC access before 64-bit mode:
 *    the bytes of smp_fixture_tramp hold neither (the host replay checks
 *    it on the emulated path).
 *
 * The #GP in real mode (part 11). The first start of vCPU 1 begins with one more
 * piece of code (smp_fixture_real): it writes EFER with SVME set, a feature the
 * virtual CPU does not show, still in real mode. The board has to inject a #GP,
 * and in real mode an exception pushes FLAGS, CS and IP and no error code (AMD
 * APM vol. 2, 24593 Rev. 3.46, section 8.6, Figures 8-6 and 8-7, physical
 * pp. 733 and 734). The handler stores SP and the three words above it for
 * vCPU 0 to judge, sets SP back and goes on behind the WRMSR; it does not IRET,
 * so that a wrong frame is reported and not followed. The code lies in
 * SF_START_PAGE, whose own start code leaves room for it; the stack, the vector
 * table and the record lie in SF_REAL_PAGE, because a start page cannot be
 * written without a #VMEXIT. The late page and the pages of part 12 do not have
 * it, nor has the stress guest.
 *
 * Fresh pages (part 12). The guest starts vCPU 1 twice more, on pages that
 * nobody has executed, so that the board's owner for a started vCPU
 * (stock_apstart.h) has to admit them. The way is the pinned firmware's:
 * real-mode code on a page below 1 MiB (SF_FRESH_PAGE), a far jump to 32-bit
 * code on a page of ordinary DRAM (SF_HIGH_PAGE), which switches to 64-bit
 * code on that same page, and from there a jump to the blob, which counts the
 * arrival with a locked store into the first page. SF_HIGH_PAGE lies in a
 * 2 MiB block of its own, so admitting it splits a block of the nested table.
 * For the second start vCPU 0 sets the word SF_FRESH_ASK, and the 32-bit code
 * then stores it into its own page: a write before 64-bit mode to an executable
 * page, which the firmware does not make. A board image with HV_DBG_BOOT counts
 * at its stop what was admitted:
 *   HV:SMP:APSTART:VCPU=1:PAGES=2:HIGH=1:FLIPS=1
 * That line, not the guest's PASS, says that the owner ran.
 *
 * Negative images of that owner (SF_MODE_, the build words apstart-high,
 * apstart-real, apstart-pages and apstart-io). The guest's code is the same;
 * the pages of part 12 differ in one thing, and the board must stop there by
 * name:
 *  - high: the far jump to 32-bit code goes to a copy of the high page at
 *    SF_AFTER_PEI, ordinary DRAM in the 2 MiB block of the PEI volume, all of
 *    which the owner refuses: NESTED PAGE FAULT, with RIP=900100h in the
 *    HV:NPF line;
 *  - real: one page comes first that jumps to FFFF:0010h. That is SF_AFTER_HOLE,
 *    1 MiB (AMD APM vol. 2, 24593 Rev. 3.46, section 1.2.4, physical p. 472; no
 *    A20 masking of guest physical addresses, section 15.25.12, p. 1041), still
 *    in real mode, where the owner serves pages below the legacy hole only:
 *    NESTED PAGE FAULT, with RIP=10h in the HV:NPF line. The code there jumps on
 *    to the start page;
 *  - pages: SF_LEAD_PAGES pages with one far jump each come first, as many as
 *    one vCPU may be granted, and the start page is one more: AP START PAGE
 *    LIMIT;
 *  - io: one page comes first that writes a byte to COM1, a port the board
 *    serves in 64-bit mode: IOIO REFUSED.
 * A board without the rule in question goes on and prints the PASS line.
 *
 * The board's fault images. A hypervisor built to skip the kick, the wait or
 * the flush of its table protocol needs nothing more from the guest than part
 * 8: there vCPU 1 runs a loop that nothing but the kick can end, with no
 * interrupt enabled, and vCPU 0 makes the first fetch from a page, which
 * changes the nested table. vCPU 1's loop is unbounded in the guest; the
 * board's stop ends it: PROCESSOR NO ANSWER for a change that does not kick,
 * NPT EDIT WITH PROCESSOR IN GUEST for one that does not wait, ENTRY WITH
 * STALE EPOCH for an entry without the flush. Each fault image reaches its
 * stop there at the latest (the first fetch of part 7 may reach it earlier).
 *
 * Named limits, what a passing run does not show:
 *  - INIT. On a cold board vCPU 1 already waits for STARTUP, so a board that
 *    ignores INIT passes part 2. Part 12 needs it: it sends INIT to a vCPU at
 *    its last HLT and to one that runs 64-bit code.
 *  - STARTUP vector. A board that starts every vCPU at SF_START_PAGE, whatever
 *    the vector, passes part 2 and fails in part 12.
 *  - The page limit from 1 MiB up and the write limit of the owner in part 12,
 *    and that its flush after a grant is needed: a processor that keeps no
 *    translation of the page passes without it.
 *  - Clock. Part 6 shows that neither vCPU reads a TSC below the one the
 *    other read before it. A hand-over takes several exits: two clocks that
 *    differ by less than that pass.
 *  - Arbitration. The lowest-priority cases of part 3 run with nothing
 *    requested or in service, so only the task priorities decide: the ISR and
 *    IRR terms of the arbitration priority and the focus processor are not
 *    exercised (AMD APM vol. 2 section 16.6.2).
 *  - Flags. The status flags are not compared across the loop of part 8,
 *    whose own compare sets them.
 *  - xAPIC access forms. The host replay takes any instruction that reads or
 *    writes the xAPIC page; the board decodes only MOV and MOVZX forms
 *    (stock_mmio_exit.h, stock_mmio_mov_exit).
 *  - A failure while vCPU 1 is in the loop of part 8. The guest stops vCPU 1
 *    with INIT, which the board can apply only once vCPU 1 has left guest
 *    mode: a board whose kick does not arrive leaves it there, and the run
 *    does not end in GUEST HLT.
 *
 * Two parts. The first is pure: it lays out the image and describes the
 * start state of vCPU 0. The second, compiled only with HV_SMP_FIXTURE in a
 * stock board build, loads that state into vCPU 0's cold VMCB.
 */
#ifndef HV_SMP_FIXTURE_H
#define HV_SMP_FIXTURE_H
#include <stddef.h>
#include <stdint.h>
#include "stock_smp_tramp.h" /* stock_tramp_put32 */

/** The guest's variants: the value of HV_SMP_FIXTURE. */
enum {
    SF_MODE_RUN=1,
    SF_MODE_ABSENT,   /**< the assembled guest differs (SMP_FIXTURE_ABSENT), the pages do not */
    SF_MODE_HIGH,
    SF_MODE_PAGES,
    SF_MODE_IO,
    SF_MODE_REAL,
    SF_MODE_STORM     /**< the assembled guest differs (SMP_FIXTURE_STORM), the pages do not */
};

/** Guest-physical layout: consecutive 4 KiB pages from SF_G_BASE,
 * identity-mapped by the guest's own tables, which also map the first 2 MiB
 * (the start pages), the block of SF_HIGH_PAGE, that of smp_fixture_refused()
 * and that of the xAPIC page. The pages before the blob are fixed; the blob
 * comes last and takes the pages its assembled size needs
 * (smp_fixture_pages). SF_G_BASE is the same
 * choice as EF_G_BASE of the event fixture and for the same reason: any
 * 2 MiB-aligned block of low DRAM above the first 2 MiB and below 1780000h
 * serves. smp_guest.asm addresses the data pages relative to SfStart (its
 * SF_OFF_ constants). */
enum {
    SF_PAGE=4096,
    SF_G_BASE=0x1000000,
    SF_START_PAGE=0x9000,  /**< vCPU 1 starts here: STARTUP vector 09h */
    SF_LATE_PAGE=0x8000,   /**< only an ignored second STARTUP names it: vector 08h */
    SF_REAL_PAGE=0xa000,   /**< part 11: vector table, record and stack of vCPU 1 in real mode */
    SF_LOW_PAGES=3,        /**< SF_LATE_PAGE, SF_START_PAGE, SF_REAL_PAGE */
    SF_FRESH_PAGE=0x20000, /**< part 12 starts vCPU 1 here: vector 20h */
    SF_LEAD_PAGES=8,       /**< pages before the start page in SF_MODE_PAGES: STOCK_APSTART_PAGES */
    SF_FRESH_PAGES=SF_LEAD_PAGES+1, /**< pages reserved from SF_FRESH_PAGE */
    SF_HIGH_PAGE=0x1233000, /**< the 32-bit and 64-bit code of part 12 */
    SF_AFTER_PEI=0x900000,  /**< SF_MODE_HIGH: the first page after the PEI volume */
    SF_AFTER_HOLE=0x100000, /**< SF_MODE_REAL: the first page after the legacy hole, FFFF:0010h */
    SF_P_PML4=0,      /**< guest PML4: slot 0 only */
    SF_P_PDPT,        /**< slot 0 -> SF_P_PD_RAM, slot 3 -> SF_P_PD_APIC */
    SF_P_PD_RAM,      /**< 2 MiB leaves: the first 2 MiB, the blocks of the fixture, of SF_HIGH_PAGE and of smp_fixture_refused() */
    SF_P_PD_APIC,     /**< one 2 MiB leaf: the block holding the xAPIC page */
    SF_P_GDT,         /**< see SF_SEL_ */
    SF_P_IDT,         /**< 256 interrupt gates, shared by both vCPUs */
    SF_P_STACK0,      /**< stack of vCPU 0, grows down from the end of the page */
    SF_P_STACK1,      /**< stack of vCPU 1 */
    SF_P_AREA0,       /**< vCPU 0's record, its GS segment */
    SF_P_AREA1,       /**< vCPU 1's record, its GS segment */
    SF_P_MAIL,        /**< words both vCPUs read and write */
    SF_P_TOUCH,       /**< a RET; vCPU 0 makes its first fetch in part 7 */
    SF_P_SPIN,        /**< a RET; vCPU 0 makes its first fetch in part 8 */
    SF_P_CODE,        /**< first page of the blob */
    SF_BLOCK_PAGES=512,
    SF_SEL_CODE=0x08, SF_SEL_DATA=0x10,
    SF_SEL_CODE_AP=0x18, /**< 64-bit code again: the selector vCPU 1 arrives with */
    SF_SEL_AREA0=0x20, SF_SEL_AREA1=0x28, /**< data, base = the vCPU's record */
    SF_GDT_LIMIT=0x2f,
    /* Offsets in a start page. */
    SF_TR_CR3=0x2f,     /**< imm32 of MOV EAX before MOV CR3 */
    SF_TR_PM=0x1c, SF_TR_LM=0x53,
    SF_TR_PM_PTR=0x16,  /**< offset32 of the far jump to protected mode */
    SF_TR_LM_PTR=0x4d,  /**< offset32 of the far jump to 64-bit mode */
    SF_TR_ENTRY=0x55,   /**< imm64 of MOV RAX before JMP RAX */
    SF_TR_GDT=0x68,     /**< null, code32 (08h), data (10h), code64 (18h) */
    SF_TR_GDTR=0x88,    /**< limit 1Fh, 32-bit base */
    SF_TR_RET=0xf0,     /**< the one-byte routine vCPU 0 calls */
    SF_TR_HIGH=0x100,   /**< in SF_HIGH_PAGE: smp_fixture_high, before the code at SF_TR_PM */
    SF_TR_START=0x06,   /**< the start code behind the loading of DS */
    SF_TR_REAL=0x100,   /**< in SF_START_PAGE: smp_fixture_real */
    SF_TR_REAL_GP=SF_TR_REAL+0x37,    /**< the handler of vector 13 */
    SF_TR_REAL_OTHER=SF_TR_REAL+0x59, /**< that of vectors 0 to 31 but 13 */
    SF_REAL_VECTORS=32,
    SF_REAL_IDTR=0x80,  /**< in SF_REAL_PAGE, behind the vectors: limit, 32-bit base */
    SF_REAL_TOP=0x800,  /**< SP before the fault */
    /* Doublewords of part 12, each at the start of a zeroed quadword. */
    SF_FRESH_ASK=0x200,  /**< in SF_FRESH_PAGE, set by vCPU 0: what to store before 64-bit mode, 0 = nothing */
    SF_FRESH_SAID=0x208, /**< in SF_FRESH_PAGE: arrivals counted by 64-bit code */
    SF_HIGH_SAID=0x200,  /**< in SF_HIGH_PAGE: the value stored before 64-bit mode */
    SF_TR_BYTES=0x90    /**< bytes of the code and tables, without the routine */
};
#define SF_APIC_VA UINT64_C(0xfee00000) /**< xAPIC page, identity (stock_xapic.h STOCK_APIC_BASE) */
#define SF_CR4 UINT64_C(0x620)          /**< PAE, OSFXSR, OSXMMEXCPT: part 7 uses XMM */
#define SF_CR0 UINT64_C(0x80000033)     /**< PG, NE, ET, MP, PE */
#define SF_GATE_DEFAULT UINT32_C(0xffffffff)

/* Descriptors of a start page, Accessed (bit 40) set in each. */
#define SF_TR_DESC_CODE32 UINT64_C(0x00cf9b000000ffff)
#define SF_TR_DESC_DATA   UINT64_C(0x00cf93000000ffff)
#define SF_TR_DESC_CODE64 UINT64_C(0x00af9b000000ffff)

_Static_assert(!(SF_G_BASE&0x1fffff) && SF_P_CODE<SF_BLOCK_PAGES, "the fixture's pages lie in one 2 MiB block");
_Static_assert(!(SF_START_PAGE&(SF_PAGE-1)) && !(SF_LATE_PAGE&(SF_PAGE-1)) && SF_LATE_PAGE &&
               SF_START_PAGE==SF_LATE_PAGE+SF_PAGE, "two consecutive start pages, the late one lower, not page 0");
_Static_assert(SF_REAL_PAGE==SF_START_PAGE+SF_PAGE && SF_LATE_PAGE+SF_LOW_PAGES*SF_PAGE==SF_REAL_PAGE+SF_PAGE &&
               SF_REAL_PAGE+SF_PAGE<=0xa0000, "the page of part 11 follows the start pages, below the legacy hole");
_Static_assert(!(SF_FRESH_PAGE&(SF_PAGE-1)) && SF_FRESH_PAGE>SF_REAL_PAGE &&
               SF_FRESH_PAGE+SF_FRESH_PAGES*SF_PAGE<=0xa0000, "the fresh pages lie below the legacy hole, after the start pages");
_Static_assert(!(SF_HIGH_PAGE&(SF_PAGE-1)) && SF_HIGH_PAGE>=SF_G_BASE+SF_BLOCK_PAGES*SF_PAGE && SF_HIGH_PAGE<0x1780000,
               "the high page lies in a block after the fixture's, below the addresses of the PEI owner");
_Static_assert(!(SF_AFTER_PEI&(SF_PAGE-1)) && SF_AFTER_PEI>=0x200000 && SF_AFTER_PEI+SF_PAGE<=SF_G_BASE &&
               SF_AFTER_HOLE==(0xffff<<4)+0x10, "the refused pages overlap no other page, and FFFF:0010h is the second one");
_Static_assert(SF_TR_GDT+4*8<=SF_TR_GDTR && SF_TR_GDTR+6<=SF_TR_BYTES &&
               SF_TR_BYTES<=SF_TR_RET && SF_TR_RET<SF_PAGE, "tables and routine lie in the start page");
_Static_assert((SF_TR_DESC_CODE32>>40&1) && (SF_TR_DESC_DATA>>40&1) && (SF_TR_DESC_CODE64>>40&1),
               "the processor writes no Accessed bit into the start page");

/** The start page's code up to its tables; the fields at the SF_TR_ offsets
 * are patched by smp_fixture_start_page. Entry: the state after STARTUP,
 * real mode, IP = 0. Uses no stack. Clobbers EAX, ECX, EDX, DS, ES, SS,
 * CR0, CR3, CR4, EFER, GDTR. Exit: 64-bit mode, CS = 18h (the page's own
 * table), interrupts off, on the fixture's CR3, at the patched entry.
 * Long-mode activation order: AMD APM vol. 2 section 14.6.1. */
static const uint8_t smp_fixture_tramp[] = {
    /* 16-bit real mode */
    0xfa,                               /* 00 cli */
    0xfc,                               /* 01 cld */
    0x8c, 0xc8,                         /* 02 mov ax, cs */
    0x8e, 0xd8,                         /* 04 mov ds, ax */
    0x66, 0x0f, 0x01, 0x16, SF_TR_GDTR, 0x00, /* 06 lgdt [SF_TR_GDTR] (o32) */
    0x0f, 0x20, 0xc0,                   /* 0c mov eax, cr0 */
    0x0c, 0x01,                         /* 0f or al, 1 */
    0x0f, 0x22, 0xc0,                   /* 11 mov cr0, eax */
    0x66, 0xea, 0, 0, 0, 0, 0x08, 0x00, /* 14 jmp 08h:page+1Ch */
    /* 32-bit protected mode */
    0x66, 0xb8, 0x10, 0x00,             /* 1c mov ax, 10h */
    0x8e, 0xd8,                         /* 20 mov ds, ax */
    0x8e, 0xc0,                         /* 22 mov es, ax */
    0x8e, 0xd0,                         /* 24 mov ss, ax */
    0xb8, (uint8_t)(SF_CR4&0xff), (uint8_t)(SF_CR4>>8&0xff), 0x00, 0x00, /* 26 mov eax, SF_CR4 */
    0x0f, 0x22, 0xe0,                   /* 2b mov cr4, eax */
    0xb8, 0, 0, 0, 0,                   /* 2e mov eax, cr3 value */
    0x0f, 0x22, 0xd8,                   /* 33 mov cr3, eax */
    0xb9, 0x80, 0x00, 0x00, 0xc0,       /* 36 mov ecx, C0000080h (EFER) */
    0x0f, 0x32,                         /* 3b rdmsr */
    0x0d, 0x00, 0x01, 0x00, 0x00,       /* 3d or eax, 100h (LME) */
    0x0f, 0x30,                         /* 42 wrmsr */
    0xb8, (uint8_t)(SF_CR0&0xff), 0x00, 0x00, (uint8_t)(SF_CR0>>24&0xff), /* 44 mov eax, SF_CR0 */
    0x0f, 0x22, 0xc0,                   /* 49 mov cr0, eax: long mode active */
    0xea, 0, 0, 0, 0, 0x18, 0x00,       /* 4c jmp 18h:page+53h */
    /* 64-bit mode */
    0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, /* 53 mov rax, entry */
    0xff, 0xe0                          /* 5d jmp rax */
};
_Static_assert(sizeof smp_fixture_tramp==SF_TR_ENTRY+8+2 && sizeof smp_fixture_tramp<=SF_TR_GDT,
               "the patch offsets name the code above");

/** 16-bit code at SF_TR_REAL of SF_START_PAGE, entered from the page's first
 * byte in the state after STARTUP; leaves to SF_TR_START of the same page with
 * DS = CS, as the code it takes the place of. DS and SS name SF_REAL_PAGE. Its
 * record there, for vCPU 0 (smp_guest.asm, SF_REAL_), one word or doubleword at
 * the start of each zeroed quadword:
 *   100h EFER before, 108h EFER after, 110h FLAGS before the WRMSR,
 *   118h entries of the #GP handler + 100h for each other vector,
 *   120h SP at the entry of the handler, 128h, 130h, 138h the words at SP,
 *   SP + 2 and SP + 4: IP, CS and FLAGS when the frame is right.
 * Clobbers EAX, ECX, EDX, BP, SP, SS and IDTR. */
static const uint8_t smp_fixture_real[] = {
    0xfa,                               /* 00 cli */
    0xfc,                               /* 01 cld */
    0xb8, 0x00, SF_REAL_PAGE>>12,       /* 02 mov ax, SF_REAL_PAGE>>4 */
    0x8e, 0xd8,                         /* 05 mov ds, ax */
    0x8e, 0xd0,                         /* 07 mov ss, ax */
    0xbc, 0x00, SF_REAL_TOP>>8,         /* 09 mov sp, SF_REAL_TOP */
    0x0f, 0x01, 0x1e, SF_REAL_IDTR, 0x00, /* 0c lidt [SF_REAL_IDTR] */
    0x66, 0xb9, 0x80, 0x00, 0x00, 0xc0, /* 11 mov ecx, C0000080h (EFER) */
    0x0f, 0x32,                         /* 17 rdmsr */
    0x66, 0xa3, 0x00, 0x01,             /* 19 mov [100h], eax */
    0x66, 0x0d, 0x01, 0x10, 0x00, 0x00, /* 1d or eax, 1001h (SVME, SCE) */
    0x9c,                               /* 23 pushf */
    0x8f, 0x06, 0x10, 0x01,             /* 24 pop word [110h] */
    0x0f, 0x30,                         /* 28 wrmsr: the #GP */
    0x0f, 0x32,                         /* 2a rdmsr */
    0x66, 0xa3, 0x08, 0x01,             /* 2c mov [108h], eax */
    0x8c, 0xc8,                         /* 30 mov ax, cs */
    0x8e, 0xd8,                         /* 32 mov ds, ax */
    0xe9, (SF_TR_START-(SF_TR_REAL+0x37)) & 0xff, (SF_TR_START-(SF_TR_REAL+0x37))>>8 & 0xff, /* 34 jmp SF_TR_START */
    /* vector 13 */
    0x83, 0x06, 0x18, 0x01, 0x01,       /* 37 add word [118h], 1 */
    0x89, 0x26, 0x20, 0x01,             /* 3c mov [120h], sp */
    0x8b, 0xec,                         /* 40 mov bp, sp */
    0x8b, 0x46, 0x00,                   /* 42 mov ax, [bp] */
    0xa3, 0x28, 0x01,                   /* 45 mov [128h], ax */
    0x8b, 0x46, 0x02,                   /* 48 mov ax, [bp+2] */
    0xa3, 0x30, 0x01,                   /* 4b mov [130h], ax */
    0x8b, 0x46, 0x04,                   /* 4e mov ax, [bp+4] */
    0xa3, 0x38, 0x01,                   /* 51 mov [138h], ax */
    0xbc, 0x00, SF_REAL_TOP>>8,         /* 54 mov sp, SF_REAL_TOP */
    0xeb, 0xd1,                         /* 57 jmp 2a */
    /* every other vector */
    0x81, 0x06, 0x18, 0x01, 0x00, 0x01, /* 59 add word [118h], 100h */
    0xeb, 0xdb                          /* 5f jmp 3c */
};
_Static_assert(!(SF_REAL_PAGE&0xfff) && SF_REAL_PAGE<0x10000 && !(SF_REAL_TOP&0xff) && sizeof smp_fixture_real==0x61 &&
               SF_TR_REAL>SF_TR_RET && SF_REAL_VECTORS*4<=SF_REAL_IDTR && SF_REAL_IDTR+6<=0x100 && SF_REAL_TOP>0x140,
               "the immediates, offsets and areas above");

/** 32-bit code at SF_TR_HIGH of SF_HIGH_PAGE, entered by the far jump of the
 * fresh start page: flat code and data, paging off, no stack. Stores the word
 * SF_FRESH_ASK into this page when it is not zero, then goes to SF_TR_PM of the
 * same page. Clobbers EAX, DS and the flags. */
static const uint8_t smp_fixture_high[] = {
    0x66, 0xb8, 0x10, 0x00,             /* 00 mov ax, 10h */
    0x8e, 0xd8,                         /* 04 mov ds, ax */
    0xa1, 0, 0, 0, 0,                   /* 06 mov eax, [SF_FRESH_PAGE+SF_FRESH_ASK] */
    0x85, 0xc0,                         /* 0b test eax, eax */
    0x74, 0x05,                         /* 0d jz 14h */
    0xa3, 0, 0, 0, 0,                   /* 0f mov [SF_HIGH_PAGE+SF_HIGH_SAID], eax */
    0xe9, 0, 0, 0, 0                    /* 14 jmp SF_TR_PM */
};
_Static_assert(SF_TR_HIGH>SF_TR_RET && SF_TR_HIGH+sizeof smp_fixture_high<=SF_HIGH_SAID,
               "the code of the high page overlaps nothing");

/** Largest blob: what the block has left after the fixed pages. The blob
 * checks its own size against the same value when it is assembled
 * (smp_guest.asm, SF_BLOB_MAX and its named error). */
#define SF_BLOB_MAX ((size_t)(SF_BLOCK_PAGES-SF_P_CODE)*SF_PAGE)
/** Pages of the block for a blob of `blob_bytes`: the fixed pages and the
 * pages the blob needs. Zero when the blob is empty or larger than
 * SF_BLOB_MAX. Pure. */
static inline size_t smp_fixture_pages(size_t blob_bytes)
{
    if (!blob_bytes || blob_bytes>SF_BLOB_MAX) return 0;
    return SF_P_CODE+(blob_bytes+SF_PAGE-1)/SF_PAGE;
}

/** One IDT gate of the blob: `vector` 0..255 or SF_GATE_DEFAULT for every
 * vector without an entry of its own; `offset` is the handler's offset in
 * the blob. The blob owns the table (smp_guest.asm, SfGates). */
typedef struct { uint32_t vector, offset; } SmpFixtureGate;

/** Start state of vCPU 0, the registers smp_guest.asm documents at SfStart
 * included. Addresses are guest-virtual, equal to guest-physical. `efer`
 * holds LME and LMA only; the caller adds what its VMCB needs (SVME). CS is
 * SF_SEL_CODE, the data segments SF_SEL_DATA. */
typedef struct {
    uint64_t cr0, cr3, cr4, efer, rip, rsp, rflags;
    uint64_t gdt_base, idt_base;
    uint32_t gdt_limit, idt_limit;
    uint64_t rbx;
} SmpFixtureCpu;

/** Store `value` at `at`, little-endian; `at` need not be aligned. */
static inline void sf_put64(uint8_t *at, uint64_t value)
{
    stock_tramp_put32(at,0,(uint32_t)value);
    stock_tramp_put32(at,4,(uint32_t)(value>>32));
}

/** One start page: code and tables for the page at guest-physical `base`,
 * jumping to `entry` in 64-bit mode with CR3 = `cr3`; the RET at SF_TR_RET;
 * zeros elsewhere. `page` is its host pointer. */
static inline void smp_fixture_start_page(uint8_t *page, uint32_t base, uint32_t cr3, uint64_t entry)
{
    volatile uint8_t *clear=page; /* freestanding image: no memset or memcpy call */
    for (size_t i=0;i<SF_PAGE;++i) clear[i]=0;
    for (size_t i=0;i<sizeof smp_fixture_tramp;++i) clear[i]=smp_fixture_tramp[i];
    stock_tramp_put32(page,SF_TR_PM_PTR,base+SF_TR_PM);
    stock_tramp_put32(page,SF_TR_CR3,cr3);
    stock_tramp_put32(page,SF_TR_LM_PTR,base+SF_TR_LM);
    sf_put64(page+SF_TR_ENTRY,entry);
    sf_put64(page+SF_TR_GDT+8,SF_TR_DESC_CODE32);
    sf_put64(page+SF_TR_GDT+16,SF_TR_DESC_DATA);
    sf_put64(page+SF_TR_GDT+24,SF_TR_DESC_CODE64);
    page[SF_TR_GDTR]=4*8-1;
    stock_tramp_put32(page,SF_TR_GDTR+2,base+SF_TR_GDT);
    page[SF_TR_RET]=0xc3;
}

/** Part 11: put smp_fixture_real in front of the start code of `start`, a page
 * smp_fixture_start_page has written for SF_START_PAGE, and lay out `real`, the
 * page of SF_REAL_PAGE: its vector table and the operand of the LIDT, zeros
 * elsewhere. Both are host pointers. */
static inline void smp_fixture_real_fault(uint8_t *start, uint8_t *real)
{
    volatile uint8_t *to=real;
    for (size_t i=0;i<SF_PAGE;++i) to[i]=0;
    for (unsigned vector=0;vector<SF_REAL_VECTORS;++vector)
        stock_tramp_put32(real,4*vector,(uint32_t)(SF_START_PAGE>>4)<<16 |
                                        (vector==13 ? (uint32_t)SF_TR_REAL_GP : (uint32_t)SF_TR_REAL_OTHER));
    real[SF_REAL_IDTR]=4*SF_REAL_VECTORS-1;
    stock_tramp_put32(real,SF_REAL_IDTR+2,SF_REAL_PAGE);
    to=start+SF_TR_REAL;
    for (size_t i=0;i<sizeof smp_fixture_real;++i) to[i]=smp_fixture_real[i];
    start[0]=0xe9; start[1]=(uint8_t)(SF_TR_REAL-3); start[2]=(uint8_t)((SF_TR_REAL-3)>>8); /* jmp SF_TR_REAL */
}

/** The page whose first fetch the board must refuse in the variant `mode` and
 * that holds code to go on with; 0 for a variant without such a page. */
static inline uint32_t smp_fixture_refused(unsigned mode)
{
    return mode==SF_MODE_HIGH ? (uint32_t)SF_AFTER_PEI : mode==SF_MODE_REAL ? (uint32_t)SF_AFTER_HOLE : 0u;
}

/** JMP segment:offset, five bytes in 16-bit code. */
static inline void sf_far_jump(uint8_t *at, uint32_t segment, uint32_t offset)
{
    at[0]=0xea; at[1]=(uint8_t)offset; at[2]=(uint8_t)(offset>>8);
    at[3]=(uint8_t)segment; at[4]=(uint8_t)(segment>>8);
}

/** The page the fresh start page jumps to in protected mode, for the page at
 * guest-physical `base`. The word SF_HIGH_SAID is always that of SF_HIGH_PAGE,
 * where the guest reads it. Other parameters as smp_fixture_start_page. */
static inline void smp_fixture_high_page(uint8_t *page, uint32_t base, uint32_t cr3, uint64_t entry)
{
    smp_fixture_start_page(page,base,cr3,entry);
    for (size_t i=0;i<sizeof smp_fixture_high;++i) page[SF_TR_HIGH+i]=smp_fixture_high[i];
    stock_tramp_put32(page,SF_TR_HIGH+0x07,SF_FRESH_PAGE+SF_FRESH_ASK);
    stock_tramp_put32(page,SF_TR_HIGH+0x10,SF_HIGH_PAGE+SF_HIGH_SAID);
    stock_tramp_put32(page,SF_TR_HIGH+0x15,(uint32_t)SF_TR_PM-(uint32_t)(SF_TR_HIGH+sizeof smp_fixture_high));
}

/** The pages of part 12 for the variant `mode` (SF_MODE_).
 * @param fresh host pointer to the SF_FRESH_PAGES pages of SF_FRESH_PAGE
 * @param high  host pointer to the page of SF_HIGH_PAGE
 * @param refused host pointer to the page of smp_fixture_refused(mode); not
 *              used when that is 0
 * @param cr3   the guest's CR3
 * @param entry guest address of the 64-bit code both starts arrive at */
static inline void smp_fixture_fresh_pages(uint8_t *fresh, uint8_t *high, uint8_t *refused, uint32_t cr3,
                                           uint64_t entry, unsigned mode)
{
    const unsigned lead=mode==SF_MODE_PAGES ? SF_LEAD_PAGES : mode==SF_MODE_IO || mode==SF_MODE_REAL ? 1u : 0u;
    volatile uint8_t *clear=fresh;
    for (size_t i=0;i<(size_t)SF_FRESH_PAGES*SF_PAGE;++i) clear[i]=0;
    for (unsigned n=0;n<lead;++n) {
        uint8_t *at=fresh+(size_t)n*SF_PAGE;
        if (mode==SF_MODE_IO) {
            *at++=0xba; *at++=0xf8; *at++=0x03; /* mov dx, 3F8h */
            *at++=0xb0; *at++='!';              /* mov al, '!' */
            *at++=0xee;                         /* out dx, al */
        }
        if (mode==SF_MODE_REAL) sf_far_jump(at,0xffff,0x10);
        else sf_far_jump(at,(SF_FRESH_PAGE+(n+1)*SF_PAGE)>>4,0); /* the next page */
    }
    uint8_t *start=fresh+(size_t)lead*SF_PAGE;
    smp_fixture_start_page(start,SF_FRESH_PAGE+lead*SF_PAGE,cr3,entry);
    stock_tramp_put32(start,SF_TR_PM_PTR,(mode==SF_MODE_HIGH ? SF_AFTER_PEI : SF_HIGH_PAGE)+SF_TR_HIGH);
    smp_fixture_high_page(high,SF_HIGH_PAGE,cr3,entry);
    if (mode==SF_MODE_HIGH) smp_fixture_high_page(refused,SF_AFTER_PEI,cr3,entry);
    if (mode==SF_MODE_REAL) {
        clear=refused;
        for (size_t i=0;i<SF_PAGE;++i) clear[i]=0;
        sf_far_jump(refused,(SF_FRESH_PAGE+SF_PAGE)>>4,0); /* the start page */
    }
}

/** A flat data descriptor (present, DPL 0, read/write, accessed) with the
 * given base: AMD APM vol. 2 section 4.7, data-segment descriptor. */
static inline uint64_t sf_data_descriptor(uint32_t base)
{
    return SF_TR_DESC_DATA | (uint64_t)(base&0xffffffu)<<16 | (uint64_t)(base>>24)<<56;
}

/** Write the guest image and describe the start state of vCPU 0.
 *
 * @param block      host pointer to the smp_fixture_pages(blob_bytes) pages
 *                   that back guest-physical SF_G_BASE; page aligned. All of
 *                   them are overwritten.
 * @param low        host pointer to the SF_LOW_PAGES pages that back
 *                   guest-physical SF_LATE_PAGE, SF_START_PAGE and
 *                   SF_REAL_PAGE, in this order; page aligned.
 * @param fresh      host pointer to the SF_FRESH_PAGES pages that back
 *                   SF_FRESH_PAGE; page aligned.
 * @param high       host pointer to the page that backs SF_HIGH_PAGE; page
 *                   aligned.
 * @param refused    host pointer to the page that backs
 *                   smp_fixture_refused(mode); page aligned. Not looked at
 *                   when that is 0.
 * @param blob       guest code, copied to page SF_P_CODE and the pages after
 *                   it; vCPU 0 enters it at its first byte.
 * @param blob_bytes its size, 1..SF_BLOB_MAX.
 * @param gates      IDT gate table: exactly one SF_GATE_DEFAULT entry, no
 *                   vector twice, every offset inside the blob.
 * @param gate_count number of entries, 1..257.
 * @param ap_entry   offset in the blob of vCPU 1's 64-bit entry.
 * @param late_entry offset of the entry the late page jumps to.
 * @param fresh_entry offset of the entry the pages of part 12 jump to.
 * @param mode       SF_MODE_: which pages part 12 finds.
 * @param cpu        receives the start state of vCPU 0.
 * @return 1 when built; 0 when an argument is refused, with nothing written
 *         to `block`, `low`, `fresh`, `high`, `refused` or `cpu`.
 *
 * Result: four-level tables whose only leaves are the first 2 MiB, the
 * fixture's 2 MiB block, that of SF_HIGH_PAGE, that of the refused page of
 * `mode` and that of the xAPIC page, all identity, writable and supervisor;
 * the GDT of SF_SEL_ and an IDT of 64-bit
 * interrupt gates, DPL 0, IST 0 (no TSS is used: there is no privilege change);
 * two empty stacks, two empty records and an empty mailbox; two pages that
 * each start with RET (C3h); the blob, with zeros after it to the end of its
 * last page; the two start pages, the first one with the code of part 11; the
 * page of part 11; the pages of part 12. */
static inline int smp_fixture_build(uint8_t *block, uint8_t *low, uint8_t *fresh, uint8_t *high, uint8_t *refused,
                                    const uint8_t *blob, size_t blob_bytes,
                                    const SmpFixtureGate *gates, size_t gate_count,
                                    size_t ap_entry, size_t late_entry, size_t fresh_entry, unsigned mode,
                                    SmpFixtureCpu *cpu)
{
    const size_t pages=smp_fixture_pages(blob_bytes);
    const uint64_t refused_page=smp_fixture_refused(mode);
    if (!block || ((uintptr_t)block&(SF_PAGE-1)) || !low || ((uintptr_t)low&(SF_PAGE-1)) || !blob || !pages ||
        !fresh || ((uintptr_t)fresh&(SF_PAGE-1)) || !high || ((uintptr_t)high&(SF_PAGE-1)) ||
        (refused_page && (!refused || ((uintptr_t)refused&(SF_PAGE-1)))) ||
        !gates || !gate_count || gate_count>257 || !cpu || mode<SF_MODE_RUN || mode>SF_MODE_STORM ||
        ap_entry>=blob_bytes || late_entry>=blob_bytes || fresh_entry>=blob_bytes ||
        ap_entry==late_entry || ap_entry==fresh_entry || late_entry==fresh_entry) return 0;
    size_t fallback=gate_count;
    for (size_t i=0;i<gate_count;++i) {
        if (gates[i].offset>=blob_bytes) return 0;
        if (gates[i].vector==SF_GATE_DEFAULT) fallback=i;
        else if (gates[i].vector>0xffu) return 0;
        for (size_t j=0;j<i;++j) if (gates[j].vector==gates[i].vector) return 0;
    }
    if (fallback==gate_count) return 0;

    const uint64_t base=SF_G_BASE, code=base+(uint64_t)SF_P_CODE*SF_PAGE;
    volatile uint8_t *clear=block;
    for (size_t i=0;i<pages*SF_PAGE;++i) clear[i]=0;
    uint8_t *pml4=block+SF_P_PML4*SF_PAGE, *pdpt=block+SF_P_PDPT*SF_PAGE, *pd=block+SF_P_PD_RAM*SF_PAGE;
    uint8_t *gdt=block+SF_P_GDT*SF_PAGE, *idt=block+SF_P_IDT*SF_PAGE;
    /* Present + writable; leaves add PS. User, NX and global stay clear. */
    sf_put64(pml4,(base+SF_P_PDPT*SF_PAGE)|3);
    sf_put64(pdpt,(base+SF_P_PD_RAM*SF_PAGE)|3);
    sf_put64(pdpt+8*((SF_APIC_VA>>30)&511),(base+SF_P_PD_APIC*SF_PAGE)|3);
    sf_put64(pd,0x83);
    sf_put64(pd+8*((base>>21)&511),base|0x83);
    sf_put64(pd+8*((SF_HIGH_PAGE>>21)&511),(SF_HIGH_PAGE&~UINT64_C(0x1fffff))|0x83);
    if (refused_page) sf_put64(pd+8*((refused_page>>21)&511),(refused_page&~UINT64_C(0x1fffff))|0x83);
    sf_put64(block+SF_P_PD_APIC*SF_PAGE+8*((SF_APIC_VA>>21)&511),(SF_APIC_VA&~UINT64_C(0x1fffff))|0x83);
    sf_put64(gdt+SF_SEL_CODE,UINT64_C(0x00209b0000000000)); /* L, P, DPL 0, execute/read, accessed */
    sf_put64(gdt+SF_SEL_DATA,SF_TR_DESC_DATA);
    sf_put64(gdt+SF_SEL_CODE_AP,UINT64_C(0x00209b0000000000));
    sf_put64(gdt+SF_SEL_AREA0,sf_data_descriptor(SF_G_BASE+SF_P_AREA0*SF_PAGE));
    sf_put64(gdt+SF_SEL_AREA1,sf_data_descriptor(SF_G_BASE+SF_P_AREA1*SF_PAGE));
    for (unsigned vector=0;vector<256;++vector) {
        size_t use=fallback;
        for (size_t i=0;i<gate_count;++i)
            if (gates[i].vector==vector) use=i;
        const uint64_t handler=code+gates[use].offset;
        sf_put64(idt+16*vector,(handler&0xffff)|((uint64_t)SF_SEL_CODE<<16)|(UINT64_C(0x8e)<<40)|
                               ((handler>>16&0xffff)<<48));
        sf_put64(idt+16*vector+8,handler>>32);
    }
    for (size_t i=0;i<blob_bytes;++i) clear[SF_P_CODE*SF_PAGE+i]=blob[i];
    block[SF_P_TOUCH*SF_PAGE]=block[SF_P_SPIN*SF_PAGE]=0xc3;
    const uint32_t cr3=SF_G_BASE+SF_P_PML4*SF_PAGE;
    smp_fixture_start_page(low,SF_LATE_PAGE,cr3,code+late_entry);
    smp_fixture_start_page(low+SF_PAGE,SF_START_PAGE,cr3,code+ap_entry);
    smp_fixture_real_fault(low+SF_PAGE,low+2*SF_PAGE);
    smp_fixture_fresh_pages(fresh,high,refused,cr3,code+fresh_entry,mode);

    cpu->cr0=SF_CR0;
    cpu->cr3=cr3;
    cpu->cr4=SF_CR4;
    cpu->efer=0x500; /* LME, LMA */
    cpu->rip=code;
    cpu->rsp=base+(uint64_t)(SF_P_STACK0+1)*SF_PAGE;
    cpu->rflags=2;
    cpu->gdt_base=base+SF_P_GDT*SF_PAGE; cpu->gdt_limit=SF_GDT_LIMIT;
    cpu->idt_base=base+SF_P_IDT*SF_PAGE; cpu->idt_limit=SF_PAGE-1;
    cpu->rbx=SF_APIC_VA;
    return 1;
}

#if (defined(HV_SMP_FIXTURE) || HV_SMP_STRESS) && defined(HV_STOCK_UEFI)
#include "hv_config.h"
/* ---- firmware glue: vCPU 0's cold VMCB starts in the fixture ---- */

/** Load the start state `cpu` into vCPU 0's cold VMCB and register bank: the
 * registers smp_fixture_cold() names, and nothing else. Shared with the stress
 * guest (smp_stress.h). */
static void smp_fixture_load(UINT8 *vmcb, UINT64 frame[14], const SmpFixtureCpu *cpu)
{
    FIELD(UINT64,Cr0)=cpu->cr0; FIELD(UINT64,Cr3)=cpu->cr3; FIELD(UINT64,Cr4)=cpu->cr4;
    FIELD(UINT64,GuestEfer)=cpu->efer|SVME;
    for (UINTN seg=Es;seg<=0x450;seg+=16) { /* ES, CS, SS, DS, FS, GS (APM Vol. 2 Table B-2) */
        FIELD(UINT16,seg)=seg==Cs ? SF_SEL_CODE : SF_SEL_DATA;
        FIELD(UINT16,seg+2)=seg==Cs ? 0x29b : 0xc93; /* L + P + code | G + D + P + data */
        FIELD(UINT32,seg+4)=0xffffffffu;
        FIELD(UINT64,seg+8)=0;
    }
    FIELD(UINT8,0x4cb)=0; /* CPL */
    FIELD(UINT32,0x464)=cpu->gdt_limit; FIELD(UINT64,0x468)=cpu->gdt_base;
    FIELD(UINT32,0x484)=cpu->idt_limit; FIELD(UINT64,0x488)=cpu->idt_base;
    FIELD(UINT64,Rip)=cpu->rip; FIELD(UINT64,Rsp)=cpu->rsp; FIELD(UINT64,Flags)=cpu->rflags;
    *stock_cpu_gpr(vmcb,frame,3)=cpu->rbx;
}
#endif

#if defined(HV_SMP_FIXTURE) && defined(HV_STOCK_UEFI)
/** smp_guest.asm. SfStart..SfEnd is the blob (entry contract beside
 * SfStart), SfApStart and SfApLate the 64-bit entries of the two start
 * pages, SfApFresh that of the pages of part 12, SfGates..SfGatesEnd the IDT
 * gate table. Data for smp_fixture_cold only: the firmware never executes
 * them. The vectors the guest sends are fixed by the pages: SF_START_PAGE >> 12
 * and, in part 12, SF_FRESH_PAGE >> 12. */
extern const UINT8 SfStart[], SfEnd[], SfApStart[], SfApLate[], SfApFresh[];
extern const SmpFixtureGate SfGates[], SfGatesEnd[];

/** Replace the reset state of vCPU 0's cold VMCB by the fixture guest.
 *
 * Call once, on vCPU 0, after w01_reset_state, stock_cpu_controls and the
 * cold flash and NPT audit, before the first VMRUN. The other vCPUs keep
 * the INIT state the board gives them. `vmcb` is vCPU 0's VMCB and `frame`
 * its general-register bank (StockVcpu.vmcb and .frame). The image goes into
 * the board's private DRAM through the DRAM descriptor (q35_low_ram_span),
 * never through a guest pointer.
 *
 * Changes only guest state: CR0/CR3/CR4/EFER (SVME kept, as VMRUN
 * requires), flat 64-bit CS and data segments, GDTR, IDTR, RIP, RSP,
 * RFLAGS and RBX. Intercepts, permission maps, the nested table, TR and LDTR
 * stay as the cold board set them. Logs one `HV:SMP:FIXTURE` line with
 * HV_DBG_BOOT, the component of every other `HV:SMP:` receipt.
 * @return NULL, or the stop reason "SMP FIXTURE LAYOUT" with the VMCB and
 *         the bank unchanged when a DRAM span or the blob is refused. */
static const char *smp_fixture_cold(UINT8 *vmcb, UINT64 frame[14])
{
    const UINT32 refused_page=smp_fixture_refused(HV_SMP_FIXTURE);
    UINT64 pa, low, fresh, high, refused=0;
    SmpFixtureCpu cpu;
    const UINTN bytes=(UINTN)(SfEnd-SfStart);
    const UINT64 pages=smp_fixture_pages(bytes);
    if (!pages || !q35_low_ram_span(&stock_ram,SF_G_BASE,pages*SF_PAGE,&pa) ||
        !q35_low_ram_span(&stock_ram,SF_LATE_PAGE,SF_LOW_PAGES*SF_PAGE,&low) ||
        !q35_low_ram_span(&stock_ram,SF_FRESH_PAGE,SF_FRESH_PAGES*SF_PAGE,&fresh) ||
        !q35_low_ram_span(&stock_ram,SF_HIGH_PAGE,SF_PAGE,&high) ||
        (refused_page && !q35_low_ram_span(&stock_ram,refused_page,SF_PAGE,&refused)) ||
        !smp_fixture_build((UINT8 *)(UINTN)pa,(UINT8 *)(UINTN)low,(UINT8 *)(UINTN)fresh,(UINT8 *)(UINTN)high,
                           (UINT8 *)(UINTN)refused,SfStart,bytes,SfGates,(UINTN)(SfGatesEnd-SfGates),(UINTN)(SfApStart-SfStart),
                           (UINTN)(SfApLate-SfStart),(UINTN)(SfApFresh-SfStart),HV_SMP_FIXTURE,&cpu))
        return "SMP FIXTURE LAYOUT";
    smp_fixture_load(vmcb,frame,&cpu);
    HV_LOG_BOOT(
        stock_uart("HV:SMP:FIXTURE:RIP="); stock_uart_hex(cpu.rip);
        stock_uart(":BYTES="); stock_uart_hex(bytes); stock_uart("\r\n");
    );
    return 0;
}
#endif
#endif
