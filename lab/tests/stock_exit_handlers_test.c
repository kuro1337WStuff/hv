/* Host contract test for the run loop's own handler table
 * (firmware/stock_uefi.h: stock_exit_handlers): which EXITCODE ends the run
 * by name and which lets the guest go on. The firmware headers are included
 * unchanged, with the stand-ins of stock_disk_stop_test.c for what they need
 * from the EFI build. The exits are authored; no VM, MSR, device or guest
 * instruction.
 *
 * MSVC only (#pragma include_alias stands in for the generated pin header).
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_exit_handlers_test.c /Fobuild\stock_exit_handlers_test.obj /Febuild\stock_exit_handlers_test.exe
 * With /DHV_BUILD_DEBUG=0 the markers of resumable outcomes are null. With
 * /DHV_FORCED_EXIT=1 code 60h has a handler of its own; the physical NMI, SMI
 * and INIT (61h-63h) are refused as before. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <intrin.h>

#define HV_STANDALONE_L2 1
#define HV_STOCK_UEFI 1
#define HV_STOCK_DRAM 1
#define HV_OUTER_NVME 1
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

static UINT64 test_msr(unsigned long index) { (void)index; return 0; }
#define __readmsr(index) test_msr(index)

#include "../../firmware/outer_nvme.h"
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
#include "../../firmware/stock_image_pin.h"
static const StockImagePin stock_image_pins[1]={{0}};
#define STOCK_IDENTITY_LIMIT (UINT64_C(1)<<47) /* of stock_dram.h, which needs the EFI headers; not used here */

static void stock_uart(const char *s) { (void)s; }
static void stock_uart_hex(UINT64 v) { (void)v; }
/* The screen and the assembly routines: referenced by the board, never reached. */
static void stock_observe(const char *label, UINT64 value) { (void)label; (void)value; }
static void pkg_observe(const char *label, UINT64 value) { (void)label; (void)value; }
#pragma warning(push)
#pragma warning(disable: 4505 4702)
#include "../../firmware/stock_uefi.h"
static void stock_ramfb_bind(StockPeiPorts *board) { (void)board; }
static void stock_scanout(uint64_t now_ns) { (void)now_ns; }
void StockSwitch(UINTN vmcb_pa, UINT64 frame[14], UINTN ext_host_pa, StockXstatePair *banks)
{ (void)vmcb_pa; (void)frame; (void)ext_host_pa; (void)banks; }
#if HV_FORCED_EXIT /* stock_forced_exit.asm */
const UINT64 StockDlGateTargets[StockFexitGates]={1};
void StockDlWindow(StockFexitCounts *counts) { (void)counts; }
#endif
#pragma warning(pop)

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); return 1; } } while (0)

__declspec(align(4096)) static UINT8 page[4096];
static UINT8 *const vmcb=page;
static UINT64 frame[14];
static StockVcpu vcpu;
static StockBoard board; /* the CPUID handler reads its vCPU count */
static StockExitCtx ctx={&board,&vcpu};

static int marked(StockExitResult r, const char *name)
{
#if HV_DBG_CPU
    return r.marker && !strcmp(r.marker,name);
#else
    (void)name;
    return !r.marker;
#endif
}
/* An exit with `code` behind an STI, at a 64-bit CPL 3 instruction. */
static void exited(UINT64 code)
{
    memset(page,0,sizeof page); memset(frame,0x5a,sizeof frame);
    FIELD(UINT64,ExitCode)=code;
    FIELD(UINT16,Cs+2)=0x2fb; FIELD(UINT64,GuestEfer)=SVME|0xd01; FIELD(UINT8,0x4cb)=3;
    FIELD(UINT64,Flags)=0x202; FIELD(UINT64,Rip)=0x401000; FIELD(UINT64,NextRip)=0x401002;
    FIELD(UINT64,Rax)=0x1111111111111111ull; FIELD(UINT32,0x68)=1;
}

