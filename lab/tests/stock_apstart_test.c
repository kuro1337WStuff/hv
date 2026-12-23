/* Host test of the execute admission of a started vCPU before 64-bit mode
 * (firmware/stock_apstart.h, stock_apstart_pages.h) and of what it means for
 * the ownership audit (stock_npt_ownership.h).
 *
 * The firmware's own functions run on authored exits over the cold nested
 * table: STARTUP and INIT (stock_vcpu_start.h), the owner, the lazy owners'
 * leaf change, the audit, the sealed-shadow stop and the PEI volume admission.
 * The first fetch has the values a boot of the pinned firmware stopped with.
 * No guest instruction runs, and which owner is asked first is not shown here
 * but by stock_run_smp_test.c. The sealed shadow is authored: its content check
 * needs the staged firmware.
 *
 * Windows host only: it reserves 2 GiB of address space for the guest DRAM and
 * commits the pages it touches.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_apstart_test.c
 * With /DHV_APSTART_OBSERVE=1 it is the owner of the observation image: no
 * limits, and the HV:APSTART lines. */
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
#define HV_STOCK_SMP 2
#define EFI_PAGE_SIZE 4096
#define FALSE 0
#define TRUE 1
typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef uintptr_t UINTN;
typedef int BOOLEAN;
typedef int8_t INT8;
typedef int32_t INT32;
typedef int64_t INT64;

/* The processor the cold map is planned on: one write-back range. */
static void test_cpuid(int r[4], int leaf)
{
    r[0]=r[1]=r[2]=r[3]=0;
    if (leaf==1) r[3]=1<<12;
    if ((unsigned)leaf==0x80000008u) r[0]=48;
    if ((unsigned)leaf==0x8000000au) { r[1]=0x8000; r[3]=1|(1<<6); }
    if ((unsigned)leaf==0x80000001u) r[3]=1<<26;
}
static UINT64 test_rdmsr(UINT32 index)
{
    switch (index) {
    case 0xfe: return 0x508;
    case 0x2ff: return 0xc00;
    case 0x200: return 6;
    case 0x201: return 0x800;
    default: return 0;
    }
}
#define STOCK_NPT_RDMSR(index) test_rdmsr((UINT32)(index))
#define STOCK_NPT_CPUID(regs,leaf) test_cpuid(regs,leaf)
#define __writedr(index,value) ((void)(value)) /* an INIT clears DR0-DR3 (stock_vcpu_init_test.c) */

#include "../../firmware/fixed_vmcb.h"
#include "../../firmware/q35_low_ram.h"
#include "../../firmware/hv_sha256.h"
static Q35LowRam stock_ram;
#include "../../firmware/w01_memory.h"
#include "../../firmware/stock_shadow_seal.h"
#include "../../firmware/stock_pei_fetch.h"
#include "../../firmware/stock_cpu_exit.h"
#include "../../firmware/stock_vcpu.h"
#include "../../firmware/stock_vcpu_start.h"
#include "../../firmware/stock_apstart.h"

static char serial[1<<16];
static void stock_uart(const char *s)
{
    const size_t used=strlen(serial), more=strlen(s);
    if (used+more<sizeof serial) memcpy(serial+used,s,more+1);
}
static void stock_uart_hex(UINT64 v)
{
    char b[17];
    b[16]=0;
    for (unsigned i=16;i;v>>=4) b[--i]="0123456789ABCDEF"[v&15];
    stock_uart(b);
}

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)
#define FINAL (1ull<<32)
#define FETCH (FINAL|0x15) /* P, US, ID */
#define WRITE (FINAL|0x7)  /* P, RW, US */
#define First UINT64_C(0x9f000) /* the start page of the observed boot */
#define High UINT64_C(0x7e000000)
#define Volume UINT64_C(0x830000)

static _Alignas(4096) UINT64 arena[StandaloneGuestPages][512];
static StockArena *const ctl=(StockArena *)arena;
enum { Vcpus=5 };
static _Alignas(4096) UINT8 pages[Vcpus][4096]; /* the VMCBs: no arena pages */
static _Alignas(4096) StockXstatePair banks[Vcpus];
static UINT64 frames[Vcpus][14];
static StockVcpu vcpu[Vcpus];
static StockSmpIpiVcpu record[Vcpus];
static UINT8 *dram;
static const char *stop; /* what the owner's last call asked for */

static UINT8 *ram(UINT64 gpa, UINT64 bytes)
{
    return VirtualAlloc(dram+gpa,(size_t)bytes,MEM_COMMIT,PAGE_READWRITE) ? dram+gpa : 0;
}
/* The 4 KiB leaf of a page, or 0 where its block has no table. */
static UINT64 *leaf_of(UINT64 gpa)
{
    const UINT64 entry=arena[W01PdRam+(gpa>>30)][(gpa>>21)&511];
    return !(entry&1) || (entry&0x80) ? 0 : (UINT64 *)(UINTN)(entry&0x000ffffffffff000ull)+((gpa>>12)&511);
}
/* The rights of a page: 7 with NX is the cold leaf, 5 read+execute, 7 writable
 * and executable. */
#define COLD (W01_NX|7ull)
static UINT64 rights(UINT64 gpa)
{
    const UINT64 *leaf=leaf_of(gpa);
    return leaf && (*leaf&0x000ffffffffff000ull)==stock_ram.backing_pa+(gpa&~0xfffull) ? *leaf&~0x000ffffffffff060ull : 0;
}
static UINT64 table_hash(void)
{
    UINT64 h=1469598103934665603ull;
    for (UINTN p=Pml4;p<W01Flash;++p) for (unsigned i=0;i<512;++i) h=(h^arena[p][i])*1099511628211ull;
    return h;
}
static BOOLEAN owned(void) { return stock_npt_owned(pages[0],ctl,FALSE); }

