/* Host control for the event-delivery fixture of the stock board
 * (firmware/event_fixture.h, firmware/event_guest.asm). Windows host only:
 * like stock_npt_paths_test.c it reserves 2 GiB of address space for the
 * guest DRAM model and commits the pages it touches. No SVM, MSR or VM.
 *
 * What it shows, with the firmware's own functions on authored exits:
 *  - event_fixture_build refuses bad input without writing, and the image
 *    it writes (tables, GDT, IDT, blob, trap pages) is what the entry
 *    contract in event_guest.asm states;
 *  - event_fixture_cold leaves a VMCB that the board's per-entry control
 *    check and its long-mode profiles accept;
 *  - the nested page table policy handles the fixture's faults as the
 *    fixture assumes: a fetched page loses write, the write during a
 *    delivery is repaired by the lazy write owner and by no earlier owner,
 *    also with EXITINTINFO valid;
 *  - the TSS, the IST 1 gate of #PF and TR, and that the address the guest
 *    faults on is one its tables do not map;
 *  - INT3 and #PF as events the board does not intercept: an interrupted
 *    INT3 re-executes, an interrupted #PF is injected again with its error
 *    code and with CR2 left as the processor wrote it;
 *  - the event layer's answer to each of the six interrupted deliveries,
 *    and that the board leaves INT1 to the processor and answers the
 *    guest's DR6 reads;
 *  - an interrupted INT1 through stock_event_int1_exit: the two code bytes
 *    are read through the guest's own tables, the decision and its serial
 *    line for both saved-RIP readings and for every pair that must not
 *    drop the event, unreadable bytes included;
 *  - the single-step trap as an intercepted #DB that is injected once, and
 *    why the fixture cannot interrupt that delivery (the write owner
 *    refuses a fault taken with RFLAGS.TF set);
 *  - the task priority cases: no entry intercepts CR8 except the one that
 *    follows a store of a sub-class to the xAPIC TPR, whose CR8 write is
 *    emulated and clears it; the xAPIC loads of the blob return what an
 *    unintercepted MOV CR8 left in V_TPR; a vector the priority masks is
 *    offered and stays requested, and once the processor has taken it the
 *    event layer accepts it once, with its serial line, before the
 *    handler's EOI is emulated, also when that delivery was interrupted
 *    and has to be injected again;
 *  - the board accepts the fixture's xAPIC stores and loads, COM1 bytes
 *    and its APIC_BASE writes (same value retires, cleared enable bit
 *    stops), refuses its bad FS.base and PAT values with #GP(0) and keeps
 *    bits 31:0 of its SFMASK value and of its DR6 and DR7 writes from
 *    compatibility mode;
 *  - the board's answers to the register accesses of part 12, refused and
 *    legal; with /DHV_FAULT_REG=1 the two wrong ones of the image `wrongfault`.
 * No guest instruction runs: what a processor or an outer hypervisor
 * reports for these deliveries is exactly what the fixture image is for.
 *
 * The VMCB is not a page of the control arena: the fixture hook, the owners
 * and the per-entry gate must reach the arena through its own base, and the
 * arena's first page, poisoned, must stay as it was.
 *
 * The owner order of a nested page fault is copied from stock_page_exit
 * (firmware/stock_uefi.h), which needs the EFI build; see page_exit().
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\event_fixture_test.c
 * Add /DHV_BUILD_DEBUG=0 to check the same decisions and stops without diagnostics.
 * With the assembled guest as data (object from build.cmd l1-stock-uefi
 * debug event-fixture), which also checks the real blob and gate table:
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /DEVENT_FIXTURE_BLOB lab\tests\event_fixture_test.c
 *    /link build\stock-uefi-debug-event-fixture\event_guest.obj
 * That build also takes `--image FILE`: instead of testing, it writes the
 * start state and the memory image event_fixture_build produces for the
 * assembled guest (17 little-endian quadwords in EventFixtureCpu order, then
 * the pages of the image) for lab/tests/event_fixture_replay.py.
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
#define HV_EVENT_FIXTURE 1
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
#include "../../firmware/event_fixture.h"
#include "../../firmware/stock_event_int1.h"
static StockPortLast vport; /* the one vCPU's port last-call record (StockVcpu.port) */
static unsigned stock_inject_vec=0xffffffffu; /* the one vCPU's dropped exception intercept (StockVcpu.inject_vec) */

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

#ifdef EVENT_FIXTURE_BLOB
extern const UINT8 EfApicStore[], EfSoftSite[], EfBpSite[], EfUdSite[], EfHltSite[];
extern const UINT8 EfIcebpSite[], EfIcebpNpfSite[], EfStepSite[];
extern const UINT8 EfApicLoad[], EfTprSite[], EfTprNpfSite[];
extern const UINT32 EfBlobMax, EfCodeBytes, EfTssBack;
#define APIC_STORE_AT ((size_t)(EfApicStore-EfStart))
#define TPR_NPF_AT ((size_t)(EfTprNpfSite-EfStart))
extern const UINT8 EfPfSite[], EfPfNpfSite[], EfBpPfSite[];
extern const UINT8 EfRsmSite[], EfRdpruSite[], EfMonitorxSite[], EfMwaitxSite[], EfCpuidSite[];
extern const UINT8 EfStepCpuidSite[], EfStepRdtscSite[], EfSsCpuidSite[], EfStepInSite[];
extern const UINT8 EfMsrAddrSite[], EfMsrPatSite[], EfDrCompatSite[];
extern const UINT8 EfRfGpSite[], EfRfMsrSite[], EfRfInSite[], EfRfPfSite[];
extern const UINT8 EfEferSvmeSite[], EfCr4SmepSite[], EfCr4PaeSite[], EfApicExtdSite[], EfRdpmcBadSite[];
extern const UINT8 EfUserTscSite[], EfUserPmcSite[], EfInvlpgbSite[], EfInvpcidSite[], EfTlbsyncSite[];
#define BLOB EfStart
#define BLOB_BYTES ((size_t)(EfEnd-EfStart))
#define GATES EfGates
#define GATE_COUNT ((size_t)(EfGatesEnd-EfGates))
#define SOFT_AT ((size_t)(EfSoftSite-EfStart))
#define BP_AT ((size_t)(EfBpSite-EfStart))
#define UD_AT ((size_t)(EfUdSite-EfStart))
#define HLT_AT ((size_t)(EfHltSite-EfStart))
#define ICEBP_NPF_AT ((size_t)(EfIcebpNpfSite-EfStart))
#define STEP_AT ((size_t)(EfStepSite-EfStart))
#define PF_NPF_AT ((size_t)(EfPfNpfSite-EfStart))
#else
/* Stand-in with the shape the builder needs: a first byte, five handler
 * offsets, the instruction sites. Its bytes never execute. */
static const UINT8 stand_in[112]={0xfc,[32]=0xcd,0x41,[40]=0xcc,[48]=0x0f,0x0b,[55]=0xfb,0xf4,0xfa,[60]=0xf1,[62]=0x90,
                                  [96]=0xc6,0x00,0x00};
static const EventFixtureGate stand_gates[]={{1,76},{3,64},{6,72},{14|EF_GATE_IST1,104},{0x41,64},{0x42,80},
                                             {EF_GATE_DEFAULT,88}};
#define BLOB stand_in
#define BLOB_BYTES sizeof(stand_in)
#define GATES stand_gates
#define GATE_COUNT (sizeof(stand_gates)/sizeof(stand_gates[0]))
#define SOFT_AT 32u
#define BP_AT 40u
#define UD_AT 48u
#define HLT_AT 56u
#define ICEBP_NPF_AT 60u
#define STEP_AT 62u
#define APIC_STORE_AT 8u
#define TPR_NPF_AT 66u
#define PF_NPF_AT 96u
#endif
/* The one xAPIC store of the blob: mov dword ptr [rbx+rdx], eax. */
static const UINT8 apic_store_insn[3]={0x89,0x04,0x13};
/* Its one xAPIC load: mov eax, dword ptr [rbx+rdx]. */
static const UINT8 apic_load_insn[3]={0x8b,0x04,0x13};

enum { Nrips=1u<<3, DecodeAssists=1u<<7, Vector5=0x15 };
#define FINAL (1ull<<32)
#define EXEC_FAULT (FINAL|0x15)   /* P, US, ID */
#define WRITE_FAULT (FINAL|0x7)   /* P, RW, US */
#define MMIO_WRITE (FINAL|0x6)    /* not present, RW, US */
#define MMIO_READ (FINAL|0x4)     /* not present, US */
#define CODE (EF_G_BASE+(UINT64)EF_P_CODE*EF_PAGE)
#define TRAP(n) (EF_G_BASE+(UINT64)(EF_P_TRAP+(n))*EF_PAGE)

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
static UINT8 sent[16];
static unsigned sent_count;

static uint64_t board_clock(void *context) { (void)context; return now_ns; }
static void board_tx(uint8_t byte) { if (sent_count<sizeof sent) sent[sent_count++]=byte; }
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

/* The cold board as run_standalone_l2 has it before the fixture hook: cold
 * nested table, intercept policy and maps, and the reset values the
 * profiles read (w01_reset_state; fixed_vmcb_defaults itself reads an MSR). */
static int cold(void)
{
    static const StockPeiPorts fresh=STOCK_PEI_COLD(&stock_ram);
    static const StockXapic fresh_apic=STOCK_XAPIC_COLD; vapic=fresh_apic;
    memset(arena,0,sizeof arena); serial[0]=0;
    memset(w01_page(ctl,Vmcb),Poison,W01Page);
    memset(vcpu_vmcb,0,sizeof vcpu_vmcb);
    stock_dxe_registry_count=0; stock_dxe_deferred_count=0;
    memset(&stock_npf_retry,0,sizeof stock_npf_retry); stock_npf_resumes=0;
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
    now_ns=0; sent_count=0;
    stock_event_init(&ev,Nrips|DecodeAssists);
    return 0;
}

/* A fresh #VMEXIT of the fixture guest: only the exit fields change, the
 * CPU state stays what event_fixture_cold or an earlier step left. */
static void exited(UINT64 code, UINT64 info1, UINT64 info2, UINT64 rip, UINT64 next, UINT64 exitintinfo)
{
    FIELD(UINT64,ExitCode)=code; FIELD(UINT64,Info1)=info1; FIELD(UINT64,Info2)=info2;
    FIELD(UINT64,Rip)=rip; FIELD(UINT64,NextRip)=next; FIELD(UINT64,0x88)=exitintinfo;
    FIELD(UINT8,TlbControl)=0; serial[0]=0;
    /* the run loop restores the exception policy after an injecting entry */
    if (stock_inject_vec<32u) { FIELD(UINT32,Exceptions)=STOCK_POLICY_VECTOR2; stock_inject_vec=0xffffffffu; }
}

/* The owners stock_page_exit consults for a nested page fault, in its
 * order, returning the name of the one that took it. Left out: the legacy
 * hole and PEIFV branches (address-gated, not fixture addresses) and the
 * two write owners after the lazy one (flash no-op, pinned PEI stores). */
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

