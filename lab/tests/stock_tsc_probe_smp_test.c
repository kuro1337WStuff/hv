/* Host check of the two TSC-probe hooks of firmware/stock_smp.h, in the
 * firmware's own bring-up: stock_smp_start() starts one AP, StockSmpApMain()
 * answers on a second thread and the BSP measures it and prints its line.
 *  - a processor that answers: AGREE after 1000 rounds, one peer, no failure;
 *  - one that never arrives: NOANSWER without INV or LFS, no peer, one failure.
 *
 * The AP is refused at admission (it still publishes its record and then
 * answers) and the guest VMCB asks for no TLB flush, which skips the BSP's own
 * launch: no SVM instruction runs. Both processors read one shared counter, so
 * their readings are ordered whatever the host's TSCs do.
 *
 * Needs the staged build inputs of the harness. From the checkout root:
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /DHV_TSC_PROBE=1 /DHV_STOCK_SMP=1
 *    /Ibuild\tools\edk2\MdePkg\Include /Ibuild\tools\edk2\MdePkg\Include\X64
 *    /Ibuild\stock-uefi-debug lab\tests\stock_tsc_probe_smp_test.c */
#pragma warning(disable:4702) /* code behind StockApPark, which does not return */
#include <Uefi.h>
#include <intrin.h>
#include <process.h>
#include <stdint.h>

/* ---- the processor instructions bring-up executes ---- */
static volatile long long shared_tsc=1000000;
static void icr_write(unsigned msr, unsigned long long value);
#define __rdtsc() ((unsigned long long)_InterlockedIncrement64(&shared_tsc))
#define __writemsr(index,value) icr_write((unsigned)(index),(value))
#define __readcr3() 0x1000ull
#define __writecr4(value) ((void)(value))
#define _xsetbv(index,value) ((void)(value))

/* The BSP's row is admitted and the AP refused; page tables and start code are
 * checked by stock_smp_host_test.c and stock_smp_tramp_test.c. */
#include "../../firmware/stock_smp_host.h"
#include "../../firmware/stock_smp_tramp.h"
#include "../../firmware/stock_smp_admit.h"
#define stock_smp_admit(ops,id,bsp,xcr0,row) ((bsp) ? StockSmpNotAmd : StockSmpAdmitted)
#define stock_smp_host_range(...) 1
#define stock_smp_tramp_build(page,args) ((void)(args),1)
#include "stock_vcpu_harness.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n%s",__LINE__,#e,harness_serial); return 1; } } while (0)

/* ---- what stock_ap_entry.asm and vcpu_gpr.asm supply ---- */
void RunGprGuest(UINTN vmcb_pa, UINT64 frame[14]) { (void)vmcb_pa; (void)frame; }
void StockApEntry(void) {}
void StockApFault(void) {}
void StockApLoadTables(const UINT8 *gdtr, const UINT8 *idtr, UINT16 tss) { (void)gdtr; (void)idtr; (void)tss; }
__declspec(noreturn) void StockApPark(void) { _endthreadex(0); }
StockSmpApRow *StockApTable;
UINT32 StockApCount;
UINT8 StockApEarlyIdtr[10];

/* ---- the second processor ---- */
__declspec(dllimport) unsigned long __stdcall WaitForSingleObject(void *handle, unsigned long ms);
__declspec(dllimport) int __stdcall CloseHandle(void *handle);
__declspec(dllimport) unsigned long long __stdcall GetTickCount64(void);
static uintptr_t ap_thread;
static int ap_arrives;

static unsigned __stdcall ap(void *unused) { (void)unused; StockSmpApMain(1); return 0; }

/** The BSP's first STARTUP message starts the AP; the BSP goes on when the AP
 * has published its record, as it would find it after its delays. A thread
 * that ends, or runs for 10 s, without publishing fails the test here. */