/* The cold board: vCPU 0 in 64-bit mode, the others waiting for STARTUP. */
static int cold(void)
{
    memset(arena,0,sizeof arena); serial[0]=0;
    stock_dxe_registry_count=0; stock_dxe_deferred_count=0;
    stock_apstart_grant_count=0;
    CHECK(q35_low_ram_bind(&stock_ram,(UINTN)dram,Q35_LOW_DRAM_BYTES));
    w01_memory(ctl);
    memset(record,0,sizeof record);
    for (unsigned k=0;k<Vcpus;++k) {
        UINT8 *vmcb=pages[k];
        memset(vmcb,0,4096);
        stock_vcpu_cold_waiting(&vcpu[k],vmcb,frames[k],&banks[k],k);
        FIELD(UINT64,NpEnable)=1; FIELD(UINT64,NestedCr3)=(UINTN)w01_page(ctl,Pml4);
        record[k].life=k ? StockVcpuWaitSipi : StockVcpuStarted;
        CHECK(!vcpu[k].pre_long);
    }
    { UINT8 *vmcb=pages[0];
      FIELD(UINT64,Cr0)=0x80000011u; FIELD(UINT64,GuestEfer)=SVME|0x500; FIELD(UINT64,Cr4)=0x20;
      FIELD(UINT16,Cs+2)=0x29b; FIELD(UINT64,Cs+8)=0; }
    CHECK(stock_npt_owned(pages[0],ctl,TRUE));
    /* The flash pages stock_flash_xip_cold() opens before the first entry; its
     * digests need the staged firmware. */
    for (UINT32 gpa=STOCK_SEC_XIP_START;gpa<STOCK_SEC_XIP_END;gpa+=W01Page) *w01_code_leaf(ctl,gpa)&=~W01_NX;
    *w01_code_leaf(ctl,W01_RESET_GPA)&=~W01_NX;
    CHECK(owned());
    return 0;
}
static void init(unsigned k)
{
    record[k].init_req=1; record[k].life=StockVcpuWaitSipi;
    stock_vcpu_start(&vcpu[k],&record[k],k,&stock_npt_tlb);
}
static void startup(unsigned k, unsigned vector)
{
    record[k].startup_req=1; record[k].startup_vector=(uint8_t)vector;
    stock_vcpu_start(&vcpu[k],&record[k],k,&stock_npt_tlb);
}
/* vCPU k runs at a linear address: in real mode, or in flat 32-bit code with
 * paging off. */
static void real_at(unsigned k, UINT64 at)
{
    UINT8 *vmcb=pages[k];
    FIELD(UINT64,Cr0)=0x60000010u; FIELD(UINT64,GuestEfer)=SVME; FIELD(UINT16,Cs+2)=0x9b;
    FIELD(UINT64,Cs+8)=at>=0x100000 ? 0xffff0 : at&~0xfffull; FIELD(UINT64,Rip)=at-FIELD(UINT64,Cs+8);
}
static void flat_at(unsigned k, UINT64 at)
{
    UINT8 *vmcb=pages[k];
    FIELD(UINT64,Cr0)=0x60000011u; FIELD(UINT64,GuestEfer)=SVME; FIELD(UINT16,Cs+2)=0xc9b;
    FIELD(UINT64,Cs+8)=0; FIELD(UINT64,Rip)=at;
}
static void exits(unsigned k, UINT64 info, UINT64 gpa)
{
    UINT8 *vmcb=pages[k];
    FIELD(UINT64,ExitCode)=0x400; FIELD(UINT64,Info1)=info; FIELD(UINT64,Info2)=gpa;
    FIELD(UINT64,0x88)=0; FIELD(UINT8,TlbControl)=0;
}
static const StockImagePin pins[1]={{.core=1}};
static BOOLEAN asked(unsigned k) { stop="unset"; return stock_apstart_page(pages[k],ctl,&vcpu[k],pins,1,&stop); }
/* The first fetch from the page of `at`, by vCPU k running there. */
static BOOLEAN fetch(unsigned k, UINT64 at) { exits(k,FETCH,at); return asked(k) && !stop; }
static BOOLEAN writes(unsigned k, UINT64 at) { exits(k,WRITE,at); return asked(k) && !stop; }
static UINT8 flush(unsigned k) { UINT8 *vmcb=pages[k]; return FIELD(UINT8,TlbControl); }

/* The start the boot stopped at: STARTUP vector 9Fh, the fetch at 9F000h, with
 * the processor state it printed. */
static int first_fetch(void)
{
    UINT8 *vmcb=pages[1];
    CHECK(!cold());
    startup(1,0x9f);
    CHECK(vcpu[1].pre_long && !vcpu[0].pre_long && !vcpu[2].pre_long);
    CHECK(FIELD(UINT64,Cs+8)==First && !FIELD(UINT64,Rip) && FIELD(UINT16,Cs+2)==0x9b);
    CHECK(FIELD(UINT64,GuestEfer)==0x1000 && FIELD(UINT64,Cr0)==0x60000010u && !FIELD(UINT64,Cr4));
    CHECK(rights(First)==COLD);
    CHECK(fetch(1,First) && rights(First)==5 && flush(1) && !FIELD(UINT64,Rip));
    CHECK(rights(First-0x1000)==COLD && owned() && stock_apstart_granted(First) && stock_apstart_grant_count==1);
    /* The jump to 32-bit code on a page of the general allocator. */
    flat_at(1,High+0x39);
    CHECK(!leaf_of(High) && fetch(1,High+0x39) && rights(High)==5 && rights(High+0x1000)==COLD && flush(1) && owned());
    CHECK(stock_apstart_grant_count==2);
    return 0;
}

/* Every condition of the owner, one at a time: nothing is granted, no leaf
 * changes, and the fault is left to today's stop. */
#define REFUSED(setting) do { \
        CHECK(!cold()); startup(1,0x9f); exits(1,FETCH,First); setting; \
        const UINT64 before=table_hash(); \
        CHECK(!asked(1) && !stop && before==table_hash() && !stock_apstart_grant_count && !flush(1)); \
    } while (0)
