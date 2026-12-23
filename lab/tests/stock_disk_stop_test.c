/* Host contract test for the board side of the disk timeout
 * (firmware/stock_uefi.h: stock_disk_rw, stock_disk_report and what
 * stock_board_cold does with the disk before the first guest entry), over the
 * real backend (firmware/outer_nvme.h) with plain memory for its registers and
 * queues and a clock the test owns. The firmware headers are included unchanged; what they
 * need from the EFI build is a stand-in here, and so is __readmsr, which
 * returns a fixed reference counter. No VM, MSR, device or guest instruction.
 *
 * MSVC only (#pragma include_alias stands in for the generated pin header).
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_disk_stop_test.c /Fobuild\stock_disk_stop_test.obj /Febuild\stock_disk_stop_test.exe
 * With /DHV_BUILD_DEBUG=0 the disk component is off: nothing reads the disk
 * before the board starts, and the case of such a read being lost is not
 * compiled. With /DHV_BUILD_DEBUG=0 /DHV_DBG_DISK=1 it is on without the debug
 * preset. With /DHV_FAULT_DISK=1 the start must also arm the injected loss;
 * run it with /DHV_BUILD_DEBUG=0 as well, the shape of the image that is booted.
 * With /DHV_FORCED_EXIT=1 the same holds in a forced-exit image. With
 * /DHV_DISK_CACHE=1 the drive reports no cache, and the guest is told of one and
 * its flushes are sent, counted and reported as with a cache. */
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

#define REF_COUNTER 12340000ull
static UINT64 test_msr(unsigned long index) { return index==0x40000020ul ? REF_COUNTER : 0; }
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

static char serial[4096];
static void stock_uart(const char *s)
{
    const size_t used=strlen(serial), more=strlen(s);
    if (used+more<sizeof(serial)) memcpy(serial+used,s,more+1);
}
static void stock_uart_hex(UINT64 v) /* 16 upper-case digits, as the firmware prints */
{
    char b[17];
    b[16]=0;
    for (unsigned i=16;i;v>>=4) b[--i]="0123456789ABCDEF"[v&15];
    stock_uart(b);
}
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
/* The end of a run on the machine, over the real board and backend: only its
 * disk step is reached here. stock_machine_end_test.c has the other steps, with
 * a stand-in for the disk. */
typedef wchar_t CHAR16;
typedef UINTN EFI_STATUS;
typedef struct { UINT32 a; UINT16 b, c; UINT8 d[8]; } EFI_GUID;
typedef enum { EfiResetCold, EfiResetWarm, EfiResetShutdown } EFI_RESET_TYPE;
#define EFI_SUCCESS 0
#define EFI_VARIABLE_NON_VOLATILE 1
#define EFI_VARIABLE_BOOTSERVICE_ACCESS 2
#define EFI_VARIABLE_RUNTIME_ACCESS 4
typedef struct {
    EFI_STATUS (*GetVariable)(CHAR16 *, EFI_GUID *, UINT32 *, UINTN *, void *);
    EFI_STATUS (*SetVariable)(CHAR16 *, EFI_GUID *, UINT32, UINTN, void *);
    void (*ResetSystem)(EFI_RESET_TYPE, EFI_STATUS, UINTN, void *);
} EFI_RUNTIME_SERVICES;
#define COM1 0x3f8
static __declspec(noreturn) void fail(const char *reason) { (void)reason; for (;;) _mm_pause(); }
#include "../../firmware/stock_machine_end.h"
#pragma warning(pop)

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); return 1; } } while (0)

__declspec(align(4096)) static UINT8 buffer[4096];
static UINT32 regs[0x1010/4];
static UINT64 now;

static UINT64 fake_clock(void) { return now+=10000000ull; } /* 1 s of 100 ns ticks per sample */
/* Post the completion of the next command; with none posted the command is lost. */
static void complete(UINT32 status)
{
    volatile UINT32 *cq=(volatile UINT32 *)(onvme_iocq+onvme_iocq_head*16);
    cq[3]=((UINT32)onvme_iocq_phase<<16)|(status<<17);
}
static int is(const char *a, const char *b) { return a && !strcmp(a,b); }
static StockBoard board;
__declspec(align(4096)) static UINT8 arena_bytes[4096];
static StockArena *const arena=(StockArena *)arena_bytes; /* the board records its address; no guest is entered */

