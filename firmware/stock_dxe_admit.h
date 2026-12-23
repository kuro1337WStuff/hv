/** @file Dynamic bounded admission for loaded DXE images.
 * Image bases, sections and text ranges come from each loaded PE32+ header
 * in guest RAM, parsed under the private low-DRAM span. Per-window NPT tables
 * preserve execute-only `.text` and NX data/reloc pages. A store from
 * another page makes an image page writable and not executable until the next
 * execute fault rebuilds the block (stock_dxe_write_page). Every other store
 * to a read+execute page makes it writable and leaves it executable
 * (stock_lazy_write_page, with one exception for several vCPUs that is stated
 * there). No owner here compares content; before the DXE
 * core runs none of them is asked for a fetch (stock_pei_admit.h). Refusal
 * leaves NPT unchanged.
 *
 * Where a function takes `vmcb` and `arena`, the first is the VMCB of the
 * stopped vCPU (exit fields, processor state, flush request) and the second
 * the control arena that holds the nested tables. */
#ifndef HV_STOCK_DXE_ADMIT_H
#define HV_STOCK_DXE_ADMIT_H
#include "stock_shadow_capture.h"
#include "stock_dxe_registry.h"
#include "stock_last_call.h"
#if HV_STOCK_SMP >= 2
#include "stock_pei_admit.h" /* stock_firmware_phase */
#endif
#if HV_DBG_NPT
/** Lazy permission changes made while the guest was in an interrupt shadow
 * (stock_lazy_long_profile), and how many of them get a serial line. The
 * run prints the whole count once when it ends, if it is not zero, as
 * `HV:NPT:INTSHADOW:TOTAL=<count>` before its stop line (stock_uefi.h). */
enum { StockLazyShadowLogLimit=8 };
static UINT64 stock_lazy_shadow_restarts;
#endif
static UINT64 stock_dxe_deferred[256];
static unsigned stock_dxe_deferred_count;

