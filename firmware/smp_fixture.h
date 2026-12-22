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
 * The nested table maps cold DRAM writable and not executable, and the
 * owners that admit execution require long mode. A real-mode fetch by vCPU 1
 * from a page nobody has executed would therefore stop the board. vCPU 0
 * first calls the one-byte routine at SF_TR_RET of each start page in long
 * mode; stock_lazy_exec_page accepts a page of the first 2 MiB and makes it
 * read+execute, and the real-mode fetch of vCPU 1 finds it executable. The
 * page is then not writable. Hence the conditions of the layout:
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
 *    ignores INIT passes; only a failing guest sends INIT to a running vCPU.
 *  - STARTUP vector. A board that starts every vCPU at SF_START_PAGE,
 *    whatever the vector, passes; one that starts at the lower page fails.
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

/** Guest-physical layout: consecutive 4 KiB pages from SF_G_BASE,
 * identity-mapped by the guest's own tables, which also map the first 2 MiB
 * (the start pages) and the block of the xAPIC page. The pages before the
 * blob are fixed; the blob comes last and takes the pages its assembled size
 * needs (smp_fixture_pages). SF_G_BASE is the same choice as EF_G_BASE of the
 * event fixture and for the same reason: any 2 MiB-aligned block of low DRAM
 * above the first 2 MiB and below 1780000h serves. smp_guest.asm addresses
 * the data pages relative to SfStart (its SF_OFF_ constants). */
enum {
    SF_PAGE=4096,
    SF_G_BASE=0x1000000,
    SF_START_PAGE=0x9000,  /**< vCPU 1 starts here: STARTUP vector 09h */
    SF_LATE_PAGE=0x8000,   /**< only an ignored second STARTUP names it: vector 08h */
    SF_P_PML4=0,      /**< guest PML4: slot 0 only */
    SF_P_PDPT,        /**< slot 0 -> SF_P_PD_RAM, slot 3 -> SF_P_PD_APIC */
    SF_P_PD_RAM,      /**< two 2 MiB leaves: the first 2 MiB and the fixture's block */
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
_Static_assert(SF_START_PAGE+SF_PAGE<=0xa0000, "the start pages lie below the legacy hole");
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
 * @param low        host pointer to the two pages that back guest-physical
 *                   SF_LATE_PAGE and SF_START_PAGE, in this order; page
 *                   aligned.
 * @param blob       guest code, copied to page SF_P_CODE and the pages after
 *                   it; vCPU 0 enters it at its first byte.
 * @param blob_bytes its size, 1..SF_BLOB_MAX.
 * @param gates      IDT gate table: exactly one SF_GATE_DEFAULT entry, no
 *                   vector twice, every offset inside the blob.
 * @param gate_count number of entries, 1..257.
 * @param ap_entry   offset in the blob of vCPU 1's 64-bit entry.
 * @param late_entry offset of the entry the late page jumps to.
 * @param cpu        receives the start state of vCPU 0.
 * @return 1 when built; 0 when an argument is refused, with nothing written
 *         to `block`, `low` or `cpu`.
 *
 * Result: four-level tables whose only leaves are the first 2 MiB, the
 * fixture's 2 MiB block and the 2 MiB block of the xAPIC page, all identity,
 * writable and supervisor; the GDT of SF_SEL_ and an IDT of 64-bit interrupt
 * gates, DPL 0, IST 0 (no TSS is used: there is no privilege change);
 * two empty stacks, two empty records and an empty mailbox; two pages that
 * each start with RET (C3h); the blob, with zeros after it to the end of its
 * last page; the two start pages. */
static inline int smp_fixture_build(uint8_t *block, uint8_t *low, const uint8_t *blob, size_t blob_bytes,
                                    const SmpFixtureGate *gates, size_t gate_count,
                                    size_t ap_entry, size_t late_entry, SmpFixtureCpu *cpu)
{
    const size_t pages=smp_fixture_pages(blob_bytes);
    if (!block || ((uintptr_t)block&(SF_PAGE-1)) || !low || ((uintptr_t)low&(SF_PAGE-1)) || !blob || !pages ||
        !gates || !gate_count || gate_count>257 || !cpu ||
        ap_entry>=blob_bytes || late_entry>=blob_bytes || ap_entry==late_entry) return 0;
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
 * pages, SfGates..SfGatesEnd the IDT gate table. Data for smp_fixture_cold
 * only: the firmware never executes them. The vectors the guest sends are
 * fixed by the pages: its STARTUP vector is SF_START_PAGE >> 12. */
extern const UINT8 SfStart[], SfEnd[], SfApStart[], SfApLate[];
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
    UINT64 pa, low;
    SmpFixtureCpu cpu;
    const UINTN bytes=(UINTN)(SfEnd-SfStart);
    const UINT64 pages=smp_fixture_pages(bytes);
    if (!pages || !q35_low_ram_span(&stock_ram,SF_G_BASE,pages*SF_PAGE,&pa) ||
        !q35_low_ram_span(&stock_ram,SF_LATE_PAGE,2*SF_PAGE,&low) ||
        !smp_fixture_build((UINT8 *)(UINTN)pa,(UINT8 *)(UINTN)low,SfStart,bytes,SfGates,
                           (UINTN)(SfGatesEnd-SfGates),(UINTN)(SfApStart-SfStart),(UINTN)(SfApLate-SfStart),&cpu))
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
