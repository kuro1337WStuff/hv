/* Host contract test for the completion of an instruction the board performs
 * for the guest (firmware/stock_event.h: stock_event_insn_done) at every
 * place that does it: the intercept retire, IN/OUT, REP INSB and OUTSB,
 * device MMIO, the two firmware store owners and HLT. The firmware headers
 * are included unchanged, with the stand-ins of stock_disk_stop_test.c for
 * what they need from the EFI build. Guest DRAM and its page tables are
 * host memory, the nested table is the cold one w01_memory builds, and every
 * exit is authored. No VM, MSR, device or guest instruction.
 *
 * The PE store owner admits only pinned image bytes under the VMware outer
 * hypervisor, and WBINVD retires only there: the vendor leaf is a stand-in
 * for both, SHA-256 for the PE store, so what is tested there is completion,
 * not admission.
 *
 * Windows and MSVC only (VirtualAlloc; #pragma include_alias stands in for
 * the generated pin header).
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_step_trap_test.c /Fobuild\stock_step_trap_test.obj /Febuild\stock_step_trap_test.exe
 * Also with /DHV_BUILD_DEBUG=0, and both with /DHV_FORCED_EXIT=1. */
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
#define HV_W01_FLASH_H /* staged flash loading: EFI protocols and build/w01_pin.h */
#define EFI_PAGE_SIZE 4096
#define FALSE 0
#define TRUE 1
typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef uintptr_t UINTN;
typedef unsigned char BOOLEAN;
typedef int8_t INT8;
typedef int32_t INT32;
typedef int64_t INT64;
typedef struct EFI_BOOT_SERVICES EFI_BOOT_SERVICES;
typedef struct EFI_SYSTEM_TABLE EFI_SYSTEM_TABLE;

/* The reference counter: it advances, so the HLT wait ends. */
static UINT64 test_clock;
static UINT64 test_msr(unsigned long index) { return index==0x40000020ul ? (test_clock+=1000) : 0; }
#define __readmsr(index) test_msr(index)

/* The cold map reads CPUID and the MTRRs through two seams; model one
 * write-back range over everything, as event_fixture_test.c does. */
static void test_cpuid(int r[4], int leaf)
{
    r[0]=r[1]=r[2]=r[3]=0;
    if (leaf==1) r[3]=1<<12;
    if ((unsigned)leaf==0x80000008u) r[0]=48;
    if ((unsigned)leaf==0x8000000au) { r[1]=0x8000; r[3]=1|(1<<6); }
    if ((unsigned)leaf==0x80000001u) r[3]=1<<26;
}
static UINT64 test_mtrr(UINT32 index)
{
    switch (index) {
    case 0xfe: return 0x508;
    case 0x2ff: return 0xc00;
    case 0x200: return 6;
    case 0x201: return 0x800;
    default: return 0;
    }
}
#define STOCK_NPT_RDMSR(index) test_mtrr((UINT32)(index))
#define STOCK_NPT_CPUID(regs,leaf) test_cpuid(regs,leaf)

#include "../../firmware/fixed_vmcb.h"
#include "../../firmware/q35_low_ram.h"
#include "../../firmware/hv_sha256.h"
static Q35LowRam stock_ram;
#include "../../firmware/w01_memory.h"
/* build.cmd generates stock_pei_pins.h from the pinned flash. No guest page is
 * admitted here: an empty stand-in table, and the include lands on a header
 * that is already in. */
#pragma include_alias("stock_pei_pins.h", "hv_config.h")
static const W01ExecPagePin stock_pei_exec_pins[1]={{0,{0}}};
#define STOCK_IDENTITY_LIMIT (UINT64_C(1)<<47) /* of stock_dram.h, which needs the EFI headers; not used here */

static void stock_uart(const char *s) { (void)s; }
static void stock_uart_hex(UINT64 v) { (void)v; }
static void stock_observe(const char *label, UINT64 value) { (void)label; (void)value; }
static void pkg_observe(const char *label, UINT64 value) { (void)label; (void)value; }

/* The PE store header with its two outside facts replaced: it sees the VMware
 * vendor leaf, and the image text hashes to the pin the test selects. */
#include "../../firmware/stock_shadow_capture.h"
static const UINT8 *test_pin;
static void test_sha256(UINT8 out[32]) { memcpy(out,test_pin,32); }
static void test_vmware(int r[4]) { r[0]=0x40000010; r[1]=0x61774d56; r[2]=0x4d566572; r[3]=0x65726177; }
#define hv_sha256(data,bytes,out) ((void)(data),(void)(bytes),test_sha256(out))
#define __cpuid(r,leaf) test_vmware(r)
#include "../../firmware/stock_pe_store.h"
#undef __cpuid
#undef hv_sha256

