/* Host check of the TSC probe inside the firmware's own run loop
 * (stock_run_vcpu through stock_vcpu_harness.h): the VMCB is changed for the
 * measured VMRUNs only, the per-entry gate still accepts it afterwards, the
 * VMMCALL reaches the probe with this exit's clock sample, anything else gets
 * the board's #UD, and the probe guest is one event_fixture_cold() accepts.
 *
 * Needs the staged build inputs of the harness. From the checkout root:
 * ml64 /nologo /c /Fobuild\tsc_probe_guest_test.obj firmware\tsc_probe_guest.asm
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /DHV_TSC_PROBE=1 /Ibuild\tools\edk2\MdePkg\Include
 *    /Ibuild\tools\edk2\MdePkg\Include\X64 /Ibuild\stock-uefi-debug
 *    lab\tests\stock_tsc_probe_loop_test.c /link build\tsc_probe_guest_test.obj */
#include "stock_vcpu_harness.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n%s",__LINE__,#e,harness_serial); return 1; } } while (0)

static _Alignas(4096) UINT8 arena_bytes[(size_t)W01Flash*W01Page];
static StockArena *const arena=(StockArena *)arena_bytes;
static _Alignas(4096) UINT8 vmcb_page[EFI_PAGE_SIZE]; /* the vCPU's VMCB, not a page of the arena */
static StockBoard board;
static StockCpu cpu;
static StockVcpu vcpu;

static struct { UINT32 intercepts, eventinj; UINT64 offset; } entry[16];
static void seen(unsigned n)
{
    UINT8 *vmcb=vcpu.vmcb;
    if (n<16) { entry[n].intercepts=FIELD(UINT32,Intercepts); entry[n].offset=FIELD(UINT64,0x50);
                entry[n].eventinj=FIELD(UINT32,0xa8); }
}

static void set(UINT8 *vmcb, UINT64 *frame, unsigned reg, UINT64 value) { *stock_cpu_gpr(vmcb,frame,reg)=value; }
static void read_case1(UINT8 *vmcb, UINT64 *frame) { set(vmcb,frame,0,StockTscCallRead); set(vmcb,frame,1,1); }
static void read_done(UINT8 *vmcb, UINT64 *frame)
{
    set(vmcb,frame,0,StockTscCallReadDone);
    set(vmcb,frame,2,__rdtsc()+(UINT64_C(1)<<48)); /* what the guest of case 1 reads now */
    set(vmcb,frame,8,9);
}
/* The measured VMRUN itself: the guest reads and calls without another exit. */
static void timer_free(UINT8 *vmcb, UINT64 *frame) { set(vmcb,frame,0,StockTscCallTimer); set(vmcb,frame,1,StockTscTimerFree); }
static void timer_done(UINT8 *vmcb, UINT64 *frame) { set(vmcb,frame,0,StockTscCallTimerDone); set(vmcb,frame,1,0); set(vmcb,frame,2,0); }
static void done(UINT8 *vmcb, UINT64 *frame) { set(vmcb,frame,0,StockTscCallDone); }
static void no_command(UINT8 *vmcb, UINT64 *frame) { set(vmcb,frame,0,77); }
static const HarnessExit script[]={
    {0x81,0,0,3,read_case1}, {0x81,0,0,3,read_done}, {0x81,0,0,3,timer_free}, {0x81,0,0,3,timer_done},
    {0x81,0,0,3,done} };
static const HarnessExit stranger[]={ {0x81,0,0,3,no_command} };

int main(void)
{
    CHECK(!harness_arena_cold(vmcb_page,arena));
    stock_cpu_bind_first(&cpu,arena,HarnessXstateBytes,harness_xcr0);
    stock_vcpu_cold_first(&vcpu,arena);
    vcpu.vmcb=vmcb_page; /* not arena page Vmcb, where the first vCPU of the image has it */
    CHECK(!stock_board_cold(&board,arena,HARNESS_FEATURES,HarnessVector5,1,harness_records,&cpu.clock));
    harness_on_entry=seen;
    const char *stop=harness_run(&board,&cpu,&vcpu,script,5);
    CHECK(stop && !strcmp(stop,"TSC PROBE COMPLETE") && harness_entries==5);
    UINT8 *vmcb=vcpu.vmcb;
    /* entry 0 before the case, 1 measured, 2 after it, 3 the free timer case, 4 after it */
    CHECK(entry[0].intercepts&STOCK_TSC_INTERCEPT && !entry[0].offset);
    CHECK(!(entry[1].intercepts&STOCK_TSC_INTERCEPT) && entry[1].offset==UINT64_C(1)<<48);
    CHECK(entry[2].intercepts==entry[0].intercepts && !entry[2].offset);
    CHECK(!(entry[3].intercepts&STOCK_TSC_INTERCEPT) && !entry[3].offset);
    CHECK(entry[4].intercepts==entry[0].intercepts && !entry[4].offset);
    CHECK(FIELD(UINT32,Intercepts)==entry[0].intercepts && !FIELD(UINT64,0x50));
    CHECK(strstr(harness_serial,"HV:TSCP:NOEXIT:PASS:CASE=0000000000000001:"));
    CHECK(strstr(harness_serial,"HV:TSCP:OFFSET:PASS:CASE=0000000000000001:"));
    /* the loop's sample of each exit, 7 ticks apart in the harness, is the case's clock */
    CHECK(strstr(harness_serial,"HV:TSCP:TIMER:FREE:RESULT:RAN=0000000000000000:") &&
          strstr(harness_serial,":LOOP=0000000000000007:"));
    CHECK(strstr(harness_serial,"HV:TSCP:DONE:FAIL=0000000000000000:PEERS=0000000000000000"));

    harness_serial[0]=0;
    FIELD(UINT64,Rip)=0xfffff80000001000ull;
    stop=harness_run(&board,&cpu,&vcpu,stranger,1);
    CHECK(stop && !strcmp(stop,"INVALID VMCB")); /* the script ran out: the call itself did not stop the board */
    CHECK((entry[1].eventinj&0x800007ffu)==(0x80000000u|(3u<<8)|6u)); /* #UD, as an exception */
    CHECK(!strstr(harness_serial,"HV:TSCP:"));

    /* the probe guest is one the fixture loader accepts */
    CHECK(harness_ram(EF_G_BASE,event_fixture_pages((UINTN)(TscEnd-TscStart))*EF_PAGE));
    CHECK(!event_fixture_cold(vmcb,arena,TscStart,(UINTN)(TscEnd-TscStart),TscGates,(UINTN)(TscGatesEnd-TscGates),EF_MODE_RUN));
    CHECK(FIELD(UINT64,Rip)==EF_G_BASE+(UINT64)EF_P_CODE*EF_PAGE);
    CHECK(*stock_cpu_gpr(vmcb,vcpu.frame,3)==EF_APIC_VA);
    CHECK(harness_poison_kept(arena)); /* neither the loop nor the loader used arena page Vmcb */
    puts("stock tsc probe loop: PASS");
    return 0;
}