static void icr_write(unsigned msr, unsigned long long value)
{
    if (msr!=STOCK_SMP_X2APIC_ICR_MSR || !ap_arrives || ap_thread || ((value>>8)&7)!=6) return;
    ap_thread=_beginthreadex(0,0,ap,0,0,0);
    const unsigned long long until=GetTickCount64()+10000;
    while (ap_thread && stock_smp.cpu[1].state!=StockSmpDone) {
        const int over=WaitForSingleObject((void *)ap_thread,0)!=258 /* WAIT_TIMEOUT */ || GetTickCount64()>until;
        /* read again: the thread may have published before it ended */
        if (over && stock_smp.cpu[1].state!=StockSmpDone) {
            fprintf(stderr,"line %d: the AP did not publish its record\n%s",__LINE__,harness_serial);
            exit(1);
        }
        _mm_pause();
    }
}

static _Alignas(4096) UINT8 arena_bytes[(size_t)W01Flash*W01Page];
static _Alignas(4096) UINT8 guest_vmcb[EFI_PAGE_SIZE]; /* TLB_CONTROL 0 */

/** One bring-up of one AP, from a cold probe record and a block laid out and
 * zeroed as stock_smp_reserve() leaves it. Returns 0 when stock_smp_start let
 * the board go on and the AP's thread, if any, ended. */
static int bring_up(int arrives)
{
    static _Alignas(4096) UINT8 block[64*EFI_PAGE_SIZE];
    const StockSmpLayout l=stock_smp_layout(2);
    if (l.pages>64) return 1;
    memset(block,0,sizeof block);
    memset(&stock_tsc_probe,0,sizeof stock_tsc_probe);
    harness_serial[0]=0; ap_arrives=arrives; ap_thread=0;
    stock_smp.covered=1; stock_smp.cpus=2; stock_smp.bsp_apic=0;
    stock_smp.low=0x8000; stock_smp.block=(UINT64)(UINTN)block; stock_smp.block_pages=l.pages;
    stock_smp.slot_pages=l.slots;
    stock_smp.cpu=(StockSmpCpu *)stock_smp_shared(l.records);
    StockApTable=(StockSmpApRow *)stock_smp_shared(l.rows);
    stock_smp.cpu[1].apic_id=5;
    if (stock_smp_start(guest_vmcb,(StockArena *)arena_bytes)) return 1;
    if (!ap_thread) return arrives;
    if (WaitForSingleObject((void *)ap_thread,60000)) return 1;
    CloseHandle((void *)ap_thread);
    return 0;
}

/** Lines of the serial log that begin a probe line of one processor. */
static unsigned peer_lines(void)
{
    unsigned n=0;
    for (const char *at=harness_serial;(at=strstr(at,"HV:TSCP:SMP:"))!=0;++at) ++n;
    return n;
}

int main(void)
{
    harness_apic_base=0xc00; /* enabled, x2APIC: ICR is MSR 830h, the ID MSR 802h */

    CHECK(!bring_up(1));
    CHECK(peer_lines()==1);
    CHECK(strstr(harness_serial,"HV:TSCP:SMP:AGREE:CPU=0000000000000001:APIC=0000000000000005:INV="));
    CHECK(strstr(harness_serial,":ROUNDS=00000000000003E8:BACK=0000000000000000"));
    CHECK(stock_tsc_probe.peers==1 && !stock_tsc_probe.failed);

    CHECK(!bring_up(0));
    CHECK(peer_lines()==1);
    CHECK(strstr(harness_serial,"HV:TSCP:SMP:NOANSWER:CPU=0000000000000001:APIC=0000000000000005:LO="));
    CHECK(strstr(harness_serial,":ROUNDS=0000000000000000:"));
    CHECK(!stock_smp.cpu[1].tsc.turn); /* a processor that published no record is not measured at all */
    CHECK(!stock_tsc_probe.peers && stock_tsc_probe.failed==1);

    puts("stock tsc probe smp: PASS");
    return 0;
}
