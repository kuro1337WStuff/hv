/** @file The descriptor tables and page tables that the in-place hypervisor runs
 * on. They lie in its own block, because the operating system reuses the
 * firmware's after ExitBootServices.
 *
 * All of them are loaded before the first VMRUN. #VMEXIT brings back the host's
 * CR3, GDTR, IDTR and selectors as they were at VMRUN, may read the descriptors
 * again, and needs them "present and writable"; an exception there is a shutdown
 * (AMD APM vol. 2, 24593 Rev. 3.46, physical pp. 986 and 991).
 *
 * The page tables map the hypervisor's own memory, with several processors the
 * registers of the APIC too, and nothing else, one to one, in 4 KiB pages, for
 * the supervisor only. A wrong pointer then ends in a fault
 * with a name and not in a device or in the guest. No page is writable and
 * executable. This needs EFER.NXE = 1 before CR3 is loaded, and CR0.WP = 1. PCD,
 * PWT and PAT are clear, which selects PA0 of the PAT (p. 693); the caller checks
 * that PA0 is WB. The exception is a page mapped with IpMapUncached.
 *
 * Pure: builds in memory, loads nothing. NULL is success, everything else the
 * name of the refusal. Host test: lab/tests/ip_tables_test.c. */
#ifndef HV_IP_TABLES_H
#define HV_IP_TABLES_H
#include "stock_npt_plan.h" /* StockNptPool, STOCK_NPT_FRAME, STOCK_NPT_NX */
#include "ip_image.h"       /* IpMapWrite, IpMapExec */

/** Selectors. Data and code have the numbers of the start page of the other
 * processors (stock_smp_tramp.h), so that one gate fits both. */
enum { IpSelData = 0x10, IpSelCode = 0x18, IpSelTss = 0x20, IpGdtBytes = 0x30 };
/** Interrupt stacks, by their index in the TSS. An NMI, a double fault and a
 * machine check can meet a stack that is no longer good. */
enum { IpIstNmi = 1, IpIstDf = 2, IpIstMc = 3, IpIstCount = 3 };
enum { IpTssBytes = 0x68, IpIdtBytes = 256 * 16 };

/** Build the GDT: flat data, 64-bit code (L = 1, D = 0) and an available 64-bit
 * TSS (type 9), pp. 561-563. The accessed bits are set already.
 * @param gdt IpGdtBytes bytes. LTR marks the TSS busy in it, so it stays writable.
 * @param tss address of the TSS, as the hypervisor will see it. */
static inline void ip_gdt_build(uint64_t gdt[IpGdtBytes / 8], uint64_t tss)
{
    gdt[0] = gdt[1] = 0;
    gdt[IpSelData / 8] = UINT64_C(0x00cf93000000ffff);
    gdt[IpSelCode / 8] = UINT64_C(0x00af9b000000ffff);
    gdt[IpSelTss / 8] = (uint64_t)(IpTssBytes - 1) | (tss & 0xffffff) << 16 | UINT64_C(0x89) << 40 |
                        (tss >> 24 & 0xff) << 56;
    gdt[IpSelTss / 8 + 1] = tss >> 32;
}

/** Build the 64-bit TSS (pp. 841-842): the interrupt stacks from 24h on, and an
 * I/O map that begins behind the limit, which is none.
 * @param tss IpTssBytes bytes.
 * @param top the end of each interrupt stack, index 0 for IST 1; multiples of 16. */
static inline void ip_tss_build(uint8_t *tss, const uint64_t top[IpIstCount])
{
    volatile uint8_t *fill = tss; /* volatile: no memset call without a C runtime */
    for (unsigned i = 0; i < IpTssBytes; ++i) fill[i] = 0;
    for (unsigned i = 0; i < IpIstCount; ++i) ip_put64(tss + 0x24 + 8 * i, top[i]);
    tss[0x66] = IpTssBytes;
}

/** Write one interrupt gate (p. 566): present, DPL 0.
 * @param selector the code segment the handler runs in.
 * @param ist      0: the stack in use. */
static inline void ip_idt_gate(uint64_t idt[IpIdtBytes / 8], unsigned vector, uint64_t to, uint16_t selector,
                               unsigned ist)
{
    idt[2 * vector] = (to & 0xffff) | (uint64_t)selector << 16 | (uint64_t)ist << 32 | UINT64_C(0x8e) << 40 |
                      (to >> 16 & 0xffff) << 48;
    idt[2 * vector + 1] = to >> 32;
}

/** Build the IDT: a gate for each of the 256 vectors, so that no event is without a
 * handler.
 * @param idt   512 quadwords.
 * @param first address of the handler of vector 0, as the hypervisor will see it.
 * @param step  bytes from one handler to the next. */
static inline void ip_idt_build(uint64_t idt[IpIdtBytes / 8], uint64_t first, uint32_t step)
{
    for (unsigned v = 0; v < 256; ++v) {
        const unsigned ist = v == 2 ? IpIstNmi : v == 8 ? IpIstDf : v == 18 ? IpIstMc : 0;
        ip_idt_gate(idt, v, first + (uint64_t)step * v, IpSelCode, ist);
    }
}

