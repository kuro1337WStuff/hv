/* Host check of the rules of the stock board's run loop that involve what is
 * shared between processors: the board clock, the board lock, the board's one
 * stop and the vCPU's inbox.
 *
 * The firmware's own stock_board_cold() and stock_run_vcpu() run through the
 * scripted processor of stock_vcpu_harness.h. No guest instruction runs: what
 * the processor does between VMRUN and #VMEXIT is the script.
 *
 * Needs the staged build inputs (see the harness). From the checkout root:
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /Ibuild\tools\edk2\MdePkg\Include
 *    /Ibuild\tools\edk2\MdePkg\Include\X64 /Ibuild\stock-uefi-debug
 *    lab\tests\stock_run_loop_test.c
 */
#include "stock_vcpu_harness.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)

static _Alignas(4096) UINT8 arena_bytes[(size_t)W01Flash*W01Page];
static StockArena *const arena=(StockArena *)arena_bytes;
static _Alignas(4096) UINT8 page[EFI_PAGE_SIZE]; /* the vCPU's VMCB: no arena page */
static StockBoard board;
static StockCpu cpu;
static StockVcpu vcpu;

/* A cold board and vCPU, as run_standalone_l2 leaves them before the loop. */
static int fresh(void)
{
    harness_on_ramfb=0; harness_on_entry=0;
    if (harness_arena_cold(page,arena)) return 0;
    stock_cpu_bind_first(&cpu,arena,HarnessXstateBytes,harness_xcr0);
    stock_vcpu_cold_first(&vcpu,arena);
    vcpu.vmcb=page;
    harness_serial[0]=0;
    return !stock_board_cold(&board,arena,HARNESS_FEATURES,HarnessVector5,1,harness_records,&cpu.clock);
}

static void cpuid0(UINT8 *vmcb, UINT64 *frame) { *stock_cpu_gpr(vmcb,frame,0)=0; }
/* The reference counter reads one tick below what it read last. */
static void clock_back(UINT8 *vmcb, UINT64 *frame) { cpuid0(vmcb,frame); harness_clock-=8; }
/* A one-shot local APIC timer far enough ahead that the halted vCPU polls,
 * and a counter that has moved well past the epoch. */
static void halt_with_timer(UINT8 *vmcb, UINT64 *frame)
{
    (void)vmcb; (void)frame;
    vcpu.apic.svr=0x1ff; vcpu.apic.lvt=0x51; vcpu.apic.divide=0xb; vcpu.apic.initial=10000000;
    harness_clock+=5000;
}
/* Once: the next reading is below the previous one and above the epoch. */
static void step_back_once(void) { harness_on_ramfb=0; harness_clock-=1000; }

/* The board clock: what the guest and the devices read, and the stop when the
 * source runs backwards, at an exit and while the vCPU is halted. */
static int board_clock(void)
{
    UINT8 *vmcb=page;
    static const HarnessExit tsc[1]={{0x6e,0,0,2,0}};
    CHECK(fresh());
    const char *stop=harness_run(&board,&cpu,&vcpu,tsc,1);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2);
    /* One reading at the start, one per exit, 7 ticks apart; 25 TSC ticks per tick. */
    CHECK(FIELD(UINT64,Rax)==7*25 && !*stock_cpu_gpr(vmcb,vcpu.frame,2));
    CHECK(board.clock.floor-board.clock.epoch==14 && board.ports.elapsed_ns(board.ports.clock_context)==14*100);

    static const HarnessExit back[1]={{0x72,0,0,2,clock_back}};
    CHECK(fresh());
    const UINT64 rip=FIELD(UINT64,Rip);
    stop=harness_run(&board,&cpu,&vcpu,back,1);
    CHECK(stop && !strcmp(stop,"REFERENCE CLOCK") && harness_entries==1 && FIELD(UINT64,Rip)==rip);

    static const HarnessExit halt[1]={{0x78,0,0,1,halt_with_timer}};
    CHECK(fresh());
    harness_on_ramfb=step_back_once;
    stop=harness_run(&board,&cpu,&vcpu,halt,1);
    CHECK(stop && !strcmp(stop,"REFERENCE CLOCK") && harness_entries==1);
    CHECK(board.clock.floor>board.clock.epoch);
    return 0;
}

