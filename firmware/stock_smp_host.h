/** @file Host-side checks the BSP makes before it starts application
 * processors: are the pages an AP will touch identity mapped with the
 * needed rights in the page tables every processor will share, and the
 * encodings of the interprocessor messages it sends.
 *
 * AMD APM vol. 2 §5.3 (long-mode page translation), §5.6 (page protection:
 * R/W with CR0.WP, NX with EFER.NXE, SMEP/SMAP), §16.5 (ICR), §16.11 /
 * Table 16-6 (x2APIC: ICR is MSR 830h, destination in bits 63:32).
 * "Host" is the hypervisor's own address space (L1 in the code's naming);
 * virtual = physical is required because the firmware-built tables in CR3
 * are reused unchanged. Pure: tables are read through a callback.
 */
#ifndef HV_STOCK_SMP_HOST_H
#define HV_STOCK_SMP_HOST_H
#include <stdint.h>

enum { StockHostRead = 0, StockHostWrite = 1, StockHostExec = 2 };

/** Exclusive upper bound for the physical address of a paging-structure
 * page the walk may read: the lower of the range the caller's `read` can
 * dereference (`identity_limit`) and MAXPHYADDR (CPUID Fn8000_0008_EAX
 * [7:0]). An entry that names a table above MAXPHYADDR is not a usable
 * mapping on the processor either: the 52-bit base-address field is "an
 * architectural limit. A given implementation may support fewer bits"
 * (APM vol. 2 §5.4.1), and a reserved bit set in a translation-table entry
 * gives a reserved-bit page fault when the entry is used (definition of
 * MBZ, vol. 2 preface). */
static inline uint64_t stock_smp_host_table_limit(uint32_t phys_bits, uint64_t identity_limit)
{
    const uint64_t phys = phys_bits < 64 ? UINT64_C(1) << phys_bits : ~UINT64_C(0);
    return phys < identity_limit ? phys : identity_limit;
}

/** Is linear address `va` mapped to physical `va` for supervisor access?
 * @param read  entry `index` of the table page at physical `table_pa`.
 *   Called only for a page that lies wholly below `table_limit`: the
 *   firmware caller reads the page through its own identity mapping, so an
 *   address outside that range would fault instead of answering.
 * @param cr3,cr4,efer  the values every processor will run with.
 * @param table_limit  see stock_smp_host_table_limit. CR3 or an entry that
 *   names a table page at or above it refuses without a read. Inside the
 *   limit the walk still assumes the table page itself is identity mapped
 *   (UEFI 2.11 §2.3.4 maps the memory of the firmware memory map 1:1); that
 *   is not proven here.
 * @param need  StockHostRead, or StockHostWrite and/or StockHostExec.
 * @return 1 only if every level is present, the leaf frame equals `va`,
 *   R/W is set on the whole path for a write (CR0.WP is assumed set), no NX
 *   on the path for a fetch when EFER.NXE, and the page is not a user page
 *   where SMEP (fetch) or SMAP (data) would fault. Four-level only: CR4.LA57
 *   refuses. 1 GiB and 2 MiB leaves are followed by size.
 */
static inline int stock_smp_host_identity(uint64_t (*read)(void *ctx, uint64_t table_pa, unsigned index),
                                          void *ctx, uint64_t cr3, uint64_t cr4, uint64_t efer,
                                          uint64_t table_limit, uint64_t va, unsigned need)
{
    const uint64_t frame = UINT64_C(0x000ffffffffff000);
    uint64_t table = cr3 & frame;
    int user = 1, nx = 0;
    if ((cr4 & (1u << 12)) || (va >> 47)) return 0;
    for (unsigned shift = 39;; shift -= 9) {
        if (table_limit < 0x1000 || table > table_limit - 0x1000) return 0;
        uint64_t e = read(ctx, table, (unsigned)(va >> shift) & 511u);
        if (!(e & 1u)) return 0;
        if ((need & StockHostWrite) && !(e & 2u)) return 0;
        user = user && (e & 4u);
        nx = nx || (e >> 63);
        if (shift == 12 || (e & 0x80u)) {
            const uint64_t low = (UINT64_C(1) << shift) - 1;
            if (shift == 39 && (e & 0x80u)) return 0;
            if (((e & frame & ~low) | (va & low)) != va) return 0;
            if ((need & StockHostExec) && ((nx && (efer & 0x800u)) || (user && (cr4 & (1u << 20))))) return 0;
            if (user && (cr4 & (1u << 21))) return 0;
            return 1;
        }
        table = e & frame;
    }
}

/** stock_smp_host_identity for every 4 KiB page of [base, base + bytes).
 * An empty or wrapping range is refused. */
static inline int stock_smp_host_range(uint64_t (*read)(void *ctx, uint64_t table_pa, unsigned index),
                                       void *ctx, uint64_t cr3, uint64_t cr4, uint64_t efer,
                                       uint64_t table_limit, uint64_t base, uint64_t bytes, unsigned need)
{
    if (!bytes || base + bytes < base) return 0;
    for (uint64_t va = base & ~UINT64_C(0xfff); va < base + bytes; va += 0x1000)
        if (!stock_smp_host_identity(read, ctx, cr3, cr4, efer, table_limit, va, need)) return 0;
    return 1;
}

/** ICR-low values the BSP sends (edge, physical destination, no shorthand;
 * all valid combinations of APM vol. 2 Table 16-4). */
#define STOCK_SMP_ICR_INIT UINT32_C(0x00004500)             /* INIT, assert */
#define STOCK_SMP_ICR_SIPI(vector) (UINT32_C(0x00004600) | ((vector) & 0xffu))
/** IA32_APIC_BASE (MSR 1Bh): bit 11 enable, bit 10 x2APIC mode, 51:12 base. */
#define STOCK_SMP_APIC_BASE_MSR UINT32_C(0x1b)
#define STOCK_SMP_X2APIC_ICR_MSR UINT32_C(0x830)
#define STOCK_SMP_X2APIC_ID_MSR UINT32_C(0x802)

/** x2APIC ICR MSR value for an xAPIC-style ICR-low and destination id. */
static inline uint64_t stock_smp_x2apic_icr(uint32_t icr_low, uint32_t dest)
{
    return (uint64_t)dest << 32 | icr_low;
}
#endif
