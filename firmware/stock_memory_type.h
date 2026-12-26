/** @file Are the pages the processor uses for VMRUN in writeback memory?
 *
 * AMD APM vol. 2 (24593 Rev. 3.46): the VMCB "should be mapped as writeback
 * (WB) memory" (15.5.1, physical p. 985), the IOPM and the MSRPM "should
 * reside in memory that is mapped as writeback" (15.10.1 and 15.11, physical
 * pp. 1001 and 1002). The manual does not say what happens otherwise, so the
 * board refuses to start. The host save area, the page of the host's VMSAVE
 * state and the nested tables are held to the same rule by the board.
 *
 * A page is WB only if its MTRR type and its PAT type both are (7.8.5, Table
 * 7-11, physical pp. 694 and 695). The PAT type is the PA field that PAT, PCD
 * and PWT of the leaf select in L1's own page tables (7.8.2, physical p. 692;
 * the PAT bit is bit 7 of a PTE and bit 12 of a 2 MiB or 1 GiB leaf, physical
 * pp. 613 and 617). The processor reaches a nested table through N_CR3 and
 * nested entries, not through L1's tables; the board leaves PCD and PWT clear
 * there, which selects PA0 (physical pp. 694 and 1039).
 *
 * Not checked: CR0.CD; a large leaf of L1 that spans MTRR types, for which the
 * type is undefined (7.7.4, physical p. 690): each page is judged by its own
 * frame; the protected SMM ranges ASeg and TSeg (10.2.5, physical pp. 796 and
 * 797); and TOP_MEM and the IORRs, which can direct accesses to memory-mapped
 * I/O (7.9.4, physical p. 700; 7.9.2, physical pp. 698 and 700).
 *
 * The first part is pure (host-testable); the second, with HV_STOCK_UEFI,
 * reads the executing processor's registers. Nothing is ever written. */
#ifndef HV_STOCK_MEMORY_TYPE_H
#define HV_STOCK_MEMORY_TYPE_H
#include "stock_npt_plan.h"
#include "stock_smp_host.h"

/** Pages to judge. `walked`: nested tables, which need PA0 = WB as well. */
typedef struct { const char *name; UINT64 pa; UINT32 pages; UINT8 walked; } StockMemorySpan;

/** The first page that is not WB. The types are encodings of Tables 7-6 and
 * 7-9; `mtrr` FFh: overlap of undefined type (StockMtrrMixed); `pat` FFh: L1
 * does not map the page to itself. */
typedef struct { const char *name; UINT64 pa; UINT8 mtrr, pat; } StockMemoryRefusal;

/** One processor's view of memory. `read` returns entry `index` of the
 * paging-structure page at `table_pa`, as in stock_smp_host_identity(). */
typedef struct {
    uint64_t (*read)(void *ctx, uint64_t table_pa, unsigned index);
    void *ctx;
    const StockMtrr *mtrr;
    UINT64 pat, cr3, cr4, table_limit;
} StockMemoryView;

/** PA field (0..7) that L1's four-level tables select for the identity-mapped
 * page at `pa`, or -1 if it is not mapped to itself. */
static inline int stock_memory_pat_index(const StockMemoryView *v, UINT64 pa)
{
    UINT64 table=v->cr3&STOCK_NPT_FRAME;
    if ((v->cr4&(1u<<12)) || pa>>47) return -1;
    for (unsigned shift=39;;shift-=9) {
        if (v->table_limit<0x1000 || table>v->table_limit-0x1000) return -1;
        const UINT64 e=v->read(v->ctx,table,(unsigned)(pa>>shift)&511u);
        if (!(e&1)) return -1;
        if (shift==12 || (e&0x80)) {
            const UINT64 low=(1ull<<shift)-1;
            if (shift==39 || (e&STOCK_NPT_FRAME&~low)!=(pa&~low)) return -1;
            return (int)(((e>>3)&3)|(((e>>(shift==12 ? 7 : 12))&1)<<2));
        }
        table=e&STOCK_NPT_FRAME;
    }
}

#if HV_IP_IOMMU || HV_IP_LOOK /* even an unused inline function here changes the bytes of the other images */
/** May a program at CPL 0 write to the page at `pa`, which L1 has to map to itself, with CR0.WP = 1? Then R/W, bit 1,
 * has to be set in every entry of the walk (5.6.2 and 5.6.4, physical p. 627). */
static inline int stock_memory_writable(const StockMemoryView *v, UINT64 pa)
{
    UINT64 table=v->cr3&STOCK_NPT_FRAME;
    if (stock_memory_pat_index(v,pa)<0) return 0; /* every table below was read there */
    for (unsigned shift=39;;shift-=9) {
        const UINT64 e=v->read(v->ctx,table,(unsigned)(pa>>shift)&511u);
        if (!(e&2)) return 0;
        if (shift==12 || (e&0x80)) return 1;
        table=e&STOCK_NPT_FRAME;
    }
}
#endif

/** Judge every page of the spans, in order.
 * @return 1 if all are WB; 0 with the first other page in *bad. */