static unsigned lock_faults, lock_entries, lock_exits;
/* The lock is free while the guest runs ... */
static void free_at_entry(unsigned n) { (void)n; ++lock_entries; if (board.lock.next!=board.lock.serving) ++lock_faults; }
/* ... and held, under the vCPU's own number, in the host side of an exit. */
static void held_after_exit(void)
{
    ++lock_exits;
    if (board.lock.next!=board.lock.serving+1 ||
        stock_board_lock_holder(&board.lock,(uint32_t)board.lock.serving)!=vcpu.index) ++lock_faults;
}

/* The board lock around the guest, and the one stop of the board. */
static int lock_and_stop(void)
{
    static const HarnessExit script[3]={{0x72,0,0,2,cpuid0},{0x6e,0,0,2,0},{0x72,0,0,2,cpuid0}};
    CHECK(fresh());
    vcpu.index=3; board.ports.vcpus=4; board.router.count=4; /* vCPU 3 of 4: CPUID refuses a number outside the count */
    harness_on_entry=free_at_entry; harness_on_ramfb=held_after_exit;
    lock_faults=lock_entries=lock_exits=0;
    const UINT64 reads=harness_clock;
    const char *stop=harness_run(&board,&cpu,&vcpu,script,3);
    CHECK(stop && !strcmp(stop,"INVALID VMCB"));
    CHECK(lock_entries==4 && lock_exits==4 && !lock_faults);
    /* A free lock costs no reading of the reference counter: one per exit. */
    CHECK(harness_clock==reads+4*7);
    /* The loop left the lock free and recorded its stop. */
    CHECK(harness_lock_after.next==harness_lock_after.serving);
    /* One take to start and one after each VMRUN: nothing gives the lock up in between. */
    CHECK(harness_lock_after.next==1+(long)harness_entries);
    CHECK(harness_stop_after.raised && harness_stop_after.reason==stop && harness_stop_after.vcpu==3);

    /* A stop is taken once. */
    static StockBoardStop record;
    CHECK(!stock_board_stop_raised(&record));
    CHECK(stock_board_stop_claim(&record,"FIRST",1) && stock_board_stop_raised(&record));
    CHECK(!stock_board_stop_claim(&record,"SECOND",2) && !strcmp(record.reason,"FIRST") && record.vcpu==1);

    /* On a stopped board no guest is entered and the recorded reason stands. */
    CHECK(fresh());
    CHECK(stock_board_stop_claim(&board.stop,"OTHER PROCESSOR",5));
    stop=harness_run(&board,&cpu,&vcpu,script,3);
    CHECK(stop && !strcmp(stop,"OTHER PROCESSOR") && !harness_entries && harness_stop_after.vcpu==5);

    /* Claimed by another processor whose flag is not up yet: this one runs on
     * to its own terminal and reports the other's reason. */
    CHECK(fresh());
    board.stop.reason="WINNER";
    stop=harness_run(&board,&cpu,&vcpu,script,3);
    CHECK(stop && !strcmp(stop,"WINNER") && harness_entries==4 && !harness_stop_after.raised);
    return 0;
}

enum { Vector=0x51 };
static UINT8 armed_at_first_entry;
static void first_entry_vector(unsigned n)
{
    const UINT8 *vmcb=page;
    if (!n) armed_at_first_entry=(FIELD(UINT32,IntControl)&StockEvtVIrq) ? FIELD(UINT8,0x64) : 0;
}
/* While the guest runs: its processor takes the offered vector, and another
 * processor requests the same vector again. */
static void take_and_send(UINT8 *vmcb, UINT64 *frame)
{
    cpuid0(vmcb,frame);
    FIELD(UINT32,IntControl)&=~(UINT32)StockEvtVIrq;
    stock_smp_ipi_request(&board.router.vcpu[0],Vector);
}
static int bit(const uint32_t bank[8]) { return (bank[Vector>>5]>>(Vector&31))&1; }
/* Requested by another processor while the guest ran to its HLT. */
static void send_to_the_halting(UINT8 *vmcb, UINT64 *frame)
{
    (void)vmcb; (void)frame;
    stock_smp_ipi_request(&board.router.vcpu[0],Vector);
}

