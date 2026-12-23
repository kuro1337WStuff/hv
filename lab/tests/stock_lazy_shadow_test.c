/* Host control for nested page faults that the lazy page owners take while
 * the guest is in an interrupt shadow (firmware/stock_data_walk.h
 * stock_lazy_long_profile, firmware/stock_dxe_admit.h), and for the
 * interrupt-shadow guest of the event fixture that produces them on real
 * exits (firmware/event_guest.asm EfStiStart, event_fixture.h EF_MODE_STI).
 * Windows host only, like event_fixture_test.c: it reserves 2 GiB of address
 * space for the guest DRAM model and commits the pages it touches. No SVM,
 * MSR or VM, and no guest instruction runs.
 *
 * What it shows, with the firmware's own functions on authored exits, in
 * the order the guest's cases produce them:
 *  - an instruction that crosses into a page never fetched from is admitted
 *    on that page, with no shadow (PLAIN) and with the interrupt shadow set
 *    (STI-WRITE, STI-READ); the store to a read+execute page likewise
 *    (STI-STORE). RIP and VMCB 068h are left as the exit saved them, the
 *    next entry injects nothing, and each restart in a shadow gets its
 *    HV:NPT:INTSHADOW line, the first StockLazyShadowLogLimit only;
 *  - with a vector pending across such a restart (STI-IRQ) the next entry
 *    keeps the VINTR window and arms nothing; the vector is armed at the
 *    entry after the VINTR exit, whose RIP is past the instruction the
 *    shadow covered. The same fault without the shadow arms it at once,
 *    which is what the guest's case detects;
 *  - the xAPIC access before the STI is retired inside its own exit and
 *    leaves nothing pending: the MMIO diagnostics a later stop prints
 *    describe that later exit, not the retired access;
 *  - an xAPIC access that itself crosses the page boundary is admitted and
 *    then emulated (MMIO-WRITE, MMIO-READ);
 *  - a single-stepped instruction that takes either fault, at CPL 0 and in
 *    64-bit and compatibility code at CPL 3, restarts with RFLAGS.TF as it
 *    was and without a #DB of the board;
 *  - what stays a stop: a shadow together with an interrupted delivery
 *    (EXITINTINFO valid, also for an event that would only re-execute),
 *    VM, an armed DR7 breakpoint, a mode outside
 *    the profile, an emulated xAPIC access inside a shadow, and a fetch
 *    from a page that is not DRAM or that policy never makes executable.
 * The VMCB is not a page of the control arena: the owners and the per-entry
 * gate must reach the arena through its own base, and the arena's first page,
 * poisoned, must stay as it was.
 *
 * The owner order of a nested page fault is copied from stock_page_exit
 * (firmware/stock_uefi.h), which needs the EFI build; see page_exit().
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_lazy_shadow_test.c
 * Add /DHV_DBG_EVENT=0 to check MMIO retirement without event lines.
 * With the assembled guest as data (object from build.cmd l1-stock-uefi
 * debug event-fixture-sti), which also checks the real blob, its stubs and
 * its gate table:
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /DEVENT_FIXTURE_BLOB lab\tests\stock_lazy_shadow_test.c
 *    /link build\stock-uefi-debug-event-fixture-sti\event_guest.obj
 * That build also takes `--image FILE`: instead of testing, it writes the
 * start state and the memory image event_fixture_build produces for the
 * assembled guest (17 little-endian quadwords in EventFixtureCpu order, then
 * the pages of the image, as event_fixture_test.c writes it) for
 * lab/tests/event_fixture_sti_replay.py.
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
#define HV_EVENT_FIXTURE 3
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

/* The cold map reads CPUID and the MTRRs through two seams; model one
 * write-back range over everything, as stock_npt_paths_test.c does. */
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
#include "../../firmware/stock_port_exit.h"
#include "../../firmware/stock_mmio_exit.h"
#include "../../firmware/stock_shadow_seal.h"
#include "../../firmware/stock_pei_admit.h"
#include "../../firmware/stock_cpu_exit.h"
static unsigned stock_inject_vec=0xffffffffu; /* the one vCPU's dropped exception intercept (StockVcpu.inject_vec) */
#include "../../firmware/event_fixture.h"

static char serial[4096];
static void stock_uart(const char *s)
{
    const size_t used=strlen(serial), more=strlen(s);
    if (used+more<sizeof serial) memcpy(serial+used,s,more+1);
}
static void stock_uart_hex(UINT64 v) /* 16 upper-case digits, as the firmware prints */
{
    char b[17];
    b[16]=0;
    for (unsigned i=16;i;v>>=4) b[--i]="0123456789ABCDEF"[v&15];
    stock_uart(b);
}

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)

/* The six stubs of the guest (event_guest.asm EfStiStubs), in the order of
 * the trap pages they start on: PLAIN, STI-WRITE, STI-READ, STI-IRQ,
 * MMIO-WRITE, MMIO-READ. Byte 0 goes to page offset FF2h, so byte 9, the
 * crossing instruction, is at FFBh, byte 14 is the first of the next page
 * and byte 19, what follows a crossing MOV RAX,imm64, is at its offset 5.
 * STI-STORE has no stub: it stores to trap page 0 once PLAIN has run. */
enum { StubBytes=21, StubAt=0xff2, CrossAt=0xffb, AfterAt=5, Stubs=6, StorePage=0, StoreAt=0x800,
       Plain=0, StiWrite, StiRead, StiIrq, MmioWrite, MmioRead, TimerVector=0x42, TimerNs=100000 };
