#ifndef HV_W01_MEMORY_H
#define HV_W01_MEMORY_H

#ifdef HV_STOCK_DRAM
#include "q35_low_ram.h"
#endif
#ifdef HV_STOCK_UEFI
#if !defined(HV_STOCK_DRAM) || defined(HV_W01)
#error Stock PEI page transitions are separate from the W01 diagnostic
#endif
#include "hv_sha256.h"
#include "stock_pei_ports.h"
#endif

#define W01_FLASH_GPA 0xffc00000u
#define W01_CODE_GPA  0xffc84000u
#define W01_RESET_GPA 0xfffffff0u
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
 *  On refusal leave the map unchanged. Success requests a full flush on
 *  next VMRUN (AMD APM Vol. 2 §§15.16, 15.25 and Appendix B).
 */
static BOOLEAN w01_seal_exec_page(UINT8 *vmcb, const W01ExecPagePin *pin)
{
    if (!vmcb || !pin || (pin->gpa & (W01Page-1)) ||
        pin->gpa < W01PeiFvGpa || pin->gpa >= W01PeiFvGpa+W01PeiFvBytes)
        return FALSE;
    if (FIELD(UINT64,NpEnable)!=1 ||
        FIELD(UINT64,NestedCr3)!=(UINTN)w01_page(vmcb,Pml4))
        return FALSE;
    UINT64 backing, window_pa;
    const UINT64 window = pin->gpa & ~((UINT64)0x200000-1);
    if (!q35_low_ram_span(&stock_ram,pin->gpa,W01Page,&backing) ||
        !q35_low_ram_span(&stock_ram,window,0x200000,&window_pa) ||
        (window_pa&0x1fffff))
        return FALSE;

    UINT64 *pml4=w01_table(vmcb,Pml4), *pdpt=w01_table(vmcb,W01Pdpt);
    UINTN gig=(UINTN)(window>>30), pde_index=(UINTN)((window>>21)&511);
    if (gig>=2 || (pml4[0]&~0x20ull)!=((UINTN)w01_page(vmcb,W01Pdpt)|7ull) ||
        (pdpt[gig]&~0x20ull)!=((UINTN)w01_page(vmcb,W01PdRam+gig)|7ull))
        return FALSE;
    UINT64 *pd=w01_table(vmcb,W01PdRam+gig), entry=pd[pde_index];
    UINT64 *pt=w01_table(vmcb,W01ExecPt);
    UINT8 *bitmap=w01_page(vmcb,W01ExecBits);
    UINTN target=(UINTN)((pin->gpa-window)/W01Page);
    UINT8 mask=(UINT8)(1u<<(target&7));
    UINT8 *target_bits=&bitmap[target>>3];
    BOOLEAN first=(entry&0x80)!=0;

    if (first) {
        if ((entry&~0x60ull)!=(window_pa|W01_NX|0x87)) return FALSE;
        for (UINTN i=0;i<512;++i) if (pt[i]) return FALSE;
        for (UINTN i=0;i<W01Page;++i) if (bitmap[i]) return FALSE;
    } else {
        if ((entry&~0x20ull)!=((UINTN)w01_page(vmcb,W01ExecPt)|7ull)) return FALSE;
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
    if (first) pd[pde_index]=(UINTN)w01_page(vmcb,W01ExecPt)|7ull;
    FIELD(UINT8,TlbControl)=1;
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
 * address or NULL; never dereference a table-supplied PA. */
static UINT8 *stock_ram_write_at(UINT8 *vmcb, UINT64 gpa)
{
    UINT64 pa;
    if (!vmcb || !q35_low_ram_span(&stock_ram,gpa,1,&pa) || FIELD(UINT64,NpEnable)!=1 ||
        FIELD(UINT64,NestedCr3)!=(UINTN)w01_page(vmcb,Pml4)) return NULL;
    UINTN gig=(UINTN)(gpa>>30), directory=(UINTN)((gpa>>21)&511);
    UINTN index=(UINTN)((gpa>>12)&511), pdpage=W01PdRam+gig;
    if ((w01_table(vmcb,Pml4)[0]&~0x20ull)!=((UINTN)w01_page(vmcb,W01Pdpt)|7ull) ||
        (w01_table(vmcb,W01Pdpt)[gig]&~0x20ull)!=((UINTN)w01_page(vmcb,pdpage)|7ull))
        return NULL;
    UINT64 entry=w01_table(vmcb,pdpage)[directory];
    BOOLEAN pei_window=(gpa>>21)==(W01PeiFvGpa>>21);
    if (pei_window && (w01_page(vmcb,W01ExecBits)[index>>3]&(1u<<(index&7)))) return NULL;
    UINT64 base=w01_table(vmcb,StockShadowInfo)[0];
    if (base && (!stock_valid_shadow_base(base) || (gpa>=base && gpa-base<0x8000))) return NULL;
    BOOLEAN near_shadow=base && (gpa>>21)>=(base>>21) && (gpa>>21)<=((base+0x7fff)>>21);
    if (entry&0x80) {
        if (near_shadow || gpa<0x200000 || (entry&~0x60ull)!=((pa&~0x1fffffull)|W01_NX|0x87))
            return NULL;
    } else {
        UINTN pt=pei_window?W01ExecPt:W01PtRam;
        if (near_shadow) pt=StockShadowPt+(UINTN)((gpa>>21)-(base>>21));
        else if (gpa>=0x200000 && !pei_window) {
            UINT64 want=(UINT64)(UINTN)w01_page(vmcb,StockPePt);
            pt=StockPePt;
            if ((entry&~0x20ull)!=(want|7ull)) {
                BOOLEAN found=FALSE;
                /* Lazy DXE windows may host guest page-table pages. Accept
                 * any dedicated DXE table that this board itself allocated. */
                for (UINTN ti=StockDxePt; ti<StockDxePool+StockDxePoolPages; ++ti) {
                    if ((entry&~0x20ull)==((UINT64)(UINTN)w01_page(vmcb,ti)|7ull)) { pt=ti; found=TRUE; break; }
                }
                if (!found) return NULL;
            }
        }
        if ((entry&~0x20ull)!=((UINT64)(UINTN)w01_page(vmcb,pt)|7ull) ||
            (w01_table(vmcb,pt)[index]&~(W01_NX|0x60ull))!=((pa&~0xfffull)|7ull))
            return NULL;
    }
    return (UINT8 *)(UINTN)pa;
}

/** Write one FIFO byte at an already write-translated L2 GPA. No device or
 * memory effect on refusal; the caller owns instruction retirement. */
static BOOLEAN stock_fw_cfg_input_gpa(UINT8 *vmcb, StockPeiPorts *board, UINT64 gpa)
{
    if (!board || board->ram!=&stock_ram) return FALSE;
    UINT8 *destination=stock_ram_write_at(vmcb,gpa);
    return destination && stock_fw_cfg_input(board,stock_store_byte,destination);
}
#endif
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