/* The inbox reaches the IRR before the entry is decided, and after the exit
 * has been booked: a request made while the guest took the same vector stays
 * pending behind the one in service. */
static int inbox(void)
{
    static const HarnessExit plain[1]={{0x72,0,0,2,cpuid0}};
    CHECK(fresh());
    vcpu.apic.svr=0x1ff;
    CHECK(board.router.vcpu==harness_records && board.router.count==1);
    harness_on_entry=first_entry_vector;
    /* Posted before the first pass: armed for the first entry. */
    static StockSmpIpiVcpu *message;
    CHECK(!stock_vcpu_ready(&board,&vcpu));
    message=&board.router.vcpu[0];
    CHECK(message->apic==&vcpu.apic && message->life==StockVcpuStarted);
    stock_smp_ipi_request(message,Vector);
    const char *stop=harness_run(&board,&cpu,&vcpu,plain,1);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && armed_at_first_entry==Vector);

    static const HarnessExit taken[1]={{0x72,0,0,2,take_and_send}};
    CHECK(fresh());
    vcpu.apic.svr=0x1ff; vcpu.apic.tpr=0x50; vcpu.apic.irr[Vector>>5]=1u<<(Vector&31);
    stop=harness_run(&board,&cpu,&vcpu,taken,1);
    CHECK(stop && !strcmp(stop,"INVALID VMCB"));
    CHECK(bit(vcpu.apic.isr) && bit(vcpu.apic.irr) && !bit(board.router.vcpu[0].inbox));

    /* The handlers of the same exit see it: a HLT with no timer and no RTC
     * resumes for it instead of ending the board. */
    static const HarnessExit halt[1]={{0x78,0,0,1,send_to_the_halting}};
    CHECK(fresh());
    vcpu.apic.svr=0x1ff;
    stop=harness_run(&board,&cpu,&vcpu,halt,1);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2);
    return 0;
}

/* Another processor stops the board while the guest runs. */
static void stop_while_guest_runs(unsigned n) { (void)n; (void)stock_board_stop_claim(&board.stop,"OTHER PROCESSOR",5); }
static int stop_in_guest(void)
{
    static const HarnessExit script[1]={{0x72,0,0,2,cpuid0}};
    CHECK(fresh());
    harness_on_entry=stop_while_guest_runs;
    const char *stop=harness_run(&board,&cpu,&vcpu,script,1);
    /* The lock is not taken again: the exit is neither counted nor handled. */
    CHECK(stop && !strcmp(stop,"OTHER PROCESSOR") && harness_entries==1 && !vcpu.run.entries);
    CHECK(harness_lock_after.next==harness_lock_after.serving+1);
    return 0;
}

/* The guest takes the offered vector while it runs. */
static void take_offer(UINT8 *vmcb, UINT64 *frame) { cpuid0(vmcb,frame); FIELD(UINT32,IntControl)&=~(UINT32)StockEvtVIrq; }
/* An EXITINTINFO of a reserved type, and a reference counter that steps back. */
static void reserved_delivery_and_clock_back(UINT8 *vmcb, UINT64 *frame)
{
    clock_back(vmcb,frame);
    FIELD(UINT64,0x88)=UINT64_C(0x80000541);
}

/* An exit is booked before the clock is sampled and before the timer and the
 * devices raise anything. */
static int booking_first(void)
{
    static const HarnessExit taken[1]={{0x72,0,0,2,take_offer}};
    CHECK(fresh());
    vcpu.apic.svr=0x1ff; vcpu.apic.tpr=0x50; vcpu.apic.irr[Vector>>5]=1u<<(Vector&31);
    vcpu.apic.lvt=Vector; vcpu.apic.divide=0xb; vcpu.apic.initial=500; /* ns; the first sample is at 700 */
    const char *stop=harness_run(&board,&cpu,&vcpu,taken,1);
    CHECK(stop && !strcmp(stop,"INVALID VMCB"));
    /* The take is booked before the timer raises the vector again: both stand. */
    CHECK(bit(vcpu.apic.isr) && bit(vcpu.apic.irr));

    static const HarnessExit both[1]={{0x72,0,0,2,reserved_delivery_and_clock_back}};
    CHECK(fresh());
    stop=harness_run(&board,&cpu,&vcpu,both,1);
    CHECK(stop && !strcmp(stop,"EXITINTINFO RESERVED") && board.clock.floor==board.clock.epoch);
    return 0;
}