static const UINT8 stub[Stubs][StubBytes]={
    {0x66,0x0f,0x1f,0x44,0x00,0x00, 0x66,0x90, 0x90, 0x48,0xb8,0xa8,0xa7,0xa6,0xa5,0xa4,0xa3,0xa2,0xa1, 0x90, 0xc3},
    {0x89,0x83,0xb0,0x00,0x00,0x00, 0x66,0x90, 0xfb, 0x48,0xb8,0xb8,0xb7,0xb6,0xb5,0xb4,0xb3,0xb2,0xb1, 0xfa, 0xc3},
    {0x8b,0x8b,0x30,0x00,0x00,0x00, 0x66,0x90, 0xfb, 0x48,0xb8,0xc8,0xc7,0xc6,0xc5,0xc4,0xc3,0xc2,0xc1, 0xfa, 0xc3},
    {0x66,0x0f,0x1f,0x44,0x00,0x00, 0x66,0x90, 0xfb, 0x48,0xb8,0x98,0x97,0x96,0x95,0x94,0x93,0x92,0x91, 0xfa, 0xc3},
    {0x66,0x0f,0x1f,0x44,0x00,0x00, 0x66,0x90, 0x90, 0x89,0x83,0xb0,0x00,0x00,0x00, 0xb8,0xd4,0xd3,0xd2,0xd1, 0xc3},
    {0x66,0x0f,0x1f,0x44,0x00,0x00, 0x66,0x90, 0x90, 0x8b,0x8b,0x30,0x00,0x00,0x00, 0xb8,0xe4,0xe3,0xe2,0xe1, 0xc3},
};
/* STI; MOV [R14+800h],EAX; CLI: the store of STI-STORE. */
static const UINT8 store_insn[9]={0xfb,0x41,0x89,0x86,0x00,0x08,0x00,0x00,0xfa};
/* The blob's stores to the xAPIC, MOV [RBX+RDX],EAX, and its read of the
 * IRR word of vectors 40h..5Fh, MOV ECX,[RBX+220h]. */
static const UINT8 apic_store_insn[3]={0x89,0x04,0x13};
static const UINT8 irr_read_insn[6]={0x8b,0x8b,0x20,0x02,0x00,0x00};

#ifdef EVENT_FIXTURE_BLOB
#define BLOB EfStiStart
#define BLOB_BYTES ((size_t)(EfStiEnd-EfStiStart))
#define GATES EfStiGates
#define GATE_COUNT ((size_t)(EfStiGatesEnd-EfStiGates))
#define STORE_SITE ((size_t)(EfStiStoreSite-EfStiStart))
#else
/* Stand-in with the shape the builder needs: a first byte, the store and
 * two handler offsets. Its bytes never execute. */
static const UINT8 stand_in[32]={0xfc,[8]=0xfb,0x41,0x89,0x86,0x00,0x08,0x00,0x00,0xfa};
static const EventFixtureGate stand_gates[]={{TimerVector,20},{EF_GATE_DEFAULT,24}};
#define BLOB stand_in
#define BLOB_BYTES sizeof(stand_in)
#define GATES stand_gates
#define GATE_COUNT (sizeof(stand_gates)/sizeof(stand_gates[0]))
#define STORE_SITE 9u
#endif

enum { Nrips=1u<<3, DecodeAssists=1u<<7, Vector5=0x15, Shadow=0x68, ExitIntInfo=0x88, EventInj=0xa8 };
#define FINAL (1ull<<32)
#define EXEC_FAULT (FINAL|0x15)   /* P, US, ID */
#define WRITE_FAULT (FINAL|0x7)   /* P, RW, US */
#define MMIO_WRITE (FINAL|0x6)    /* not present, RW, US */
#define MMIO_READ (FINAL|0x4)     /* not present, US */
#define CODE (EF_G_BASE+(UINT64)EF_P_CODE*EF_PAGE)
#define TRAP(n) (EF_G_BASE+(UINT64)(EF_P_TRAP+(n))*EF_PAGE)
#define APIC_VERSION 0x00050014u  /* stock_xapic.h, register 30h */

static _Alignas(4096) UINT64 arena[StandaloneGuestPages][512];
static StockArena *const ctl=(StockArena *)arena; /* the control arena */
static _Alignas(4096) UINT8 vcpu_vmcb[4096];
static UINT8 *const vmcb=vcpu_vmcb;     /* the VMCB of the vCPU: no arena page */
enum { Poison=0xe7 };                   /* fills arena page Vmcb, which no call here owns */
static int poison_kept(void)
{
    for (unsigned i=0;i<4096;++i) if (w01_page(ctl,Vmcb)[i]!=Poison) return 0;
    return 1;
}
static UINT64 *const frame=arena[Code]; /* RunGprGuest bank, as stock_switch_enter passes it */
static UINT8 *dram; /* host address of guest-physical 0 */
static StockPeiPorts board;
static StockXapic vapic; /* the one vCPU's local APIC (StockVcpu.apic) */
static StockMmioLast vmmio; /* the one vCPU's MMIO last-call record (StockVcpu.mmio) */
static StockEvents ev;
static uint64_t now_ns;

static uint64_t board_clock(void *context) { (void)context; return now_ns; }
static void board_tx(uint8_t byte) { (void)byte; }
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
static BOOLEAN writable(UINT64 gpa) { const StockNptLookup l=look(gpa); return l.rights.present && l.rights.write; }
static BOOLEAN executable(UINT64 gpa) { const StockNptLookup l=look(gpa); return l.rights.present && l.rights.exec; }
static UINT64 table_hash(void)
{
    UINT64 h=1469598103934665603ull;
    for (UINTN p=Pml4;p<W01Flash;++p) {
        if (p==Code) continue; /* the guest register bank: not a table */
        for (unsigned i=0;i<512;++i) h=(h^arena[p][i])*1099511628211ull;
    }
    return h;
}

/* The cold board as run_standalone_l2 has it before the fixture hook, as in
 * event_fixture_test.c. */
static int cold(void)
{
    static const StockPeiPorts fresh=STOCK_PEI_COLD(&stock_ram);
    static const StockXapic fresh_apic=STOCK_XAPIC_COLD; vapic=fresh_apic;
    memset(arena,0,sizeof arena); serial[0]=0;
    memset(w01_page(ctl,Vmcb),Poison,W01Page);
    memset(vcpu_vmcb,0,sizeof vcpu_vmcb);
    stock_dxe_registry_count=0; stock_dxe_deferred_count=0;
    memset(&stock_npf_retry,0,sizeof stock_npf_retry); stock_npf_resumes=0;
    stock_lazy_shadow_restarts=0;
    stock_inject_vec=0xffffffffu;
    CHECK(q35_low_ram_bind(&stock_ram,(UINTN)dram,Q35_LOW_DRAM_BYTES));
    w01_memory(ctl);
    FIELD(UINT64,IopmPa)=(UINTN)ctl+Iopm*EFI_PAGE_SIZE;
    FIELD(UINT64,MsrpmPa)=(UINTN)ctl+Msrpm*EFI_PAGE_SIZE;
    FIELD(UINT32,Asid)=1; FIELD(UINT32,IntControl)=1u<<24;
    FIELD(UINT64,NpEnable)=1; FIELD(UINT64,NestedCr3)=(UINTN)w01_page(ctl,Pml4);
    FIELD(UINT64,Dr6)=0xffff0ff0u; FIELD(UINT64,Dr7)=0x400; FIELD(UINT64,Flags)=2;
    FIELD(UINT64,Cr0)=0x60000010u; FIELD(UINT64,GuestEfer)=SVME;
    FIELD(UINT16,Cs)=0xf000; FIELD(UINT16,Cs+2)=0x9b; FIELD(UINT64,Cs+8)=0xffff0000ull;
    FIELD(UINT64,Rip)=0xfff0;
    CHECK(stock_cpu_controls(vmcb,ctl,Vector5) && stock_npt_owned(vmcb,ctl,TRUE));
    board=fresh; board.elapsed_ns=board_clock; board.serial_tx=board_tx;
    now_ns=0;
    stock_event_init(&ev,Nrips|DecodeAssists);
    return 0;
}