int main(void)
{
    /* Every EXITCODE that has no emulation, and no other, has the refusal
     * handler; it ends the run with the Table C-1 name of the code. */
    static const UINT64 refused[]={
#if !HV_FORCED_EXIT
        0x60,
#endif
        0x61,0x62,0x63,0x66,0x67,0x68,0x69,0x6a,0x6b,0x6c,0x6d,0x70,0x71,0x75,0x76,0x77,
        0x79,0x7d,0x88,0x8f,0xa1,0xa3,0xa5,0xa6,0x401,0x402,0x403,0x407,0xf0000000ull,
        ~UINT64_C(1),~UINT64_C(2),~UINT64_C(3),~UINT64_C(4),~UINT64_C(5)};
    unsigned seen=0;
    board.ports.vcpus=1;
    CHECK(stock_exit_handlers_complete(stock_exit_handlers));
    for (unsigned i=0;i<StockExitRowCount;++i) for (UINT64 code=stock_exit_rows[i].first;;++code) {
        int listed=code>=0x20 && code<=0x3f; /* MOV DR: not requested, so nothing emulates it */
        for (unsigned n=0;n<sizeof(refused)/sizeof(refused[0]);++n) listed|=refused[n]==code;
        const StockExitHandler handler=stock_exit_handlers[stock_exit_rows[i].kind];
        if ((handler==stock_handle_refuse)!=listed) { printf("FAIL code %llx: refusal=%d\n",(unsigned long long)code,!listed); return 1; }
        if (listed) {
            exited(code);
            const StockExitResult r=handler(&ctx,vmcb,frame);
            CHECK(r.outcome==StockOutcomeTerminal && !strcmp(r.reason,stock_exit_rows[i].name) && !strcmp(r.marker,"UNH"));
            ++seen;
        }
        if (code==stock_exit_rows[i].last) break;
    }
    CHECK(seen==32+sizeof(refused)/sizeof(refused[0]));
#if HV_FORCED_EXIT
    CHECK(stock_exit_handlers[stock_exit_find(0x60)->kind]==stock_handle_intr);
#endif

    UINT32 policy[6];
    CHECK(stock_policy_vectors(0x15,policy));
    /* RSM, RDPRU, MONITOR(X), both MWAIT(X) codes, INVLPGB, INVPCID and
     * TLBSYNC, dispatched as the run loop does on a host that has them: #UD
     * at the unchanged RIP, and nothing else changes. */
    static const struct { UINT64 code; const char *mark; } absent[]={
        {0x73,"RSM:UD"},{0x8a,"MONITOR:UD"},{0x8b,"MWAIT:UD"},{0x8c,"MWAIT:UD"},{0x8e,"RDPRU:UD"},
        {0xa0,"TLB:UD"},{0xa2,"TLB:UD"},{0xa4,"TLB:UD"}};
    for (unsigned i=0;i<sizeof(absent)/sizeof(absent[0]);++i) {
        static UINT8 before[4096]; static UINT64 bank[14];
        exited(absent[i].code); memcpy(before,page,sizeof page); memcpy(bank,frame,sizeof frame);
        const StockExitResult r=stock_exit_dispatch(stock_exit_handlers,policy,&ctx,vmcb,frame);
        CHECK(r.outcome==StockOutcomeInject && r.vector==6 && !r.has_error && marked(r,absent[i].mark));
        CHECK(!memcmp(before,page,sizeof page) && !memcmp(bank,frame,sizeof frame));
    }
    /* RDPMC at CPL 3, as with CR4.PCE = 1: counter n reads the MSR
     * C001_0004h + n of this vCPU, ECX has 32 bits, and every other counter
     * number is #GP(0) with nothing changed (APM vol. 3 pp. 1766-1767). */
    for (unsigned n=0;n<4;++n) vcpu.msr.slot[StockMsrSlotAmd+4+n]=0x1111222200000000ull*(n+1)+n;
    vcpu.msr.slot[StockMsrSlotAmd+3]=vcpu.msr.slot[StockMsrSlotAmd+8]=0x0bad0bad0bad0badull;
    for (unsigned n=0;n<4;++n) {
        exited(0x6f); frame[1]=0xffffffff00000000ull|n;
        const StockExitResult pmc=stock_exit_dispatch(stock_exit_handlers,policy,&ctx,vmcb,frame);
        const UINT64 count=0x1111222200000000ull*(n+1)+n;
        CHECK(pmc.outcome==StockOutcomeAdvance && !pmc.marker && FIELD(UINT64,Rax)==(UINT32)count && frame[2]==count>>32);
        CHECK(frame[0]==0x5a5a5a5a5a5a5a5aull && frame[1]==(0xffffffff00000000ull|n));
    }
    static const UINT32 no_counter[]={4,5,6,9,10,15,16,27,28,0x40000000u,0xc0010004u,0xffffffffu};
    for (unsigned i=0;i<sizeof(no_counter)/sizeof(no_counter[0]);++i) {
        static UINT8 before[4096]; static UINT64 bank[14];
        exited(0x6f); frame[1]=no_counter[i]; memcpy(before,page,sizeof page); memcpy(bank,frame,sizeof frame);
        const StockExitResult pmc=stock_exit_dispatch(stock_exit_handlers,policy,&ctx,vmcb,frame);
        CHECK(pmc.outcome==StockOutcomeInject && pmc.vector==13 && pmc.has_error && !pmc.error && marked(pmc,"RDPMC:GP"));
        CHECK(!memcmp(before,page,sizeof page) && !memcmp(bank,frame,sizeof frame));
    }
    /* CPUID of a leaf outside the policy goes on. Not in the shadow: the
     * CPUID gate refuses that for every leaf. */
    exited(0x72); FIELD(UINT32,0x68)=0; FIELD(UINT64,Rax)=0x20000000u;
    const StockExitResult r=stock_exit_dispatch(stock_exit_handlers,policy,&ctx,vmcb,frame);
    CHECK(r.outcome==StockOutcomeAdvance && marked(r,"CPUID:ZERO") && !FIELD(UINT64,Rax) && !frame[0] && !frame[1] && !frame[2]);

    puts("stock exit handlers: PASS (refusals by name; absent instructions #UD; CPUID outside the policy goes on)");
    return 0;
}
