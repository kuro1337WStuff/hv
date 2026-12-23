/* Host check of how the processors of a board come together
 * (firmware/stock_uefi.h with HV_STOCK_SMP = 2): stock_board_join() on the
 * first processor and StockSmpRunAp() on every other one, up to the first wait
 * and through a stop.
 *
 * Each processor is a fiber of its own on one thread, so every run is the
 * same. The first one gives the others a turn at each of its readings of the
 * reference counter; another one gives the turn back when it polls for its
 * release, reads the counter, sleeps or parks. Bring-up itself
 * (stock_smp_start) is stock_smp_join_test.c's: the records it leaves are
 * written here by hand. No guest instruction runs.
 *
 * Slot 1 was refused, so vCPU 1 is slot 2 and vCPU 2 is slot 3; the APIC IDs
 * are neither consecutive nor in slot order.
 *
 * Needs the staged build inputs (see the harness). From the checkout root:
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /Ibuild\tools\edk2\MdePkg\Include
 *    /Ibuild\tools\edk2\MdePkg\Include\X64 /Ibuild\stock-uefi-debug
 *    lab\tests\stock_run_join_test.c
 */
#define HV_STOCK_SMP 2
#include "stock_vcpu_harness.h"
__declspec(dllimport) void *__stdcall ConvertThreadToFiber(void *parameter);
__declspec(dllimport) void *__stdcall CreateFiber(size_t stack, void (__stdcall *entry)(void *), void *parameter);
__declspec(dllimport) void __stdcall DeleteFiber(void *fiber);
__declspec(dllimport) void __stdcall SwitchToFiber(void *fiber);

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)
enum { Slots=4, Most=255 }; /* Most: one processor more than a board has vCPUs */
enum { NotRun=0, Held, Polls, Asleep, Parked, InGuest };

static _Alignas(4096) UINT8 arena_bytes[(size_t)W01Flash*W01Page];
static StockArena *const arena=(StockArena *)arena_bytes;
static _Alignas(4096) UINT8 page0[EFI_PAGE_SIZE];
static _Alignas(4096) UINT32 apic_page[1024]; /* the local APIC's register page */
static StockSmpCpu records[Most];
static const UINT32 apic_ids[Slots]={4,9,20,7};
static UINT8 *block;

/* ---- the processors ---- */
static void *fiber[Most], *first;
static unsigned current;              /* slot of the processor that executes */
static int where[Most], absent[Most], nmi[Most];
static UINT64 apic_base[Most];        /* MSR 1Bh of each */
static unsigned sends[Most];          /* NMI messages by sender */
static void (*on_turn)(void);         /* before the others get a turn */

static void executes(unsigned s)
{
    current=s;
#if HV_FORCED_EXIT
    harness_processor=s;
#endif
}
static void give_back(int state) { where[current]=state; SwitchToFiber(first); }
static void turn(void)
{
    if (on_turn) on_turn();
    for (unsigned s=1;s<Most;++s) {
        if (absent[s]) continue;
        executes(s); SwitchToFiber(fiber[s]); executes(0);
    }
}
static int message_ready(void *ctx) { (void)ctx; return 1; }
static void message_send(void *ctx)
{
    ++sends[current];
    nmi[stock_board_smp.slot_of[(StockKickIpi *)ctx-stock_board_smp.ipi]]=1;
}
static const StockKickOps test_ops={message_ready,message_send};
static void at_clock(void)
{
    harness_clock+=1000;
    if (current) { give_back(Polls); return; }
    stock_board_smp.ops=test_ops; /* the build stored the ones that write a real ICR */
    turn();
}
static void at_sleep(void)
{
    while (!nmi[current]) give_back(Asleep);
    nmi[current]=0; harness_nmi_pending=1;
}
static void at_park(void) { while (current) give_back(Parked); }
static UINT64 at_msr(unsigned index) { return index==STOCK_SMP_APIC_BASE_MSR ? apic_base[current] : 0; }
static void __stdcall processor(void *parameter)
{
    const UINTN slot=(UINTN)parameter;
    while (!records[slot].join) give_back(Held);
    StockSmpRunAp(slot);
}

