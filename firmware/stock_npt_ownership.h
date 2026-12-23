/** @file Closed-world NPT audit for a stopped, diskless, single stock BSP.
 * AMD APM vol. 2 §15.25. Guest physical frame identity is checked against
 * the L1-private allocations, never against an address read from an NPT.
 * No guest page-table walks, DMA, speculative mapping or permission grants.
 */
#ifndef HV_STOCK_NPT_OWNERSHIP_H
#define HV_STOCK_NPT_OWNERSHIP_H
#include "hv_config.h"
#include "w01_memory.h"
#include "stock_dxe_registry.h"
#if HV_STOCK_SMP >= 2
#include "stock_apstart_pages.h"
#endif

static BOOLEAN stock_xip_frame(UINT32 gpa)
{
    return (gpa>=STOCK_SEC_XIP_START && gpa<STOCK_SEC_XIP_END) || gpa==(W01_RESET_GPA&~0xfffu);
}

/* An absent slot must be empty. Only A on links and A/D on leaves may vary. */
static BOOLEAN stock_link_owned(UINT64 entry, UINT64 target)
{
    return target ? (entry&~0x20ull)==(target|7) : entry==0;
}

/** Firmware images admitted by content (stock_pei_admit.h), in the control
 * arena's page StockPeInfo. All zero is the cold value. Guest-physical byte
 * addresses; `exec` to `exec_end` are the pages that hold code, `data` to
 * `data_end` the bytes of the writable section. Both come from the header whose
 * content was checked. No two images of the record overlap. */
#define STOCK_PE_IMAGES 16
typedef struct { UINT64 base, end, exec, exec_end, data, data_end; } StockPeImage;
typedef struct {
    UINT64 count;
    UINT64 core;  /**< base of the DXE core once it is admitted, else 0 */
    UINT64 voids; /**< how many images were taken out again (stock_image_void) */
    StockPeImage image[STOCK_PE_IMAGES];
} StockPeRecord;
static StockPeRecord *stock_pe_record(StockArena *arena)
{
    return (StockPeRecord *)w01_page(arena,StockPeInfo);
}

#if HV_STOCK_SMP >= 2
/** Whether the page of `gpa` belongs to an image admitted by content, its data
 * included. */
static BOOLEAN stock_image_admitted(const StockPeRecord *record, UINT64 gpa)
{
    for (UINT64 k=0;k<record->count && k<STOCK_PE_IMAGES;++k)
        if (gpa>=record->image[k].base && gpa<record->image[k].end) return TRUE;
    return FALSE;
}
#endif

/* A leaf of a split block: the page's own frame, and the rights an owner gave
 * it. A code page of an admitted image is read+execute. If it holds a part of
 * the image's writable section too, it may be writable besides
 * (stock_firmware_store). That is the state until the DXE core is admitted;
 * the owners behind it change these pages by other rules, and no decision
 * depends on this audit then. `exec`: another owner has the page executable.
 * The record of the started vCPUs counts for no page of an admitted image, its
 * data included, and for no page another owner has executable. */
static BOOLEAN stock_leaf_owned(const StockPeRecord *record, UINT64 entry, UINT64 frame, UINT64 gpa, BOOLEAN exec)
{
    const UINT64 rights=(entry&~0x60ull)^frame;
    for (UINT64 k=0;k<record->count && k<STOCK_PE_IMAGES;++k)
        if (gpa>=record->image[k].exec && gpa<record->image[k].exec_end)
            return rights==5 || (rights==7 && gpa+W01Page>record->image[k].data && gpa<record->image[k].data_end);
#if HV_STOCK_SMP >= 2
    if (!exec && stock_apstart_leaf(entry,gpa)) return !stock_image_admitted(record,gpa);
#endif
    return rights==(exec?5ull:(W01_NX|7ull));
}

/** Check every reachable slot using only known table addresses. cold requires
 * the fresh NX map; otherwise require authenticated flash permissions and allow
 * the owned PEIFV and permanent shadow splits and the images of the record above, which may
 * lie in blocks split by any of these owners. Neither this audit nor the private base proves
 * firmware content. Retained EFI receipts and absence of DMA are preconditions.
 * A valid map is one-to-one from ordinary GPA to backing, including through
 * 2 MiB boundaries; flash is disjoint and there are no extra GPA aliases.
 * With HV_STOCK_SMP >= 2 a page recorded as granted to a started vCPU
 * (stock_apstart_pages.h) may also be executable, in the first 2 MiB, in the
 * windows of the DXE and PEI images and in the shadow's windows. The record
 * changes nothing for a page of an image admitted by content, the DXE core
 * among them, for an executable page of another DXE image or for the sealed
 * shadow; it does count on a data page of such another image. Pages in the
 * block of the PEI volume are never granted.
 * `vmcb` is the VMCB that must name the root; `arena` is the control arena,
 * whose pages are the only tables read. */