static BOOLEAN stock_dxe_window_table(StockArena *arena, UINT64 window, UINT64 **pt_out)
{
    UINT64 ti=stock_dxe_window_get(arena,window,FALSE,pt_out);
    return ti!=0;
}
static BOOLEAN stock_dxe_defer_page(UINT64 page)
{
    for (unsigned i=0;i<stock_dxe_deferred_count;++i) if (stock_dxe_deferred[i]==page) return TRUE;
    if (stock_dxe_deferred_count>=256) return FALSE;
    stock_dxe_deferred[stock_dxe_deferred_count++]=page;
    return TRUE;
}
static BOOLEAN stock_dxe_restore_deferred(UINT8 *vmcb, StockArena *arena, UINT64 fault_page, BOOLEAN *restored_fault)
{
    if (restored_fault) *restored_fault=FALSE;
    if (!stock_dxe_deferred_count) return TRUE;
    for (unsigned n=0;n<stock_dxe_deferred_count;++n) {
        UINT64 page=stock_dxe_deferred[n], window=page&~0x1fffffull;
        if (restored_fault && (fault_page&~0xfffull)==page) *restored_fault=TRUE;
        UINT64 *pt=NULL, *pd=w01_table(arena,W01PdRam+(window>>30));
        if (!stock_dxe_window_table(arena,window,&pt) || !pt || !pd) return FALSE;
        UINTN pde=(UINTN)((window>>21)&511), fi=(UINTN)((page-window)/W01Page);
        if ((pd[pde]&~0x20ull)!=((UINTN)w01_page(arena,stock_dxe_window_find(window))|7ull)) return FALSE;
        UINT64 *leaf=&pt[fi];
        if ((*leaf&~0x60ull)!=((stock_ram.backing_pa+page)|(W01_NX|7ull)) &&
            (*leaf&~0x60ull)!=((stock_ram.backing_pa+page)|5ull)) return FALSE;
        *leaf=(stock_ram.backing_pa+page)|(stock_dxe_is_exec_any(page)?5ull:(W01_NX|7ull));
    }
    stock_dxe_deferred_count=0;
    stock_npt_flush(vmcb);
    return TRUE;
}
static BOOLEAN stock_dxe_write_page(UINT8 *vmcb, StockArena *arena, UINT64 page, StockLazyLast *last)
{
    UINT64 window=page&~0x1fffffull;
    UINT64 *pt=NULL, *pd=w01_table(arena,W01PdRam+(window>>30));
    if (!stock_dxe_window_table(arena,window,&pt) || !pt || !pd) return FALSE;
    UINTN pde=(UINTN)((window>>21)&511), fi=(UINTN)((page-window)/W01Page);
    UINT64 want=(UINTN)w01_page(arena,stock_dxe_window_find(window));
    if ((pd[pde]&~0x20ull)!=(want|7ull)) return FALSE;
    UINT64 *leaf=&pt[fi], rx=(stock_ram.backing_pa+page)|5ull, rw=(stock_ram.backing_pa+page)|(W01_NX|7ull);
    UINT64 cur=*leaf&~0x60ull;
    if (cur!=rx && cur!=rw) return FALSE;
    /* Permission only: a write fault on a mapped image page makes it
     * writable/NX for data use. A later execute fault rebuilds the window
     * from the image section manifest and restores RO+execute text. */
    *leaf=rw;
    last->write_last_page=page;
    stock_npt_flush(vmcb);
    return TRUE;
}
static BOOLEAN stock_dxe_rebuild_window(UINT8 *vmcb, StockArena *arena, UINT64 window, UINT64 base)
{
    (void)base;
    UINT64 window_pa;
    if (!q35_low_ram_span(&stock_ram,window,0x200000,&window_pa)) return FALSE;
    UINTN gig=(UINTN)(window>>30), pde=(UINTN)((window>>21)&511);
    UINT64 *root=w01_table(arena,Pml4), *pdpt=w01_table(arena,W01Pdpt), *pd=w01_table(arena,W01PdRam+gig);
    if (!root || !pdpt || !pd) return FALSE;
    if ((root[0]&~0x20ull)!=((UINTN)w01_page(arena,W01Pdpt)|7ull) ||
        (pdpt[gig]&~0x20ull)!=((UINTN)w01_page(arena,W01PdRam+gig)|7ull)) return FALSE;
    UINT64 cur=pd[pde]&~0x60ull;
    UINT64 fresh=((stock_ram.backing_pa+window)|W01_NX|0x87);
    UINT64 existing=stock_dxe_window_find(window);
    UINT64 *pt=NULL, ti=0;
    if (existing) {
        ti=existing;
        UINT64 want=(UINT64)(UINTN)w01_page(arena,ti);
        if (cur!=(want|7ull)) {
            if (cur!=fresh) return FALSE;
            w01_link(arena,W01PdRam+gig,pde,ti);
        }
        pt=w01_table(arena,ti);
    } else {
        if (cur!=fresh) return FALSE;
        ti=stock_dxe_window_get(arena,window,TRUE,&pt);
        if (!ti || !pt) return FALSE;
        w01_link(arena,W01PdRam+gig,pde,ti);
    }
    if (!pt) return FALSE;
    for (UINTN i=0;i<512;++i) {
        UINT64 gpa=window+i*W01Page;
        pt[i]=(stock_ram.backing_pa+gpa)|(stock_dxe_is_exec_any(gpa)?5ull:(W01_NX|7ull));
    }
    stock_npt_flush(vmcb);
    return TRUE;
}
static BOOLEAN stock_activate_dxe(UINT8 *vmcb, StockArena *arena)
{
    if (!vmcb || !arena || FIELD(UINT64,ExitCode)!=0x400 || !stock_restart_long_mode(vmcb)) return FALSE;
    UINT64 fault=FIELD(UINT64,Info2), rip=FIELD(UINT64,Rip), page=fault&~0xfffull;
    UINT64 window=page&~0x1fffffull;
    if (!stock_dxe_window_ok(window)) return FALSE;
    StockDxeImageInfo im;
    HV_LOG_NPT( if (page==0x7edfc000ull) {
        StockDxeImageInfo tt;
        BOOLEAN ok=stock_dxe_parse_pe(0x7edf6000ull,&tt);
        stock_uart("HV:DBG1="); stock_uart_hex(ok); stock_uart(":S="); stock_uart_hex(tt.size); stock_uart(":X="); stock_uart_hex(tt.exec_count?tt.exec[0].start:0); stock_uart(":E="); stock_uart_hex(tt.exec_count?tt.exec[0].end:0); stock_uart(":R="); stock_uart_hex(ok?stock_dxe_range_exec(&tt,rip):0); stock_uart("\r\n");
    } );
    if (!stock_dxe_find_covering(page,rip,TRUE,&im)) {
        HV_LOG_NPT( if (page==0x7edfc000ull) stock_uart("HV:DA:NF\r\n"); );
        return FALSE;
    }
    HV_LOG_NPT( if (page==0x7edfc000ull) { stock_uart("HV:DA:B="); stock_uart_hex(im.base); stock_uart(":S="); stock_uart_hex(im.size); stock_uart(":R="); stock_uart_hex(rip); stock_uart("\r\n"); } );
    UINT64 w=page&~0x1fffffull;
    if (!stock_dxe_rebuild_window(vmcb,arena,w,im.base)) { HV_LOG_NPT( if (page==0x7edfc000ull) stock_uart("HV:DA:RBF\r\n"); ); return FALSE; }
    return TRUE;
}
static BOOLEAN stock_dxe_data_copy_write(UINT8 *vmcb, StockArena *arena, StockLazyLast *last)
{
    if (!vmcb || !arena || FIELD(UINT64,ExitCode)!=0x400 || !stock_restart_long_mode(vmcb)) return FALSE;
    UINT64 fault=FIELD(UINT64,Info2), rip=FIELD(UINT64,Rip);
    if ((FIELD(UINT64,Info1)&~6ull)!=((1ull<<32)|1)) return FALSE;
    UINT64 page=fault&~0xfffull;
    if (rip>=Q35_LOW_DRAM_BYTES || (rip&~0xfffull)==page) return FALSE;
    StockDxeImageInfo im;
    if (!stock_dxe_find_covering(page,rip,FALSE,&im)) return FALSE;
    /* Ensure the window table exists before the first entry admission. */
    if (!stock_dxe_write_page(vmcb,arena,page,last)) {
        if (!stock_dxe_rebuild_window(vmcb,arena,page&~0x1fffffull,im.base)) return FALSE;
        if (!stock_dxe_write_page(vmcb,arena,page,last)) return FALSE;
    }
    return TRUE;
}
/** Validate a software write to a writable, non-executable leaf inside a
 * dynamic DXE 2 MiB window. Mirrors stock_ram_write_at's ownership checks
 * for the per-window page tables used by loaded DXE images. */
