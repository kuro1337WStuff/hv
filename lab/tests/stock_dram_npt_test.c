/* Nested tables, page owners and the FP entry gate of the stock board on
 * authored exits. The VMCB is not a page of the control arena: every owner
 * must reach the tables through the arena base alone, and the arena's first
 * page, poisoned, must stay as it was.
 *
 * 64-bit host, from the repository root (no EDK2, media, SVM or VM):
 * cc -std=c11 -O2 -Wall -Wextra -Werror lab/tests/stock_dram_npt_test.c -o stock-npt
 * cl /nologo /std:c11 /O2 /W4 /WX lab\tests\stock_dram_npt_test.c /Fe:stock-npt.exe
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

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
typedef int8_t INT8;
typedef int32_t INT32;
typedef int64_t INT64;
#ifdef _MSC_VER
#include <intrin.h>
#else
/* fixed_vmcb_defaults is not called by this control. */
extern UINT64 __readmsr(unsigned int);
#endif
/* The cold map reads the host MTRRs and CPUID through two seams in
 * firmware/w01_memory.h. Without replacements a host run executes RDMSR and
 * dies with a privileged-instruction fault. Model one write-back range over
 * everything, as stock_npt_paths_test.c does: this control checks the DRAM
 * layout, not the MTRR split. The modelled processor has no FlushByAsid, so
 * every narrowing edit below must request TLB_CONTROL 01h; the 03h choice
 * is covered by stock_npt_paths_test.c and stock_npt_invalidate_test.c. */
static void test_cpuid(int r[4], int leaf)
{
    r[0]=r[1]=r[2]=r[3]=0;
    if (leaf==1) r[3]=1<<12;                                          /* MTRR */
    if ((unsigned)leaf==0x80000008u) r[0]=48;                         /* physical address bits */
    if ((unsigned)leaf==0x8000000au) { r[1]=0x8000; r[3]=1; }         /* NASID; NP, no FlushByAsid */
    if ((unsigned)leaf==0x80000001u) r[3]=1<<26;                      /* 1 GiB pages */
}
static UINT64 test_rdmsr(UINT32 index)
{
    switch (index) {
    case 0xfe: return 0x508;  /* VCNT 8, FIX */
    case 0x2ff: return 0xc00; /* E, FE, default UC */
    case 0x200: return 6;     /* WB, base 0 */
    case 0x201: return 0x800; /* valid, empty mask: everything */
    default: return 0;
    }
}
#define STOCK_NPT_RDMSR(index) test_rdmsr((UINT32)(index))
#define STOCK_NPT_CPUID(regs,leaf) test_cpuid(regs,leaf)
#include "../../firmware/fixed_vmcb.h"
#include "../../firmware/q35_low_ram.h"
#include "../../firmware/hv_sha256.h"
static Q35LowRam stock_ram;
#include "../../firmware/stock_port_exit.h"
#include "../../firmware/stock_switch.h"
#include "../../firmware/stock_flash_xip.h"
#include "../../firmware/stock_mmio_exit.h"
#include "../../firmware/stock_shadow_seal.h"
#include "../../firmware/stock_pei_fetch.h"
static StockPortLast vport; /* the one vCPU's port last-call record (StockVcpu.port) */
static StockEvents ev;      /* the one vCPU's event state (StockVcpu.events) */
/* Host control has no UART; the firmware's serial diagnostics are discarded. */
static void stock_uart(const char *s) { (void)s; }
static void stock_uart_hex(UINT64 v) { (void)v; }
#define CHECK(e) do { if (!(e)) { fprintf(stderr, "line %d: %s\n", __LINE__, #e); return 1; } } while (0)
/* Back the test's low-memory data, PEIFV, HOB and shadow samples. The high
 * remainder is walked numerically, not allocated or dereferenced. */
static struct {
    _Alignas(4096) UINT64 tables[StandaloneGuestPages][512];
    UINT8 ram_prefix[Q35_LOW_DRAM_ALIGNMENT-1+0x2004000];
} arena;
#define control arena.tables
static StockArena *const ctl=(StockArena *)arena.tables; /* the control arena */
_Alignas(4096) static UINT8 vcpu_vmcb[4096];    /* the VMCB of the vCPU: no arena page */
enum { Poison=0xe7 };                           /* fills arena page Vmcb, which no call here owns */
static int poison_kept(void)
{
    for (unsigned i=0;i<4096;++i) if (w01_page(ctl,Vmcb)[i]!=Poison) return 0;
    return 1;
}
_Static_assert(sizeof(UINTN)==8,"64-bit host only");
/* Only these six page-table pages are dereferenced by the separate identity
 * check below. The NPT audit treats the synthetic L1-physical frames as numbers. */
_Alignas(4096) static UINT64 window[6][512];

static UINT64 model_pa;
static UINT32 executable_gpas[2];
/* Follow each emitted NPT link through private control pages. Check every leaf
 * and compare every represented frame against the admitted DRAM/flash objects. */
static int walk(const UINT64 *table, unsigned shift, UINT64 prefix, unsigned *leaves)
{
    const UINT64 nx = UINT64_C(1) << 63;
    for (unsigned i=0;i<512;++i) {
        UINT64 entry=table[i], gpa=prefix|((UINT64)i<<shift);
        if (!(entry&1)) continue;
        if (shift==21 && (entry&0x80)) {
            CHECK(gpa>=0x200000 && gpa<0x80000000);
            CHECK(entry==((model_pa+gpa)|nx|0x87));
            *leaves+=512;
        } else if (shift>12) {
            UINT64 addr=entry&~UINT64_C(4095);
            CHECK(((entry&4095)&~0x20ull)==7 && addr>=(UINTN)control && addr<(UINTN)control[W01Flash]);
            CHECK(!walk((const UINT64 *)(UINTN)addr,shift-9,gpa,leaves));
        } else if (gpa<0x200000) {
            CHECK(gpa<0xa0000 || gpa>=0x100000);
            CHECK(entry==((model_pa+gpa)|nx|7));
            ++*leaves;
        } else if (gpa<0x80000000) {
            BOOLEAN executable=gpa==executable_gpas[0] || gpa==executable_gpas[1];
            CHECK((entry&~0x60ull)==((model_pa+gpa)|(executable?5ull:(nx|7ull))));
            ++*leaves;
        } else {
            CHECK(gpa>=0xffc00000 && gpa<=0xfffff000);
            UINT64 expected=(UINTN)control[W01Flash+((gpa-0xffc00000)>>12)];
            CHECK(entry==(expected|nx|(gpa<0xffc84000?7u:5u)));
            ++*leaves;
        }
    }
    return 0;
}

/* Optional authenticated-media controls. The ordinary no-argument NPT
 * fixture remains self-contained. Read exact files; never write the inputs. */
static int read_fd(const char *name, UINT8 *out, size_t bytes)
{
    FILE *f;
#ifdef _MSC_VER
    if (fopen_s(&f,name,"rb")) return 0;
#else
    f=fopen(name,"rb");
    if (!f) return 0;
#endif
    int ok=fread(out,1,bytes,f)==bytes && fgetc(f)==EOF && !ferror(f);
    return fclose(f)==0 && ok;
}

static uint64_t mmio_ns(void *clock) { return *(const uint64_t *)clock; }

/* Authored, final-data #NPFs in the hardware layout. A high virtual alias,
 * not identity, points at the device. No guest address is used as a host PA. */