static int setup(void)
{
    on_turn=0; executes(0); harness_serial[0]=0; harness_nmi_pending=0; StockNmiBoardStop=0;
    harness_on_entry=0; harness_on_ramfb=0; harness_board=0; harness_script=0; harness_exits=0; harness_entries=0;
    harness_on_clock=0; harness_on_sleep=at_sleep; harness_on_park=at_park; harness_on_msr=at_msr;
    if (harness_arena_cold(page0,arena)) return 0;
    const size_t each=(size_t)StockSmpCpuPages*EFI_PAGE_SIZE;
    if (!block) block=VirtualAlloc(0,Most*each,HARNESS_MEM_RESERVE|HARNESS_MEM_COMMIT,HARNESS_PAGE_READWRITE);
    if (!block) return 0;
    memset(block,0,Slots*each); /* only one_too_many(), which runs once, uses the rest */
    memset(&stock_smp,0,sizeof stock_smp); memset(records,0,sizeof records);
    memset(&stock_board,0,sizeof stock_board); memset(&stock_board_smp,0,sizeof stock_board_smp);
#if HV_WITH_EXIT_PROFILE
    memset(&stock_xprof_latch,0,sizeof stock_xprof_latch);
#endif
    stock_smp.cpu=records; stock_smp.cpus=Slots; stock_smp.block=(UINTN)block;
    stock_smp.xsave_bytes=HarnessXstateBytes; stock_smp.xcr0=harness_xcr0;
    for (unsigned s=0;s<Slots;++s) {
        records[s].apic_id=apic_ids[s]; records[s].state=StockSmpDone;
        records[s].verdict=s==1 ? StockSmpSvmDisabled : StockSmpAdmitted; records[s].pass=s!=1;
        apic_base[s]=(UINTN)apic_page|(s ? 0x800u : 0x900u);
        where[s]=NotRun; absent[s]=0; nmi[s]=0; sends[s]=0;
        if (fiber[s]) DeleteFiber(fiber[s]);
        fiber[s]=s ? CreateFiber(0,processor,(void *)(UINTN)s) : 0;
    }
    for (unsigned s=Slots;s<Most;++s) absent[s]=1;
    stock_cpu_bind_first(&stock_bsp,arena,HarnessXstateBytes,harness_xcr0);
#if HV_FORCED_EXIT /* as run_standalone_l2: before the join. The others do it in StockSmpRunAp */
    if (harness_fexit_start(&stock_bsp)) return 0;
#endif
    stock_vcpu_cold_first(&stock_vcpu0,arena);
    stock_vcpu0.vmcb=page0;
    harness_on_clock=at_clock;
    return 1;
}
static const char *join(UINT32 vector5)
{
    return stock_board_join(&stock_board,&stock_bsp,&stock_vcpu0,arena,HARNESS_FEATURES,vector5);
}
static const char *run_first(void) { return stock_run_vcpu(&stock_board,&stock_bsp,&stock_vcpu0); }
static int lock_is_free(void) { return stock_board.lock.next==stock_board.lock.serving; }
/* A debug image also prints the event gates of vCPU 0. */
static int said(const char *text) { return strstr(harness_serial,text)!=0; }
static unsigned times(const char *text)
{
    unsigned n=0;
    for (const char *p=harness_serial;(p=strstr(p,text))!=0;++p) ++n;
    return n;
}

#if HV_FORCED_EXIT
/** Whether a line with this start has this end. */
static int line_of(const char *start, const char *end)
{
    const size_t n=strlen(end);
    for (const char *p=harness_serial;(p=strstr(p,start))!=0;++p) {
        const char *eol=strstr(p,"\r\n");
        if (eol && (size_t)(eol-p)>=n && !memcmp(eol-n,end,n)) return 1;
    }
    return 0;
}
#define VCPU1 ":VCPU=0000000000000001"
#define VCPU2 ":VCPU=0000000000000002"
/* After the stop of a board whose processors all set their timers up: each is
 * retired, and the first processor alone has printed for all. */