#pragma warning(push)
#pragma warning(disable: 4505 4702)
#define __cpuid(r,leaf) test_vmware(r) /* WBINVD retires only under VMware */
#include "../../firmware/stock_uefi.h"
#undef __cpuid
static void stock_ramfb_bind(StockPeiPorts *board) { (void)board; }
static void stock_scanout(uint64_t now_ns) { (void)now_ns; }
void StockSwitch(UINTN vmcb_pa, UINT64 frame[14], UINTN ext_host_pa, StockXstatePair *banks)
{ (void)vmcb_pa; (void)frame; (void)ext_host_pa; (void)banks; }
#if HV_FORCED_EXIT /* stock_forced_exit.asm */
const UINT64 StockDlGateTargets[StockFexitGates]={1};
void StockDlWindow(StockFexitCounts *counts) { (void)counts; }
#endif
#pragma warning(pop)

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s [%s tf=%u shadow=%u rf=%u]\n",__LINE__,#c,site_name,tf,shadow,rf); return 1; } } while (0)
static const char *site_name="-";
static unsigned tf, shadow, rf;

enum { Nrips=1u<<3, DecodeAssists=1u<<7, Vector5=0x15 };
#define FINAL (1ull<<32)
/* Guest-physical layout: all identity mapped by the guest's own 2 MiB leaves. */
#define TABLES 0x300000ull    /* guest PML4, PDPT, three page directories */
#define CODE   0x400000ull    /* instruction addresses */
#define BUFFER 0x500000ull    /* REP INSB destination and OUTSB source */
#define SHADOW_BASE 0x1800000ull
#define PE_BASE 0x7fc5c000ull
#define DB_EVENT (UINT64_C(0x80000000)|(3u<<8)|1u)   /* valid, exception, vector 1, no error code */
#define DR6_BEFORE UINT64_C(0xffffafff)             /* reset value with B3-B0, BD and BT set */
#define DR6_AFTER  UINT64_C(0xffffeff0)             /* BS set, B3-B0 clear, BD and BT kept */

static _Alignas(4096) UINT8 vmcb[EFI_PAGE_SIZE];          /* the VMCB of the vCPU */
static _Alignas(4096) UINT8 arena_bytes[StandaloneGuestPages*EFI_PAGE_SIZE];
static StockArena *const arena=(StockArena *)arena_bytes; /* control arena, apart from the VMCB */
static UINT64 frame[14];
/* The fill byte has bit 0 clear. RFLAGS.TF is bit 0 of the second byte of the field, so a page of this byte
 * read as a VMCB has TF clear: an owner that looks for the step in the arena's page instead of the vCPU's
 * VMCB misses it, and the checks of a stepped access fail. A page of E7h read as a stepped guest too. */
enum { Poison=0xe6 };                                     /* fills arena page Vmcb */
static int poison_kept(void)
{
    for (unsigned i=0;i<EFI_PAGE_SIZE;++i) if (w01_page(arena,Vmcb)[i]!=Poison) return 0;
    return 1;
}
static UINT8 *dram;
static StockBoard board;
static StockVcpu vcpu;
static StockCpu cpu;
static StockExitCtx ctx={&board,&vcpu,&cpu};
static unsigned inject_vec=0xffffffffu;

static UINT8 *ram(UINT64 gpa, UINT64 bytes)
{
    UINT8 *p=dram+gpa;
    return VirtualAlloc(p,(size_t)bytes,MEM_COMMIT,PAGE_READWRITE) ? p : NULL;
}
static void put64(UINT64 gpa, UINT64 value) { memcpy(dram+gpa,&value,8); }

/* The cold board of the run loop with a 64-bit CPL0 guest. */
static int cold(void)
{
    static const StockPeiPorts fresh=STOCK_PEI_COLD(&stock_ram);
    static const StockXapic fresh_apic=STOCK_XAPIC_COLD;
    memset(vmcb,0,sizeof vmcb); memset(arena_bytes,0,sizeof arena_bytes); memset(frame,0,sizeof frame);
    memset(&vcpu,0,sizeof vcpu); memset(&board,0,sizeof board);
    memset(w01_page(arena,Vmcb),Poison,EFI_PAGE_SIZE);
    stock_dxe_registry_count=0; stock_dxe_deferred_count=0; inject_vec=0xffffffffu;
    if (!q35_low_ram_bind(&stock_ram,(UINTN)dram,Q35_LOW_DRAM_BYTES)) return 0;
    w01_memory(arena);
    FIELD(UINT64,IopmPa)=(UINTN)w01_page(arena,Iopm);
    FIELD(UINT64,MsrpmPa)=(UINTN)w01_page(arena,Msrpm);
    FIELD(UINT32,Asid)=1; FIELD(UINT32,IntControl)=1u<<24;
    FIELD(UINT64,NpEnable)=1; FIELD(UINT64,NestedCr3)=(UINTN)w01_page(arena,Pml4);
    FIELD(UINT64,Dr6)=DR6_BEFORE; FIELD(UINT64,Dr7)=0x400; FIELD(UINT64,Flags)=2;
    FIELD(UINT64,Cr0)=0x80000033u; FIELD(UINT64,Cr3)=TABLES; FIELD(UINT64,Cr4)=0x6f8;
    FIELD(UINT64,GuestEfer)=SVME|0xd01; FIELD(UINT16,Cs+2)=0x29b; FIELD(UINT32,Cs+4)=0xffffffffu;
    if (!stock_cpu_controls(vmcb,arena,Vector5) || !stock_npt_owned(vmcb,arena,TRUE)) return 0;
    board.arena=arena;
    /* Guest tables: PML4[0] -> PDPT; its entries 0, 1 and 3 -> page
     * directories of 2 MiB identity leaves. */
    static const unsigned slot[3]={0,1,3};
    put64(TABLES,(TABLES+0x1000)|3);
    for (unsigned n=0;n<3;++n) {
        const UINT64 pd=TABLES+0x2000+n*0x1000;
        put64(TABLES+0x1000+8*slot[n],pd|3);
        for (unsigned i=0;i<512;++i) put64(pd+8*i,(((UINT64)slot[n]<<30)+((UINT64)i<<21))|0x83);
    }
    board.ports=fresh; board.ports.elapsed_ns=stock_elapsed_ns; board.ports.clock_context=&board;
    board.features=Nrips|DecodeAssists;
    memset(&cpu,0,sizeof cpu); stock_clock_start(&board.clock,&cpu.clock);
    vcpu.vmcb=vmcb; vcpu.apic=fresh_apic;
    stock_event_init(&vcpu.events,board.features);
    return 1;
}

