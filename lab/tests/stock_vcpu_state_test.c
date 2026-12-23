/* Host check that the state of one vCPU is in its own record.
 *
 * One board, one processor record and two vCPU records, A and B, each with
 * a VMCB page and a register frame of its own. Neither VMCB is a page of the
 * board's control arena; both name the board's permission maps and nested
 * table, and the arena's first page, poisoned, must stay as it was. A fourth
 * run, of A, touches the legacy hole for the first time, which stock_page_exit
 * backs with a leaf in the arena's table. The firmware's run loop
 * (stock_run_vcpu, through the scripted processor of stock_vcpu_harness.h)
 * runs A through one exit of each kind that keeps state outside the VMCB:
 *
 *   exit                         state it must leave in A
 *   CPUID (72h), V_IRQ taken     local APIC: vector 51h moves from IRR to ISR (event layer)
 *   WRMSR 10h (TSC)              msr: the TSC bias slot
 *   WRMSR C0000103h (TSC_AUX)    msr: the TSC_AUX slot
 *   RDMSR C0000103h              RAX of A's VMCB: the value written
 *   MOV CR4 (14h)                CR4 of A's VMCB
 *   MOV DR6 (36h)                DR6 of A's VMCB
 *   intercepted exception        events: the queued exception; inject_vec: its vector for one entry
 *   nested page fault (400h)     npf_retry: the resumed spurious fault
 *   every exit                   run: entry count and last-exit snapshot; policy
 * and, called directly, the xAPIC register file (stock_pei_mmio) on A's
 * local APIC. The exit profile counts the same exits (when it is built in).
 *
 * Required: each of those is found in A's record; no byte of B's record,
 * VMCB or register frame changes; the per-entry gate still accepts B while
 * A has an exception intercept dropped; the entry stub is handed A's two
 * pages and the processor's two, every time; and of the board record only
 * the latest clock sample changes.
 *
 * A second run of A ends in a refused REP OUTSB and leaves the rest:
 *
 *   execute fault, twice         lazy: the leaf words; last_ep, rep (HV:REPEXE)
 *   write fault between them     lazy: the page made writable
 *   MMIO read of the xAPIC       mmio: stage, guest-virtual and guest-physical address
 *   REP OUTSB on port 511h       port: refusal name; port.fw_cfg: stage, address, EXITINFO1
 *
 * A state object that is taken out of the record and made a file-scope
 * object again fails here: the value is then missing in A (MSR bank, retry
 * record), or the gate refuses A's own entry (dropped intercept).
 *
 * A last run is B's, as vCPU 1 of a board of two: CPUID leaf 1 must give it
 * APIC ID 1 and a count of 2 (EBX 01020800h), and RDMSR 1Bh FEE00800h,
 * without the BSC bit (APM vol. 2 §16.3.1). The loop's handlers must hand
 * the exit's own vCPU index and the board's count to both.
 *
 * Then B writes values the board refuses or cuts: a non-canonical FS.base
 * must put one #GP(0) into B's VMCB at the unchanged RIP and leave B's
 * FS.base alone, and DR6 and DR7 written outside 64-bit code must take the
 * low 32 bits. A, its VMCB and its register frame must stay as they were.
 *
 * Needs the staged build inputs (see the harness). From the checkout root:
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /Ibuild\tools\edk2\MdePkg\Include
 *    /Ibuild\tools\edk2\MdePkg\Include\X64 /Ibuild\stock-uefi-debug
 *    lab\tests\stock_vcpu_state_test.c
 * Add /DHV_BUILD_DEBUG=0 for the record shapes of the release image.
 */
#include "stock_vcpu_harness.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n%s",__LINE__,#e,harness_serial); return 1; } } while (0)

static _Alignas(4096) UINT8 arena_a_bytes[(size_t)W01Flash*W01Page];
static StockArena *const arena_a=(StockArena *)arena_a_bytes; /* the board's control arena; A's register frame is its page Code */
static _Alignas(4096) UINT8 vmcb_a[EFI_PAGE_SIZE];             /* A's VMCB */
static _Alignas(4096) UINT8 arena_b[Pages*EFI_PAGE_SIZE];      /* B's VMCB (first page) and register frame */
static StockBoard board;
static StockCpu cpu;
static StockVcpu a, b;