static BOOLEAN identity(UINT64 va, BOOLEAN store)
{
    StockDataWalk w;
    return stock_data_walk(vmcb,ctl,va,store,&w) && w.gpa==va;
}
static UINT64 gate_target(const UINT8 *idt, unsigned vector)
{
    UINT64 lo, hi;
    memcpy(&lo,idt+16*vector,8); memcpy(&hi,idt+16*vector+8,8);
    return (lo&0xffff)|((lo>>48)<<16)|(hi<<32);
}
/* One store of the blob to an xAPIC register, as a nested page fault with
 * decode assist bytes (VMCB 0D0h count, 0D1h bytes). */
static int apic_store(UINT32 reg, UINT32 value)
{
    const UINT64 rip=CODE+8;
    exited(0x400,MMIO_WRITE,EF_APIC_VA+reg,rip,0,0);
    FIELD(UINT8,0xd0)=sizeof apic_store_insn; memcpy(vmcb+0xd1,apic_store_insn,sizeof apic_store_insn);
    *stock_cpu_gpr(vmcb,frame,3)=EF_APIC_VA; *stock_cpu_gpr(vmcb,frame,2)=reg; FIELD(UINT64,Rax)=value;
    return took("mmio") && FIELD(UINT64,Rip)==rip+sizeof apic_store_insn;
}
/* One load of the blob from an xAPIC register. Returns what the board left
 * in RAX, which starts as all ones, or all ones when it refused. */
static UINT64 apic_load(UINT32 reg)
{
    const UINT64 rip=CODE+12;
    exited(0x400,MMIO_READ,EF_APIC_VA+reg,rip,0,0);
    FIELD(UINT8,0xd0)=sizeof apic_load_insn; memcpy(vmcb+0xd1,apic_load_insn,sizeof apic_load_insn);
    *stock_cpu_gpr(vmcb,frame,3)=EF_APIC_VA; *stock_cpu_gpr(vmcb,frame,2)=reg; FIELD(UINT64,Rax)=~0ull;
    return took("mmio") && FIELD(UINT64,Rip)==rip+sizeof apic_load_insn ? FIELD(UINT64,Rax) : ~0ull;
}
/* Execute the RET of trap page n: the page must lose write and gain
 * execute, as the blob's ef_arm relies on. */
static int arm(unsigned n)
{
    CHECK(writable(TRAP(n)) && !executable(TRAP(n)));
    exited(0x400,EXEC_FAULT,TRAP(n),TRAP(n),0,0);
    CHECK(took("lazy exec") && !writable(TRAP(n)) && executable(TRAP(n)));
    CHECK((strstr(serial,"HV:SHADOW:F=")!=NULL)==HV_DBG_NPT);
    return 0;
}
/* The first push of a delivery on trap page n faults; `info` is what
 * EXITINTINFO reports. Returns the owner that repaired it. */
static int int1_verdict; /* what stock_event_int1_exit decided at the last push_fault or int1_at */
static const char *push_fault(unsigned n, UINT64 rip, UINT64 info)
{
    exited(0x400,WRITE_FAULT,TRAP(n)+EF_PAGE-8,rip,0,info);
    if (stock_event_exited(&ev,vmcb,&vapic)) return "EVENT STOP";
    int1_verdict=stock_event_int1_exit(&ev,vmcb,ctl); /* as the run loop does, before the page owners */
    return page_exit();
}
static int enter_ok(void)
{
    return !stock_event_enter(&ev,vmcb,&vapic) && stock_cpu_controls_ready(vmcb,ctl,Vector5,&ev,stock_inject_vec);
}
/* An exit of the fixture guest that interrupted no delivery, as far as the
 * event layer is concerned. */
static int left(void)
{
    exited(0x400,0,0,CODE,0,0);
    return !stock_event_exited(&ev,vmcb,&vapic);
}
/* V_TPR, V_IRQ, V_INTR_PRIO, V_IGN_TPR and V_INTR_MASKING of VMCB 060h. */
static UINT32 vintr(void) { return FIELD(UINT32,IntControl)&0x011f01ffu; }

/* An INT1 whose delivery was interrupted with `rip` saved, from a clean
 * entry that intercepts #DB: whatever an earlier step queued is delivered
 * first. Leaves the decision's serial line, if any, alone in `serial`. */
static int int1_at(UINT64 rip)
{
    if (!enter_ok()) return -1;
    exited(0x400,0,0,CODE,0,0);
    if (stock_event_exited(&ev,vmcb,&vapic) || ev.queued || !enter_ok() || !ev.db_intercept) return -1;
    exited(0x400,WRITE_FAULT,TRAP(5)+EF_PAGE-8,rip,0,0x80000301u);
    if (stock_event_exited(&ev,vmcb,&vapic)) return -1;
    return int1_verdict=stock_event_int1_exit(&ev,vmcb,ctl);
}
static int int1_line(const char *word, UINT64 rip, unsigned before, unsigned at)
{
    char want[128];
    snprintf(want,sizeof want,"HV:EVT:INT1:%s:RIP=%016llX:PREV=%016llX:AT=%016llX\r\n",word,
             (unsigned long long)rip,(unsigned long long)before,(unsigned long long)at);
    return HV_DBG_EVENT ? !strcmp(serial,want) : !serial[0];
}

static int builder_refusals(void)
{
    static _Alignas(4096) UINT8 block[(EF_P_CODE+3)*EF_PAGE];
    static const UINT8 code[8]={0xfc,0x90,0x90,0x90,0x90,0x90,0x90,0xf4};
    static UINT8 large[EF_PAGE+1];
    const EventFixtureGate good[2]={{6,4},{EF_GATE_DEFAULT,7}};
    EventFixtureCpu cpu, untouched;
    memset(&cpu,0x5a,sizeof cpu); untouched=cpu;
    memset(block,0xa5,sizeof block); memset(large,0x11,sizeof large);
    /* The image has the fixed pages and the pages the blob's size needs,
     * up to the end of the 2 MiB block. */
    CHECK(event_fixture_pages(1)==EF_P_CODE+1 && event_fixture_pages(EF_PAGE)==EF_P_CODE+1);
    CHECK(event_fixture_pages(EF_PAGE+1)==EF_P_CODE+2 && event_fixture_pages(EF_BLOB_MAX)==EF_BLOCK_PAGES);
    CHECK(!event_fixture_pages(0) && !event_fixture_pages(EF_BLOB_MAX+1) && !event_fixture_pages(~(size_t)0));
#define REFUSED(call) do { CHECK(!(call)); CHECK(!memcmp(&cpu,&untouched,sizeof cpu)); \
        for (size_t i=0;i<sizeof block;++i) CHECK(block[i]==0xa5); } while (0)
    REFUSED(event_fixture_build(NULL,code,8,good,2,EF_MODE_RUN,&cpu));
    REFUSED(event_fixture_build(block+8,code,8,good,2,EF_MODE_RUN,&cpu));       /* not page aligned */
    REFUSED(event_fixture_build(block,NULL,8,good,2,EF_MODE_RUN,&cpu));
    REFUSED(event_fixture_build(block,code,0,good,2,EF_MODE_RUN,&cpu));
    REFUSED(event_fixture_build(block,large,EF_BLOB_MAX+1,good,2,EF_MODE_RUN,&cpu)); /* more than the block has left */
    REFUSED(event_fixture_build(block,code,8,NULL,2,EF_MODE_RUN,&cpu));
    REFUSED(event_fixture_build(block,code,8,good,0,EF_MODE_RUN,&cpu));
    REFUSED(event_fixture_build(block,code,8,good,2,0,&cpu));                   /* unknown mode */
    REFUSED(event_fixture_build(block,code,8,good,2,4,&cpu));
    REFUSED(event_fixture_build(block,code,8,good,2,EF_MODE_RUN,NULL));
    { const EventFixtureGate g[2]={{6,8},{EF_GATE_DEFAULT,7}};                  /* handler outside the blob */
      REFUSED(event_fixture_build(block,code,8,g,2,EF_MODE_RUN,&cpu)); }
    { const EventFixtureGate g[1]={{6,4}};                                      /* no gate for other vectors */
      REFUSED(event_fixture_build(block,code,8,g,1,EF_MODE_RUN,&cpu)); }
    { const EventFixtureGate g[3]={{6,4},{EF_GATE_DEFAULT,7},{EF_GATE_DEFAULT,5}};
      REFUSED(event_fixture_build(block,code,8,g,3,EF_MODE_RUN,&cpu)); }
    { const EventFixtureGate g[3]={{6,4},{6,5},{EF_GATE_DEFAULT,7}};            /* one vector twice */
      REFUSED(event_fixture_build(block,code,8,g,3,EF_MODE_RUN,&cpu)); }
    { const EventFixtureGate g[2]={{0x10006,4},{EF_GATE_DEFAULT,7}};          /* not a vector */
      REFUSED(event_fixture_build(block,code,8,g,2,EF_MODE_RUN,&cpu)); }
    { const EventFixtureGate g[2]={{0x200|6,4},{EF_GATE_DEFAULT,7}};            /* an IST the TSS does not have */
      REFUSED(event_fixture_build(block,code,8,g,2,EF_MODE_RUN,&cpu)); }
    { const EventFixtureGate g[3]={{6,4},{6|EF_GATE_IST1,5},{EF_GATE_DEFAULT,7}}; /* one vector twice, by IST */
      REFUSED(event_fixture_build(block,code,8,g,3,EF_MODE_RUN,&cpu)); }
#undef REFUSED
    /* A named gate for vector 255 is not taken for the default gate, whose
     * marker has the same low byte. */
    { const EventFixtureGate g[2]={{255,4},{EF_GATE_DEFAULT,7}};
      CHECK(event_fixture_build(block,code,8,g,2,EF_MODE_RUN,&cpu));
      CHECK(gate_target(block+EF_P_IDT*EF_PAGE,255)==cpu.rip+4 && gate_target(block+EF_P_IDT*EF_PAGE,254)==cpu.rip+7); }
    /* Accepted: a blob one byte longer than a page gets two. Every page of
     * the image is rewritten (the stack page ends empty, the blob's second
     * page is zero after its one byte) and nothing past them is touched. */
    CHECK(event_fixture_build(block,large,sizeof large,good,2,EF_MODE_NEGATIVE,&cpu) && cpu.rcx==EF_MODE_NEGATIVE);
    CHECK(cpu.rip==EF_G_BASE+(UINT64)EF_P_CODE*EF_PAGE);
    for (size_t i=0;i<EF_PAGE;++i) CHECK(!block[EF_P_STACK*EF_PAGE+i]);
    for (size_t i=0;i<sizeof large;++i) CHECK(block[EF_P_CODE*EF_PAGE+i]==0x11);
    for (size_t i=sizeof large;i<2*EF_PAGE;++i) CHECK(!block[EF_P_CODE*EF_PAGE+i]);
    for (size_t i=(EF_P_CODE+2)*EF_PAGE;i<sizeof block;++i) CHECK(block[i]==0xa5);
    return 0;
}

