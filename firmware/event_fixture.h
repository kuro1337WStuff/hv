/** @file Event-delivery fixture for the stock board
 * (build.cmd l1-stock-uefi <debug|release> event-fixture[-negative|-sti]).
 *
 * The opt-in build starts the board's one vCPU in a small 64-bit guest
 * (firmware/event_guest.asm) instead of at the OVMF reset vector. The board
 * itself is the default one: the same exit handlers, intercept policy,
 * nested page table policy, emulated COM1 and xAPIC, and the same run loop.
 * Nothing here adds an intercept, maps a page or relaxes a stop. The guest
 * makes two code paths run on real #VMEXITs and prints its own verdict on
 * the board's COM1; the serial lines are listed in event_guest.asm.
 *
 *  - An accepted same-value WRMSR of APIC_BASE (stock_exit_msr.h, row 1Bh;
 *    the hypervisor logs it as `HV:MSR:SAME`), and in the negative build a
 *    refused one.
 *  - Event deliveries that take a #VMEXIT while the processor is pushing
 *    the interrupt frame, so that EXITINTINFO is valid and the event layer
 *    (stock_event.h) has to re-inject or let the instruction re-execute
 *    (AMD64 APM Vol. 2, 24593 r3.46: §15.7.2 with Figure 15-1 and Table
 *    15-1, §15.7.3, §15.20, §15.21.4).
 *  - INT1 (ICEBP, opcode F1h), which the intercept policy leaves to the
 *    processor (stock_exit_policy.h): once on a writable stack, where no
 *    exit belongs to the delivery, and once interrupted like the events
 *    above. The handler also reads DR6 (§8.2.2, §13.1.1.3, §15.9 Table
 *    15-7, §15.12.2). The interrupted one is what stock_event_int1()
 *    decides (stock_event.h).
 *  - Guest page faults, which the intercept policy leaves to the processor
 *    like INT3 (stock_exit_policy.h): a store to an address the guest's
 *    tables do not map, once with no exit at all and once with the push of
 *    its own delivery interrupted, and one taken inside the delivery of an
 *    INT3, which the processor then restarts (§8.2.15, §8.2.9, §15.25.7).
 *    The #PF gate uses IST 1 so that its handler has a stack when the
 *    interrupted one is the unmapped address (§8.9.4).
 *  - One single-step trap (§13.1.4): a #DB with a cause, which the board
 *    does intercept (EXITCODE 41h) and injects. Its delivery is not
 *    interrupted here.
 *  - The task priority without CR8 exits (stock_event.h, "Task priority
 *    without CR8 exits"; §15.21.2, §15.21.4, §16.6.4): the guest raises
 *    CR8 to the class of its timer vector, reads it back through CR8 and
 *    through the xAPIC, waits with IF = 1 until IRR shows the vector,
 *    checks that it is neither in service nor delivered, and lowers CR8.
 *    The processor must then take the vector the event layer offered as
 *    V_IRQ, once and before the next instruction; the event layer learns
 *    it at the following exit and logs `HV:EVT:TPR:TAKEN`. The case runs
 *    twice: on a writable stack, and on an armed trap page, where the
 *    delivery the processor started is interrupted and the event layer
 *    has to complete it. One MOV to CR8 follows a store that gave the
 *    xAPIC TPR a sub-class: that one is intercepted and must clear it.
 *    No other MOV CR8 of the guest may exit: the exit profile of a
 *    passing run has one exit with EXITCODE 18h and no row for 08h.
 *  - What the virtual CPU does not offer (stock_cpu_exit.h): RSM, RDPRU,
 *    MONITORX and MWAITX must each raise one #UD at the instruction, which
 *    the board injects (a processor without RDPRU or MONITORX raises it by
 *    itself), and CPUID leaf 20000000h must return four zeros and go on.
 *    All at CPL 0; event_guest.asm part 7 says why that is enough.
 *    The same part compares the EDX words of CPUID leaves 1 and 80000001h:
 *    the flags they share must be equal.
 *  - Instructions the board completes (stock_event_insn_done): CPUID, an
 *    intercepted RDTSC and an emulated port IN with RFLAGS.TF set must each
 *    give one #DB after the instruction with DR6.BS, and CPUID in the shadow
 *    of a MOV SS must answer from the leaf table (event_guest.asm part 8).
 *  - WRMSR values the board checks for the processor (stock_exit_msr.h): a
 *    non-canonical FS.base and a PAT with an undefined memory type must each
 *    give one #GP(0) at the instruction and leave the register alone, and
 *    ones in SFMASK bits 63:32 must read back as zero (event_guest.asm
 *    part 9).
 *  - MOV to DR6 and DR7 from ring 0 code in compatibility mode, with zeros and
 *    with ones in the upper halves of the source registers: both must read
 *    back as the low 32 bits (the processor executes them). A platform that
 *    raises #GP for the ones gets a verdict of its own. The guest builds the
 *    GDT with the 32-bit code segment itself; event_guest.asm part 10 says
 *    when a pass proves nothing.
 *  - Completed instructions that start with RFLAGS.RF set: a WRMSR and an
 *    xAPIC load restarted after a repaired #GP and #PF, and an RDMSR and a
 *    port IN started by an IRETQ that sets RF. Each must complete once and
 *    leave RF clear (stock_event_insn_done). event_guest.asm part 11 says
 *    when a pass proves nothing.
 *  - Accesses to EFER, CR4, APIC_BASE and the performance counters, and
 *    INVLPGB, INVPCID and TLBSYNC, that a processor with the board's CPUID
 *    refuses with #GP(0) or #UD (stock_cpu_exit.h), each kind with legal
 *    neighbours: one fault at the instruction, and nothing of the write
 *    taken. One of the three TLB instructions that runs without a fault has
 *    the verdict RAN: the processor under the board did not make the exit.
 *    RDTSC and RDPMC also run at CPL 3. The tables built here are
 *    supervisor only; the guest sets the U/S bits, the user segments and
 *    RSP0 of the TSS itself and undoes them (event_guest.asm part 12).
 *
 * How the exit is produced without touching the policy: the board maps
 * guest DRAM writable and not executable, admits a page that is fetched
 * from as read+execute without write (stock_lazy_exec_page) and turns it
 * writable again when it is written (stock_lazy_write_page). The guest
 * executes the RET at the start of a "trap page", points RSP at the end of
 * that page and raises an event. The first push of the interrupt frame
 * (§8.9.3) is then a write the nested table denies although the guest's
 * own table allows it (§15.25.8): #VMEXIT(NPF) with the final-translation
 * and write bits of EXITINFO1 (§15.25.7), taken during delivery. The
 * ordinary owner repairs the page and the event layer has to complete the
 * delivery. Each trap page serves one case because it stays writable. A
 * trap page whose RET the guest does not execute is an ordinary writable
 * stack: the first INT1 and the single step use one that way.
 *
 * Two parts. The first is pure: it lays out the guest's memory image and
 * describes its start state; a host test drives it. The second, compiled
 * only with HV_EVENT_FIXTURE in a stock board build, loads that state into
 * the cold VMCB.
 */
