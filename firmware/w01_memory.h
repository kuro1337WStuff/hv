#ifndef HV_W01_MEMORY_H
#define HV_W01_MEMORY_H

#ifdef HV_STOCK_DRAM
#include "q35_low_ram.h"
#endif
#ifdef HV_STOCK_UEFI
#if !defined(HV_STOCK_DRAM) || defined(HV_W01)
#error Stock PEI page transitions are separate from the W01 diagnostic
#endif
#include "hv_config.h"
#include "hv_sha256.h"
#include "stock_pei_ports.h"
#include "stock_npt_plan.h"
#include "stock_npt_invalidate.h"
#include "stock_dxe_registry.h"
#endif

#define W01_FLASH_GPA 0xffc00000u
#define W01_CODE_GPA  0xffc84000u
#define W01_RESET_GPA 0xfffffff0u
/* The last SEC .text page contains only data. The reset page is separate. */
#define STOCK_SEC_XIP_START 0xfffcc000u
#define STOCK_SEC_XIP_END   0xfffd6000u
#define W01_NX (1ull<<63)
/* edk2-stable202611 OvmfPkg/Include/Fdf/{OvmfPkgDefines,MemFd}.fdf.inc:
 * 0x800000-0x806000 early page tables, 0x80b000 work area, 0x814000-
 * 0x820000 SEC/PEI temporary RAM. No identity mapping to these host frames. */
enum { W01Page=4096, W01RamGpa=0x800000, W01RamPages=0x20,
       W01PeiFvGpa=0x830000, W01PeiFvBytes=0xd0000,
       W01VarsBytes=0x84000, W01CodeBytes=0x37c000,
       W01HostGdt=Pml4+1, W01ExtHost, W01Pdpt, /* use spare fixed-layout pages */
#ifdef HV_STOCK_DRAM
       W01PdRam=Pages, W01PtRam=W01PdRam+2, W01PdFlash, W01PtFlash,
#ifdef HV_STOCK_UEFI
       W01ExecPt=W01PtFlash+2, W01ExecBits,
       StockHostX=W01ExecBits+1, StockGuestX, StockShadowPt, StockShadowInfo=StockShadowPt+2,
       StockPePt=StockShadowInfo+1, StockPeInfo=StockPePt+1, StockDxePt=StockPeInfo+1, StockDxeInfo=StockDxePt+1, StockDxe2Pt=StockDxeInfo+1, StockDxe2Info=StockDxe2Pt+1, StockDxe3Pt=StockDxe2Info+1, StockDxe3Info=StockDxe3Pt+1, StockDxePool=StockDxe3Info+1, StockDxePoolPages=1024, W01Flash=StockDxePool+StockDxePoolPages,
#else
       W01Flash=W01PtFlash+2,
#endif
#else
       W01PdRam=Pages, W01PtRam, W01PdFlash, W01PtFlash,
       W01Ram=W01PtFlash+2, W01Flash=W01Ram+W01RamPages,
#endif
       StandaloneGuestPages=W01Flash+(W01VarsBytes+W01CodeBytes)/W01Page };
_Static_assert(W01CodeBytes+W01VarsBytes==0x400000 && EFI_PAGE_SIZE==W01Page,
               "split flash geometry");
/** Is `va` canonical for 48-bit linear addresses (bits 63:47 all equal)?
 * APM vol. 2 §5.3.1, p. 604. The board offers no five-level paging (a
 * guest CR4 with LA57 is refused). Pure. */
static BOOLEAN stock_canonical48(UINT64 va)
{
    return va>>47==0 || va>>47==0x1ffffu;
}

/** The control arena: the StandaloneGuestPages 4 KiB pages of the L1
 * reservation that hold the tables, maps and images numbered by fixed_vmcb.h
 * and the enumeration above. A pointer to it is its page-aligned base and
 * comes from the reservation's allocation. The type is never defined, so the
 * arena cannot be indexed, and passing it where a UINT8 * is expected (a
 * VMCB), or a UINT8 * where it is expected, is refused by cl /W4 /WX (C4133).
 * Its pages are reached through w01_page() and w01_table(). That the first
 * vCPU's VMCB is the first page (Vmcb) is a fact of the cold path, which puts
 * it there (w01_reset_state, stock_vcpu_cold_first); no other function handed
 * an arena may use it to reach a VMCB. */