/* A fresh #VMEXIT(NPF) of the guest: the exit fields, RIP, RFLAGS.IF and the
 * interrupt shadow as the processor saved them; everything else stays what
 * event_fixture_cold or an earlier step left. `shadow` is the state after
 * an STI that set IF. */
static void npf(UINT64 info1, UINT64 gpa, UINT64 rip, BOOLEAN shadow, UINT64 exitintinfo)
{
    FIELD(UINT64,ExitCode)=0x400; FIELD(UINT64,Info1)=info1; FIELD(UINT64,Info2)=gpa;
    FIELD(UINT64,Rip)=rip; FIELD(UINT64,NextRip)=0; FIELD(UINT64,ExitIntInfo)=exitintinfo;
    FIELD(UINT64,Shadow)=shadow?1:0; FIELD(UINT64,Flags)=shadow?0x246:0x46;
    FIELD(UINT8,TlbControl)=0; serial[0]=0;
}

/* The owners stock_page_exit consults for a nested page fault, in its
 * order, returning the name of the one that took it. Left out, as in
 * event_fixture_test.c: the legacy hole and PEIFV branches (address-gated)
 * and the two write owners after the lazy one. */
static const char *page_exit(void)
{
    BOOLEAN done;
    const char *stop=stock_npf_gate(vmcb,ctl,&stock_npf_retry,&done);
    if (done) return stop ? stop : "gate";
    if (stock_mmio_mov_exit(vmcb,ctl,&board,&vapic,frame,DecodeAssists,&vmmio,&ev)) return "mmio";
    if (stock_shadow_write_stop(vmcb,ctl)) return "SEALED SHADOW WRITE";
    const UINT64 info=FIELD(UINT64,Info1)&~4ull, fault=FIELD(UINT64,Info2);
    if (info==(FINAL|3) && stock_firmware_phase(ctl)) {
        if (stock_lazy_long_profile(vmcb) && stock_firmware_store(vmcb,ctl,&vlazy)) return "firmware image write";
    } else if (info==(FINAL|3) && stock_dxe_data_copy_write(vmcb,ctl,&vlazy)) return "image data write";
    if (info==(FINAL|3) && stock_lazy_write_page(vmcb,ctl,&vlazy)) return "lazy write";
    if (info==(FINAL|0x11) && stock_seal_shadow(vmcb,ctl)) return "shadow seal";
    if (info==(FINAL|0x11)) {
        BOOLEAN restored=FALSE;
        if (!stock_dxe_restore_deferred(vmcb,ctl,fault,&restored)) return "DEFERRED RESTORE FAIL";
        if (restored) return "deferred restore";
        const char *early;
        if (stock_firmware_fetch(vmcb,ctl,NULL,0,&early)) return early ? early : "firmware image";
        if (stock_dxe_window_ok(fault&~0x1fffffull) && stock_activate_dxe(vmcb,ctl)) return "dxe image";
        if (stock_lazy_exec_page(vmcb,ctl,&vlazy)) return "lazy exec";
    }
    return "NESTED PAGE FAULT";
}
static int took(const char *owner) { return !strcmp(page_exit(),owner); }
/* The whole exit as the run loop sees it: event layer, page owners, and for
 * a resumed guest the next entry. Returns the owner or the stop. */
static const char *exit_and_enter(void)
{
    if (stock_event_exited(&ev,vmcb,&vapic)) return "EVENT STOP";
    const char *owner=page_exit();
    if (strcmp(owner,"lazy exec") && strcmp(owner,"lazy write") && strcmp(owner,"mmio")) return owner;
    if (stock_event_enter(&ev,vmcb,&vapic) || !stock_cpu_controls_ready(vmcb,ctl,Vector5,&ev,stock_inject_vec)) return "ENTRY";
    return owner;
}
static int line_is(const char *prefix, UINT64 gpa, UINT64 rip, UINT64 info, UINT64 n)
{
    char want[160];
    snprintf(want,sizeof want,"%sGPA=%016llX:RIP=%016llX:INFO=%016llX:N=%016llX\r\n",prefix,
             (unsigned long long)gpa,(unsigned long long)rip,(unsigned long long)info,(unsigned long long)n);
    return !strcmp(serial,want);
}
#define INTSHADOW "HV:NPT:INTSHADOW:"

/* One access of a stub to an xAPIC register as a nested page fault with
 * decode assist bytes (VMCB 0D0h count, 0D1h bytes): `insn` is the stub
 * from the instruction on, `count` what the processor fetched of it. */
static const char *apic_access(UINT64 info1, UINT32 reg, UINT64 rip, const UINT8 *insn, unsigned count, BOOLEAN shadow)
{
    npf(info1,EF_APIC_VA+reg,rip,shadow,0);
    FIELD(UINT8,0xd0)=(UINT8)count; memcpy(vmcb+0xd1,insn,count);
    *stock_cpu_gpr(vmcb,frame,3)=EF_APIC_VA; *stock_cpu_gpr(vmcb,frame,1)=0; FIELD(UINT64,Rax)=0;
    return exit_and_enter();
}
/* One store of the blob to an xAPIC register through efs_apic, IF = 0. */
static int apic_store(UINT32 reg, UINT32 value)
{
    const UINT64 rip=CODE+8;
    npf(MMIO_WRITE,EF_APIC_VA+reg,rip,FALSE,0);
    FIELD(UINT8,0xd0)=sizeof apic_store_insn; memcpy(vmcb+0xd1,apic_store_insn,sizeof apic_store_insn);
    *stock_cpu_gpr(vmcb,frame,3)=EF_APIC_VA; *stock_cpu_gpr(vmcb,frame,2)=reg; FIELD(UINT64,Rax)=value;
    return !strcmp(exit_and_enter(),"mmio") && FIELD(UINT64,Rip)==rip+sizeof apic_store_insn;
}
/* The crossing fetch of stub `n`: RIP on trap page n, the fault on page
 * n + 1, which has never been fetched from. */