#define AT(mode,at) (mode(1,at),exits(1,FETCH,at))
static void hole_page(UINT64 gpa) { arena[W01PtRam][gpa>>12]=(stock_ram.backing_pa+gpa)|COLD; }
static int refusals(void)
{
    UINT8 *vmcb=pages[1];
    REFUSED(vcpu[1].pre_long=0);
    REFUSED(FIELD(UINT8,0x4cb)=3);
    REFUSED(FIELD(UINT64,0x88)=0x80000b0eu);       /* the fault interrupted a delivery */
    REFUSED(FIELD(UINT64,ExitCode)=0x72);
    REFUSED(FIELD(UINT64,Info1)=FINAL|0x14);       /* not present */
    REFUSED(FIELD(UINT64,Info1)=(1ull<<33)|0x15);  /* a guest table, not the final address */
    REFUSED(FIELD(UINT64,Info1)=FINAL|0x5);        /* a data read */
    /* A fetch that is not the one at CS base + RIP, below or above. */
    REFUSED(exits(1,FETCH,First-0x1000));
    REFUSED((flat_at(1,High+0x39),exits(1,FETCH,High+0x1000)));
    REFUSED((real_at(1,First+0xff1),exits(1,FETCH,First+0x1000-0x2000)));
    /* Which pages. Real mode stays below the hole; FFFF:0010h is 1 MiB. */
    REFUSED(AT(real_at,0x100000));
    REFUSED((hole_page(0xa0000),AT(real_at,0xa0000)));
    REFUSED((hole_page(0xff000),AT(real_at,0xff000)));
    REFUSED((hole_page(0xa0000),AT(flat_at,0xa0000)));
    REFUSED(AT(flat_at,Q35_LOW_DRAM_BYTES));
    REFUSED(AT(flat_at,0xfee00000u));
    /* The block of the PEI volume, first and last page and the volume. */
    REFUSED(AT(flat_at,0x800000));
    REFUSED(AT(flat_at,Volume));
    REFUSED(AT(flat_at,0x9ff000));
    /* Paging on, but no 64-bit code yet: a page this vCPU was not granted. */
    REFUSED((flat_at(1,High),FIELD(UINT64,Cr0)=0x80000011u,FIELD(UINT64,GuestEfer)=SVME|0x500,exits(1,FETCH,High)));
    /* A leaf that is not one of the lazy owners': another frame. */
    REFUSED(arena[W01PtRam][First>>12]+=0x1000);
    REFUSED(arena[W01PtRam][First>>12]=(stock_ram.backing_pa+First)|7);
    return 0;
}

/* An instruction that starts in the last 14 bytes of a page can need the next. */
static int crossing(void)
{
    CHECK(!cold()); startup(1,0x9e);
    CHECK(fetch(1,0x9e000));
    real_at(1,0x9eff1); exits(1,FETCH,First);
    CHECK(!asked(1) && !stop && rights(First)==COLD);
    real_at(1,0x9eff2); exits(1,FETCH,First);
    CHECK(asked(1) && !stop && rights(First)==5);
    /* Out of real mode's pages the next one is the hole. */
    hole_page(0xa0000); real_at(1,0x9fff8); exits(1,FETCH,0xa0000);
    CHECK(!asked(1) && !stop && arena[W01PtRam][0xa0]==((stock_ram.backing_pa+0xa0000)|COLD));
    return 0;
}

/* Paging on, before 64-bit code: another vCPU that enters an image rebuilds the
 * image's 2 MiB block, and a start page in it is cold again. The vCPU it was
 * granted to gets it back by the final address, whatever its linear one is; a
 * page of another vCPU and a new page stay refused. */
static void paged_at(unsigned k, UINT64 linear)
{
    UINT8 *vmcb=pages[k];
    flat_at(k,linear);
    FIELD(UINT64,Cr0)=0x80000011u; FIELD(UINT64,GuestEfer)=SVME|0x500;
}
static int rebuilt_block(void)
{
    CHECK(!cold()); startup(1,0x9f); startup(2,0x9f);
    flat_at(1,High+0x39); CHECK(fetch(1,High+0x39));
    flat_at(2,High+0x1000); CHECK(fetch(2,High+0x1000));
    CHECK(stock_apstart_grant_count==2 && rights(High)==5 && rights(High+0x1000)==5);
    CHECK(stock_dxe_rebuild_window(pages[0],ctl,High,High));
    CHECK(rights(High)==COLD && rights(High+0x1000)==COLD && owned());
    paged_at(1,0x40007a);
    CHECK(fetch(1,High) && rights(High)==5 && flush(1) && stock_apstart_grant_count==2 && owned());
    /* vCPU 2's page as well. It was refused once, which stopped a correct start:
     * of several vCPUs on one page only the first one faults and is recorded, and
     * the others run on the same leaf until another vCPU has it written anew.
     * The page counts for vCPU 1 from now on, and only once. */
    for (unsigned n=0;n<2;++n) {
        BOOLEAN known;
        *leaf_of(High+0x1000)=(stock_ram.backing_pa+High+0x1000)|COLD;
        CHECK(fetch(1,High+0x1000) && rights(High+0x1000)==5 && flush(1) && stock_apstart_grant_count==3 && owned());
        CHECK(stock_apstart_count(1,High+0x1000,&known).high==2 && known && stock_apstart_count(2,High+0x1000,&known).high==1 && known);
    }
    /* Nobody's page, and vCPU 2's when its leaf names another frame. */
    for (unsigned n=0;n<2;++n) {
        const UINT64 page=High+0x2000+n*0x1000ull;
        if (n) { flat_at(2,page); CHECK(fetch(2,page)); *leaf_of(page)=(stock_ram.backing_pa+page+0x1000)|COLD; }
        const UINT64 before=table_hash();
        exits(1,FETCH,page);
        CHECK(!asked(1) && !stop && before==table_hash() && stock_apstart_grant_count==3+n && !flush(1));
    }
    /* Nothing once the vCPU has run 64-bit code, whatever mode it is in. */
    { UINT8 *vmcb=pages[1];
      FIELD(UINT16,Cs+2)=0x29b; stock_apstart_exited(&vcpu[1]); FIELD(UINT16,Cs+2)=0xc9b;
      for (unsigned n=0;n<2;++n) {
          const UINT64 page=High+n*0x1000ull;
          *leaf_of(page)=(stock_ram.backing_pa+page)|COLD; exits(1,FETCH,page);
          CHECK(!asked(1) && !stop && rights(page)==COLD);
      } }
    return 0;
}