static UINT8 *stock_dxe_ram_write_at(UINT8 *vmcb, StockArena *arena, UINT64 gpa)
{
    if (!vmcb || !arena || FIELD(UINT64,NpEnable)!=1 ||
        FIELD(UINT64,NestedCr3)!=(UINTN)w01_page(arena,Pml4)) return NULL;
    UINT64 pa;
    if (!q35_low_ram_span(&stock_ram,gpa,1,&pa)) return NULL;
    UINT64 window=gpa&~0x1fffffull;
    UINT64 ti=stock_dxe_window_find(window);
    if (!ti) return NULL;
    UINTN gig=(UINTN)(gpa>>30), directory=(UINTN)((gpa>>21)&511), index=(UINTN)((gpa>>12)&511);
    if (gig>=2) return NULL;
    if ((w01_table(arena,Pml4)[0]&~0x20ull)!=((UINTN)w01_page(arena,W01Pdpt)|7ull) ||
        (w01_table(arena,W01Pdpt)[gig]&~0x20ull)!=((UINTN)w01_page(arena,W01PdRam+gig)|7ull)) return NULL;
    UINT64 *pd=w01_table(arena,W01PdRam+gig);
    if ((pd[directory]&~0x20ull)!=((UINTN)w01_page(arena,ti)|7ull)) return NULL;
    UINT64 leaf=w01_table(arena,ti)[index];
    if ((leaf&~0x60ull)!=((pa&~0xfffull)|W01_NX|7ull)) return NULL;
    return (UINT8 *)(UINTN)pa;
}
#if HV_DBG_NPT
/** Account for a lazy permission change that a guest in an interrupt shadow
 * needed (VMCB 068h bit 0, AMD64 APM Vol. 2 §15.21.5). Call after the leaf
 * is changed, before the guest resumes; reads the VMCB only. The first
 * StockLazyShadowLogLimit get one line,
 * `HV:NPT:INTSHADOW:GPA=<EXITINFO2>:RIP=<guest RIP>:INFO=<EXITINFO1 without
 * U/S>:N=<count so far>`; the instruction restarts with the shadow as the
 * exit saved it. No effect outside a shadow. */
