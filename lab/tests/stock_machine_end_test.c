/* Host test of the end of a run on the machine (firmware/stock_machine_end.h):
 * which stops reset or power off, in which order the steps come, and that a
 * failed step ends in its own stop without a reset. The firmware's services,
 * the disk and the serial port are fakes that write one letter each into a log.
 * With /DHV_TRIPLE_FAULT_RESET=1 a triple fault resets too; without it both of
 * its names stay stops. With /DHV_STOCK_SMP=2 the board also says how many
 * processors did not park.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_machine_end_test.c /Fobuild\stock_machine_end_test.obj /Febuild\stock_machine_end_test.exe */
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <intrin.h>
typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef uintptr_t UINTN;
typedef unsigned char BOOLEAN;
typedef wchar_t CHAR16;
typedef UINTN EFI_STATUS;
typedef struct { UINT32 a; UINT16 b, c; UINT8 d[8]; } EFI_GUID;
typedef enum { EfiResetCold, EfiResetWarm, EfiResetShutdown } EFI_RESET_TYPE;
#define EFI_SUCCESS 0
#define EFI_NOT_FOUND 14
#define EFI_VARIABLE_NON_VOLATILE 1
#define EFI_VARIABLE_BOOTSERVICE_ACCESS 2
#define EFI_VARIABLE_RUNTIME_ACCESS 4
typedef struct {
    EFI_STATUS (*GetVariable)(CHAR16 *, EFI_GUID *, UINT32 *, UINTN *, void *);
    EFI_STATUS (*SetVariable)(CHAR16 *, EFI_GUID *, UINT32, UINTN, void *);
    void (*ResetSystem)(EFI_RESET_TYPE, EFI_STATUS, UINTN, void *);
} EFI_RUNTIME_SERVICES;
#define TRUE 1
#define FALSE 0
#define COM1 0x3f8

/* D disk, W write of BootNext, T transmitter found empty, C cold reset, O power-off. */
static char steps[32], serial[256];
static struct {
    const char *disk, *lost;
    int current, next;      /* value of the variable, -1 = missing */
    int keep;               /* SetVariable succeeds and changes nothing */
    int refuse;             /* SetVariable returns an error */
    UINTN size;             /* size BootCurrent is reported with */
    int busy;               /* polls until the transmitter is empty */
    UINT32 attributes;
    int early;              /* boot services are still there: the processor state is the firmware's */
    unsigned writes, foreign;
    UINT64 cr0, cr0_written;
    unsigned fcw, mxcsr;
} m;
static jmp_buf out;
static const char *failed;

static void step(char c) { const size_t n=strlen(steps); if (n+1<sizeof(steps)) steps[n]=c; }
static void stock_uart(const char *s) { strcat_s(serial,sizeof(serial),s); }
static void stock_uart_hex(UINT64 v) { char b[17]; sprintf_s(b,sizeof(b),"%016llX",(unsigned long long)v); stock_uart(b); }
static __declspec(noreturn) void fail(const char *reason) { failed=reason; longjmp(out,1); }
static const char *onvme_shutdown(void) { step('D'); return m.disk; }
typedef struct { struct { UINT32 silent; } stop; } StockBoard;
typedef struct { int unused; } StockVcpu;
static StockBoard stock_board;
static StockVcpu stock_vcpu0;
static const char *stock_disk_report(const StockBoard *board, const StockVcpu *v)
{
    return board==&stock_board && v==&stock_vcpu0 ? m.lost : "REPORT OF ANOTHER VCPU";
}
static const char *run_ends;      /* the stop of the board's run */
static void *run_reservation;
static const char *run_standalone_l2(void *reservation) { step('R'); run_reservation=reservation; return run_ends; }
static UINT8 in_byte(UINT16 port)
{
    if (port!=COM1+5 || m.busy-->0) return 0x20;
    step('T');
    return 0x60;
}
static void write_cr0(UINT64 value) { m.cr0_written=value; }
static void load_fp(const void *image) { m.fcw=*(const UINT16 *)image; memcpy(&m.mxcsr,(const char *)image+0x18,4); }
#define __inbyte(port) in_byte((UINT16)(port))
#define __readcr0() (m.cr0)
#define __writecr0(value) write_cr0(value)
#define _fxrstor(image) load_fp(image)
#include "../../firmware/stock_machine_end.h"

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s [steps %s, serial %s]\n", __LINE__, #c, steps, serial); return 1; } } while (0)