#ifndef HV_EVENT_FIXTURE_H
#define HV_EVENT_FIXTURE_H
#include <stddef.h>
#include <stdint.h>

/** Guest-physical layout: consecutive 4 KiB pages from EF_G_BASE,
 * identity-mapped by the guest's own tables, which map the whole 2 MiB
 * block (EF_BLOCK_PAGES). The pages before the blob are fixed; the blob
 * comes last and takes the pages its assembled size needs
 * (event_fixture_pages), so no page count of it is written down anywhere,
 * and EF_BLOB_MAX, the rest of the block, is its only bound. EF_G_BASE is
 * the fixture's choice, not an observed address: any 2 MiB-aligned block of
 * low DRAM above the first 2 MiB serves, because the board admits execution
 * there through stock_lazy_exec_page. It is kept below 1780000h, the lowest
 * address at which the PEI allocation owners (stock_shadow_view,
 * stock_pei_admit_view) follow the guest IDTR to a HOB list, so those
 * owners refuse on the address alone. */
enum {
    EF_PAGE=4096,
    EF_G_BASE=0x1000000,
    EF_P_PML4=0,      /**< guest PML4: slot 0 only */
    EF_P_PDPT,        /**< slot 0 -> EF_P_PD_RAM, slot 3 -> EF_P_PD_APIC */
    EF_P_PD_RAM,      /**< one 2 MiB leaf: the fixture's own block */
    EF_P_PD_APIC,     /**< one 2 MiB leaf: the block holding the xAPIC page */
    EF_P_GDT,         /**< null, 64-bit code (08h), flat data (10h) */
    EF_P_IDT,         /**< 256 interrupt gates */
    EF_P_STACK,       /**< boot stack, grows down from the end of the page */
    EF_P_TRAP,        /**< first trap page */
    EF_TRAP_PAGES=12, /**< one per event of the blob (event_guest.asm EF_TRAP_PAGES) */
    EF_P_TSS=EF_P_TRAP+EF_TRAP_PAGES, /**< 64-bit TSS; the rest of the page is the first IST 1 stack */
    EF_P_CODE=EF_P_TSS+1, /**< first page of the blob */
    EF_BLOCK_PAGES=512, /**< the 2 MiB block the guest's tables map as one leaf */
    EF_TSS_BYTES=0x68, /**< 64-bit TSS without an I/O bitmap (APM Vol. 2 Figure 12-8) */
    EF_TSS_IST1=0x24,  /**< offset of the IST 1 pointer in it */
    EF_SEL_CODE=0x08, EF_SEL_DATA=0x10,
    EF_MODE_RUN=1,       /**< every part; ends with the guest's verdict */
    EF_MODE_NEGATIVE=2,  /**< APIC_BASE with the enable bit cleared: must stop */
    EF_MODE_STI=3        /**< the interrupt-shadow blob (EfStiStart): lazy page owners inside an STI shadow */
};
#define EF_GATE_DEFAULT UINT32_C(0xffffffff)
#define EF_GATE_IST1 UINT32_C(0x100) /**< added to a gate's vector: the gate uses IST 1 */
/** First guest-virtual address after the fixture's 2 MiB block. The guest's
 * tables map nothing from here to the end of the next 2 MiB. */