static const char *cross(unsigned n, BOOLEAN shadow, UINT64 exitintinfo)
{
    npf(EXEC_FAULT,TRAP(n+1),TRAP(n)+CrossAt,shadow,exitintinfo);
    return exit_and_enter();
}
static BOOLEAN fresh(UINT64 gpa) { return writable(gpa) && !executable(gpa); }
static BOOLEAN admitted(UINT64 gpa) { return !writable(gpa) && executable(gpa); }
/* A resumed guest is exactly where the exit left it: same RIP, the shadow
 * still set or still clear, nothing to inject and no vector armed. */
static BOOLEAN restarts(UINT64 rip, BOOLEAN shadow)
{
    return FIELD(UINT64,Rip)==rip && (FIELD(UINT64,Shadow)&1)==(shadow?1u:0u) && !FIELD(UINT64,EventInj) &&
           !(FIELD(UINT32,IntControl)&(1u<<8)) && !ev.queued && FIELD(UINT8,TlbControl);
}

static int run(void)
{
    /* The whole 2 MiB block: the image-covering search of stock_activate_dxe
     * reads the first bytes of every page below a fetch fault in its block. */
    UINT8 *image=ram(EF_G_BASE,0x200000);
    UINT64 hash;
    CHECK(image && !cold());
    CHECK(!event_fixture_cold(vmcb,ctl,BLOB,BLOB_BYTES,GATES,GATE_COUNT,EF_MODE_STI));
    { char want[96];
      snprintf(want,sizeof want,"HV:EVT:FIXTURE:MODE=0000000000000003:RIP=%016llX:",(unsigned long long)CODE);
      CHECK((strstr(serial,want)!=NULL)==HV_DBG_EVENT); }
    CHECK(*stock_cpu_gpr(vmcb,frame,1)==EF_MODE_STI && *stock_cpu_gpr(vmcb,frame,6)==TRAP(0));
    CHECK(*stock_cpu_gpr(vmcb,frame,7)>=Stubs+3); /* six boundaries: seven trap pages, and two for the STEP cases */
    CHECK(stock_lazy_long_profile(vmcb) && stock_plain_long_mode(vmcb));

    /* The guest's first fetch, then its copy of the stubs: every trap page
     * is still writable and never fetched from, so the copy takes no exit. */
    npf(EXEC_FAULT,CODE,CODE,FALSE,0);
    CHECK(!strcmp(exit_and_enter(),"lazy exec") && admitted(CODE));
    for (unsigned n=0;n<=Stubs;++n) CHECK(fresh(TRAP(n)));
    for (unsigned n=0;n<Stubs;++n) {
        memcpy(image+(EF_P_TRAP+n)*EF_PAGE+StubAt,stub[n],EF_PAGE-StubAt);
        memcpy(image+(EF_P_TRAP+n+1)*EF_PAGE,stub[n]+(EF_PAGE-StubAt),StubBytes-(EF_PAGE-StubAt));
    }
    CHECK(EF_PAGE-StubAt==14 && StubAt+9==CrossAt);

    /* ---- PLAIN: the crossing alone. The stub's first fetch admits page
     * 0, the crossing MOV page 1; both are ordinary fetch faults, logged by
     * the shadow-allocation owner (stock_shadow_view) as every one is. ---- */
    npf(EXEC_FAULT,TRAP(0)+StubAt,TRAP(0)+StubAt,FALSE,0);
    CHECK(!strcmp(exit_and_enter(),"lazy exec") && admitted(TRAP(0)) && fresh(TRAP(1)));
    CHECK(!strcmp(cross(Plain,FALSE,0),"lazy exec") && admitted(TRAP(1)) && fresh(TRAP(2)));
    CHECK(restarts(TRAP(0)+CrossAt,FALSE) && !stock_lazy_shadow_restarts);
    { char want[96];
      snprintf(want,sizeof want,"HV:SHADOW:F=%016llX:IP=%016llX:",(unsigned long long)TRAP(1),(unsigned long long)(TRAP(0)+CrossAt));
      CHECK(strstr(serial,want) && !strstr(serial,INTSHADOW)); }

    /* ---- STI-WRITE: MOV [xAPIC EOI],EAX is emulated to its end; nothing
     * of it is pending afterwards. Then STI, and the crossing fetch faults
     * with the shadow set. ---- */
    CHECK(!strcmp(apic_access(MMIO_WRITE,0xb0,TRAP(1)+StubAt,stub[StiWrite],14,FALSE),"mmio"));
    CHECK(FIELD(UINT64,Rip)==TRAP(1)+StubAt+6);
    CHECK((strstr(serial,"HV:APICW=00000000FEE000B0:0000000000000000:0000000000000004\r\n")!=NULL)==HV_DBG_EVENT);
    /* what a retired access leaves in the diagnostics of the MMIO owner */
    CHECK(vmmio.stage==3 && vmmio.va==EF_APIC_VA+0xb0 && vmmio.wgpa==EF_APIC_VA+0xb0);
    hash=table_hash();
    CHECK(!strcmp(cross(StiWrite,TRUE,0),"lazy exec"));
    CHECK(admitted(TRAP(2)) && fresh(TRAP(3)) && hash!=table_hash());
    CHECK(restarts(TRAP(1)+CrossAt,TRUE) && stock_lazy_shadow_restarts==1);
    CHECK(line_is(INTSHADOW,TRAP(2),TRAP(1)+CrossAt,FINAL|0x11,1)); /* the only line of this exit */
    /* The diagnostics describe this exit, in which the MMIO owner got no
     * further than the fault shape (a fetch), not the store retired before
     * it. */
    CHECK(vmmio.stage==1 && !vmmio.va && !vmmio.wgpa && !vlazy.stage);

    /* ---- STI-READ: the same behind MOV ECX,[xAPIC version]. ---- */
    CHECK(!strcmp(apic_access(MMIO_READ,0x30,TRAP(2)+StubAt,stub[StiRead],14,FALSE),"mmio"));
    CHECK(FIELD(UINT64,Rip)==TRAP(2)+StubAt+6 && *stock_cpu_gpr(vmcb,frame,1)==APIC_VERSION);
    CHECK(vmmio.stage==3 && vmmio.wgpa==EF_APIC_VA+0x30);
    CHECK(!strcmp(cross(StiRead,TRUE,0),"lazy exec") && admitted(TRAP(3)) && fresh(TRAP(4)));
    CHECK(restarts(TRAP(2)+CrossAt,TRUE) && line_is(INTSHADOW,TRAP(3),TRAP(2)+CrossAt,FINAL|0x11,2));
    CHECK(*stock_cpu_gpr(vmcb,frame,1)==APIC_VERSION && vmmio.stage==1);

    /* ---- STI-STORE: trap page 0 is read+execute since PLAIN; the store
     * behind the STI is the lazy write owner's fault, in the shadow. ---- */
    CHECK(admitted(TRAP(StorePage)));
    npf(WRITE_FAULT,TRAP(StorePage)+StoreAt,CODE+STORE_SITE,TRUE,0);
    CHECK(!strcmp(exit_and_enter(),"lazy write") && writable(TRAP(StorePage)));
    CHECK(restarts(CODE+STORE_SITE,TRUE) && line_is(INTSHADOW,TRAP(StorePage)+StoreAt,CODE+STORE_SITE,FINAL|0x3,3));

    /* ---- STI-IRQ: the guest starts the one-shot with IF = 0 and reads IRR
     * until the vector shows. From then on every entry requests the VINTR
     * window. ---- */
    CHECK(apic_store(0xf0,0x1ff) && apic_store(0x3e0,0xb) && apic_store(0x320,TimerVector) && apic_store(0x380,TimerNs));
    CHECK(stock_apic_deadline(&vapic)==TimerNs && !stock_apic_pending(&vapic));
    now_ns=TimerNs-1;
    CHECK(!strcmp(apic_access(MMIO_READ,0x220,CODE+8,irr_read_insn,sizeof irr_read_insn,FALSE),"mmio"));
    CHECK(!(*stock_cpu_gpr(vmcb,frame,1)&4) && !ev.window);
    now_ns=TimerNs;
    CHECK(!strcmp(apic_access(MMIO_READ,0x220,CODE+8,irr_read_insn,sizeof irr_read_insn,FALSE),"mmio"));
    CHECK((*stock_cpu_gpr(vmcb,frame,1)&4) && stock_apic_pending(&vapic)==TimerVector && ev.window && !ev.armed);
    /* STI, then the crossing fetch faults in the shadow with IF = 1. The
     * page is admitted; the entry keeps the window and arms nothing, so
     * the vector cannot be taken before the instruction the shadow covers. */
    CHECK(!strcmp(cross(StiIrq,TRUE,0),"lazy exec") && admitted(TRAP(StiIrq+1)) && fresh(TRAP(StiIrq+2)));
    CHECK(FIELD(UINT64,Rip)==TRAP(StiIrq)+CrossAt && (FIELD(UINT64,Shadow)&1) && !FIELD(UINT64,EventInj));
    CHECK(ev.window && !ev.armed && !ev.queued && !vapic.isr[2] && stock_apic_pending(&vapic)==TimerVector);
    CHECK(line_is(INTSHADOW,TRAP(StiIrq+1),TRAP(StiIrq)+CrossAt,FINAL|0x11,4));
    /* The processor runs the MOV and takes the VINTR intercept at the next
     * boundary, the CLI, outside the shadow. Only the entry after that
     * exit arms the vector, with the RIP past the MOV. */
    { const char *stop="";
      FIELD(UINT64,ExitCode)=0x64; FIELD(UINT64,Info1)=0; FIELD(UINT64,Info2)=0; FIELD(UINT64,ExitIntInfo)=0;
      FIELD(UINT64,Rip)=TRAP(StiIrq+1)+AfterAt; FIELD(UINT64,Shadow)=0; FIELD(UINT64,Flags)=0x246; serial[0]=0;
      CHECK(!stock_event_exited(&ev,vmcb,&vapic) && stock_event_exit(&ev,vmcb,0x64,&stop) && !stop && !ev.window);
      CHECK(!stock_event_enter(&ev,vmcb,&vapic) && stock_cpu_controls_ready(vmcb,ctl,Vector5,&ev,stock_inject_vec));
      CHECK(ev.armed && (FIELD(UINT32,IntControl)&(1u<<8)) && FIELD(UINT8,0x64)==TimerVector && (vapic.isr[2]&4));
      CHECK(!FIELD(UINT64,EventInj) && FIELD(UINT64,Rip)==TRAP(StiIrq+1)+AfterAt && !serial[0]); }
    /* Taken (V_IRQ cleared by the processor); the handler writes EOI. */
    FIELD(UINT32,IntControl)&=~(1u<<8);
    CHECK(apic_store(0xb0,0) && !vapic.isr[2] && !vapic.irr[2] && !ev.armed && !ev.window);

    /* ---- MMIO-WRITE, MMIO-READ: the xAPIC access is the crossing
     * instruction. Its second page is admitted by an ordinary fetch fault;
     * the access then exits with the bytes of both pages and is retired
     * onto the second page. No shadow anywhere. ---- */
    CHECK(!strcmp(cross(MmioWrite,FALSE,0),"lazy exec") && admitted(TRAP(MmioWrite+1)) && fresh(TRAP(MmioRead+1)));
    CHECK(!strcmp(apic_access(MMIO_WRITE,0xb0,TRAP(MmioWrite)+CrossAt,stub[MmioWrite]+9,12,FALSE),"mmio"));
    CHECK(FIELD(UINT64,Rip)==TRAP(MmioWrite+1)+1 && !vapic.isr[2]);
    CHECK(!strcmp(cross(MmioRead,FALSE,0),"lazy exec") && admitted(TRAP(MmioRead+1)));
    CHECK(!strcmp(apic_access(MMIO_READ,0x30,TRAP(MmioRead)+CrossAt,stub[MmioRead]+9,12,FALSE),"mmio"));
    CHECK(FIELD(UINT64,Rip)==TRAP(MmioRead+1)+1 && *stock_cpu_gpr(vmcb,frame,1)==APIC_VERSION);
    CHECK(stock_lazy_shadow_restarts==4);

    /* ---- Why STI-IRQ tells: the same fault with the vector pending and
     * IF = 1 but without the shadow, as it would arrive had VMCB 068h been
     * lost. The entry arms the vector at once, at the RIP of the crossing
     * instruction, which is the RIP the guest's handler would then see. ---- */
    { const UINT64 rip=EF_G_BASE+0x100ffb;
      vapic.irr[2]|=4;
      npf(EXEC_FAULT,EF_G_BASE+0x101000,rip,FALSE,0); FIELD(UINT64,Flags)=0x246;
      CHECK(!strcmp(exit_and_enter(),"lazy exec") && admitted(EF_G_BASE+0x101000));
      CHECK(ev.armed && !ev.window && (FIELD(UINT32,IntControl)&(1u<<8)) && FIELD(UINT8,0x64)==TimerVector);
      CHECK(FIELD(UINT64,Rip)==rip && (vapic.isr[2]&4) && stock_lazy_shadow_restarts==4);
      FIELD(UINT32,IntControl)&=~(1u<<8);
      CHECK(apic_store(0xb0,0) && !vapic.isr[2] && !ev.armed);
      CHECK(apic_store(0x320,0x10000) && !stock_apic_deadline(&vapic)); } /* as efs_halt leaves it */

    /* ---- Single step: the first fetch from a page, then a store to it. The
     * instruction has not retired, so its trap is still the processor's to
     * raise: TF and DR6 stay and nothing is injected. ---- */
    { static const struct { UINT8 cpl; UINT16 cs; } from[]={{0,0x29b},{3,0x2fb},{3,0x4fb}};
      const UINT64 dr6=FIELD(UINT64,Dr6);
      for (unsigned i=0;i<sizeof(from)/sizeof(from[0]);++i) {
          const UINT64 page=EF_G_BASE+0x140000+(UINT64)i*EF_PAGE, rip=page-5;
          CHECK(fresh(page));
          for (unsigned store=0;store<2;++store) {
              npf(store?WRITE_FAULT:EXEC_FAULT,page,rip,FALSE,0);
              FIELD(UINT64,Flags)=0x346; FIELD(UINT8,0x4cb)=from[i].cpl; FIELD(UINT16,Cs+2)=from[i].cs;
              CHECK(!strcmp(exit_and_enter(),store?"lazy write":"lazy exec"));
              CHECK(store ? writable(page) && executable(page) : admitted(page));
              CHECK(restarts(rip,FALSE) && FIELD(UINT64,Flags)==0x346 && FIELD(UINT64,Dr6)==dr6);
          }
      }
      FIELD(UINT8,0x4cb)=0; FIELD(UINT16,Cs+2)=0x29b; }

    /* ---- What stays a stop. Each is tried on a page never fetched from
     * and must leave the nested table, RIP and the counters alone. ---- */
    { const UINT64 page=EF_G_BASE+0x102000, rip=EF_G_BASE+0x101ffb;
      UINT8 *more=ram(page,EF_PAGE);
      const UINT64 count=stock_lazy_shadow_restarts;
      CHECK(more && fresh(page));
      hash=table_hash();
#define REFUSED(setup,restore) do { npf(EXEC_FAULT,page,rip,TRUE,0); setup; \
        CHECK(took("NESTED PAGE FAULT") && hash==table_hash() && FIELD(UINT64,Rip)==rip && \
              !FIELD(UINT8,TlbControl) && stock_lazy_shadow_restarts==count && !strstr(serial,INTSHADOW)); \
        CHECK(vlazy.stage==1); restore; } while (0)
      /* An interrupted delivery in a shadow. #PF with an error code (type
       * 3, vector 14) is an event the event layer injects again: the next
       * entry would not be a plain restart. INT 41h (type 4) would only
       * re-execute; the profile does not look at the type and refuses it
       * too, conservatively. */
      REFUSED(FIELD(UINT64,ExitIntInfo)=0x80000b0eu,FIELD(UINT64,ExitIntInfo)=0);
      REFUSED(FIELD(UINT64,ExitIntInfo)=0x80000441u,FIELD(UINT64,ExitIntInfo)=0);
      /* Virtual-8086 flag, an armed breakpoint: as without a shadow. */
      REFUSED(FIELD(UINT64,Flags)|=0x20000,(void)0);
      REFUSED(FIELD(UINT64,Dr7)=0x401,FIELD(UINT64,Dr7)=0x400);
      /* Modes outside the profile: CR4 with a bit the board does not run
       * (SMEP), compatibility code at CPL 0, CPL 1, paging off. */
      REFUSED(FIELD(UINT64,Cr4)|=1u<<20,FIELD(UINT64,Cr4)&=~(UINT64)(1u<<20));
      /* Both profiles accept every CR4 the guest can set and no other. */
      { const UINT64 cr4=FIELD(UINT64,Cr4);
        for (unsigned bit=0;bit<64;++bit) {
            FIELD(UINT64,Cr4)=0x20|(UINT64_C(1)<<bit);
            CHECK(!!stock_lazy_long_profile(vmcb)==(bit>=2 && bit<=10) && !!stock_completing_long_mode(vmcb)==(bit>=2 && bit<=10));
        }
        FIELD(UINT64,Cr4)=cr4; }
      REFUSED(FIELD(UINT16,Cs+2)=0x49b,FIELD(UINT16,Cs+2)=0x29b);
      REFUSED(FIELD(UINT8,0x4cb)=1,FIELD(UINT8,0x4cb)=0);
      REFUSED(FIELD(UINT64,Cr0)&=~0x80000000ull,FIELD(UINT64,Cr0)|=0x80000000ull);
#undef REFUSED
      /* The same delivery without a shadow, and the same shadow at CPL 3
       * (MOV SS opens one there), are restarts like any other. */
      npf(EXEC_FAULT,page,rip,FALSE,0x80000b0eu);
      CHECK(stock_lazy_long_profile(vmcb));
      npf(EXEC_FAULT,page,rip,TRUE,0); FIELD(UINT8,0x4cb)=3;
      CHECK(stock_lazy_long_profile(vmcb));
      FIELD(UINT8,0x4cb)=0;
      CHECK(hash==table_hash() && fresh(page));

      /* The write owner refuses the same conjunction: the first push of a
       * delivery (EXITINTINFO valid) on a read+execute page, in a shadow.
       * Without the shadow that push is the event fixture's own case and
       * is repaired. */
      { UINT8 *stack=ram(page+EF_PAGE,EF_PAGE);
        CHECK(stack);
        npf(EXEC_FAULT,page+EF_PAGE,page+EF_PAGE,FALSE,0);
        CHECK(took("lazy exec") && admitted(page+EF_PAGE));
        hash=table_hash();
        npf(WRITE_FAULT,page+2*EF_PAGE-8,CODE,TRUE,0x80000b0eu);
        CHECK(took("NESTED PAGE FAULT") && hash==table_hash() && !FIELD(UINT8,TlbControl) && !strstr(serial,INTSHADOW));
        npf(WRITE_FAULT,page+2*EF_PAGE-8,CODE,FALSE,0x80000b0eu);
        CHECK(took("lazy write") && writable(page+EF_PAGE) && stock_lazy_shadow_restarts==count); }

      /* An emulated access inside a shadow is retired like any other and
       * ends the shadow (stock_event_insn_done). One that interrupted a
       * delivery is not: RIP, the register and the xAPIC are untouched. */
      hash=table_hash();
      { const UINT8 tpr_store[6]={0x89,0x83,0x80,0x00,0x00,0x00}; /* MOV [RBX+80h],EAX */
        const UINT32 tpr=vapic.tpr;
        npf(MMIO_WRITE,EF_APIC_VA+0x80,rip,TRUE,0x80000b0eu);
        FIELD(UINT8,0xd0)=sizeof tpr_store; memcpy(vmcb+0xd1,tpr_store,sizeof tpr_store);
        *stock_cpu_gpr(vmcb,frame,3)=EF_APIC_VA; FIELD(UINT64,Rax)=0x20;
        CHECK(took("NESTED PAGE FAULT") && FIELD(UINT64,Rip)==rip && vapic.tpr==tpr && !vmmio.stage);
        npf(MMIO_WRITE,EF_APIC_VA+0x80,rip,TRUE,0);
        CHECK(took("mmio") && FIELD(UINT64,Rip)==rip+6 && vapic.tpr==0x20 && vmmio.stage==3 && !(FIELD(UINT64,Shadow)&1));
        npf(MMIO_READ,EF_APIC_VA+0x30,rip,TRUE,0);
        memcpy(vmcb+0xd1,stub[StiRead],6); *stock_cpu_gpr(vmcb,frame,1)=0;
        CHECK(took("mmio") && FIELD(UINT64,Rip)==rip+6 && *stock_cpu_gpr(vmcb,frame,1)==APIC_VERSION &&
              !(FIELD(UINT64,Shadow)&1)); }

      /* A fetch that is not from DRAM is never admitted, shadow or not:
       * the xAPIC page (a device, absent by design), the variable store
       * (policy never grants execute there) and an address nothing
       * decodes. The last two are the gate's own stops. */
      for (unsigned shadow=0;shadow<2;++shadow) {
          npf(FINAL|0x14,EF_APIC_VA,EF_APIC_VA,(BOOLEAN)shadow,0);   /* as the processor reports it: not present */
          CHECK(took("NESTED PAGE FAULT") && !look(EF_APIC_VA).rights.present);
          npf(EXEC_FAULT,EF_APIC_VA,EF_APIC_VA,(BOOLEAN)shadow,0);   /* reaches the execute owner: not DRAM */
          CHECK(took("NESTED PAGE FAULT") && vlazy.stage==2 && !look(EF_APIC_VA).rights.present);
          npf(EXEC_FAULT,0xffc00000ull,0xffc00000ull,(BOOLEAN)shadow,0);
          CHECK(took("NPF HOST DENIED") && !executable(0xffc00000ull));
          npf(FINAL|0x14,0x100000000ull,0x100000000ull,(BOOLEAN)shadow,0);
          CHECK(took("NPF HOST DENIED") && !look(0x100000000ull).rights.present);
          memset(&stock_npf_retry,0,sizeof stock_npf_retry);
      }
      CHECK(hash==table_hash() && stock_lazy_shadow_restarts==count);
    }

    /* ---- Only the first StockLazyShadowLogLimit restarts in a shadow get
     * a line; later ones are admitted all the same. ---- */
    { const UINT64 base=EF_G_BASE+0x110000;
      UINT8 *more=ram(base,(UINT64)(StockLazyShadowLogLimit+2)*EF_PAGE);
      const unsigned first=(unsigned)stock_lazy_shadow_restarts;
      CHECK(more && first==4); /* three cases of the guest and the pending vector above */
      for (unsigned n=first;n<StockLazyShadowLogLimit+2;++n) {
          const UINT64 page=base+(UINT64)n*EF_PAGE;
          npf(EXEC_FAULT,page,page-5,TRUE,0);
          CHECK(took("lazy exec") && admitted(page) && stock_lazy_shadow_restarts==n+1);
          if (n<StockLazyShadowLogLimit) CHECK(line_is(INTSHADOW,page,page-5,FINAL|0x11,n+1));
          else CHECK(!serial[0]);
      }
      /* outside a shadow nothing is counted or logged by this path */
      npf(EXEC_FAULT,base,base,FALSE,0);
      CHECK(took("lazy exec") && stock_lazy_shadow_restarts==StockLazyShadowLogLimit+2 && !strstr(serial,INTSHADOW)); }

    /* ---- A request the task priority masks, across a shadowed restart
     * (stock_event.h, "Task priority without CR8 exits"). The guest has
     * written CR8 = 4 without an exit, the timer vector 42h is in IRR, and
     * a fetch fault arrives in the shadow of an STI. The page is admitted
     * and the entry offers the vector as V_IRQ with its priority, under a
     * V_TPR that masks it. It is not accepted: IRR keeps it, ISR is empty
     * and PPR is the task priority, so nothing is armed inside the shadow
     * and no window is requested. The processor holds a virtual interrupt
     * back for the shadow as for V_TPR (§15.21.4). Once it reports the
     * vector taken, at an exit outside the shadow, it is accepted once. ---- */
    { const UINT64 page=EF_G_BASE+0x181000, rip=EF_G_BASE+0x180ffb;
      const UINT64 count=stock_lazy_shadow_restarts;
#if HV_DBG_EVENT
      const UINT64 taken=ev.taken;
#endif
      CHECK(fresh(page) && !vapic.isr[2] && !vapic.irr[2] && (vapic.svr&0x100));
      FIELD(UINT8,IntControl)=4;
      vapic.irr[2]|=4;
      npf(EXEC_FAULT,page,rip,TRUE,0);
      CHECK(!strcmp(exit_and_enter(),"lazy exec") && admitted(page) && stock_lazy_shadow_restarts==count+1);
      CHECK(FIELD(UINT64,Rip)==rip && (FIELD(UINT64,Shadow)&1) && !FIELD(UINT64,EventInj) && vapic.tpr==0x40);
      CHECK(ev.deferred && ev.offered==TimerVector && !ev.armed && !ev.window && !ev.queued);
      CHECK((FIELD(UINT32,IntControl)&0x011f01ffu)==0x01040104u && FIELD(UINT8,0x64)==TimerVector);
      CHECK(!(FIELD(UINT32,Intercepts)&(1u<<4)) && FIELD(UINT32,0)==STOCK_POLICY_VECTOR0);
      CHECK(vapic.irr[2]==4 && !vapic.isr[2] && stock_apic_ppr(&vapic)==0x40);
      HV_LOG_EVENT( CHECK(ev.taken==taken); );
      /* MOV CR8,0 after the shadow: taken; the handler's EOI store exits. */
      FIELD(UINT32,IntControl)&=~0x1ffu;
      CHECK(apic_store(0xb0,0) && !ev.deferred);
      HV_LOG_EVENT( CHECK(ev.took==TimerVector && ev.taken==taken+1); );
      CHECK(!vapic.isr[2] && !vapic.irr[2] && !vapic.tpr && !(FIELD(UINT32,IntControl)&(1u<<8))); }