static void stock_lazy_shadow_note(UINT8 *vmcb)
{
    if (!(FIELD(UINT32,0x68)&1) || ++stock_lazy_shadow_restarts>StockLazyShadowLogLimit) return;
    stock_uart("HV:NPT:INTSHADOW:GPA="); stock_uart_hex(FIELD(UINT64,Info2));
    stock_uart(":RIP="); stock_uart_hex(FIELD(UINT64,Rip));
    stock_uart(":INFO="); stock_uart_hex(FIELD(UINT64,Info1)&~4ull);
    stock_uart(":N="); stock_uart_hex(stock_lazy_shadow_restarts);
    stock_uart("\r\n");
}
#endif
/* The two lazy owners below have one body and, with several vCPUs, two
 * callers. The other one is stock_apstart_page() (stock_apstart.h), for a vCPU
 * that has not reached 64-bit mode: it judges the processor state itself and
 * passes `judged`. A function of its own for the leaf change would alter the
 * code of the images with one vCPU, whose text is unchanged here. */
#if HV_STOCK_SMP >= 2
#define STOCK_LAZY_STATE(vmcb) (judged || stock_lazy_long_profile(vmcb))
#else
#define STOCK_LAZY_STATE(vmcb) stock_lazy_long_profile(vmcb)
#endif
/** Lazily admit an execute fetch from a low-RAM window (Windows kernel and
 * its loaded drivers use non-identity virtual addresses). The window is
 * split into 4 KiB leaves with NX, then this one page becomes RX.
 * The faulting page is EXITINFO2's, whatever RIP is: the second page of an
 * instruction that crosses a page boundary is admitted like any other.
 * Processor state: stock_lazy_long_profile. Nothing is retired; the
 * instruction restarts.
 * @param last the stopped vCPU's record (stock_last_call.h). */