/* Begun by STARTUP alone, ended by the first 64-bit code or by INIT. */
static int begin_and_end(void)
{
    UINT8 *vmcb=pages[1];
    CHECK(!cold());
    init(1); CHECK(!vcpu[1].pre_long);
    startup(1,0x9f); CHECK(vcpu[1].pre_long);
    init(1); CHECK(!vcpu[1].pre_long);
    startup(1,0x9f); CHECK(vcpu[1].pre_long);
    stock_apstart_exited(&vcpu[1]); CHECK(vcpu[1].pre_long);
    FIELD(UINT64,Cr0)=0x80000011u; FIELD(UINT64,GuestEfer)=SVME|0x500; FIELD(UINT16,Cs+2)=0xc9b; /* compatibility mode */
    stock_apstart_exited(&vcpu[1]); CHECK(vcpu[1].pre_long);
    FIELD(UINT16,Cs+2)=0x29b;
    stock_apstart_exited(&vcpu[1]); CHECK(!vcpu[1].pre_long);
    /* Back in real mode by itself: nothing for it. */
    real_at(1,First); exits(1,FETCH,First);
    stock_apstart_exited(&vcpu[1]);
    CHECK(!asked(1) && !stop && rights(First)==COLD);
    return 0;
}

/* A store to a granted page keeps it executable, as for a 64-bit vCPU, and to
 * no other page. */
static int writes_to_start_pages(void)
{
    CHECK(!cold()); startup(1,0x9f); startup(2,0x9f);
    exits(1,WRITE,First+0x40);
    CHECK(!asked(1) && !stop && !vcpu[1].start_flips);
    CHECK(fetch(1,First) && writes(1,First+0x40) && rights(First)==7 && flush(1) && vcpu[1].start_flips==1 && owned());
    /* The same page by the vCPU that did not take its first fetch. */
    *leaf_of(First)=(stock_ram.backing_pa+First)|5;
    CHECK(writes(2,First+0x48) && rights(First)==7 && vcpu[2].start_flips==1 && vcpu[1].start_flips==1);
    /* An executable page that was not granted. */
    *leaf_of(0x8000)=(stock_ram.backing_pa+0x8000)|5;
    exits(1,WRITE,0x8000);
    CHECK(!asked(1) && !stop && rights(0x8000)==5 && vcpu[1].start_flips==1 && !owned());
    *leaf_of(0x8000)=(stock_ram.backing_pa+0x8000)|COLD;
    /* Past the start the existing owner serves it. */
    *leaf_of(First)=(stock_ram.backing_pa+First)|5;
    { UINT8 *vmcb=pages[0]; exits(0,WRITE,First); FIELD(UINT64,Rip)=0x200000;
      CHECK(!asked(0) && !stop && rights(First)==5);
      CHECK(stock_lazy_write_page(vmcb,ctl,&vcpu[0].lazy) && rights(First)==7);
      CHECK(owned()); }
    return 0;
}

/* Pages count once for the boot and per vCPU, writes per start. */
static int limits(void)
{
    CHECK(!cold()); startup(1,1);
    for (unsigned n=1;n<=STOCK_APSTART_PAGES;++n) {
        if (n==5) { init(1); startup(1,n); } /* a new start does not reset the pages */
        real_at(1,(UINT64)n<<12);
        CHECK(fetch(1,(UINT64)n<<12) && rights((UINT64)n<<12)==5 && stock_apstart_grant_count==n);
    }
    /* A page it has: granted again after a rebuilt window, not counted. */
    *leaf_of(0x3000)=(stock_ram.backing_pa+0x3000)|COLD;
    real_at(1,0x3000);
    CHECK(owned() && fetch(1,0x3000) && rights(0x3000)==5 && stock_apstart_grant_count==STOCK_APSTART_PAGES);
    init(1); startup(1,0x20);
    exits(1,FETCH,0x20000); serial[0]=0;
#if HV_APSTART_OBSERVE
    CHECK(asked(1) && !stop && rights(0x20000)==5 && stock_apstart_grant_count==STOCK_APSTART_PAGES+1);
#else
    CHECK(asked(1) && stop && !strcmp(stop,"AP START PAGE LIMIT") && rights(0x20000)==COLD);
    CHECK(stock_apstart_grant_count==STOCK_APSTART_PAGES && !flush(1));
    CHECK(!strcmp(serial,"HV:SMP:STOP:AP START:VCPU=0000000000000001:GPA=0000000000020000:PAGES=0000000000000008:"
                         "HIGH=0000000000000000:FLIPS=0000000000000000\r\n"));
#endif
    /* At the limit an address that is no DRAM keeps today's stop: it is not a
     * page too many. */
    flat_at(1,0xa0000); exits(1,FETCH,0xa0000);
    CHECK(!asked(1) && !stop);
    flat_at(1,Q35_LOW_DRAM_BYTES); exits(1,FETCH,Q35_LOW_DRAM_BYTES);
    CHECK(!asked(1) && !stop);
    /* Another vCPU has its own count, also for the same page. */
    startup(2,3);
    *leaf_of(0x3000)=(stock_ram.backing_pa+0x3000)|COLD;
    { BOOLEAN known; const unsigned granted=stock_apstart_grant_count;
      CHECK(fetch(2,0x3000) && stock_apstart_count(2,0x3000,&known).pages==1 && known && stock_apstart_grant_count==granted+1); }

    /* With paging on the limit holds for a page that is another vCPU's too. */
    flat_at(2,High); CHECK(fetch(2,High)); *leaf_of(High)=(stock_ram.backing_pa+High)|COLD;
    paged_at(1,0x40007a); exits(1,FETCH,High); serial[0]=0;
#if HV_APSTART_OBSERVE
    CHECK(asked(1) && !stop && rights(High)==5);
#else
    CHECK(asked(1) && stop && !strcmp(stop,"AP START PAGE LIMIT") && rights(High)==COLD && !flush(1));
    CHECK(strstr(serial,":GPA=000000007E000000:PAGES=0000000000000008:HIGH=0000000000000000:"));
#endif

    /* Low pages do not use up the limit of the high ones. */
    CHECK(!cold()); startup(1,1);
    for (unsigned n=1;n<=STOCK_APSTART_HIGH_PAGES;++n) { real_at(1,(UINT64)n<<12); CHECK(fetch(1,(UINT64)n<<12)); }
    flat_at(1,High); CHECK(fetch(1,High));

    /* From 1 MiB up, that page included, fewer: the fifth is refused while low
     * ones still go. */
    CHECK(!cold()); startup(1,1);
    for (unsigned n=0;n<STOCK_APSTART_HIGH_PAGES;++n) {
        const UINT64 page=n ? High+n*0x1000ull : Q35_PC_HOLE_END;
        flat_at(1,page); CHECK(fetch(1,page));
    }
    flat_at(1,High+0x10000); exits(1,FETCH,High+0x10000); serial[0]=0;
#if HV_APSTART_OBSERVE
    CHECK(asked(1) && !stop && rights(High+0x10000)==5);
#else
    CHECK(asked(1) && stop && !strcmp(stop,"AP START HIGH PAGE LIMIT") && rights(High+0x10000)==COLD);
    CHECK(strstr(serial,":PAGES=0000000000000004:HIGH=0000000000000004:FLIPS=0000000000000000\r\n"));
#endif
    real_at(1,0x1000); CHECK(fetch(1,0x1000));
    startup(2,3); flat_at(2,High+0x20000); CHECK(fetch(2,High+0x20000));
    *leaf_of(High+0x20000)=(stock_ram.backing_pa+High+0x20000)|COLD;
    paged_at(1,0x40007a); exits(1,FETCH,High+0x20000);
#if HV_APSTART_OBSERVE
    CHECK(asked(1) && !stop && rights(High+0x20000)==5);
#else
    CHECK(asked(1) && stop && !strcmp(stop,"AP START HIGH PAGE LIMIT") && rights(High+0x20000)==COLD);
#endif

    CHECK(!cold()); startup(1,0x9f);
    CHECK(fetch(1,First));
    for (unsigned n=0;n<STOCK_APSTART_FLIPS;++n) { *leaf_of(First)=(stock_ram.backing_pa+First)|5; CHECK(writes(1,First)); }
    *leaf_of(First)=(stock_ram.backing_pa+First)|5;
    exits(1,WRITE,First); serial[0]=0;
#if HV_APSTART_OBSERVE
    CHECK(asked(1) && !stop && rights(First)==7 && vcpu[1].start_flips==STOCK_APSTART_FLIPS+1);
#else
    CHECK(asked(1) && stop && !strcmp(stop,"AP START FLIP LIMIT") && rights(First)==5 && !flush(1));
    CHECK(!strcmp(serial,"HV:SMP:STOP:AP START:VCPU=0000000000000001:GPA=000000000009F000:PAGES=0000000000000001:"
                         "HIGH=0000000000000000:FLIPS=0000000000000008\r\n"));
#endif
    init(1); startup(1,0x9f);
    CHECK(!vcpu[1].start_flips && writes(1,First) && vcpu[1].start_flips==1);
    return 0;
}