static int timers_retired(void)
{
    for (unsigned s=2;s<4;++s)
        CHECK(!harness_apics[s].reg[StockFexitInitialCount/16] && (harness_apics[s].reg[StockFexitTimerLvt/16]&0x10000u));
    CHECK(times("HV:FEXIT:SETUP:")==(HV_DBG_BOOT ? 3u : 0u) && times("HV:FEXIT:ON:")==(HV_DBG_BOOT ? 3u : 0u));
    CHECK(line_of("HV:FEXIT:ON:",VCPU1)==HV_DBG_BOOT && line_of("HV:FEXIT:ON:",VCPU2)==HV_DBG_BOOT);
    CHECK(times("HV:FEXIT:TOTAL:")==(HV_DBG_COUNTERS ? 2u : 0u));
    CHECK(line_of("HV:FEXIT:TOTAL:",VCPU1)==HV_DBG_COUNTERS && line_of("HV:FEXIT:TOTAL:",VCPU2)==HV_DBG_COUNTERS);
    return 0;
}
/* The timer of one processor never counts down: the board stops by that name
 * before an entry, says how far the test came and has no totals for it. */
static int timer_refused(void)
{
    CHECK(setup());
    harness_apics[3].refuse=1;
    const char *joined=join(HarnessVector5);
    harness_apics[3].refuse=0;
    CHECK(!joined);
    const char *stop=run_first();
    CHECK(stop && !strcmp(stop,"HOST TIMER") && !harness_entries && stock_board.stop.vcpu==2);
    CHECK(where[2]==Parked && where[3]==Parked && !stock_board_smp.cpu[2]->kick_blocked);
    CHECK((harness_apics[3].reg[StockFexitTimerLvt/16]&0x10000u) && !harness_apics[3].reg[StockFexitInitialCount/16]);
    CHECK(times("HV:FEXIT:TEST:")==1 && line_of("HV:FEXIT:TEST:",VCPU2) && !line_of("HV:FEXIT:TOTAL:",VCPU2));
    return 0;
}
/* A processor that set its timer up and then does not answer the stop: its
 * record can still change, so it is named and gets no totals. */
static int silent_with_a_timer(void)
{
    CHECK(setup());
    CHECK(!join(HarnessVector5));
    absent[3]=1;
    const char *stop=run_first();
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && where[2]==Parked && where[3]==Asleep);
    CHECK(stock_board_smp.cpu[2]->fexit.installed && said("HV:SMP:STOP:SILENT=0000000000000003:MARK=0000000000000000\r\n"));
    CHECK(line_of("HV:FEXIT:TOTAL:",VCPU1)==HV_DBG_COUNTERS && !line_of("HV:FEXIT:TOTAL:",VCPU2));
    return 0;
}
#endif

/* Every processor that can run a vCPU ends in its first wait, and a stop of
 * the first one parks them all. */