typedef struct StockArena StockArena;
static UINT8 *w01_page(StockArena *base, UINTN n) { return (UINT8 *)base+n*W01Page; }

static UINT64 *w01_table(StockArena *base, UINTN n) { return (UINT64 *)w01_page(base,n); }

/** The guest RAM of the W01 diagnostic, whose first pages hold the guest's
 * own page tables: guest memory, not the arena, so it is handed out as table
 * entries (512 per page). */
static UINT64 *w01_scratch(StockArena *base)
{
#ifdef HV_STOCK_DRAM
    (void)base;
    return (UINT64 *)(UINTN)(stock_ram.backing_pa + W01RamGpa);
#else
    return w01_table(base,W01Ram);
#endif
}
static void w01_link(StockArena *base, UINTN parent, UINTN i, UINTN child)
{
    w01_table(base,parent)[i]=(UINTN)w01_page(base,child)|7;
}
#ifdef HV_STOCK_UEFI
/* A host test replaces the two privileged reads. */
#ifndef STOCK_NPT_RDMSR
#define STOCK_NPT_RDMSR(index) __readmsr(index)
#define STOCK_NPT_CPUID(regs,leaf) __cpuid(regs,leaf)
#endif

/** NPT policy state of the single stock guest, bound by stock_npt_bind on
 * the cold BSP and constant until the next cold map. */
static StockMtrr stock_npt_mtrr;        /**< host MTRRs as read at the cold map */
static StockTlbCaps stock_npt_tlb;      /**< zero before the bind: flush command 01h */
static StockNptExtent stock_npt_extents[8];
static StockNptRange stock_npt_private_frames[1], stock_npt_devices[1];
static StockNptView stock_npt_view;
static BOOLEAN stock_npt_view_ready;
static UINT64 stock_dxe_next_pool;

/** Copy this processor's MTRR state (AMD64 APM Vol. 2 §7.7.2-7.7.3: MTRRcap
 * 0FEh, MTRRdefType 2FFh, MTRRphysBase/Mask 200h.., fixed 250h, 258h, 259h,
 * 268h-26Fh; §7.9.4 TOP_MEM2 C001_001Dh; PPR 57896 SYS_CFG C001_0010h bits
 * 21 and 22). Host CPL 0; reads only. FALSE when CPUID Fn0000_0001_EDX[12]
 * reports no MTRRs or more variable ranges exist than the model holds:
 * memory types are then unknown and no map may be built from them.
 * SYS_CFG and TOP_MEM2 exist on every AMD64 processor, and SVM (checked by
 * the caller's host admission) exists only there. */
static BOOLEAN stock_npt_read_mtrr(StockMtrr *m)
{
    int r[4];
    volatile UINT8 *bytes=(volatile UINT8 *)m;
    for (UINTN i=0;i<sizeof(*m);++i) bytes[i]=0;
    STOCK_NPT_CPUID(r,1);
    if (!((UINT32)r[3]&(1u<<12))) return FALSE;
    STOCK_NPT_CPUID(r,(int)0x80000008u);
    m->phys_bits=(UINT8)r[0];
    const UINT64 cap=STOCK_NPT_RDMSR(0xfe), def=STOCK_NPT_RDMSR(0x2ff);
    m->count=(UINT32)(cap&0xff);
    if (m->count>STOCK_MTRR_MAX_VARIABLE) return FALSE;
    m->enabled=(def>>11)&1;
    m->fixed_enabled=((def>>10)&1) && ((cap>>8)&1);
    m->default_type=(UINT8)def;
    for (UINT32 i=0;i<m->count;++i) {
        m->base[i]=STOCK_NPT_RDMSR(0x200+2*i);
        m->mask[i]=STOCK_NPT_RDMSR(0x201+2*i);
    }
    if (cap&0x100) {
        m->fixed[0]=STOCK_NPT_RDMSR(0x250);
        m->fixed[1]=STOCK_NPT_RDMSR(0x258);
        m->fixed[2]=STOCK_NPT_RDMSR(0x259);
        for (UINT32 i=0;i<8;++i) m->fixed[3+i]=STOCK_NPT_RDMSR(0x268+i);
    }
    const UINT64 syscfg=STOCK_NPT_RDMSR(0xc0010010u);
    if (((syscfg>>21)&1) && ((syscfg>>22)&1))
        m->tom2=STOCK_NPT_RDMSR(0xc001001du)&0x000fffffff800000ull;
    return TRUE;
}