#define EF_UNMAPPED_VA ((uint64_t)EF_G_BASE+UINT64_C(0x200000))
#define EF_APIC_VA UINT64_C(0xfee00000) /**< xAPIC page, identity (stock_xapic.h STOCK_APIC_BASE) */
_Static_assert(!(EF_G_BASE&0x1fffff) && EF_P_CODE<EF_BLOCK_PAGES, "the fixture lies in one 2 MiB block");
/** Largest blob: what the block has left after the fixed pages. The blob
 * checks its own size against the same value when it is assembled
 * (event_guest.asm, EF_BLOB_MAX and its named error). */
#define EF_BLOB_MAX ((size_t)(EF_BLOCK_PAGES-EF_P_CODE)*EF_PAGE)
/** Pages of the whole image for a blob of `blob_bytes`: the fixed pages
 * and the pages the blob needs. Zero when the blob is empty or larger than
 * EF_BLOB_MAX. Pure. */
static inline size_t event_fixture_pages(size_t blob_bytes)
{
    if (!blob_bytes || blob_bytes>EF_BLOB_MAX) return 0;
    return EF_P_CODE+(blob_bytes+EF_PAGE-1)/EF_PAGE;
}

/** One IDT gate of the blob: `vector` 0..255, optionally plus EF_GATE_IST1,
 * or EF_GATE_DEFAULT for every vector without an entry of its own; `offset`
 * is the handler's offset in the blob. The blob owns the table
 * (event_guest.asm, EfGates). */