enum { Vector=0x51 };            /* fixed interrupt A's local APIC holds pending */
#define RIP0 0xfffff80000001000ull
#define SPURIOUS_GPA 0x300010ull /* DRAM the cold nested table maps: a not-present fault there is spurious */
static unsigned exception_vector; /* an intercepted exception without special handling, chosen in main */

static void set(UINT8 *vmcb, UINT64 *frame, unsigned reg, UINT64 value) { *stock_cpu_gpr(vmcb,frame,reg)=value; }
static void virq_taken_cpuid0(UINT8 *vmcb, UINT64 *frame)
{
    FIELD(UINT32,IntControl)&=~(1u<<8); /* the processor took the virtual interrupt: V_IRQ is clear */
    set(vmcb,frame,0,0);
}
static void wrmsr_tsc(UINT8 *vmcb, UINT64 *frame) { set(vmcb,frame,1,0x10); set(vmcb,frame,0,0x1000); set(vmcb,frame,2,0); }
static void wrmsr_aux(UINT8 *vmcb, UINT64 *frame) { set(vmcb,frame,1,0xc0000103u); set(vmcb,frame,0,0x77); set(vmcb,frame,2,0); }
static void rdmsr_aux(UINT8 *vmcb, UINT64 *frame) { set(vmcb,frame,1,0xc0000103u); set(vmcb,frame,0,0); set(vmcb,frame,2,0); }
static void cr4_value(UINT8 *vmcb, UINT64 *frame) { set(vmcb,frame,3,0x6b8); }
static void dr6_value(UINT8 *vmcb, UINT64 *frame) { set(vmcb,frame,3,0xffff4ff0u); }
static void cpuid0(UINT8 *vmcb, UINT64 *frame) { set(vmcb,frame,0,0); }

enum { ExitCpuidIrq, ExitWrTsc, ExitWrAux, ExitRdAux, ExitCr4, ExitDr6, ExitException, ExitNpf, ExitCpuid, Exits };
static HarnessExit script[Exits]={
    [ExitCpuidIrq]={0x72,0,0,2,virq_taken_cpuid0},
    [ExitWrTsc]={0x7c,1,0,2,wrmsr_tsc},
    [ExitWrAux]={0x7c,1,0,2,wrmsr_aux},
    [ExitRdAux]={0x7c,0,0,2,rdmsr_aux},
    [ExitCr4]={0x14,(1ull<<63)|3,0,3,cr4_value},
    [ExitDr6]={0x36,3,0,3,dr6_value},
    [ExitException]={0,0,0,0,0}, /* code 40h + exception_vector, set in main */
    [ExitNpf]={0x400,(1ull<<32)|4,SPURIOUS_GPA,0,0},
    [ExitCpuid]={0x72,0,0,2,cpuid0},
};

/* What each entry of A ran with. */
static struct {
    unsigned wrong_pointers, b_refused;
    UINT64 rax_after_rdmsr;
    unsigned inject_vec_after_exception; UINT32 eventinj_after_exception, exceptions_after_exception;
    UINT8 virq_first;
} seen;
static void entry(unsigned n)
{
    UINT8 *vmcb=a.vmcb;
    if (harness_seen.vmcb_pa!=(UINTN)a.vmcb || harness_seen.frame!=a.frame ||
        harness_seen.ext_host_pa!=(UINTN)cpu.ext_host || harness_seen.banks!=cpu.banks) ++seen.wrong_pointers;
    if (!stock_cpu_controls_ready(b.vmcb,arena_a,HarnessVector5,&b.events,b.inject_vec)) ++seen.b_refused;
    if (n==0) seen.virq_first=(FIELD(UINT32,IntControl)>>8)&1;
    if (n==ExitRdAux+1) seen.rax_after_rdmsr=FIELD(UINT64,Rax);
    if (n==ExitException+1) {
        seen.inject_vec_after_exception=a.inject_vec;
        seen.eventinj_after_exception=FIELD(UINT32,0xa8);
        seen.exceptions_after_exception=FIELD(UINT32,Exceptions);
    }
}