/** Bind the ownership view of the stock guest: three DRAM extents on the
 * private 2 GiB backing (the legacy hole is mapped on first touch), five
 * flash extents on the staged flash frames, the device aperture between
 * DRAM and flash, and the control arena below the flash frames as the
 * hypervisor's private frames. Reads CPUID Fn8000_000A (NASID, FlushByAsid),
 * Fn8000_0001_EDX[26] (Page1GB) and the MTRRs of this processor.
 * @param base host-virtual = system-physical address of the control arena.
 * Leaf size is capped at 2 MiB: the execute/write owners split one 2 MiB
 * block at a time, and stock_mmio_exit.h and stock_shadow_seal.h follow the
 * per-gigabyte directory link. A 1 GiB leaf is therefore never granted to
 * this guest, whatever Page1GB says.
 * @return FALSE (view closed; nothing may be mapped) when the MTRRs cannot
 *         be read or the view is inconsistent. Side effect: forgets the
 *         window tables of an earlier cold map, whose pages the caller
 *         has zeroed. */
static BOOLEAN stock_npt_bind(StockArena *base)
{
    int r[4];
    const UINT64 ram=stock_ram.backing_pa, flash=(UINTN)w01_page(base,W01Flash);
    stock_npt_view_ready=FALSE;
    stock_dxe_window_count=0; stock_dxe_next_pool=0;
    STOCK_NPT_CPUID(r,(int)0x8000000au);
    stock_npt_tlb=stock_tlb_caps((UINT32)r[1],(UINT32)r[3]);
    STOCK_NPT_CPUID(r,(int)0x80000001u);
    const BOOLEAN page1g=((UINT32)r[3]>>26)&1;
    if (!stock_npt_read_mtrr(&stock_npt_mtrr)) return FALSE;
    const UINT32 reset=W01_RESET_GPA&~0xfffu;
    const struct { UINT64 gpa, end, hpa; UINT8 write, exec, lazy, rom; } layout[8]={
        {0,Q35_PC_HOLE_START,ram,1,1,0,0},
        {Q35_PC_HOLE_START,Q35_PC_HOLE_END,ram+Q35_PC_HOLE_START,1,1,1,0},
        {Q35_PC_HOLE_END,Q35_LOW_DRAM_BYTES,ram+Q35_PC_HOLE_END,1,1,0,0},
        {W01_FLASH_GPA,W01_CODE_GPA,flash,1,0,0,0},
        {W01_CODE_GPA,STOCK_SEC_XIP_START,flash+(W01_CODE_GPA-W01_FLASH_GPA),0,0,0,1},
        {STOCK_SEC_XIP_START,STOCK_SEC_XIP_END,flash+(STOCK_SEC_XIP_START-W01_FLASH_GPA),0,1,0,1},
        {STOCK_SEC_XIP_END,reset,flash+(STOCK_SEC_XIP_END-W01_FLASH_GPA),0,0,0,1},
        {reset,0x100000000ull,flash+(reset-W01_FLASH_GPA),0,1,0,1}};
    for (unsigned i=0;i<8;++i) {
        StockNptExtent *e=&stock_npt_extents[i];
        e->gpa=layout[i].gpa; e->bytes=layout[i].end-layout[i].gpa; e->hpa=layout[i].hpa;
        e->write=layout[i].write; e->exec=layout[i].exec; e->lazy=layout[i].lazy; e->rom=layout[i].rom;
    }
    stock_npt_private_frames[0].start=(UINTN)base;
    stock_npt_private_frames[0].bytes=(UINT64)W01Flash*W01Page;
    stock_npt_devices[0].start=Q35_LOW_DRAM_BYTES;
    stock_npt_devices[0].bytes=W01_FLASH_GPA-Q35_LOW_DRAM_BYTES;
    stock_npt_view.extent=stock_npt_extents; stock_npt_view.extents=8;
    stock_npt_view.priv=stock_npt_private_frames; stock_npt_view.privates=1;
    stock_npt_view.device=stock_npt_devices; stock_npt_view.devices=1;
    stock_npt_view.mtrr=&stock_npt_mtrr;
    stock_npt_view.page1g=page1g; stock_npt_view.max_shift=21;
    stock_npt_view_ready=ram && stock_npt_view_ok(&stock_npt_view);
    return stock_npt_view_ready;
}