static BOOLEAN stock_npt_owned(UINT8 *vmcb, StockArena *arena, BOOLEAN cold)
{
    const UINT64 ram=stock_ram.backing_pa, ctl=(UINTN)arena, limit=1ull<<47;
    const UINT64 ctlbytes=(UINT64)StandaloneGuestPages*W01Page;
    if (!ctl || (ctl&(W01Page-1)) || ctl>limit-ctlbytes || !ram ||
        (ram&(Q35_LOW_DRAM_ALIGNMENT-1)) || ram>limit-Q35_LOW_DRAM_BYTES ||
        !(ctl+ctlbytes<=ram || ram+Q35_LOW_DRAM_BYTES<=ctl) ||
        FIELD(UINT64,NpEnable)!=1 || FIELD(UINT64,NestedCr3)!=(UINTN)w01_page(arena,Pml4)) { return FALSE; }
    UINT64 *root=w01_table(arena,Pml4), *pdpt=w01_table(arena,W01Pdpt);
    UINT64 *pd=w01_table(arena,W01PdRam), *flashpd=w01_table(arena,W01PdFlash);
    const unsigned pei=W01PeiFvGpa>>21;
    BOOLEAN split=!cold && !(pd[pei]&0x80);
    UINT64 base=w01_table(arena,StockShadowInfo)[0];
    if (base && (cold || !stock_valid_shadow_base(base))) { return FALSE; }
    const StockPeRecord *record=stock_pe_record(arena);
    unsigned first=(unsigned)(base>>21), count=base?1+(unsigned)((base+0x7fff)>>21)-first:0;
    for (unsigned n=0;n<2;++n) {
        const UINT64 *pt=w01_table(arena,StockShadowPt+n);
        for (unsigned i=0;i<512;++i) {
            if (n>=count) { if (pt[i]) { return FALSE; } continue; }
            UINT64 gpa=((UINT64)(first+n)<<21)+(UINT64)i*W01Page;
            if (gpa>=base && gpa-base<0x8000) { if ((pt[i]&~0x60ull)!=((ram+gpa)|5ull)) { return FALSE; } }
            else if (!stock_leaf_owned(record,pt[i],ram+gpa,gpa,FALSE)) { return FALSE; }
        }
    }
    for (unsigned i=0;i<512;++i) {
        UINT64 target=i<2 ? (UINTN)w01_page(arena,W01PdRam+i) :
                      i==3 ? (UINTN)w01_page(arena,W01PdFlash) : 0;
        if (!stock_link_owned(root[i],i==0?(UINTN)pdpt:0) || !stock_link_owned(pdpt[i],target) ||
            !stock_link_owned(flashpd[i],i<510?0:(UINTN)w01_page(arena,W01PtFlash+i-510))) { return FALSE; }
        UINT64 low=(UINT64)i*W01Page, entry=w01_table(arena,W01PtRam)[i];
        if (low>=Q35_PC_HOLE_START && low<Q35_PC_HOLE_END) {
            if (entry) { return FALSE; }
#if HV_STOCK_SMP >= 2
        } else if (stock_apstart_leaf(entry,low)) { continue;
#endif
        } else if ((entry&~0x60ull)!=((ram+low)|W01_NX|7)) { return FALSE; }
    }
    for (unsigned gig=0;gig<2;++gig) {
        pd=w01_table(arena,W01PdRam+gig);
        for (unsigned i=0;i<512;++i) {
            UINT64 gpa=(UINT64)(gig*512+i)<<21;
            unsigned n=gig*512+i;
            /* The table of the first block with an image stays linked when that
             * image is void. An image's block has to be split. */
            BOOLEAN pe_owned=!cold && (pd[i]&~0x20ull)==((UINTN)w01_page(arena,StockPePt)|7ull);
            for (UINT64 k=0;k<record->count && k<STOCK_PE_IMAGES;++k)
                if (n>=record->image[k].base>>21 && n<=(record->image[k].end-1)>>21) pe_owned=TRUE;
            UINT64 dp=0;
            for (unsigned wi=0;wi<stock_dxe_window_count;++wi) {
                UINT64 entry=pd[i];
                if ((entry&~0x20ull)==((UINTN)w01_page(arena,stock_dxe_windows[wi].pt)|7ull)) { dp=stock_dxe_windows[wi].pt; break; }
            }
            if (dp) {
                if (!stock_link_owned(pd[i],(UINTN)w01_page(arena,dp))) return FALSE;
                const UINT64 *dpt=w01_table(arena,dp);
                for (unsigned j=0;j<512;++j) {
                    UINT64 pgpa=gpa+(UINT64)j*W01Page;
                    if (!stock_leaf_owned(record,dpt[j],ram+pgpa,pgpa,stock_dxe_is_exec_any(pgpa))) return FALSE;
                }
            } else if (n>=first && n-first<count) { /* leaves checked above */
                if (!stock_link_owned(pd[i],(UINTN)w01_page(arena,StockShadowPt+(n-first)))) { return FALSE; }
            } else if (pe_owned) {
                if (!stock_link_owned(pd[i],(UINTN)w01_page(arena,StockPePt))) return FALSE;
                const UINT64 *ppt=w01_table(arena,StockPePt);
                for (unsigned j=0;j<512;++j) {
                    UINT64 pgpa=gpa+(UINT64)j*W01Page;
                    if (!stock_leaf_owned(record,ppt[j],ram+pgpa,pgpa,FALSE)) return FALSE;
                }
            } else if (!gig && (!i || (i==pei && split))) {
                if (!stock_link_owned(pd[i],(UINTN)w01_page(arena,i?W01ExecPt:W01PtRam))) { return FALSE; }
            } else if ((pd[i]&~0x60ull)!=((ram+gpa)|W01_NX|0x87)) { return FALSE; }
            UINT64 leaf=w01_table(arena,W01PtFlash+gig)[i], frame=(UINTN)w01_page(arena,W01Flash+n);
            UINT64 rights=n<W01VarsBytes/W01Page?7:5;
            if (cold || !stock_xip_frame(W01_FLASH_GPA+n*W01Page)) rights|=W01_NX;
            if ((leaf&~0x60ull)!=(frame|rights)) { return FALSE; }
        }
    }
    const UINT8 *bits=w01_page(arena,W01ExecBits);
    for (unsigned i=split?64:0;i<W01Page;++i) if (bits[i]) { return FALSE; }
    BOOLEAN any=FALSE;
    for (unsigned i=0;i<512;++i) {
        UINT64 entry=w01_table(arena,W01ExecPt)[i];
        if (!split) { if (entry) { return FALSE; } continue; }
        UINT64 gpa=((UINT64)pei<<21)+(UINT64)i*W01Page;
        BOOLEAN exec=(bits[i>>3]&(1u<<(i&7)))!=0;
        if (exec && (gpa<W01PeiFvGpa || gpa>=W01PeiFvGpa+W01PeiFvBytes)) { return FALSE; }
        any|=exec;
        if ((entry&~0x60ull)!=((ram+gpa)|(exec?5ull:W01_NX|7ull))) { return FALSE; }
    }
    return !split || any;
}