static int all_join(void)
{
    CHECK(setup());
    CHECK(!join(HarnessVector5));
    CHECK(stock_board.smp==&stock_board_smp && stock_board_smp.count==3 && stock_board.ports.vcpus==3);
    CHECK(!records[1].join && where[1]==Held);
    for (unsigned k=1;k<3;++k) {
        const unsigned s=k+1;
        CHECK(records[s].join && records[s].arrived && where[s]==Asleep);
        CHECK(stock_board_smp.vcpu[k]->words.state==StockVcpuAsleep && stock_board_smp.cpu[k]->slot==s);
        CHECK(stock_board_smp.ipi[k].apic_id==apic_ids[s] && stock_board_smp.ipi[k].mmio==apic_page);
        CHECK(stock_board_smp.vcpu[k]->vmcb==stock_smp_page(s,StockSmpVmcb));
    }
    CHECK(stock_board_smp.ipi[0].apic_id==apic_ids[0] && lock_is_free() && !harness_entries);
    CHECK(said("HV:SMP:VCPUS=0000000000000003:ROSTER=0000000000000004:REFUSED=0000000000000001:SILENT=0000000000000000\r\n"
               "HV:SMP:VCPU=0000000000000000:CPU=0000000000000000:APIC=0000000000000004\r\n"
               "HV:SMP:VCPU=0000000000000001:CPU=0000000000000002:APIC=0000000000000014\r\n"
               "HV:SMP:VCPU=0000000000000002:CPU=0000000000000003:APIC=0000000000000007\r\n")==HV_DBG_BOOT);
    CHECK(times("HV:EVT:GATE:F=")==(unsigned)HV_DBG_EVENT); /* the board's, once */
    const char *stop=run_first();
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==1);
    CHECK(where[2]==Parked && where[3]==Parked && sends[0]==2 && !said("HV:SMP:STOP") && !said("HV:STOCK:STOP"));
    CHECK(said("HV:SMP:RUN:VCPU=0000000000000002:ENTRIES=0000000000000000:SENT=0000000000000001:TAKEN=0000000000000001:"
               "PENDING=0000000000000000:REFAULTS=0000000000000000\r\n")==HV_DBG_BOOT);
#if HV_FORCED_EXIT
    CHECK(!timers_retired());
#endif
    return 0;
}

/* Two guests at once, each in its own processor's loop: vCPU 0 starts vCPU 1
 * with INIT and STARTUP and then executes a page for the first time, while the
 * guest of vCPU 1 runs and nothing but a kick ends it. */
#define FirstExec UINT64_C(0x600000)
static struct { UINT64 cs_base, seen, epoch; UINT8 flush; } second_entry[2];
static unsigned first_entries, second_entries;
static UINT32 message;
static void send_message(UINT8 *vmcb, UINT64 *frame) /* mov [rbx], eax */
{
    stock_vcpu0.apic.icr_high=1u<<24;
    *stock_cpu_gpr(vmcb,frame,3)=STOCK_APIC_BASE+0x300; FIELD(UINT64,Rax)=message;
    FIELD(UINT8,0xd0)=2; FIELD(UINT8,0xd1)=0x89; FIELD(UINT8,0xd2)=0x03;
}
static void two_guests(unsigned n)
{
    static HarnessExit exits[64];
    HarnessExit next={~0ull,0,0,0,0};
    if (n>=64) { fprintf(stderr,"the guests never end\n"); exit(1); }
    if (current) {
        UINT8 *vmcb=stock_board_smp.vcpu[current-1]->vmcb;
        if (second_entries<2) {
            second_entry[second_entries].cs_base=FIELD(UINT64,Cs+8);
            second_entry[second_entries].flush=FIELD(UINT8,TlbControl);
            second_entry[second_entries].seen=stock_board_smp.vcpu[current-1]->flush_seen;
            second_entry[second_entries].epoch=stock_board_smp.shoot.epoch;
        }
        ++second_entries;
        while (!nmi[current]) give_back(InGuest);
        nmi[current]=0; harness_nmi_pending=1; next.exitcode=0x61;
    } else {
        const unsigned step=first_entries++;
        if (step<2) {
            message=step ? 0x4609 : 0x4500;
            next.exitcode=0x400; next.info1=(UINT64_C(1)<<32)|6; next.info2=STOCK_APIC_BASE+0x300; next.prepare=send_message;
        } else {
            for (unsigned i=0;i<100 && second_entries<step-1;++i) turn();
            if (step==2) { next.exitcode=0x400; next.info1=(UINT64_C(1)<<32)|0x15; next.info2=FirstExec; }
        }
    }
    exits[n]=next; harness_script=exits; harness_exits=n+1;
}
static int two_loops(void)
{
    CHECK(setup());
    { UINT8 *vmcb=page0;
      UINT64 *table=(UINT64 *)harness_ram(0x1000,0x3000);
      CHECK(table && harness_ram(FirstExec,EFI_PAGE_SIZE));
      memset(table,0,0x3000);
      table[0]=0x2003; table[512+3]=0x3003;
      table[1024+((STOCK_APIC_BASE>>21)&511)]=(STOCK_APIC_BASE&~UINT64_C(0x1fffff))|0x83;
      FIELD(UINT64,Cr3)=0x1000; }
    first_entries=second_entries=0; memset(second_entry,0,sizeof second_entry);
    harness_on_entry=two_guests;
    CHECK(!join(HarnessVector5));
    const char *stop=run_first();
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && first_entries==4 && second_entries==2);
    CHECK(second_entry[0].cs_base==0x9000 && second_entry[0].flush && !second_entry[0].epoch);
    CHECK(second_entry[1].flush && second_entry[1].seen==1 && second_entry[1].epoch==1);
    CHECK(stock_board_smp.changed_by==0 && !stock_board_smp.editor && where[2]==Parked && where[3]==Parked);
    CHECK(stock_board_smp.cpu[1]->kick.sent==stock_board_smp.cpu[1]->kick.taken && !stock_board_smp.cpu[1]->kick.pending);
    /* The stop ends vCPU 1's second run: that exit is not handled, nor counted. */
    CHECK(!stock_board_smp.vcpu[2]->run.entries && stock_board_smp.vcpu[1]->run.entries==1);
    CHECK(!said("HV:XPROF:NOBOARD")); /* the profile has every vCPU's timeline before the first entry */
    return 0;
}