static StockXapic vapic=STOCK_XAPIC_COLD; /* the one vCPU's local APIC (StockVcpu.apic) */
static StockMmioLast vmmio; /* the one vCPU's MMIO last-call record (StockVcpu.mmio) */
static int check_apic_exit(UINT8 *vmcb, StockPeiPorts *board, UINT64 *guest, UINT64 high)
{
    const UINT64 ip=0x100000, read_fault=(1ull<<32)|4;
    UINT64 frame[14]={0}, now=123;
    board->elapsed_ns=mmio_ns; board->clock_context=&now;
    guest[1536]=STOCK_APIC_BASE|3;
    FIELD(UINT64,Flags)=2; FIELD(UINT64,Rip)=ip; FIELD(UINT64,ExitCode)=0x400;
    FIELD(UINT64,Info1)=read_fault; FIELD(UINT64,Info2)=STOCK_APIC_BASE+0xf0;
    FIELD(UINT64,NextRip)=~0ull; FIELD(UINT64,Rax)=~0ull;
    FIELD(UINT8,0xd0)=15; FIELD(UINT8,0xd1)=0x8b; FIELD(UINT8,0xd2)=0x07;
    frame[5]=high+0xf0; /* MOV EAX,[RDI], distinct high VA */
    CHECK(!stock_mmio_mov_exit(vmcb,ctl,board,&vapic,frame,0,&vmmio,&ev) && FIELD(UINT64,Rax)==~0ull);
    CHECK(stock_mmio_mov_exit(vmcb,ctl,board,&vapic,frame,0x80,&vmmio,&ev) && FIELD(UINT64,Rax)==0xff &&
          FIELD(UINT64,Rip)==ip+2 && guest[1536]==(STOCK_APIC_BASE|0x23));
    FIELD(UINT64,Info1)=read_fault|2; FIELD(UINT8,0xd0)=3;
    FIELD(UINT8,0xd1)=0x44; FIELD(UINT8,0xd2)=0x89; FIELD(UINT8,0xd3)=0x23;
    frame[0]=high+0xf0; frame[10]=UINT64_C(0xcafef00d000001ff); /* MOV [RBX],R12D */
    guest[1536]=0x600003; /* same offset, but the operand translates to RAM */
    CHECK(!stock_mmio_mov_exit(vmcb,ctl,board,&vapic,frame,0x80,&vmmio,&ev) && guest[1536]==0x600003);
    guest[1536]=STOCK_APIC_BASE|3;
    FIELD(UINT8,0xd0)=2; CHECK(!stock_mmio_mov_exit(vmcb,ctl,board,&vapic,frame,0x80,&vmmio,&ev));
    FIELD(UINT8,0xd0)=3; FIELD(UINT64,Info1)=read_fault;
    CHECK(!stock_mmio_mov_exit(vmcb,ctl,board,&vapic,frame,0x80,&vmmio,&ev));
    FIELD(UINT64,Info1)=read_fault|2|(1ull<<33); CHECK(!stock_mmio_mov_exit(vmcb,ctl,board,&vapic,frame,0x80,&vmmio,&ev));
    FIELD(UINT64,Info1)=read_fault|2; FIELD(UINT32,0x88)=1u<<31;
    CHECK(!stock_mmio_mov_exit(vmcb,ctl,board,&vapic,frame,0x80,&vmmio,&ev)); FIELD(UINT32,0x88)=0;
    UINT64 *absent=&control[W01PdFlash][(STOCK_APIC_BASE>>21)&511];
    *absent=0x87; CHECK(!stock_mmio_mov_exit(vmcb,ctl,board,&vapic,frame,0x80,&vmmio,&ev)); *absent=0;
    CHECK(vapic.svr==0xff && FIELD(UINT64,Rip)==ip+2 && guest[1536]==(STOCK_APIC_BASE|3));
    CHECK(stock_mmio_mov_exit(vmcb,ctl,board,&vapic,frame,0x80,&vmmio,&ev) && vapic.svr==0x1ff &&
          FIELD(UINT64,Rip)==ip+5 && guest[1536]==(STOCK_APIC_BASE|0x63) && *absent==0);
    /* A Windows lazy W^X flip leaves the exact backing frame writable with
     * NPT.NX clear. It may be recycled as a guest paging frame, so the
     * software store resolver must accept P|W|U while still refusing an
     * execute-only (|5), foreign-backing or zero leaf. */
    {
        UINT64 *slot=&control[W01PtRam][0];
        UINT64 saved=*slot;
        /* GPA 0 is the first leaf of the low 2 MiB table (W01PtRam[0]). */
        const UINT64 addr=0;
        UINT64 pa=0;
        CHECK(q35_low_ram_span(&stock_ram,addr,1,&pa));
        UINT64 want=pa|7ull;
        *slot=want;
        CHECK(stock_ram_write_at(vmcb,ctl,addr)==(UINT8 *)(UINTN)pa);
        *slot=want|W01_NX;
        CHECK(stock_ram_write_at(vmcb,ctl,addr)==(UINT8 *)(UINTN)pa);
        *slot=pa|5ull;
        CHECK(stock_ram_write_at(vmcb,ctl,addr)==NULL);
        *slot=(pa+0x1000)|7ull;
        CHECK(stock_ram_write_at(vmcb,ctl,addr)==NULL);
        *slot=0;
        CHECK(stock_ram_write_at(vmcb,ctl,addr)==NULL);
        *slot=saved;
    }
    board->elapsed_ns=NULL; board->clock_context=NULL;
    return 0;
}

/* All aperture examples use [RBX] via a high virtual alias. Keep the guest
 * walk clean so a refused transaction detects even a premature A-bit write. */
static void aperture_fault(UINT8 *vmcb, UINT64 frame[14], UINT64 *guest, UINT64 high,
                           UINT64 gpa, int store, const UINT8 *insn, UINT8 length)
{
    guest[256]=0x401003; guest[512]=0x402003; guest[1024]=0x403003;
    guest[1536]=(gpa&~0xfffull)|3;
    frame[0]=high+(gpa&0xfff);
    FIELD(UINT64,ExitCode)=0x400;
    FIELD(UINT64,Info1)=(1ull<<32)|4|(store?2u:0u);
    FIELD(UINT64,Info2)=gpa;
    FIELD(UINT8,0xd0)=length;
    memcpy(vmcb+0xd1,insn,length);
}

/* Compare the initially stopped state to the state *after* refusal, not
 * to a reset template. In particular even CF8 and unused GPRs must survive. */
static int refused_mmio(UINT8 *vmcb, StockPeiPorts *board, UINT64 frame[14], UINT64 *guest)
{
    UINT8 before[W01Page], devices[sizeof(*board)];
    UINT64 regs[14], a=guest[256], b=guest[512], c=guest[1024], d=guest[1536];
    memcpy(before,vmcb,sizeof(before)); memcpy(devices,board,sizeof(devices));
    memcpy(regs,frame,sizeof(regs));
    return !stock_mmio_mov_exit(vmcb,ctl,board,&vapic,frame,0x80,&vmmio,&ev) &&
           !memcmp(before,vmcb,sizeof(before)) && !memcmp(devices,board,sizeof(devices)) &&
           !memcmp(regs,frame,sizeof(regs)) && guest[256]==a && guest[512]==b &&
           guest[1024]==c && guest[1536]==d;
}

static int cf8_write(StockPeiPorts *board, UINT32 selector, UINT32 value)
{
    return stock_pei_port(board,0xcf8,4,0,&selector) && stock_pei_port(board,0xcfc,4,0,&value);
}

