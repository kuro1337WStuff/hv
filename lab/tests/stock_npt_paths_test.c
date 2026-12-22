/* Host test of the stock guest's live NPT paths (Windows host only: it
 * reserves 2 GiB of address space for the guest DRAM model and commits the
 * few pages it touches). No EDK2, SVM, MSR or VM: CPUID and RDMSR of the
 * policy bind are replaced by a model.
 *
 * Covers: the cold map built from the MTRR/ownership plan; every
 * permission-narrowing path of w01_memory.h and stock_dxe_admit.h leaves a
 * flush request (03h with FlushByAsid, else 01h) in the VMCB before it
 * returns; no leaf ever names a control-arena frame, also after lazy
 * edits; the fault gate (spurious, unexplained, foreign frame, denied,
 * dispatch); whole-span guest copies and the 1 GiB guest leaf.
 * The VMCB is not a page of the control arena: every owner must reach the
 * tables through the arena base alone, and the arena's first page, poisoned,
 * must stay as it was.
 * Not driven here: stock_activate_pei (needs the VMware CPUID signature and
 * a PEI HOB list) and the paths of files other owners hold.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_npt_paths_test.c
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <intrin.h>
/* windows.h is not included: its BOOLEAN is not the firmware's. */
__declspec(dllimport) void *__stdcall VirtualAlloc(void *address, size_t bytes,
                                                   unsigned long type, unsigned long protect);
enum { MEM_COMMIT=0x1000, MEM_RESERVE=0x2000, PAGE_NOACCESS=1, PAGE_READWRITE=4 };

#define HV_STANDALONE_L2 1
#define HV_STOCK_UEFI 1
#define HV_STOCK_DRAM 1
#define EFI_PAGE_SIZE 4096
#define FALSE 0
#define TRUE 1
typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef uintptr_t UINTN;
typedef int BOOLEAN;

/* Model of the processor the policy is bound on. */
static struct {
    BOOLEAN mtrr, flush_by_asid;
    UINT64 uc_megabyte; /* system-physical base of one UC megabyte inside WB, or 0 */
} cpu;
static void test_cpuid(int r[4], int leaf)
{
    r[0]=r[1]=r[2]=r[3]=0;
    if (leaf==1) r[3]=cpu.mtrr?1<<12:0;
    if ((unsigned)leaf==0x80000008u) r[0]=48;
    if ((unsigned)leaf==0x8000000au) { r[1]=0x8000; r[3]=1|(cpu.flush_by_asid?1<<6:0); }
    if ((unsigned)leaf==0x80000001u) r[3]=1<<26;
}
static UINT64 test_rdmsr(UINT32 index)
{
    const UINT64 field=0x0000fffffffff000ull;
    switch (index) {
    case 0xfe: return 0x508;                        /* VCNT 8, FIX */
    case 0x2ff: return 0xc00;                       /* E, FE, default UC */
    case 0x200: return 6;                           /* WB, base 0 */
    case 0x201: return 0x800;                       /* valid, empty mask: everything */
    case 0x202: return cpu.uc_megabyte;             /* UC */
    case 0x203: return cpu.uc_megabyte ? ((~0xfffffull&field)|0x800) : 0;
    default: return 0;
    }
}
#define STOCK_NPT_RDMSR(index) test_rdmsr((UINT32)(index))
#define STOCK_NPT_CPUID(regs,leaf) test_cpuid(regs,leaf)

#include "../../firmware/fixed_vmcb.h"
#include "../../firmware/q35_low_ram.h"
#include "../../firmware/hv_sha256.h"
static Q35LowRam stock_ram;
#include "../../firmware/w01_memory.h"
#include "../../firmware/stock_npt_ownership.h"
static StockNpfRetry stock_npf_retry; /* the one vCPU's retry record (StockVcpu.npf_retry) */
#include "../../firmware/stock_data_walk.h"
#include "../../firmware/stock_dxe_admit.h"
static StockLazyLast vlazy; /* the one vCPU's lazy-owner record (StockVcpu.lazy) */

static char serial[4096];
static void stock_uart(const char *s)
{
    const size_t used=strlen(serial), more=strlen(s);
    if (used+more<sizeof serial) memcpy(serial+used,s,more+1);
}
static void stock_uart_hex(UINT64 v) /* upper-case hex, no leading zeros (the test's own format) */
{
    char b[17]; int n=16;
    b[16]=0;
    do { b[--n]="0123456789ABCDEF"[v&15]; v>>=4; } while (v);
    stock_uart(b+n);
}

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)

