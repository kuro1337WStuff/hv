#ifndef HV_W01_MEMORY_H
#define HV_W01_MEMORY_H

#define W01_FLASH_GPA 0xffc00000u
#define W01_CODE_GPA  0xffc84000u
#define W01_RESET_GPA 0xfffffff0u
#define W01_NX (1ull<<63)
/* edk2-stable202611 OvmfPkg/Include/Fdf/{OvmfPkgDefines,MemFd}.fdf.inc:
 * 0x800000-0x806000 early page tables, 0x80b000 work area, 0x814000-
 * 0x820000 SEC/PEI temporary RAM. No identity mapping to these host frames. */
enum { W01Page=4096, W01RamGpa=0x800000, W01RamPages=0x20,
       W01VarsBytes=0x84000, W01CodeBytes=0x37c000,
       W01HostGdt=Pml4+1, W01ExtHost, W01Pdpt, /* use spare fixed-layout pages */
#ifdef HV_STOCK_DRAM
       W01PdRam=Pages, W01PtRam=W01PdRam+2, W01PdFlash, W01PtFlash,
       W01Flash=W01PtFlash+2,
#else
       W01PdRam=Pages, W01PtRam, W01PdFlash, W01PtFlash,
       W01Ram=W01PtFlash+2, W01Flash=W01Ram+W01RamPages,
#endif
       StandaloneGuestPages=W01Flash+(W01VarsBytes+W01CodeBytes)/W01Page };
_Static_assert(W01CodeBytes+W01VarsBytes==0x400000 && EFI_PAGE_SIZE==W01Page,
               "split flash geometry");
static UINT8 *w01_page(UINT8 *base, UINTN n) { return base+n*W01Page; }

static UINT8 *w01_scratch(UINT8 *base)
{
#ifdef HV_STOCK_DRAM
    (void)base;
    return (UINT8 *)(UINTN)(stock_ram.backing_pa + W01RamGpa);
#else
    return w01_page(base,W01Ram);
#endif
}

static UINT64 *w01_table(UINT8 *base, UINTN n) { return (UINT64 *)w01_page(base,n); }
static void w01_link(UINT8 *base, UINTN parent, UINTN i, UINTN child)
{
    w01_table(base,parent)[i]=(UINTN)w01_page(base,child)|7;
}
static void w01_memory(UINT8 *base)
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
#else
    w01_link(base,W01Pdpt,0,W01PdRam);
    w01_link(base,W01PdRam,W01RamGpa>>21,W01PtRam);
    UINT8 *scratch=w01_scratch(base);
    for (UINTN i=0;i<W01RamPages;++i)
        w01_table(base,W01PtRam)[i]=(UINTN)w01_page(scratch,i)|7|W01_NX;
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
static volatile UINT64 *w01_code_leaf(UINT8 *base, UINT32 pc)
{
    UINT32 index=(pc-W01_FLASH_GPA)/W01Page;
    return &w01_table(base,W01PtFlash+index/512)[index%512];
}
/* Independent of EXITINFO2. Admit only the pin's non-CoCo four-level
 * identity mapping with 2 MiB leaves, not an arbitrary page-table walker.
 * Do not dereference a guest-provided frame as a host address. */
static BOOLEAN w01_identity(UINT8 *vmcb, UINT64 va)
{
    if (va>0xffffffffull) return FALSE;
    if (!(FIELD(UINT64,Cr0)&(1ull<<31))) return TRUE;
    if (!(FIELD(UINT64,Cr0)&1) || !(FIELD(UINT64,GuestEfer)&(1u<<10)) ||
        (FIELD(UINT64,Cr4)&((1u<<12)|(1u<<5)))!=(1u<<5) || FIELD(UINT64,Cr3)!=W01RamGpa)
        return FALSE;
    UINTN gig=(UINTN)(va>>30);
    UINT8 *scratch=w01_scratch(vmcb);
    UINT64 root=w01_table(scratch,0)[0];
    UINT64 pdpt=w01_table(scratch,1)[gig];
    UINT64 pd=w01_table(scratch,2+gig)[(va>>21)&511];
    return (root&~0x60ull)==((W01RamGpa+0x1000u)|3u) &&
           (pdpt&~0x60ull)==((W01RamGpa+(2+gig)*W01Page)|3u) &&
           (pd&~0x60ull)==((va&0xffe00000ull)|0x83u);
}
static BOOLEAN w01_pc(UINT8 *vmcb, UINT32 *pc)
{
    UINT64 ip=FIELD(UINT64,Rip), cs=FIELD(UINT64,Cs+8);
    if (ip>0xffffffffull || cs>0xffffffffull || !w01_identity(vmcb,cs+ip) ||
        cs+ip<W01_CODE_GPA) return FALSE;
    *pc=(UINT32)(cs+ip);
    return TRUE;
}
static BOOLEAN w01_fetch(UINT8 *vmcb, UINT32 expected)
{
    UINT32 actual;
    UINT64 raw=FIELD(UINT64,Info2);
    return FIELD(UINT64,ExitCode)==0x400 &&
           (FIELD(UINT64,Info1)&~4ull)==((1ull<<32)|0x11) && w01_pc(vmcb,&actual) &&
           actual==expected && (raw==expected || raw==(expected&~0xfffu)) &&
           (*w01_code_leaf(vmcb,expected)&(W01_NX|7))==(W01_NX|5);
}
#endif