static int check_aperture_exit(UINT8 *vmcb, UINT64 *guest, UINT64 high)
{
    StockPeiPorts board=STOCK_PEI_COLD(&stock_ram);
    vapic=(StockXapic)STOCK_XAPIC_COLD;
    UINT64 frame[14]={0}, now=123;
    board.elapsed_ns=mmio_ns; board.clock_context=&now;
    const UINT64 gcs=0xfed1f410, pm=0xe00f8040, acpi=pm+4, did=0xe0000002;
    /* Pinned PciHostBridgeDxe: ordinary read helpers at RVAs 38bc, 367c,
     * 3778. The MOVZX variants at 366f and 376c also occur in this binary.
     * GCS is a documented host control, not an observed firmware read. */
    const UINT8 rd[]={0x44,0x8b,0x23}, wr[]={0x89,0x03}, wr8[]={0x88,0x03};
    const UINT8 sil[]={0x40,0x8a,0x33}, si[]={0x66,0x8b,0x33};
    const UINT8 zx8[]={0x0f,0xb6,0x03}, zx16[]={0x0f,0xb7,0x03};
    UINT64 ip=FIELD(UINT64,Rip);
    aperture_fault(vmcb,frame,guest,high,gcs,0,rd,sizeof(rd));
    CHECK(refused_mmio(vmcb,&board,frame,guest));
    CHECK(cf8_write(&board,0x8000f8f0,0xfed1c001));
    frame[10]=~0ull;
    CHECK(stock_mmio_mov_exit(vmcb,ctl,&board,&vapic,frame,0x80,&vmmio,&ev) && frame[10]==0x20 &&
          FIELD(UINT64,Rip)==ip+sizeof(rd) && guest[1536]==((gcs&~0xfffull)|0x23));
    aperture_fault(vmcb,frame,guest,high,pm,0,rd,sizeof(rd));
    CHECK(refused_mmio(vmcb,&board,frame,guest));
    CHECK(cf8_write(&board,0x80000060,0) && cf8_write(&board,0x80000064,0) &&
          cf8_write(&board,0x80000060,0xe0000001) && cf8_write(&board,0x8000f840,0x601));
    CHECK(stock_mmio_mov_exit(vmcb,ctl,&board,&vapic,frame,0x80,&vmmio,&ev) && frame[10]==0x601 &&
          board.pci_address==0x8000f840);

    aperture_fault(vmcb,frame,guest,high,pm,1,wr,sizeof(wr));
    FIELD(UINT64,Rax)=0; /* disable PMBASE over ECAM, observe through CF8 */
    UINT32 value=0;
    CHECK(stock_mmio_mov_exit(vmcb,ctl,&board,&vapic,frame,0x80,&vmmio,&ev) &&
          guest[1536]==((pm&~0xfffull)|0x63) &&
          stock_pei_port(&board,0xcfc,4,1,&value) && value==1);
    CHECK(cf8_write(&board,0x8000f840,0x601));
    aperture_fault(vmcb,frame,guest,high,acpi,1,wr8,sizeof(wr8));
    FIELD(UINT64,Rax)=UINT64_C(0x1223334444555580);
    CHECK(stock_mmio_mov_exit(vmcb,ctl,&board,&vapic,frame,0x80,&vmmio,&ev) && FIELD(UINT64,Rax)==UINT64_C(0x1223334444555580));
    const UINT64 initial=UINT64_C(0xcafef00ddeadbeef);
    frame[4]=initial; /* RSI: SIL and SI retain non-destination bits */
    aperture_fault(vmcb,frame,guest,high,acpi,0,sil,sizeof(sil));
    CHECK(stock_mmio_mov_exit(vmcb,ctl,&board,&vapic,frame,0x80,&vmmio,&ev) && frame[4]==((initial&~0xffull)|0x80));
    aperture_fault(vmcb,frame,guest,high,did,0,si,sizeof(si));
    CHECK(stock_mmio_mov_exit(vmcb,ctl,&board,&vapic,frame,0x80,&vmmio,&ev) && frame[4]==((initial&~0xffffull)|0x29c0));
    aperture_fault(vmcb,frame,guest,high,acpi,0,zx8,sizeof(zx8));
    CHECK(stock_mmio_mov_exit(vmcb,ctl,&board,&vapic,frame,0x80,&vmmio,&ev) && FIELD(UINT64,Rax)==0x80);
    FIELD(UINT64,Rax)=~0ull;
    aperture_fault(vmcb,frame,guest,high,did,0,zx16,sizeof(zx16));
    CHECK(stock_mmio_mov_exit(vmcb,ctl,&board,&vapic,frame,0x80,&vmmio,&ev) && FIELD(UINT64,Rax)==0x29c0);

    aperture_fault(vmcb,frame,guest,high,acpi,0,rd,sizeof(rd)); /* bad register width */
    CHECK(refused_mmio(vmcb,&board,frame,guest));
    aperture_fault(vmcb,frame,guest,high,pm,1,wr,sizeof(wr));
    FIELD(UINT64,Rax)=0xa01; /* provider refuses remap; D not acquired */
    CHECK(refused_mmio(vmcb,&board,frame,guest));
    aperture_fault(vmcb,frame,guest,high,gcs,0,rd,sizeof(rd));
    frame[0]=high+0xfff; /* split, unaligned dword */
    CHECK(refused_mmio(vmcb,&board,frame,guest));
    frame[0]=high+(gcs&0xfff);
    guest[1536]=(pm&~0xfffull)|3; /* same offset, different translated page */
    CHECK(refused_mmio(vmcb,&board,frame,guest));
    aperture_fault(vmcb,frame,guest,high,pm,0,rd,sizeof(rd));
    Q35LowRam copy=stock_ram;
    board.ram=&copy; CHECK(refused_mmio(vmcb,&board,frame,guest)); board.ram=&stock_ram;
    UINT64 *link=&control[W01Pdpt][3], saved=*link;
    *link=(UINTN)control[W01PdRam]|7;
    CHECK(refused_mmio(vmcb,&board,frame,guest)); *link=saved;
    UINT64 *pde=&control[W01PdFlash][(pm>>21)&511];
    *pde=0x87; CHECK(refused_mmio(vmcb,&board,frame,guest)); *pde=0;
    FIELD(UINT64,NestedCr3)=(UINTN)control[HostSave];
    CHECK(refused_mmio(vmcb,&board,frame,guest)); FIELD(UINT64,NestedCr3)=(UINTN)control[Pml4];
    FIELD(UINT8,0xd1)=0x48; /* REX.W: never truncate an eight-byte operand */
    CHECK(refused_mmio(vmcb,&board,frame,guest));
    aperture_fault(vmcb,frame,guest,high,acpi,0,sil+1,2); /* DH without REX */
    CHECK(refused_mmio(vmcb,&board,frame,guest));

    /* A forged final fault plus a deleted RAM/flash PDE must never turn a
     * mapped guest region into a device, even with the same low offset. */
    aperture_fault(vmcb,frame,guest,high,0x200040,0,rd,sizeof(rd));
    pde=&control[W01PdRam][1]; saved=*pde; *pde=0;
    CHECK(refused_mmio(vmcb,&board,frame,guest)); *pde=saved;
    aperture_fault(vmcb,frame,guest,high,W01_FLASH_GPA+0x40,0,rd,sizeof(rd));
    pde=&control[W01PdFlash][510]; saved=*pde; *pde=0;
    CHECK(refused_mmio(vmcb,&board,frame,guest)); *pde=saved;
    CHECK(cf8_write(&board,0x80000060,0) && cf8_write(&board,0x8000f8f0,0));
    aperture_fault(vmcb,frame,guest,high,pm,0,rd,sizeof(rd));
    CHECK(refused_mmio(vmcb,&board,frame,guest));
    aperture_fault(vmcb,frame,guest,high,gcs,0,rd,sizeof(rd));
    CHECK(refused_mmio(vmcb,&board,frame,guest));
    return 0;
}

/* Run the PEIFV fault dispatcher with an independently translated tail.
 * VA 842000 maps to GPA 844000; treating the GPAs as adjacent must fail. */