/* Somebody holds the board lock while the released processors want it for
 * their first wait: none has arrived until it is in that wait. */
static StockBoardLockWaiter holder;
static unsigned turns, early;
static void hold_for_a_while(void)
{
    if (!records[2].join) return;
    if (!turns++) { stock_board_lock_draw(&stock_board.lock,&holder,0,0); return; }
    if (turns<=20) early+=records[2].arrived || records[3].arrived;
    if (turns==20) stock_board_lock_release(&stock_board.lock);
}
static int arrival_is_the_wait(void)
{
    CHECK(setup());
    turns=early=0; on_turn=hold_for_a_while;
    CHECK(!join(HarnessVector5));
    CHECK(turns>=20 && !early); /* both may arrive in the turn that frees the lock */
    CHECK(lock_is_free() && where[2]==Asleep && where[3]==Asleep);
    return 0;
}

/* A released processor that never arrives stops the board before the first
 * entry, by name; the others park. */
static int silent_processor(void)
{
    CHECK(setup());
    absent[3]=1; records[1].state=StockSmpAbandoned;
    const char *stop=join(HarnessVector5);
    CHECK(stop && !strcmp(stop,"PROCESSOR NO ANSWER") && !harness_entries && where[2]==Parked);
    CHECK(said("HV:SMP:STOP:NO ANSWER:CPU=0000000000000003:VCPU=0000000000000002:REQ="));
    CHECK(said("HV:SMP:STOP:SILENT=0000000000000003:MARK=0000000000000000\r\n"));
    CHECK(said("HV:SMP:VCPUS=0000000000000003:ROSTER=0000000000000004:REFUSED=0000000000000000:SILENT=0000000000000001\r\n")==HV_DBG_BOOT);
#if HV_FORCED_EXIT
    CHECK(said("HV:FEXIT:SETUP:STEP=0000000000000000" VCPU2 "\r\n")==HV_DBG_BOOT && !line_of("HV:FEXIT:TOTAL:",VCPU2));
#endif
    return 0;
}

/* A processor whose local APIC is reached in another way stops the board and
 * sends nothing with the tables' messages; the first one tells the rest. The
 * lower slot runs first: with it, the other one finds the board stopped before
 * its own first wait, and still counts as arrived and parked. */