/* DR0-DR3 are 0 and no host breakpoint is enabled at the first entry; what the
 * guest loads into them afterwards stays. */
static UINT64 dr_seen[2][8];
static void look_at_dr(unsigned n) { if (n<2) memcpy(dr_seen[n],harness_dr,sizeof harness_dr); }
static void guest_loads_dr(UINT8 *vmcb, UINT64 *frame) { cpuid0(vmcb,frame); for (unsigned i=0;i<4;++i) harness_dr[i]=0x5000+i; }
static int debug_registers(void)
{
    static const HarnessExit script[1]={{0x72,0,0,2,guest_loads_dr}};
    CHECK(fresh());
    for (unsigned i=0;i<8;++i) harness_dr[i]=0x1000+i;
    harness_on_entry=look_at_dr;
    const char *stop=harness_run(&board,&cpu,&vcpu,script,1);
    harness_on_entry=0;
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2);
    CHECK(dr_seen[0][7]==0x400);
    for (unsigned i=0;i<4;++i) CHECK(!dr_seen[0][i] && dr_seen[1][i]==0x5000+i);
    return 0;
}

static unsigned clock_reads, clock_unlocked;
static uint64_t elapsed_under_lock(void *context)
{
    ++clock_reads;
    if (board.lock.next!=board.lock.serving+1) ++clock_unlocked;
    return stock_elapsed_ns(context);
}
static void al_a(UINT8 *vmcb, UINT64 *frame)       { *stock_cpu_gpr(vmcb,frame,0)=0x0a; }
static void al_seconds(UINT8 *vmcb, UINT64 *frame) { *stock_cpu_gpr(vmcb,frame,0)=0x00; }
static void al_day(UINT8 *vmcb, UINT64 *frame)     { *stock_cpu_gpr(vmcb,frame,0)=0x07; }
static UINT64 al_seen[8];
static void keep_al(unsigned n) { UINT8 *vmcb=page; if (n<8) al_seen[n]=*stock_cpu_gpr(vmcb,vcpu.frame,0)&0xff; }
/* The reference counter moves on while the guest runs: 1 s, then two days. */
static void a_second_later(UINT8 *vmcb, UINT64 *frame) { (void)vmcb; (void)frame; harness_clock+=10000000; }
static void two_days_later(UINT8 *vmcb, UINT64 *frame) { al_day(vmcb,frame); harness_clock+=UINT64_C(2)*86400*10000000; }

/* The guest's real-time clock runs on the board clock, at the sample of the
 * exit that reads it, and is reached inside the board lock only. */
static int real_time_clock(void)
{
    enum { Out70=(0x70<<16)|0x210, In71=(0x71<<16)|0x211 }; /* one byte, 64-bit addressing */
    static HarnessExit script[]={ {0x7b,Out70,0,2,al_seconds}, {0x7b,In71,0,2,0}, {0x7b,In71,0,2,a_second_later},
                                  {0x7b,Out70,0,2,two_days_later}, {0x7b,In71,0,2,0}, {0x7b,Out70,0,2,al_a}, {0x7b,In71,0,2,0} };
    static const Q35RtcDate start={2027,2,27,23,59,7};
    CHECK(fresh());
    q35_rtc_start(&stock_ram,&start);
    const UINT8 *vmcb=page;
    for (unsigned i=0;i<sizeof script/sizeof script[0];++i) script[i].info2=FIELD(UINT64,Rip)+2*(i+1);
    board.ports.elapsed_ns=elapsed_under_lock; clock_reads=clock_unlocked=0; harness_on_entry=keep_al;
    const char *stop=harness_run(&board,&cpu,&vcpu,script,sizeof script/sizeof script[0]);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==8);
    /* AL at the entry after each read: 7 s, 8 s, the day two days on, register A. */
    CHECK(al_seen[2]==0x07 && al_seen[3]==0x08 && al_seen[5]==0x01 && al_seen[7]==0x26);
    CHECK(clock_reads==4 && !clock_unlocked);
    return 0;
}