/** Copy into `before` what a run of `v` may change in the board: the latest
 * clock sample and, with the hold record, who took the board lock last and
 * when. The time of the first take is set once.
 * @return 0 if the hold record is not that of a run of `v`. */
static int board_moved_on(StockBoard *before, const StockBoard *now, const StockVcpu *v)
{
    before->clock.floor=now->clock.floor;
#if STOCK_HOLD_LINES
    if (now->holder!=v || !now->hold_epoch || now->hold_from<now->hold_epoch) return 0;
    before->holder=now->holder; before->hold_from=now->hold_from;
    if (!before->hold_epoch) before->hold_epoch=now->hold_epoch;
#else
    (void)v;
#endif
    return 1;
}

/* B as the run loop would make it before its first entry, on a VMCB of its own. */
static int cold_b(void)
{
    UINT8 *vmcb=arena_b;
    memset(arena_b,0,sizeof arena_b);
    FIELD(UINT32,Cs+4)=0xffffffffu; FIELD(UINT64,GuestEfer)=SVME; FIELD(UINT64,Cr0)=0x60000010u;
    FIELD(UINT64,Dr7)=0x400; FIELD(UINT64,Flags)=2;
    FIELD(UINT64,IopmPa)=(UINTN)arena_a+Iopm*EFI_PAGE_SIZE; FIELD(UINT64,MsrpmPa)=(UINTN)arena_a+Msrpm*EFI_PAGE_SIZE;
    FIELD(UINT64,NpEnable)=1; FIELD(UINT32,Asid)=1; FIELD(UINT32,IntControl)=1u<<24;
    if (!stock_cpu_controls(vmcb,arena_a,HarnessVector5)) return 1;
    stock_vcpu_cold_first(&b,(StockArena *)arena_b); /* B's two pages are numbered as an arena's */
    stock_event_init(&b.events,HARNESS_FEATURES);
    return !stock_policy_vectors(HarnessVector5,b.policy);
}

/* ---- the second run ---- */
#define EXEC_GPA 0x600000ull         /* a DRAM page the lazy execute owner takes */
#define APIC_VERSION_VA 0xfee00030ull
#define OUTSB_SOURCE 0x5000ull
#define OUTSB_INFO1 0x05110e1cull    /* REP OUTSB DS:RSI, port 511h, 64-bit addressing */
/* The lazy owner's leaf back to writable and not executable, so that the same
 * page is admitted a second time. */
static void exec_fault_again(UINT8 *vmcb, UINT64 *frame)
{
    (void)vmcb; (void)frame;
    const UINT64 ti=stock_dxe_window_find(EXEC_GPA&~0x1fffffull);
    if (ti) w01_table(arena_a,ti)[(EXEC_GPA>>12)&511]=(stock_ram.backing_pa+EXEC_GPA)|W01_NX|7ull;
}
static void mmio_read(UINT8 *vmcb, UINT64 *frame)
{
    FIELD(UINT64,Cr3)=0x1000;
    FIELD(UINT8,0xd0)=2; FIELD(UINT8,0xd1)=0x8b; FIELD(UINT8,0xd2)=0x03; /* MOV EAX,[RBX] */
    set(vmcb,frame,3,APIC_VERSION_VA);
}
static void outsb(UINT8 *vmcb, UINT64 *frame) { set(vmcb,frame,1,1); set(vmcb,frame,2,0x511); set(vmcb,frame,6,OUTSB_SOURCE); }