int main(void)
{
    outer_nvme_bar=(UINT64)(UINTN)regs;
    onvme_iocq_phase=1; onvme_ready=TRUE; onvme_clock=fake_clock;

    /* A completed command prints nothing, a failed one its line, once. No stop. */
    complete(0);
    CHECK(stock_disk_rw(StockDiskRead,5,1,buffer)==StockDiskOk);
    complete(2);
    CHECK(stock_disk_rw(StockDiskWrite,6,1,buffer)==StockDiskError && !onvme_lost);
    CHECK(!stock_disk_report(&board,NULL));
    CHECK(is(serial,"HV:NVME:ERROR:W=1:LBA=0000000000000006:N=0000000000000001:ST=0000000000000002\r\n"));
    serial[0]=0;
    CHECK(!stock_disk_report(&board,NULL) && !serial[0]);

    /* A flush: no command and no line without a volatile write cache. With one
     * its status is the result, and the counters component prints flush 1, 2
     * and 4, not 3. */
#if !HV_DISK_CACHE
    CHECK(stock_disk_rw(StockDiskFlush,0,0,0)==StockDiskOk && onvme_iosq_tail==2 && !serial[0]);
    CHECK(stock_disk_rw(StockDiskHasCache,0,0,0)==StockDiskError);
    onvme_vwc=TRUE;
#endif
    CHECK(stock_disk_rw(StockDiskHasCache,0,0,0)==StockDiskOk && onvme_iosq_tail==2);
    /* The size is the drive's, and 0 when it was not brought up. */
    UINT64 sectors=1;
    onvme_nsze=0x2800000; onvme_ready=FALSE;
    CHECK(stock_disk_rw(StockDiskSize,0,0,(UINT8 *)&sectors)==StockDiskOk && !sectors);
    onvme_ready=TRUE;
    CHECK(stock_disk_rw(StockDiskSize,0,0,(UINT8 *)&sectors)==StockDiskOk && sectors==0x2800000 && onvme_iosq_tail==2);
    for (unsigned i=1;i<=4;++i) {
        complete(i==3?2:0);
        CHECK(stock_disk_rw(StockDiskFlush,0,0,0)==(i==3?StockDiskError:StockDiskOk) && onvme_iosq_tail==2+i);
    }
#if HV_DBG_COUNTERS
    CHECK(is(serial,"HV:NVME:FLUSH:N=0000000000000001:US=00000000000F4240\r\n"
                    "HV:NVME:FLUSH:N=0000000000000002:US=00000000000F4240\r\n"
                    "HV:NVME:FLUSH:N=0000000000000004:US=00000000000F4240\r\n"));
#else
    CHECK(!serial[0]);
#endif
    serial[0]=0;
    /* The failed one has a line of its own. */
    CHECK(!stock_disk_report(&board,NULL) && is(serial,"HV:NVME:FLUSHERROR:ST=0000000000000002\r\n"));
    /* So has the flush before a reset of the machine, and nothing is reset. */
    serial[0]=0; complete(0x80);
    CHECK(is(stock_machine_end(NULL,"GUEST RESET CF9",0),"RESET DISK FLUSH") && onvme_ready && !onvme_lost);
    CHECK(is(serial,"HV:NVME:FLUSHERROR:ST=0000000000000080\r\n"));
    /* Four of each kind in a run, counted apart: many failed reads do not hide a failed flush. */
    serial[0]=0;
    for (unsigned i=0;i<6;++i) { complete(0x4281); CHECK(stock_disk_rw(StockDiskRead,0x100+i,1,buffer)==StockDiskUnread); }
    CHECK(!stock_disk_report(&board,NULL));
    CHECK(is(serial,"HV:NVME:ERROR:W=0:LBA=0000000000000100:N=0000000000000001:ST=0000000000004281\r\n"
                    "HV:NVME:ERROR:W=0:LBA=0000000000000101:N=0000000000000001:ST=0000000000004281\r\n"
                    "HV:NVME:ERROR:W=0:LBA=0000000000000102:N=0000000000000001:ST=0000000000004281\r\n"));
    /* Only that status, of a read, is an unreadable sector: 181h is another
     * type, 286h another media error. */
    complete(0x181); CHECK(stock_disk_rw(StockDiskRead,0x100,1,buffer)==StockDiskError);
    complete(0x286); CHECK(stock_disk_rw(StockDiskRead,0x100,1,buffer)==StockDiskError);
    complete(0x281); CHECK(stock_disk_rw(StockDiskWrite,0x100,1,buffer)==StockDiskError);
    for (unsigned i=0;i<6;++i) { complete(0x80); CHECK(stock_disk_rw(StockDiskFlush,0,0,0)==StockDiskError); }
    serial[0]=0;
    CHECK(!stock_disk_report(&board,NULL));
    CHECK(is(serial,"HV:NVME:FLUSHERROR:ST=0000000000000080\r\n"
                    "HV:NVME:FLUSHERROR:ST=0000000000000080\r\n"));
    serial[0]=0;

    /* Slow commands: each is printed once, and they are no stop. */
    onvme_record(&onvme_slow_io[0],TRUE,0x1234,8,10000000ull);
    onvme_slow_count=1;
    CHECK(!stock_disk_report(&board,NULL));
    CHECK(is(serial,"HV:NVME:SLOW:W=1:LBA=0000000000001234:N=0000000000000008:MS=00000000000003E8\r\n"));
    serial[0]=0;
    CHECK(!stock_disk_report(&board,NULL) && !serial[0]);
    onvme_record(&onvme_slow_io[1],FALSE,7,1,225000000ull);
    onvme_slow_count=2;
    CHECK(!stock_disk_report(&board,NULL));
    CHECK(is(serial,"HV:NVME:SLOW:W=0:LBA=0000000000000007:N=0000000000000001:MS=00000000000057E4\r\n"));
    serial[0]=0;

    /* Nothing lost: the board starts, prints nothing, starts its clock and
     * hands the guest's disk commands to the callback above. */
    static StockCpuClock first;
    static StockSmpIpiVcpu record;
    /* A refused drive stops the run by its name before the clock starts. */
    onvme_refused="DISK SECTOR SIZE"; onvme_nlbaf=3; onvme_flbas=0x12; onvme_lbaf=0x020c0008u;
    CHECK(is(stock_board_cold(&board,arena,0,0,1,&record,&first),"DISK SECTOR SIZE") && !board.clock.epoch);
    CHECK(is(serial,"HV:NVME:FORMAT:NSZE=0000000002800000:NLBAF=0000000000000003:FLBAS=0000000000000012:LBAF=00000000020C0008\r\n"));
    onvme_refused=NULL; serial[0]=0;
    CHECK(!stock_board_cold(&board,arena,0,0,1,&record,&first) && !serial[0]);
    CHECK(board.clock.epoch==REF_COUNTER && board.clock.floor==REF_COUNTER && first.last_raw==REF_COUNTER);
    CHECK(board.ports.disk_rw==stock_disk_rw);
#if HV_FAULT_DISK
    CHECK(onvme_fault_armed);
    onvme_fault_armed=FALSE; /* the loss below is one without a completion, not the injected one */
#endif

    /* No completion: lost, not an error, and the run stops after the LOST line. */
    CHECK(stock_disk_rw(StockDiskWrite,0xba4f38,8,buffer)==StockDiskLost && onvme_lost);
    CHECK(stock_disk_rw(StockDiskRead,9,1,buffer)==StockDiskLost); /* refused after a loss: still lost */
    CHECK(is(stock_disk_report(&board,NULL),"DISK TIMEOUT"));
    CHECK(is(serial,"HV:NVME:LOST:W=1:LBA=0000000000BA4F38:N=0000000000000008:MS=000000000000EA60\r\n"));
    /* A reset asked for after that keeps the loss as its stop. */
    CHECK(is(stock_machine_end(NULL,"GUEST RESET CF9",0),"DISK TIMEOUT"));

#if HV_DBG_DISK
    /* The same loss by a probe read before the board starts: stock_board_cold
     * returns the stop, with the clock not started and no fault armed. */
    serial[0]=0;
    CHECK(is(stock_board_cold(&board,arena,0,0,1,&record,&first),"DISK TIMEOUT") && !board.clock.epoch);
    CHECK(is(serial,"HV:NVME:LOST:W=1:LBA=0000000000BA4F38:N=0000000000000008:MS=000000000000EA60\r\n"));
#if HV_FAULT_DISK
    CHECK(!onvme_fault_armed);
#endif
#endif
    puts("PASS stock_disk_stop: loss, slow lines and the DISK TIMEOUT stop");
    return 0;
}