#ifdef EVENT_FIXTURE_BLOB
    /* ---- The assembled guest ---- */
    CHECK(BLOB_BYTES<=EF_BLOB_MAX && BLOB[0]==0xfc && GATE_COUNT==3);
    /* After CLD the blob calls its touch pass (event_guest.asm, "Size"):
     * the last routine of its code, right before the stubs. This blob has
     * no touch point today, so the pass is the RET alone, and that is
     * enough only while one page holds all its code. A blob that grows
     * past that fails here and needs the walk of event_fixture_test.c. */
    { INT32 rel;
      CHECK(BLOB[1]==0xe8);
      memcpy(&rel,BLOB+2,4);
      const size_t pass=(size_t)(6+rel);
      CHECK(pass>6 && pass<EF_PAGE && BLOB[pass]==0xc3 && BLOB+pass+1==EfStiStubs); }
    CHECK(GATES[0].vector==TimerVector && GATES[1].vector==EF_GATE_DEFAULT && GATES[0].offset!=GATES[1].offset);
    CHECK(GATES[2].vector==1 && GATES[2].offset!=GATES[1].offset);
    CHECK(!memcmp(EfStiStubs,stub,sizeof stub) && EfStiStubs+sizeof stub<=EfStiEnd);
    CHECK(!memcmp(EfStiStoreSite-1,store_insn,sizeof store_insn));
    /* The timer handler ends with the EOI store and IRETQ (48 CF); the
     * blob stores to the xAPIC through one routine of the decoded form. */
    { const UINT8 *handler=EfStiStart+GATES[0].offset, *end=EfStiStart+GATES[1].offset;
      CHECK(handler<end && end[-2]==0x48 && end[-1]==0xcf);
      unsigned stores=0;
      for (const UINT8 *p=EfStiStart;p+4<=EfStiStubs;++p) if (!memcmp(p,apic_store_insn,3) && p[3]==0xc3) ++stores;
      CHECK(stores==1); }
    /* Each stub: STI or NOP at page offset FFAh, the crossing instruction
     * from FFBh over the boundary, RET last. Only the three STI stubs open
     * a shadow, and they close it with CLI right after the crossing MOV. */
    for (unsigned n=0;n<Stubs;++n) {
        const BOOLEAN sti=n==StiWrite || n==StiRead || n==StiIrq;
        CHECK(stub[n][8]==(sti?0xfb:0x90) && stub[n][StubBytes-1]==0xc3);
        if (n<=StiIrq) CHECK(stub[n][9]==0x48 && stub[n][10]==0xb8 && stub[n][19]==(sti?0xfa:0x90));
        else CHECK(!memcmp(stub[n]+9,stub[n==MmioWrite?StiWrite:StiRead],6) && stub[n][15]==0xb8);
    }
    /* STI-IRQ opens its shadow with nothing but NOPs before the STI. */
    CHECK(!memcmp(stub[StiIrq],stub[Plain],8));