enum { ExitExec, ExitWrite, ExitExecAgain, ExitMmio, ExitOutsb, SecondExits };
static const HarnessExit second[SecondExits]={
    [ExitExec]={0x400,(1ull<<32)|0x15,EXEC_GPA,0,0},
    [ExitWrite]={0x400,(1ull<<32)|0x7,EXEC_GPA,0,0},
    [ExitExecAgain]={0x400,(1ull<<32)|0x15,EXEC_GPA,0,exec_fault_again},
    [ExitMmio]={0x400,(1ull<<32)|0x4,APIC_VERSION_VA,0,mmio_read},
    [ExitOutsb]={0x7b,OUTSB_INFO1,RIP0+20,2,outsb}, /* EXITINFO2: the RIP behind it */
};

/* A breakpoint enabled in DR7: the lazy execute owner refuses such a guest at
 * its first check. */
static void dr7_enabled(UINT8 *vmcb, UINT64 *frame) { (void)frame; FIELD(UINT64,Dr7)=0x401; }
static const HarnessExit third[1]={{0x400,(1ull<<32)|0x15,EXEC_GPA+0x1000,0,dr7_enabled}};

/* A read of the legacy hole, absent from the cold map. */
static const HarnessExit fourth[1]={{0x400,(1ull<<32)|0x4,Q35_PC_HOLE_START,0,0}};

/* What vCPU 1 of 2 reads about itself. */
static void cpuid1(UINT8 *vmcb, UINT64 *frame) { set(vmcb,frame,0,1); }
static void rdmsr_apic_base(UINT8 *vmcb, UINT64 *frame) { set(vmcb,frame,1,0x1b); set(vmcb,frame,0,0); set(vmcb,frame,2,~0ull); }
static const HarnessExit fifth[2]={{0x72,0,0,2,cpuid1},{0x7c,0,0,2,rdmsr_apic_base}};

/* Values the board refuses or cuts, written by vCPU 1. */
#define FS_KEPT UINT64_C(0x0000123456789000)
#define FS_REFUSED UINT64_C(0x0000800000000000) /* bit 47 set, bits 63:48 clear: not canonical */
static void wrmsr_fs(UINT8 *vmcb, UINT64 *frame, UINT64 value)
{
    set(vmcb,frame,1,0xc0000100u); set(vmcb,frame,0,(UINT32)value); set(vmcb,frame,2,value>>32);
}
static void wrmsr_fs_kept(UINT8 *vmcb, UINT64 *frame) { wrmsr_fs(vmcb,frame,FS_KEPT); }
static void wrmsr_fs_refused(UINT8 *vmcb, UINT64 *frame) { wrmsr_fs(vmcb,frame,FS_REFUSED); }
static void dr6_upper(UINT8 *vmcb, UINT64 *frame) { set(vmcb,frame,3,UINT64_C(0xffffffffffff4ff0)); }
static void dr7_upper(UINT8 *vmcb, UINT64 *frame) { set(vmcb,frame,3,UINT64_C(0xffffffff00002400)); }
static const HarnessExit sixth[4]={{0x7c,1,0,2,wrmsr_fs_kept},{0x7c,1,0,2,wrmsr_fs_refused},{0x36,3,0,3,dr6_upper},{0x37,3,0,3,dr7_upper}};
static struct { UINT64 rip_before, rip_after, eventinj, fs; unsigned inject_vec; } refused;
static void entry_b(unsigned n)
{
    UINT8 *vmcb=b.vmcb;
    if (n==1) refused.rip_before=FIELD(UINT64,Rip);
    if (n==2) {
        refused.rip_after=FIELD(UINT64,Rip); refused.eventinj=FIELD(UINT64,0xa8);
        refused.fs=FIELD(UINT64,0x448); refused.inject_vec=b.inject_vec;
    }
}