static _Alignas(4096) UINT64 arena[StandaloneGuestPages][512];
static StockArena *const ctl=(StockArena *)arena; /* the control arena */
static _Alignas(4096) UINT8 vcpu_vmcb[4096];
static UINT8 *const vmcb=vcpu_vmcb;     /* the VMCB of the vCPU: no arena page */
static UINT8 *dram; /* host address of guest-physical 0 */
enum { Poison=0xe7 };                   /* fills arena page Vmcb, which no call here owns */
static int poison_kept(void)
{
    for (unsigned i=0;i<4096;++i) if (w01_page(ctl,Vmcb)[i]!=Poison) return 0;
    return 1;
}

/* Commit and return the host bytes behind a guest-physical range. */
static UINT8 *ram(UINT64 gpa, UINT64 bytes)
{
    UINT8 *p=dram+gpa;
    return VirtualAlloc(p,(size_t)bytes,MEM_COMMIT,PAGE_READWRITE) ? p : NULL;
}
static StockNptLookup look(UINT64 gpa)
{
    const StockNptPool pool={w01_table(ctl,0),(UINTN)ctl,W01Flash,W01Flash};
    return stock_npt_lookup(&pool,(UINTN)w01_page(ctl,Pml4),gpa,48);
}
static UINT8 tlb(void) { return FIELD(UINT8,TlbControl); }
static UINT64 table_hash(void)
{
    UINT64 h=1469598103934665603ull;
    for (UINTN p=Pml4;p<W01Flash;++p) for (unsigned i=0;i<512;++i) h=(h^arena[p][i])*1099511628211ull;
    return h;
}

/* Every reachable leaf names guest DRAM or a flash frame; every table is a
 * control-arena page; nothing else, in particular no control-arena frame,
 * is visible to the guest. */
static int reachable(const UINT64 *table, unsigned shift)
{
    const UINT64 base=(UINTN)ctl, flash=(UINTN)w01_page(ctl,W01Flash);
    for (unsigned i=0;i<512;++i) {
        const UINT64 entry=table[i], frame=entry&0x000ffffffffff000ull;
        if (!(entry&1)) continue;
        if (shift>12 && !(entry&0x80)) {
            if (frame<base+Pml4*4096ull || frame>=flash ||
                reachable((const UINT64 *)(UINTN)frame,shift-9)) return 1;
            continue;
        }
        const UINT64 bytes=1ull<<shift;
        if (!((frame>=stock_ram.backing_pa && frame+bytes<=stock_ram.backing_pa+Q35_LOW_DRAM_BYTES) ||
              (frame>=flash && frame+bytes<=flash+(UINT64)(W01VarsBytes+W01CodeBytes)))) return 1;
    }
    return 0;
}
static int no_private_leaf(void) { return reachable(w01_table(ctl,Pml4),39); }

/* Rights of the 512 pages of one 2 MiB block, to detect a narrowing edit
 * independently of the code under test. */
typedef struct { UINT8 present, write, exec; UINT64 frame; } Snap;
static Snap before[512];
static void snapshot(UINT64 block, Snap *out)
{
    for (unsigned i=0;i<512;++i) {
        const StockNptLookup l=look(block+i*4096ull);
        out[i].present=l.rights.present; out[i].write=l.rights.present && l.rights.write;
        out[i].exec=l.rights.present && l.rights.exec; out[i].frame=l.frame;
    }
}
static BOOLEAN narrowed(UINT64 block)
{
    static Snap after[512];
    snapshot(block,after);
    for (unsigned i=0;i<512;++i)
        if (before[i].present && (!after[i].present || (before[i].write && !after[i].write) ||
            (before[i].exec && !after[i].exec) || before[i].frame!=after[i].frame)) return TRUE;
    return FALSE;
}

static int cold(void)
{
    memset(arena,0,sizeof arena); serial[0]=0;
    memset(w01_page(ctl,Vmcb),Poison,W01Page);
    memset(vcpu_vmcb,0,sizeof vcpu_vmcb);
    stock_dxe_registry_count=0; stock_dxe_deferred_count=0;
    memset(&stock_npf_retry,0,sizeof stock_npf_retry); stock_npf_resumes=0;
    CHECK(q35_low_ram_bind(&stock_ram,(UINTN)dram,Q35_LOW_DRAM_BYTES));
    w01_memory(ctl);
    FIELD(UINT64,NpEnable)=1;
    FIELD(UINT64,NestedCr3)=(UINTN)w01_page(ctl,Pml4);
    return 0;
}
/* A fresh #VMEXIT(NPF) of a 64-bit CPL 0 guest; the run loop has cleared
 * the previous flush request after the last entry. */