static UINT64 pending; /* an event already queued when the exit is handled */
/* A fresh exit at RIP = CODE; TF, RF and the shadow as the case asks. */
static void exited(UINT64 code, UINT64 info1, UINT64 info2, UINT64 next)
{
    FIELD(UINT64,ExitCode)=code; FIELD(UINT64,Info1)=info1; FIELD(UINT64,Info2)=info2;
    FIELD(UINT64,Rip)=CODE; FIELD(UINT64,NextRip)=next; FIELD(UINT64,0x88)=0; FIELD(UINT32,0xa8)=0;
    FIELD(UINT32,0x68)=shadow; FIELD(UINT64,Flags)=2|(tf?0x100u:0u)|(rf?0x10000u:0u); FIELD(UINT64,Dr6)=DR6_BEFORE;
    vcpu.events.queued=pending; vcpu.events.queued_soft=0;
}

/* The instruction completed: RIP past it, shadow over, RF clear, and the
 * trap exactly when TF was set. */
static int completed(UINT64 next)
{
    CHECK(FIELD(UINT64,Rip)==next);
    CHECK(!FIELD(UINT32,0x68));
    CHECK(vcpu.events.queued==(tf?DB_EVENT:0));
    CHECK(FIELD(UINT64,Dr6)==(tf?DR6_AFTER:DR6_BEFORE));
    CHECK((FIELD(UINT64,Flags)&0x10100u)==(tf?0x100u:0u)); /* TF itself stays for the frame the #DB pushes */
    CHECK(poison_kept());
    return 0;
}
/* Nothing of the completion happened: RIP, shadow, RF, DR6 and queue are as
 * the exit left them. */
static int untouched(UINT64 queued)
{
    CHECK(FIELD(UINT64,Rip)==CODE);
    CHECK(FIELD(UINT32,0x68)==shadow);
    CHECK((FIELD(UINT64,Flags)&0x10000u)==(rf?0x10000u:0u));
    CHECK(FIELD(UINT64,Dr6)==DR6_BEFORE);
    CHECK(vcpu.events.queued==queued);
    CHECK(poison_kept());
    return 0;
}