static int check_split_fetch(UINT8 *vmcb, UINT64 *guest)
{
    const UINT64 head=0x841000, tail=0x844000;
    W01ExecPagePin pins[2]={{.gpa=head},{.gpa=tail}};
    for (unsigned i=0;i<2;++i) hv_sha256((UINT8 *)(UINTN)(model_pa+pins[i].gpa),W01Page,pins[i].sha256);
    UINT64 *pt=guest+1536;
    for (unsigned i=0;i<512;++i) pt[i]=(0x800000ull+(UINT64)i*W01Page)|3;
    pt[0x42]=tail|3; guest[1028]=0x403003;
    FIELD(UINT64,Rip)=head+0xfff; FIELD(UINT64,Info2)=tail;
    CHECK(stock_peifv_fault(vmcb,ctl,pins,2) && !stock_peifv_sealed(ctl,tail));
    FIELD(UINT64,Info2)=head; CHECK(!stock_peifv_fault(vmcb,ctl,pins,2));
    FIELD(UINT8,TlbControl)=0; FIELD(UINT64,Info2)=head+W01Page;
    CHECK(stock_peifv_fault(vmcb,ctl,pins,2)); /* wrong/assumed physical neighbor */
    FIELD(UINT64,Info2)=tail; FIELD(UINT64,Rip)=head+0xff1;
    CHECK(stock_peifv_fault(vmcb,ctl,pins,2)); /* even 15 bytes cannot cross */
    FIELD(UINT64,Rip)=head+0xff2;
    FIELD(UINT64,Info1)|=1ull<<33; CHECK(stock_peifv_fault(vmcb,ctl,pins,2)); FIELD(UINT64,Info1)^=1ull<<33;
    FIELD(UINT64,GuestEfer)|=0x800; pt[0x42]|=W01_NX;
    CHECK(stock_peifv_fault(vmcb,ctl,pins,2)); pt[0x42]^=W01_NX; FIELD(UINT64,GuestEfer)^=0x800;
    pins[1].sha256[7]^=1; CHECK(stock_peifv_fault(vmcb,ctl,pins,2)); pins[1].sha256[7]^=1;
    CHECK(FIELD(UINT8,TlbControl)==0 && !stock_peifv_sealed(ctl,tail));
    CHECK(!stock_peifv_fault(vmcb,ctl,pins,2) && stock_peifv_sealed(ctl,tail) &&
          FIELD(UINT64,Rip)==head+0xff2 && FIELD(UINT8,TlbControl)==1 && stock_npt_owned(vmcb,ctl,FALSE));
    FIELD(UINT64,Info1)=(1ull<<32)|3;
    CHECK(!strcmp(stock_peifv_fault(vmcb,ctl,pins,2),"SEALED PEIFV WRITE"));
    guest[1028]=0x800083; FIELD(UINT8,TlbControl)=0;
    return 0;
}