static int global_guid(const EFI_GUID *g)
{
    static const UINT8 want[16]={0x61,0xdf,0xe4,0x8b,0xca,0x93,0xd2,0x11,0xaa,0x0d,0x00,0xe0,0x98,0x03,0x2b,0x8c};
    return !memcmp(g,want,16);
}
/* Every service finds the state of stock_runtime_ready() in place, and the line
 * that names the step printed. */
static void called(void)
{
    if (m.early) return;
    if (strncmp(serial,"HV:STOCK:FIRMWARE:",18)) ++m.foreign;
    if (m.fcw!=0x37f || m.mxcsr!=0x1f80 || m.cr0_written!=0x80010033) ++m.foreign;
}
static EFI_STATUS get_variable(CHAR16 *name, EFI_GUID *guid, UINT32 *attributes, UINTN *bytes, void *data)
{
    (void)attributes;
    called();
    const int current=!wcscmp(name,L"BootCurrent"), value=current?m.current:m.next;
    if ((!current && wcscmp(name,L"BootNext")) || !global_guid(guid)) { ++m.foreign; return EFI_NOT_FOUND; }
    if (value<0 || *bytes<2) return EFI_NOT_FOUND;
    *(UINT16 *)data=(UINT16)value;
    *bytes=current?m.size:2;
    return EFI_SUCCESS;
}
static EFI_STATUS set_variable(CHAR16 *name, EFI_GUID *guid, UINT32 attributes, UINTN bytes, void *data)
{
    step('W'); ++m.writes; m.attributes=attributes;
    called();
    if (wcscmp(name,L"BootNext") || !global_guid(guid) || bytes!=2) ++m.foreign;
    if (m.refuse) return EFI_NOT_FOUND;
    if (!m.keep) m.next=*(UINT16 *)data;
    return EFI_SUCCESS;
}
static void reset_system(EFI_RESET_TYPE type, EFI_STATUS status, UINTN bytes, void *data)
{
    called();
    if (status || bytes || data) ++m.foreign;
    step(type==EfiResetCold?'C':type==EfiResetShutdown?'O':'?');
}
static EFI_RUNTIME_SERVICES services={get_variable,set_variable,reset_system};

static void fresh(void)
{
    memset(steps,0,sizeof(steps)); memset(serial,0,sizeof(serial)); memset(&m,0,sizeof(m));
    m.current=3; m.next=-1; m.size=2; m.cr0=0x8001003f; failed=NULL;
}
/* The stop it returned, or NULL when the machine was reset; the fake reset comes back. */
static const char *end(const char *stop, UINT32 silent)
{
    if (setjmp(out)) return NULL;
    return stock_machine_end(&services,stop,silent);
}
/* The same through the hand-off: the run of the board first. */
static const char *whole(const char *stop, UINT32 silent)
{
    static int reservation;
    run_ends=stop; run_reservation=NULL; stock_board.stop.silent=silent;
    if (setjmp(out)) return run_reservation==&reservation ? NULL : "RESERVATION";
    return stock_run_to_the_end(&reservation);
}

/* The serial log is the line before the first service, then `rest`. */
static int said(const char *stop, const char *rest)
{
    char want[256];
    sprintf_s(want,sizeof(want),"HV:STOCK:FIRMWARE:%s\r\n%s",stop,rest);
    return !strcmp(serial,want);
}