/* ---- the sites. Each prepares and runs one exit; 0 means it was served. */
static const char *intercept(void)
{
    UINT32 policy[6];
    stock_policy_vectors(Vector5,policy);
    const StockExitResult r=stock_exit_dispatch(stock_exit_handlers,policy,&ctx,vmcb,frame);
    return stock_exit_complete(vmcb,board.features,r,&vcpu.events,&vcpu.apic,&inject_vec);
}
static const char *retire_advance(void) { exited(0x72,0,0,CODE+2); FIELD(UINT64,Rax)=0; return intercept(); }
static const char *retire_cpl3(void)
{
    exited(0x72,0,0,CODE+2); FIELD(UINT64,Rax)=0; FIELD(UINT8,0x4cb)=3;
    return intercept();
}
static const char *cr4_write(void)
{
    exited(0x14,(1ull<<63)|3,0,CODE+3); *stock_cpu_gpr(vmcb,frame,3)=0x6f8; /* MOV CR4,RBX */
    return intercept();
}
static const char *wbinvd(void) { exited(0x89,0,0,CODE+2); return intercept(); }
static const char *msr_access(UINT64 write)
{
    exited(0x7c,write,0,CODE+2); frame[1]=0xc0000102u; frame[2]=0; FIELD(UINT64,Rax)=0x5000; /* KernelGsBase */
    return intercept();
}
static const char *msr_read(void) { return msr_access(0); }
static const char *msr_write(void)
{
    const char *stop=msr_access(1);
    return stop || FIELD(UINT64,0x620)==0x5000 ? stop : "WRITTEN VALUE";
}
static const char *port_in(void)
{
    exited(0x7b,(0x21ull<<16)|(1u<<9)|(1u<<4)|1u,CODE+1,0); FIELD(UINT64,Rax)=0;
    return stock_handle_ioio(&ctx,vmcb,frame).outcome==StockOutcomeResume ? 0 : vcpu.port.refusal;
}
static const char *port_out(void)
{
    exited(0x7b,(0x21ull<<16)|(1u<<9)|(1u<<4),CODE+1,0); FIELD(UINT64,Rax)=0;
    return stock_handle_ioio(&ctx,vmcb,frame).outcome==StockOutcomeResume ? 0 : vcpu.port.refusal;
}
static const char *string_port(int in, UINT64 count)
{
    exited(0x7b,in ? (0x511ull<<16)|(1u<<9)|0x1du : 0x05110e1cull,CODE+2,0);
    frame[1]=count; frame[2]=0x511; frame[5]=BUFFER; *stock_cpu_gpr(vmcb,frame,6)=BUFFER;
    board.ports.item=in?0:STOCK_RAMFB_ITEM; board.ports.offset=0;
    return stock_handle_ioio(&ctx,vmcb,frame).outcome==StockOutcomeResume ? 0 : vcpu.port.refusal;
}
static const char *insb_one(void) { return string_port(1,1); }
static const char *insb_zero(void) { return string_port(1,0); }
static const char *outsb_one(void) { return string_port(0,1); }
static const char *mmio_store(void)
{
    static const UINT8 store[6]={0x89,0x83,0xb0,0x00,0x00,0x00}; /* MOV [RBX+B0h],EAX: end of interrupt */
    exited(0x400,FINAL|6,STOCK_APIC_BASE+0xb0,0);
    FIELD(UINT8,0xd0)=6; memcpy(vmcb+0xd1,store,6);
    *stock_cpu_gpr(vmcb,frame,3)=STOCK_APIC_BASE; FIELD(UINT64,Rax)=0;
    return stock_page_exit(vmcb,&vcpu,&board,frame);
}
static const char *mmio_load(void)
{
    static const UINT8 load[6]={0x8b,0x83,0x30,0x00,0x00,0x00}; /* MOV EAX,[RBX+30h]: xAPIC version */
    exited(0x400,FINAL|4,STOCK_APIC_BASE+0x30,0);
    FIELD(UINT8,0xd0)=6; memcpy(vmcb+0xd1,load,6);
    *stock_cpu_gpr(vmcb,frame,3)=STOCK_APIC_BASE; FIELD(UINT64,Rax)=0;
    const char *stop=stock_page_exit(vmcb,&vcpu,&board,frame);
    return stop || FIELD(UINT64,Rax)==0x00050014u ? stop : "LOADED VALUE";
}
static const char *flash_store(void)
{
    static const UINT8 store[2]={0x89,0x08}; /* MOV [RAX],ECX */
    exited(0x400,FINAL|3,W01_CODE_GPA,0);
    FIELD(UINT8,0xd0)=2; memcpy(vmcb+0xd1,store,2);
    FIELD(UINT64,Rax)=W01_CODE_GPA;
    return stock_page_exit(vmcb,&vcpu,&board,frame);
}
static const char *hlt(void)
{
    exited(0x78,0,0,CODE+2);
    vcpu.apic.svr=0x1ff; vcpu.apic.irr[0x42>>5]=1u<<(0x42&31); /* a wake source that is already there */
    const StockExitResult r=stock_handle_hlt(&ctx,vmcb,frame);
    return r.outcome==StockOutcomeResume ? 0 : r.reason;
}

/* The PE store needs a shadow split, its image window and the pinned bytes. */
static int pe_setup(void)
{
    const StockPeStoreSite *s=&stock_pe_store_sites[0];
    UINT64 *pt=w01_table(arena,StockShadowPt), *info=w01_table(arena,StockPeInfo), *ppt=w01_table(arena,StockPePt);
    w01_table(arena,StockShadowInfo)[0]=SHADOW_BASE;
    for (unsigned i=0;i<512;++i) {
        const UINT64 gpa=SHADOW_BASE+(UINT64)i*4096;
        pt[i]=(stock_ram.backing_pa+gpa)|(gpa<SHADOW_BASE+0x8000?5ull:(W01_NX|7ull));
    }
    w01_table(arena,W01PdRam)[SHADOW_BASE>>21]=(UINTN)w01_page(arena,StockShadowPt)|7ull;
    info[0]=1; info[1]=PE_BASE; info[2]=PE_BASE+0x2000;
    for (unsigned i=0;i<512;++i) {
        const UINT64 gpa=(PE_BASE&~0x1fffffull)+(UINT64)i*4096;
        ppt[i]=(stock_ram.backing_pa+gpa)|(gpa>=PE_BASE && gpa<PE_BASE+0x2000?5ull:(W01_NX|7ull));
    }
    w01_table(arena,W01PdRam+1)[(PE_BASE>>21)&511]=(UINTN)w01_page(arena,StockPePt)|7ull;
    memcpy(dram+PE_BASE+s->rip_rva,s->bytes,s->len);
    test_pin=stock_pe_store_s3_hash;
    /* A table that is no longer cold has the flash XIP frames executable. */
    for (unsigned n=0;n<1024;++n)
        if (stock_xip_frame(W01_FLASH_GPA+n*4096)) w01_table(arena,W01PtFlash+n/512)[n%512]&=~W01_NX;
    return stock_npt_owned(vmcb,arena,FALSE);
}
static const char *pe_store(void)
{
    const StockPeStoreSite *s=&stock_pe_store_sites[0];
    exited(0x400,FINAL|3,(PE_BASE+s->dest_rva)&~0xfffull,0);
    FIELD(UINT64,Rip)=PE_BASE+s->rip_rva;
    w01_table(arena,StockPeInfo)[40]=0; /* the site's hit budget */
    return stock_pe_store_exit(vmcb,arena,frame,&vcpu.events) ? 0 : "PE STORE REFUSED";
}