int main(void)
{
    for (unsigned n=0;n<32 && !exception_vector;++n)
        if ((STOCK_POLICY_VECTOR2>>n&1) && n!=1 && n!=2 && n!=3 && n!=4 && n!=14) exception_vector=n;
    CHECK(exception_vector);
    script[ExitException].exitcode=0x40u+exception_vector;

    CHECK(!harness_arena_cold(vmcb_a,arena_a) && !cold_b());
    stock_cpu_bind_first(&cpu,arena_a,HarnessXstateBytes,harness_xcr0);
    stock_vcpu_cold_first(&a,arena_a);
    a.vmcb=vmcb_a; /* not arena page Vmcb, where the first vCPU of the image has it */
    stock_board_cold(&board,arena_a,HARNESS_FEATURES,HarnessVector5,1,harness_records,&cpu.clock);
    CHECK(a.vmcb!=b.vmcb && a.frame!=b.frame);
    CHECK(stock_cpu_controls_ready(b.vmcb,arena_a,HarnessVector5,&b.events,b.inject_vec));

    static StockVcpu b_before; static UINT8 arena_b_before[sizeof arena_b];
    b_before=b; memcpy(arena_b_before,arena_b,sizeof arena_b);

    /* xAPIC register file, directly, on A's local APIC: enable, then a self
     * IPI that leaves the vector requested. */
    { uint32_t value=0x1ff;
      CHECK(stock_pei_mmio(&board.ports,&a.apic,STOCK_APIC_BASE+0xf0,4,0,&value) && a.apic.svr==0x1ff);
      value=0x40000u|Vector;
      CHECK(stock_pei_mmio(&board.ports,&a.apic,STOCK_APIC_BASE+0x300,4,0,&value));
      CHECK(a.apic.irr[Vector>>5]==1u<<(Vector&31) && stock_apic_pending(&a.apic)==Vector); }
    CHECK(!memcmp(&b,&b_before,sizeof b));

    static StockBoard board_before; board_before=board;
    const UINT64 exits_before=stock_wire_stats.exits;
    harness_on_entry=entry;
    const char *stop=harness_run(&board,&cpu,&a,script,Exits);
    UINT8 *vmcb=a.vmcb;
    CHECK(stop && !strcmp(stop,"INVALID VMCB")); /* the script ran to its end: no exit was refused */
    CHECK(harness_entries==Exits+1 && a.run.entries==Exits+1 && a.run.exitcode==~0ull);
    CHECK(!seen.wrong_pointers);

    /* A holds what its exits left. */
    CHECK(seen.virq_first && !a.apic.irr[Vector>>5] && a.apic.isr[Vector>>5]==1u<<(Vector&31));
    CHECK(a.msr.slot[StockMsrSlotTscBias]==0x1000ull-(UINT64)(ExitWrTsc+1)*7*25);
    CHECK(a.msr.slot[StockMsrSlotTscAux]==0x77 && seen.rax_after_rdmsr==0x77);
    CHECK(FIELD(UINT64,Cr4)==0x6b8 && FIELD(UINT64,Dr6)==0xffff4ff0u);
    CHECK(seen.inject_vec_after_exception==exception_vector);
    CHECK((seen.eventinj_after_exception&0x800007ffu)==(0x80000000u|(3u<<8)|exception_vector));
    CHECK(seen.exceptions_after_exception==(STOCK_POLICY_VECTOR2&~(1u<<exception_vector)));
    CHECK(a.inject_vec==0xffffffffu && FIELD(UINT32,Exceptions)==STOCK_POLICY_VECTOR2); /* restored after that one entry */
    CHECK(a.npf_retry.pending==1 && a.npf_retry.gpa==SPURIOUS_GPA && a.npf_retry.rip==RIP0+2+2+2+2+3+3); /* RIP behind the six retired instructions */
    CHECK(FIELD(UINT64,Rip)==RIP0+2+2+2+2+3+3+2);
    CHECK(a.policy[0]==STOCK_POLICY_VECTOR0 && a.policy[3]==STOCK_POLICY_VECTOR3 && a.policy[5]==HarnessVector5);
    CHECK(a.events.features==HARNESS_FEATURES && !a.events.queued);
#if HV_DBG_EVENT
    CHECK(a.events.injected==1);
    /* RIP has no translation here: the line gives no address and no bytes. */
    { const char *line=strstr(harness_serial,"HV:EXC="), *gpa=line ? strstr(line,":GPA=FFFFFFFFFFFFFFFF:RFL=") : 0;
      const char *end=line ? strstr(line,"\r\n") : 0, *bytes=line ? strstr(line,":B=") : 0;
      CHECK(gpa && end && gpa<end && (!bytes || bytes>end)); }
#endif
#if HV_DBG_COUNTERS
    CHECK(a.run.npf==1 && a.run.io==0);
#endif
#if HV_WITH_EXIT_PROFILE
    CHECK(a.xprof.live.kind[stock_xprof_kind(0x72)].count==2 &&
          a.xprof.live.kind[stock_xprof_kind(0x7c)].count==3 &&
          a.xprof.live.kind[stock_xprof_kind(0x400)].count==1);
#endif

    /* B: not one byte. */
    CHECK(!memcmp(&b,&b_before,sizeof b));
    CHECK(!memcmp(arena_b,arena_b_before,sizeof arena_b));
    CHECK(!seen.b_refused && stock_cpu_controls_ready(b.vmcb,arena_a,HarnessVector5,&b.events,b.inject_vec));
    CHECK(b.inject_vec==0xffffffffu && !b.npf_retry.pending && !b.msr.slot[StockMsrSlotTscBias] && !b.run.entries);

    /* The board: the latest clock sample (one read per exit), the hold record and nothing else. */
    CHECK(board.clock.floor==board_before.clock.floor+(UINT64)(Exits+1)*7 && board.clock.epoch==board_before.clock.epoch);
    CHECK(cpu.clock.last_raw==board.clock.floor);
    CHECK(board_moved_on(&board_before,&board,&a));
    CHECK(!memcmp(&board,&board_before,sizeof board));
    CHECK(stock_wire_stats.exits==exits_before+Exits+1); /* the board's exit total, outside the record */
    CHECK(harness_ramfb_ports==&board.ports);
    /* ---- the second run: guest tables at 1000h..3FFFh map 0..2 MiB and the
     * 1 GiB that holds the xAPIC, both identity. ---- */
    { UINT8 *low=harness_ram(0x1000,0x5000);
      CHECK(low && harness_ram(EXEC_GPA,0x200000));
      UINT64 *pml4=(UINT64 *)low, *pdpt=(UINT64 *)(low+0x1000), *pd=(UINT64 *)(low+0x2000);
      pml4[0]=0x2000|3; pdpt[0]=0x3000|3; pdpt[3]=0xc0000000ull|0x83; pd[0]=0x83; }
    harness_on_entry=0;
    board_before=board;
    stop=harness_run(&board,&cpu,&a,second,SecondExits);
    CHECK(stop && !strcmp(stop,"IOIO REFUSED") && harness_entries==SecondExits);
    CHECK(a.last_ep==EXEC_GPA && a.rep==1);
    CHECK(strstr(harness_serial,"HV:REPEXE:P=0000000000600000:H=0000000000000003:"));
    CHECK(strstr(harness_serial,":LW=0000000000600000\r\n"));
    CHECK(a.lazy.write_last_page==EXEC_GPA && !a.lazy.stage && a.lazy.dbg_ti && a.lazy.dbg_pde);
    CHECK(a.lazy.dbg_cur==((stock_ram.backing_pa+EXEC_GPA)|W01_NX|7ull) && a.lazy.dbg_new==((stock_ram.backing_pa+EXEC_GPA)|5ull));
    CHECK(a.mmio.stage==3 && a.mmio.va==APIC_VERSION_VA && a.mmio.wgpa==APIC_VERSION_VA);
    CHECK(a.port.refusal && !strcmp(a.port.refusal,"IOIO FW_CFG STREAM"));
    CHECK(a.port.fw_cfg.stage==5 && a.port.fw_cfg.gpa==OUTSB_SOURCE && a.port.fw_cfg.expected==OUTSB_INFO1);
    CHECK(strstr(harness_serial,":ST=0000000000000005:") && strstr(harness_serial,":E=0000000005110E1C:") &&
          strstr(harness_serial,":WHY=IOIO FW_CFG STREAM\r\n"));
    CHECK(!memcmp(&b,&b_before,sizeof b));
    CHECK(!memcmp(arena_b,arena_b_before,sizeof arena_b));
    CHECK(board_moved_on(&board_before,&board,&a));
    CHECK(!memcmp(&board,&board_before,sizeof board));

    /* ---- the third run: a fetch fault the lazy execute owner refuses, so the
     * board stops and prints the reason the vCPU's record holds. ---- */
    stop=harness_run(&board,&cpu,&a,third,1);
    CHECK(stop && !strcmp(stop,"NESTED PAGE FAULT") && harness_entries==1);
    CHECK(a.lazy.stage==1 && !a.mmio.stage && !a.mmio.va && !a.mmio.wgpa);
    CHECK(strstr(harness_serial,":MST=0000000000000000:") && strstr(harness_serial,":LZ=0000000000000001:"));
    CHECK(!memcmp(&b,&b_before,sizeof b));

    /* ---- the fourth run ---- */
    stop=harness_run(&board,&cpu,&a,fourth,1);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2); /* the exit was served */
    CHECK(w01_table(arena_a,W01PtRam)[Q35_PC_HOLE_START/W01Page]==
          ((stock_ram.backing_pa+Q35_PC_HOLE_START)|W01_NX|7ull));
    CHECK(harness_poison_kept(arena_a));

    /* ---- the fifth run: B is vCPU 1 of 2. ---- */
    b.index=1; b.apic.id=1; board.ports.vcpus=2; board.router.count=2;
    stop=harness_run(&board,&cpu,&b,fifth,2);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==3); /* both exits retired */
    vmcb=b.vmcb;
    CHECK(*stock_cpu_gpr(vmcb,b.frame,3)==0x01020800u); /* CPUID leaf 1 EBX; RDMSR leaves RBX */
    /* APIC_BASE in EDX:EAX. B is not in 64-bit code: only the low halves are
     * written, and EDX held ones before the exit. */
    CHECK(*stock_cpu_gpr(vmcb,b.frame,0)==0xfee00800u && !(UINT32)*stock_cpu_gpr(vmcb,b.frame,2));
    CHECK(harness_poison_kept(arena_a));

    /* ---- the sixth run: B's refused and cut values. ---- */
    { static StockVcpu a_before; static UINT8 vmcb_a_before[sizeof vmcb_a]; UINT64 frame_a_before[14];
      a_before=a; memcpy(vmcb_a_before,vmcb_a,sizeof vmcb_a); memcpy(frame_a_before,a.frame,sizeof frame_a_before);
      harness_on_entry=entry_b;
      stop=harness_run(&board,&cpu,&b,sixth,4);
      harness_on_entry=0;
      CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==5); /* no exit was refused */
      CHECK(refused.eventinj==UINT64_C(0x8000030d) && refused.rip_after==refused.rip_before); /* #GP; B is in real mode: no error code */
      CHECK(refused.fs==FS_KEPT && FIELD(UINT64,0x448)==FS_KEPT);
      CHECK(refused.inject_vec==((STOCK_POLICY_VECTOR2>>13&1) ? 13u : 0xffffffffu));
      CHECK(FIELD(UINT64,Dr6)==0xffff4ff0u && FIELD(UINT64,Dr7)==0x2400);
      CHECK(!b.events.queued && b.inject_vec==0xffffffffu);
      CHECK(!memcmp(&a,&a_before,sizeof a) && !memcmp(vmcb_a,vmcb_a_before,sizeof vmcb_a));
      CHECK(!memcmp(a.frame,frame_a_before,sizeof frame_a_before) && harness_poison_kept(arena_a)); }

    printf("stock vcpu state: PASS (%u exits on vCPU A: local APIC, MSR bank, CR4, DR6, injected exception %u, retry record, run record; on a second run the repeat detector and the MMIO, port, fw_cfg and lazy-owner records; vCPU B, its VMCB and frame unchanged; board: clock sample only; then B as vCPU 1 of 2: CPUID, APIC_BASE, a refused FS.base, DR6 and DR7 outside 64-bit code)\n",
           (unsigned)Exits,exception_vector);
    return 0;
}