static inline int stock_memory_wb(const StockMemoryView *v, const StockMemorySpan *span, unsigned spans,
                                  StockMemoryRefusal *bad)
{
    for (unsigned s=0;s<spans;++s) for (UINT32 n=0;n<span[s].pages;++n) {
        const UINT64 pa=span[s].pa+(UINT64)n*0x1000;
        const UINT8 mtrr=stock_mtrr_type(v->mtrr,pa);
        const int index=stock_memory_pat_index(v,pa);
        UINT8 pat=index<0 ? (UINT8)0xff : (UINT8)(v->pat>>(8*index));
        if (pat==StockMtrrWb && span[s].walked) pat=(UINT8)v->pat;
        /* Bits 2:0 are the type; 4:3 of a fixed range are RdMem and WrMem (physical p. 682). */
        if ((mtrr&7)==StockMtrrWb && pat==StockMtrrWb) continue;
        bad->name=span[s].name; bad->pa=pa; bad->mtrr=mtrr; bad->pat=pat;
        return 0;
    }
    return 1;
}

#ifdef HV_STOCK_UEFI
#include "hv_config.h"
#include "w01_memory.h"
/* L1 reads a paging-structure page through its own identity mapping. A host
 * test replaces the read. */
#ifndef STOCK_HOST_TABLE_READ
#define STOCK_HOST_TABLE_READ(table_pa,index) (((const volatile UINT64 *)(UINTN)(table_pa))[index])
#endif
static uint64_t stock_memory_table_read(void *ctx, uint64_t table_pa, unsigned index)
{
    (void)ctx;
    return STOCK_HOST_TABLE_READ(table_pa,index);
}

/** stock_memory_wb() with the executing processor's PAT, CR3 and CR4.
 * @param mtrr  this processor's MTRR state (stock_npt_read_mtrr). */
static int stock_memory_here(const StockMtrr *mtrr, const StockMemorySpan *span, unsigned spans, StockMemoryRefusal *bad)
{
    const StockMemoryView v={stock_memory_table_read,NULL,mtrr,__readmsr(0x277),__readcr3(),__readcr4(),
                             stock_smp_host_table_limit(mtrr->phys_bits,1ull<<47)}; /* the identity map's lower half */
    return stock_memory_wb(&v,span,spans,bad);
}

/** The pages of the control arena: vCPU 0's VMCB, the first processor's save
 * pages, and the maps and nested tables of every vCPU. The last span also
 * covers the private pages between the tables. */
static int stock_memory_arena(const StockMtrr *mtrr, StockArena *arena, StockMemoryRefusal *bad)
{
    const UINT64 at=(UINTN)arena;
    const StockMemorySpan span[]={
        {"VMCB",at+Vmcb*W01Page,1,0},{"HOST SAVE",at+HostSave*W01Page,1,0},{"HOST VMSAVE",at+W01ExtHost*W01Page,1,0},
        {"IOPM",at+Iopm*W01Page,3,0},{"MSRPM",at+Msrpm*W01Page,2,0},{"NESTED TABLES",at+Pml4*W01Page,1,1},
        {"NESTED TABLES",at+W01Pdpt*W01Page,1,1},{"NESTED TABLES",at+W01PdRam*W01Page,W01Flash-W01PdRam,1}};
    return stock_memory_here(mtrr,span,sizeof(span)/sizeof(span[0]),bad);
}

/** The refusal line, in every image. `cpu` is the processor's slot. */
static void stock_memory_print(UINTN cpu, const StockMemoryRefusal *bad)
{
    stock_uart("HV:MEMTYPE:REFUSED:CPU="); stock_uart_hex(cpu);
    stock_uart(":"); stock_uart(bad->name);
    stock_uart(":PA="); stock_uart_hex(bad->pa);
    stock_uart(":MTRR="); stock_uart_hex(bad->mtrr);
    stock_uart(":PAT="); stock_uart_hex(bad->pat);
    stock_uart("\r\n");
}

/** The first processor's check, before its first VMRUN and after
 * stock_npt_bind() has read its MTRRs.
 * @return NULL, or the stop name behind the line of stock_memory_print(). */
static const char *stock_memory_first(StockArena *arena)
{
    StockMemoryRefusal bad;
    if (!stock_memory_arena(&stock_npt_mtrr,arena,&bad)) { stock_memory_print(0,&bad); return "CONTROL MEMORY TYPE"; }
    HV_LOG_BOOT(
    stock_uart("HV:MEMTYPE:WB:PAT="); stock_uart_hex(__readmsr(0x277));
    stock_uart(":DEF="); stock_uart_hex(stock_npt_mtrr.default_type);
    stock_uart(":TOM2="); stock_uart_hex(stock_npt_mtrr.tom2);
    for (UINT32 i=0;i<stock_npt_mtrr.count;++i) if (stock_npt_mtrr.mask[i]&0x800) {
        stock_uart(":BASE="); stock_uart_hex(stock_npt_mtrr.base[i]);
        stock_uart(":MASK="); stock_uart_hex(stock_npt_mtrr.mask[i]);
    }
    stock_uart("\r\n");
    );
    return NULL;
}
#endif
#endif