/** Request the flush that must follow an edit of this guest's nested
 * table: TLB_CONTROL 03h where FlushByAsid is reported, else 01h (AMD64
 * APM Vol. 2 §15.16, Table 15-9). Takes effect at the next VMRUN; the run
 * loop clears the field after that entry. */
static void stock_npt_flush(UINT8 *vmcb)
{
    stock_tlb_request(vmcb,&stock_npt_tlb);
}

/** Table page that holds the 4 KiB leaves of one 2 MiB DRAM block, by
 * registry lookup; with `create`, allocate it from the private pool (three
 * blocks keep their historical fixed pages). Returns the control-arena page
 * index, 0 on refusal: not a DRAM block above the first, pool or registry
 * full. Does not link the table into the directory. */
static UINT64 stock_dxe_window_get(StockArena *arena, UINT64 window, BOOLEAN create, UINT64 **pt_out)
{
    if (!arena || !stock_dxe_window_ok(window)) return 0;
    UINT64 ti=stock_dxe_window_find(window);
    if (!ti && create) {
        if (window==0x7f400000ull) ti=StockDxePt;
        else if (window==0x7f600000ull) ti=StockDxe2Pt;
        else if (window==0x7fe00000ull) ti=StockDxe3Pt;
        else {
            if (stock_dxe_next_pool>=StockDxePoolPages) return 0;
            ti=StockDxePool+stock_dxe_next_pool++;
            volatile UINT64 *page=(volatile UINT64 *)w01_page(arena,ti);
            for (UINTN i=0;i<512;++i) page[i]=0;
        }
        if (!stock_dxe_window_add(window,ti)) return 0;
    }
    if (pt_out) *pt_out=ti?w01_table(arena,ti):NULL;
    return ti;
}
/* The one serial line of w01_memory(). A refused plan is followed by the
 * cold audit's stop, so its line is printed in every build; the accepted
 * plan is a boot receipt. */
#if HV_DBG_BOOT
#define W01_PLAN_LINE_DUE(refused) 1
#define W01_PLAN_LINE_PREFIX(refused) ((refused)?"HV:NPT:REFUSED:L2M=":"HV:NPT:PLAN:L2M=")
#else
#define W01_PLAN_LINE_DUE(refused) (refused)
#define W01_PLAN_LINE_PREFIX(refused) "HV:NPT:REFUSED:L2M="
#endif
#endif

/** Build the cold nested table of the guest in the zeroed control arena.
 * Stock UEFI profile: every DRAM leaf comes from the bound view
 * (stock_npt_plan.h). A 2 MiB block gets a 2 MiB leaf only if its host
 * frames have one MTRR type (APM Vol. 2 §7.7.4); otherwise it is split
 * into 4 KiB leaves in a pool table. If the view cannot be bound or a table
 * is missing, DRAM is left unmapped or incomplete, which the cold audit
 * (stock_npt_owned) refuses before any entry. One serial line reports the
 * plan: `HV:NPT:PLAN` (HV_DBG_BOOT), or `HV:NPT:REFUSED` in every build.
 * No guest runs; the caller requests the first-entry flush. */
