/** @file Stress guest for two to eight virtual processors (vCPUs) on the stock
 * board: its memory image and the start state of vCPU 0. The guest is
 * smp_stress_guest.asm, which documents its parts, its serial lines, its waits
 * and what a pass cannot show.
 *
 * It is a second guest beside the functional fixture (smp_fixture.h) and
 * takes three things from it: the start page through which a vCPU reaches
 * 64-bit mode (smp_fixture_start_page; SF_START_PAGE for all vCPUs at once,
 * SF_LATE_PAGE for one that is started again after an INIT), the record of
 * vCPU 0's start state with the code that loads it, and the reasons for both,
 * which stand there: vCPU 0 makes the first fetch from each start page in long
 * mode, and no start code stores anything.
 *
 * Two 2 MiB blocks. The first holds the tables, records, stacks and the code,
 * and from SS_P_EVENT on the fresh pages of the EVENTS part; the second is left
 * as the board has it, cold, and gives the RACE part its fresh pages. No page
 * of either may start with the bytes MZ: the board looks
 * for a PE image around a first fetch (stock_dxe_find_covering).
 *
 * Two parts, as in smp_fixture.h: the first is pure, the second, compiled only
 * with HV_SMP_STRESS in a stock board build, loads vCPU 0's cold VMCB.
 */
#ifndef HV_SMP_STRESS_H
#define HV_SMP_STRESS_H
#include "smp_fixture.h"

/** Guest-physical layout: consecutive 4 KiB pages from SS_G_BASE, identity
 * mapped. smp_stress_guest.asm addresses them relative to SsStart (its SS_OFF_
 * constants). SS_G_BASE has the reason of SF_G_BASE. */
enum {
    SS_G_BASE=0x1000000,
    SS_VCPUS=8,       /**< records and stacks; the guest refuses a larger count */
    SS_P_PML4=0,
    SS_P_PDPT,        /**< slot 0 -> SS_P_PD_RAM, slot 3 -> SS_P_PD_APIC */
    SS_P_PD_RAM,      /**< three 2 MiB leaves: the first 2 MiB and both blocks */
    SS_P_PD_APIC,
    SS_P_GDT,         /**< see SS_SEL_; behind it the operands SS_GDTR and SS_IDTR */
    SS_P_IDT,         /**< 256 interrupt gates, shared by all vCPUs */
    SS_P_MAIL,        /**< words all vCPUs use */
    SS_P_NOBODY,      /**< record of a vCPU whose number is not usable */
    SS_P_AREA,        /**< SS_VCPUS records, one page each */
    SS_P_STACK=SS_P_AREA+SS_VCPUS,
    SS_P_TOUCH=SS_P_STACK+SS_VCPUS, /**< fresh pages of TOUCH, one for each pair of vCPUs */
    SS_P_CODE=SS_P_TOUCH+SS_VCPUS*SS_VCPUS, /**< first page of the blob */
    SS_P_EVENT=128,                 /**< fresh pages of EVENTS, to the end of the block */
    SS_BLOCK_PAGES=512,
    SS_RACE_PAGES=512, /**< the second block: SS_RACE_ROUNDS groups of four */
    SS_SEL_CODE=0x08, SS_SEL_DATA=0x10,
    SS_SEL_CODE_AP=0x18, /**< the selector a vCPU arrives with from the start page */
    SS_SEL_NOBODY=0x20,
    SS_SEL_AREA=0x28,    /**< + 8 * vCPU: data, base = its record */
    SS_GDT_LIMIT=SS_SEL_AREA+8*SS_VCPUS-1,
    SS_GDTR=0x100, SS_IDTR=0x110
};
_Static_assert(!(SS_G_BASE&0x1fffff) && SS_P_CODE<SS_BLOCK_PAGES, "the fixed pages lie in the first block");
_Static_assert(SS_P_CODE-SS_P_GDT==0x54 && SS_P_CODE-SS_P_MAIL==0x52 && SS_P_CODE-SS_P_AREA==0x50 &&
               SS_P_STACK-SS_P_AREA==8 && SS_P_CODE-SS_P_TOUCH==0x40 && SS_BLOCK_PAGES-SS_P_CODE==0x1a8 &&
               SS_P_EVENT-SS_P_CODE==0x28 && SS_BLOCK_PAGES-SS_P_EVENT==0x180,
               "the SS_OFF_ constants of smp_stress_guest.asm");
_Static_assert(SS_G_BASE+(SS_BLOCK_PAGES+SS_RACE_PAGES)*SF_PAGE<=0x1780000,
               "below the addresses the board's PEI rules look at");