static const struct { const char *name; const char *(*run)(void); UINT64 next; int pe; } sites[]={
    {"intercept retire",retire_advance,CODE+2,0},
    {"intercept retire: CPUID at CPL 3",retire_cpl3,CODE+2,0},
    {"intercept retire: CR4 write",cr4_write,CODE+3,0},
    {"intercept retire: WBINVD",wbinvd,CODE+2,0},
    {"intercept retire: RDMSR",msr_read,CODE+2,0},
    {"intercept retire: WRMSR",msr_write,CODE+2,0},
    {"IN",port_in,CODE+1,0},
    {"OUT",port_out,CODE+1,0},
    {"REP INSB last element",insb_one,CODE+2,0},
    {"REP INSB count zero",insb_zero,CODE+2,0},
    {"REP OUTSB last element",outsb_one,CODE+2,0},
    {"device MMIO store",mmio_store,CODE+6,0},
    {"device MMIO load",mmio_load,CODE+6,0},
    {"CODE flash store",flash_store,CODE+2,0},
    {"pinned PE store",pe_store,0,1},
    {"HLT",hlt,CODE+2,0},
};
enum { Sites=sizeof sites/sizeof sites[0] };

static int every_site(void)
{
    for (unsigned n=0;n<Sites;++n) for (tf=0;tf<2;++tf) for (shadow=0;shadow<2;++shadow) for (rf=0;rf<2;++rf) {
        site_name=sites[n].name;
        CHECK(cold());
        if (sites[n].pe) CHECK(pe_setup());
        const UINT64 next=sites[n].pe ? PE_BASE+stock_pe_store_sites[0].rip_rva+stock_pe_store_sites[0].len : sites[n].next;
        const char *stop=sites[n].run();
        if (tf && sites[n].run==hlt) {
            /* The manual does not place the trap of a HLT: a named stop. */
            CHECK(stop && !strcmp(stop,"HLT WITH TF"));
            if (untouched(0)) return 1;
            continue;
        }
        CHECK(!stop);
        if (completed(next)) return 1;
        /* The trap goes out at the next instruction, once. */
        if (tf) {
            CHECK(!stock_event_enter(&vcpu.events,vmcb,&vcpu.apic));
            CHECK(FIELD(UINT64,0xa8)==DB_EVENT && FIELD(UINT64,Rip)==next && !vcpu.events.queued);
            /* Its delivery interrupted, with #DB intercepted: injected again
             * as it was, not taken for the #DB of an INT1. */
            FIELD(UINT64,0x88)=DB_EVENT;
            CHECK(!stock_event_exited(&vcpu.events,vmcb,&vcpu.apic));
            CHECK(vcpu.events.queued==DB_EVENT && !stock_event_int1_due(&vcpu.events));
            FIELD(UINT64,0x88)=0;
            CHECK(!stock_event_enter(&vcpu.events,vmcb,&vcpu.apic) && FIELD(UINT64,0xa8)==DB_EVENT);
            CHECK(!stock_event_exited(&vcpu.events,vmcb,&vcpu.apic));
            CHECK(!stock_event_enter(&vcpu.events,vmcb,&vcpu.apic) && !FIELD(UINT32,0xa8));
        }
    }
    rf=0;
    return 0;
}

/* An event already queued when a trap is due: a named stop, the queued event
 * is not overwritten, and the owner has done nothing: no register, no guest
 * memory (buffer, image, paging A/D bits), no device and no APIC state. */