static int run(void)
{
    const unsigned pages=(unsigned)event_fixture_pages(BLOB_BYTES);
    UINT8 *image=ram(EF_G_BASE,(UINT64)pages*EF_PAGE);
    static UINT8 before[EFI_PAGE_SIZE];
    StockExitResult r;
    CHECK(pages && image && !cold());

    /* A blob larger than the block has room for is a named stop and leaves
     * the reset state alone; nothing of it is read. */
    memcpy(before,vmcb,sizeof before); serial[0]=0;
    { const char *stop=event_fixture_cold(vmcb,ctl,BLOB,EF_BLOB_MAX+1,GATES,GATE_COUNT,EF_MODE_RUN);
      CHECK(stop && !strcmp(stop,"EVENT FIXTURE LAYOUT") && !memcmp(before,vmcb,sizeof before) && !serial[0]); }

    CHECK(!event_fixture_cold(vmcb,ctl,BLOB,BLOB_BYTES,GATES,GATE_COUNT,EF_MODE_RUN));
#if HV_DBG_EVENT
    { char want[160];
      snprintf(want,sizeof want,"HV:EVT:FIXTURE:MODE=0000000000000001:RIP=%016llX:BYTES=%016llX:TRAP=%016llX\r\n",
               (unsigned long long)CODE,(unsigned long long)BLOB_BYTES,(unsigned long long)TRAP(0));
      CHECK(!strcmp(serial,want)); }
#else
    CHECK(!serial[0]);
#endif
    CHECK(stock_npt_owned(vmcb,ctl,TRUE)); /* the nested table is still the audited cold one */

    /* ---- Image and start state ---- */
    CHECK(FIELD(UINT64,Rip)==CODE && !memcmp(image+EF_P_CODE*EF_PAGE,BLOB,BLOB_BYTES));
    CHECK(FIELD(UINT64,Rsp)==EF_G_BASE+(UINT64)(EF_P_STACK+1)*EF_PAGE && FIELD(UINT64,Flags)==2);
    CHECK(*stock_cpu_gpr(vmcb,frame,3)==EF_APIC_VA && *stock_cpu_gpr(vmcb,frame,1)==EF_MODE_RUN);
    CHECK(*stock_cpu_gpr(vmcb,frame,6)==TRAP(0) && *stock_cpu_gpr(vmcb,frame,7)==EF_TRAP_PAGES);
    for (unsigned n=0;n<EF_TRAP_PAGES;++n) {
        CHECK(image[(EF_P_TRAP+n)*EF_PAGE]==0xc3);
        for (unsigned i=1;i<EF_PAGE;++i) CHECK(!image[(EF_P_TRAP+n)*EF_PAGE+i]);
    }
    /* The TSS page follows the last trap page and precedes the blob, which
     * is where the blob looks for it: the page before its own. IST 1 is the
     * end of that page, the I/O bitmap base is the limit, the rest is zero.
     * TR is a busy 64-bit TSS with that base and limit. */
    { _Static_assert(EF_P_CODE-EF_P_TSS==1 && EF_P_TSS==EF_P_TRAP+EF_TRAP_PAGES,"TSS page position the blob relies on");
      const UINT8 *tss=image+EF_P_TSS*EF_PAGE;
      UINT64 ist1; memcpy(&ist1,tss+EF_TSS_IST1,8);
      CHECK(ist1==TRAP(EF_TRAP_PAGES)+EF_PAGE && tss[0x66]==EF_TSS_BYTES && !tss[0x67]);
      for (unsigned i=0;i<EF_PAGE;++i) CHECK(!tss[i] || (i>=EF_TSS_IST1 && i<EF_TSS_IST1+8) || i==0x66);
      CHECK(FIELD(UINT16,0x492)==0x8b && FIELD(UINT32,0x494)==EF_TSS_BYTES-1 && FIELD(UINT64,0x498)==TRAP(EF_TRAP_PAGES)); }
    for (unsigned i=0;i<EF_PAGE;++i) CHECK(!image[EF_P_STACK*EF_PAGE+i]);
    /* Flat 64-bit CPL 0 code and data; the profiles every exit owner asks for. */
    CHECK(FIELD(UINT16,Cs)==EF_SEL_CODE && FIELD(UINT16,Ss)==EF_SEL_DATA && !FIELD(UINT64,Cs+8) && !FIELD(UINT8,0x4cb));
    CHECK(stock_plain_long_mode(vmcb) && stock_restart_long_mode(vmcb) && stock_lazy_long_profile(vmcb));
    CHECK((FIELD(UINT64,GuestEfer)&SVME) && enter_ok());
    /* GDT: null, 64-bit code, flat data. IDT: 256 present 64-bit interrupt
     * gates, DPL 0, on the code selector; listed vectors reach their
     * handler, every other vector the default one; IST 1 exactly where the
     * table asks for it, which is vector 14, and IST 0 elsewhere. */
    { const UINT8 *gdt=image+EF_P_GDT*EF_PAGE, *idt=image+EF_P_IDT*EF_PAGE;
      UINT64 d[3]; memcpy(d,gdt,sizeof d);
      CHECK(FIELD(UINT64,0x468)==EF_G_BASE+(UINT64)EF_P_GDT*EF_PAGE && FIELD(UINT32,0x464)==23);
      CHECK(!d[0] && d[1]==0x00209b0000000000ull && d[2]==0x00cf93000000ffffull);
      CHECK(FIELD(UINT64,0x488)==EF_G_BASE+(UINT64)EF_P_IDT*EF_PAGE && FIELD(UINT32,0x484)==4095);
      UINT64 fallback=0;
      for (size_t i=0;i<GATE_COUNT;++i) if (GATES[i].vector==EF_GATE_DEFAULT) fallback=CODE+GATES[i].offset;
      CHECK(fallback);
      for (unsigned v=0;v<256;++v) {
          UINT64 want=fallback;
          unsigned ist=0;
          for (size_t i=0;i<GATE_COUNT;++i) if (GATES[i].vector!=EF_GATE_DEFAULT && (GATES[i].vector&0xff)==v) {
              want=CODE+GATES[i].offset; ist=(GATES[i].vector&EF_GATE_IST1) ? 1 : 0;
          }
          CHECK(gate_target(idt,v)==want);
          CHECK(idt[16*v+2]==EF_SEL_CODE && !idt[16*v+3] && idt[16*v+4]==ist && idt[16*v+5]==0x8e);
          CHECK(ist==(v==14 ? 1u : 0u));
          for (unsigned i=12;i<16;++i) CHECK(!idt[16*v+i]);
      }
      CHECK(gate_target(idt,14)!=fallback);
      CHECK(gate_target(idt,3)!=fallback && gate_target(idt,6)!=fallback && gate_target(idt,3)!=gate_target(idt,6)); }
    /* The guest's own tables, read as the board reads them: the fixture's
     * block and the xAPIC page, identity; nothing else. */
    CHECK(identity(CODE,FALSE) && identity(FIELD(UINT64,Rsp)-8,TRUE) && identity(FIELD(UINT64,0x488),FALSE));
    CHECK(identity(FIELD(UINT64,0x468),FALSE) && identity(TRAP(EF_TRAP_PAGES-1)+EF_PAGE-8,TRUE));
    CHECK(identity(EF_APIC_VA+0xb0,TRUE) && identity(EF_G_BASE+0x1ffff8,TRUE));
    CHECK(!identity(EF_G_BASE-8,FALSE) && !identity(EF_G_BASE+0x200000,FALSE) && !identity(0x1000,FALSE));
    /* The TSS page is the guest's to write. The address the blob faults on
     * is the 2 MiB boundary above its code, and the guest maps none of the
     * 2 MiB from there: a store or a push there is a guest #PF. */
    CHECK(identity(TRAP(EF_TRAP_PAGES)+EF_TSS_IST1,TRUE));
    CHECK(EF_UNMAPPED_VA==((CODE&~0x1fffffull)+0x200000));
    for (UINT64 va=EF_UNMAPPED_VA;va<EF_UNMAPPED_VA+0x200000;va+=EF_PAGE) CHECK(!identity(va,FALSE) && !identity(va,TRUE));
    CHECK(!identity(EF_APIC_VA-8,FALSE) && !identity(0xfffffff0ull,FALSE));

    /* ---- Nested page table policy on the fixture's faults ---- */
    /* Cold: all of it writable, none executable. The first fetch splits the
     * block; only the code page becomes read+execute. */
    for (unsigned p=0;p<pages;++p) CHECK(writable(EF_G_BASE+(UINT64)p*EF_PAGE) && !executable(EF_G_BASE+(UINT64)p*EF_PAGE));
    exited(0x400,EXEC_FAULT,CODE,CODE,0,0);
    CHECK(took("lazy exec") && !writable(CODE) && executable(CODE));
    for (unsigned p=0;p<pages;++p) if (p!=EF_P_CODE)
        CHECK(writable(EF_G_BASE+(UINT64)p*EF_PAGE) && !executable(EF_G_BASE+(UINT64)p*EF_PAGE));
    CHECK(identity(FIELD(UINT64,Rsp)-8,TRUE) && identity(EF_APIC_VA+0xb0,TRUE)); /* tables still readable by the board */

    /* SOFT: INT n is not intercepted. The push faults with EXITINTINFO
     * type 4; nothing is queued and the instruction re-executes. */
    CHECK(!arm(0) && enter_ok());
    CHECK(!strcmp(push_fault(0,CODE+SOFT_AT,0x80000400u|BLOB[SOFT_AT+1]),"lazy write"));
    CHECK(writable(TRAP(0)) && !ev.queued);
    HV_LOG_EVENT( CHECK(ev.reexecuted==1 && !ev.reinjected); );
    CHECK(enter_ok() && !FIELD(UINT64,0xa8) && FIELD(UINT64,Rip)==CODE+SOFT_AT);
    /* Without the RET first there is no fault to take: the page is writable. */
    CHECK(writable(TRAP(1)));

    /* BP: #BP is not intercepted, so the INT3 is delivered by the processor
     * like INT n. The push faults with EXITINTINFO type 3 vector 3 and the
     * rIP of the INT3 (as observed, journal/trials/233.md; the manual has
     * no sentence for it); nothing is queued and the instruction
     * re-executes. */
    CHECK(!(FIELD(UINT32,Exceptions)&((1u<<3)|(1u<<4)|(1u<<14))) && BLOB[BP_AT]==0xcc && !arm(1) && enter_ok());
    CHECK(!strcmp(push_fault(1,CODE+BP_AT,0x80000303u),"lazy write") && int1_verdict==StockInt1None);
    CHECK(writable(TRAP(1)) && !ev.queued);
    HV_LOG_EVENT( CHECK(ev.reexecuted==2 && !ev.reinjected); );
    CHECK(enter_ok() && !FIELD(UINT64,0xa8) && FIELD(UINT64,Rip)==CODE+BP_AT);

    /* UD: #UD is intercepted and injected at the UD2 itself. */
    CHECK(!arm(2));
    exited(0x46,0,0,CODE+UD_AT,0,0);
    CHECK(!stock_event_exited(&ev,vmcb,&vapic));
    r=stock_exit_exception(vmcb);
    CHECK(r.outcome==StockOutcomeInject && !stock_exit_complete(vmcb,Nrips,r,&ev,&vapic,&stock_inject_vec));
    CHECK(enter_ok() && FIELD(UINT64,0xa8)==0x80000306u);
    CHECK(!strcmp(push_fault(2,CODE+UD_AT,0x80000306u),"lazy write"));
    CHECK(ev.queued==0x80000306u);
    HV_LOG_EVENT( CHECK(ev.reinjected==1); );
    CHECK(enter_ok() && FIELD(UINT64,0xa8)==0x80000306u && FIELD(UINT64,Rip)==CODE+UD_AT);

    /* TIMER: the blob's four xAPIC stores, then the one-shot expires while
     * the guest is halted with IF = 1. */
    exited(0x400,0,0,CODE,0,0);
    CHECK(!stock_event_exited(&ev,vmcb,&vapic));
    CHECK(apic_store(0xf0,0x1ff) && vapic.svr==0x1ff);
    CHECK(apic_store(0x3e0,0xb) && stock_apic_shift(&vapic)==0);
    CHECK(apic_store(0x320,0x42) && apic_store(0x380,2000000));
    CHECK(stock_apic_deadline(&vapic)==2000000 && !stock_apic_pending(&vapic));
    CHECK(!arm(3));
    now_ns=1999999; CHECK(stock_apic_advance(&vapic,now_ns) && !stock_apic_pending(&vapic));
    now_ns=2000000; CHECK(stock_apic_advance(&vapic,now_ns) && stock_apic_pending(&vapic)==0x42);
    /* HLT retired, RIP at the CLI: accepted and armed as V_IRQ. */
    exited(0x78,0,0,CODE+HLT_AT+1,0,0); FIELD(UINT64,Flags)=0x202;
    CHECK(!stock_event_exited(&ev,vmcb,&vapic) && enter_ok());
    CHECK((FIELD(UINT32,IntControl)&(1u<<8)) && FIELD(UINT8,0x64)==0x42 && !FIELD(UINT64,0xa8));
    CHECK((vapic.isr[2]>>2)&1);
    /* Taken as a virtual interrupt: V_IRQ is cleared before the IDT is
     * accessed (APM Vol. 2 §15.21.4), then the push faults, type 0. */
    FIELD(UINT32,IntControl)&=~(1u<<8);
    CHECK(!strcmp(push_fault(3,CODE+HLT_AT+1,0x80000042u),"lazy write"));
    CHECK(ev.queued==0x80000042u);
    HV_LOG_EVENT( CHECK(ev.reinjected==2 && ev.reexecuted==2); );
    CHECK(enter_ok() && FIELD(UINT64,0xa8)==0x80000042u && !(FIELD(UINT32,IntControl)&(1u<<8)));

    /* ICEBP: the cold VMCB does not request the INT1 intercept (010h bit 8),
     * so the processor delivers its #DB (APM Vol. 2 §15.9 Table 15-7). A
     * trap page whose RET was not executed is still writable: the first
     * INT1 has no fault to take there. The blob's MOV RAX,DR6 before the
     * INT1 and in its handler exits (20h + 6, EXITINFO1 = register number)
     * and is answered from the VMCB. */
    exited(0x400,0,0,CODE,0,0); FIELD(UINT64,Flags)=2;
    CHECK(!stock_event_exited(&ev,vmcb,&vapic));
    CHECK(!(FIELD(UINT32,SvmIntercepts)&(1u<<8)) && (FIELD(UINT32,0x004)&(1u<<6))); /* INT1 not requested; DR6 read is */
    CHECK(writable(TRAP(4)) && !executable(TRAP(4)));
    exited(0x26,0,0,CODE+ICEBP_NPF_AT,CODE+ICEBP_NPF_AT+3,0); FIELD(UINT64,Rax)=0x5a5a;
    r=stock_exit_dr(vmcb,frame);
    CHECK(r.outcome==StockOutcomeAdvance && FIELD(UINT64,Rax)==0xffff0ff0u && FIELD(UINT64,Dr6)==0xffff0ff0u);
    /* ICEBP-NPF: the push of the processor's own delivery faults. INT1 is
     * an exception for EXITINTINFO (§15.7.2): type 3 vector 1, no error
     * code. With the saved RIP at the INT1, as a nested implementation
     * reported it, the instruction has not retired: nothing is queued and
     * it executes again on the repaired page. */
    CHECK(BLOB[ICEBP_NPF_AT]==0xf1 && BLOB[ICEBP_NPF_AT-1]!=0xf1 && !arm(5));
    CHECK(enter_ok() && ev.db_intercept==1);
    CHECK(!strcmp(push_fault(5,CODE+ICEBP_NPF_AT,0x80000301u),"lazy write") && int1_verdict==StockInt1Reexecute);
#if HV_DBG_EVENT
    { char want[128];
      snprintf(want,sizeof want,"HV:EVT:INT1:REEXEC:RIP=%016llX:PREV=%016llX:AT=00000000000000F1\r\n",
               (unsigned long long)(CODE+ICEBP_NPF_AT),(unsigned long long)BLOB[ICEBP_NPF_AT-1]);
      CHECK(!strncmp(serial,want,strlen(want))); } /* before any line of the page owners */
    CHECK(ev.reinjected==2 && ev.reexecuted==3 && ev.int1_exits==1);
#else
    CHECK(!strstr(serial,"HV:EVT:"));
#endif
    CHECK(!ev.queued && writable(TRAP(5)));
    CHECK(enter_ok() && !FIELD(UINT64,0xa8) && FIELD(UINT64,Rip)==CODE+ICEBP_NPF_AT);
    CHECK(writable(TRAP(4)) && !executable(TRAP(4))); /* the plain case's page was never armed */
    /* With the saved RIP after the INT1, as APM §15.12.2 puts it for a
     * trap-type #DB, the instruction has retired: the #DB is injected again
     * at that RIP. */
    CHECK(int1_at(CODE+ICEBP_NPF_AT+1)==StockInt1Retired);
    CHECK(int1_line("RETIRED",CODE+ICEBP_NPF_AT+1,0xf1,BLOB[ICEBP_NPF_AT+1]));
    CHECK(ev.queued==0x80000301u);
    HV_LOG_EVENT( CHECK(ev.reinjected==3 && ev.reexecuted==3); );
    CHECK(enter_ok() && FIELD(UINT64,0xa8)==0x80000301u && FIELD(UINT64,Rip)==CODE+ICEBP_NPF_AT+1);

    /* The byte pairs, authored in a writable fixture page the guest maps.
     * Only F1h at RIP without F1h before it drops the queued #DB. */
    { const UINT64 at=TRAP(4)+0x800;
      UINT8 *code=image+(EF_P_TRAP+4)*EF_PAGE+0x800;
      static const struct { UINT8 before, at; int verdict; const char *word; } pair[]={
          {0x00,0xf1,StockInt1Reexecute,"REEXEC"}, {0xf1,0x90,StockInt1Retired,"RETIRED"},
          {0xf1,0xf1,StockInt1Ambiguous,"AMBIGUOUS"}, {0x90,0x66,StockInt1Neither,"NEITHER"},
      };
      for (unsigned n=0;n<sizeof(pair)/sizeof(pair[0]);++n) {
          code[-1]=pair[n].before; code[0]=pair[n].at; code[1]=0xf1; /* 66 F1: a prefixed INT1 is not decided */
          CHECK(int1_at(at)==pair[n].verdict && int1_line(pair[n].word,at,pair[n].before,pair[n].at));
          CHECK(ev.queued==(pair[n].verdict==StockInt1Reexecute ? 0 : 0x80000301u) && FIELD(UINT64,Rip)==at);
      }
      /* RIP - 1 is translated on its own: the last byte of one page and the
       * first of the next (the RET of trap page 5). */
      image[(EF_P_TRAP+5)*EF_PAGE-1]=0xf1;
      CHECK(int1_at(TRAP(5))==StockInt1Retired && int1_line("RETIRED",TRAP(5),0xf1,0xc3));
      image[(EF_P_TRAP+5)*EF_PAGE-1]=0;
      /* 64-bit mode ignores the CS base (APM vol. 2 §4.8.1): the byte is
       * still the one at RIP. */
      code[-1]=0x00; code[0]=0xf1;
      FIELD(UINT64,Cs+8)=0x1000;
      CHECK(int1_at(at)==StockInt1Reexecute && int1_line("REEXEC",at,0x00,0xf1));
      FIELD(UINT64,Cs+8)=0; HV_LOG_EVENT( ev.int1_exits=0; );
      /* Compatibility mode: the linear address is the low 32 bits of
       * CS.base + RIP. */
      { const UINT16 attr=FIELD(UINT16,Cs+2);
        FIELD(UINT16,Cs+2)=(UINT16)(attr&~0x200u); FIELD(UINT64,Cs+8)=0xfffff000u;
        CHECK(int1_at(at+0x1000)==StockInt1Reexecute && int1_line("REEXEC",at+0x1000,0x00,0xf1));
        FIELD(UINT16,Cs+2)=attr; FIELD(UINT64,Cs+8)=0; }
      /* Unreadable bytes decide nothing, and the #DB stays queued:
       * - the byte at RIP is not mapped by the guest, although the byte
       *   before it is readable and is F1h; */
      { UINT8 *last=ram(EF_G_BASE+0x1ff000,EF_PAGE);
        CHECK(last && identity(EF_G_BASE+0x1ffff8,FALSE));
        last[EF_PAGE-1]=0xf1; HV_LOG_EVENT( ev.int1_exits=0; );
        CHECK(int1_at(EF_G_BASE+0x200000)==StockInt1Unread && int1_line("UNREAD",EF_G_BASE+0x200000,0,0));
        CHECK(ev.queued==0x80000301u); }
      /* - mapped, but not DRAM (the xAPIC page); */
      CHECK(int1_at(EF_APIC_VA+0x10)==StockInt1Unread && int1_line("UNREAD",EF_APIC_VA+0x10,0,0) && ev.queued==0x80000301u);
      /* - not long mode, or paging off: the four-level walk does not apply. */
      { const UINT64 efer=FIELD(UINT64,GuestEfer), cr0=FIELD(UINT64,Cr0);
        CHECK(enter_ok());
        exited(0x400,0,0,CODE,0,0); CHECK(!stock_event_exited(&ev,vmcb,&vapic) && enter_ok());
        for (unsigned n=0;n<3;++n) {
            exited(0x400,WRITE_FAULT,TRAP(5)+EF_PAGE-8,at,0,0x80000301u);
            CHECK(!stock_event_exited(&ev,vmcb,&vapic) && stock_event_int1_due(&ev));
            if (n==0) FIELD(UINT64,GuestEfer)=efer&~(UINT64)(1u<<10);
            if (n==1) FIELD(UINT64,Cr0)=cr0&~0x80000000ull;
            if (n==2) FIELD(UINT64,Cr0)=cr0&~1ull;
            CHECK(stock_event_int1_exit(&ev,vmcb,ctl)==StockInt1Unread && int1_line("UNREAD",at,0,0) && ev.queued==0x80000301u);
            FIELD(UINT64,GuestEfer)=efer; FIELD(UINT64,Cr0)=cr0;
            ev.queued=0; /* this loop re-uses one entry */
        }
      }
      /* Nothing due: nothing read, decided or logged. */
      CHECK(enter_ok());
      exited(0x400,0,0,at,0,0);
      CHECK(!stock_event_exited(&ev,vmcb,&vapic) && stock_event_int1_exit(&ev,vmcb,ctl)==StockInt1None && !serial[0]);
      /* Only the first StockInt1LogLimit decisions are logged; later ones
       * still decide. */
      HV_LOG_EVENT( ev.int1_exits=StockInt1LogLimit-1; );
      CHECK(int1_at(at)==StockInt1Reexecute && int1_line("REEXEC",at,0x00,0xf1));
      HV_LOG_EVENT( CHECK(ev.int1_exits==StockInt1LogLimit); );
      CHECK(int1_at(at)==StockInt1Reexecute && !serial[0] && !ev.queued);
      HV_LOG_EVENT( CHECK(ev.int1_exits==StockInt1LogLimit+1); );
      code[-1]=code[0]=code[1]=0; }

    /* STEP: the single-step trap has a cause and is intercepted (41h) with
     * the RIP after the stepped NOP and DR6.BS already in the VMCB
     * (§15.12.2). It is not an INT1 and nothing is decided: the board
     * injects it, dropping the #DB intercept for that one entry. */
    CHECK(BLOB[STEP_AT]==0x90 && !arm(6) && enter_ok());
    exited(0x41,0,0,CODE+STEP_AT+1,0,0); FIELD(UINT64,Flags)=0x102; FIELD(UINT64,Dr6)=0xffff4ff0u;
    CHECK(!stock_event_exited(&ev,vmcb,&vapic) && stock_event_int1_exit(&ev,vmcb,ctl)==StockInt1None && !serial[0]);
    r=stock_exit_exception(vmcb);
    CHECK(r.outcome==StockOutcomeInject && !stock_exit_complete(vmcb,Nrips,r,&ev,&vapic,&stock_inject_vec));
    CHECK(enter_ok() && FIELD(UINT64,0xa8)==0x80000301u && FIELD(UINT64,Rip)==CODE+STEP_AT+1);
    CHECK(FIELD(UINT32,Exceptions)==(STOCK_POLICY_VECTOR2&~2u) && !ev.db_intercept && FIELD(UINT64,Dr6)==0xffff4ff0u);
    /* The handler's MOV DR6,RAX (30h + 6) with BS cleared is stored in the
     * VMCB; here on a copy, the steps below keep the stepping state. */
    { static UINT8 copy[EFI_PAGE_SIZE];
      memcpy(copy,vmcb,sizeof copy);
      exited(0x36,0,0,CODE+0x40,CODE+0x43,0); FIELD(UINT64,Rax)=0xffff0ff0u;
      r=stock_exit_dr(vmcb,frame);
      CHECK(r.outcome==StockOutcomeAdvance && FIELD(UINT64,Dr6)==0xffff0ff0u && FIELD(UINT64,Dr7)==0x400);
      memcpy(vmcb,copy,sizeof copy); stock_inject_vec=1; }
    /* Were that delivery interrupted on an armed page, the event layer
     * would queue the same image once more, as its own event. But the
     * fault is taken with TF still set in the saved RFLAGS, and the lazy
     * write owner refuses that state: the board's NESTED PAGE FAULT stop.
     * This is why the fixture steps on a writable stack. With TF clear the
     * same fault is repaired. */
    {
#if HV_DBG_EVENT
      const UINT64 reinjected=ev.reinjected;
#endif
      CHECK(!strcmp(push_fault(6,CODE+STEP_AT+1,0x80000301u),"NESTED PAGE FAULT") && int1_verdict==StockInt1None);
      CHECK(ev.queued==0x80000301u && !writable(TRAP(6)));
      HV_LOG_EVENT( CHECK(ev.reinjected==reinjected+1); );
      FIELD(UINT64,Flags)=2; CHECK(took("lazy write") && writable(TRAP(6)));
      CHECK(enter_ok() && FIELD(UINT64,0xa8)==0x80000301u && ev.db_intercept==1); }
    /* A #DB delivered in the entry that did not intercept #DB is not taken
     * for an INT1, even with F1h at its saved RIP: it is injected again. */
    { const UINT64 at=TRAP(4)+0x800;
      image[(EF_P_TRAP+4)*EF_PAGE+0x800]=0xf1;
      exited(0x41,0,0,CODE+STEP_AT+1,0,0); FIELD(UINT64,Flags)=0x102;
      CHECK(!stock_event_exited(&ev,vmcb,&vapic));
      r=stock_exit_exception(vmcb);
      CHECK(r.outcome==StockOutcomeInject && !stock_exit_complete(vmcb,Nrips,r,&ev,&vapic,&stock_inject_vec));
      CHECK(enter_ok() && !ev.db_intercept);
      exited(0x400,WRITE_FAULT,TRAP(5)+EF_PAGE-8,at,0,0x80000301u);
      CHECK(!stock_event_exited(&ev,vmcb,&vapic) && stock_event_int1_exit(&ev,vmcb,ctl)==StockInt1None && !serial[0]);
      CHECK(ev.queued==0x80000301u && enter_ok() && FIELD(UINT64,0xa8)==0x80000301u && FIELD(UINT64,Rip)==at);
      image[(EF_P_TRAP+4)*EF_PAGE+0x800]=0; }
    /* The timer handler's EOI of the TIMER case. */
    FIELD(UINT64,Flags)=2;
    CHECK(left() && apic_store(0xb0,0) && !vapic.isr[2] && !vapic.irr[2]);

    /* TPR: no entry intercepts a read or a write of CR8 (VMCB 000h bits 8
     * and 24), so the blob's MOV CR8,4 and its MOV from CR8 do not exit;
     * the processor keeps the value in V_TPR (APM Vol. 2 §15.21.2), which
     * the next line authors. The blob's next exit is its load of the xAPIC
     * TPR: it must return what the MOV wrote. */
    CHECK(enter_ok() && FIELD(UINT32,0)==STOCK_POLICY_VECTOR0 && !(STOCK_POLICY_VECTOR0&((1u<<8)|(1u<<24))));
    CHECK(vintr()==0x01000000u);
    FIELD(UINT8,IntControl)=4;
    CHECK(left() && vapic.tpr==0x40 && apic_load(0x80)==0x40);
    /* A store to the xAPIC TPR gives it a sub-class, which V_TPR cannot
     * carry: the next entry intercepts CR8 writes, and the blob's second
     * MOV CR8,4 is EXITCODE 18h (EXITINFO1 bit 63 and GPR 0, §15.8.1).
     * V_TPR is not copied back at that exit; stock_exit_cr clears the
     * sub-class (§16.6.4) and the intercept is gone at the next entry. */
    CHECK(apic_store(0x80,0x45) && vapic.tpr==0x45);
    CHECK(enter_ok() && FIELD(UINT32,0)==(STOCK_POLICY_VECTOR0|(1u<<24)) && vintr()==0x01000004u);
    exited(0x18,1ull<<63,0,CODE+0x50,CODE+0x54,0); FIELD(UINT64,Rax)=4;
    CHECK(!stock_event_exited(&ev,vmcb,&vapic) && vapic.tpr==0x45);
    r=stock_exit_cr(vmcb,frame,&vapic.tpr);
    CHECK(r.outcome==StockOutcomeAdvance && vapic.tpr==0x40);
    CHECK(!stock_exit_complete(vmcb,Nrips,r,&ev,&vapic,&stock_inject_vec) && FIELD(UINT64,Rip)==CODE+0x54);
    CHECK(enter_ok() && FIELD(UINT32,0)==STOCK_POLICY_VECTOR0 && vintr()==0x01000004u);
    CHECK(left() && apic_load(0x80)==0x40);
    /* The one-shot is started and expires with IF = 1. Its vector is
     * requested and masked by the task priority: offered to the processor
     * as V_IRQ with the vector and its class, V_IGN_TPR clear (§15.21.4),
     * and not accepted. The blob's loads find it in IRR and not in ISR,
     * with PPR at the task priority, at every exit until CR8 drops. */
    CHECK(apic_store(0x320,0x42) && apic_store(0x380,2000000));
    now_ns+=2000000;
    CHECK(stock_apic_advance(&vapic,now_ns) && !stock_apic_pending(&vapic) && stock_apic_candidate(&vapic)==0x42);
    FIELD(UINT64,Flags)=0x202;
    { static const UINT32 reg[3]={0x220,0x120,0xa0};
      static const UINT64 want[3]={1u<<2,0,0x40};
      for (unsigned n=0;n<3;++n) {
          CHECK(enter_ok() && FIELD(UINT32,0)==STOCK_POLICY_VECTOR0);
          CHECK(vintr()==0x01040104u && FIELD(UINT8,0x64)==0x42 && !FIELD(UINT64,0xa8));
          CHECK(left() && apic_load(reg[n])==want[n]);
          HV_LOG_EVENT( CHECK(!ev.took && !ev.taken); );
      } }
    CHECK(enter_ok() && vintr()==0x01040104u && FIELD(UINT8,0x64)==0x42);
    /* MOV CR8,0: the processor takes the offered vector when the MOV
     * completes, clearing V_IRQ (§15.21.4), and the handler's EOI store is
     * the first exit after that. The event layer finds the offer gone and
     * moves the vector from IRR to ISR before the EOI is emulated: once. */
    FIELD(UINT32,IntControl)&=~0x1ffu; FIELD(UINT64,Flags)=2;
    exited(0x400,MMIO_WRITE,EF_APIC_VA+0xb0,CODE+APIC_STORE_AT,0,0);
    CHECK(!stock_event_exited(&ev,vmcb,&vapic) && !vapic.tpr);
    CHECK(vapic.isr[2]==1u<<2 && !vapic.irr[2]);
#if HV_DBG_EVENT
    CHECK(ev.took==0x42 && ev.taken==1);
    stock_event_trace_exit(&ev,vmcb,FIELD(UINT64,ExitCode));
    { char want[128];
      snprintf(want,sizeof want,"HV:EVT:TPR:TAKEN:V=0000000000000042:EX=0000000000000400:TPR=0000000000000000:RIP=%016llX\r\n",
               (unsigned long long)(CODE+APIC_STORE_AT));
      CHECK(!strcmp(serial,want)); }
#else
    CHECK(!serial[0]);
#endif
    CHECK(apic_store(0xb0,0) && !vapic.isr[2] && !vapic.irr[2]);
    CHECK(enter_ok() && vintr()==0x01000000u && FIELD(UINT32,0)==STOCK_POLICY_VECTOR0);
    CHECK(left() && !apic_load(0x220) && !apic_load(0x120));
    HV_LOG_EVENT( CHECK(!ev.took && ev.taken==1); );
    /* A load the xAPIC model refuses is not retired either. */
    CHECK(apic_load(0x30)!=~0ull && apic_load(0x400)==~0ull);

    /* TPR-NPF: the same offer, taken on an armed page. The page is armed
     * with IF = 0, before the wait. When CR8 drops the processor clears
     * V_IRQ and its first push faults: EXITINTINFO type 0 with the offered
     * vector. The event layer accepts the vector and queues its image; the
     * next entry injects it and offers nothing. */
    CHECK(enter_ok() && left() && !arm(8) && enter_ok());
    FIELD(UINT8,IntControl)=4;
    CHECK(left() && vapic.tpr==0x40 && apic_store(0x380,2000000));
    now_ns+=2000000;
    CHECK(stock_apic_advance(&vapic,now_ns) && !stock_apic_pending(&vapic) && stock_apic_candidate(&vapic)==0x42);
    FIELD(UINT64,Flags)=0x202;
    CHECK(enter_ok() && vintr()==0x01040104u && FIELD(UINT8,0x64)==0x42 && FIELD(UINT32,0)==STOCK_POLICY_VECTOR0);
    FIELD(UINT32,IntControl)&=~0x1ffu;
    CHECK(!strcmp(push_fault(8,CODE+TPR_NPF_AT+4,0x80000042u),"lazy write") && writable(TRAP(8)));
    CHECK(ev.queued==0x80000042u && !vapic.tpr);
    CHECK(vapic.isr[2]==1u<<2 && !vapic.irr[2]);
#if HV_DBG_EVENT
    CHECK(ev.took==0x42 && ev.taken==2);
    serial[0]=0; stock_event_trace_exit(&ev,vmcb,FIELD(UINT64,ExitCode));
    { char want[256];
      snprintf(want,sizeof want,"HV:EVT:TPR:TAKEN:V=0000000000000042:EX=0000000000000400:TPR=0000000000000000:RIP=%016llX\r\n"
               "HV:EVT:ID:EX=0000000000000400:EI=0000000080000042:Q=0000000080000042:RIP=%016llX\r\n",
               (unsigned long long)(CODE+TPR_NPF_AT+4),(unsigned long long)(CODE+TPR_NPF_AT+4));
      CHECK(!strcmp(serial,want)); }
#else
    CHECK(!strstr(serial,"HV:EVT:"));
#endif
    CHECK(enter_ok() && FIELD(UINT64,0xa8)==0x80000042u && vintr()==0x01000000u && !ev.deferred);
    FIELD(UINT64,Flags)=2;
    CHECK(left() && !ev.queued && apic_store(0xb0,0) && !vapic.isr[2] && !vapic.irr[2]);
    HV_LOG_EVENT( CHECK(!ev.took); );

    /* PF-NPF: #PF is not intercepted. The processor wrote CR2, started the
     * delivery on the IST 1 stack, and the first push faults in the nested
     * table: EXITINTINFO type 3 vector 14 with the error code (§15.7.2).
     * The page owner repairs the stack and the event layer injects the
     * same #PF again, error code included. Neither touches CR2, and the
     * saved RIP is still the faulting store. */
    CHECK(enter_ok());
    exited(0x400,0,0,CODE,0,0); FIELD(UINT64,Flags)=2;
    CHECK(!stock_event_exited(&ev,vmcb,&vapic) && BLOB[PF_NPF_AT]==0xc6 && !arm(10) && enter_ok());
    { const UINT64 pf=UINT64_C(0x0000000280000b0e);
#if HV_DBG_EVENT
      const UINT64 reinjected=ev.reinjected, reexecuted=ev.reexecuted;
#endif
      FIELD(UINT64,0x640)=EF_UNMAPPED_VA;
      CHECK(!strcmp(push_fault(10,CODE+PF_NPF_AT,pf),"lazy write") && int1_verdict==StockInt1None);
      CHECK(ev.queued==pf && writable(TRAP(10)));
      HV_LOG_EVENT( CHECK(ev.reinjected==reinjected+1 && ev.reexecuted==reexecuted); );
      CHECK(enter_ok() && FIELD(UINT64,0xa8)==pf && FIELD(UINT64,Rip)==CODE+PF_NPF_AT && FIELD(UINT64,0x640)==EF_UNMAPPED_VA);
      CHECK(FIELD(UINT32,Exceptions)==STOCK_POLICY_VECTOR2); /* a re-injection drops no intercept */
      exited(0x400,0,0,CODE,0,0);
      CHECK(!stock_event_exited(&ev,vmcb,&vapic) && !ev.queued && FIELD(UINT64,0x640)==EF_UNMAPPED_VA);
      FIELD(UINT64,0x640)=0; }
    /* PF and BP-PF cause no exit: nothing to author. The unmapped address
     * is the guest's own (above), and an exit 4Eh or 43h is the dispatcher's
     * stop (stock_exit_dispatch_test). */

    /* The mask in ef_halt: no wake source is left. */
    CHECK(apic_store(0x320,0x10000) && !stock_apic_deadline(&vapic) && !stock_apic_pending(&vapic));
    /* A store the xAPIC model refuses is not retired: it would be the
     * board's NESTED PAGE FAULT stop, so the blob must not make one. */
    CHECK(!apic_store(0x30,1));

    /* ---- COM1: consecutive OUT 3F8h bytes without polling LSR ---- */
    for (unsigned i=0;i<3;++i) {
        exited(0x7b,(0x3f8u<<16)|0x10,CODE+0x21,CODE+0x20,0,0);
        FIELD(UINT64,Rax)='E'+i; *stock_cpu_gpr(vmcb,frame,2)=0x3f8;
        CHECK(stock_port_exit(vmcb,ctl,&board,frame,&vport,&ev) && FIELD(UINT64,Rip)==CODE+0x21);
    }
    CHECK(sent_count==3 && sent[0]=='E' && sent[1]=='F' && sent[2]=='G');
    /* The IN AL,DX of STEP-IN: COM1's line status register, served by the
     * board; with RFLAGS.TF set the access completes and its #DB is queued. */
    exited(0x7b,(0x3fdu<<16)|0x11,CODE+0x21,CODE+0x20,0,0);
    FIELD(UINT64,Rax)=0; *stock_cpu_gpr(vmcb,frame,2)=0x3fd; FIELD(UINT64,Flags)=0x102;
    CHECK(stock_port_exit(vmcb,ctl,&board,frame,&vport,&ev) && FIELD(UINT64,Rip)==CODE+0x21);
    CHECK((FIELD(UINT64,Rax)&0x60)==0x60 && ev.queued==0x80000301u);
    ev.queued=0; FIELD(UINT64,Flags)=2;

    /* ---- APIC_BASE: read, same value retires, cleared enable bit stops ---- */
    static StockMsrBank bank;
    exited(0x7c,0,0,CODE+0x30,CODE+0x32,0); *stock_cpu_gpr(vmcb,frame,1)=0x1b;
    r=stock_exit_msr(vmcb,frame,&bank,0,0);
    CHECK(r.outcome==StockOutcomeAdvance && (UINT32)FIELD(UINT64,Rax)==0xfee00900u && !(UINT32)*stock_cpu_gpr(vmcb,frame,2));
    /* The accepted write gets its serial line, as stock_handle_msr emits it;
     * only the first StockMsrSameLogLimit do. The write with the enable bit
     * cleared is the board's stop and gets none, whatever the count is. */
    for (unsigned n=1;n<=StockMsrSameLogLimit+1;++n) {
#if HV_DBG_CPU
        UINT64 same_before=bank.same_writes;
#endif
        exited(0x7c,1,0,CODE+0x30,CODE+0x32,0); FIELD(UINT64,Rax)=0xfee00900u;
        CHECK(stock_exit_msr(vmcb,frame,&bank,0,0).outcome==StockOutcomeAdvance);
#if HV_DBG_CPU
        stock_msr_trace_same(&bank,vmcb,same_before);
        if (n==1) {
            char want[96];
            snprintf(want,sizeof want,"HV:MSR:SAME:MSR=000000000000001B:N=0000000000000001:RIP=%016llX\r\n",(unsigned long long)(CODE+0x30));
            CHECK(!strcmp(serial,want));
        }
        CHECK(!strncmp(serial,"HV:MSR:SAME:MSR=000000000000001B:N=",35)==(n<=StockMsrSameLogLimit) && (n<=StockMsrSameLogLimit || !serial[0]));
        same_before=bank.same_writes;
#else
        CHECK(!serial[0]);
#endif
        exited(0x7c,1,0,CODE+0x30,CODE+0x32,0); FIELD(UINT64,Rax)=0xfee00900u&~0x800u;
        r=stock_exit_msr(vmcb,frame,&bank,0,0);
        HV_LOG_CPU( stock_msr_trace_same(&bank,vmcb,same_before); );
        CHECK(r.outcome==StockOutcomeTerminal && !strcmp(r.reason,"MSR WRITE REFUSED") && !strcmp(r.marker,"UNH") && !serial[0]);
    }

    /* ---- Part 9: the values the blob writes to FS.base, SFMASK and PAT ---- */
    { static const struct { UINT32 msr, field; UINT64 first, wrote, kept; int gp; } writes[3]={
          {0xc0000100u,0x448,UINT64_C(0x0000123456789000),UINT64_C(0x0000800000000000),UINT64_C(0x0000123456789000),1},
          {0xc0000084u,0x618,0,UINT64_C(0xffffffff00047700),0x47700,0},
          {0x277,0x668,UINT64_C(0x0007040600070406),UINT64_C(0x0207040600070406),UINT64_C(0x0007040600070406),1}};
      for (unsigned i=0;i<3;++i) {
          FIELD(UINT64,writes[i].field)=writes[i].first;
          exited(0x7c,1,0,CODE+0x30,CODE+0x32,0); *stock_cpu_gpr(vmcb,frame,1)=writes[i].msr;
          FIELD(UINT64,Rax)=(UINT32)writes[i].wrote; *stock_cpu_gpr(vmcb,frame,2)=writes[i].wrote>>32;
          r=stock_exit_msr(vmcb,frame,&bank,0,0);
          CHECK(r.outcome==(writes[i].gp ? StockOutcomeInject : StockOutcomeAdvance) && FIELD(UINT64,writes[i].field)==writes[i].kept);
          CHECK(!writes[i].gp || (r.vector==13 && r.has_error && !r.error));
      } }

    /* ---- Part 10: MOV DR6,EAX and MOV DR7,ECX under the blob's own 32-bit
     * code segment (attributes of 00CF9B000000FFFFh), ones in bits 63:32 ---- */
    { const UINT16 cs=FIELD(UINT16,Cs+2);
      FIELD(UINT16,Cs+2)=0xc9b;
      exited(0x36,0,0,CODE+0x30,CODE+0x33,0); FIELD(UINT64,Rax)=UINT64_C(0xffffffffffff4ff0);
      CHECK(stock_exit_dr(vmcb,frame).outcome==StockOutcomeAdvance && FIELD(UINT64,Dr6)==0xffff4ff0u);
      exited(0x37,1,0,CODE+0x33,CODE+0x36,0); *stock_cpu_gpr(vmcb,frame,1)=UINT64_C(0xffffffff000f0400);
      CHECK(stock_exit_dr(vmcb,frame).outcome==StockOutcomeAdvance && FIELD(UINT64,Dr7)==0xf0400);
      FIELD(UINT16,Cs+2)=cs; FIELD(UINT64,Dr6)=0xffff0ff0u; FIELD(UINT64,Dr7)=0x400; }

    /* ---- Part 11: the four instructions with RFLAGS.RF set. Each completes
     * once and leaves RF clear; the refused WRMSR leaves it to the #GP ---- */
    { exited(0x7c,1,0,CODE+0x30,CODE+0x32,0); FIELD(UINT64,Flags)=0x10002; *stock_cpu_gpr(vmcb,frame,1)=0xc0000100u;
      FIELD(UINT64,Rax)=0x56789000; *stock_cpu_gpr(vmcb,frame,2)=0x8000;
      r=stock_exit_msr(vmcb,frame,&bank,0,0);
      CHECK(r.outcome==StockOutcomeInject && r.vector==13 && FIELD(UINT64,Flags)==0x10002);
      *stock_cpu_gpr(vmcb,frame,2)=0;
      r=stock_exit_msr(vmcb,frame,&bank,0,0);
      CHECK(r.outcome==StockOutcomeAdvance && FIELD(UINT64,0x448)==0x56789000);
      CHECK(!stock_event_insn_done(&ev,vmcb,CODE+0x32) && FIELD(UINT64,Flags)==2 && FIELD(UINT64,Rip)==CODE+0x32);
      exited(0x7c,0,0,CODE+0x30,CODE+0x32,0); FIELD(UINT64,Flags)=0x10002; *stock_cpu_gpr(vmcb,frame,1)=0x1b;
      CHECK(stock_exit_msr(vmcb,frame,&bank,0,0).outcome==StockOutcomeAdvance && (UINT32)FIELD(UINT64,Rax)==0xfee00900u);
      /* fw_cfg item 0 is "QEMU": one byte per IN */
      exited(0x7b,(0x510u<<16)|0x20,CODE+0x21,CODE+0x20,0,0); FIELD(UINT64,Rax)=0; *stock_cpu_gpr(vmcb,frame,2)=0x510;
      CHECK(stock_port_exit(vmcb,ctl,&board,frame,&vport,&ev));
      for (unsigned i=0;i<2;++i) {
          exited(0x7b,(0x511u<<16)|0x11,CODE+0x21,CODE+0x20,0,0); FIELD(UINT64,Flags)=i ? 2 : 0x10002;
          FIELD(UINT64,Rax)=0; *stock_cpu_gpr(vmcb,frame,2)=0x511;
          CHECK(stock_port_exit(vmcb,ctl,&board,frame,&vport,&ev) && FIELD(UINT64,Rax)==(UINT64)"QE"[i]);
          CHECK(FIELD(UINT64,Flags)==2 && FIELD(UINT64,Rip)==CODE+0x21 && !ev.queued);
      }
      const UINT64 version=apic_load(0x30);
      CHECK(version!=~0ull);
      exited(0x400,MMIO_READ,EF_APIC_VA+0x30,CODE+12,0,0); FIELD(UINT64,Flags)=0x10002;
      FIELD(UINT8,0xd0)=sizeof apic_load_insn; memcpy(vmcb+0xd1,apic_load_insn,sizeof apic_load_insn);
      *stock_cpu_gpr(vmcb,frame,3)=EF_APIC_VA; *stock_cpu_gpr(vmcb,frame,2)=0x30; FIELD(UINT64,Rax)=~0ull;
      CHECK(took("mmio") && FIELD(UINT64,Rax)==version && FIELD(UINT64,Flags)==2);
      CHECK(FIELD(UINT64,Rip)==CODE+12+sizeof apic_load_insn); }

    /* ---- Part 12: the accesses that reach the board. The #GP of RDTSC and
     * RDPMC at CPL 3 is the processor's own ---- */
    { const UINT64 efer=FIELD(UINT64,GuestEfer), cr4=FIELD(UINT64,Cr4);
      static const struct { UINT64 flip; int gp; } cr4_writes[5]={{0x100004,1},{0x24,1},{4,0},{0,0},{0x100,0}};
      FIELD(UINT64,Flags)=2;
      for (unsigned legal=0;legal<2;++legal) { /* SCE with and without SVME */
          FIELD(UINT64,GuestEfer)=efer;
          exited(0x7c,1,0,CODE+0x30,CODE+0x32,0); *stock_cpu_gpr(vmcb,frame,1)=0xc0000080u;
          FIELD(UINT64,Rax)=(efer&~SVME)^(legal ? 1 : 0x1001); *stock_cpu_gpr(vmcb,frame,2)=0;
          r=stock_exit_msr(vmcb,frame,&bank,0,0);
          CHECK(legal ? r.outcome==StockOutcomeAdvance : r.outcome==StockOutcomeInject && r.vector==13 && r.has_error && !r.error);
          CHECK(FIELD(UINT64,GuestEfer)==(legal || HV_FAULT_REG ? efer^1 : efer));
      }
      FIELD(UINT64,GuestEfer)=efer;
      for (unsigned i=0;i<5;++i) {
          FIELD(UINT64,Cr4)=cr4;
          exited(0x14,1ull<<63,0,CODE+0x30,CODE+0x33,0); FIELD(UINT64,Rax)=cr4^cr4_writes[i].flip;
          r=stock_exit_cr(vmcb,frame,&vapic.tpr);
          if (cr4_writes[i].gp) CHECK(r.outcome==StockOutcomeInject && r.vector==13 && r.has_error && !r.error && FIELD(UINT64,Cr4)==cr4);
          else CHECK(r.outcome==StockOutcomeAdvance && FIELD(UINT64,Cr4)==(cr4^cr4_writes[i].flip));
      }
      FIELD(UINT64,Cr4)=cr4;
      exited(0x7c,1,0,CODE+0x30,CODE+0x32,0); *stock_cpu_gpr(vmcb,frame,1)=0x1b;
      FIELD(UINT64,Rax)=0xfee00d00u; *stock_cpu_gpr(vmcb,frame,2)=0;
      r=stock_exit_msr(vmcb,frame,&bank,0,0);
      CHECK(HV_FAULT_REG ? r.outcome==StockOutcomeAdvance : r.outcome==StockOutcomeInject && r.vector==13 && r.has_error && !r.error);
      exited(0x7c,1,0,CODE+0x30,CODE+0x32,0); *stock_cpu_gpr(vmcb,frame,1)=0xc0010004u;
      FIELD(UINT64,Rax)=0x56789abcu; *stock_cpu_gpr(vmcb,frame,2)=0x1234;
      CHECK(stock_exit_msr(vmcb,frame,&bank,0,0).outcome==StockOutcomeAdvance);
      exited(0x6f,0,0,CODE+0x30,CODE+0x32,0); *stock_cpu_gpr(vmcb,frame,1)=0; FIELD(UINT64,Rax)=0; *stock_cpu_gpr(vmcb,frame,2)=0;
      CHECK(stock_exit_rdpmc(vmcb,frame,&bank).outcome==StockOutcomeAdvance);
      CHECK(FIELD(UINT64,Rax)==0x56789abcu && *stock_cpu_gpr(vmcb,frame,2)==0x1234);
      *stock_cpu_gpr(vmcb,frame,1)=4;
      r=stock_exit_rdpmc(vmcb,frame,&bank);
      CHECK(r.outcome==StockOutcomeInject && r.vector==13 && r.has_error && !r.error);
      CHECK(FIELD(UINT64,Rax)==0x56789abcu && *stock_cpu_gpr(vmcb,frame,2)==0x1234);
      r=stock_exit_tlb_insn();
      CHECK(r.outcome==StockOutcomeInject && r.vector==6 && !r.has_error); }

#ifdef EVENT_FIXTURE_BLOB
    /* ---- The assembled guest ---- */
    /* Size. The blob assembled against the bound event_fixture.h computes.
     * Its first instruction after CLD calls ef_touch_all, the last routine
     * of its code: a run of CALLs, each to a RET inside the code, then RET.
     * Those RETs, EfStart and ef_touch_all's own bytes lie in every page
     * that holds code, so the board has admitted all of them before the
     * first case, whatever the blob's size is. */
    { static UINT8 touched[EF_BLOCK_PAGES];
      INT32 rel;
      CHECK(EfBlobMax==EF_BLOB_MAX && BLOB_BYTES<=EF_BLOB_MAX && EfCodeBytes>6 && EfCodeBytes<=BLOB_BYTES);
      /* The blob looks for the TSS where the loader put it, and every
       * handler the IDT names is code the touch pass covers. */
      CHECK(EfTssBack==(EF_P_CODE-EF_P_TSS)*EF_PAGE);
      for (size_t i=0;i<GATE_COUNT;++i) CHECK(GATES[i].offset<EfCodeBytes);
      CHECK(BLOB[0]==0xfc && BLOB[1]==0xe8);
      memcpy(&rel,BLOB+2,4);
      const size_t all=(size_t)(6+rel);
      size_t at=all, points=0;
      CHECK(all>6 && all<EfCodeBytes);
      memset(touched,0,sizeof touched); touched[0]=1;
      while (at+5<EfCodeBytes && BLOB[at]==0xe8) {
          memcpy(&rel,BLOB+at+1,4);
          const size_t target=(size_t)((INT64)at+5+rel);
          CHECK(target>6 && target<all && BLOB[target]==0xc3);
          touched[target/EF_PAGE]=1; at+=5; ++points;
      }
      CHECK(points && BLOB[at]==0xc3 && at+1==EfCodeBytes);
      for (size_t b=all;b<=at;++b) touched[b/EF_PAGE]=1;
      for (size_t p=0;p<=(EfCodeBytes-1)/EF_PAGE;++p) CHECK(touched[p]); }
    CHECK(!memcmp(EfApicStore,apic_store_insn,sizeof apic_store_insn) && EfApicStore[3]==0xc3);
    CHECK(EfSoftSite[0]==0xcd && EfBpSite[0]==0xcc && EfUdSite[0]==0x0f && EfUdSite[1]==0x0b);
    CHECK(EfHltSite[-1]==0xfb && EfHltSite[0]==0xf4 && EfHltSite[1]==0xfa); /* STI, HLT, CLI */
    /* Both INT1 sites follow the 16 bytes of ef_stack. Only the second is
     * armed: CALL R10 (41 FF D2) before those bytes. The first has the last
     * instruction of ef_dr6_before there, XOR R9D,R9D. */
    { static const UINT8 call_r10[3]={0x41,0xff,0xd2}, xor_r9d[3]={0x45,0x33,0xc9};
      CHECK(EfIcebpSite[0]==0xf1 && EfIcebpNpfSite[0]==0xf1 && EfIcebpSite<EfIcebpNpfSite);
      CHECK(!memcmp(EfIcebpNpfSite-19,call_r10,3) && !memcmp(EfIcebpSite-19,xor_r9d,3));
      CHECK(!memcmp(EfIcebpNpfSite-16,EfIcebpSite-16,16));
      /* STEP: PUSHFQ, OR QWORD PTR [RSP],100h, POPFQ, then the stepped
       * NOP, on the same 16 bytes of ef_stack and not armed. */
      static const UINT8 set_tf[10]={0x9c,0x48,0x81,0x0c,0x24,0x00,0x01,0x00,0x00,0x9d};
      CHECK(!memcmp(EfStepSite-10,set_tf,10) && EfStepSite[0]==0x90 && EfIcebpNpfSite<EfStepSite);
      CHECK(!memcmp(EfStepSite-26,EfIcebpSite-16,16) && memcmp(EfStepSite-29,call_r10,3)); }
    /* TPR: XOR EAX,EAX; MOV CR8,RAX at the site; two NOPs for a vector
     * taken late; CLI. The xAPIC load is the form apic_load() authors. */
    { static const UINT8 lower[9]={0x33,0xc0,0x44,0x0f,0x22,0xc0,0x90,0x90,0xfa};
      CHECK(!memcmp(EfTprSite-2,lower,sizeof lower) && EfStepSite<EfTprSite);
      /* TPR-NPF: the same bytes, right after the 16 bytes of ef_stack. */
      CHECK(!memcmp(EfTprNpfSite-2,lower,sizeof lower) && EfTprSite<EfTprNpfSite);
      CHECK(!memcmp(EfTprNpfSite-18,EfIcebpSite-16,16));
      CHECK(!memcmp(EfApicLoad,apic_load_insn,sizeof apic_load_insn) && EfApicLoad[3]==0xc3); }
    { unsigned db=0, pf=0, bp=0, ud=0, gp=0, soft=0, fallback=0, other=0;
      for (size_t i=0;i<GATE_COUNT;++i) {
          if (GATES[i].vector==1) ++db;
          else if (GATES[i].vector==(14|EF_GATE_IST1)) ++pf;
          else if (GATES[i].vector==3) ++bp;
          else if (GATES[i].vector==6) ++ud;
          else if (GATES[i].vector==13) ++gp;
          else if (GATES[i].vector==EfSoftSite[1]) ++soft;
          else if (GATES[i].vector==EF_GATE_DEFAULT) ++fallback;
          else { ++other; CHECK(GATES[i].vector>=0x20 && GATES[i].vector<0xf0); } /* the timer's: an APIC vector below class 15 */
      }
      CHECK(db==1 && pf==1 && bp==1 && ud==1 && gp==1 && soft==1 && fallback==1 && other==1 && EfSoftSite[1]>=0x20); }
    /* Part 6. The two stores are MOV BYTE PTR [RAX],0 (C6 00 00), the three
     * bytes the #PF handler skips; BP-PF is an INT3 that follows LEA
     * RSP,[RAX+1000h] (48 8D A0 00 10 00 00). Only PF-NPF is armed: CALL
     * R10 occurs between the first store and the second, and nowhere from
     * the TPR-NPF site to the first store or from the second store on. */
    { static const UINT8 store[3]={0xc6,0x00,0x00}, lea_rsp[7]={0x48,0x8d,0xa0,0x00,0x10,0x00,0x00}, call_r10[3]={0x41,0xff,0xd2};
      unsigned ahead=0, between=0, after=0;
      CHECK(EfTprNpfSite<EfPfSite && EfPfSite<EfPfNpfSite && EfPfNpfSite<EfBpPfSite);
      CHECK(!memcmp(EfPfSite,store,3) && !memcmp(EfPfNpfSite,store,3) && EfBpPfSite[0]==0xcc && !memcmp(EfBpPfSite-7,lea_rsp,7));
      for (const UINT8 *p=EfTprNpfSite;p+3<=EfPfSite;++p) ahead+=!memcmp(p,call_r10,3);
      for (const UINT8 *p=EfPfSite;p+3<=EfPfNpfSite;++p) between+=!memcmp(p,call_r10,3);
      for (const UINT8 *p=EfPfNpfSite;p+3<=EfBpPfSite;++p) after+=!memcmp(p,call_r10,3);
      CHECK(!ahead && between==1 && !after); }
    /* Part 7. The four instructions the CPU does not offer, each with the
     * bytes of ef_stack before it and none armed, then CPUID 20000000h with
     * all ones in RBX, RCX and RDX: MOV EAX,imm32; MOV RBX,-1; MOV RCX,RBX;
     * MOV RDX,RBX; CPUID. */
    { static const UINT8 rsm[2]={0x0f,0xaa}, rdpru[3]={0x0f,0x01,0xfd}, monitorx[3]={0x0f,0x01,0xfa}, mwaitx[3]={0x0f,0x01,0xfb};
      static const UINT8 ones[20]={0xb8,0x00,0x00,0x00,0x20,0x48,0xc7,0xc3,0xff,0xff,0xff,0xff,0x48,0x8b,0xcb,0x48,0x8b,0xd3,0x0f,0xa2};
      CHECK(EfBpPfSite<EfRsmSite && EfRsmSite<EfRdpruSite && EfRdpruSite<EfMonitorxSite &&
            EfMonitorxSite<EfMwaitxSite && EfMwaitxSite<EfCpuidSite);
      CHECK(!memcmp(EfRsmSite,rsm,2) && !memcmp(EfRdpruSite,rdpru,3) && !memcmp(EfMonitorxSite,monitorx,3) &&
            !memcmp(EfMwaitxSite,mwaitx,3) && !memcmp(EfCpuidSite-18,ones,sizeof ones));
      const UINT8 *const sites[4]={EfRsmSite,EfRdpruSite,EfMonitorxSite,EfMwaitxSite};
      for (unsigned i=0;i<4;++i) CHECK(!memcmp(sites[i]-16,EfIcebpSite-16,16)); }
    /* Part 8. The three stepped instructions follow PUSHFQ, OR QWORD PTR
     * [RSP],100h, POPFQ with nothing between; the RDTSC and the IN are
     * followed by a NOP. SS-CPUID follows MOV SS,CX directly. */
    { static const UINT8 set_tf[10]={0x9c,0x48,0x81,0x0c,0x24,0x00,0x01,0x00,0x00,0x9d};
      CHECK(EfCpuidSite<EfStepCpuidSite && EfStepCpuidSite<EfStepRdtscSite && EfStepRdtscSite<EfSsCpuidSite &&
            EfSsCpuidSite<EfStepInSite);
      CHECK(!memcmp(EfStepCpuidSite-10,set_tf,10) && EfStepCpuidSite[0]==0x0f && EfStepCpuidSite[1]==0xa2);
      CHECK(!memcmp(EfStepRdtscSite-10,set_tf,10) && EfStepRdtscSite[0]==0x0f && EfStepRdtscSite[1]==0x31 && EfStepRdtscSite[2]==0x90);
      CHECK(EfSsCpuidSite[-2]==0x8e && EfSsCpuidSite[-1]==0xd1 && EfSsCpuidSite[0]==0x0f && EfSsCpuidSite[1]==0xa2);
      CHECK(!memcmp(EfStepInSite-10,set_tf,10) && EfStepInSite[0]==0xec && EfStepInSite[1]==0x90); }
    /* Part 9. The two WRMSR that must fault, each right after the 16 bytes
     * of ef_stack and not armed. */
    CHECK(EfStepInSite<EfMsrAddrSite && EfMsrAddrSite<EfMsrPatSite);
    CHECK(EfMsrAddrSite[0]==0x0f && EfMsrAddrSite[1]==0x30 && EfMsrPatSite[0]==0x0f && EfMsrPatSite[1]==0x30);
    CHECK(!memcmp(EfMsrAddrSite-16,EfIcebpSite-16,16) && !memcmp(EfMsrPatSite-16,EfIcebpSite-16,16));
    /* Part 10. A 64-bit RETF, then the 32-bit code: MOV DR6,EAX; MOV
     * DR7,ECX; RETF, and nothing that writes a register. */
    { static const UINT8 compat[9]={0x48,0xcb,0x0f,0x23,0xf0,0x0f,0x23,0xf9,0xcb};
      CHECK(EfMsrPatSite<EfDrCompatSite && !memcmp(EfDrCompatSite-2,compat,sizeof compat)); }
    /* Part 11. INT 41h directly after each instruction; IRETQ directly
     * before the two it starts. The load is the form apic_load() authors. */
    { static const UINT8 iretq[2]={0x48,0xcf}, wrmsr[4]={0x0f,0x30,0xcd,0x41}, rdmsr[4]={0x0f,0x32,0xcd,0x41},
                         in[3]={0xec,0xcd,0x41}, soft[2]={0xcd,0x41};
      CHECK(EfDrCompatSite<EfRfGpSite && EfRfGpSite<EfRfMsrSite && EfRfMsrSite<EfRfInSite && EfRfInSite<EfRfPfSite);
      CHECK(EfSoftSite[1]==0x41 && !memcmp(EfRfGpSite,wrmsr,sizeof wrmsr));
      CHECK(!memcmp(EfRfMsrSite,rdmsr,sizeof rdmsr) && !memcmp(EfRfMsrSite-2,iretq,2));
      CHECK(!memcmp(EfRfInSite,in,sizeof in) && !memcmp(EfRfInSite-2,iretq,2));
      CHECK(!memcmp(EfRfPfSite,apic_load_insn,sizeof apic_load_insn) && !memcmp(EfRfPfSite+sizeof apic_load_insn,soft,2)); }
    /* Part 12. LEA RSP,[R10+1000h] directly before each instruction that must
     * fault at CPL 0; the two at CPL 3 are followed by UD2, the way back. */
    { static const UINT8 lea_rsp[7]={0x49,0x8d,0xa2,0x00,0x10,0x00,0x00};
      const struct { const UINT8 *at; UINT8 code[5]; size_t bytes; } insn[8]={
          {EfEferSvmeSite,{0x0f,0x30},2},{EfCr4SmepSite,{0x0f,0x22,0xe0},3},{EfCr4PaeSite,{0x0f,0x22,0xe0},3},
          {EfApicExtdSite,{0x0f,0x30},2},{EfRdpmcBadSite,{0x0f,0x33},2},{EfInvlpgbSite,{0x0f,0x01,0xfe},3},
          {EfInvpcidSite,{0x66,0x0f,0x38,0x82,0x08},5},{EfTlbsyncSite,{0x0f,0x01,0xff},3}};
      static const UINT8 user_tsc[4]={0x0f,0x31,0x0f,0x0b}, user_pmc[4]={0x0f,0x33,0x0f,0x0b};
      for (unsigned i=0;i<8;++i) {
          CHECK(!memcmp(insn[i].at,insn[i].code,insn[i].bytes) && !memcmp(insn[i].at-7,lea_rsp,7));
          CHECK(insn[i].at>(i ? insn[i-1].at : EfRfPfSite));
      }
      CHECK(!memcmp(EfUserTscSite,user_tsc,4) && !memcmp(EfUserPmcSite,user_pmc,4)); }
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
    if (!event_fixture_build(block,BLOB,BLOB_BYTES,GATES,GATE_COUNT,EF_MODE_RUN,&cpu)) return 1;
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
    if (builder_refusals() || run()) return 1;
#ifdef EVENT_FIXTURE_BLOB
    puts("event fixture: PASS (assembled guest; image, TSS and start state; NPT owners; interrupted deliveries, INT3 and #PF not intercepted; INT1 decided from its code bytes; single step injected; masked vector offered and taken without a CR8 intercept, also interrupted; sub-class CR8 write; xAPIC, COM1, APIC_BASE)");
#else
    puts("event fixture: PASS (stand-in blob; image, TSS and start state; NPT owners; interrupted deliveries, INT3 and #PF not intercepted; INT1 decided from its code bytes; single step injected; masked vector offered and taken without a CR8 intercept, also interrupted; sub-class CR8 write; xAPIC, COM1, APIC_BASE)");
#endif
    return 0;
}