_Static_assert(SS_GDT_LIMIT<SS_GDTR, "the table ends before the operands");

/** Largest blob, compared with SS_BLOB_MAX of smp_stress_guest.asm. */
#define SS_BLOB_MAX ((size_t)(SS_P_EVENT-SS_P_CODE)*SF_PAGE)
/** Pages of the first block for a blob of `blob_bytes`; zero when the blob is
 * empty or larger than SS_BLOB_MAX. Pure. */
static inline size_t smp_stress_pages(size_t blob_bytes)
{
    if (!blob_bytes || blob_bytes>SS_BLOB_MAX) return 0;
    return SS_P_CODE+(blob_bytes+SF_PAGE-1)/SF_PAGE;
}

/** The 10-byte operand of LGDT and LIDT in 64-bit mode (AMD APM vol. 2 section
 * 4.6.2 names the register's fields). */
static inline void ss_put_table(uint8_t *at, uint32_t limit, uint64_t base)
{
    at[0]=(uint8_t)limit; at[1]=(uint8_t)(limit>>8);
    sf_put64(at+2,base);
}

/** Write the guest image and describe the start state of vCPU 0.
 *
 * @param block      host pointer to the smp_stress_pages(blob_bytes) pages that
 *                   back guest-physical SS_G_BASE; page aligned. All of them
 *                   are overwritten. The rest of both blocks is not touched.
 * @param low        host pointer to the two pages that back SF_LATE_PAGE and
 *                   SF_START_PAGE, in this order; page aligned.
 * @param blob       guest code, copied to page SS_P_CODE and the pages after
 *                   it; vCPU 0 enters it at its first byte.
 * @param blob_bytes its size, 1..SS_BLOB_MAX.
 * @param gates      IDT gate table: exactly one SF_GATE_DEFAULT entry, no
 *                   vector twice, every offset inside the blob.
 * @param gate_count number of entries, 1..257.
 * @param ap_entry   offset in the blob of the other vCPUs' 64-bit entry.
 * @param late_entry offset of the entry the late page jumps to.
 * @param cpu        receives the start state of vCPU 0.
 * @return 1 when built; 0 when an argument is refused, with nothing written.
 */