static void w01_memory(StockArena *base)
{
    /* This root covers only L2-private RAM and flash. No L1 control frames,
     * low ROM aliases, or peripheral passthrough. All data leaves are NX. */
    w01_link(base,Pml4,0,W01Pdpt);
#ifdef HV_STOCK_DRAM
    /* AMD APM Vol. 2, ch. 5 (long-mode PDE.PS) and §15.25 (nested paging).
     * The admitted DRAM subspan is 2 MiB aligned. Split the first PDE into
     * 4 KiB leaves for the absent legacy hole; all other PDEs map DRAM.
     * The control arena is zeroed and this root is not yet live. */
    _Static_assert(Q35_LOW_DRAM_BYTES == (UINT64_C(2)<<30) &&
                   Q35_PC_HOLE_END <= (1u<<21) &&
                   !(Q35_PC_HOLE_START % W01Page) && !(Q35_PC_HOLE_END % W01Page),
                   "two directories with a page-aligned hole in the first PDE");
#ifdef HV_STOCK_UEFI
    const BOOLEAN planned=stock_npt_bind(base);
    UINT64 large=0, small=0, refused=!planned;
    for (UINTN i=0; planned && i<512; ++i) {
        UINT64 leaf;
        if (stock_npt_cold_entry(&stock_npt_view,i*W01Page,12,&leaf)) {
            w01_table(base,W01PtRam)[i]=leaf; ++small;
        }
    }
    w01_link(base,W01PdRam,0,W01PtRam);
    for (UINTN gig=0; gig<2; ++gig) {
        UINT64 *pd=w01_table(base,W01PdRam+gig);
        for (UINTN i=(gig==0); planned && i<512; ++i) {
            const UINT64 gpa=(UINT64)(512*gig+i)<<21;
            UINT64 leaf, *pt=NULL;
            if (stock_npt_cold_entry(&stock_npt_view,gpa,21,&leaf)) { pd[i]=leaf; ++large; continue; }
            /* Host frames of differing memory type under this block. */
            const UINT64 ti=stock_dxe_window_get(base,gpa,TRUE,&pt);
            if (!ti || !pt) { ++refused; continue; }
            for (UINTN j=0; j<512; ++j) {
                if (stock_npt_cold_entry(&stock_npt_view,gpa+j*W01Page,12,&leaf)) { pt[j]=leaf; ++small; }
                else ++refused;
            }
            w01_link(base,W01PdRam+gig,i,(UINTN)ti);
        }
        w01_link(base,W01Pdpt,gig,W01PdRam+gig);
    }
    if (W01_PLAN_LINE_DUE(refused)) {
        stock_uart(W01_PLAN_LINE_PREFIX(refused)); stock_uart_hex(large);
        stock_uart(":L4K="); stock_uart_hex(small);
        stock_uart(":FBA="); stock_uart_hex(stock_npt_tlb.flush_by_asid);
        stock_uart(":NASID="); stock_uart_hex(stock_npt_tlb.nasid);
        stock_uart(":P1G="); stock_uart_hex(stock_npt_view.page1g);
        stock_uart(":MTRR="); stock_uart_hex(((UINT64)stock_npt_mtrr.enabled<<16)|((UINT64)stock_npt_mtrr.count<<8)|stock_npt_mtrr.default_type);
        stock_uart("\r\n");
    }
#else
    const UINT64 backing=stock_ram.backing_pa;
    for (UINTN i=0; i<512; ++i) {
        UINTN offset=i*W01Page;
        if (offset<Q35_PC_HOLE_START || offset>=Q35_PC_HOLE_END)
            w01_table(base,W01PtRam)[i]=(backing+offset)|W01_NX|7;
    }
    w01_link(base,W01PdRam,0,W01PtRam);
    for (UINTN gig=0; gig<2; ++gig) {
        UINT64 *pd=w01_table(base,W01PdRam+gig);
        for (UINTN i=(gig==0); i<512; ++i)
            pd[i]=(backing+((512*gig+i)<<21))|W01_NX|0x87;
        w01_link(base,W01Pdpt,gig,W01PdRam+gig);
    }
#endif
#else
    w01_link(base,W01Pdpt,0,W01PdRam);
    w01_link(base,W01PdRam,W01RamGpa>>21,W01PtRam);
    UINT64 *scratch=w01_scratch(base);
    for (UINTN i=0;i<W01RamPages;++i)
        w01_table(base,W01PtRam)[i]=(UINTN)(scratch+i*512)|7|W01_NX;
#endif
    w01_link(base,W01Pdpt,3,W01PdFlash);
    for (UINTN j=0;j<2;++j) {
        w01_link(base,W01PdFlash,510+j,W01PtFlash+j);
        for (UINTN i=0;i<512;++i) {
            UINTN k=512*j+i;
            /* VARS is per-run, volatile and NX; CODE is permanently RO. */
            w01_table(base,W01PtFlash+j)[i]=(UINTN)w01_page(base,W01Flash+k)|
                (k<W01VarsBytes/W01Page ? 7ull : 5ull)|W01_NX;
        }
    }
}
#ifdef HV_STOCK_UEFI
/** An executable page pin derived from the authenticated stock firmware
 * section manifest. The GPA is a 4 KiB-aligned low-DRAM address; digest is
 * SHA-256 of the exact decompressed page bytes. */