static int queued_event(void)
{
    /* A queued exception (#UD), external interrupt and NMI: none is overwritten. */
    static const UINT64 others[3]={UINT64_C(0x80000306),UINT64_C(0x80000042),UINT64_C(0x80000202)};
    static UINT8 buffer[16], image[0x2000], tables[0x5000];
    tf=1; shadow=1;
    for (unsigned k=0;k<3;++k) for (unsigned n=0;n<Sites;++n) {
        const UINT64 other=others[k];
        if (sites[n].run==hlt) continue;
        site_name=sites[n].name;
        CHECK(cold());
        if (sites[n].pe) CHECK(pe_setup());
        memset(dram+BUFFER,0x5a,sizeof buffer);
        vcpu.apic.svr=0x1ff; vcpu.apic.isr[2]=1u<<2; /* something an EOI store would clear */
        memcpy(buffer,dram+BUFFER,sizeof buffer); memcpy(image,dram+PE_BASE,sizeof image);
        memcpy(tables,dram+TABLES,sizeof tables);
        const StockXapic held=vcpu.apic;
        pending=other;
        const char *stop=sites[n].run();
        pending=0;
        CHECK(stop!=NULL);
        CHECK(sites[n].run!=mmio_load || !FIELD(UINT64,Rax));
        if (FIELD(UINT64,ExitCode)!=0x400) CHECK(!strcmp(stop,"SINGLE STEP WITH EVENT QUEUED"));
        const UINT64 rip=sites[n].pe ? PE_BASE+stock_pe_store_sites[0].rip_rva : CODE;
        CHECK(FIELD(UINT64,Rip)==rip && FIELD(UINT32,0x68)==1 && FIELD(UINT64,Dr6)==DR6_BEFORE && vcpu.events.queued==other);
        CHECK(!memcmp(buffer,dram+BUFFER,sizeof buffer) && !memcmp(image,dram+PE_BASE,sizeof image));
        CHECK(!memcmp(tables,dram+TABLES,sizeof tables) && !memcmp(&held,&vcpu.apic,sizeof held));
        if (FIELD(UINT64,ExitCode)==0x7b) {
            CHECK(!board.ports.offset && *stock_cpu_gpr(vmcb,frame,0)==0);
            if (FIELD(UINT64,Info1)&4) CHECK(frame[1]<=1 && frame[5]==BUFFER && *stock_cpu_gpr(vmcb,frame,6)==BUFFER);
        }
        /* Without TF nothing is queued, so the event already there stays and
         * the instruction completes. */
        FIELD(UINT64,Flags)=2;
        CHECK(!stock_event_insn_done(&vcpu.events,vmcb,rip+2) && vcpu.events.queued==other && !FIELD(UINT32,0x68));
    }
    return 0;
}

/* RF is cleared by every instruction that completes: every_site() runs each
 * owner with it set. Here the retire step by itself, and HLT with and
 * without an nRIP. */
static int resume_flag(void)
{
    tf=0; shadow=0; site_name="RF at the intercept retire";
    CHECK(cold());
    exited(0x72,0,0,CODE+2); FIELD(UINT64,Flags)=0x10002;
    CHECK(!stock_exit_retire(vmcb,board.features,&vcpu.events));
    CHECK(FIELD(UINT64,Flags)==2);
    site_name="RF at HLT"; CHECK(cold());
    exited(0x78,0,0,CODE+1); FIELD(UINT64,Flags)=0x10002;
    vcpu.apic.svr=0x1ff; vcpu.apic.irr[0x42>>5]=1u<<(0x42&31);
    CHECK(stock_handle_hlt(&ctx,vmcb,frame).outcome==StockOutcomeResume);
    CHECK(FIELD(UINT64,Flags)==2 && FIELD(UINT64,Rip)==CODE+1);
    site_name="HLT without nRIP"; CHECK(cold());
    exited(0x78,0,0,0);
    vcpu.apic.svr=0x1ff; vcpu.apic.irr[0x42>>5]=1u<<(0x42&31);
    CHECK(stock_handle_hlt(&ctx,vmcb,frame).outcome==StockOutcomeResume);
    CHECK(FIELD(UINT64,Rip)==CODE+1);
    site_name="RF at the intercept retire under TF"; tf=1; CHECK(cold());
    exited(0x72,0,0,CODE+2); FIELD(UINT64,Flags)=0x10102;
    CHECK(!stock_exit_retire(vmcb,board.features,&vcpu.events));
    CHECK(FIELD(UINT64,Flags)==0x102 && vcpu.events.queued==DB_EVENT);
    tf=0;
    return 0;
}

/* Only the owners that complete an instruction accept TF, RF and a shadow;
 * the predicate of the others refuses all three, and neither takes VM. */
static int predicates(void)
{
    site_name="mode predicates"; CHECK(cold());
    for (tf=0;tf<2;++tf) for (shadow=0;shadow<2;++shadow) for (rf=0;rf<2;++rf) {
        exited(0x400,0,0,0);
        CHECK(stock_completing_long_mode(vmcb));
        CHECK(stock_plain_long_mode(vmcb)==(!tf && !shadow && !rf));
        FIELD(UINT64,Flags)|=0x20000;
        CHECK(!stock_completing_long_mode(vmcb) && !stock_plain_long_mode(vmcb));
    }
    tf=0; shadow=0; rf=0;
    return 0;
}

/* One refusal per owner after it has decoded or translated: nothing of the
 * completion is left behind. */