/* DebugCtl at each entry, with the event the entry injects. A #DB clears LBR
 * and BTF (AMD APM vol. 2 pp. 873-874), whether the board queued it for a
 * completed instruction or reflects one; a #UD clears nothing. */
static struct { UINT64 debugctl; UINT32 event; } at_entry[8];
static void look_at_debugctl(unsigned n)
{
    UINT8 *vmcb=page;
    if (n<8) { at_entry[n].debugctl=vcpu.msr.slot[StockMsrSlotDebugCtl]; at_entry[n].event=FIELD(UINT32,0xa8); }
}
static void set_debugctl(UINT8 *vmcb, UINT64 *frame)
{
    FIELD(UINT64,Flags)=2;
    *stock_cpu_gpr(vmcb,frame,1)=0x1d9; *stock_cpu_gpr(vmcb,frame,0)=3; *stock_cpu_gpr(vmcb,frame,2)=0;
}
static void cpuid_with_tf(UINT8 *vmcb, UINT64 *frame) { cpuid0(vmcb,frame); FIELD(UINT64,Flags)=0x102; }
static int debugctl_and_db(void)
{
    static const HarnessExit script[6]={{0x7c,1,0,2,set_debugctl},{0x72,0,0,2,cpuid_with_tf},
        {0x7c,1,0,2,set_debugctl},{0x41,0,0,0,0},{0x7c,1,0,2,set_debugctl},{0x46,0,0,0,0}};
    static const struct { UINT64 debugctl; UINT32 event; } want[7]={
        {0,0},{3,0},{0,0x80000301u},{3,0},{0,0x80000301u},{3,0},{3,0x80000306u}};
    CHECK(fresh());
    harness_on_entry=look_at_debugctl;
    const char *stop=harness_run(&board,&cpu,&vcpu,script,6);
    harness_on_entry=0;
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==7);
    for (unsigned i=0;i<7;++i) CHECK(at_entry[i].debugctl==want[i].debugctl && at_entry[i].event==want[i].event);
    return 0;
}

/* A #UD behind MOV SS or STI, whose injected delivery then meets a page that is
 * not executable yet: the page is admitted and the #UD injected again. */
static struct { UINT64 event, rip; UINT32 shadow; } delivered[4];
static void look_at_shadow(unsigned n)
{
    UINT8 *vmcb=page;
    if (n<4) { delivered[n].event=FIELD(UINT64,0xa8); delivered[n].rip=FIELD(UINT64,Rip); delivered[n].shadow=FIELD(UINT32,0x68); }
}
static void in_shadow(UINT8 *vmcb, UINT64 *frame) { (void)frame; FIELD(UINT32,0x68)=1; }
static void ud_interrupted(UINT8 *vmcb, UINT64 *frame) { (void)frame; FIELD(UINT64,0x88)=0x80000306u; }
static int exception_in_shadow(void)
{
    static const HarnessExit script[2]={{0x46,0,0,0,in_shadow},{0x400,(1ull<<32)|0x15,0x600000,0,ud_interrupted}};
    CHECK(fresh() && harness_ram(0x600000,0x200000));
    harness_on_entry=look_at_shadow;
    const char *stop=harness_run(&board,&cpu,&vcpu,script,2);
    harness_on_entry=0;
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==3);
    for (unsigned i=1;i<3;++i) CHECK(delivered[i].event==0x80000306u && delivered[i].shadow==1);
    return 0;
}

/* The same page fault in an event the processor delivers itself behind MOV SS
 * or STI: INT3, INT 50h, #PF. The board goes on as it does without a shadow,
 * and leaves the shadow as the exit saved it. */
static UINT64 cut; static UINT32 saved;
static void delivery_cut(UINT8 *vmcb, UINT64 *frame) { (void)frame; FIELD(UINT64,0x88)=cut; FIELD(UINT32,0x68)=saved; }
static int delivery_in_shadow(void)
{
    static const HarnessExit script[1]={{0x400,(1ull<<32)|0x15,0x600000,0,delivery_cut}};
    static const UINT64 event[3]={0x80000303u,0x80000450u,UINT64_C(0x280000b0e)};
    for (unsigned i=0;i<3;++i) {
        UINT64 plain=0, rip=0;
        cut=event[i];
        for (saved=0;saved<2;++saved) {
            CHECK(fresh() && harness_ram(0x600000,0x200000));
            harness_on_entry=look_at_shadow;
            const char *stop=harness_run(&board,&cpu,&vcpu,script,1);
            harness_on_entry=0;
            CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==2 && delivered[1].shadow==saved);
            if (!saved) { plain=delivered[1].event; rip=delivered[1].rip; }
            CHECK(delivered[1].event==plain && delivered[1].rip==rip && (i<2 || plain==event[2]));
        }
    }
    return 0;
}