typedef struct {
    UINT64 gpa;
    UINT8 sha256[32];
} W01ExecPagePin;

/** Seal one manifest-pinned PEI page while the sole L2 vCPU is stopped.
 *  The caller owns the identity-mapped, disjoint RAM and VMCB reservations;
 *  no other CPU or device may write the page during validation or after seal.
 *  Hash the bytes of the resolved backing, never the GPA or a digest supplied
 *  by the caller. Only the VMCB's enabled, owned NPT root may be sealed.
 *  `vmcb` is the VMCB of the stopped vCPU, `arena` the control arena that
 *  holds the owned tables.
 *  On refusal leave the map unchanged. Success requests a flush of this
 *  guest's translations on the next VMRUN (stock_npt_flush; AMD APM Vol. 2
 *  §§15.16, 15.25 and Appendix B).
 */
static BOOLEAN w01_seal_exec_page(UINT8 *vmcb, StockArena *arena, const W01ExecPagePin *pin)
{
    if (!vmcb || !arena || !pin || (pin->gpa & (W01Page-1)) ||
        pin->gpa < W01PeiFvGpa || pin->gpa >= W01PeiFvGpa+W01PeiFvBytes)
        return FALSE;
    if (FIELD(UINT64,NpEnable)!=1 ||
        FIELD(UINT64,NestedCr3)!=(UINTN)w01_page(arena,Pml4))
        return FALSE;
    UINT64 backing, window_pa;
    const UINT64 window = pin->gpa & ~((UINT64)0x200000-1);
    if (!q35_low_ram_span(&stock_ram,pin->gpa,W01Page,&backing) ||
        !q35_low_ram_span(&stock_ram,window,0x200000,&window_pa) ||
        (window_pa&0x1fffff))
        return FALSE;

    UINT64 *pml4=w01_table(arena,Pml4), *pdpt=w01_table(arena,W01Pdpt);
    UINTN gig=(UINTN)(window>>30), pde_index=(UINTN)((window>>21)&511);
    if (gig>=2 || (pml4[0]&~0x20ull)!=((UINTN)w01_page(arena,W01Pdpt)|7ull) ||
        (pdpt[gig]&~0x20ull)!=((UINTN)w01_page(arena,W01PdRam+gig)|7ull))
        return FALSE;
    UINT64 *pd=w01_table(arena,W01PdRam+gig), entry=pd[pde_index];
    UINT64 *pt=w01_table(arena,W01ExecPt);
    UINT8 *bitmap=w01_page(arena,W01ExecBits);
    UINTN target=(UINTN)((pin->gpa-window)/W01Page);
    UINT8 mask=(UINT8)(1u<<(target&7));
    UINT8 *target_bits=&bitmap[target>>3];
    BOOLEAN first=(entry&0x80)!=0;

    if (first) {
        if ((entry&~0x60ull)!=(window_pa|W01_NX|0x87)) return FALSE;
        for (UINTN i=0;i<512;++i) if (pt[i]) return FALSE;
        for (UINTN i=0;i<W01Page;++i) if (bitmap[i]) return FALSE;
    } else {
        if ((entry&~0x20ull)!=((UINTN)w01_page(arena,W01ExecPt)|7ull)) return FALSE;
        for (UINTN i=64;i<W01Page;++i) if (bitmap[i]) return FALSE;
        BOOLEAN any=FALSE;
        for (UINTN i=0;i<512;++i) {
            BOOLEAN executable=(bitmap[i>>3]&(1u<<(i&7)))!=0;
            any|=executable;
            UINT64 want=(window_pa+i*W01Page)|(executable?5ull:(W01_NX|7ull));
            if ((pt[i]&~0x60ull)!=want) return FALSE;
        }
        if (!any) return FALSE;
    }
    UINT8 digest[32];
    hv_sha256((const UINT8 *)(UINTN)backing,W01Page,digest);
    for (unsigned i=0;i<sizeof(digest);++i)
        if (digest[i]!=pin->sha256[i]) return FALSE;
    if (first)
        for (UINTN i=0;i<512;++i) pt[i]=(window_pa+i*W01Page)|W01_NX|7;

    if (!(*target_bits&mask)) {
        pt[target]=backing|5ull;
        *target_bits|=mask;
    }
    if (first) pd[pde_index]=(UINTN)w01_page(arena,W01ExecPt)|7ull;
    stock_npt_flush(vmcb);
    return TRUE;
}