static int late_refusals(void)
{
    tf=1; shadow=1;
    site_name="intercept retire: nRIP"; CHECK(cold());
    exited(0x72,0,0,CODE+16);
    CHECK(!strcmp(stock_exit_retire(vmcb,board.features,&vcpu.events),"NRIP OUT OF RANGE"));
    if (untouched(0)) return 1;
    site_name="IN: port the board refuses"; CHECK(cold());
    exited(0x7b,(0x1f7ull<<16)|(1u<<9)|(1u<<4)|1u,CODE+1,0);
    CHECK(stock_handle_ioio(&ctx,vmcb,frame).outcome==StockOutcomeTerminal &&
          !strcmp(vcpu.port.refusal,"IOIO PORT REFUSED BY BOARD"));
    if (untouched(0)) return 1;
    site_name="REP INSB: unmapped destination"; CHECK(cold());
    exited(0x7b,(0x511ull<<16)|(1u<<9)|0x1du,CODE+2,0); frame[1]=1; frame[2]=0x511; frame[5]=1ull<<39;
    CHECK(stock_handle_ioio(&ctx,vmcb,frame).outcome==StockOutcomeTerminal && vcpu.port.fw_cfg.stage==3 && frame[1]==1);
    if (untouched(0)) return 1;
    site_name="REP OUTSB: byte the board refuses"; CHECK(cold());
    exited(0x7b,0x05110e1cull,CODE+2,0); frame[1]=1; frame[2]=0x511; *stock_cpu_gpr(vmcb,frame,6)=BUFFER;
    board.ports.item=0;
    CHECK(stock_handle_ioio(&ctx,vmcb,frame).outcome==StockOutcomeTerminal && vcpu.port.fw_cfg.stage==5 && frame[1]==1);
    if (untouched(0)) return 1;
    site_name="MMIO: device refuses"; CHECK(cold());
    {
        static const UINT8 store[2]={0x89,0x03}; /* MOV [RBX],EAX to a register the APIC refuses */
        exited(0x400,FINAL|6,STOCK_APIC_BASE+0x30,0);
        FIELD(UINT8,0xd0)=2; memcpy(vmcb+0xd1,store,2); *stock_cpu_gpr(vmcb,frame,3)=STOCK_APIC_BASE+0x30;
        CHECK(!stock_mmio_mov_exit(vmcb,arena,&board.ports,&vcpu.apic,frame,board.features,&vcpu.mmio,&vcpu.events));
        CHECK(vcpu.mmio.stage==6);
        if (untouched(0)) return 1;
    }
    site_name="flash: operand elsewhere"; CHECK(cold());
    {
        static const UINT8 store[2]={0x89,0x08};
        exited(0x400,FINAL|3,W01_CODE_GPA,0);
        FIELD(UINT8,0xd0)=2; memcpy(vmcb+0xd1,store,2); FIELD(UINT64,Rax)=W01_CODE_GPA+0x1000;
        CHECK(!stock_flash_noop_write(vmcb,arena,frame,board.features,&vcpu.events));
        if (untouched(0)) return 1;
    }
    site_name="PE store: image bytes changed"; CHECK(cold() && pe_setup());
    test_pin=stock_pe_store_dxe_hash;
    CHECK(pe_store()!=0);
    CHECK(FIELD(UINT32,0x68)==1 && FIELD(UINT64,Dr6)==DR6_BEFORE && !vcpu.events.queued &&
          FIELD(UINT64,Rip)==PE_BASE+stock_pe_store_sites[0].rip_rva && !w01_table(arena,StockPeInfo)[40]);
    return 0;
}

/* REP with elements left is not complete: no trap, and the shadow and RF
 * stay. Single-stepping it is refused before a byte moves. */
static int rep(void)
{
    for (int in=1;in>=0;--in) {
        site_name=in?"REP INSB with more":"REP OUTSB with more";
        tf=0; shadow=1;
        for (rf=0;rf<2;++rf) {
            CHECK(cold());
            CHECK(!string_port(in,3));
            CHECK(frame[1]==2);
            if (untouched(0)) return 1;
        }
        rf=0;
        site_name=in?"REP INSB under TF":"REP OUTSB under TF";
        tf=1; shadow=1;
        CHECK(cold());
        memset(dram+BUFFER,0x5a,4);
        const char *stop=string_port(in,2);
        CHECK(stop && !strcmp(stop,"IOIO REP WITH TF") && vcpu.port.fw_cfg.stage==StockInsStageStep);
        CHECK(frame[1]==2 && frame[5]==BUFFER && *stock_cpu_gpr(vmcb,frame,6)==BUFFER && !board.ports.offset);
        CHECK(dram[BUFFER]==0x5a);
        if (untouched(0)) return 1;
    }
    return 0;
}

/* The owners that restart the instruction complete nothing: no trap, the
 * shadow stays. With TF they refuse, as before. */
static int restart(void)
{
    site_name="lazy exec and write owners";
    for (tf=0;tf<2;++tf) {
        shadow=1;
        CHECK(cold());
        UINT8 *page=ram(0x600000,0x200000);
        CHECK(page!=NULL);
        exited(0x400,FINAL|0x15,0x600000,0); FIELD(UINT64,Rip)=0x600000;
        const BOOLEAN exec=stock_lazy_exec_page(vmcb,arena,&vcpu.lazy);
        CHECK(exec==!tf);
        CHECK(FIELD(UINT64,Rip)==0x600000 && FIELD(UINT32,0x68)==1 && !vcpu.events.queued && FIELD(UINT64,Dr6)==DR6_BEFORE);
        if (tf) continue;
        exited(0x400,FINAL|7,0x600000,0);
        CHECK(!stock_page_exit(vmcb,&vcpu,&board,frame));
        if (untouched(0)) return 1;
    }
    return 0;
}