static int check_shadow_view(UINT8 *vmcb, char **captures)
{
    const UINT64 base=0x1ffc000, hob=0x1800000, bytes=0x8000;
    UINT8 *sample=(UINT8 *)(UINTN)(model_pa+base), *list=(UINT8 *)(UINTN)(model_pa+hob);
    const UINT64 high=0xffff800000000000ull;
    UINT64 *guest=(UINT64 *)(UINTN)(model_pa+0x400000);
    guest[0]=guest[256]=0x401003; guest[512]=0x402003;
    for (unsigned i=0;i<=16;++i) guest[1024+i]=((UINT64)i<<21)|0x83;
    FIELD(UINT64,Cr0)=0x80000001; FIELD(UINT64,Cr3)=0x400000; FIELD(UINT64,Cr4)=0x20;
    FIELD(UINT64,GuestEfer)=0x500; FIELD(UINT16,Cs+2)=0x29b; FIELD(UINT64,Flags)=2;
    FIELD(UINT64,0x488)=high+0x1830008;
    *(UINT64 *)(UINTN)(model_pa+0x1830000)=high+0x1810008;
    UINT64 *private_data=(UINT64 *)(UINTN)(model_pa+0x1810000);
    private_data[0]=0x43696550; private_data[1]=high+0x1820000; private_data[25]=hob;
    *(UINT64 *)(UINTN)(model_pa+0x1820000)=0x5652455320494550ull;
    UINT64 *h=(UINT64 *)list;
    h[0]=0x00380001; h[1]=9; h[2]=base+bytes; h[3]=hob; h[4]=base; h[5]=hob+112; h[6]=hob+104;
    h[7]=0x00300002; h[8]=h[9]=0; h[10]=base; h[11]=bytes; h[12]=3; h[13]=0x0008ffff;
    sample[0]=0x12; sample[bytes-1]=0x34;
    FIELD(UINT64,ExitCode)=0x400; FIELD(UINT64,Info1)=(1ull<<32)|0x15;
    FIELD(UINT64,Rip)=FIELD(UINT64,Info2)=base+0x5457; FIELD(UINT8,TlbControl)=0;
    StockShadowView v={0};
    StockPeiPorts board=STOCK_PEI_COLD(&stock_ram);
    vapic=(StockXapic)STOCK_XAPIC_COLD;
    UINT64 frame[14]={0};
    FIELD(UINT64,ExitCode)=0x7b; FIELD(UINT64,Rip)=0x800000;
    FIELD(UINT64,Info1)=(0x21ull<<16)|0x210; FIELD(UINT64,Info2)=0x800002;
    FIELD(UINT64,Rax)=0x12345678800000b2ull;
    CHECK(stock_port_exit(vmcb,ctl,&board,frame,&vport,&ev) && FIELD(UINT64,Rip)==0x800002);
    FIELD(UINT64,Info1)|=1; FIELD(UINT64,Info2)+=2; FIELD(UINT64,Rax)=0xabcdeeffffffff00ull;
    CHECK(stock_port_exit(vmcb,ctl,&board,frame,&vport,&ev) && FIELD(UINT64,Rax)==0xabcdeeffffffffb2ull);
    FIELD(UINT64,Info1)=(0xcd8ull<<16)|0x241; FIELD(UINT64,Info2)+=1;
    CHECK(stock_port_exit(vmcb,ctl,&board,frame,&vport,&ev) && FIELD(UINT64,Rax)==0xffffffffu);
    FIELD(UINT64,Info1)=(0x21ull<<16)|0x210; FIELD(UINT64,Info2)=FIELD(UINT64,Rip);
    CHECK(!stock_port_exit(vmcb,ctl,&board,frame,&vport,&ev));
    FIELD(UINT64,Info1)|=1; ++FIELD(UINT64,Info2);
    CHECK(stock_port_exit(vmcb,ctl,&board,frame,&vport,&ev) && FIELD(UINT64,Rax)==0xffffffb2u);
    FIELD(UINT64,ExitCode)=0x400; FIELD(UINT64,Info1)=(1ull<<32)|0x15;
    FIELD(UINT64,Rip)=FIELD(UINT64,Info2)=base+0x5457;
    CHECK(stock_shadow_view(vmcb,ctl,&v) && v.image==sample && v.hobs==list && v.base==base &&
          v.hob==hob && v.hob_bytes==112 && v.image[0]==0x12 && v.image[bytes-1]==0x34);
    FIELD(UINT64,Info2)=base+0x5000;
    CHECK(stock_shadow_view(vmcb,ctl,&v) && v.base==base);
    ++FIELD(UINT64,Info2); CHECK(!stock_shadow_view(vmcb,ctl,&v)); /* nonmatching byte on same page */
    FIELD(UINT64,Info2)=base+0x4000; CHECK(!stock_shadow_view(vmcb,ctl,&v)); /* adjacent page */
    CHECK(!check_split_fetch(vmcb,guest));
    FIELD(UINT64,Info1)=(1ull<<32)|0x15; FIELD(UINT64,Rip)=FIELD(UINT64,Info2)=base+0x5457;
    if (captures) {
        CHECK(read_fd(captures[0],(UINT8 *)(UINTN)(model_pa+0x830140),0x7800));
        CHECK(read_fd(captures[1],sample,0x8000) && read_fd(captures[2],list,112));
    }
    W01ExecPagePin pin={.gpa=W01PeiFvGpa+0x7000};
    hv_sha256((const UINT8 *)(UINTN)(model_pa+pin.gpa),W01Page,pin.sha256);
    CHECK(w01_seal_exec_page(vmcb,ctl,&pin));
    FIELD(UINT8,TlbControl)=0;
    CHECK(stock_shadow_view(vmcb,ctl,&v));
    v=(StockShadowView){.image=list,.hobs=sample};
    h[12]=4; CHECK(!stock_shadow_view(vmcb,ctl,&v)); h[12]=3;
    private_data[0]=0; CHECK(!stock_shadow_view(vmcb,ctl,&v)); private_data[0]=0x43696550;
    h[6]+=8; CHECK(!stock_shadow_view(vmcb,ctl,&v)); h[6]-=8;
    guest[1040]^=0x200000; /* Final shadow page aliases the preceding 2 MiB window in guest VA space. */
    CHECK(!stock_shadow_view(vmcb,ctl,&v)); guest[1040]^=0x200000;
    FIELD(UINT64,Info1)|=1ull<<33;
    CHECK(!stock_shadow_view(vmcb,ctl,&v)); FIELD(UINT64,Info1)^=1ull<<33;
    FIELD(UINT64,Rip)=FIELD(UINT64,Info2)=base+bytes;
    CHECK(!stock_shadow_view(vmcb,ctl,&v)); FIELD(UINT64,Rip)=FIELD(UINT64,Info2)=base;
    UINT64 *other=&control[W01PdRam][400], old=*other;
    *other=control[W01PdRam][base>>21]; /* foreign slot repeats this region */
    CHECK(!stock_shadow_view(vmcb,ctl,&v)); *other=old;
    UINT64 *last=&control[W01PdRam][(base+bytes-1)>>21];
    *last^=0x200000;
    CHECK(!stock_shadow_view(vmcb,ctl,&v)); *last^=0x200000;
    control[Pml4][511]=control[Pml4][0];
    CHECK(!stock_shadow_view(vmcb,ctl,&v)); control[Pml4][511]=0;
    CHECK(v.image==list && v.hobs==sample && FIELD(UINT8,TlbControl)==0);
    CHECK(stock_shadow_view(vmcb,ctl,&v) && (*last&W01_NX) && guest[256]==0x401003);
    puts("stock shadow view: IDTR to PEI allocation; eight owned pages; wrong record, translation and duplicate NPT mappings refused; NX unchanged");
    if (captures) {
        CHECK(!stock_seal_shadow(vmcb,ctl)); /* Allocation start is not the shadow restart. */
        FIELD(UINT64,Rip)=base+0x5457; FIELD(UINT64,Info2)=base+0x5000;
        const unsigned corrupt[]={0x5457,0x7090,0x7748,0x7fff};
        for (unsigned i=0;i<sizeof(corrupt)/sizeof(*corrupt);++i) {
            sample[corrupt[i]]^=1; CHECK(!stock_seal_shadow(vmcb,ctl)); sample[corrupt[i]]^=1;
        }
        UINT8 *source=(UINT8 *)(UINTN)(model_pa+0x830140);
        source[0x240]^=1; CHECK(!stock_seal_shadow(vmcb,ctl)); source[0x240]^=1;
        h[12]=4; CHECK(!stock_seal_shadow(vmcb,ctl)); h[12]=3;
        control[StockShadowPt+1][511]=1;
        CHECK(!stock_seal_shadow(vmcb,ctl)); control[StockShadowPt+1][511]=0;
        for (unsigned n=0;n<2;++n) for (unsigned i=0;i<512;++i) CHECK(!control[StockShadowPt+n][i]);
        CHECK(FIELD(UINT8,TlbControl)==0 && (control[W01PdRam][15]&0x80) && (*last&0x80));
        CHECK(stock_seal_shadow(vmcb,ctl) && FIELD(UINT8,TlbControl)==1 && FIELD(UINT64,Rip)==base+0x5457);
        CHECK(control[StockShadowInfo][1]==hob && control[StockShadowInfo][2]==112 &&
              control[StockShadowInfo][3]==base+bytes && control[StockShadowInfo][4]==base);
        for (unsigned n=0;n<2;++n) {
            CHECK(control[W01PdRam][15+n]==((UINTN)control[StockShadowPt+n]|7ull));
            for (unsigned i=0;i<512;++i) {
                UINT64 gpa=((UINT64)(15+n)<<21)+(UINT64)i*W01Page;
                UINT64 flags=(base<=gpa && gpa<base+bytes)?5ull:(W01_NX|7ull);
                CHECK(control[StockShadowPt+n][i]==((model_pa+gpa)|flags));
            }
        }
        CHECK(!stock_ram_write_at(vmcb,ctl,base+0x7090) && stock_ram_write_at(vmcb,ctl,base-1) &&
              stock_ram_write_at(vmcb,ctl,base+bytes) && !stock_seal_shadow(vmcb,ctl));
        CHECK(stock_npt_owned(vmcb,ctl,FALSE) && !stock_shadow_write_stop(vmcb,ctl));
        FIELD(UINT64,Info1)=(1ull<<32)|7; FIELD(UINT64,Info2)=base+0x7fff;
        CHECK(stock_shadow_write_stop(vmcb,ctl));
        FIELD(UINT64,Info1)|=1ull<<33; CHECK(!stock_shadow_write_stop(vmcb,ctl)); FIELD(UINT64,Info1)^=1ull<<33;
        FIELD(UINT64,Info2)++; CHECK(!stock_shadow_write_stop(vmcb,ctl)); FIELD(UINT64,Info2)--;
        UINT64 saved=*last; *last=(model_pa+0x2000000)|W01_NX|0x87;
        CHECK(!stock_shadow_write_stop(vmcb,ctl) && !stock_ram_write_at(vmcb,ctl,base+0x7fff));
        *last=saved;
        puts("stock shadow seal: pinned PE, independent relocation and allocation; eight RO+X, 1016 neighbors RW+NX, flush requested, no resume");
    }
    return 0;
}

static int check_xip(const char *code, const char *vars, char **captures)
{
    UINT8 *vmcb=vcpu_vmcb, *flash=w01_page(ctl,W01Flash);
    memset(w01_page(ctl,0),0,W01Flash*W01Page);
    memset(w01_page(ctl,Vmcb),Poison,W01Page);
    memset(vmcb,0,sizeof vcpu_vmcb);
    CHECK(q35_low_ram_bind(&stock_ram,model_pa,Q35_LOW_DRAM_BYTES));
    w01_memory(ctl);
    CHECK(read_fd(code,flash+W01VarsBytes,W01CodeBytes) && read_fd(vars,flash,W01VarsBytes));
    FIELD(UINT64,NpEnable)=1;
    FIELD(UINT64,NestedCr3)=(UINTN)control[Pml4];
    FIELD(UINT8,TlbControl)=0;
    UINT64 before[1024];
    memcpy(before,control[W01PtFlash],sizeof before);
    flash[W01VarsBytes-1]^=1;
    CHECK(!stock_flash_xip_cold(vmcb,ctl) && !memcmp(before,control[W01PtFlash],sizeof before));
    flash[W01VarsBytes-1]^=1;
    flash[W01VarsBytes]^=1;
    CHECK(!stock_flash_xip_cold(vmcb,ctl) && !memcmp(before,control[W01PtFlash],sizeof before));
    flash[W01VarsBytes]^=1;
    volatile UINT64 *reset=w01_code_leaf(ctl,W01_RESET_GPA);
    *reset=(UINTN)control[StockHostX]|W01_NX|5;
    CHECK(!stock_flash_xip_cold(vmcb,ctl) && !memcmp(before,control[W01PtFlash],sizeof before-8) &&
          (*reset&W01_NX) && FIELD(UINT8,TlbControl)==0);
    *reset=before[1023];
    control[W01Pdpt][2]=control[W01Pdpt][0];
    CHECK(!stock_flash_xip_cold(vmcb,ctl) && !memcmp(before,control[W01PtFlash],sizeof before) &&
          FIELD(UINT8,TlbControl)==0);
    control[W01Pdpt][2]=0;
    CHECK(stock_flash_xip_cold(vmcb,ctl) && FIELD(UINT8,TlbControl)==1);
    unsigned executable=0;
    for (unsigned n=0;n<1024;++n) {
        UINT32 gpa=W01_FLASH_GPA+n*W01Page;
        int x=(gpa>=0xfffcc000u && gpa<=0xfffd5000u) || n==1023;
        CHECK(*w01_code_leaf(ctl,gpa)==(x?(before[n]&~W01_NX):before[n]));
        executable+=x;
    }
    CHECK(executable==11 && !stock_flash_xip_cold(vmcb,ctl));
    puts("stock cold XIP: 11 RO+X pages; remaining 1013 NX; corrupt CODE, VARS and foreign frame refused");
    CHECK(!check_shadow_view(vmcb,captures));
    CHECK(poison_kept());
    return 0;
}