static int stock_store_byte(void *destination, uint8_t byte)
{
    *(UINT8 *)destination=byte;
    return 1;
}

/* Zero means no seal. This GPA lives in the private control arena, never
 * in the guest's allocation record. Only the stopped-BSP seal writes it. */
static BOOLEAN stock_valid_shadow_base(UINT64 base)
{
    return base>=0x1780000 && base<=Q35_LOW_DRAM_BYTES-0x8000 && !(base&0xfff);
}

/** Resolve one GPA for a software write on the stopped stock BSP. AMD APM
 * vol. 2 §15.25: require our active root, known tables, exact backing frame
 * and guest-writable P|W|U. Lazy W^X transitions may clear NPT.NX on a
 * recycled paging frame; NX is irrelevant to a software store, but an
 * execute-only (|5) frame remains refused. Return its identity-mapped L1
 * address or NULL; never dereference a table-supplied PA. `vmcb` is the
 * VMCB of the stopped vCPU, `arena` the control arena of the active root. */
static UINT8 *stock_ram_write_at(UINT8 *vmcb, StockArena *arena, UINT64 gpa)
{
    UINT64 pa;
    if (!vmcb || !arena || !q35_low_ram_span(&stock_ram,gpa,1,&pa) || FIELD(UINT64,NpEnable)!=1 ||
        FIELD(UINT64,NestedCr3)!=(UINTN)w01_page(arena,Pml4)) return NULL;
    UINTN gig=(UINTN)(gpa>>30), directory=(UINTN)((gpa>>21)&511);
    UINTN index=(UINTN)((gpa>>12)&511), pdpage=W01PdRam+gig;
    if ((w01_table(arena,Pml4)[0]&~0x20ull)!=((UINTN)w01_page(arena,W01Pdpt)|7ull) ||
        (w01_table(arena,W01Pdpt)[gig]&~0x20ull)!=((UINTN)w01_page(arena,pdpage)|7ull))
        return NULL;
    UINT64 entry=w01_table(arena,pdpage)[directory];
    BOOLEAN pei_window=(gpa>>21)==(W01PeiFvGpa>>21);
    if (pei_window && (w01_page(arena,W01ExecBits)[index>>3]&(1u<<(index&7)))) return NULL;
    UINT64 base=w01_table(arena,StockShadowInfo)[0];
    if (base && (!stock_valid_shadow_base(base) || (gpa>=base && gpa-base<0x8000))) return NULL;
    BOOLEAN near_shadow=base && (gpa>>21)>=(base>>21) && (gpa>>21)<=((base+0x7fff)>>21);
    if (entry&0x80) {
        if (near_shadow || gpa<0x200000 || (entry&~0x60ull)!=((pa&~0x1fffffull)|W01_NX|0x87))
            return NULL;
    } else {
        UINTN pt=pei_window?W01ExecPt:W01PtRam;
        if (near_shadow) pt=StockShadowPt+(UINTN)((gpa>>21)-(base>>21));
        else if (gpa>=0x200000 && !pei_window) {
            UINT64 want=(UINT64)(UINTN)w01_page(arena,StockPePt);
            pt=StockPePt;
            if ((entry&~0x20ull)!=(want|7ull)) {
                BOOLEAN found=FALSE;
                /* Lazy DXE windows may host guest page-table pages. Accept
                 * any dedicated DXE table that this board itself allocated. */
                for (UINTN ti=StockDxePt; ti<StockDxePool+StockDxePoolPages; ++ti) {
                    if ((entry&~0x20ull)==((UINT64)(UINTN)w01_page(arena,ti)|7ull)) { pt=ti; found=TRUE; break; }
                }
                if (!found) return NULL;
            }
        }
        if ((entry&~0x20ull)!=((UINT64)(UINTN)w01_page(arena,pt)|7ull) ||
            (w01_table(arena,pt)[index]&~(W01_NX|0x60ull))!=((pa&~0xfffull)|7ull))
            return NULL;
    }
    return (UINT8 *)(UINTN)pa;
}