/** Number of resumed spurious and unexplained faults; it bounds their serial
 * lines. (The retry record itself is per vCPU: StockVcpu.npf_retry.) */
static UINT64 stock_npf_resumes;
#if HV_STOCK_SMP >= 2
#if HV_DBG_NPT
/** Lines printed about a fault that came again and was answered; they stop at
 * STOCK_NPF_AGAIN_LINES per boot. */
static UINT32 stock_npf_again_lines;
#define STOCK_NPF_AGAIN_LINES 16u
/** Whether one more of these lines may be printed; counts it. Lock held. */
static BOOLEAN stock_npf_again_due(void)
{
    return stock_npf_again_lines<STOCK_NPF_AGAIN_LINES && ++stock_npf_again_lines;
}
#endif

/** One vCPU looks, before an entry, at what its retry record is about. The
 * repeat rule rests on this call (stock_npf_judge()).
 *
 * Call for every entry of a board with several vCPUs, inside the board lock,
 * after the last exit was answered and with the lock not given up since that
 * answer; and again for an entry that was given up before VMRUN. The next fault
 * is then judged against the leaf the vCPU really entered on.
 *
 * The record ends when the guest is no longer at its RIP, or when the last exit
 * was one the guest's instruction caused: a string of port accesses goes on at
 * one RIP. The exits that say nothing about the guest are a nested page fault,
 * the interrupts (EXITCODE 60h to 64h: INTR, NMI, SMI, INIT, VINTR; APM vol. 2,
 * 24593 Rev. 3.46, Table C-1, physical p. 1262) and none at all, ~0, after an
 * entry that was given up. Otherwise the leaf of its address is walked in
 * software in the tables of `arena`, which are the ones the entry uses (the run
 * loop refuses another root). Nothing is changed but *retry.
 * @param vmcb  VMCB of the vCPU, RIP as the entry will use it and EXITCODE of
 *              the last exit.
 * @param epoch the board's epoch of the tables (StockSmpShoot.epoch); it moves
 *              with every change of them and outlives the record.
 * @param vcpu  number of the vCPU. */