/* The audit follows the record, not the leaf. */
static int audit(void)
{
    const UINT64 back=(UINTN)dram;
    CHECK(!cold());
    *leaf_of(First)=(back+First)|5; CHECK(!owned());
    *leaf_of(First)=(back+First)|7; CHECK(!owned());
    *leaf_of(First)=(back+First)|COLD; CHECK(owned());
    startup(1,0x9f); CHECK(fetch(1,First) && owned());
    *leaf_of(0x8000)=(back+0x8000)|5; CHECK(!owned());  /* its neighbours are held as before */
    *leaf_of(0x8000)=(back+0x8000)|COLD; CHECK(owned());
    *leaf_of(First)=(back+First)|COLD; CHECK(owned());  /* a rebuilt window */
    *leaf_of(First)=(back+0x8000)|5; CHECK(!owned());   /* another page's frame */
    *leaf_of(First)=(back+First)|4; CHECK(!owned());
    *leaf_of(First)=(back+First)|5; CHECK(owned());
    /* A DXE window the grant split, with an image registered over it later:
     * the image decides its own pages. */
    flat_at(1,High+0x39); CHECK(fetch(1,High+0x39) && owned());
    *leaf_of(High+0x5000)=(back+High+0x5000)|5; CHECK(!owned());
    { const StockDxeImageInfo image={High,0x2000,High+0x10,1,{{High,High+0x1000}}};
      *leaf_of(High+0x5000)=(back+High+0x5000)|COLD;
      CHECK(stock_dxe_reg_add(&image) && owned());
      *leaf_of(High)=(back+High)|7; CHECK(!owned());
      *leaf_of(High)=(back+High)|COLD; CHECK(!owned()); }
    return 0;
}

/* The two authored blocks of the PEI phase: the sealed PEI Core shadow across
 * a 2 MiB boundary, and one admitted image in the StockPePt block, with code
 * from its second page on. Its writable section begins in the last page with
 * code. */
#define Shadow UINT64_C(0x1ffc000)
#define Image UINT64_C(0x7fc15000)
#define ImageCode (Image+0x1000)
#define ImageData (Image+0x19800)
static void split(UINT64 block, UINTN table, UINT64 from, UINT64 to)
{
    for (unsigned i=0;i<512;++i) {
        const UINT64 gpa=block+i*0x1000ull;
        arena[table][i]=(stock_ram.backing_pa+gpa)|(gpa>=from && gpa<to ? 5ull : COLD);
    }
    w01_link(ctl,W01PdRam+(UINTN)(block>>30),(UINTN)((block>>21)&511),table);
}
static void pei_blocks(void)
{
    split(0x1e00000,StockShadowPt,Shadow,Shadow+0x8000);
    split(0x2000000,StockShadowPt+1,Shadow,Shadow+0x8000);
    arena[StockShadowInfo][0]=Shadow;
    split(0x7fc00000,StockPePt,ImageCode,Image+0x1a000);
    StockPeRecord *images=stock_pe_record(ctl);
    images->count=1;
    images->image[0]=(StockPeImage){Image,Image+0x25000,ImageCode,Image+0x1a000,ImageData,Image+0x1b000};
}
static int sealed_shadow(void)
{
    UINT8 *vmcb=pages[0];
    CHECK(!cold()); pei_blocks(); CHECK(owned());
    startup(1,0x9f);
    CHECK(fetch(1,First) && owned());
    /* The page before the shadow and one in the image's block. */
    flat_at(1,Shadow-0x1000); CHECK(fetch(1,Shadow-0x1000) && rights(Shadow-0x1000)==5 && owned());
    flat_at(1,0x7fc01000); CHECK(fetch(1,0x7fc01000) && rights(0x7fc01000)==5 && owned());
    /* A store to the shadow still stops by its name. */
    exits(0,WRITE,Shadow+0x7090); CHECK(stock_shadow_write_stop(vmcb,ctl));
    exits(0,WRITE,First); CHECK(!stock_shadow_write_stop(vmcb,ctl));
    /* The shadow may not be writable. */
    *leaf_of(Shadow)|=2; CHECK(!owned()); *leaf_of(Shadow)&=~2ull; CHECK(owned());
    /* An admitted image: code is writable only in the page that holds data too;
     * its data may not be executable, also when the record names the page. */
    *leaf_of(ImageData)|=2; CHECK(owned()); *leaf_of(ImageData)&=~2ull;
    *leaf_of(ImageCode)|=2; CHECK(!owned()); *leaf_of(ImageCode)&=~2ull; CHECK(owned());
    stock_apstart_grants[stock_apstart_grant_count++]=(StockApstartGrant){(UINT32)(Image>>12),1};
    CHECK(owned());
    *leaf_of(Image)=(stock_ram.backing_pa+Image)|5; CHECK(!owned());
    *leaf_of(Image)=(stock_ram.backing_pa+Image)|COLD; CHECK(owned());
    *leaf_of(0x7fc02000)=(stock_ram.backing_pa+0x7fc02000)|5; CHECK(!owned());
    return 0;
}