/** Write one FIFO byte at an already write-translated L2 GPA. No device or
 * memory effect on refusal; the caller owns instruction retirement. */
static BOOLEAN stock_fw_cfg_input_gpa(UINT8 *vmcb, StockArena *arena, StockPeiPorts *board, UINT64 gpa)
{
    if (!board || board->ram!=&stock_ram) return FALSE;
    UINT8 *destination=stock_ram_write_at(vmcb,arena,gpa);
    return destination && stock_fw_cfg_input(board,stock_store_byte,destination);
}
#endif
static volatile UINT64 *w01_code_leaf(StockArena *base, UINT32 pc)
{
    UINT32 index=(pc-W01_FLASH_GPA)/W01Page;
    return &w01_table(base,W01PtFlash+index/512)[index%512];
}
/* Independent of EXITINFO2. Admit only the pin's non-CoCo four-level
 * identity mapping with 2 MiB leaves, not an arbitrary page-table walker.
 * Do not dereference a guest-provided frame as a host address. */
static BOOLEAN w01_identity(UINT8 *vmcb, StockArena *arena, UINT64 va)
{
    if (va>0xffffffffull) return FALSE;
    if (!(FIELD(UINT64,Cr0)&(1ull<<31))) return TRUE;
    if (!(FIELD(UINT64,Cr0)&1) || !(FIELD(UINT64,GuestEfer)&(1u<<10)) ||
        (FIELD(UINT64,Cr4)&((1u<<12)|(1u<<5)))!=(1u<<5) || FIELD(UINT64,Cr3)!=W01RamGpa)
        return FALSE;
    UINTN gig=(UINTN)(va>>30);
    const UINT64 *scratch=w01_scratch(arena);
    UINT64 root=scratch[0];
    UINT64 pdpt=scratch[512+gig];
    UINT64 pd=scratch[(2+gig)*512+((va>>21)&511)];
    return (root&~0x60ull)==((W01RamGpa+0x1000u)|3u) &&
           (pdpt&~0x60ull)==((W01RamGpa+(2+gig)*W01Page)|3u) &&
           (pd&~0x60ull)==((va&0xffe00000ull)|0x83u);
}
static BOOLEAN w01_pc(UINT8 *vmcb, StockArena *arena, UINT32 *pc)
{
    UINT64 ip=FIELD(UINT64,Rip), cs=FIELD(UINT64,Cs+8);
    if (ip>0xffffffffull || cs>0xffffffffull || !w01_identity(vmcb,arena,cs+ip) ||
        cs+ip<W01_CODE_GPA) return FALSE;
    *pc=(UINT32)(cs+ip);
    return TRUE;
}
static BOOLEAN w01_fetch(UINT8 *vmcb, StockArena *arena, UINT32 expected)
{
    UINT32 actual;
    UINT64 raw=FIELD(UINT64,Info2);
    return FIELD(UINT64,ExitCode)==0x400 &&
           (FIELD(UINT64,Info1)&~4ull)==((1ull<<32)|0x11) && w01_pc(vmcb,arena,&actual) &&
           actual==expected && (raw==expected || raw==(expected&~0xfffu)) &&
           (*w01_code_leaf(arena,expected)&(W01_NX|7))==(W01_NX|5);
}
#endif