static inline int smp_stress_build(uint8_t *block, uint8_t *low, const uint8_t *blob, size_t blob_bytes,
                                   const SmpFixtureGate *gates, size_t gate_count, size_t ap_entry,
                                   size_t late_entry, SmpFixtureCpu *cpu)
{
    const size_t pages=smp_stress_pages(blob_bytes);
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

    const uint64_t base=SS_G_BASE, code=base+(uint64_t)SS_P_CODE*SF_PAGE;
    volatile uint8_t *clear=block; /* freestanding image: no memset or memcpy call */
    for (size_t i=0;i<pages*SF_PAGE;++i) clear[i]=0;
    uint8_t *pml4=block+SS_P_PML4*SF_PAGE, *pdpt=block+SS_P_PDPT*SF_PAGE, *pd=block+SS_P_PD_RAM*SF_PAGE;
    uint8_t *gdt=block+SS_P_GDT*SF_PAGE, *idt=block+SS_P_IDT*SF_PAGE;
    /* Present + writable; leaves add PS. User, NX and global stay clear. */
    sf_put64(pml4,(base+SS_P_PDPT*SF_PAGE)|3);
    sf_put64(pdpt,(base+SS_P_PD_RAM*SF_PAGE)|3);
    sf_put64(pdpt+8*((SF_APIC_VA>>30)&511),(base+SS_P_PD_APIC*SF_PAGE)|3);
    sf_put64(pd,0x83);
    sf_put64(pd+8*((base>>21)&511),base|0x83);
    sf_put64(pd+8*(((base>>21)&511)+1),(base+0x200000)|0x83);
    sf_put64(block+SS_P_PD_APIC*SF_PAGE+8*((SF_APIC_VA>>21)&511),(SF_APIC_VA&~UINT64_C(0x1fffff))|0x83);
    sf_put64(gdt+SS_SEL_CODE,UINT64_C(0x00209b0000000000)); /* L, P, DPL 0, execute/read, accessed */
    sf_put64(gdt+SS_SEL_DATA,SF_TR_DESC_DATA);
    sf_put64(gdt+SS_SEL_CODE_AP,UINT64_C(0x00209b0000000000));
    sf_put64(gdt+SS_SEL_NOBODY,sf_data_descriptor(SS_G_BASE+SS_P_NOBODY*SF_PAGE));
    for (uint32_t k=0;k<SS_VCPUS;++k)
        sf_put64(gdt+SS_SEL_AREA+8*k,sf_data_descriptor(SS_G_BASE+(SS_P_AREA+k)*SF_PAGE));
    ss_put_table(gdt+SS_GDTR,SS_GDT_LIMIT,base+SS_P_GDT*SF_PAGE);
    ss_put_table(gdt+SS_IDTR,SF_PAGE-1,base+SS_P_IDT*SF_PAGE);
    for (unsigned vector=0;vector<256;++vector) {
        size_t use=fallback;
        for (size_t i=0;i<gate_count;++i)
            if (gates[i].vector==vector) use=i;
        const uint64_t handler=code+gates[use].offset;
        sf_put64(idt+16*vector,(handler&0xffff)|((uint64_t)SS_SEL_CODE<<16)|(UINT64_C(0x8e)<<40)|
                               ((handler>>16&0xffff)<<48));
        sf_put64(idt+16*vector+8,handler>>32);
    }
    for (size_t i=0;i<blob_bytes;++i) clear[SS_P_CODE*SF_PAGE+i]=blob[i];
    const uint32_t cr3=SS_G_BASE+SS_P_PML4*SF_PAGE;
    smp_fixture_start_page(low,SF_LATE_PAGE,cr3,code+late_entry);
    smp_fixture_start_page(low+SF_PAGE,SF_START_PAGE,cr3,code+ap_entry);

    cpu->cr0=SF_CR0;
    cpu->cr3=cr3;
    cpu->cr4=SF_CR4;
    cpu->efer=0x500; /* LME, LMA */
    cpu->rip=code;
    cpu->rsp=base+(uint64_t)(SS_P_STACK+1)*SF_PAGE;
    cpu->rflags=2;
    cpu->gdt_base=base+SS_P_GDT*SF_PAGE; cpu->gdt_limit=SS_GDT_LIMIT;
    cpu->idt_base=base+SS_P_IDT*SF_PAGE; cpu->idt_limit=SF_PAGE-1;
    cpu->rbx=SF_APIC_VA;
    return 1;
}

#if HV_SMP_STRESS && defined(HV_STOCK_UEFI)
/* ---- firmware glue: vCPU 0's cold VMCB starts in the stress guest ---- */

/** smp_stress_guest.asm: the blob, the two 64-bit entries of the other vCPUs in
 * it and the IDT gate table. Data for smp_stress_cold only. */
extern const UINT8 SsStart[], SsEnd[], SsApStart[], SsApLate[];
extern const SmpFixtureGate SsGates[], SsGatesEnd[];

/** Replace the reset state of vCPU 0's cold VMCB by the stress guest. Called
 * where smp_fixture_cold() is and under the same conditions. The image goes
 * into the board's private DRAM through the DRAM descriptor. Logs one
 * `HV:SMP:STRESS` line with HV_DBG_BOOT.
 * @return NULL, or the stop reason "SMP STRESS LAYOUT" with the VMCB and the
 *         register bank unchanged when a DRAM span or the blob is refused. */
static const char *smp_stress_cold(UINT8 *vmcb, UINT64 frame[14])
{
    UINT64 pa, low;
    SmpFixtureCpu cpu;
    const UINTN bytes=(UINTN)(SsEnd-SsStart);
    /* Both blocks, the pages of the RACE part included, are the board's DRAM. */
    if (!q35_low_ram_span(&stock_ram,SS_G_BASE,(SS_BLOCK_PAGES+SS_RACE_PAGES)*SF_PAGE,&pa) ||
        !q35_low_ram_span(&stock_ram,SF_LATE_PAGE,2*SF_PAGE,&low) ||
        !smp_stress_build((UINT8 *)(UINTN)pa,(UINT8 *)(UINTN)low,SsStart,bytes,SsGates,(UINTN)(SsGatesEnd-SsGates),
                          (UINTN)(SsApStart-SsStart),(UINTN)(SsApLate-SsStart),&cpu))
        return "SMP STRESS LAYOUT";
    smp_fixture_load(vmcb,frame,&cpu);
    HV_LOG_BOOT(
        stock_uart("HV:SMP:STRESS:RIP="); stock_uart_hex(cpu.rip);
        stock_uart(":BYTES="); stock_uart_hex(bytes); stock_uart("\r\n");
    );
    return 0;
}
#endif
#endif