#if HV_STOCK_SMP >= 2
static BOOLEAN stock_lazy_exec_as(UINT8 *vmcb, StockArena *arena, StockLazyLast *last, BOOLEAN judged)
#else
static BOOLEAN stock_lazy_exec_page(UINT8 *vmcb, StockArena *arena, StockLazyLast *last)
#endif
{
    last->stage=0;
    if (!vmcb || !arena || FIELD(UINT64,ExitCode)!=0x400 ||
        (FIELD(UINT64,Info1)&~4ull)!=((1ull<<32)|0x11) ||
        !STOCK_LAZY_STATE(vmcb)) { last->stage=1; return FALSE; }
    UINT64 fault=FIELD(UINT64,Info2), page=fault&~0xfffull, pa;
    if (!q35_low_ram_span(&stock_ram,page,W01Page,&pa)) { last->stage=2; return FALSE; }
    UINT64 window=page&~0x1fffffull;
    if (window!=0 && !stock_dxe_window_ok(window)) { last->stage=3; return FALSE; }
    UINT64 *pt=NULL;
    UINT64 *pd0=w01_table(arena,W01PdRam+(window>>30));
    UINT64 pde0=pd0?pd0[(window>>21)&511]:0;
    if (!stock_dxe_window_table(arena,window,&pt) || !pt ||
        ((UINTN)pt|7ull)!=(pde0&~0x60ull)) {
        pt=NULL;
        if (!stock_dxe_rebuild_window(vmcb,arena,window,0)) {
            /* A block that StockPePt holds since PEI is reused by Windows as
             * ordinary RAM. Admit an execute fetch by flipping the linked
             * leaf from RW+NX to RX, without relinking the window table. */
            if (!pd0 || (pde0&0x80)) { last->stage=4; return FALSE; }
            UINTN fixed_pts[]={W01PtRam,W01ExecPt,StockPePt,StockShadowPt,StockShadowPt+1,StockDxePt,StockDxe2Pt,StockDxe3Pt};
            for (unsigned i=0;i<sizeof(fixed_pts)/sizeof(fixed_pts[0]) && !pt;++i) {
                if ((pde0&~0x60ull)==((UINTN)w01_page(arena,fixed_pts[i])|7ull))
                    pt=w01_table(arena,fixed_pts[i]);
            }
            for (UINTN ti=StockDxePool; ti<StockDxePool+StockDxePoolPages && !pt; ++ti)
                if ((pde0&~0x60ull)==((UINTN)w01_page(arena,ti)|7ull)) pt=w01_table(arena,ti);
            if (!pt) { last->stage=4; return FALSE; }
        } else {
            pd0=w01_table(arena,W01PdRam+(window>>30));
            pde0=pd0?pd0[(window>>21)&511]:0;
            if (!stock_dxe_window_table(arena,window,&pt) || !pt ||
                ((UINTN)pt|7ull)!=(pde0&~0x60ull)) { last->stage=5; return FALSE; }
        }
    }
    UINT64 *leaf=&pt[(page-window)/W01Page];
    UINT64 cur=*leaf&~0x60ull;
    UINT64 rw=(stock_ram.backing_pa+page)|(W01_NX|7ull);
    UINT64 rx=(stock_ram.backing_pa+page)|5ull;
    UINT64 *pd=w01_table(arena,W01PdRam+(window>>30));
    last->dbg_cur=cur; last->dbg_new=rx; last->dbg_ti=stock_dxe_window_find(window);
    last->dbg_pde=pd?pd[(window>>21)&511]:0;
    if (cur!=rw && cur!=rx && cur!=0) { last->stage=6; return FALSE; }
    *leaf=rx;
    stock_npt_flush(vmcb);
    HV_LOG_NPT( stock_lazy_shadow_note(vmcb); );
    return TRUE;
}
/** A write to a read+execute page makes that page, and no other, writable; it
 * stays executable (read, write and execute) until its window is rebuilt, so
 * what was written runs without another fault and nothing looks at it. Not W^X.
 * A leaf that is absent is filled in as RW+NX.
 * With several vCPUs one kind of page loses the right to execute instead: a page
 * granted to a started vCPU, while the firmware's images are judged by content
 * (the rule at stock_firmware_phase, stock_pei_admit.h). An image loaded over it
 * then faults at its first fetch. Taking a right needs the flush requested here
 * (AMD APM vol. 2, 24593 Rev. 3.46, §15.16.1, physical p. 1014); the other
 * vCPUs get theirs from the epoch (stock_npt_world.h).
 * @param last the stopped vCPU's record (stock_last_call.h). */
