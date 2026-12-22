/* Host check of the rules of the stock board's run loop that involve what is
 * shared between processors: the board clock.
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
    return !stock_board_cold(&board,arena,HARNESS_FEATURES,HarnessVector5,1,&cpu.clock);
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

int main(void)
{
    CHECK(!board_clock());
    puts("stock run loop: PASS (board clock to the guest TSC and the devices; a backwards source stops at an exit and in the halted vCPU's poll)");
    return 0;
}