typedef struct { uint32_t vector, offset; } EventFixtureGate;

/** Start state of the fixture guest: control registers, descriptor tables
 * and the registers event_guest.asm documents at EfStart. Addresses are
 * guest-virtual, equal to guest-physical. `efer` holds LME and LMA only;
 * the caller adds whatever its VMCB needs (SVME). */
typedef struct {
    uint64_t cr0, cr3, cr4, efer, rip, rsp, rflags;
    uint64_t gdt_base, idt_base;
    uint32_t gdt_limit, idt_limit;
    uint64_t rbx, rcx, rsi, rdi;
    uint64_t tr_base;  /**< the 64-bit TSS; TR needs a busy 64-bit TSS type and this base */
    uint32_t tr_limit;
} EventFixtureCpu;

static inline void ef_put64(uint8_t *at, uint64_t value)
{
    for (unsigned i=0;i<8;++i) at[i]=(uint8_t)(value>>(8*i));
}

/** Write the guest image and describe its start state.
 *
 * @param block      host pointer to the event_fixture_pages(blob_bytes)
 *                   pages that back guest-physical EF_G_BASE; page
 *                   aligned. All of them are overwritten.
 * @param blob       guest code, copied to page EF_P_CODE and the pages
 *                   after it; entered at its first byte.
 * @param blob_bytes its size, 1..EF_BLOB_MAX.
 * @param gates      IDT gate table: exactly one EF_GATE_DEFAULT entry, no
 *                   vector twice (with or without EF_GATE_IST1), every
 *                   offset inside the blob.
 * @param gate_count number of entries, 1..257.
 * @param mode       EF_MODE_RUN, EF_MODE_NEGATIVE or EF_MODE_STI, handed to
 *                   the blob in RCX; which blob it is, is the caller's
 *                   choice.
 * @param cpu        receives the start state.
 * @return 1 when built; 0 when an argument is refused, with nothing
 *         written to `block` or `cpu`.
 *
 * Result: four-level tables whose only leaves are the fixture's 2 MiB
 * block and the 2 MiB block of the xAPIC page, both identity, writable and
 * supervisor (AMD64 APM Vol. 2 §5.3); GDT and IDT pages; an empty stack
 * page; EF_TRAP_PAGES pages that each start with RET (C3h); one page that
 * starts with a 64-bit TSS (§12.2.5) whose IST 1 pointer is the end of
 * that same page (the blob may store another stack top there); the blob,
 * with zeros after it to the end of its last page.
 * Every gate is a 64-bit interrupt gate, DPL 0 (§4.8.4, §8.9.1), with IST
 * 1 where the table asks for it and IST 0 otherwise.
 * With IST 0 and no privilege change the frame is pushed on the stack the
 * guest is using, after RSP is aligned down to 16 bytes (§8.9.3), which is
 * what the trap pages rely on; with IST 1 it is pushed below the pointer
 * in the TSS whatever RSP is (§8.9.4). Nothing is mapped at
 * EF_UNMAPPED_VA. Long mode is on with paging and PAE; CR4
 * and EFER hold nothing the stock virtual CPU refuses (STOCK_CPU_CR4,
 * STOCK_CPU_EFER). */