static int other_apic(unsigned slot, UINT64 differs)
{
    CHECK(setup());
    apic_base[slot]^=differs;
    CHECK(!join(HarnessVector5));
    const char *stop=run_first();
    CHECK(stop && !strcmp(stop,"APIC MODE ROW") && !harness_entries && stock_board.stop.vcpu==slot-1);
    /* Slot 2 sleeps in its first wait when slot 3 stops. With the forced exit
     * it is still in its timer's setup then: nobody kicks a processor that is
     * not asleep or in the guest, and it finds the stop by itself. */
    CHECK(where[2]==Parked && where[3]==Parked && !sends[slot] && sends[0]==(slot==3 && !HV_FORCED_EXIT ? 1u : 0u));
    CHECK(!said("HV:SMP:STOP") && !said("HV:STOCK:STOP"));
    return 0;
}

/* A board that cannot be built still releases every bindable processor, and
 * each parks without a look at the board's tables. */
static int board_refused(void)
{
    CHECK(setup());
    const char *stop=join(0xffffffffu);
    CHECK(stop && !strcmp(stop,"EXIT TABLE INCOMPLETE") && !stock_board.smp && StockNmiBoardStop);
    CHECK(!said("HV:SMP:LEFTOUT:")); /* slot 1 was refused, but this board does not run */
    CHECK(where[2]==Held && where[3]==Held);
    turn();
    CHECK(where[1]==Held && where[2]==Parked && where[3]==Parked && !harness_entries);
    return 0;
}

/* Whether another processor was released when the line began: it prints too, so
 * the line would be cut. */
static int released_before_the_line;
static void at_uart(const char *s)
{
    if (strcmp(s,"HV:SMP:LEFTOUT:VCPUS=")) return;
    for (unsigned i=1;i<Slots;++i) released_before_the_line|=records[i].join!=0;
}
/* A processor without a vCPU is named in every image, whatever left it out, and
 * a board that uses all of them says nothing. */
static int left_out_is_said(void)
{
    static const char line[]="HV:SMP:LEFTOUT:";
    CHECK(setup()); /* slot 1 was refused */
    released_before_the_line=0; harness_on_uart=at_uart;
    const char *const joined=join(HarnessVector5);
    harness_on_uart=0;
    CHECK(!joined && !released_before_the_line && times(line)==1 && said("HV:SMP:LEFTOUT:VCPUS=0000000000000003:CPUS=0000000000000004\r\n"));
    CHECK(setup()); /* a silent one */
    records[1].verdict=StockSmpAdmitted; records[1].pass=1; records[2].state=StockSmpAbandoned;
    CHECK(!join(HarnessVector5) && times(line)==1 && said("HV:SMP:LEFTOUT:VCPUS=0000000000000003:CPUS=0000000000000004\r\n"));
    CHECK(setup()); /* all four run one */
    records[1].verdict=StockSmpAdmitted; records[1].pass=1;
    CHECK(!join(HarnessVector5) && stock_board_smp.count==4 && !said(line));
    CHECK(setup()); /* two more have an ID above 254, which the roster does not take */
    records[1].verdict=StockSmpAdmitted; records[1].pass=1; stock_smp.census.unaddressable=2;
    CHECK(!join(HarnessVector5) && times(line)==1 && said("HV:SMP:LEFTOUT:VCPUS=0000000000000004:CPUS=0000000000000006\r\n"));
    CHECK(setup()); /* bring-up is off */
    stock_smp.cpus=0; stock_smp.census.count=4; stock_smp.refusal="BSP NOT IN MADT";
    CHECK(!join(HarnessVector5) && !stock_board.smp && times(line)==1);
    CHECK(said("HV:SMP:LEFTOUT:VCPUS=0000000000000001:CPUS=0000000000000004:OFF=BSP NOT IN MADT\r\n"));
    CHECK(setup()); /* off, and the machine has one processor: nobody is left out */
    stock_smp.cpus=0; stock_smp.census.count=1; stock_smp.refusal="BSP NOT IN MADT";
    CHECK(!join(HarnessVector5) && !stock_board.smp && !said(line));
    CHECK(setup()); /* off before the tables were read: nobody knows */
    stock_smp.cpus=0; stock_smp.census.count=0; stock_smp.refusal="BSP NOT IN MADT";
    CHECK(!join(HarnessVector5) && !stock_board.smp && times(line)==1);
    CHECK(said("HV:SMP:LEFTOUT:VCPUS=0000000000000001:CPUS=0000000000000000:OFF=BSP NOT IN MADT\r\n"));
    CHECK(setup()); /* a machine with one processor */
    stock_smp.cpus=1; stock_smp.census.count=1;
    CHECK(!join(HarnessVector5) && !stock_board.smp && stock_board.ports.vcpus==1 && !said(line));
    return 0;
}