int main(int argc, char **argv)
{
    UINT8 *vmcb=vcpu_vmcb;
    memset(w01_page(ctl,Vmcb),Poison,W01Page);
    model_pa=((UINTN)arena.ram_prefix+Q35_LOW_DRAM_ALIGNMENT-1)&~(Q35_LOW_DRAM_ALIGNMENT-1);
    UINT8 *peifv_text=(UINT8 *)(UINTN)(model_pa+W01PeiFvGpa);
    memset(peifv_text,0x90,W01PeiFvBytes);
    peifv_text[0x7000]=0x91;
    CHECK(q35_low_ram_bind(&stock_ram,model_pa,UINT64_C(0x80000000)));
    stock_xstate_cold(stock_cpu_banks(ctl));
    CHECK((void *)stock_cpu_banks(ctl)==(void *)control[StockHostX] &&
          (void *)&stock_cpu_banks(ctl)->guest==(void *)control[StockGuestX]);
    /* A captured CPUID floor alone must not authorize a changed VMCB. */
    const UINT64 host_fp=(1u<<18)|(1u<<9);
    FIELD(UINT16,2)=1u<<4;
    FIELD(UINT32,Intercepts)=(1u<<18)|(1u<<28)|(1u<<30);
    FIELD(UINT32,SvmIntercepts)=(1u<<13)|0xd;
    FIELD(UINT64,MsrpmPa)=(UINTN)control[Msrpm];
    CHECK(stock_switch_fp_ready(vmcb,ctl,832,0,host_fp,0));
    FIELD(UINT32,Intercepts)^=1u<<30;
    CHECK(!stock_switch_fp_ready(vmcb,ctl,832,0,host_fp,0));
    FIELD(UINT32,Intercepts)^=1u<<30;
    FIELD(UINT64,0xb8)=2;
    CHECK(!stock_switch_fp_ready(vmcb,ctl,832,0,host_fp,0));
    FIELD(UINT64,0xb8)=0;
    FIELD(UINT64,MsrpmPa)=(UINTN)control[HostSave];
    CHECK(!stock_switch_fp_ready(vmcb,ctl,832,0,host_fp,0));
    /* The map is the board's, in the arena, wherever the VMCB lies (accepted
     * above from outside it). A VMCB that names a map at its own address plus
     * the arena's offset, or anywhere else, is refused. */
    { const UINT64 other[]={(UINTN)vmcb+Msrpm*EFI_PAGE_SIZE,(UINTN)control[Iopm],(UINTN)ctl,0};
      CHECK(other[0]!=(UINTN)control[Msrpm]);
      for (unsigned i=0;i<4;++i) {
          FIELD(UINT64,MsrpmPa)=other[i]; CHECK(!stock_switch_fp_ready(vmcb,ctl,832,0,host_fp,0));
      } }
    FIELD(UINT64,MsrpmPa)=(UINTN)control[Msrpm];
    FIELD(UINT64,GuestEfer)=1u<<14;
    CHECK(!stock_switch_fp_ready(vmcb,ctl,832,0,host_fp,0));
    FIELD(UINT64,GuestEfer)=0;
    CHECK(!stock_switch_fp_ready(vmcb,ctl,832,0,host_fp,1u<<14));
    for (unsigned bit=0;bit<64;++bit) { /* the bits MOV CR4 accepts, TSD and PCE among them, and no other */
        FIELD(UINT64,Cr4)=UINT64_C(1)<<bit;
        CHECK(stock_switch_fp_ready(vmcb,ctl,832,0,host_fp,0)==(bit>=2 && bit<=10));
    }
    FIELD(UINT64,Cr4)=0;
    FIELD(UINT16,2)=0;
    CHECK(!stock_switch_fp_ready(vmcb,ctl,832,0,host_fp,0));
    FIELD(UINT16,2)=1u<<4;
    FIELD(UINT32,SvmIntercepts)^=1u<<13;
    CHECK(!stock_switch_fp_ready(vmcb,ctl,832,0,host_fp,0));
    FIELD(UINT32,SvmIntercepts)^=1u<<13;
    CHECK(!stock_switch_fp_ready(vmcb,ctl,832,8,host_fp,0) &&
          !stock_switch_fp_ready(vmcb,ctl,832,0,1u<<9,0) &&
          !stock_switch_fp_ready(vmcb,ctl,0,0,host_fp,0));
    w01_memory(ctl);
    unsigned leaves=0;
    CHECK(!walk(control[Pml4],39,0,&leaves) && leaves==524192+1024);

    W01ExecPagePin first={.gpa=W01PeiFvGpa+0x7000};
    W01ExecPagePin second={.gpa=W01PeiFvGpa+0x8000};
    hv_sha256(peifv_text+0x7000,W01Page,first.sha256);
    hv_sha256(peifv_text+0x8000,W01Page,second.sha256);
    UINT64 *pd=w01_table(ctl,W01PdRam);
    /* Model the hardware-set accessed/dirty flags after the guest's FV copy. */
    control[Pml4][0]|=0x20; control[W01Pdpt][0]|=0x20;
    pd[W01PeiFvGpa>>21]|=0x60;
    UINT64 pde_before=pd[W01PeiFvGpa>>21];
    UINT8 page_table_before[W01Page], bitmap_before[W01Page];
    memcpy(page_table_before,w01_page(ctl,W01ExecPt),W01Page);
    memcpy(bitmap_before,w01_page(ctl,W01ExecBits),W01Page);
    /* The constructed tables are not the guest's map until enabled and
     * selected in this VMCB. A matching page hash must not bypass either. */
    FIELD(UINT64,NestedCr3)=(UINTN)control[Pml4];
    CHECK(!w01_seal_exec_page(vmcb,ctl,&first) && pd[W01PeiFvGpa>>21]==pde_before);
    FIELD(UINT64,NpEnable)=1;
    FIELD(UINT64,NestedCr3)=(UINTN)control[W01HostGdt];
    CHECK(!w01_seal_exec_page(vmcb,ctl,&first) && pd[W01PeiFvGpa>>21]==pde_before);
    FIELD(UINT64,NestedCr3)=(UINTN)control[Pml4];
    W01ExecPagePin bad=first;
    bad.sha256[0]^=1;
    CHECK(!w01_seal_exec_page(vmcb,ctl,&bad));
    peifv_text[0x7010]^=1;
    CHECK(!w01_seal_exec_page(vmcb,ctl,&first));
    peifv_text[0x7010]^=1;
    CHECK(pd[W01PeiFvGpa>>21]==pde_before &&
          !memcmp(page_table_before,w01_page(ctl,W01ExecPt),W01Page) &&
          !memcmp(bitmap_before,w01_page(ctl,W01ExecBits),W01Page) &&
          FIELD(UINT8,TlbControl)==0);
    bad=first; bad.gpa=0xa0000;
    CHECK(!w01_seal_exec_page(vmcb,ctl,&bad));
    bad=first; bad.gpa=W01PeiFvGpa+1;
    CHECK(!w01_seal_exec_page(vmcb,ctl,&bad));
    bad=first; bad.gpa=0xa00000;
    CHECK(!w01_seal_exec_page(vmcb,ctl,&bad));
    bad=first; bad.gpa=W01_FLASH_GPA;
    CHECK(!w01_seal_exec_page(vmcb,ctl,&bad));
    CHECK(pd[W01PeiFvGpa>>21]==pde_before &&
          !memcmp(page_table_before,w01_page(ctl,W01ExecPt),W01Page) &&
          !memcmp(bitmap_before,w01_page(ctl,W01ExecBits),W01Page));

    executable_gpas[0]=(UINT32)first.gpa;
    executable_gpas[1]=(UINT32)second.gpa;
    CHECK(w01_seal_exec_page(vmcb,ctl,&first) && FIELD(UINT8,TlbControl)==1);
    pd[W01PeiFvGpa>>21]|=0x20;
    control[W01ExecPt][0]|=0x60;
    FIELD(UINT8,TlbControl)=0;
    CHECK(w01_seal_exec_page(vmcb,ctl,&second) && FIELD(UINT8,TlbControl)==1);
    CHECK(pd[W01PeiFvGpa>>21]==((UINTN)w01_page(ctl,W01ExecPt)|0x27ull));
    leaves=0;
    CHECK(!walk(control[Pml4],39,0,&leaves) && leaves==524192+1024);
    /* Partial REP stream: success on the byte before a sealed page, refusal
     * on that page, then resume on a writable GPA without losing 'E'. */
    StockPeiPorts board=STOCK_PEI_COLD(&stock_ram);
    vapic=(StockXapic)STOCK_XAPIC_COLD;
    UINT32 selector=0;
    CHECK(stock_pei_port(&board,0x510,2,0,&selector));
    CHECK(stock_fw_cfg_input_gpa(vmcb,ctl,&board,first.gpa-1) && peifv_text[0x6fff]=='Q');
    CHECK(!stock_fw_cfg_input_gpa(vmcb,ctl,&board,first.gpa) && peifv_text[0x7000]==0x91);
    CHECK(!stock_fw_cfg_input_gpa(vmcb,ctl,&board,Q35_PC_HOLE_START));
    CHECK(!stock_fw_cfg_input_gpa(vmcb,ctl,&board,W01_CODE_GPA));
    Q35LowRam copy=stock_ram;
    board.ram=&copy;
    CHECK(!stock_fw_cfg_input_gpa(vmcb,ctl,&board,first.gpa-2));
    board.ram=&stock_ram;
    FIELD(UINT64,NestedCr3)=(UINTN)control[HostSave];
    CHECK(!stock_fw_cfg_input_gpa(vmcb,ctl,&board,first.gpa-2));
    FIELD(UINT64,NestedCr3)=(UINTN)control[Pml4];
    UINT64 *destination=&control[W01ExecPt][((first.gpa-2)>>12)&511], saved=*destination;
    *destination=((UINTN)control[HostSave])|W01_NX|7ull;
    CHECK(!stock_fw_cfg_input_gpa(vmcb,ctl,&board,first.gpa-2));
    *destination=saved;
    CHECK(stock_fw_cfg_input_gpa(vmcb,ctl,&board,first.gpa-2) && peifv_text[0x6ffe]=='E');
    CHECK(stock_fw_cfg_input_gpa(vmcb,ctl,&board,0x100000) &&
          *(UINT8 *)(UINTN)(model_pa+0x100000)=='M');
    CHECK(stock_fw_cfg_input_gpa(vmcb,ctl,&board,0x200000) &&
          *(UINT8 *)(UINTN)(model_pa+0x200000)=='U');

    /* Actual VMCB field layout / software GPR bank, authored exit (not VMRUN).
     * Two consecutive high canonical VAs map to discontiguous low GPAs. */
    UINT64 frame[14]={0};
    UINT64 *guest=(UINT64 *)(UINTN)(model_pa+0x400000);
    const UINT64 high=0xffff800000000000ull, ip=0x847b00;
    guest[256]=0x401003; guest[512]=0x402003; guest[1024]=0x403003;
    guest[1536]=0x600003; guest[1537]=first.gpa|3;
    FIELD(UINT64,Cr0)=0x80000001; FIELD(UINT64,Cr3)=0x400000; FIELD(UINT64,Cr4)=0x20;
    FIELD(UINT64,GuestEfer)=0x500; FIELD(UINT16,Cs+2)=0x29b;
    FIELD(UINT64,ExitCode)=0x7b; FIELD(UINT64,Info1)=0x0511021d;
    FIELD(UINT64,Rip)=ip; FIELD(UINT64,Info2)=ip+2; FIELD(UINT64,Flags)=2;
    frame[1]=2; frame[2]=0x511; frame[5]=high+4095;
    CHECK(stock_pei_port(&board,0x510,2,0,&selector));
    CHECK(stock_fw_cfg_rep_insb(vmcb,ctl,&board,frame,&vport.fw_cfg,&ev)==StockInsMore);
    CHECK(*(UINT8 *)(UINTN)(model_pa+0x600fff)=='Q' && frame[1]==1 && frame[5]==high+4096 &&
          FIELD(UINT64,Rip)==ip && guest[1536]==0x600063 && guest[256]==0x401023 &&
          guest[512]==0x402023 && guest[1024]==0x403023);
    CHECK(stock_fw_cfg_rep_insb(vmcb,ctl,&board,frame,&vport.fw_cfg,&ev)==StockInsRefused && peifv_text[0x7000]==0x91 &&
          frame[1]==1 && frame[5]==high+4096 && FIELD(UINT64,Rip)==ip && guest[1537]==(first.gpa|3));
    guest[1537]=0x680003; guest[512]&=~2ull; /* parent denies guest writes */
    CHECK(stock_fw_cfg_rep_insb(vmcb,ctl,&board,frame,&vport.fw_cfg,&ev)==StockInsRefused && guest[1537]==0x680003);
    guest[512]|=2;
    CHECK(stock_fw_cfg_rep_insb(vmcb,ctl,&board,frame,&vport.fw_cfg,&ev)==StockInsRetired);
     CHECK(*(UINT8 *)(UINTN)(model_pa+0x680000)=='E' && frame[1]==0 && frame[5]==high+4097 &&
           FIELD(UINT64,Rip)==ip+2 && guest[1537]==0x680063);
     /* The pinned QemuRamfbDxe writes its 28-byte SetMode via REP OUTSB on
      * port 0x511. Keep the stale SZ8/REP/STR encoding refused. */
     const UINT64 ins_info=FIELD(UINT64,Info1);
     FIELD(UINT64,ExitCode)=0x7b; FIELD(UINT64,Info1)=0x05110C19;
     FIELD(UINT64,Rip)=ip; FIELD(UINT64,Info2)=ip+2; frame[1]=1;
     CHECK(stock_port_exit(vmcb,ctl,&board,frame,&vport,&ev)==FALSE);
     FIELD(UINT64,Info1)=0x05110E1C;
     /* OUTSB consumes DS:RSI (slot 4) and must leave RDI (slot 5) alone. */
     frame[4]=high+4096;
     /* The latch accepts bytes only while etc/ramfb is selected. */
     CHECK(stock_port_exit(vmcb,ctl,&board,frame,&vport,&ev)==FALSE && frame[4]==high+4096 && frame[1]==1);
     {
         uint16_t item=board.item; uint32_t offset=board.offset;
         board.item=STOCK_RAMFB_ITEM; board.offset=0;
         CHECK(stock_port_exit(vmcb,ctl,&board,frame,&vport,&ev)==TRUE);
         CHECK(frame[4]==high+4097 && frame[5]==high+4097 && frame[1]==0 &&
               board.offset==1 && stock_ramfb_config[0]=='E');
         board.item=item; board.offset=offset;
     }
     FIELD(UINT64,Info1)=ins_info;
     /* Zero count does not touch a noncanonical destination or consume 'M'. */
    FIELD(UINT64,Rip)=ip; frame[5]=1ull<<47;
    CHECK(stock_fw_cfg_rep_insb(vmcb,ctl,&board,frame,&vport.fw_cfg,&ev)==StockInsRetired && frame[5]==(1ull<<47));
    FIELD(UINT64,Rip)=ip; frame[1]=1;
    CHECK(stock_fw_cfg_rep_insb(vmcb,ctl,&board,frame,&vport.fw_cfg,&ev)==StockInsRefused && frame[1]==1);
    FIELD(UINT64,Flags)|=1u<<10; frame[5]=high+0x200000; guest[1025]=0x600083;
    FIELD(UINT64,Info1)^=4; /* scalar IN must not consume a REP element */
    CHECK(stock_fw_cfg_rep_insb(vmcb,ctl,&board,frame,&vport.fw_cfg,&ev)==StockInsRefused);
    FIELD(UINT64,Info1)^=4; FIELD(UINT64,Info2)=ip+16;
    CHECK(stock_fw_cfg_rep_insb(vmcb,ctl,&board,frame,&vport.fw_cfg,&ev)==StockInsRefused);
    FIELD(UINT64,Info2)=ip+2;
    CHECK(stock_fw_cfg_rep_insb(vmcb,ctl,&board,frame,&vport.fw_cfg,&ev)==StockInsRetired &&
          frame[5]==high+0x1fffff && guest[1025]==0x6000e3 &&
          *(UINT8 *)(UINTN)(model_pa+0x600000)=='M');
    CHECK(!check_apic_exit(vmcb,&board,guest,high));
    CHECK(!check_aperture_exit(vmcb,guest,high));
    UINT64 *pt=w01_table(ctl,W01ExecPt);
    UINT64 good_neighbor=pt[0];
    pt[0]^=2;
    FIELD(UINT8,TlbControl)=0;
    CHECK(!w01_seal_exec_page(vmcb,ctl,&first) && FIELD(UINT8,TlbControl)==0);
    pt[0]=good_neighbor;

    /* CMOS counts DRAM capacity; subtract the protected PC hole to compare with ordinary NPT pages. */
    UINT8 lo,hi,b=0xe7;
    CHECK(q35_cmos_out8(&stock_ram,0x70,0x34) && q35_cmos_in8(&stock_ram,0x71,&lo));
    CHECK(q35_cmos_out8(&stock_ram,0x70,0xb5) && q35_cmos_in8(&stock_ram,0x71,&hi));
    const UINT64 capacity=0x1000000ull+((UINT64)(hi*256u+lo)<<16);
    CHECK(capacity-(0x100000-0xa0000)==(UINT64)(leaves-1024)*4096);
    CHECK(!q35_cmos_out8(&stock_ram,0x71,0x34) && !q35_cmos_out8(&stock_ram,0x72,0x34));
    CHECK(q35_cmos_in8(&stock_ram,0x71,&b) && b==0x7f);
    /* 0x70 reads back the latched selector, last written as 0xb5 above. */
    CHECK(q35_cmos_in8(&stock_ram,0x70,&b) && b==0xb5);
    CHECK(q35_cmos_out8(&stock_ram,0x70,0x0a) && q35_cmos_in8(&stock_ram,0x71,&b) && b==0x26);
    for (UINT8 idx=0x5b;idx<=0x5d;++idx)
        CHECK(q35_cmos_out8(&stock_ram,0x70,idx) && q35_cmos_in8(&stock_ram,0x71,&b) && b==0);

    Q35LowRam other={0};
    CHECK(!q35_cmos_out8(&other,0x70,0x35));
    CHECK(q35_low_ram_bind(&other,model_pa+UINT64_C(0x80000000),UINT64_C(0x80000000)));
    CHECK(q35_cmos_out8(&other,0x70,0x35) && q35_cmos_in8(&other,0x71,&b) && b==0x7f);
    CHECK(q35_cmos_in8(&stock_ram,0x71,&b) && b==0);
    /* PlatformPei reads and clears shutdown status. A different instance,
     * an unimplemented selector and cold rebinding must not leak stale state. */
    CHECK(q35_cmos_out8(&other,0x70,0x8f) && q35_cmos_in8(&other,0x71,&b) && b==0);
    CHECK(q35_cmos_out8(&other,0x71,0xfe));
    CHECK(q35_cmos_out8(&stock_ram,0x70,0x0f) && q35_cmos_in8(&stock_ram,0x71,&b) && b==0);
    CHECK(q35_cmos_out8(&other,0x70,0x0e) && q35_cmos_out8(&other,0x71,0) && q35_cmos_in8(&other,0x71,&b) && b==0);
    CHECK(q35_cmos_out8(&other,0x70,0x0f) && q35_cmos_in8(&other,0x71,&b) && b==0xfe);
    CHECK(q35_cmos_out8(&other,0x71,0) && q35_cmos_in8(&other,0x71,&b) && b==0);
    CHECK(q35_cmos_out8(&other,0x71,0x42));
    CHECK(!q35_low_ram_bind(&other,0,UINT64_C(0x80000000)) && !q35_cmos_in8(&other,0x71,&b));
    CHECK(!q35_low_ram_bind(&other,model_pa+W01Page,UINT64_C(0x80000000)) &&
          !q35_cmos_in8(&other,0x71,&b));
    CHECK(q35_low_ram_bind(&other,model_pa,UINT64_C(0x80000000)) && q35_cmos_in8(&other,0x71,&b) && b==0);
    CHECK(q35_cmos_out8(&other,0x70,0x0f) && q35_cmos_in8(&other,0x71,&b) && b==0);

    stock_ram.backing_pa=(UINTN)window-W01RamGpa;
    FIELD(UINT64,Cr0)=UINT64_C(0x80000001);
    FIELD(UINT64,GuestEfer)=1u<<10;
    FIELD(UINT64,Cr4)=1u<<5;
    FIELD(UINT64,Cr3)=0x800000;
    window[0][0]=0x801003;
    for (unsigned gig=0;gig<4;++gig) {
        UINT64 va=((UINT64)gig<<30)|0x3ffffff0;
        window[1][gig]=0x802003+gig*4096;
        window[2+gig][511]=(va&0xffe00000)|0x83;
        CHECK(w01_identity(vmcb,ctl,va));
        window[2+gig][511]^=2;
        CHECK(!w01_identity(vmcb,ctl,va));
        window[2+gig][511]^=2;
    }
    FIELD(UINT64,Rip)=FIELD(UINT64,Info2)=0xfffffff0;
    FIELD(UINT64,ExitCode)=0x400;
    FIELD(UINT64,Info1)=(UINT64_C(1)<<32)|0x11;
    CHECK(w01_fetch(vmcb,ctl,0xfffffff0));
    window[0][0]=(UINTN)control[HostSave]|3;
    CHECK(!w01_fetch(vmcb,ctl,0xfffffff0));
    CHECK(poison_kept());
    puts("stock DRAM NPT: 524192 data pages, 1024 flash pages, 2 RO+X PEI pages; legacy hole absent");
    if (argc!=1) {
        CHECK(argc==3 || argc==6);
        return check_xip(argv[1],argv[2],argc==6?argv+3:NULL);
    }
    return 0;
}