int main(void)
{
    static const struct { const char *stop, *line; } resets[]={
        {"GUEST RESET CF9","HV:STOCK:RESET:HOW=CF9\r\n"}, {"GUEST RESET KBC","HV:STOCK:RESET:HOW=KBC\r\n"},
        {"GUEST RESET PORT92","HV:STOCK:RESET:HOW=PORT92\r\n"},
#if HV_TRIPLE_FAULT_RESET
        {"GUEST SHUTDOWN","HV:STOCK:RESET:HOW=SHUTDOWN\r\n"}, {"GUEST TRIPLE FAULT","HV:STOCK:RESET:HOW=SHUTDOWN\r\n"},
#endif
    };
    for (unsigned i=0;i<sizeof(resets)/sizeof(resets[0]);++i) {
        fresh(); m.busy=3;
        CHECK(!end(resets[i].stop,0) && !strcmp(steps,"DWTC") && said(resets[i].stop,resets[i].line));
        CHECK(m.next==3 && m.writes==1 && m.attributes==7 && !m.foreign && !strcmp(failed,"MACHINE RESET"));
        CHECK(m.fcw==0x37f && m.mxcsr==0x1f80 && m.cr0_written==0x80010033);
    }
    /* The value is there already: no write. */
    fresh(); m.next=3;
    CHECK(!end("GUEST RESET CF9",0) && !strcmp(steps,"DTC") && !m.writes);
    fresh(); m.next=4;
    CHECK(!end("GUEST RESET CF9",0) && !strcmp(steps,"DWTC") && m.next==3);
    /* A power-off leaves the variables alone. */
    fresh(); m.current=-1;
    CHECK(!end("GUEST POWEROFF",0) && !strcmp(steps,"DTO") && said("GUEST POWEROFF","HV:STOCK:POWEROFF\r\n") && !m.writes && !m.foreign);
    /* Every other stop, and a processor that did not park: nothing is touched. */
    static const char *const stops[]={"GUEST SLEEP STATE","DISK TIMEOUT","NESTED PAGE FAULT","GUEST RESET","GUEST RESET CF9 ",
#if !HV_TRIPLE_FAULT_RESET
        "GUEST SHUTDOWN","GUEST TRIPLE FAULT",
#endif
    };
    for (unsigned i=0;i<sizeof(stops)/sizeof(stops[0]);++i) {
        fresh();
        CHECK(end(stops[i],0)==stops[i] && !steps[0] && !serial[0]);
    }
    fresh(); { const char *stop="GUEST RESET CF9"; CHECK(end(stop,1)==stop && !steps[0] && !serial[0]); }
    fresh(); { const char *stop="GUEST POWEROFF"; CHECK(end(stop,2)==stop && !steps[0] && !serial[0]); }
    /* The disk: a lost command keeps its name, an error has its own; no reset. */
    fresh(); m.disk="RESET DISK FLUSH"; m.lost="DISK TIMEOUT";
    CHECK(!strcmp(end("GUEST RESET CF9",0),"DISK TIMEOUT") && !strcmp(steps,"D") && !serial[0]);
    fresh(); m.disk="RESET DISK SHUTDOWN";
    CHECK(!strcmp(end("GUEST POWEROFF",0),"RESET DISK SHUTDOWN") && !strcmp(steps,"D") && !serial[0]);
    /* BootCurrent missing or no UINT16; BootNext refused or not kept. */
    fresh(); m.current=-1;
    CHECK(!strcmp(end("GUEST RESET CF9",0),"RESET BOOTCURRENT") && !strcmp(steps,"D") && said("GUEST RESET CF9",""));
    fresh(); m.size=1;
    CHECK(!strcmp(end("GUEST RESET CF9",0),"RESET BOOTCURRENT") && !strcmp(steps,"D") && said("GUEST RESET CF9",""));
    fresh(); m.refuse=1;
    CHECK(!strcmp(end("GUEST RESET KBC",0),"RESET BOOTNEXT") && !strcmp(steps,"DW") && said("GUEST RESET KBC",""));
    fresh(); m.keep=1; m.next=9;
    CHECK(!strcmp(end("GUEST RESET KBC",0),"RESET BOOTNEXT") && !strcmp(steps,"DW") && said("GUEST RESET KBC","") && m.writes==1);
    /* The hand-off: the kept services are the ones called, a stop comes back as
     * it is, and one processor that did not park is enough to reset nothing.
     * Keeping them prints the boot option of this start and changes nothing. */
    fresh(); m.early=1; m.current=0x1a;
    stock_machine_keep(&services);
    CHECK(!strcmp(serial,"HV:STOCK:BOOTCURRENT=000000000000001A\r\n") && !steps[0] && !m.writes && !m.foreign);
    fresh(); m.early=1; m.current=-1;
    stock_machine_keep(&services);
    CHECK(!strcmp(serial,"HV:STOCK:BOOTCURRENT=NONE\r\n") && !steps[0] && !m.writes && !m.foreign);
    fresh();
    CHECK(!whole("GUEST RESET CF9",0) && !strcmp(steps,"RDWTC") && said("GUEST RESET CF9","HV:STOCK:RESET:HOW=CF9\r\n"));
    fresh(); { const char *stop="NESTED PAGE FAULT"; CHECK(whole(stop,0)==stop && !strcmp(steps,"R") && !serial[0]); }
#if HV_STOCK_SMP >= 2
    fresh(); { const char *stop="GUEST RESET CF9"; CHECK(whole(stop,1)==stop && !strcmp(steps,"R") && !serial[0]); }
#endif
    printf("PASS stock_machine_end: resets, power-off, order of the steps, and every refusal\n");
    return 0;
}