/* vCPU 0 enters its first page of the PEI volume, which is sealed. */
#define VolumePage (Volume+0x7000)
static int seal_volume(W01ExecPagePin *pin)
{
    UINT8 *vmcb=pages[0];
    const UINT64 tables=0x11000000;
    UINT64 *guest=(UINT64 *)ram(tables,0x3000); UINT8 *code=ram(VolumePage,0x1000);
    CHECK(guest && code);
    memset(guest,0,0x3000); memset(code,0xc3,0x1000);
    guest[0]=(tables+0x1000)|3; guest[512]=(tables+0x2000)|3; guest[1024+4]=0x800083;
    pin->gpa=VolumePage; hv_sha256(code,0x1000,pin->sha256);
    FIELD(UINT64,Cr3)=tables; FIELD(UINT64,Flags)=2; FIELD(UINT64,Dr7)=0x400; FIELD(UINT64,Rip)=VolumePage;
    exits(0,FETCH,VolumePage);
    CHECK(!stock_peifv_fault(vmcb,ctl,pin,1) && stock_peifv_sealed(ctl,VolumePage) && owned());
    return 0;
}

/* The PEI volume's hash-pinned admission goes on after a grant. */
static int pei_volume(void)
{
    W01ExecPagePin pin;
    CHECK(!cold());
    startup(1,0x9f); CHECK(fetch(1,First));
    flat_at(1,High); CHECK(fetch(1,High));
    CHECK(!seal_volume(&pin) && rights(First)==5);
    exits(0,WRITE,VolumePage);
    { const char *named=stock_peifv_fault(pages[0],ctl,&pin,1); CHECK(named && !strcmp(named,"SEALED PEIFV WRITE")); }
    return 0;
}

/* The rule shared with the owner that judges firmware images by content, while
 * that phase lasts: what a write does to a granted page, whose store is refused
 * and which pages are never granted. Which image is then judged is
 * stock_firmware_image_test.c's subject. */
#define Hob UINT64_C(0x11100000)
#define Loaded UINT64_C(0x7e010000) /* an image of two pages, loaded and not entered */
/* The owners stock_page_exit() asks for a store in 64-bit code, without that of
 * later images, which it asks outside the phase only. */
static BOOLEAN stored(unsigned k)
{
    UINT8 *vmcb=pages[k];
    return (stock_firmware_phase(ctl) && stock_lazy_long_profile(vmcb) && stock_firmware_store(vmcb,ctl,&vcpu[k].lazy)) ||
           stock_lazy_write_page(vmcb,ctl,&vcpu[k].lazy);
}
static BOOLEAN written_by_first(UINT64 at)
{
    UINT8 *vmcb=pages[0];
    exits(0,WRITE,at); FIELD(UINT64,Rip)=0x200000;
    return stored(0) && flush(0);
}
static int begin_phase(void)
{
    W01ExecPagePin pin;
    CHECK(!cold()); pei_blocks(); CHECK(!seal_volume(&pin));
    UINT64 *hob=(UINT64 *)ram(Hob,0x1000); UINT8 *loaded=ram(Loaded,0x1000);
    CHECK(hob && loaded);
    memset(hob,0,0x1000); loaded[0]='M'; loaded[1]='Z';
    hob[0]=0x00380001; hob[6]=Hob+104;
    hob[7]=0x00300002; hob[10]=Loaded; hob[11]=0x2000; hob[12]=3; /* boot services code */
    hob[13]=0x0008ffff;
    arena[StockShadowInfo][1]=Hob;
    CHECK(stock_firmware_phase(ctl) && owned());
    return 0;
}
static int firmware_phase(void)
{
    CHECK(!begin_phase());

    /* Starts on one page that holds a counter: it is written after each. */
    for (unsigned n=0;n<3;++n) {
        init(1); startup(1,0x9f);
        CHECK(fetch(1,First) && rights(First)==5 && stock_apstart_grant_count==1);
        CHECK(written_by_first(First+0x58) && rights(First)==COLD && owned());
    }
    /* An executable page nobody was granted keeps its right: the rule is about
     * start pages only. */
    *leaf_of(0x8000)=(stock_ram.backing_pa+0x8000)|5;
    CHECK(written_by_first(0x8000) && rights(0x8000)==7);
    *leaf_of(0x8000)=(stock_ram.backing_pa+0x8000)|COLD;
    startup(2,0x9f); /* the next one to fault is another vCPU */
    CHECK(fetch(2,First) && rights(First)==5 && stock_apstart_grant_count==2);

    /* A store into a page of its own: in its record, or the one it runs on. */
    exits(1,WRITE,First+0x40);
    CHECK(!asked(1) && !stop && rights(First)==5 && !flush(1));
    flat_at(1,High+0x39); CHECK(fetch(1,High+0x39));
    exits(1,WRITE,First+0x40);
    CHECK(!asked(1) && !stop && rights(First)==5 && !vcpu[1].start_flips);
    flat_at(2,High+0x80); exits(2,WRITE,High+0x100);
    CHECK(!asked(2) && !stop && rights(High)==5 && !vcpu[2].start_flips);
    real_at(2,First); /* the other vCPU's page */
    CHECK(writes(2,High+0x100) && rights(High)==COLD && flush(2) && vcpu[2].start_flips==1 && owned());
    /* Its vCPU has paging on by now and gets the page back. */
    paged_at(1,0x40007a);
    CHECK(fetch(1,High) && rights(High)==5 && stock_apstart_grant_count==3);

    /* Pages of an image: loaded only, admitted, and the sealed PEI core. */
    for (unsigned n=0;n<5;++n) {
        const UINT64 at[5]={Loaded+0x10,Loaded+0x1010,Image+0x10,Shadow,Shadow+0x7000}, before=table_hash();
        flat_at(1,at[n]); exits(1,FETCH,at[n]);
        CHECK(!asked(1) && !stop && before==table_hash() && stock_apstart_grant_count==3);
    }
    flat_at(1,Loaded+0x2000); CHECK(fetch(1,Loaded+0x2000) && rights(Loaded+0x2000)==5 && owned());

    /* The core is admitted: a written start page stays executable again, and no
     * memory is refused for the image in it: loaded, admitted or the PEI core. */
    stock_pe_record(ctl)->core=Image;
    CHECK(!stock_firmware_phase(ctl));
    CHECK(written_by_first(First+0x58) && rights(First)==7 && owned());
    flat_at(1,Loaded+0x10); CHECK(fetch(1,Loaded+0x10));
    flat_at(1,Image+0x10); CHECK(fetch(1,Image+0x10) && rights(Image)==5);
    flat_at(2,Shadow+0x10); CHECK(fetch(2,Shadow+0x10) && rights(Shadow)==5);
    return 0;
}