/* 255 processors can run a vCPU and a board has 254: the last one is released,
 * so that it does not poll for the rest of the boot, and parks; nobody waits
 * for it and the board says so. Slots 4 to 253 count as arrived from the start. */
static int one_too_many(void)
{
    const unsigned last=Most-1;
    CHECK(setup());
    for (unsigned s=0;s<Most;++s) {
        records[s].apic_id=s; records[s].state=StockSmpDone; records[s].verdict=StockSmpAdmitted; records[s].pass=1;
        records[s].arrived=s>=Slots && s!=last;
    }
    apic_base[last]=(UINTN)apic_page|0x800u; where[last]=NotRun; absent[last]=0;
    fiber[last]=CreateFiber(0,processor,(void *)(UINTN)last);
    stock_smp.cpus=Most;
    CHECK(!join(HarnessVector5) && stock_board_smp.count==254 && stock_board_smp.slot_of[253]==253);
    CHECK(stock_board.ports.vcpus==254 && stock_board.router.count==254); /* what the guest's ACPI tables and CPUID are made from */
    CHECK(records[last].join && where[last]==Parked && where[1]==Asleep && where[2]==Asleep && where[3]==Asleep);
    CHECK(times("HV:SMP:LEFTOUT:")==1 && said("HV:SMP:LEFTOUT:VCPUS=00000000000000FE:CPUS=00000000000000FF\r\n"));
    DeleteFiber(fiber[last]); fiber[last]=0;
    return 0;
}

/* Bring-up is off on a machine with one processor: one vCPU, no tables, and the run is the one-vCPU run. */
static int alone(void)
{
    CHECK(setup());
    stock_smp.cpus=0; stock_smp.census.count=1; stock_smp.refusal="BSP NOT IN MADT";
    CHECK(!join(HarnessVector5) && !stock_board.smp && stock_board.ports.vcpus==1);
    const char *stop=run_first();
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==1 && !StockNmiBoardStop && where[2]==Held);
    CHECK(!said("HV:SMP") && times("HV:EVT:GATE:F=")==(unsigned)HV_DBG_EVENT);
    return 0;
}

int main(void)
{
    first=ConvertThreadToFiber(0);
    CHECK(!all_join());
    CHECK(!two_loops());
    CHECK(!arrival_is_the_wait());
    CHECK(!silent_processor());
#if HV_FORCED_EXIT
    CHECK(!timer_refused());
    CHECK(!silent_with_a_timer());
#endif
    CHECK(!other_apic(3,0x400));
    CHECK(!other_apic(3,0x1000));
    CHECK(!other_apic(2,0x400));
    CHECK(!board_refused());
    CHECK(!alone());
    CHECK(!left_out_is_said());
    CHECK(!one_too_many());
    puts("stock run join: PASS (every bindable processor released and in its first wait, none counted before it; a silent one and one with another APIC mode or base stop by name before an entry; a refused board parks them; one vCPU alone; the 255th processor parks and is said)");
    return 0;
}