/* An exit that completes nothing queues no trap. */
static int not_completed(void)
{
    UINT32 policy[6];
    CHECK(stock_policy_vectors(Vector5,policy));
    tf=1; shadow=1;
    static const struct { const char *name; UINT64 code; UINT32 msr; unsigned vector; } cases[]={
        {"RSM: #UD",0x73,0,6},{"RDMSR of an unlisted MSR: #GP",0x7c,0x1d9,13}};
    for (unsigned n=0;n<2;++n) {
        site_name=cases[n].name; CHECK(cold());
        exited(cases[n].code,0,0,CODE+2); frame[1]=cases[n].msr;
        const StockExitResult r=stock_exit_dispatch(stock_exit_handlers,policy,&ctx,vmcb,frame);
        CHECK(r.outcome==StockOutcomeInject);
        CHECK(!stock_exit_complete(vmcb,board.features,r,&vcpu.events,&vcpu.apic,&inject_vec));
        CHECK(FIELD(UINT64,Rip)==CODE && FIELD(UINT32,0x68)==1 && FIELD(UINT64,Dr6)==DR6_BEFORE);
        CHECK((vcpu.events.queued&0x800007ff)==(0x80000300u|cases[n].vector));
    }
    site_name="refusal: CPL 1"; CHECK(cold());
    exited(0x72,0,0,CODE+2); FIELD(UINT8,0x4cb)=1;
    CHECK(stock_exit_dispatch(stock_exit_handlers,policy,&ctx,vmcb,frame).outcome==StockOutcomeTerminal);
    if (untouched(0)) return 1;
    return 0;
}

/* What waited behind the shadow is delivered after the trap: with TF the
 * entry carries the #DB and only asks for a window; without TF the vector is
 * accepted, and an NMI injected, at that entry. */
static int waiting(void)
{
    UINT32 policy[6];
    CHECK(stock_policy_vectors(Vector5,policy));
    shadow=1;
    for (tf=0;tf<2;++tf) {
        site_name="vector behind the shadow"; CHECK(cold());
        vcpu.apic.svr=0x1ff; vcpu.apic.irr[2]=1u<<2; /* vector 42h */
        CHECK(!retire_advance());
        /* retire_advance cleared RFLAGS to TF only: the guest has IF set. */
        FIELD(UINT64,Flags)|=0x200;
        CHECK(!stock_event_enter(&vcpu.events,vmcb,&vcpu.apic));
        if (!tf) {
            CHECK(!FIELD(UINT32,0xa8) && vcpu.apic.isr[2]==(1u<<2) && !vcpu.apic.irr[2]);
            CHECK(((UINT32)FIELD(UINT64,IntControl)&StockEvtVIrq) && (FIELD(UINT64,IntControl)>>32)==0x42);
            continue;
        }
        CHECK(FIELD(UINT64,0xa8)==DB_EVENT && !vcpu.apic.isr[2] && vcpu.apic.irr[2]==(1u<<2));
        CHECK(vcpu.events.window && (FIELD(UINT32,Intercepts)&StockEvtVintrIntercept));
        /* The handler runs; its first boundary with IF set is the VINTR exit. */
        const char *stop;
        FIELD(UINT64,ExitCode)=0x64; FIELD(UINT64,0x88)=0;
        CHECK(!stock_event_exited(&vcpu.events,vmcb,&vcpu.apic) && stock_event_exit(&vcpu.events,vmcb,0x64,&stop) && !stop);
        CHECK(!stock_event_enter(&vcpu.events,vmcb,&vcpu.apic));
        CHECK(!FIELD(UINT32,0xa8) && vcpu.apic.isr[2]==(1u<<2) && (FIELD(UINT64,IntControl)>>32)==0x42);
    }
    for (tf=0;tf<2;++tf) {
        site_name="NMI behind the shadow"; CHECK(cold());
        vcpu.events.nmi_pending=1;
        CHECK(!retire_advance());
        CHECK(!stock_event_enter(&vcpu.events,vmcb,&vcpu.apic));
        if (!tf) CHECK((FIELD(UINT64,0xa8)&0x80000700u)==0x80000200u && !vcpu.events.nmi_pending);
        else CHECK(FIELD(UINT64,0xa8)==DB_EVENT && vcpu.events.nmi_pending && vcpu.events.window);
    }
    return 0;
}

int main(void)
{
    UINT8 *reserve=VirtualAlloc(NULL,(size_t)(Q35_LOW_DRAM_BYTES+Q35_LOW_DRAM_ALIGNMENT),MEM_RESERVE,PAGE_NOACCESS);
    if (!reserve) { fprintf(stderr,"cannot reserve the DRAM model\n"); return 2; }
    dram=(UINT8 *)(((UINTN)reserve+Q35_LOW_DRAM_ALIGNMENT-1)&~(UINTN)(Q35_LOW_DRAM_ALIGNMENT-1));
    if (!ram(0,0x200000) || !ram(TABLES,0x300000) || !ram(SHADOW_BASE,0x200000) || !ram(PE_BASE&~0x1fffffull,0x200000)) {
        fprintf(stderr,"cannot commit the DRAM model\n");
        return 2;
    }
    if (every_site() || queued_event() || resume_flag() || predicates() || late_refusals() || rep() || restart() ||
        not_completed() || waiting()) return 1;
    puts("stock step trap: PASS (every completion ends the shadow, clears RF and queues one #DB under TF; refusals, restarts and injected faults do not)");
    return 0;
}