/* The epoch of the tables, and what a vCPU sees before an entry. The run loop
 * looks after every answer, before another vCPU gets the board lock, and again
 * when a change by another one has ended the guest or the entry. */
static UINT64 epoch;
static void enters(unsigned k) { stock_npf_look(pages[k],ctl,&vcpu[k].npf_retry,&epoch,k); }

/* A fault as the board takes it: the classifier first, then the owners. Their
 * order in stock_page_exit() is the subject of other tests. */
static const char *page_fault(unsigned k, UINT64 info, UINT64 gpa)
{
    UINT8 *vmcb=pages[k];
    BOOLEAN done;
    exits(k,info,gpa);
    const char *named=stock_npf_gate(vmcb,ctl,&vcpu[k].npf_retry,&done);
    if (!done) {
        named=info==WRITE && stored(k) ? 0 : asked(k) ? stop : "NESTED PAGE FAULT";
        if (!named) ++epoch;
    }
    if (!named) enters(k);
    return named;
}
static void long_at(unsigned k, UINT64 at)
{
    UINT8 *vmcb=pages[k];
    FIELD(UINT64,Cr0)=0x80000011u; FIELD(UINT64,GuestEfer)=SVME|0x500; FIELD(UINT64,Cr4)=0x20;
    FIELD(UINT16,Cs+2)=0x29b; FIELD(UINT64,Cs+8)=0; FIELD(UINT64,Rip)=at;
    stock_apstart_exited(&vcpu[k]);
}
/* Started vCPUs on one start page, which holds a counter, as the pinned firmware
 * starts them: vCPU 1 still runs from it, the others are in 64-bit code and
 * count. Each write takes the right to execute, the next fetch of vCPU 1 gets it
 * back. So each of them can report its one instruction again and again, because it
 * had the right and lost it before the instruction ran. From the third started
 * vCPU on one also finds the page writable already when its report is looked at.
 * No vCPU did anything wrong, and the board goes on. */
static int three_on_one_page(unsigned started)
{
    enum { Times=200 };
    const UINT64 counter=First+0x58;
    CHECK(!begin_phase()); epoch=0;
    for (unsigned k=1;k<=started;++k) { startup(k,0x9f); enters(k); }
    for (unsigned k=1;k<=started;++k) CHECK(!page_fault(k,FETCH,First) && rights(First)==5 && stock_apstart_grant_count==1);
    for (unsigned k=2;k<=started;++k) { long_at(k,High+0x83); enters(k); }
    for (unsigned n=1;n<=Times;++n) {
        for (unsigned k=2;k<=started;++k) CHECK(!page_fault(k,WRITE,counter) && rights(First)==COLD);
        enters(1);
        CHECK(!page_fault(1,FETCH,First) && rights(First)==5);
        for (unsigned k=2;k<=started;++k) enters(k);
    }
    CHECK(vcpu[1].npf_retry.longest==Times && stock_apstart_grant_count==1 && owned());
    for (unsigned k=2;k<=started;++k) CHECK(vcpu[k].npf_retry.longest==Times-1);
    CHECK(!strstr(serial,"HV:NPF:CLASS="));
    return 0;
}