#else
    CHECK(!memcmp(BLOB+STORE_SITE-1,store_insn,sizeof store_insn));
#endif
    CHECK(poison_kept());
    return 0;
}

#ifdef EVENT_FIXTURE_BLOB
static int write_image(const char *path)
{
    static _Alignas(4096) UINT8 block[EF_BLOCK_PAGES*EF_PAGE];
    const size_t bytes=event_fixture_pages(BLOB_BYTES)*EF_PAGE;
    EventFixtureCpu cpu;
    if (!event_fixture_build(block,BLOB,BLOB_BYTES,GATES,GATE_COUNT,EF_MODE_STI,&cpu)) return 1;
    const UINT64 state[17]={cpu.cr0,cpu.cr3,cpu.cr4,cpu.efer,cpu.rip,cpu.rsp,cpu.rflags,cpu.gdt_base,cpu.idt_base,
                            cpu.gdt_limit,cpu.idt_limit,cpu.rbx,cpu.rcx,cpu.rsi,cpu.rdi,cpu.tr_base,cpu.tr_limit};
    FILE *out=fopen(path,"wb");
    if (!out) return 1;
    const int ok=fwrite(state,sizeof state,1,out)==1 && fwrite(block,bytes,1,out)==1;
    return fclose(out) || !ok;
}
#endif