static void stock_npf_look(const UINT8 *vmcb, StockArena *arena, StockNpfRetry *retry,
                           const volatile UINT64 *epoch, UINT32 vcpu)
{
    retry->tables=epoch; retry->looked=*epoch; retry->vcpu=vcpu;
    if (!retry->pending) return;
    const UINT64 last=FIELD(const UINT64,ExitCode);
    if (FIELD(const UINT64,Rip)!=retry->rip ||
        (last!=STOCK_NPF_EXITCODE && last!=~0ull && (last<0x60 || last>0x64))) { retry->pending=0; return; }
    const StockNptPool tables={w01_table(arena,0),(UINTN)arena,W01Flash,W01Flash};
    const StockNptLookup leaf=stock_npt_lookup(&tables,(UINTN)w01_page(arena,Pml4),retry->gpa,stock_npt_mtrr.phys_bits);
    retry->entry=stock_npf_leaf(&leaf.rights);
    retry->granted|=retry->entry;
}

/** The fields a line about a nested fault gets on a board with several vCPUs:
 * for a fault that came again `:N=<reports in a row>:SEEN=<the last four of
 * them, four digits each, the latest last>` (stock_npf_judge()), then
 * `:V=<vCPU>`. */
static void stock_npf_line_record(const StockNpfRetry *retry)
{
    if (retry->reports>1) {
        stock_uart(":N="); stock_uart_hex(retry->reports);
        stock_uart(":SEEN="); stock_uart_hex(retry->seen);
    }
    stock_uart(":V="); stock_uart_hex(retry->vcpu);
}
#endif

/** Classify the fresh #VMEXIT(NPF) in the VMCB before any page owner sees
 * it (AMD64 APM Vol. 2 §15.25.7; classes in stock_npt_fault.h).
 *
 * Views: the installed table is walked in software from N_CR3 through
 * table pages inside the control arena only; host policy comes from the
 * view bound by stock_npt_bind. A present leaf must name exactly the frame
 * policy assigns to the faulting page; any other frame, a private one
 * included, makes the table unreadable for the classifier (host_terminal).
 * A write to ROM is a device operation.
 *
 * @param vmcb host-virtual VMCB page of the stopped vCPU; EXITCODE must be
 *        400h. EXITINFO2 is a guest-physical address, RIP guest-virtual.
 * @param arena base of the control arena that holds the installed tables.
 * @param retry retry record of that vCPU (StockVcpu.npf_retry): read and
 *        written by the classifier, never NULL. A fault of one vCPU never
 *        reads the record of another. On a board with several vCPUs
 *        stock_npf_look() keeps it up to date before every entry.
 * @param done set FALSE when the owners of the page must now decide
 *        (cache_miss, device): the caller continues with its handlers,
 *        which may still refuse. Set TRUE otherwise.
 * @return with *done TRUE: NULL = resume the guest (a first spurious
 *         fault, unchanged; a first unexplained fault, after requesting a
 *         flush), or a terminal reason. Nothing is mapped, widened or
 *         retired here. One "HV:NPF:CLASS=" line per terminal verdict, in
 *         every build: it is a stop line. "HV:NPT:RETRY:" for the first
 *         sixteen resumes (HV_DBG_NPT). With several vCPUs these lines end in
 *         the fields of stock_npf_line_record(), and "HV:NPT:AGAIN:" tells
 *         about the first faults that came again and were answered, whoever
 *         answers them (HV_DBG_NPT). */