#if HV_APSTART_OBSERVE
static int said(const char *line) { return strstr(serial,line)!=0; }
static unsigned lines(const char *head)
{
    unsigned n=0;
    for (const char *p=serial;(p=strstr(p,head))!=0;++p) ++n;
    return n;
}
#define V1 "HV:APSTART:V=0000000000000001:N="
static int observation(void)
{
    UINT8 *vmcb=pages[1];
    CHECK(!cold()); startup(1,0x9f); stock_apstart_lines=0;
    CHECK(fetch(1,First));
    CHECK(!strcmp(serial+strlen(serial)-strlen("INFO=0000000100000015\r\n"),"INFO=0000000100000015\r\n"));
    CHECK(said(V1 "0000000000000001:EXEC:MODE=real:CS=000000000009F000:RIP=0000000000000000:GPA=000000000009F000:"));
    FIELD(UINT64,Rip)=0x10; CHECK(writes(1,First+0x40));
    CHECK(said(V1 "0000000000000002:WRITE:MODE=real:CS=000000000009F000:RIP=0000000000000010:GPA=000000000009F040:"
               "INFO=0000000100000007:SELF=0000000000000001\r\n"));
    flat_at(1,High); CHECK(fetch(1,High) && said(V1 "0000000000000003:EXEC:MODE=protected:"));
    CHECK(writes(1,First+0x40) && said(":SELF=0000000000000000\r\n"));
    /* Exits a handler serves, and what the boards stops on. */
    FIELD(UINT64,ExitCode)=0x7b; FIELD(UINT64,Info1)=0x00700010; stock_apstart_observe_exit(&vcpu[1]);
    CHECK(said(V1 "0000000000000005:IO:MODE=protected:") && said(":GPA=0000000000000070:INFO=0000000000700010\r\n"));
    FIELD(UINT64,ExitCode)=0x7c; FIELD(UINT64,Info1)=1; frames[1][1]=0xc0000080u; stock_apstart_observe_exit(&vcpu[1]);
    CHECK(said(":MSR:MODE=protected:") && said(":GPA=00000000C0000080:INFO=0000000000000001\r\n"));
    FIELD(UINT64,ExitCode)=0x72; FIELD(UINT64,Rax)=0x40000000; stock_apstart_observe_exit(&vcpu[1]);
    CHECK(said(":CPUID:MODE=protected:") && said(":GPA=0000000040000000:"));
    FIELD(UINT64,ExitCode)=0x14; stock_apstart_observe_exit(&vcpu[1]); CHECK(said(":CR4:"));
    FIELD(UINT64,ExitCode)=0x78; stock_apstart_observe_exit(&vcpu[1]); CHECK(said(":HLT:"));
    { const size_t before=strlen(serial); FIELD(UINT64,ExitCode)=0x61; stock_apstart_observe_exit(&vcpu[1]); CHECK(strlen(serial)==before); }
    exits(1,FINAL|4,0xfee00020); FIELD(UINT64,0xd0)=0x20a103; FIELD(UINT64,0xd8)=7; stock_apstart_observe_refused(&vcpu[1]);
    CHECK(said(":MMIO:MODE=protected:") && said(":GPA=00000000FEE00020:INFO=0000000100000004:INSN=000000000020A103_0000000000000007\r\n"));
    exits(1,FETCH,High+0x5000); stock_apstart_observe_refused(&vcpu[1]);
    CHECK(said(":REFUSED:MODE=protected:") && said(":GPA=000000007E005000:INFO=0000000100000015\r\n"));
    /* 64-bit code: the totals, and no step after it. */
    FIELD(UINT64,Cr0)=0x80000011u; FIELD(UINT64,GuestEfer)=SVME|0x500; FIELD(UINT16,Cs+2)=0x29b;
    stock_apstart_exited(&vcpu[1]); stock_apstart_exited(&vcpu[1]);
    CHECK(lines(":LONG:MODE=long:")==1 && said(":PAGES=0000000000000002:HIGH=0000000000000001:FLIPS=0000000000000002:STEPS="));
    { const size_t before=strlen(serial); FIELD(UINT64,ExitCode)=0x72; stock_apstart_observe_exit(&vcpu[1]); CHECK(strlen(serial)==before); }

    /* The bounds: of a start, and of the boot with its one closing line. */
    init(1); startup(1,0x9f); serial[0]=0;
    FIELD(UINT64,ExitCode)=0x72;
    for (unsigned n=0;n<2*STOCK_APSTART_START_LINES;++n) stock_apstart_observe_exit(&vcpu[1]);
    CHECK(lines(V1)==STOCK_APSTART_START_LINES);
    CHECK(lines("HV:APSTART:CUT:")==1 && said("HV:APSTART:CUT:V=0000000000000001:N=0000000000000021\r\n"));
    /* What the board stops on is told after the cut too. */
    exits(1,FETCH,High+0x5000); stock_apstart_observe_refused(&vcpu[1]);
    CHECK(lines(V1)==STOCK_APSTART_START_LINES+1 && said(":REFUSED:MODE=real:"));
    stock_apstart_end(&vcpu[1],"INIT"); CHECK(lines(V1)==STOCK_APSTART_START_LINES+2 && said(":INIT:MODE=real:"));
    stock_apstart_lines=STOCK_APSTART_BOOT_LINES-1; serial[0]=0;
    for (unsigned n=0;n<3;++n) stock_apstart_end(&vcpu[1],"INIT");
    CHECK(lines(V1)==1 && lines("HV:APSTART:CUT:LINES=0000000000000800\r\n")==1);

    /* The admitted DXE core is told once, and not before there is one; which
     * core is admitted is stock_firmware_image_test.c's subject. */
    serial[0]=0; stock_apstart_core_told=FALSE;
    stock_apstart_observe_dxe_core(0); CHECK(!serial[0]);
    stock_apstart_observe_dxe_core(Image); stock_apstart_observe_dxe_core(Image);
    CHECK(!strcmp(serial,"HV:APSTART:DXECORE:CHECKED:BASE=000000007FC15000\r\n"));
    return 0;
}
#endif

int main(void)
{
    UINT8 *reserve=VirtualAlloc(0,(size_t)(Q35_LOW_DRAM_BYTES+Q35_LOW_DRAM_ALIGNMENT),MEM_RESERVE,PAGE_NOACCESS);
    CHECK(reserve);
    dram=(UINT8 *)(((UINTN)reserve+Q35_LOW_DRAM_ALIGNMENT-1)&~(UINTN)(Q35_LOW_DRAM_ALIGNMENT-1));
    CHECK(!first_fetch());
    CHECK(!refusals());
    CHECK(!crossing());
    CHECK(!rebuilt_block());
    CHECK(!begin_and_end());
    CHECK(!writes_to_start_pages());
    CHECK(!limits());
    CHECK(!audit());
    CHECK(!sealed_shadow());
    CHECK(!pei_volume());
    CHECK(!firmware_phase());
    for (unsigned n=2;n<Vcpus;++n) CHECK(!three_on_one_page(n));
#if HV_APSTART_OBSERVE
    CHECK(!observation());
    puts("stock apstart: PASS (observation image: pages and writes beyond the limits admitted, every step printed within its bounds)");
#else
    puts("stock apstart: PASS (a started vCPU's first pages admitted before 64-bit mode and nothing else; pages per vCPU and boot, writes per start; the audit accepts recorded pages only; shadow stop and PEI volume admission kept)");
#endif
    return 0;
}