static void fault(UINT64 info1, UINT64 gpa, UINT64 rip)
{
    FIELD(UINT64,ExitCode)=0x400; FIELD(UINT64,Info1)=info1; FIELD(UINT64,Info2)=gpa;
    FIELD(UINT64,Rip)=rip; FIELD(UINT8,0x4cb)=0; FIELD(UINT16,Cs+2)=0x29b;
    FIELD(UINT64,Cr0)=0x80000011ull; FIELD(UINT64,GuestEfer)=(1u<<12)|(1u<<10)|(1u<<8);
    FIELD(UINT64,Cr4)=0x20; FIELD(UINT64,Flags)=2; FIELD(UINT64,Dr7)=0x400; FIELD(UINT64,0x68)=0;
    FIELD(UINT8,TlbControl)=0; serial[0]=0;
}

#define FINAL (1ull<<32)
#define EXEC_FAULT (FINAL|0x15)   /* P, US, ID */
#define WRITE_FAULT (FINAL|0x7)   /* P, RW, US */

/* A store through PT[510] replaces both its own slot and the translation
 * for the next chunk. Neither re-walking nor setting A/D after copying is
 * safe. Use fresh tables so any premature A/D update is visible. */
static int copy_span_controls(void)
{
    const UINT64 t=0x11000000, data=0x11010000, va=0x5feff0;
    UINT64 *tables=(UINT64 *)ram(t,4*W01Page);
    UINT8 *dst=ram(data,17*W01Page);
    static UINT64 saved[4*512];
    static UINT8 src[STOCK_GUEST_COPY_MAX], out[STOCK_GUEST_COPY_MAX];
    CHECK(tables && dst);
    UINT64 *pdpt=tables+512, *pd=pdpt+512, *pt=pd+512;
    memset(tables,0,sizeof saved);
    memset(dst,0x5a,17*W01Page);
    FIELD(UINT64,Cr3)=t;
    tables[0]=(t+0x1000)|7; pdpt[0]=(t+0x2000)|7; pd[2]=(t+0x3000)|7;
    pt[510]=(t+0x3000)|7;
    memset(src,0,sizeof src);
    for (unsigned i=16;i<sizeof src;++i) src[i]=(UINT8)(i*13+7);

    /* A late guest permission denial or sealed NPT leaf must preserve the
     * entire PT (also the first destination), all ancestor A/D and data. */
    const UINT64 sealed=W01PeiFvGpa+0x2000;
    UINT8 *rx=ram(sealed,16), original[16];
    CHECK(rx);
    memcpy(original,rx,sizeof original);
    const UINT64 denied[]={data|5,sealed|7};
    for (unsigned i=0;i<sizeof denied/sizeof denied[0];++i) {
        pt[511]=denied[i];
        memcpy(saved,tables,sizeof saved);
        CHECK(!stock_guest_copy(vmcb,ctl,va,src,32,TRUE));
        CHECK(!memcmp(saved,tables,sizeof saved) && !memcmp(original,rx,sizeof original));
        for (unsigned j=0;j<16;++j) CHECK(dst[j]==0x5a);
    }
    pt[511]=data|7;
    CHECK(stock_guest_copy(vmcb,ctl,va,src,32,TRUE));
    CHECK(!memcmp(&pt[510],src,16) && !memcmp(dst,src+16,16) && dst[16]==0x5a);
    CHECK(tables[0]==((t+0x1000)|0x27) && pdpt[0]==((t+0x2000)|0x27) &&
          pd[2]==((t+0x3000)|0x27));

    /* Maximum unaligned copy: exactly one byte on page 17. With that
     * page absent, neither direction may modify even the first byte. */
    tables[0]&=~0x20ull; pdpt[0]&=~0x20ull; pd[2]&=~0x20ull;
    for (unsigned i=0;i<16;++i) pt[i]=(data+i*W01Page)|7;
    memset(dst,0x5a,17*W01Page);
    memset(out,0x33,sizeof out);
    memcpy(saved,tables,sizeof saved);
    CHECK(!stock_guest_copy(vmcb,ctl,0x400001,src,sizeof src,TRUE));
    CHECK(!stock_guest_copy(vmcb,ctl,0x400001,out,sizeof out,FALSE));
    CHECK(!memcmp(saved,tables,sizeof saved));
    for (unsigned i=0;i<sizeof out;++i) CHECK(out[i]==0x33 && dst[i+1]==0x5a);

    pt[16]=(data+16*W01Page)|7;
    CHECK(stock_guest_copy(vmcb,ctl,0x400001,src,sizeof src,TRUE));
    CHECK(dst[0]==0x5a && !memcmp(dst+1,src,sizeof src) && dst[1+sizeof src]==0x5a);
    for (unsigned i=0;i<17;++i) CHECK(pt[i]==((data+i*W01Page)|0x67));
    memcpy(tables,saved,sizeof saved);
    pt[16]=(data+16*W01Page)|7;
    memcpy(saved,tables,sizeof saved);
    CHECK(stock_guest_copy(vmcb,ctl,0x400001,out,sizeof out,FALSE));
    CHECK(!memcmp(src,out,sizeof src) && !memcmp(saved,tables,sizeof saved));
    return 0;
}