/** Is everything the processor will be loaded with inside the hypervisor's own block?
 * A table outside is not mapped in its page tables, or is soon the operating system's;
 * either way the machine would stop without a name.
 * @param gdtr,idtr limit in bytes 0-1, base in 2-9, as LGDT and LIDT read them.
 * @param stack     the end of the stack.
 * @return NULL, "HOST GDT", "HOST IDT", "HOST CR3" or "HOST STACK". */
static inline const char *ip_host_gate(uint64_t block, uint64_t bytes, const uint8_t *gdtr, const uint8_t *idtr,
                                       uint64_t cr3, uint64_t stack)
{
    const uint64_t gdt = ip_le64(gdtr + 2) - block, idt = ip_le64(idtr + 2) - block;
    if (gdt >= bytes || ip_le16(gdtr) >= bytes - gdt) return "HOST GDT";
    if (idt >= bytes || ip_le16(idtr) >= bytes - idt) return "HOST IDT";
    if (cr3 - block >= bytes) return "HOST CR3";
    if (stack - block - 1 >= bytes) return "HOST STACK";
    return 0;
}

/** Map [at, at + bytes) to itself.
 * @param pool   zeroed pages of the hypervisor's own block; the first one taken is
 *               the root. After a refusal the tables are incomplete and must not
 *               be loaded.
 * @param root   address of the root page.
 * @param rights IpMapWrite or IpMapExec or neither, never both; or IpMapWrite with
 *               IpMapUncached: PCD and PWT are set, which selects PA3 of the PAT. That is UC
 *               after a reset (p. 693), and the caller checks that it still is. For the APIC,
 *               whose base "must point to an uncacheable memory region" (p. 1124).
 * @return NULL; "HOST MAP RANGE": empty, not whole pages, or not below 2^47, the end
 *         of the lower canonical half; "HOST MAP RIGHTS"; "HOST MAP TWICE": a page that
 *         is mapped already; "HOST MAP POOL": no page left. */
static inline const char *ip_host_map(StockNptPool *pool, uint64_t root, uint64_t at, uint64_t bytes, unsigned rights)
{
    if (!bytes || ((at | bytes) & 0xfff) || at >> 47 || bytes > (UINT64_C(1) << 47) - at) return "HOST MAP RANGE";
    if (rights > IpMapExec && rights != (IpMapWrite | IpMapUncached)) return "HOST MAP RIGHTS";
    for (const uint64_t end = at + bytes; at < end; at += 0x1000) {
        UINT64 *table = stock_npt_pool_at(pool, root);
        for (unsigned shift = 39; table && shift > 12; shift -= 9) {
            UINT64 *slot = &table[at >> shift & 511], next;
            if (!*slot) {
                if (!stock_npt_pool_take(pool, &next)) return "HOST MAP POOL";
                *slot = next | 0x23; /* present, writable, accessed: the leaf decides */
            }
            table = stock_npt_pool_at(pool, *slot & STOCK_NPT_FRAME);
        }
        if (!table) return "HOST MAP POOL";
        UINT64 *leaf = &table[at >> 12 & 511];
        if (*leaf) return "HOST MAP TWICE";
        *leaf = at | 0x21 | (rights & IpMapWrite ? 0x42 : 0) | (rights & IpMapUncached ? 0x18 : 0) |
                (rights & IpMapExec ? 0 : STOCK_NPT_NX);
    }
    return 0;
}

/** The leaf of a page, mapped or not.
 * @return NULL: there is no table for it, as no page near it was ever mapped. */
static inline volatile UINT64 *ip_host_leaf(StockNptPool *pool, uint64_t root, uint64_t at)
{
    UINT64 *table = at >> 47 ? 0 : stock_npt_pool_at(pool, root);
    for (unsigned shift = 39; table && shift > 12; shift -= 9)
        table = table[at >> shift & 511] ? stock_npt_pool_at(pool, table[at >> shift & 511] & STOCK_NPT_FRAME) : 0;
    return table ? &table[at >> 12 & 511] : 0;
}
/** Take a page out of the map again. The caller executes INVLPG for it.
 * @return 1; 0 if it was not mapped. */
static inline int ip_host_unmap(StockNptPool *pool, uint64_t root, uint64_t at)
{
    volatile UINT64 *leaf = ip_host_leaf(pool, root, at);
    if (!leaf || !*leaf) return 0;
    *leaf = 0;
    return 1;
}
/** A leaf that lets the hypervisor read one frame that is not its own, somewhere else than one to
 * one: present, accessed, read-only, no execution, PA0 of the PAT. The caller has made sure that
 * the frame is WB memory, writes 0 behind the last read and executes INVLPG then: an entry that is
 * not present is in no TLB (p. 618), so none is needed before. */
static inline UINT64 ip_host_peek(uint64_t frame) { return frame | 0x21 | STOCK_NPT_NX; }
#endif