#if HV_DBG_NPT
#define STOCK_NPF_LINE_DUE(resume) (!(resume) || stock_npf_resumes++<16)
#define STOCK_NPF_LINE_PREFIX(resume) ((resume)?"HV:NPT:RETRY:CLASS=":"HV:NPF:CLASS=")
#else
#define STOCK_NPF_LINE_DUE(resume) (!(resume))
#define STOCK_NPF_LINE_PREFIX(resume) "HV:NPF:CLASS="
#endif
#if HV_STOCK_SMP >= 2
#define STOCK_NPF_STOP_CACHE_MISS "NPF NOT GRANTED REPEAT" /* the page's owner answered and did not grant */
#else
#define STOCK_NPF_STOP_CACHE_MISS "NPF CACHE MISS"
#endif
static const char *stock_npf_gate(UINT8 *vmcb, StockArena *arena, StockNpfRetry *retry, BOOLEAN *done)
{
    static const char *const stop[StockNpfClassCount]={
        "NPF GUEST DENIED","NPF GUEST MISCONFIGURATION",STOCK_NPF_STOP_CACHE_MISS,"NPF HOST DENIED",
        "NPF HOST TERMINAL","NPF SPURIOUS REPEAT","NPF DEVICE","NPF UNEXPLAINED REPEAT"};
    *done=TRUE;
    if (!vmcb || !arena || !stock_npt_view_ready) return "NPT VIEW";
    StockNpfInput in;
    volatile UINT8 *zero=(volatile UINT8 *)&in;
    for (UINTN i=0;i<sizeof(in);++i) zero[i]=0;
    in.exitcode=FIELD(UINT64,ExitCode); in.info1=FIELD(UINT64,Info1);
    in.info2=FIELD(UINT64,Info2); in.rip=FIELD(UINT64,Rip);
    const UINT64 page=in.info2&~0xfffull;
    const StockNptPool tables={w01_table(arena,0),(UINTN)arena,W01Flash,W01Flash};
    StockNptLookup leaf={{0,0,0,0,0,0},0,0};
    if (FIELD(UINT64,NpEnable)==1 && FIELD(UINT64,NestedCr3)==(UINTN)w01_page(arena,Pml4))
        leaf=stock_npt_lookup(&tables,FIELD(UINT64,NestedCr3),in.info2,stock_npt_mtrr.phys_bits);
    const StockNptExtent *e=stock_npt_extent(&stock_npt_view,page,W01Page);
    const BOOLEAN foreign=leaf.rights.walked && leaf.rights.present &&
                          (!e || leaf.frame!=e->hpa+(page-e->gpa));
    in.installed=leaf.rights;
    if (foreign) in.installed.walked=0;
    in.kind=stock_npt_kind(&stock_npt_view,page);
    in.host.walked=1;
    if (e) { in.host.present=1; in.host.user=1; in.host.write=e->write; in.host.exec=e->exec; }
    if (e && e->rom && (in.info1&STOCK_NPF_RW)) in.kind=StockGpaDevice;
    const StockNpfVerdict v=stock_npf_classify(&in,retry);
#if HV_STOCK_SMP >= 2 && HV_DBG_NPT
    if (retry->reports>1 && v.outcome!=StockNpfTerminal && stock_npf_again_due()) {
        stock_uart("HV:NPT:AGAIN:GPA="); stock_uart_hex(in.info2);
        stock_uart(":RIP="); stock_uart_hex(in.rip);
        stock_npf_line_record(retry);
        stock_uart("\r\n");
    }
#endif
    if (v.outcome==StockNpfMaterialize || v.outcome==StockNpfEmulate) { *done=FALSE; return NULL; }
    const BOOLEAN resume=v.outcome==StockNpfResume || v.outcome==StockNpfFlushResume;
    if (v.outcome==StockNpfFlushResume) stock_npt_flush(vmcb);
    if (STOCK_NPF_LINE_DUE(resume)) {
        stock_uart(STOCK_NPF_LINE_PREFIX(resume)); stock_uart(stock_npf_class_name(v.cls));
        stock_uart(":GPA="); stock_uart_hex(in.info2);
        stock_uart(":RIP="); stock_uart_hex(in.rip);
        stock_uart(":INFO="); stock_uart_hex(in.info1);
        stock_uart(":LEAF="); stock_uart_hex(leaf.shift);
        stock_uart(":FRAME="); stock_uart_hex(leaf.frame);
        stock_uart(":FOREIGN="); stock_uart_hex(foreign);
#if HV_STOCK_SMP >= 2
        if (retry->tables) stock_npf_line_record(retry);
#endif
        stock_uart("\r\n");
    }
    return resume ? NULL : stop[v.cls];
}

#endif