static void al_b(UINT8 *vmcb, UINT64 *frame)   { *stock_cpu_gpr(vmcb,frame,0)=0x0b; }
static void al_pie(UINT8 *vmcb, UINT64 *frame) { *stock_cpu_gpr(vmcb,frame,0)=0x42; }
static UINT32 irr_seen[4];
static void keep_irr(unsigned n) { if (n<4) { irr_seen[n]=vcpu.apic.irr[2]; vcpu.apic.irr[2]=0; } }

/* PIE set while PF stands: the interrupt comes with that write, not at the
 * next edge; the same write again raises nothing. Without PF: nothing. */
static int periodic_enabled_late(void)
{
    enum { Out70=(0x70<<16)|0x210, Out71=(0x71<<16)|0x210 };
    static HarnessExit script[]={ {0x7b,Out70,0,2,al_b}, {0x7b,Out71,0,2,al_pie}, {0x7b,Out71,0,2,al_pie} };
    for (unsigned pf=0;pf<2;++pf) {
        CHECK(fresh());
        const UINT8 *vmcb=page;
        for (unsigned i=0;i<3;++i) script[i].info2=FIELD(UINT64,Rip)+2*(i+1);
        board.ports.ioapic.redir[16]=0x51;
        stock_ram.cmos[0x0c]=pf ? 0x40 : 0;
        harness_on_entry=keep_irr;
        const char *stop=harness_run(&board,&cpu,&vcpu,script,3);
        CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==4);
        CHECK(!irr_seen[0] && !irr_seen[1] && irr_seen[2]==(pf ? 1u<<(0x51-64) : 0u) && !irr_seen[3]);
    }
    return 0;
}

/* A #DB at every exit: each is injected, and the exception line stays bounded. */
static int debug_storm(void)
{
    static HarnessExit script[1000];
    unsigned lines=0;
    for (unsigned i=0;i<1000;++i) script[i].exitcode=0x41;
    CHECK(fresh());
    const char *stop=harness_run(&board,&cpu,&vcpu,script,1000);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==1001);
    for (const char *at=harness_serial;(at=strstr(at,"HV:EXC="))!=0;++at) ++lines;
    CHECK(lines<=8);
    return 0;
}

/* A vCPU that stock_vcpu_ready() has not prepared is refused by name. */
static int not_ready(void)
{
    CHECK(fresh());
    harness_entries=0;
    const char *stop=stock_run_vcpu(&board,&cpu,&vcpu);
    CHECK(stop && !strcmp(stop,"VCPU NOT READY") && !harness_entries);
    CHECK(board.lock.next==board.lock.serving);
    return 0;
}

int main(void)
{
    CHECK(!board_clock());
    CHECK(!lock_and_stop());
    CHECK(!inbox());
    CHECK(!periodic_enabled_late());
    CHECK(!stop_in_guest());
    CHECK(!booking_first());
    CHECK(!debug_registers());
    CHECK(!real_time_clock());
    CHECK(!debugctl_and_db());
    CHECK(!exception_in_shadow());
    CHECK(!delivery_in_shadow());
    CHECK(!debug_storm());
    CHECK(!not_ready());
    puts("stock run loop: PASS (board clock to the guest TSC and the devices; a backwards source stops at an exit and in the halted vCPU's poll; the lock free in the guest and held after it, no clock read for a free lock; one stop, and no entry after it; the inbox merged before the entry and after the booking; a stop raised while the guest runs; the exit booked before the clock sample and the timer; the guest's real-time clock on the board clock and under the lock; a #DB clears DebugCtl; a page fault inside a delivery in an interrupt shadow is repaired and the shadow kept)");
    return 0;
}