static inline int event_fixture_build(uint8_t *block, const uint8_t *blob, size_t blob_bytes,
                                      const EventFixtureGate *gates, size_t gate_count,
                                      unsigned mode, EventFixtureCpu *cpu)
{
    const size_t pages=event_fixture_pages(blob_bytes);
    if (!block || ((uintptr_t)block&(EF_PAGE-1)) || !blob || !pages ||
        !gates || !gate_count || gate_count>257 || !cpu ||
        (mode!=EF_MODE_RUN && mode!=EF_MODE_NEGATIVE && mode!=EF_MODE_STI)) return 0;
    size_t fallback=gate_count;
    for (size_t i=0;i<gate_count;++i) {
        if (gates[i].offset>=blob_bytes) return 0;
        if (gates[i].vector==EF_GATE_DEFAULT) fallback=i;
        else if (gates[i].vector&~(EF_GATE_IST1|0xffu)) return 0;
        for (size_t j=0;j<i;++j) /* also a second default; one vector with and without IST is twice */
            if (gates[j].vector==gates[i].vector ||
                (gates[j].vector!=EF_GATE_DEFAULT && gates[i].vector!=EF_GATE_DEFAULT &&
                 !((gates[j].vector^gates[i].vector)&0xffu))) return 0;
    }
    if (fallback==gate_count) return 0;

    const uint64_t base=EF_G_BASE, code=base+(uint64_t)EF_P_CODE*EF_PAGE;
    volatile uint8_t *clear=block; /* freestanding image: no memset call */
    for (size_t i=0;i<pages*EF_PAGE;++i) clear[i]=0;
    uint8_t *pml4=block+EF_P_PML4*EF_PAGE, *pdpt=block+EF_P_PDPT*EF_PAGE;
    uint8_t *gdt=block+EF_P_GDT*EF_PAGE, *idt=block+EF_P_IDT*EF_PAGE;
    /* Present + writable; leaves add PS. User, NX and global stay clear. */
    ef_put64(pml4,(base+EF_P_PDPT*EF_PAGE)|3);
    ef_put64(pdpt,(base+EF_P_PD_RAM*EF_PAGE)|3);
    ef_put64(pdpt+8*((EF_APIC_VA>>30)&511),(base+EF_P_PD_APIC*EF_PAGE)|3);
    ef_put64(block+EF_P_PD_RAM*EF_PAGE+8*((base>>21)&511),base|0x83);
    ef_put64(block+EF_P_PD_APIC*EF_PAGE+8*((EF_APIC_VA>>21)&511),(EF_APIC_VA&~UINT64_C(0x1fffff))|0x83);
    ef_put64(gdt+EF_SEL_CODE,UINT64_C(0x00209b0000000000)); /* L, P, DPL 0, execute/read, accessed */
    ef_put64(gdt+EF_SEL_DATA,UINT64_C(0x00cf93000000ffff)); /* flat, P, DPL 0, read/write, accessed */
    for (unsigned vector=0;vector<256;++vector) {
        size_t use=fallback;
        for (size_t i=0;i<gate_count;++i)
            if (gates[i].vector!=EF_GATE_DEFAULT && (gates[i].vector&0xffu)==vector) use=i;
        const uint64_t handler=code+gates[use].offset;
        const uint64_t ist=(use!=fallback && (gates[use].vector&EF_GATE_IST1)) ? 1 : 0;
        ef_put64(idt+16*vector,(handler&0xffff)|((uint64_t)EF_SEL_CODE<<16)|(ist<<32)|(UINT64_C(0x8e)<<40)|
                               ((handler>>16&0xffff)<<48));
        ef_put64(idt+16*vector+8,handler>>32);
    }
    for (size_t i=0;i<blob_bytes;++i) block[EF_P_CODE*EF_PAGE+i]=blob[i];
    for (unsigned n=0;n<EF_TRAP_PAGES;++n) block[(EF_P_TRAP+n)*EF_PAGE]=0xc3;
    uint8_t *tss=block+EF_P_TSS*EF_PAGE;
    ef_put64(tss+EF_TSS_IST1,base+(uint64_t)(EF_P_TSS+1)*EF_PAGE);
    tss[0x66]=EF_TSS_BYTES; /* I/O bitmap base at the limit: no bitmap */

    cpu->cr0=UINT64_C(0x80000033); /* PG, NE, ET, MP, PE */
    cpu->cr3=base+EF_P_PML4*EF_PAGE;
    cpu->cr4=0x20;                 /* PAE */
    cpu->efer=0x500;               /* LME, LMA */
    cpu->rip=code;
    cpu->rsp=base+(uint64_t)(EF_P_STACK+1)*EF_PAGE;
    cpu->rflags=2;
    cpu->gdt_base=base+EF_P_GDT*EF_PAGE; cpu->gdt_limit=EF_SEL_DATA+7;
    cpu->idt_base=base+EF_P_IDT*EF_PAGE; cpu->idt_limit=EF_PAGE-1;
    cpu->rbx=EF_APIC_VA; cpu->rcx=mode;
    cpu->rsi=base+(uint64_t)EF_P_TRAP*EF_PAGE; cpu->rdi=EF_TRAP_PAGES;
    cpu->tr_base=base+(uint64_t)EF_P_TSS*EF_PAGE; cpu->tr_limit=EF_TSS_BYTES-1;
    return 1;
}