#if HV_STOCK_SMP >= 2
static BOOLEAN stock_lazy_write_as(UINT8 *vmcb, StockArena *arena, StockLazyLast *last, BOOLEAN judged)
#else
static BOOLEAN stock_lazy_write_page(UINT8 *vmcb, StockArena *arena, StockLazyLast *last)
#endif
{
    if (!vmcb || !arena || FIELD(UINT64,ExitCode)!=0x400 ||
        (FIELD(UINT64,Info1)&~6ull)!=((1ull<<32)|1) ||
        !STOCK_LAZY_STATE(vmcb)) return FALSE;
    UINT64 page=FIELD(UINT64,Info2)&~0xfffull, pa;
    if (!q35_low_ram_span(&stock_ram,page,W01Page,&pa)) return FALSE;
    UINT64 window=page&~0x1fffffull, *pt=NULL;
    UINT64 *pd0=w01_table(arena,W01PdRam+(window>>30));
    UINT64 pde0=pd0?pd0[(window>>21)&511]:0;
    if (!stock_dxe_window_table(arena,window,&pt) || !pt ||
        ((UINTN)pt|7ull)!=(pde0&~0x60ull)) {
        pt=NULL;
        /* The OVMF PEI FV window (0x800000) has its own dedicated table
         * W01ExecPt and is not in the DXE window registry.  Once Windows
         * owns Low RAM, its kernel can write into that former firmware
         * range; admit the write as a normal RAM permission change. */
        UINT64 *pd=w01_table(arena,W01PdRam+(window>>30));
        if (!pd) return FALSE;
        UINT64 pde=pd[(window>>21)&511];
        if (window == (W01PeiFvGpa & ~0x1fffffull)) {
            if ((pde&~0x60ull) != ((UINTN)w01_page(arena,W01ExecPt)|7ull)) return FALSE;
            pt=w01_table(arena,W01ExecPt);
        } else {
            /* Other firmware-admitted image/shadow windows own a split
             * page table (e.g. the block of the first PEI images on
             * StockPePt).  Once Windows reuses that memory, a write to a
             * previously executable page must become writable for data. */
            static const UINTN fixed_pts[] = {
                W01PtRam, W01ExecPt, StockPePt, StockShadowPt, StockShadowPt+1,
                StockDxePt, StockDxe2Pt, StockDxe3Pt
            };
            for (unsigned i=0; i<sizeof fixed_pts/sizeof fixed_pts[0] && !pt; ++i) {
                if ((pde&~0x60ull)==((UINTN)w01_page(arena,fixed_pts[i])|7ull))
                    pt=w01_table(arena,fixed_pts[i]);
            }
            for (UINTN ti=StockDxePool; ti<StockDxePool+StockDxePoolPages && !pt; ++ti) {
                if ((pde&~0x60ull)==((UINTN)w01_page(arena,ti)|7ull))
                    pt=w01_table(arena,ti);
            }
        }
        if (!pt) return FALSE;
    }
    UINT64 *leaf=&pt[(page-window)/W01Page];
    UINT64 cur=*leaf&~0x60ull;
    UINT64 back=stock_ram.backing_pa+page;
    UINT64 rx=back|5ull;
    if (cur==0) { *leaf=back|(W01_NX|7ull); stock_npt_flush(vmcb); HV_LOG_NPT( stock_lazy_shadow_note(vmcb); ); return TRUE; }
    if (cur!=rx && cur!=(back|(W01_NX|7ull)) && cur!=(back|3ull) && cur!=(back|7ull)) return FALSE;
#if HV_STOCK_SMP >= 2
    *leaf=back|(stock_apstart_granted(page) && stock_firmware_phase(arena) &&
                !stock_image_admitted(stock_pe_record(arena),page) ? W01_NX|7ull : 7ull);
#else
    *leaf=back|7ull;
#endif
    last->write_last_page=page;
    stock_npt_flush(vmcb);
    HV_LOG_NPT( stock_lazy_shadow_note(vmcb); );
    return TRUE;
}
#undef STOCK_LAZY_STATE
#if HV_STOCK_SMP >= 2
static BOOLEAN stock_lazy_exec_page(UINT8 *vmcb, StockArena *arena, StockLazyLast *last)
{
    return stock_lazy_exec_as(vmcb,arena,last,FALSE);
}
static BOOLEAN stock_lazy_write_page(UINT8 *vmcb, StockArena *arena, StockLazyLast *last)
{
    return stock_lazy_write_as(vmcb,arena,last,FALSE);
}
#endif
#endif