static int run(BOOLEAN flush_by_asid)
{
    const UINT8 want=(UINT8)(flush_by_asid?3:1);
    const UINT64 back=(UINTN)dram, W=0x1000000, W2=0x2000000;
    BOOLEAN done; const char *stop; UINT64 hash;
    cpu.mtrr=TRUE; cpu.flush_by_asid=flush_by_asid; cpu.uc_megabyte=0;

    /* Cold map, one memory type: 1023 leaves of 2 MiB, the low 2 MiB in
     * 4 KiB leaves without the legacy hole, flash in 4 KiB leaves. */
    CHECK(!cold() && stock_npt_view_ready && stock_npt_owned(vmcb,ctl,TRUE) && !no_private_leaf());
    CHECK(strstr(serial,"HV:NPT:PLAN:L2M=3FF:L4K=1A0:") && stock_npt_tlb.flush_by_asid==flush_by_asid);
    CHECK(look(0x200000).shift==21 && look(0x200000).frame==back+0x200000);
    CHECK(look(0x7fe00000).shift==21 && look(0x1000).shift==12 && !look(0xa0000).rights.present);
    CHECK(!look(0x80000000ull).rights.present && !look(0xfee00000ull).rights.present);
    CHECK(look(0xffc00000ull).shift==12 && look(0xffc00000ull).frame==(UINTN)w01_page(ctl,W01Flash));
    CHECK(look(0xffc00000ull).rights.write && !look(0xffc00000ull).rights.exec);
    CHECK(!look(0xfffcc000ull).rights.write && !look(0xfffcc000ull).rights.exec); /* cold: all NX */

    /* One UC megabyte under the block at guest 1 GiB: that block, and only
     * that block, is built from 4 KiB leaves in a pool table. */
    cpu.uc_megabyte=back+0x40100000ull;
    CHECK(!cold() && stock_npt_owned(vmcb,ctl,TRUE) && !no_private_leaf());
    CHECK(strstr(serial,"HV:NPT:PLAN:L2M=3FE:L4K=3A0:"));
    CHECK(look(0x40000000).shift==12 && look(0x401ff000).shift==12 && look(0x40200000).shift==21);
    CHECK(look(0x3fe00000).shift==21 && look(0x40100000).frame==back+0x40100000ull);
    CHECK(stock_dxe_window_find(0x40000000)==StockDxePool && stock_dxe_window_count==1);
    /* MTRRs not reported: memory types unknown, so no DRAM is mapped and
     * both the cold audit and the fault gate refuse. */
    cpu.mtrr=FALSE; cpu.uc_megabyte=0;
    CHECK(!cold() && !stock_npt_view_ready && !stock_npt_owned(vmcb,ctl,TRUE));
    CHECK(strstr(serial,"HV:NPT:REFUSED:") && !look(0x200000).rights.present);
    fault(EXEC_FAULT,0x200000,0x200000);
    stop=stock_npf_gate(vmcb,ctl,&stock_npf_retry,&done); CHECK(done && stop && !strcmp(stop,"NPT VIEW"));
    cpu.mtrr=TRUE;
    CHECK(!cold());

    /* Narrowing paths. Each must leave the flush request in the VMCB. */
    /* 1. First execute fault in a 2 MiB block: the leaf is split, one page
     *    becomes read+execute, the others stay writable and NX. */
    snapshot(W,before); fault(EXEC_FAULT,W+0x3000,0xfffff80000003000ull);
    CHECK(stock_lazy_exec_page(vmcb,ctl,&vlazy) && narrowed(W) && tlb()==want);
    CHECK(look(W+0x3000).shift==12 && !look(W+0x3000).rights.write && look(W+0x3000).rights.exec);
    CHECK(look(W+0x4000).rights.write && !look(W+0x4000).rights.exec && !no_private_leaf());
    /* The image-window store resolver over the same block: the data page is a
     * target, the executable one is not. */
    CHECK(stock_dxe_ram_write_at(vmcb,ctl,W+0x4000)==(UINT8 *)(UINTN)(back+W+0x4000));
    CHECK(!stock_dxe_ram_write_at(vmcb,ctl,W+0x3000));
    /* 2. Execute fault on a 4 KiB leaf of an existing table. */
    snapshot(W,before); fault(EXEC_FAULT,W+0x5000,0xfffff80000005000ull);
    CHECK(stock_lazy_exec_page(vmcb,ctl,&vlazy) && narrowed(W) && tlb()==want && !look(W+0x5000).rights.write);
    /* 3. Image data write: execute is taken away again (RW + NX). */
    snapshot(W,before); fault(WRITE_FAULT,W+0x5000,0xfffff80000003010ull);
    CHECK(stock_dxe_write_page(vmcb,ctl,W+0x5000,&vlazy) && narrowed(W) && tlb()==want);
    CHECK(look(W+0x5000).rights.write && !look(W+0x5000).rights.exec);
    /* 4. Lazy write on an executable page (base behaviour: it ends writable
     *    and executable). Nothing is taken away; the flush is requested anyway. */
    snapshot(W,before); fault(WRITE_FAULT,W+0x3000,0xfffff80000003010ull);
    CHECK(stock_lazy_write_page(vmcb,ctl,&vlazy) && !narrowed(W) && tlb()==want);
    CHECK(look(W+0x3000).rights.write && look(W+0x3000).rights.exec && !no_private_leaf());
    /* 5. A block rebuilt from a registered image: its text loses write. */
    { StockDxeImageInfo image={W2,0x4000,W2+0x1000,1,{{W2+0x1000,W2+0x2000}}};
      CHECK(stock_dxe_reg_add(&image)); }
    snapshot(W2,before); fault(EXEC_FAULT,W2+0x1000,W2+0x1000);
    CHECK(stock_dxe_rebuild_window(vmcb,ctl,W2,W2) && narrowed(W2) && tlb()==want);
    CHECK(!look(W2+0x1000).rights.write && look(W2+0x1000).rights.exec && look(W2+0x2000).rights.write);
    /* 6. Pinned PEIFV page: authenticated, then sealed read+execute. */
    { W01ExecPagePin pin; UINT8 *page=ram(W01PeiFvGpa+0x2000,4096);
      CHECK(page); memset(page,0xc3,4096);
      pin.gpa=W01PeiFvGpa+0x2000; hv_sha256(page,4096,pin.sha256);
      snapshot(0x800000,before); fault(EXEC_FAULT,pin.gpa,pin.gpa);
      CHECK(w01_seal_exec_page(vmcb,ctl,&pin) && narrowed(0x800000) && tlb()==want);
      CHECK(!look(pin.gpa).rights.write && look(pin.gpa).rights.exec && !no_private_leaf());
      /* wrong content: refused, map and flush control unchanged */
      pin.gpa+=4096; hash=table_hash(); fault(EXEC_FAULT,pin.gpa,pin.gpa);
      CHECK(ram(pin.gpa,4096) && !w01_seal_exec_page(vmcb,ctl,&pin) && hash==table_hash() && tlb()==0); }

    /* Fault gate. */
    hash=table_hash();
    fault(EXEC_FAULT,W+0x6000,0xfffff80000006000ull);         /* NX leaf, policy allows: owners decide */
    stop=stock_npf_gate(vmcb,ctl,&stock_npf_retry,&done); CHECK(!done && !stop);
    fault(FINAL|0x6,0xfee000b0ull,0x1000);                    /* absent device page: emulate */
    stop=stock_npf_gate(vmcb,ctl,&stock_npf_retry,&done); CHECK(!done && !stop);
    fault(FINAL|0x4,0xa0000,0x1000);                          /* legacy hole: mapped on first touch */
    stop=stock_npf_gate(vmcb,ctl,&stock_npf_retry,&done); CHECK(!done && !stop);
    fault(WRITE_FAULT,0xfffcc010ull,0x1000);                  /* ROM write: a device operation */
    stop=stock_npf_gate(vmcb,ctl,&stock_npf_retry,&done); CHECK(!done && !stop);
    fault(FINAL|0x15,0xffc00000ull,0xffc00000ull);            /* fetch from the variable store */
    stop=stock_npf_gate(vmcb,ctl,&stock_npf_retry,&done);
    CHECK(done && stop && !strcmp(stop,"NPF HOST DENIED") && strstr(serial,"HV:NPF:CLASS=host_denied:"));
    fault(FINAL|0x4,0x100000000ull,0x1000);                   /* nothing decodes above 4 GiB */
    stop=stock_npf_gate(vmcb,ctl,&stock_npf_retry,&done); CHECK(done && stop && !strcmp(stop,"NPF HOST DENIED"));
    fault(FINAL|0xd,0x300000,0x1000);                         /* RSV = 1 */
    stop=stock_npf_gate(vmcb,ctl,&stock_npf_retry,&done);
    CHECK(done && stop && !strcmp(stop,"NPF HOST TERMINAL") && strstr(serial,"CLASS=host_terminal:"));
    fault(0x4,0x300000,0x1000);                               /* no translation stage: undecodable */
    stop=stock_npf_gate(vmcb,ctl,&stock_npf_retry,&done); CHECK(done && stop && !strcmp(stop,"NPF HOST TERMINAL"));
    fault(FINAL|0x4,0x300000,0x1000); FIELD(UINT64,NestedCr3)+=4096; /* not our root */
    stop=stock_npf_gate(vmcb,ctl,&stock_npf_retry,&done); CHECK(done && stop && !strcmp(stop,"NPF HOST TERMINAL"));
    FIELD(UINT64,NestedCr3)-=4096;
    CHECK(hash==table_hash() && tlb()==0);                    /* none of these mapped or flushed */

    /* Spurious P = 0 on a valid leaf: resumed unchanged once, no flush;
     * the repeat at the same GPA and RIP is terminal. */
    fault(FINAL|0x4,0x300010,0xfffff80000001234ull);
    stop=stock_npf_gate(vmcb,ctl,&stock_npf_retry,&done);
    CHECK(done && !stop && tlb()==0 && hash==table_hash() && strstr(serial,"HV:NPT:RETRY:CLASS=spurious:"));
    fault(FINAL|0x4,0x300010,0xfffff80000001234ull);
    stop=stock_npf_gate(vmcb,ctl,&stock_npf_retry,&done);
    CHECK(done && stop && !strcmp(stop,"NPF SPURIOUS REPEAT") && strstr(serial,"HV:NPF:CLASS=spurious:"));
    CHECK(tlb()==0 && hash==table_hash());
    /* Another fault in between, or another RIP: one retry each. */
    fault(FINAL|0x4,0x300010,0xfffff80000001234ull);
    stop=stock_npf_gate(vmcb,ctl,&stock_npf_retry,&done); CHECK(done && !stop);
    fault(EXEC_FAULT,W+0x6000,0xfffff80000006000ull);
    stop=stock_npf_gate(vmcb,ctl,&stock_npf_retry,&done); CHECK(!done);
    fault(FINAL|0x4,0x300010,0xfffff80000001234ull);
    stop=stock_npf_gate(vmcb,ctl,&stock_npf_retry,&done); CHECK(done && !stop);
    fault(FINAL|0x4,0x300010,0xfffff80000001238ull);
    stop=stock_npf_gate(vmcb,ctl,&stock_npf_retry,&done); CHECK(done && !stop);
    /* P = 1 on an access the leaf grants: flush and resume once, then stop. */
    fault(WRITE_FAULT,0x300020,0xfffff80000002000ull);
    stop=stock_npf_gate(vmcb,ctl,&stock_npf_retry,&done);
    CHECK(done && !stop && tlb()==want && strstr(serial,"HV:NPT:RETRY:CLASS=unexplained:"));
    fault(WRITE_FAULT,0x300020,0xfffff80000002000ull);
    stop=stock_npf_gate(vmcb,ctl,&stock_npf_retry,&done);
    CHECK(done && stop && !strcmp(stop,"NPF UNEXPLAINED REPEAT") && tlb()==0 && hash==table_hash());

    /* A leaf that names a control-arena frame (planted here; no path of the
     * code produces one) is never accepted as a mapping: any fault on that
     * page is terminal, and the gate does not repair, map or flush. */
    { UINT64 *pt=NULL; CHECK(stock_dxe_window_table(ctl,W,&pt) && pt);
      const UINT64 good=pt[7]; pt[7]=(UINTN)w01_page(ctl,Vmcb)|7;
      CHECK(no_private_leaf());                               /* the test's own audit sees it */
      hash=table_hash();
      fault(FINAL|0x4,W+0x7000,0x1000);
      stop=stock_npf_gate(vmcb,ctl,&stock_npf_retry,&done);
      CHECK(done && stop && !strcmp(stop,"NPF HOST TERMINAL") && strstr(serial,":FOREIGN=1"));
      fault(WRITE_FAULT,W+0x7000,0x1000);
      stop=stock_npf_gate(vmcb,ctl,&stock_npf_retry,&done);
      CHECK(done && stop && !strcmp(stop,"NPF HOST TERMINAL") && hash==table_hash() && tlb()==0);
      CHECK(!stock_ram_write_at(vmcb,ctl,W+0x7000));              /* nor a software store target */
      pt[7]=good; CHECK(!no_private_leaf()); }

    /* Guest copies. Guest tables at guest-physical 256 MiB:
     *   VA 400000 -> A = 10010000, VA 401000 -> B = 10020000 (not adjacent),
     *   VA 402000 not present, VA 403000 -> 9F000 (last page below the hole),
     *   VA 404000 -> A0000 (hole), VA 405000 -> sealed PEIFV page,
     *   VA 406000 -> last DRAM page, VA 407000 -> 80000000 (device space),
     *   VA 408000 -> the block page whose leaf is planted foreign below,
     *   VA 600000 -> 2 MiB guest leaf at 10200000, VA 40000000.. -> 1 GiB
     *   guest leaf, identity; VA 80000000.. -> 1 GiB leaf with PAT set. */
    { const UINT64 T=0x10000000, A=0x10010000, B=0x10020000, sealed=W01PeiFvGpa+0x2000;
      UINT64 *pml4=(UINT64 *)ram(T,0x4000), *pdpt=pml4+512, *pd=pml4+1024, *pt=pml4+1536;
      UINT8 *a=ram(A,4096), *b=ram(B,4096), *low=ram(0x9f000,4096), *last=ram(0x7ffff000,4096);
      UINT8 *big=ram(0x10200000,4096), *gig=ram(0x50000000,4096), buffer[64], out[64];
      CHECK(pml4 && a && b && low && last && big && gig);
      memset(pml4,0,0x4000); memset(a,0x11,4096); memset(b,0x22,4096); memset(low,0x33,4096);
      pml4[0]=(T+0x1000)|7; pdpt[0]=(T+0x2000)|7; pd[2]=(T+0x3000)|7;
      pdpt[1]=0x40000000ull|0x87; pdpt[2]=0x80000000ull|0x1087; pd[3]=0x10200000ull|0x87;
      pt[0]=A|7; pt[1]=B|7; pt[3]=0x9f000|7; pt[4]=0xa0000|7; pt[5]=sealed|7;
      pt[6]=0x7ffff000|7; pt[7]=0x80000000ull|7; pt[8]=(W+0x7000)|7;
      FIELD(UINT64,Cr3)=T;
      for (unsigned i=0;i<64;++i) buffer[i]=(UINT8)(0xa0+i);
      /* Two linear pages, two unrelated guest frames: all bytes arrive,
       * accessed and dirty are set as the CPU would. */
      CHECK(stock_guest_copy(vmcb,ctl,0x400ff0,buffer,32,TRUE));
      CHECK(!memcmp(a+0xff0,buffer,16) && !memcmp(b,buffer+16,16) && a[0xfef]==0x11 && b[16]==0x22);
      CHECK((pt[0]&0x60)==0x60 && (pt[1]&0x60)==0x60 && (pd[2]&0x20) && (pml4[0]&0x20));
      CHECK(stock_guest_copy(vmcb,ctl,0x400ff0,out,32,FALSE) && !memcmp(out,buffer,32));
      /* The span runs into a not-present page: nothing is written, no A/D. */
      memset(b,0x22,4096); pt[1]=B|7;
      CHECK(!stock_guest_copy(vmcb,ctl,0x401ff8,buffer,16,TRUE) && b[0xff8]==0x22 && b[0xfff]==0x22 && pt[1]==(B|7));
      CHECK(!stock_guest_copy(vmcb,ctl,0x401ff8,out,16,FALSE));
      /* ... into the legacy hole, which is not guest DRAM. */
      CHECK(!stock_guest_copy(vmcb,ctl,0x403ff8,buffer,16,TRUE) && low[0xff8]==0x33 && pt[3]==(0x9f000|7));
      CHECK(stock_guest_copy(vmcb,ctl,0x403ff8,buffer,8,TRUE) && low[0xff8]==0xa0 && low[0xff7]==0x33);
      /* A sealed read+execute page can be read, never stored to. */
      CHECK(stock_guest_copy(vmcb,ctl,0x405000,out,16,FALSE) && out[0]==0xc3);
      CHECK(!stock_guest_copy(vmcb,ctl,0x405000,buffer,16,TRUE) && *ram(sealed,1)==0xc3);
      CHECK(!stock_guest_copy(vmcb,ctl,0x404ff8,buffer,16,TRUE));
      /* Off the end of DRAM into device space. */
      memset(last,0x44,4096);
      CHECK(!stock_guest_copy(vmcb,ctl,0x406ff8,out,16,FALSE) && !stock_guest_copy(vmcb,ctl,0x406ff8,buffer,16,TRUE));
      CHECK(last[0xff8]==0x44 && stock_guest_copy(vmcb,ctl,0x406ff8,out,8,FALSE) && out[7]==0x44);
      /* A page whose nested leaf names a hypervisor frame: a store through
       * it is refused; a read comes from the guest's own DRAM frame, never
       * from the frame the leaf names. */
      { UINT64 *wpt=NULL; CHECK(stock_dxe_window_table(ctl,W,&wpt) && wpt);
        const UINT64 good=wpt[7]; UINT8 *own=ram(W+0x7000,4096);
        CHECK(own); memset(own,0x55,4096); w01_page(ctl,Vmcb)[0x7f0]=0x99;
        wpt[7]=(UINTN)w01_page(ctl,Vmcb)|7;
        CHECK(!stock_guest_copy(vmcb,ctl,0x407ff8,buffer,16,TRUE));       /* device page, then this one */
        CHECK(!stock_guest_copy(vmcb,ctl,0x4087f0,buffer,8,TRUE) && w01_page(ctl,Vmcb)[0x7f0]==0x99 && own[0x7f0]==0x55);
        CHECK(stock_guest_copy(vmcb,ctl,0x4087f0,out,8,FALSE) && out[0]==0x55);
        wpt[7]=good; w01_page(ctl,Vmcb)[0x7f0]=Poison; }
      /* Guest large leaves: 2 MiB and 1 GiB resolve; PAT set is refused. */
      big[0x123]=0x77; gig[0x456]=0x88;
      CHECK(stock_guest_copy(vmcb,ctl,0x600123,out,1,FALSE) && out[0]==0x77);
      CHECK(stock_guest_copy(vmcb,ctl,0x50000456,out,1,FALSE) && out[0]==0x88);
      { StockDataWalk w; CHECK(stock_data_walk(vmcb,ctl,0x50000456,FALSE,&w) && w.gpa==0x50000456 && w.depth==2);
        CHECK(!stock_data_walk(vmcb,ctl,0x80000456ull,FALSE,&w)); }
      /* Degenerate spans. */
      CHECK(!stock_guest_copy(vmcb,ctl,0x400000,out,0,FALSE) && !stock_guest_copy(vmcb,ctl,0x400000,NULL,8,FALSE));
      CHECK(!stock_guest_copy(vmcb,ctl,~0ull-3,out,8,FALSE));
      { static UINT8 huge[STOCK_GUEST_COPY_MAX+1];
        CHECK(!stock_guest_copy(vmcb,ctl,0x40000000,huge,sizeof huge,FALSE)); } }
    CHECK(!copy_span_controls());
    CHECK(!no_private_leaf());
    CHECK(poison_kept());
    return 0;
}

int main(void)
{
    UINT8 *reserve=VirtualAlloc(NULL,(size_t)(Q35_LOW_DRAM_BYTES+Q35_LOW_DRAM_ALIGNMENT),MEM_RESERVE,PAGE_NOACCESS);
    if (!reserve) { fprintf(stderr,"cannot reserve the DRAM model\n"); return 2; }
    dram=(UINT8 *)(((UINTN)reserve+Q35_LOW_DRAM_ALIGNMENT-1)&~(UINTN)(Q35_LOW_DRAM_ALIGNMENT-1));
    if (run(FALSE) || run(TRUE)) return 1;
    puts("PASS: cold map follows the MTRR plan; every narrowing path requests 03h/01h before return; "
         "no control-arena frame reachable; gate retries once then stops; "
         "self-mapped and 17-page copies preserve bytes and A/D on refusal.");
    return 0;
}