#if (defined(HV_EVENT_FIXTURE) || (defined(HV_TSC_PROBE) && HV_TSC_PROBE) || \
     (defined(HV_FEXIT_EVENTS) && HV_FEXIT_EVENTS) || (defined(HV_BREAKPOINTS) && HV_BREAKPOINTS) || \
     (defined(HV_RESET_FIXTURE) && HV_RESET_FIXTURE)) && defined(HV_STOCK_UEFI)
#include "hv_config.h"
/* ---- firmware glue: the cold stock VMCB starts in the fixture ---- */

/** event_guest.asm. EfStart..EfEnd is the blob (entry contract beside
 * EfStart); EfGates..EfGatesEnd its IDT gate table. Data for
 * event_fixture_cold only: the firmware never executes them. */
extern const UINT8 EfStart[], EfEnd[];
extern const EventFixtureGate EfGates[], EfGatesEnd[];
/** event_guest.asm, the interrupt-shadow blob of EF_MODE_STI and its gate
 * table (build.cmd ... event-fixture-sti). Loaded like the first blob, in
 * its place: same first page, tables, stack and trap pages. It copies six
 * stubs into the trap pages so that an instruction crosses from one page
 * into one never fetched from, three of them behind an STI, and stores
 * once to a read+execute page behind an STI. Behind an STI the nested page
 * fault is taken with the interrupt shadow set (VMCB 068h bit 0, AMD64 APM
 * Vol. 2 §15.21.5) and is still one for stock_lazy_exec_page or
 * stock_lazy_write_page (stock_lazy_long_profile). One of the three runs
 * with the xAPIC timer vector pending, which may then be taken only after
 * the crossing instruction: the shadow has to outlive the restart. Entry
 * contract, cases and serial lines are beside EfStiStart. EfStiStubs is
 * the six 21-byte stubs, EfStiStoreSite the store; data for the host
 * control only. */
extern const UINT8 EfStiStart[], EfStiEnd[], EfStiStubs[], EfStiStoreSite[];
extern const EventFixtureGate EfStiGates[], EfStiGatesEnd[];

/** Replace the reset state of the cold stock BSP by the fixture guest.
 * The tsc-probe, fexit-events, breakpoints and reset-fixture images start blobs
 * of their own (tsc_probe_guest.asm, fexit_guest.asm, breakpoint_guest.asm,
 * reset_guest.asm) the same way.
 *
 * Call once, after w01_reset_state, stock_cpu_controls and the cold flash
 * and NPT audit, before the first VMRUN; BSP stopped. `vmcb` is the
 * host-virtual VMCB of the vCPU that enters first; `arena` is the control
 * arena, whose page Code receives that vCPU's entry registers. The image goes
 * into the board's private DRAM at guest-physical EF_G_BASE through the DRAM
 * descriptor (q35_low_ram_span), never through a guest pointer.
 *
 * Changes only guest state: CR0/CR3/CR4/EFER (SVME kept, as VMRUN
 * requires), flat 64-bit CS and data segments, GDTR, IDTR, TR as a busy
 * 64-bit TSS at the fixture's TSS page (its selector is left alone and not
 * used: the processor reads the IST pointer through the hidden base,
 * §8.9.4), RIP, RSP, RFLAGS and the four entry registers.
 * Intercepts, permission maps, the nested table and LDTR stay as the cold
 * board set them; the trap
 * pages are therefore writable and not executable in the nested table,
 * like all cold DRAM. Logs one `HV:EVT:FIXTURE` line with HV_DBG_EVENT.
 * @return NULL, or the stop reason "EVENT FIXTURE LAYOUT" with the VMCB
 *         unchanged when the DRAM span or the blob is refused. */