int main(int argc, char **argv)
{
#ifdef EVENT_FIXTURE_BLOB
    if (argc==3 && !strcmp(argv[1],"--image")) return write_image(argv[2]);
#else
    (void)argv;
#endif
    if (argc!=1) { fprintf(stderr,"unexpected argument\n"); return 2; }
    UINT8 *reserve=VirtualAlloc(NULL,(size_t)(Q35_LOW_DRAM_BYTES+Q35_LOW_DRAM_ALIGNMENT),MEM_RESERVE,PAGE_NOACCESS);
    if (!reserve) { fprintf(stderr,"cannot reserve the DRAM model\n"); return 2; }
    dram=(UINT8 *)(((UINTN)reserve+Q35_LOW_DRAM_ALIGNMENT-1)&~(UINTN)(Q35_LOW_DRAM_ALIGNMENT-1));
    if (run()) return 1;
#ifdef EVENT_FIXTURE_BLOB
    puts("stock lazy shadow: PASS (assembled guest; crossing fetch and store admitted in an interrupt shadow; pending vector held to the VINTR exit; MMIO retired within its exit; refusals kept)");
#else
    puts("stock lazy shadow: PASS (stand-in blob; crossing fetch and store admitted in an interrupt shadow; pending vector held to the VINTR exit; MMIO retired within its exit; refusals kept)");
#endif
    return 0;
}