static const char *event_fixture_cold(UINT8 *vmcb, StockArena *arena, const UINT8 *blob, UINTN blob_bytes,
                                      const EventFixtureGate *gates, UINTN gate_count, unsigned mode)
{
    UINT64 pa;
    EventFixtureCpu cpu;
    const UINT64 pages=event_fixture_pages(blob_bytes);
    if (!pages || !q35_low_ram_span(&stock_ram,EF_G_BASE,pages*EF_PAGE,&pa) ||
        !event_fixture_build((UINT8 *)(UINTN)pa,blob,blob_bytes,gates,gate_count,mode,&cpu))
        return "EVENT FIXTURE LAYOUT";
    FIELD(UINT64,Cr0)=cpu.cr0; FIELD(UINT64,Cr3)=cpu.cr3; FIELD(UINT64,Cr4)=cpu.cr4;
    FIELD(UINT64,GuestEfer)=cpu.efer|SVME;
    for (UINTN seg=Es;seg<=0x450;seg+=16) { /* ES, CS, SS, DS, FS, GS (APM Vol. 2 Table B-2) */
        FIELD(UINT16,seg)=seg==Cs ? EF_SEL_CODE : EF_SEL_DATA;
        FIELD(UINT16,seg+2)=seg==Cs ? 0x29b : 0xc93; /* L + P + code | G + D + P + data */
        FIELD(UINT32,seg+4)=0xffffffffu;
        FIELD(UINT64,seg+8)=0;
    }
    FIELD(UINT8,0x4cb)=0; /* CPL */
    FIELD(UINT32,0x464)=cpu.gdt_limit; FIELD(UINT64,0x468)=cpu.gdt_base;
    FIELD(UINT32,0x484)=cpu.idt_limit; FIELD(UINT64,0x488)=cpu.idt_base;
    FIELD(UINT16,0x492)=0x8b; /* TR (Table B-2, 490h): present, type Bh = busy 64-bit TSS */
    FIELD(UINT32,0x494)=cpu.tr_limit; FIELD(UINT64,0x498)=cpu.tr_base;
    FIELD(UINT64,Rip)=cpu.rip; FIELD(UINT64,Rsp)=cpu.rsp; FIELD(UINT64,Flags)=cpu.rflags;
    UINT64 *frame=w01_table(arena,Code);
    *stock_cpu_gpr(vmcb,frame,3)=cpu.rbx; *stock_cpu_gpr(vmcb,frame,1)=cpu.rcx;
    *stock_cpu_gpr(vmcb,frame,6)=cpu.rsi; *stock_cpu_gpr(vmcb,frame,7)=cpu.rdi;
#ifdef HV_EVENT_FIXTURE
    HV_LOG_EVENT(
        stock_uart("HV:EVT:FIXTURE:MODE="); stock_uart_hex(mode);
        stock_uart(":RIP="); stock_uart_hex(cpu.rip);
        stock_uart(":BYTES="); stock_uart_hex(blob_bytes);
        stock_uart(":TRAP="); stock_uart_hex(cpu.rsi); stock_uart("\r\n");
    );
#endif
    return NULL;
}
#endif
#endif
