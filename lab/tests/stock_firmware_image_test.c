/* Host contract test for the admission of firmware code by content
 * (firmware/stock_pei_admit.h, stock_image_pin.h): which fetches of the phase
 * from the first sealed page of the PEI volume to the DXE core are served, with
 * which rights, and under which name every other one stops. The exits go through
 * stock_page_exit(), so the order of the owners is under test too. The firmware
 * headers are included unchanged. Guest DRAM, its page tables and the firmware's
 * records are host memory; every exit is authored. No VM, MSR, device or guest
 * instruction.
 *
 * Without arguments the images are authored here and their pins computed from
 * them. The same cases run on the images of the pinned firmware when the test is
 * built with /DSTOCK_STAGED_PINS and the generated stock_pei_pins.h, and gets a
 * file with the images in the order of the pins:
 *   python lab\tests\stock_pei_layout_test.py --native EXE
 *
 * Windows and MSVC only (VirtualAlloc; #pragma include_alias).
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_firmware_image_test.c /Fobuild\stock_firmware_image_test.obj /Febuild\stock_firmware_image_test.exe
 * Also with /DHV_BUILD_DEBUG=0, and both again with /DHV_FAULT_DXE_CORE=1: the
 * dxe-core-changed image, where only injected() runs. With /DHV_STOCK_SMP=1 or
 * /DHV_STOCK_SMP=2 the same cases run in the board with per-processor bring-up
 * or with several vCPUs compiled in, and with /DHV_STOCK_SMP=2
 * /DHV_APSTART_OBSERVE=1 in the observation image. */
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
#if HV_STOCK_SMP
/* What the bring-up headers name of UEFI, in place of the EDK II headers: only
 * the members they use, and none of it is called here. */
#pragma include_alias(<Uefi.h>, <stdint.h>)
#define EFIAPI
#define EFI_SUCCESS 0
#define EFI_PAGE_SHIFT 12
#define EFI_MEMORY_DESCRIPTOR_VERSION 1
#define EFI_MEMORY_RUNTIME 0x8000000000000000ull
#define MAX_UINT64 UINT64_MAX
#define MAX_UINTN UINTPTR_MAX
typedef UINTN EFI_STATUS;
typedef UINT64 EFI_PHYSICAL_ADDRESS;
typedef enum { AllocateAnyPages, AllocateMaxAddress } EFI_ALLOCATE_TYPE;
typedef enum { EfiLoaderData=2 } EFI_MEMORY_TYPE;
typedef EFI_STATUS (EFIAPI *EFI_ALLOCATE_PAGES)(EFI_ALLOCATE_TYPE type, EFI_MEMORY_TYPE kind, UINTN pages, EFI_PHYSICAL_ADDRESS *at);
typedef struct { UINT32 Type; EFI_PHYSICAL_ADDRESS PhysicalStart; UINT64 VirtualStart, NumberOfPages, Attribute; } EFI_MEMORY_DESCRIPTOR;
struct EFI_BOOT_SERVICES { EFI_ALLOCATE_PAGES AllocatePages; };
struct EFI_SYSTEM_TABLE { UINTN NumberOfTableEntries; struct { UINT8 VendorGuid[16]; void *VendorTable; } *ConfigurationTable; };
#endif

static UINT64 test_msr(unsigned long index) { (void)index; return 0; }
#define __readmsr(index) test_msr(index)
/* One write-back range over everything, as in stock_npt_paths_test.c. */
static void test_cpuid(int r[4], int leaf)
{
    r[0]=r[1]=r[2]=r[3]=0;
    if (leaf==1) r[3]=1<<12;
    if ((unsigned)leaf==0x80000008u) r[0]=48;
    if ((unsigned)leaf==0x8000000au) { r[1]=0x8000; r[3]=1|(1<<6); }
    if ((unsigned)leaf==0x80000001u) r[3]=1<<26;
}
static UINT64 test_mtrr(UINT32 index)
{
    switch (index) {
    case 0xfe: return 0x508;
    case 0x2ff: return 0xc00;
    case 0x200: return 6;
    case 0x201: return 0x800;
    default: return 0;
    }
}
#define STOCK_NPT_RDMSR(index) test_mtrr((UINT32)(index))
#define STOCK_NPT_CPUID(regs,leaf) test_cpuid(regs,leaf)

#include "../../firmware/fixed_vmcb.h"
#if HV_STOCK_SMP
#include "../../firmware/stock_dram.h"
#endif
#include "../../firmware/q35_low_ram.h"
#include "../../firmware/hv_sha256.h"
static Q35LowRam stock_ram;
#include "../../firmware/w01_memory.h"
#include "../../firmware/stock_image_pin.h"
#ifdef STOCK_STAGED_PINS
#include "stock_pei_pins.h"
enum { Pins=sizeof stock_image_pins/sizeof stock_image_pins[0] };
#else
#pragma include_alias("stock_pei_pins.h", "hv_config.h")
enum { Pins=4 };
static W01ExecPagePin stock_pei_exec_pins[1];
static StockImagePin stock_image_pins[Pins];
#endif

static char serial[8192];
static void stock_uart(const char *s)
{
    const size_t used=strlen(serial), more=strlen(s);
    if (used+more<sizeof serial) memcpy(serial+used,s,more+1);
}
static void stock_uart_hex(UINT64 v)
{
    char b[17];
    b[16]=0;
    for (unsigned i=16;i;v>>=4) b[--i]="0123456789ABCDEF"[v&15];
    stock_uart(b);
}
static void stock_observe(const char *label, UINT64 value) { (void)label; (void)value; }
static void pkg_observe(const char *label, UINT64 value) { (void)label; (void)value; }
static void test_vmware(int r[4]) { r[0]=0x40000010; r[1]=0x61774d56; r[2]=0x4d566572; r[3]=0x65726177; }

#pragma warning(push)
#pragma warning(disable: 4505 4702)
#define __cpuid(r,leaf) test_vmware(r)
#include "../../firmware/stock_uefi.h"
#undef __cpuid
static void stock_ramfb_bind(StockPeiPorts *board) { (void)board; }
static void stock_scanout(uint64_t now_ns) { (void)now_ns; }
void StockSwitch(UINTN vmcb_pa, UINT64 frame[14], UINTN ext_host_pa, StockXstatePair *banks)
{ (void)vmcb_pa; (void)frame; (void)ext_host_pa; (void)banks; }
#if HV_STOCK_SMP /* what stock_ap_entry.asm and vcpu_gpr.asm supply; never called here */
void RunGprGuest(UINTN vmcb_pa, UINT64 frame[14]) { (void)vmcb_pa; (void)frame; }
void StockApEntry(void) {}
void StockApFault(void) {}
void StockApLoadTables(const UINT8 *gdtr, const UINT8 *idtr, UINT16 tss) { (void)gdtr; (void)idtr; (void)tss; }
__declspec(noreturn) void StockApPark(void) { for (;;) {} }
StockSmpApRow *StockApTable;
UINT32 StockApCount;
UINT8 StockApEarlyIdtr[10];
#endif
#if HV_STOCK_SMP >= 2
void StockAbsorbWindow(volatile int64_t *taken) { (void)taken; }
void StockSleepWindow(volatile int64_t *taken) { (void)taken; }
void StockNmiGate(void) {}
volatile long StockNmiBoardStop;
volatile UINT32 *StockApMarks[256];
#endif
#pragma warning(pop)

static const char *name="-";
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s [%s]\n%s",__LINE__,#c,name,serial); return 1; } } while (0)

#define FINAL (1ull<<32)
/* Guest-physical layout. The firmware's data lie apart from its images. */
#define TABLES 0x300000ull      /* guest PML4, PDPT, three page directories */
#define DATA   0x400000ull      /* IDT, PEI Services pointer, record list */
#define SHADOW 0x7ff79000ull    /* the sealed PEI core */
#define HIGH   0x7fa00000ull    /* the last three blocks of DRAM */
enum { HighPages=3*512 };
#define PEIFV_PAGE (W01PeiFvGpa+0x7000ull)
#define MODULE_AT(i) (0x7fc40000ull+(i)*0x11000ull)
/* Load addresses of the core as observed with one, two and four processors
 * (trials 311, 312 and 302). The last one spans two blocks. */
static const UINT64 bases[3]={0x7fc15000ull,0x7fc0a000ull,0x7fbf8000ull};

static _Alignas(4096) UINT8 vmcb[4096], second_vmcb[4096];
static _Alignas(4096) UINT8 arena_bytes[StandaloneGuestPages*4096];
static StockArena *const arena=(StockArena *)arena_bytes;
static UINT64 frame[14];
static UINT8 *dram;
static StockBoard board;
static StockVcpu vcpu, second;
static UINT8 files[Pins][0x25000]; /* the image of each pin as its file holds it */
static unsigned core;              /* index of the core's pin */

static UINT32 get32(const UINT8 *p) { UINT32 v; memcpy(&v,p,4); return v; }
static void put16(UINT8 *p, unsigned v) { p[0]=(UINT8)v; p[1]=(UINT8)(v>>8); }
static void put32(UINT8 *p, UINT32 v) { memcpy(p,&v,4); }
static void put64(UINT8 *p, UINT64 v) { memcpy(p,&v,8); }
static UINT8 *optional(UINT8 *m) { return m+get32(m+0x3c)+24; }

#ifndef STOCK_STAGED_PINS
/* An image with one section each for code, data and relocations. Its fixups are
 * 8 bytes and more apart; some are not aligned, and some lie across the end of a
 * 64-byte block. */
static void author(unsigned n, UINT32 bytes, UINT32 headers, UINT32 data, UINT32 reloc, UINT32 entry, UINT64 preferred, UINT32 is_core)
{
    UINT8 *m=files[n], *opt=m+0x80+24, *s=opt+240;
    UINT32 x=0x1234567u*(n+1);
    for (UINT32 i=headers;i<reloc;++i) { x=x*1664525u+1013904223u; m[i]=(UINT8)(x>>24); }
    m[0]='M'; m[1]='Z'; put32(m+0x3c,0x80); put32(m+0x80,0x4550);
    put16(m+0x84,0x8664); put16(m+0x86,3); put16(m+0x94,240); put16(opt,0x20b);
    put32(opt+16,entry); put64(opt+24,preferred); put32(opt+56,bytes); put32(opt+60,headers); put32(opt+108,16);
    const UINT32 at[4]={headers,data,reloc,bytes}, flags[3]={0x60000020u,0xc0000040u,0x42000040u};
    for (unsigned i=0;i<3;++i) { put32(s+40*i+8,at[i+1]-at[i]); put32(s+40*i+12,at[i]); put32(s+40*i+36,flags[i]); }
    UINT8 *t=m+reloc;
    for (UINT32 page=headers&~0xfffu;page<reloc;page+=0x1000) {
        static const UINT32 offsets[4]={0x43c,0x448,0x7fd,0xe00};
        UINT32 size=8;
        for (unsigned i=0;i<4;++i) {
            const UINT32 where=page+offsets[i];
            if (where<headers || where+8>reloc || t+size+4>m+bytes) continue;
            put16(t+size,0xa000|offsets[i]); size+=2;
            put64(m+where,preferred+(where*7)%bytes);
        }
        if (size==8) continue;
        if (size&2) { put16(t+size,0); size+=2; }
        put32(t,page); put32(t+4,size); t+=size;
    }
    put32(opt+152,reloc); put32(opt+156,(UINT32)(t-(m+reloc)));
    StockImagePin *p=&stock_image_pins[n];
    p->bytes=bytes; p->entry=entry; p->preferred=preferred; p->core=is_core;
    for (unsigned i=0;i<16;++i) p->name[i]=(UINT8)(0x31*(n+1)+i);
    hv_sha256(m,bytes,p->sha256);
}
#endif

/* What the firmware's loader does: copy, relocate, write the address. */
static void load(unsigned n, UINT64 base)
{
    UINT8 *m=dram+base, *opt;
    memset(m,0,(stock_image_pins[n].bytes+0xfffu)&~0xfffu);
    memcpy(m,files[n],stock_image_pins[n].bytes);
    opt=optional(m);
    const UINT64 delta=base-stock_image_pins[n].preferred;
    for (UINT32 at=get32(opt+152), end=at+get32(opt+156);at<end;at+=get32(m+at+4))
        for (UINT32 e=at+8;e<at+get32(m+at+4);e+=2) {
            const unsigned fix=m[e]|m[e+1]<<8;
            UINT64 v;
            if (!(fix>>12)) continue;
            memcpy(&v,m+get32(m+at)+(fix&0xfff),8); put64(m+get32(m+at)+(fix&0xfff),v+delta);
        }
    put64(opt+24,base);
}

/* The record list; its first record is not read. */
static UINT64 list_end;
static void list_seal(void)
{
    put64(dram+DATA+0x2000+list_end,0x0008ffff);
    put64(dram+DATA+0x2000+48,DATA+0x2000+list_end);
}
static void list_cold(void)
{
    memset(dram+DATA,0,0x10000);
    put64(dram+DATA+0x100,DATA+0x1000);          /* in front of the IDT */
    put64(dram+DATA+0x1000+0xc0,DATA+0x2000);
    put64(dram+DATA+0x2000,0x00380001);
    list_end=56; list_seal();
}
static UINT8 *record(UINT64 base, UINT64 bytes, UINT32 type)
{
    UINT8 *r=dram+DATA+0x2000+list_end;
    memset(r,0,48); put32(r,0x00300002); put64(r+24,base); put64(r+32,bytes); put32(r+40,type);
    list_end+=48; list_seal();
    return r;
}
static UINT8 *module(UINT64 base, UINT64 bytes, UINT64 entry)
{
    static const UINT8 guid[16]={0x75,0x19,0xe2,0xf8,0x99,0x08,0x58,0x4f,0xa4,0xbe,0x55,0x25,0xa9,0xc6,0xd7,0x7a};
    UINT8 *r=record(base,bytes,3);
    put32(r,0x00480002); memcpy(r+8,guid,16); memcpy(r+48,stock_image_pins[core].name,16); put64(r+64,entry);
    list_end+=24; list_seal();
    return r;
}
static UINT64 pages(unsigned n) { return (stock_image_pins[n].bytes+0xfffull)&~0xfffull; }
static UINT64 entry_of(unsigned n, UINT64 base) { return base+stock_image_pins[n].entry; }
static void place(unsigned n, UINT64 base) { load(n,base); record(base,pages(n),3); }
static UINT8 *place_core(UINT64 base)
{
    place(core,base);
    return module(base,pages(core),entry_of(core,base));
}

/* Rights of a page as the processor would find them: 1 read, 2 write, 4 execute. */
static unsigned rights(UINT64 gpa)
{
    const UINT64 pde=w01_table(arena,W01PdRam+(UINTN)(gpa>>30))[(gpa>>21)&511];
    UINT64 leaf=pde, frame_pa=(pde&0x000fffffffe00000ull)+(gpa&0x1ff000);
    if (!(pde&0x80)) {
        leaf=((const UINT64 *)(UINTN)(pde&0x000ffffffffff000ull))[(gpa>>12)&511];
        frame_pa=leaf&0x000ffffffffff000ull;
    }
    if (!(leaf&1) || frame_pa!=(UINTN)dram+(gpa&~0xfffull)) return 0x80;
    return 1u|(leaf&2?2u:0u)|(leaf>>63?0u:4u);
}
static UINT8 before[HighPages];
static void snapshot(void) { for (unsigned i=0;i<HighPages;++i) before[i]=(UINT8)rights(HIGH+i*4096ull); }

static void cpu(UINT8 *v)
{
    memset(v,0,4096);
    for (unsigned k=0;k<1;++k) {
        UINT8 *const vmcb_of=v;
#define vmcb vmcb_of
        FIELD(UINT64,NpEnable)=1; FIELD(UINT64,NestedCr3)=(UINTN)w01_page(arena,Pml4);
        FIELD(UINT64,Cr0)=0x80000033u; FIELD(UINT64,Cr3)=TABLES; FIELD(UINT64,Cr4)=0x6f8;
        FIELD(UINT64,GuestEfer)=SVME|0xd01; FIELD(UINT16,Cs+2)=0x29b; FIELD(UINT32,Cs+4)=0xffffffffu;
        FIELD(UINT64,Dr6)=0xffff0ff0u; FIELD(UINT64,Dr7)=0x400; FIELD(UINT64,Flags)=2; FIELD(UINT64,0x488)=DATA+0x108;
#undef vmcb
    }
}

/* The cold board with its one guest in 64-bit code; no phase yet. */
static int cold(void)
{
    memset(arena_bytes,0,sizeof arena_bytes); memset(frame,0,sizeof frame); serial[0]=0;
    memset(&vcpu,0,sizeof vcpu); memset(&second,0,sizeof second); memset(&board,0,sizeof board);
    stock_dxe_registry_count=0; stock_dxe_deferred_count=0;
#if HV_STOCK_SMP >= 2
    stock_apstart_grant_count=0;
#endif
#if HV_APSTART_OBSERVE
    stock_apstart_core_told=FALSE;
#endif
    if (!q35_low_ram_bind(&stock_ram,(UINTN)dram,Q35_LOW_DRAM_BYTES)) return 0;
    w01_memory(arena);
    cpu(vmcb); cpu(second_vmcb);
    if (!stock_npt_owned(vmcb,arena,TRUE)) return 0;
    for (unsigned n=0;n<1024;++n) /* stock_flash_xip_cold */
        if (stock_xip_frame(W01_FLASH_GPA+n*4096)) w01_table(arena,W01PtFlash+n/512)[n%512]&=~W01_NX;
    static const unsigned slot[3]={0,1,3};
    memset(dram+TABLES,0,0x5000);
    put64(dram+TABLES,(TABLES+0x1000)|3);
    for (unsigned n=0;n<3;++n) {
        const UINT64 pd=TABLES+0x2000+n*0x1000;
        put64(dram+TABLES+0x1000+8*slot[n],pd|3);
        for (unsigned i=0;i<512;++i) put64(dram+pd+8*i,(((UINT64)slot[n]<<30)+((UINT64)i<<21))|0x83);
    }
    static const StockPeiPorts fresh=STOCK_PEI_COLD(&stock_ram);
    static const StockXapic fresh_apic=STOCK_XAPIC_COLD;
    board.arena=arena; board.ports=fresh; board.features=(1u<<3)|(1u<<7);
    vcpu.vmcb=vmcb; vcpu.apic=fresh_apic; second.vmcb=second_vmcb; second.apic=fresh_apic;
    stock_event_init(&vcpu.events,board.features); stock_event_init(&second.events,board.features);
    list_cold();
    return 1;
}
/* Whether the last exit reached an owner behind stock_firmware_fetch(). The
 * last of them, stock_lazy_exec_page(), writes `stage` on every call, so a
 * value it never writes shows whether it ran; the one before it serves the
 * fetch itself, which rights() shows, or adds to the image registry. */
static BOOLEAN later_owner;
static const char *exits(StockVcpu *v, UINT64 info1, UINT64 gpa, UINT64 rip)
{
    UINT8 *const vmcb_of=v->vmcb;
    const unsigned images=stock_dxe_registry_count;
    v->lazy.stage=~0ull;
    serial[0]=0;
#define vmcb vmcb_of
    FIELD(UINT64,ExitCode)=0x400; FIELD(UINT64,Info1)=info1; FIELD(UINT64,Info2)=gpa; FIELD(UINT64,Rip)=rip;
    FIELD(UINT8,TlbControl)=0;
#undef vmcb
    const char *stop=stock_page_exit(v->vmcb,v,&board,frame);
    later_owner=v->lazy.stage!=~0ull || stock_dxe_registry_count!=images;
    return stop;
}
/* The bench reports the page of a fetch fault, not the byte. */
static const char *fetch(UINT64 rip) { return exits(&vcpu,FINAL|0x15,rip&~0xfffull,rip); }
static const char *store(UINT64 gpa, UINT64 rip) { return exits(&vcpu,FINAL|7,gpa,rip); }

/* The first page of the PEI volume is sealed: the phase lasts. */
static int enter_volume(void)
{
    W01ExecPagePin pin={.gpa=PEIFV_PAGE};
    hv_sha256(dram+PEIFV_PAGE,4096,pin.sha256);
#ifdef STOCK_STAGED_PINS
    return w01_seal_exec_page(vmcb,arena,&pin);
#else
    stock_pei_exec_pins[0]=pin;
    return !fetch(PEIFV_PAGE+0x10) && rights(PEIFV_PAGE)==5;
#endif
}
/* The PEI core is sealed, as stock_seal_shadow() leaves it (its content is the
 * subject of stock_dram_npt_test.c). */
static void seal_pei_core(void)
{
    const UINT64 window=SHADOW&~0x1fffffull;
    for (unsigned i=0;i<512;++i) {
        const UINT64 gpa=window+i*4096ull;
        w01_table(arena,StockShadowPt)[i]=(stock_ram.backing_pa+gpa)|(gpa>=SHADOW && gpa<SHADOW+0x8000?5ull:(W01_NX|7ull));
    }
    w01_link(arena,W01PdRam+(UINTN)(window>>30),(UINTN)((window>>21)&511),StockShadowPt);
    w01_table(arena,StockShadowInfo)[0]=SHADOW; w01_table(arena,StockShadowInfo)[1]=DATA+0x2000;
}
static int phase(void)
{
    CHECK(cold()); CHECK(enter_volume());
    seal_pei_core();
    CHECK(stock_firmware_phase(arena) && stock_npt_owned(vmcb,arena,FALSE));
    snapshot();
    return 0;
}

/* The image of pin `n` at `base` has just been admitted: the rights of its pages
 * follow from its own section table, no other page of the three blocks changed,
 * a flush is requested and the audit accepts the tables. */
static int admitted(unsigned n, UINT64 base)
{
    const UINT8 *opt=optional(files[n]), *s=opt+240;
    for (unsigned i=0;i<HighPages;++i) {
        const UINT64 gpa=HIGH+i*4096ull;
        unsigned want=before[i];
        if (gpa>=base && gpa<base+pages(n)) {
            want=3;
            for (unsigned k=0;k<*(const UINT16 *)(opt-18);++k) {
                const UINT32 size=get32(s+40*k+8), va=get32(s+40*k+12);
                if ((get32(s+40*k+36)&0x20000000u) && gpa<base+va+size && gpa+4096>base+va) want=5;
            }
        }
        if (rights(gpa)!=want) { printf("page %llx: rights %x, want %x\n",(unsigned long long)gpa,rights(gpa),want); return 0; }
    }
    return FIELD(UINT8,TlbControl)==3 && stock_npt_owned(vmcb,arena,FALSE);
}
/* Refused under `stop` for the reason `why`: no page became executable and no
 * later owner was asked. */
static int refused(const char *got, const char *stop, const char *why)
{
    char tail[64];
    snprintf(tail,sizeof tail,":WHY=%s\r\n",why);
    if (!got || strcmp(got,stop) || !strstr(serial,"HV:FWIMAGE:REFUSED:GPA=") || !strstr(serial,tail)) {
        printf("stop %s\n",got?got:"none"); return 0;
    }
    for (unsigned i=0;i<HighPages;++i) if (rights(HIGH+i*4096ull)!=before[i]) return 0;
    return !later_owner && !stock_pe_record(arena)->core && stock_firmware_phase(arena);
}
#define CORE_STOP "DXE CORE CONTENT"
#define OTHER_STOP "FIRMWARE FETCH BEFORE DXE CORE"

static UINT32 section_at(unsigned n, UINT32 flag, UINT32 *size)
{
    const UINT8 *s=optional(files[n])+240;
    while (!(get32(s+36)&flag)) s+=40;
    *size=get32(s+8);
    return get32(s+12);
}

/* Every PEI module and then the core, at every load address, in blocks that are
 * one page, split by the modules, or split by another owner. */
static int served(void)
{
    static const char *const how[3]={"whole blocks","split by PEI modules","split by a start page"};
    for (unsigned b=0;b<3;++b) for (unsigned split=0;split<3;++split) {
        const UINT64 base=bases[b], entry=entry_of(core,base);
        name=how[split]; CHECK(!phase());
        if (split==1) {
            for (unsigned n=0;n<Pins;++n) {
                if (n==core) continue;
                place(n,MODULE_AT(n)); snapshot();
                CHECK(!fetch(entry_of(n,MODULE_AT(n)))); CHECK(admitted(n,MODULE_AT(n)));
                CHECK(stock_firmware_phase(arena));
            }
        } else if (split==2) {
            /* As a page for a starting processor would leave it: the block has a
             * table of the pool, and a page beside the image is executable. */
            const UINT64 window=(base+pages(core)-1)&~0x1fffffull, page=window+0x33000;
            UINT64 *pt;
            CHECK(stock_dxe_rebuild_window(vmcb,arena,window,0) && stock_dxe_window_table(arena,window,&pt));
            pt[0x33]=(stock_ram.backing_pa+page)|5ull;
            if (page>=base && page<base+pages(core)) pt[0x33]=(stock_ram.backing_pa+page)|W01_NX|7ull;
        }
        snapshot();
        place_core(base);
        CHECK(!fetch(entry));
        CHECK(FIELD(UINT64,Rip)==entry && stock_pe_record(arena)->core==base && !stock_firmware_phase(arena));
        if (split!=2) CHECK(admitted(core,base));
        for (unsigned i=0;i<HighPages;++i) { /* the start page kept its right */
            const UINT64 gpa=HIGH+i*4096ull;
            if (gpa<base || gpa>=base+pages(core)) CHECK(rights(gpa)==before[i]);
        }
        CHECK(rights(base)==3 && rights(entry)==5 && rights(base+pages(core)-1)==3);
#if HV_DBG_BOOT
        CHECK(strstr(serial,"HV:DXECORE:BASE=") && strstr(serial,b==2?":BLOCKS=0000000000000002\r\n":":BLOCKS=0000000000000001\r\n"));
#endif
#if HV_APSTART_OBSERVE
        CHECK(strstr(serial,"HV:APSTART:DXECORE:CHECKED:BASE="));
#endif
    }
    CHECK((bases[2]>>21)!=((bases[2]+pages(core)-1)>>21)); /* the third address does span two blocks */
    name="exact fault address"; CHECK(!phase());
    place_core(bases[1]);
    CHECK(!exits(&vcpu,FINAL|0x11,entry_of(core,bases[1]),entry_of(core,bases[1])) && admitted(core,bases[1]));
    return 0;
}

/* One byte changed in the core, at every load address. */
static int changed_core(void)
{
    UINT32 code_size, data_size;
    const UINT32 code=section_at(core,0x20000000u,&code_size), data=section_at(core,0x80000000u,&data_size);
    const UINT8 *opt=optional(files[core]);
    const UINT32 table=get32(opt+152), entry=stock_image_pins[core].entry;
    const struct { const char *what; UINT32 at; } byte[]={
        {"first byte of the code",code},{"byte at the entry",entry},{"last byte of the code",code+code_size-1},
        {"first byte of the data",data},{"middle of the data",data+data_size/2},{"last byte of the data",data+data_size-1},
        {"page of a relocation block",table+1},{"a relocation",table+8},{"last byte of the image",stock_image_pins[core].bytes-1},
        {"a relocated word",get32(files[core]+table)+(get32(files[core]+table+8)&0xfff)},
        {"ImageBase",(UINT32)(opt-files[core])+24+3},{"DOS header",0x20}};
    for (unsigned b=0;b<3;++b) for (unsigned i=0;i<sizeof byte/sizeof byte[0];++i) for (unsigned named=0;named<2;++named) {
        name=byte[i].what; CHECK(!phase());
        if (named) place_core(bases[b]); else place(core,bases[b]);
        dram[bases[b]+byte[i].at]^=1;
        /* Without its module record nothing says that it is the core. */
        CHECK(refused(fetch(entry_of(core,bases[b])),named?CORE_STOP:OTHER_STOP,"CONTENT"));
        dram[bases[b]+byte[i].at]^=1; /* and it was this byte */
        if (named) CHECK(!fetch(entry_of(core,bases[b])) && admitted(core,bases[b]) && stock_pe_record(arena)->core==bases[b]);
        else CHECK(refused(fetch(entry_of(core,bases[b])),CORE_STOP,"MODULE RECORD"));
    }
    return 0;
}

/* The dxe-core-changed image: a PEI module is served unchanged, and the correct
 * core is refused for its content because one byte of its code was changed. */
static int injected(void)
{
    static UINT8 loaded[0x25000];
    const unsigned module_pin=core?0:1;
    UINT32 size;
    const UINT32 code=section_at(core,0x20000000u,&size);
    for (unsigned b=0;b<3;++b) {
        name="injected change"; CHECK(!phase());
        place(module_pin,MODULE_AT(module_pin)); CHECK(!fetch(entry_of(module_pin,MODULE_AT(module_pin))));
        CHECK(admitted(module_pin,MODULE_AT(module_pin)));
        place_core(bases[b]); snapshot();
        memcpy(loaded,dram+bases[b],stock_image_pins[core].bytes);
        CHECK(refused(fetch(entry_of(core,bases[b])),CORE_STOP,"CONTENT"));
        unsigned changed=0;
        for (UINT32 i=0;i<stock_image_pins[core].bytes;++i)
            if (loaded[i]!=dram[bases[b]+i]) { ++changed; CHECK(i>=code && i<code+size); }
        CHECK(changed==1);
    }
    return 0;
}

/* The core's bytes are right; what the firmware says of it, its header or the
 * fetch is not. */
static int described_core(void)
{
    const UINT64 base=bases[1], entry=entry_of(core,base), size=pages(core);
    UINT8 *r;
    name="no module record"; CHECK(!phase()); place(core,base);
    CHECK(refused(fetch(entry),CORE_STOP,"MODULE RECORD"));
    name="module record elsewhere"; CHECK(!phase()); place(core,base); module(base-0x100000,size,entry);
    CHECK(refused(fetch(entry),CORE_STOP,"MODULE RECORD"));
    name="module record length"; CHECK(!phase()); r=place_core(base); put64(r+32,size+0x1000);
    CHECK(refused(fetch(entry),CORE_STOP,"SIZE"));
    name="module record entry"; CHECK(!phase()); r=place_core(base); put64(r+64,entry+1);
    CHECK(refused(fetch(entry),CORE_STOP,"MODULE RECORD"));
    name="module record of another length than the pages"; CHECK(!phase()); r=place_core(base); put64(r+32,size+0x1000); record(base,size,3);
    CHECK(refused(fetch(entry),CORE_STOP,"MODULE RECORD"));
    for (unsigned at=8;at<24;at+=8) {
        name="the core's name in a record of another kind"; CHECK(!phase()); place_core(base); r=module(base,size,entry); r[at]^=1;
        CHECK(!fetch(entry) && admitted(core,base));
    }
    name="two module records"; CHECK(!phase()); place_core(base); module(base,size,entry);
    CHECK(refused(fetch(entry),CORE_STOP,"MODULE RECORD"));
    name="record of another memory type"; CHECK(!phase()); place(core,base); r=place_core(base); put32(r+40,4);
    put32(dram+DATA+0x2000+56+40,4); put32(dram+DATA+0x2000+56+48+40,4);
    CHECK(refused(fetch(entry),OTHER_STOP,"NO RECORD"));
    name="SizeOfImage"; CHECK(!phase()); place_core(base); put32(optional(dram+base)+56,(UINT32)size-0x1000);
    CHECK(refused(fetch(entry),CORE_STOP,"HEADER")); /* its last section does not fit any more */
    name="AddressOfEntryPoint"; CHECK(!phase()); place_core(base); put32(optional(dram+base)+16,stock_image_pins[core].entry+1);
    CHECK(refused(fetch(entry),CORE_STOP,"NO SUCH IMAGE"));
    name="signature"; CHECK(!phase()); place_core(base); dram[base]=0;
    CHECK(refused(fetch(entry),CORE_STOP,"HEADER"));
    name="not the entry"; CHECK(!phase()); place_core(base);
    CHECK(refused(fetch(entry+1),CORE_STOP,"ENTRY"));
    CHECK(refused(fetch(entry+0x1000),CORE_STOP,"ENTRY"));
    name="fault on another page"; CHECK(refused(exits(&vcpu,FINAL|0x15,(entry&~0xfffull)+0x1000,entry),CORE_STOP,"ENTRY"));
    name="translation"; CHECK(!phase()); place_core(bases[2]);
    put64(dram+TABLES+0x3000+8*((0x7fa00000ull>>21)&511),0x7f800083ull); /* the first block of the image is mapped elsewhere */
    CHECK(refused(fetch(entry_of(core,bases[2])),CORE_STOP,"TRANSLATION"));
    /* The same behind the entry: every page counts, not the first alone. */
    name="translation of the last pages"; CHECK(!phase());
    { const UINT64 split=0x7fc00000ull, at=split-((stock_image_pins[core].entry&~0xfffull)+0x4000);
      place_core(at); CHECK(entry_of(core,at)<split && at+pages(core)>split);
      put64(dram+TABLES+0x3000+8*((split>>21)&511),0x7f800083ull);
      CHECK(refused(fetch(entry_of(core,at)),CORE_STOP,"TRANSLATION")); }
    name="no room for the image"; CHECK(!phase()); place_core(base); stock_pe_record(arena)->count=STOCK_PE_IMAGES;
    CHECK(refused(fetch(entry),CORE_STOP,"TABLE"));
    name="image in the first block"; CHECK(!phase()); place_core(0x100000ull); /* split for the PC hole, by no owner of images */
    CHECK(refused(fetch(entry_of(core,0x100000ull)),CORE_STOP,"TABLE"));
    name="no table left for a second block"; CHECK(!phase());
    { const unsigned n=core?0:1; const UINT64 pool=stock_dxe_next_pool;
      place(n,MODULE_AT(n)); CHECK(!fetch(entry_of(n,MODULE_AT(n)))); /* takes the fixed table */
      place_core(bases[2]); snapshot(); stock_dxe_next_pool=StockDxePoolPages;
      const UINT64 *const link=&w01_table(arena,W01PdRam+1)[(bases[2]>>21)&511], was=*link;
      const char *stop=fetch(entry_of(core,bases[2]));
      stock_dxe_next_pool=pool; CHECK(refused(stop,CORE_STOP,"TABLE") && *link==was); /* still one large page */ }
    name="a leaf with another frame"; CHECK(!phase());
    { const unsigned n=core?0:1; place(n,MODULE_AT(n)); CHECK(!fetch(entry_of(n,MODULE_AT(n)))); }
    place_core(base); w01_table(arena,StockPePt)[((base+0x3000)>>12)&511]^=0x1000; snapshot();
    CHECK(refused(fetch(entry),CORE_STOP,"TABLE"));
    name="a table without an owner"; CHECK(!phase()); place_core(base);
    for (unsigned i=0;i<512;++i) w01_table(arena,StockDxeInfo)[i]=(stock_ram.backing_pa+(base&~0x1fffffull)+i*4096ull)|W01_NX|7ull;
    w01_link(arena,W01PdRam+1,(UINTN)((base>>21)&511),StockDxeInfo);
    CHECK(refused(fetch(entry),CORE_STOP,"TABLE"));
    name="a block with another frame"; CHECK(!phase()); place_core(base);
    w01_table(arena,W01PdRam+1)[(base>>21)&511]^=0x200000;
    { const char *stop=fetch(entry); CHECK(stop && !strcmp(stop,"NPF HOST TERMINAL")); }
    return 0;
}

/* PEI modules and code that is none. */
static int other_code(void)
{
    for (unsigned n=0;n<Pins;++n) {
        if (n==core) continue;
        const UINT64 base=MODULE_AT(n), entry=entry_of(n,base);
        name="PEI module: every page of its bytes"; CHECK(!phase()); place(n,base);
        for (UINT32 at=0x20;at<stock_image_pins[n].bytes;at+=0x3c1) {
            dram[base+at]^=0x40;
            const char *stop=fetch(entry);
            CHECK(stop && !strcmp(stop,OTHER_STOP) && !stock_pe_record(arena)->count);
            dram[base+at]^=0x40;
        }
        CHECK(!fetch(entry) && admitted(n,base));
        for (unsigned at=48;at<64;at+=8) { /* either half of the file name differs from the core's */
            name="PEI module with a module record of its own"; CHECK(!phase()); place(n,base); module(base,pages(n),entry)[at]^=1;
            CHECK(!fetch(entry) && admitted(n,base) && stock_firmware_phase(arena));
        }
        name="PEI module named as the core"; CHECK(!phase()); place(n,base); module(base,pages(n),entry);
        CHECK(refused(fetch(entry),CORE_STOP,"MODULE RECORD"));
        name="PEI module after the core was named"; CHECK(!phase()); place_core(bases[0]-0x100000); place(n,base); snapshot();
        CHECK(!fetch(entry) && admitted(n,base) && stock_firmware_phase(arena));
    }
    const UINT64 page=0x7fb00000ull;
    name="no record"; CHECK(!phase());
    CHECK(refused(fetch(page+0x10),OTHER_STOP,"NO RECORD"));
    name="record without an image"; record(page,0x3000,3);
    CHECK(refused(fetch(page+0x10),OTHER_STOP,"HEADER"));
    name="record outside DRAM"; record(page,0x80000000ull,3);
    CHECK(refused(fetch(page+0x10),OTHER_STOP,"RECORD"));
    name="record that begins inside a page"; CHECK(!phase()); record(page-0xff8,0x2000,3);
    CHECK(refused(fetch(page+0x10),OTHER_STOP,"RECORD"));
    name="record that ends inside a page"; CHECK(!phase()); record(page,0x1008,3);
    CHECK(refused(fetch(page+0x10),OTHER_STOP,"RECORD"));
    name="record of another kind"; CHECK(!phase()); put32(record(page,0x3000,3),0x00300003);
    CHECK(refused(fetch(page+0x10),OTHER_STOP,"NO RECORD"));
    /* Where its length and type would be, the next record lies. */
    name="allocation record that ends early"; CHECK(!phase());
    { UINT8 *q=record(page,0,0); put32(q,0x00200002); put32(q+32,0x00180004); put64(q+40,3); list_end+=8; list_seal(); }
    CHECK(refused(fetch(page+0x10),OTHER_STOP,"NO RECORD"));
    name="list without an end marker"; CHECK(!phase()); record(page,0x3000,3); put64(dram+DATA+0x2000+list_end,0x0008fffe);
    CHECK(refused(fetch(page+0x10),OTHER_STOP,"NO RECORD LIST"));
    /* A record length the list cannot have, with an end marker wherever a walk
     * that followed it would look next. */
    for (unsigned k=0;k<4;++k) {
        static const UINT32 length[4]={0,4,12,0x100};
        name="record of an impossible length"; CHECK(!phase()); record(page,0x3000,3);
        UINT8 *q=dram+DATA+0x2000+list_end;
        put64(q,0xfffe|length[k]<<16); put32(q+8,0x0008ffff); put32(q+12,0x0008ffff); put32(q+0x100,0x0008ffff);
        list_end+=16; list_seal();
        CHECK(refused(fetch(page+0x10),OTHER_STOP,"NO RECORD LIST"));
    }
    for (unsigned k=0;k<4;++k) {
        static const char *const what[4]={"end of the list not aligned","end of the list before its first record",
                                          "list longer than 2 MiB","end of the list on a page mapped elsewhere"};
        name=what[k]; CHECK(!phase()); record(page,0x3000,3);
        const UINT64 list=DATA+0x2000, last[4]={list+list_end+4,list,list+0x200000,0x600000};
        if (k==3) put64(dram+TABLES+0x2000+8*3,0x800083);
        put64(dram+list+48,last[k]);
        CHECK(refused(fetch(page+0x10),OTHER_STOP,"NO RECORD LIST"));
    }
    name="no list"; put64(dram+DATA+0x100,0);
    CHECK(refused(fetch(page+0x10),OTHER_STOP,"NO RECORD LIST"));
    name="PEI core not sealed"; CHECK(cold() && enter_volume()); snapshot(); place_core(bases[0]);
    CHECK(refused(fetch(entry_of(core,bases[0])),CORE_STOP,"PEI CORE NOT SEALED"));
    return 0;
}

/* The rule is the board's: any vCPU, 64-bit code or not, at any level. */
static int any_vcpu(void)
{
    const UINT64 base=bases[1], entry=entry_of(core,base), page=0x7fb00000ull;
    name="second vCPU, no image"; CHECK(!phase());
    CHECK(refused(exits(&second,FINAL|0x15,page,page+0x10),OTHER_STOP,"NO RECORD"));
    name="second vCPU, changed core"; place_core(base); dram[entry]^=1;
    CHECK(refused(exits(&second,FINAL|0x15,entry&~0xfffull,entry),CORE_STOP,"CONTENT"));
    name="CPL 3"; CHECK(!phase()); place_core(base); FIELD(UINT8,0x4cb)=3;
    CHECK(refused(fetch(entry),CORE_STOP,"STATE"));
    name="TF"; CHECK(!phase()); place_core(base); FIELD(UINT64,Flags)|=0x100;
    CHECK(!fetch(entry) && (FIELD(UINT64,Flags)&0x100) && admitted(core,base));
    name="compatibility mode"; CHECK(!phase()); FIELD(UINT16,Cs+2)=0x49b;
    CHECK(refused(fetch(page+0x10),OTHER_STOP,"STATE"));
    name="interrupt shadow"; CHECK(!phase()); place_core(base); FIELD(UINT32,0x68)=1;
    CHECK(!fetch(entry) && FIELD(UINT32,0x68)==1 && admitted(core,base));
    /* A processor that is not in long mode yet: not this owner's, and on a
     * board without an owner for it still a stop. */
    name="before long mode"; CHECK(!phase());
    FIELD(UINT64,GuestEfer)=SVME; FIELD(UINT64,Cr0)=0x11; FIELD(UINT16,Cs+2)=0x49b;
    { const char *stop=fetch(page+0x10); CHECK(stop && !strcmp(stop,"NESTED PAGE FAULT") && !strstr(serial,"HV:FWIMAGE")); }
    return 0;
}

/* Before the phase and after it the later owners decide, as they did. */
static int outside_phase(void)
{
    const UINT64 page=0x7fb00000ull, base=bases[2], entry=entry_of(core,base);
    name="before the phase"; CHECK(cold());
    CHECK(!fetch(page+0x10) && rights(page)==5);
    name="after the core"; CHECK(!phase()); place_core(base);
    CHECK(!fetch(entry) && !stock_firmware_phase(arena));
    CHECK(!fetch(page+0x10) && rights(page)==5 && !strstr(serial,"HV:FWIMAGE"));

    /* The sealed pages of the PEI core: a write stops by name until the DXE
     * core is admitted, and is an ordinary one from then on, whether or not a
     * page of no image has run in between. */
    const unsigned n=core?0:1;
    name="sealed shadow in the phase"; CHECK(!phase()); place(n,MODULE_AT(n)); CHECK(!fetch(entry_of(n,MODULE_AT(n))));
    { const char *stop=store(SHADOW+0x7000,entry_of(n,MODULE_AT(n)));
      CHECK(stop && !strcmp(stop,"SEALED SHADOW WRITE") && rights(SHADOW+0x7000)==5); }
    for (unsigned other=0;other<2;++other) {
        name="former PEI core after the phase"; CHECK(!phase()); place_core(base); CHECK(!fetch(entry));
        if (other) CHECK(!fetch(page+0x10));
        CHECK(!store(SHADOW+0x7000,entry) && rights(SHADOW+0x7000)==7 && rights(SHADOW)==5);
    }

    /* A store into the core's code after its admission: served, the page stays
     * executable, and the core stays in the record. */
    name="store into the core"; CHECK(!phase()); place_core(base); CHECK(!fetch(entry));
    CHECK(!store(entry&~0xfffull,entry+0x10) && rights(entry)==7);
    CHECK(stock_pe_record(arena)->core==base && stock_pe_record(arena)->count==1 && !strstr(serial,"HV:FWIMAGE"));
    /* From then on the owner of later images is asked again: a store from
     * another page takes the right to execute, in a block with a table of the
     * pool. */
    name="store into the core from another page"; CHECK(!phase()); place(n,MODULE_AT(n)); CHECK(!fetch(entry_of(n,MODULE_AT(n))));
    place_core(base); CHECK(!fetch(entry) && stock_dxe_window_find(base&~0x1fffffull) && rights(base+0x1000)==5);
    CHECK(!store(base+0x1000,0x7fae0010ull) && rights(base+0x1000)==3 && stock_pe_record(arena)->count==2);
    return 0;
}

/* The owner of the PEI volume ends with the phase. Before, a fetch at CPL 3 or
 * from a page without code there stops by its name; after the core is admitted
 * both are ordinary memory, and so is a page the owner had sealed. */
static int volume_owner(void)
{
    const UINT64 erased=W01PeiFvGpa+W01PeiFvBytes-0x1000, base=bases[1];
    const char *stop;
    name="volume before the core"; CHECK(!phase()); place_core(base);
    stop=fetch(erased+0x10); CHECK(stop && !strcmp(stop,"PEIFV NONCODE FETCH") && rights(erased)==3);
    FIELD(UINT8,0x4cb)=3;
    stop=fetch(erased+0x10); CHECK(stop && !strcmp(stop,"PEIFV FAULT") && rights(erased)==3);
    FIELD(UINT8,0x4cb)=0;
    { const unsigned n=core?0:1; const UINT64 at=MODULE_AT(n);
      name="volume after an image became void"; CHECK(!phase()); place(n,at); CHECK(!fetch(entry_of(n,at)));
      CHECK(!store(entry_of(n,at)&~0xfffull,0x7fae0010ull) && stock_pe_record(arena)->voids==1);
      stop=fetch(erased+0x10); CHECK(stop && !strcmp(stop,"PEIFV NONCODE FETCH") && rights(erased)==3);
      CHECK(!phase()); place_core(base); }
    name="volume after the core"; CHECK(!fetch(entry_of(core,base)) && !stock_firmware_phase(arena));
    CHECK(!fetch(erased+0x10) && rights(erased)==5 && FIELD(UINT8,TlbControl)==3);
    FIELD(UINT8,0x4cb)=3;
    CHECK(!fetch(erased-0x1000+0x10) && rights(erased-0x1000)==5);
    /* The board's own accesses follow the leaf: refused while it is read and
     * execute, served once the guest's store has made it writable. */
    CHECK(!stock_ram_write_at(vmcb,arena,PEIFV_PAGE+8));
    CHECK(!store(PEIFV_PAGE,0x401000) && rights(PEIFV_PAGE)==7);
    CHECK(stock_ram_write_at(vmcb,arena,PEIFV_PAGE+8)==dram+PEIFV_PAGE+8);
    return 0;
}

/* The page of image `n` at `base` that holds code and writable data, or 0. */
static UINT64 shared_page(unsigned n, UINT64 base)
{
    UINT32 size;
    const UINT32 code=section_at(n,0x20000000u,&size), last=(code+size-1)&~0xfffu, data=section_at(n,0x80000000u,&size)&~0xfffu;
    return last==data ? base+data : 0;
}

/* A store of an image into its own data, which lie in a page the phase holds
 * read and execute: served in 64-bit code, single-stepped or not. From a vCPU
 * that is not in long mode no owner takes it and the run stops by name at the
 * first exit: nothing is stored, RIP stays and the page keeps its rights. */
static int refused_store(void)
{
    static const char *const how[3]={"store in 64-bit code","store with TF","store before long mode"};
    static UINT8 kept[4096];
    const unsigned n=core?0:1;
    UINT32 size;
    const UINT64 base=MODULE_AT(n), entry=entry_of(n,base), page=shared_page(n,base), data=base+section_at(n,0x80000000u,&size);
    const char *stop;
    CHECK(page);
    for (unsigned k=0;k<3;++k) {
        name=how[k]; CHECK(!phase()); place(n,base);
        CHECK(!fetch(entry) && admitted(n,base));
        memcpy(kept,dram+page,sizeof kept);
        if (k==1) FIELD(UINT64,Flags)|=0x100;
        if (k==2) { FIELD(UINT64,GuestEfer)=SVME; FIELD(UINT64,Cr0)=0x11; FIELD(UINT16,Cs+2)=0x49b; }
        stop=store(data,entry);
        CHECK(FIELD(UINT64,Rip)==entry && !memcmp(kept,dram+page,sizeof kept));
        if (k<2) { CHECK(!stop && rights(page)==7 && !(FIELD(UINT64,Flags)&0x100)==!k); continue; }
        CHECK(stop && !strcmp(stop,"NESTED PAGE FAULT") && strstr(serial,"HV:NPF:GPA=") && rights(page)==5);
    }
    name="store before long mode into the PEI volume"; CHECK(!phase());
    FIELD(UINT64,GuestEfer)=SVME; FIELD(UINT64,Cr0)=0x11; FIELD(UINT16,Cs+2)=0x49b;
    stop=store(PEIFV_PAGE+8,PEIFV_PAGE+0x10);
    CHECK(stop && !strcmp(stop,"SEALED PEIFV WRITE") && rights(PEIFV_PAGE)==5);
    return 0;
}

/* Image `n` at `base` has just been voided by a store to `gpa` from `rip`: no
 * page of it is executable, every other page of the three blocks is as before,
 * neither the record nor the registry knows it, one line says so, a flush is
 * requested and the audit accepts the tables. */
static int is_void(unsigned n, UINT64 base, UINT64 gpa, UINT64 rip, unsigned left)
{
    char line[160];
    for (unsigned i=0;i<HighPages;++i) {
        const UINT64 at=HIGH+i*4096ull;
        if (rights(at)!=(at>=base && at<base+pages(n)?3u:before[i])) return 0;
    }
    for (unsigned i=0;i<stock_dxe_registry_count;++i)
        if (stock_dxe_registry[i].base<base+pages(n) && base<stock_dxe_registry[i].base+stock_dxe_registry[i].size) return 0;
    snprintf(line,sizeof line,"HV:FWIMAGE:VOID:GPA=%016llX:RIP=%016llX:BASE=%016llX:BYTES=%016llX\r\n",
             (unsigned long long)gpa,(unsigned long long)rip,(unsigned long long)base,(unsigned long long)pages(n));
    return !strcmp(serial,line) && stock_pe_record(arena)->count==left && stock_dxe_registry_count==left &&
        FIELD(UINT8,TlbControl)==3 && stock_npt_owned(vmcb,arena,FALSE);
}

/* A store into an admitted image, by whom and where, for an image in the first
 * table, in one of the pool and in both. Another image stays admitted. */
static int stores(void)
{
    enum { Outside, Neighbour, Itself, Elsewhere, Delivery, Ring3 };
    static const char *const who[6]={"nobody's code","another image","the image","an alias of the image","an event delivery","CPL 3"};
    static const UINT64 at[3]={0x7fc40000ull,0x7fb40000ull,0x7fbff000ull};
    const unsigned n=core?0:1;
    const UINT64 other=0x7fc80000ull;
    UINT32 bytes, code_bytes;
    const UINT32 data=section_at(n,0x80000000u,&bytes), code=section_at(n,0x20000000u,&code_bytes);
    const UINT32 target[]={data,data+bytes-1,data-1,data+bytes,code,0};
    CHECK(shared_page(n,0) && data+bytes<pages(n) && pages(n)==0x2000);
    for (unsigned k=0;k<3;++k) for (unsigned w=0;w<6;++w) for (unsigned t=0;t<sizeof target/sizeof target[0];++t) {
        const UINT64 base=at[k], entry=entry_of(n,base), gpa=base+target[t], page=gpa&~0xfffull;
        const UINT64 rip=w==Outside?0x7fae0010ull:w==Neighbour?entry_of(n,other):entry;
        name=who[w]; CHECK(!phase());
        place(n,other); CHECK(!fetch(entry_of(n,other)));
        place(n,base); snapshot(); CHECK(!fetch(entry) && admitted(n,base)); snapshot();
        CHECK((stock_dxe_window_find(base&~0x1fffffull)!=0)==(k!=0));
        if (w==Elsewhere) put64(dram+TABLES+0x3000+8*((entry>>21)&511),0x7f800083ull);
        if (w==Delivery) FIELD(UINT32,0x88)=0x80000020u;
        if (w==Ring3) FIELD(UINT8,0x4cb)=3;
        CHECK(!store(gpa,rip));
        FIELD(UINT32,0x88)=0; FIELD(UINT8,0x4cb)=0;
        CHECK(vcpu.lazy.write_last_page==page);
        if (w==Itself && t<2) {
            CHECK(rights(page)==7 && !serial[0] && FIELD(UINT8,TlbControl)==3);
            before[(page-HIGH)>>12]=7;
            for (unsigned i=0;i<HighPages;++i) CHECK(rights(HIGH+i*4096ull)==before[i]);
            CHECK(stock_pe_record(arena)->count==2 && stock_npt_owned(vmcb,arena,FALSE));
            continue;
        }
        CHECK(is_void(n,base,gpa,rip,1)); snapshot();
        if (w==Elsewhere) continue;
        /* The next fetch is judged: refused anywhere but at the entry, and
         * there by the content. */
        if (entry!=base+code) CHECK(refused(fetch(base+code),OTHER_STOP,"ENTRY"));
        UINT8 *const written=dram+gpa+(target[t]?0:2); /* not the signature: that is refused as a header */
        *written^=1; CHECK(refused(fetch(entry),OTHER_STOP,"CONTENT"));
        *written^=1; CHECK(!fetch(entry) && admitted(n,base) && stock_pe_record(arena)->count==2);
    }
    for (unsigned k=0;k<3;++k) { /* the block stays split, without an image in it */
        name="store into the only image"; CHECK(!phase()); place(n,at[k]); CHECK(!fetch(entry_of(n,at[k])));
        CHECK(!store(at[k]+code,0x7fae0010ull) && is_void(n,at[k],at[k]+code,0x7fae0010ull,0));
        CHECK(!fetch(entry_of(n,at[k])) && admitted(n,at[k]));
    }
    name="store by another vCPU"; CHECK(!phase()); place(n,at[0]); CHECK(!fetch(entry_of(n,at[0]))); snapshot();
    CHECK(!exits(&second,FINAL|7,at[0]+code,0x7fae0010ull) && *(UINT8 *)(second_vmcb+0x5c)==3 && rights(at[0])==3 && !stock_pe_record(arena)->count);
    /* The owner of started vCPUs may ask for a processor that is not in 64-bit
     * code: such a store is never the image's own. */
    for (unsigned k=0;k<2;++k) {
        const UINT64 entry=entry_of(n,at[0]);
        name=k?"own data from compatibility mode":"own data before long mode"; CHECK(!phase()); place(n,at[0]); CHECK(!fetch(entry)); snapshot();
        FIELD(UINT16,Cs+2)=0x49b;
        if (!k) { FIELD(UINT64,GuestEfer)=SVME; FIELD(UINT64,Cr0)=0x11; }
        FIELD(UINT64,Info1)=FINAL|7; FIELD(UINT64,Info2)=at[0]+data; FIELD(UINT64,Rip)=entry; FIELD(UINT8,TlbControl)=0; serial[0]=0;
        CHECK(stock_firmware_store(vmcb,arena,&vcpu.lazy) && is_void(n,at[0],at[0]+data,entry,0));
        FIELD(UINT8,TlbControl)=0;
        CHECK(!stock_firmware_store(vmcb,arena,&vcpu.lazy) && !FIELD(UINT8,TlbControl)); /* no image there any more */
    }
    /* Images side by side, admitted in either order: neither voids the other,
     * and a store to the first byte of the second is no store into the first. */
    for (unsigned k=0;k<3;++k) for (unsigned order=0;order<2;++order) {
        const UINT64 low=at[k], high=low+pages(n), early=order?high:low, late=order?low:high;
        name="images side by side"; CHECK(!phase());
        place(n,early); CHECK(!fetch(entry_of(n,early)));
        place(n,late); snapshot(); CHECK(!fetch(entry_of(n,late)) && admitted(n,late)); snapshot();
        CHECK(stock_pe_record(arena)->count==2 && stock_dxe_registry_count==2);
        CHECK(!store(high,0x7fae0010ull) && is_void(n,high,high,0x7fae0010ull,1));
    }
    /* The writer is the image, not the page: the code around the store may lie
     * in another page than the data. */
    name="own store from another code page of the image"; CHECK(!phase()); place(n,at[0]); CHECK(!fetch(entry_of(n,at[0])));
    CHECK((code&~0xfffu)!=(data&~0xfffu) && !store(at[0]+data,at[0]+code));
    CHECK(rights(at[0]+data)==7 && !serial[0] && stock_pe_record(arena)->count==1);
    name="lines of a boot"; CHECK(!phase()); place(n,at[0]);
    for (unsigned i=0;i<10;++i) {
        CHECK(!fetch(entry_of(n,at[0])) && !store(at[0]+code,0x7fae0010ull) && rights(at[0])==3);
        CHECK((strstr(serial,"HV:FWIMAGE:VOID:")!=NULL)==(i<8));
    }
    /* A page somebody made executable in an image nobody has judged: no owner
     * enters that image in the registry, which would make its code executable. */
    name="store into an image that is not judged"; CHECK(!phase()); place(n,other);
    CHECK(stock_dxe_rebuild_window(vmcb,arena,other&~0x1fffffull,0));
    { UINT64 *pt; CHECK(stock_dxe_window_table(arena,other&~0x1fffffull,&pt)); pt[(other>>12)&511]=(stock_ram.backing_pa+other)|5; }
    CHECK(!store(other+code,entry_of(n,other)+0x1000) && !stock_dxe_registry_count && rights(other+0x1000)==3);
    return 0;
}

/* An image loaded over an admitted one: every pair of images at every page
 * offset where they overlap, before and after the old one has stored into its
 * own data, in the three kinds of tables of stores(). The right image runs and
 * is the one in the record; one with a changed byte is refused for its content.
 * The exception is the gap named at the head of stock_pei_admit.h, computed
 * here from the section tables; it is counted, so that it cannot grow or go
 * unnoticed. */
static int reloaded(void)
{
    static const UINT64 at[3]={0x7fc80000ull,0x7fb80000ull,0x7fbff000ull};
    const UINT64 loader=SHADOW+0x2010;
    unsigned gaps=0;
    UINT32 size;
    for (unsigned k=0;k<3;++k) for (unsigned o=0;o<Pins;++o) for (unsigned n=0;n<Pins && o!=core;++n)
    for (UINT64 base=at[k]+0x1000-pages(n);base<at[k]+pages(o);base+=0x1000) for (unsigned own=0;own<2;++own) for (unsigned changed=0;changed<2;++changed) {
        const UINT64 old=at[k], entry=entry_of(n,base), entry_page=entry&~0xfffull, shared=shared_page(o,old);
        const UINT64 code=old+(section_at(o,0x20000000u,&size)&~0xfffu), code_end=(old+section_at(o,0x20000000u,&size)+size+0xfff)&~0xfffull;
        if (own && !shared) continue;
        name="image over an admitted one"; CHECK(!phase());
        if (k==1) { place(o,0x7fc40000ull); CHECK(!fetch(entry_of(o,0x7fc40000ull))); }
        place(o,old); CHECK(!fetch(entry_of(o,old)));
        if (own) CHECK(!store(old+section_at(o,0x80000000u,&size),entry_of(o,old)) && rights(shared)==7);
        BOOLEAN another=FALSE; /* the new image covers a code page of the old one that is still protected */
        for (UINT64 page=code;page<code_end;page+=0x1000) if (page>=base && page<base+pages(n) && !(own && page==shared)) another=TRUE;
        for (UINT64 page=base;page<base+pages(n);page+=0x1000) if (!(rights(page)&2)) CHECK(!store(page,loader));
        const UINT64 left=stock_pe_record(arena)->count;
        CHECK(left==(k==1)+(another?0u:1u));
        if (n==core) place_core(base); else place(n,base);
        if (changed) dram[entry]^=1;
        if (own && entry_page==shared && !another) { CHECK(rights(entry)==7); ++gaps; continue; }
        CHECK(!(rights(entry)&4)); snapshot();
        if (changed) { CHECK(refused(fetch(entry),n==core?CORE_STOP:OTHER_STOP,"CONTENT")); continue; }
        CHECK(!fetch(entry) && (strstr(serial,"HV:FWIMAGE:VOID:")!=NULL)==!another);
        for (UINT64 page=old;page<old+pages(o);page+=0x1000) before[(page-HIGH)>>12]=3;
        CHECK(admitted(n,base) && stock_pe_record(arena)->count==(k==1)+1u && stock_pe_record(arena)->core==(n==core?base:0));
    }
    /* What the gap takes: an old image with one code page, or a new one entered
     * in its first page, at the page the two parts of the old one share. */
    unsigned want=0;
    for (unsigned o=0;o<Pins;++o) for (unsigned n=0;n<Pins && o!=core;++n) {
        const UINT32 code=section_at(o,0x20000000u,&size);
        const BOOLEAN one=(code&~0xfffu)==((code+size-1)&~0xfffu);
        if (shared_page(o,0x1000) && (one || stock_image_pins[n].entry<0x1000)) want+=3*2;
    }
    name="number of open pairs"; CHECK(gaps==want);
    unsigned one=0;
    while (one<Pins && pages(one)!=0x1000) ++one;
    name="open: a changed image runs over the one page an old one has written"; CHECK(one<Pins && !phase());
    { const UINT64 base=at[0], entry=entry_of(one,base);
      place(one,base); CHECK(!fetch(entry) && !store(base+section_at(one,0x80000000u,&size),entry));
      CHECK(rights(base)==7); /* the loader's stores do not fault, and neither does the entry */
      place(one,base); dram[entry]^=1; CHECK(rights(entry)==7 && stock_pe_record(arena)->count==1); }
    return 0;
}

/* What an owner of start pages is told while the phase lasts: the pages of
 * images, loaded or admitted, and no other page. After it, nothing. */
static int image_pages(void)
{
#define OF_IMAGE(gpa) stock_firmware_image_page(arena,stock_image_pins,Pins,gpa)
    const unsigned n=core?0:1;
    const UINT64 module_at=MODULE_AT(n), last=module_at+pages(n)-0x1000, base=bases[2], start=0x7fb00000ull, end=base+pages(core)-0x1000;
    name="image pages before the PEI core is sealed"; CHECK(cold() && enter_volume()); place_core(base);
    CHECK(stock_firmware_phase(arena) && !OF_IMAGE(base) && !OF_IMAGE(SHADOW));
    name="image pages while the phase lasts"; CHECK(!phase());
    CHECK(OF_IMAGE(SHADOW) && OF_IMAGE(SHADOW+0x7000) && !OF_IMAGE(SHADOW+0x8000) && !OF_IMAGE(SHADOW-0x1000));
    CHECK(!OF_IMAGE(module_at) && !OF_IMAGE(start));
    record(start,0x1000,3); record(start+0x1000,0x1000,4); memcpy(dram+start+0x1000,"MZ",2); memcpy(dram+start,"\xfa\x5a",2);
    CHECK(!OF_IMAGE(start) && !OF_IMAGE(start+0x1000)); /* a start page, and data that looks like an image */
    memcpy(dram+start,"M\x5b",2); CHECK(!OF_IMAGE(start)); memcpy(dram+start,"\xfa\x5a",2);
    place(n,module_at);
    CHECK(OF_IMAGE(module_at) && OF_IMAGE(last) && !OF_IMAGE(module_at-0x1000) && !OF_IMAGE(last+0x1000));
    place_core(base); dram[base]=0; /* named by its module record, whatever its bytes are */
    CHECK(OF_IMAGE(base) && OF_IMAGE(end) && !OF_IMAGE(base-0x1000) && !OF_IMAGE(end+0x1000));
    dram[base]='M';
    name="image pages with a list that cannot be read";
    { const UINT64 list=DATA+0x2000;
      put64(dram+list+48,0); CHECK(OF_IMAGE(start) && OF_IMAGE(0x1000)); list_seal();
      put64(dram+list+list_end,0); CHECK(OF_IMAGE(start)); list_seal(); CHECK(!OF_IMAGE(start));
      /* The same records at an address no list has, and in a list that ends behind DRAM. */
      const UINT64 at[2]={DATA+0x8004,HIGH+HighPages*4096ull-0x800}, ends[2]={at[0]+list_end+4,HIGH+HighPages*4096ull};
      for (unsigned k=0;k<2;++k) {
          memcpy(dram+at[k],dram+list,list_end+8); put64(dram+at[k]+48,ends[k]);
          w01_table(arena,StockShadowInfo)[1]=at[k]; CHECK(OF_IMAGE(start));
      }
      w01_table(arena,StockShadowInfo)[1]=list; CHECK(!OF_IMAGE(start)); }
    name="image pages after the phase"; CHECK(!fetch(entry_of(core,base)) && !stock_firmware_phase(arena));
    CHECK(!OF_IMAGE(base) && !OF_IMAGE(entry_of(core,base)&~0xfffull) && !OF_IMAGE(end) && !OF_IMAGE(SHADOW) && !OF_IMAGE(module_at));
    put64(dram+DATA+0x2000+48,0); CHECK(!OF_IMAGE(base) && !OF_IMAGE(start)); /* nor when the records are gone */
    /* A larger code record around an image, in front of its own and behind it. */
    for (unsigned after=0;after<2;++after) for (unsigned which=0;which<2;++which) {
        const UINT64 at=which?base:module_at, tail=which?end:last;
        name="image pages inside another record"; CHECK(!phase());
        put64(dram+at-0x10000,0); /* no image begins there, left by an earlier case */
        if (!after) record(at-0x10000,0x40000,3);
        if (which) { place_core(base); dram[base]=0; } else place(n,module_at);
        if (after) record(at-0x10000,0x40000,3);
        CHECK(OF_IMAGE(at) && OF_IMAGE(tail) && !OF_IMAGE(at-0x1000) && !OF_IMAGE(tail+0x1000));
    }
    name="image pages, admitted module"; CHECK(!phase()); place(n,module_at);
    CHECK(!fetch(entry_of(n,module_at))); put64(dram+DATA+0x2000+48,0);
    CHECK(OF_IMAGE(module_at) && OF_IMAGE(last));
    name="image pages, admitted module without a code record"; CHECK(!phase()); place(n,module_at);
    CHECK(!fetch(entry_of(n,module_at))); put32(dram+DATA+0x2000+56+40,4); /* its record names data now */
    CHECK(OF_IMAGE(module_at) && OF_IMAGE(last) && !OF_IMAGE(module_at-0x1000) && !OF_IMAGE(last+0x1000));
    /* A record without room for a file name; the next one begins with the
     * bytes the name has. */
    name="image pages, record too short for a file name"; CHECK(!phase());
    { static const UINT8 header[8]={4,0,24};
      StockImagePin own=stock_image_pins[core];
      UINT8 *r=module(start,0x1000,0);
      memcpy(own.name,header,8); memcpy(r+48,header,8);
      CHECK(stock_firmware_image_page(arena,&own,1,start));
      put32(r,0x00300002); CHECK(!stock_firmware_image_page(arena,&own,1,start)); }
    return 0;
#undef OF_IMAGE
}

/* A PEI module with a page behind its code, Pins if there is none. `*end` is
 * the offset of that page. */
static unsigned with_data(UINT32 *end)
{
    unsigned n=0;
    UINT32 size;
    for (;n<Pins;++n) {
        if (n==core) continue;
        *end=section_at(n,0x20000000u,&size); *end=(*end+size+0xfff)&~0xfffu;
        if (*end<pages(n)) break;
    }
    return n;
}

/* The core over two admitted images at once: the last page of one, which holds
 * data only, and behind it an image of one page that has written itself. None of
 * the loader's stores faults, so only the grant can void them, and it has to
 * void both. */
static int over_two_images(void)
{
    UINT32 end=0, size;
    const unsigned first=with_data(&end);
    unsigned one=0;
    while (one<Pins && pages(one)!=0x1000) ++one;
    CHECK(first<Pins && one<Pins);
    const UINT64 low=0x7fc40000ull, high=low+pages(first), base=high-0x1000, entry=entry_of(core,base);
    name="core over two images"; CHECK(!phase());
    place(first,low); CHECK(!fetch(entry_of(first,low)));
    place(one,high); CHECK(!fetch(entry_of(one,high)) && !store(high+section_at(one,0x80000000u,&size),entry_of(one,high)));
    CHECK(rights(base)==3 && rights(high)==7 && stock_pe_record(arena)->count==2 && !(rights(entry)&4));
    place_core(base); snapshot();
    for (UINT64 page=low;page<high;page+=0x1000) before[(page-HIGH)>>12]=3;
    CHECK(!fetch(entry) && stock_pe_record(arena)->count==1 && stock_dxe_registry_count==1 && admitted(core,base));
    return 0;
}

/* The data of an admitted image is no code for the rest of the phase, and a
 * block built anew from the registry keeps the rights of the core. */
static int kept_rights(void)
{
    UINT32 end=0;
    const unsigned n=with_data(&end);
    CHECK(n<Pins);
    const UINT64 base=MODULE_AT(n);
    name="fetch from the data of a PEI module"; CHECK(!phase()); place(n,base);
    CHECK(!fetch(entry_of(n,base)) && admitted(n,base)); snapshot();
    CHECK(refused(fetch(base+end+0x10),OTHER_STOP,"ENTRY"));
    name="block of the core built anew"; place_core(bases[2]); CHECK(!fetch(entry_of(core,bases[2]))); snapshot();
    CHECK(rights(bases[2]+0x1000)==5 && stock_dxe_rebuild_window(vmcb,arena,bases[2]&~0x1fffffull,0));
    for (unsigned i=0;i<HighPages;++i) CHECK(rights(HIGH+i*4096ull)==before[i]);
    return 0;
}

static UINT64 *leaf_of(UINT64 gpa) { return &stock_image_table(arena,gpa&~0x1fffffull)[(gpa>>12)&511]; }
/* The audit of the tables, leaf by leaf and link by link: it accepts what the
 * owners leave in a block with firmware images, and nothing else. */
static int audited(void)
{
    const unsigned n=core?0:1;
    UINT32 size;
    const UINT64 nx=W01_NX, base=bases[2], next=(base&~0x1fffffull)+0x200000;
    const UINT64 code=base+section_at(core,0x20000000u,&size), data=base+section_at(core,0x80000000u,&size);
    const StockDxeImageInfo later={0x7fb40000ull,0x3000,0x7fb41000ull,1,{{0x7fb41000ull,0x7fb42000ull}}};
    name="tables with a module, the core and a later image"; CHECK(!phase());
    place(n,MODULE_AT(n)); CHECK(!fetch(entry_of(n,MODULE_AT(n))));
    place_core(base); CHECK(!fetch(entry_of(core,base)));
    CHECK(stock_dxe_reg_add(&later)); *leaf_of(later.entry)=(stock_ram.backing_pa+later.entry)|5;
    CHECK(stock_npt_owned(vmcb,arena,FALSE));
    const struct { const char *what; UINT64 gpa, rights; int owned; } leaf[]={
        {"code, read and execute",code,5,1},{"code, accessed and dirty",code,0x65,1},{"code, written",code,7,0},
        {"code, not executable",code,nx|7,0},{"code, read only",code,nx|5,0},{"code, absent",code,0,0},
        {"code, another memory type",code,0xd,0},{"code in the second block, written",next,7,0},
        {"page with code and data, written",shared_page(n,MODULE_AT(n)),7,1},
        {"page with code and data, not executable",shared_page(n,MODULE_AT(n)),nx|7,0},
        {"code in front of the page with data, written",shared_page(n,MODULE_AT(n))-0x1000,7,0},
        {"code in the second block, read only",next,nx|5,0},
        {"page in front of the code",base,5,0},{"page in front of the code, written",base,7,0},
        {"page behind the code",data,5,0},{"page behind the code, written",data,7,0},
        {"page of no image, pool table",0x7fb00000ull,5,0},{"page of no image, first table",0x7fd00000ull,5,0},
        {"page of no image, block of the PEI core",0x7ff00000ull,5,0},
        {"PEI core, writable",SHADOW,7,0},{"PEI core, not executable",SHADOW+0x7000,nx|7,0},
        {"later image, not executable",later.entry,nx|7,0},{"later image, data",later.base,5,0}};
    for (unsigned i=0;i<sizeof leaf/sizeof leaf[0];++i) {
        UINT64 *const at=leaf_of(leaf[i].gpa), was=*at;
        name=leaf[i].what; *at=leaf[i].rights ? (stock_ram.backing_pa+leaf[i].gpa)|leaf[i].rights : 0;
        CHECK(!stock_npt_owned(vmcb,arena,FALSE)==!leaf[i].owned);
        *at=was^0x1000; name="frame of another page"; CHECK(!stock_npt_owned(vmcb,arena,FALSE));
        *at=was;
    }
    for (UINT64 window=HIGH;window<HIGH+HighPages*4096ull;window+=0x200000) {
        UINT64 *const link=&w01_table(arena,W01PdRam+1)[(window>>21)&511];
        name="link with another memory type"; *link^=8; CHECK(!stock_npt_owned(vmcb,arena,FALSE));
        *link^=8; CHECK(stock_npt_owned(vmcb,arena,FALSE));
        const UINT64 split=*link;
        name="block of an image as one large page"; *link=(stock_ram.backing_pa+window)|nx|0x87; CHECK(!stock_npt_owned(vmcb,arena,FALSE));
        *link=split; CHECK(stock_npt_owned(vmcb,arena,FALSE));
    }
    name="written code of an image without data";
    { StockPeImage *const image=&stock_pe_record(arena)->image[0];
      UINT64 *const page=leaf_of(shared_page(n,MODULE_AT(n)));
      CHECK(image->base==MODULE_AT(n)); *page|=2; CHECK(stock_npt_owned(vmcb,arena,FALSE));
      image->data=image->data_end=image->base; CHECK(!stock_npt_owned(vmcb,arena,FALSE)); }
    /* The first block of the core has a table of the pool, so its second block
     * gets the first table and no image begins there. */
    name="block in which an image only ends"; CHECK(!phase());
    CHECK(stock_dxe_rebuild_window(vmcb,arena,base&~0x1fffffull,0));
    place_core(base); CHECK(!fetch(entry_of(core,base)));
    CHECK(!stock_dxe_window_find(next) && stock_npt_owned(vmcb,arena,FALSE));
    { UINT64 *const link=&w01_table(arena,W01PdRam+1)[(next>>21)&511], split=*link;
      *link=(stock_ram.backing_pa+next)|nx|0x87; CHECK(!stock_npt_owned(vmcb,arena,FALSE)); /* it has to be split */
      *link=split; CHECK(stock_npt_owned(vmcb,arena,FALSE)); }
    name="image that ends where a block ends"; CHECK(!phase()); /* the next block stays one large page */
    place_core(next-pages(core)); CHECK(!fetch(entry_of(core,next-pages(core))) && admitted(core,next-pages(core)));

    /* The block of the PEI volume: executable pages lie in the volume, and it
     * is split only once there is one. */
    UINT8 *const bits=w01_page(arena,W01ExecBits);
    for (unsigned inside=0;inside<2;++inside) {
        const UINT64 page=W01PeiFvGpa-(inside?0:0x1000);
        const UINTN i=(UINTN)((page>>12)&511);
        name=inside?"executable page of the PEI volume":"executable page beside the PEI volume"; CHECK(!phase());
        bits[i>>3]|=(UINT8)(1u<<(i&7)); w01_table(arena,W01ExecPt)[i]=(stock_ram.backing_pa+page)|5;
        CHECK(!stock_npt_owned(vmcb,arena,FALSE)==!inside);
    }
    name="PEI volume split without an executable page"; CHECK(!phase());
    { const UINTN i=(UINTN)((PEIFV_PAGE>>12)&511);
      bits[i>>3]=0; w01_table(arena,W01ExecPt)[i]=(stock_ram.backing_pa+PEIFV_PAGE)|nx|7;
      CHECK(!stock_npt_owned(vmcb,arena,FALSE)); }
    /* The PEI core sealed at an address it may have, and at one below. */
    for (unsigned valid=0;valid<2;++valid) {
        const UINT64 at=valid?0x1800000ull:0x1600000ull, former=SHADOW&~0x1fffffull;
        name=valid?"PEI core at another address":"PEI core at an address it cannot have"; CHECK(!phase());
        w01_table(arena,W01PdRam+1)[(former>>21)&511]=(stock_ram.backing_pa+former)|nx|0x87;
        for (unsigned i=0;i<512;++i) w01_table(arena,StockShadowPt)[i]=(stock_ram.backing_pa+at+i*4096ull)|(i<8?5ull:nx|7);
        w01_link(arena,W01PdRam,(UINTN)(at>>21),StockShadowPt); w01_table(arena,StockShadowInfo)[0]=at;
        CHECK(!stock_npt_owned(vmcb,arena,FALSE)==!valid);
    }
    name="cold tables with a split block";
    { const UINT64 window=base&~0x1fffffull;
      memset(arena_bytes,0,sizeof arena_bytes); w01_memory(arena); CHECK(stock_npt_owned(vmcb,arena,TRUE));
      for (unsigned i=0;i<512;++i) w01_table(arena,StockPePt)[i]=(stock_ram.backing_pa+window+i*4096ull)|nx|7;
      w01_link(arena,W01PdRam+1,(UINTN)((window>>21)&511),StockPePt); CHECK(!stock_npt_owned(vmcb,arena,TRUE)); }
    return 0;
}

#if HV_STOCK_SMP >= 2
/* A processor that was started and has not reached 64-bit code: in real mode, in
 * flat 32-bit code, or with paging on. Its fetch or store at `gpa`; with paging
 * on, RIP does not name that page. */
enum { Real, Flat, Paged };
static const char *started(unsigned mode, UINT64 info1, UINT64 gpa, UINT64 at)
{
    UINT8 *const vmcb_of=second_vmcb;
    second.pre_long=1; second.index=1;
#define vmcb vmcb_of
    FIELD(UINT64,Cr0)=mode==Paged?0x80000011u:mode==Flat?0x11u:0x10u;
    FIELD(UINT64,GuestEfer)=mode==Paged?SVME|0x500:SVME; FIELD(UINT64,Cr4)=mode==Paged?0x20u:0;
    FIELD(UINT16,Cs+2)=mode==Real?0x9b:0xc9b; FIELD(UINT64,Cs+8)=mode==Real?at&~0xfffull:0;
#undef vmcb
    return exits(&second,info1,gpa,mode==Real?at&0xfff:at);
}
static const char *start_fetch(unsigned mode, UINT64 at) { return started(mode,FINAL|0x15,at&~0xfffull,mode==Paged?0x40007aull:at); }
static int stops_as(const char *got, const char *want) { return got && !strcmp(got,want); }

/* The rule between this owner and the one of start pages (stock_apstart.h),
 * through the board's own order of owners. */
static int start_pages(void)
{
    static const char *const where[3]={"start page under the core's header","start page under the core's code","start page is the core's entry page"};
    UINT32 size;
    const UINT32 code=section_at(core,0x20000000u,&size);
    for (unsigned b=0;b<3;++b) for (unsigned k=0;k<3;++k) for (unsigned changed=0;changed<2;++changed) {
        const UINT64 base=bases[b], entry=entry_of(core,base);
        const UINT64 page=k==2 ? entry&~0xfffull : k==1 ? (base+code+size-1)&~0xfffull : base;
        const UINT64 byte=k==2 ? entry : k==1 ? base+code+size-1 : base+0x20;
        name=where[k]; CHECK(!phase()); memset(dram+HIGH,0,HighPages*4096ull);
        CHECK(!start_fetch(Flat,page+0x10) && rights(page)==5 && stock_apstart_granted(page));
        /* The loader's first store there; without this the core's fetch would not fault. */
        CHECK(!store(page+0x20,0x7fc60010ull) && rights(page)==3 && FIELD(UINT8,TlbControl)==3);
        CHECK(stock_npt_owned(vmcb,arena,FALSE));
        place_core(base); snapshot();
        if (changed) {
            dram[byte]^=1;
            CHECK(refused(fetch(entry),CORE_STOP,"CONTENT"));
            dram[byte]^=1;
        }
        CHECK(!fetch(entry) && admitted(core,base) && stock_pe_record(arena)->core==base);
    }
    { const UINT64 base=bases[2], beside=0x7fc33000ull;
      name="start page beside the core, in its second block"; CHECK(!phase());
      CHECK(!start_fetch(Flat,beside+0x39) && rights(beside)==5); place_core(base); snapshot();
      CHECK(!fetch(entry_of(core,base)) && admitted(core,base) && rights(beside)==5); }

    /* An image admitted over a former start page is no start page any more: its
     * store into its own data leaves the page executable, as for any image. Else
     * the fetch and the store would take the page from each other for ever. */
    { const unsigned n=core?0:1; const UINT64 base=MODULE_AT(n), entry=entry_of(n,base);
      const UINT64 data=base+section_at(n,0x80000000u,&size), page=data&~0xfffull;
      name="PEI module over a former start page"; CHECK(!phase()); memset(dram+HIGH,0,HighPages*4096ull);
      CHECK(!start_fetch(Flat,page+0x10) && !store(page+0x20,0x7fb00010ull) && rights(page)==3);
      place(n,base); snapshot();
      CHECK(!fetch(entry) && admitted(n,base) && stock_firmware_phase(arena));
      CHECK(rights(page)==5 && !store(data,entry) && rights(page)==7 && stock_npt_owned(vmcb,arena,FALSE)); }

    name="repeated starts on one page with a counter in it"; CHECK(!phase());
    for (unsigned n=0;n<3;++n) {
        CHECK(!start_fetch(Real,0x9f000) && rights(0x9f000)==5 && stock_apstart_grant_count==1);
        CHECK(!store(0x9f058,0x7fc33083ull) && rights(0x9f000)==3 && stock_npt_owned(vmcb,arena,FALSE));
    }

    { const UINT64 page=0x7fb00000ull;
      name="paging on before 64-bit code"; CHECK(!phase());
      CHECK(!start_fetch(Flat,page+0x39) && !store(page+0x100,0x7fc60010ull) && rights(page)==3);
      CHECK(!start_fetch(Paged,page) && rights(page)==5 && stock_apstart_grant_count==1);
      snapshot(); CHECK(refused(start_fetch(Paged,page+0x1000),OTHER_STOP,"STATE"));
      name="store into its own start page";
      CHECK(stops_as(started(Flat,FINAL|7,page+0x100,page+0x40),"NESTED PAGE FAULT") && rights(page)==5 && !second.start_flips);
      CHECK(stops_as(started(Paged,FINAL|7,page+0x100,0x40007a),"NESTED PAGE FAULT") && rights(page)==5 && !second.start_flips); }

    { const UINT64 base=bases[1], entry=entry_of(core,base);
      name="start page in the loaded core"; CHECK(!phase()); place_core(base); snapshot();
      CHECK(stops_as(start_fetch(Flat,base+0x10),"NESTED PAGE FAULT") && stops_as(start_fetch(Flat,entry),"NESTED PAGE FAULT"));
      CHECK(!stock_apstart_grant_count && rights(base)==3 && rights(entry)==3);
      CHECK(!fetch(entry) && admitted(core,base));
      name="start page in the core's memory after the phase"; /* no image is judged any more */
      CHECK(!start_fetch(Flat,base+0x10) && rights(base)==5 && stock_apstart_grant_count==1); }
    return 0;
}

/* The loader's store into a former start page finds the core's headers in memory
 * already. Nothing may enter the core in the registry then: the next start that
 * splits a block would make the core's code in it executable, and the audit
 * would refuse the tables. In one block and across a 2 MiB border, with the
 * second block split before or not. */
static int core_loaded_over_a_start_page(void)
{
    const unsigned n=core?0:1;
    const UINT64 loader=SHADOW+0x2010, next=0x7fd00000ull;
    for (unsigned b=1;b<3;++b) for (unsigned split=0;split<2;++split) for (unsigned changed=0;changed<2;++changed) {
        const UINT64 base=bases[b], entry=entry_of(core,base), page=base+0x2000;
        name=b==1?"core over a start page in one block":split?"core over a start page, second block split":"core over a start page, second block whole";
        CHECK((entry&~0x1fffffull)==(next&~0x1fffffull) && ((base^entry)>>21!=0)==(b==2));
        CHECK(!phase()); memset(dram+HIGH,0,HighPages*4096ull);
        if (split) { place(n,MODULE_AT(n)); CHECK(!fetch(entry_of(n,MODULE_AT(n)))); }
        CHECK(!start_fetch(Flat,page+0x10) && rights(page)==5);
        place_core(base);
        CHECK(!store(page,loader) && rights(page)==3 && FIELD(UINT8,TlbControl)==3);
        CHECK(stock_dxe_registry_count==split && stock_npt_owned(vmcb,arena,FALSE));
#ifndef STOCK_STAGED_PINS
        { W01ExecPagePin pin={.gpa=PEIFV_PAGE+0x1000}; /* the audit runs before a new page of the PEI volume */
          hv_sha256(dram+pin.gpa,4096,pin.sha256); stock_pei_exec_pins[0]=pin;
          CHECK(!fetch(pin.gpa+0x10) && rights(pin.gpa)==5); }
#endif
        CHECK(!start_fetch(Flat,next+0x10) && rights(next)==5 && rights(entry)==3);
        snapshot();
        if (changed) { dram[entry]^=1; CHECK(refused(fetch(entry),CORE_STOP,"CONTENT")); dram[entry]^=1; }
        CHECK(!fetch(entry) && admitted(core,base) && rights(next)==5);
    }
    return 0;
}

/* Where the owner of start pages stops and that of images begins: pages that
 * were start pages, or are in the record, and now belong to an image. */
static int start_pages_of_images(void)
{
    const UINT64 base=bases[1], page=entry_of(core,base)&~0xfffull;
    { const unsigned n=core?0:1; const UINT64 at=MODULE_AT(n), code=entry_of(n,at)&~0xfffull;
      name="store of a started vCPU into an image on another's start page"; CHECK(!phase());
      CHECK(!start_fetch(Flat,code+0x10) && !store(code+0x20,0x7fb00010ull)); stock_apstart_grants[0].vcpu=2;
      place(n,at); CHECK(!fetch(entry_of(n,at)) && rights(code)==5);
      CHECK(stops_as(started(Flat,FINAL|7,code+0x100,0x7fb00040ull),"NESTED PAGE FAULT") && rights(code)==5 && !second.start_flips); }

    name="page of its record that holds the loaded core"; CHECK(!phase());
    CHECK(!start_fetch(Flat,page+0x10) && !store(page+0x20,0x7fc60010ull)); place_core(base);
    CHECK(stops_as(start_fetch(Flat,page+0x10),"NESTED PAGE FAULT") && rights(page)==3);

    name="page of a core that only its module record names"; CHECK(!phase()); place_core(base); dram[base]=0;
    CHECK(stops_as(start_fetch(Flat,base+0x2010),"NESTED PAGE FAULT") && rights(base+0x2000)==3 && !stock_apstart_grant_count);
    dram[base]='M';

    /* The audit counts the record for no page of any admitted image. */
    { UINT32 end=0; const unsigned second_image=with_data(&end); unsigned first=0;
      while (first==core || first==second_image) ++first;
      CHECK(second_image<Pins && first<Pins);
      const UINT64 data=MODULE_AT(second_image)+end;
      name="record on a data page of the second image"; CHECK(!phase());
      place(first,MODULE_AT(first)); CHECK(!fetch(entry_of(first,MODULE_AT(first))));
      place(second_image,MODULE_AT(second_image)); CHECK(!fetch(entry_of(second_image,MODULE_AT(second_image))));
      CHECK(stops_as(start_fetch(Flat,data+0x10),"NESTED PAGE FAULT") && rights(data)==3 && !stock_apstart_grant_count);
      stock_apstart_grants[stock_apstart_grant_count++]=(StockApstartGrant){(UINT32)(data>>12),1};
      CHECK(rights(data)==3 && stock_npt_owned(vmcb,arena,FALSE));
      *leaf_of(data)=(stock_ram.backing_pa+data)|5; CHECK(!stock_npt_owned(vmcb,arena,FALSE)); }

    /* The DXE volume's memory: 900000h to 177FFFFh, the first MiB of it in the
     * block of the PEI volume. */
    { static const UINT64 volume[3]={0x900000,0xa00000,0x177f000};
      for (unsigned i=0;i<3;++i) {
          name="start page in the DXE volume while the phase lasts"; CHECK(!phase());
          CHECK(stops_as(start_fetch(Flat,volume[i]+0x10),"NESTED PAGE FAULT") && !stock_apstart_grant_count);
      }
      name="start page behind the DXE volume"; CHECK(!phase());
      CHECK(!start_fetch(Flat,0x1780010) && rights(0x1780000)==5 && stock_apstart_grant_count==1);
      name="start page in the DXE volume's memory after the phase"; CHECK(!phase());
      place_core(base); CHECK(!fetch(entry_of(core,base)));
      CHECK(!start_fetch(Flat,0xa00010) && rights(0xa00000)==5 && stock_apstart_grant_count==1); }

    /* With paging on a started vCPU gets a page that another one was granted, but
     * not once an image lies there, and not in the block of the PEI volume or the
     * DXE volume, whatever the record says. */
    { const unsigned n=core?0:1; const UINT64 at=MODULE_AT(n), code=entry_of(n,at)&~0xfffull;
      static const UINT64 closed[2]={0x810000,0xa00000};
      name="another vCPU's start page with paging on"; CHECK(!phase());
      CHECK(!start_fetch(Flat,code+0x10) && !store(code+0x20,0x7fb00010ull)); stock_apstart_grants[0].vcpu=2;
      CHECK(!start_fetch(Paged,code) && rights(code)==5 && stock_apstart_grant_count==2 && stock_npt_owned(vmcb,arena,FALSE));
      name="another vCPU's start page with an image in it"; CHECK(!store(code+0x20,0x7fb00010ull)); stock_apstart_grant_count=1;
      place(n,at); snapshot();
      CHECK(refused(start_fetch(Paged,code),OTHER_STOP,"STATE") && stock_apstart_grant_count==1);
      CHECK(!fetch(entry_of(n,at)) && rights(code)==5 && stock_pe_record(arena)->count==1);
      for (unsigned i=0;i<2;++i) {
          name="recorded page of a volume with paging on"; CHECK(!phase()); snapshot();
          stock_apstart_grants[stock_apstart_grant_count++]=(StockApstartGrant){(UINT32)(closed[i]>>12),2};
          CHECK(refused(start_fetch(Paged,closed[i]),OTHER_STOP,"STATE") && rights(closed[i])==3 && stock_apstart_grant_count==1);
      } }

    /* A started vCPU that has reached 64-bit code: its stores follow the same
     * rule as those of the first one. */
    { const unsigned n=core?0:1; const UINT64 start=0x7fb00000ull, at=MODULE_AT(n), code=entry_of(n,at)&~0xfffull;
      name="store of a started vCPU in 64-bit code into a start page"; CHECK(!phase()); CHECK(!start_fetch(Flat,start+0x10));
      cpu(second_vmcb); second.pre_long=0;
      CHECK(second.index==1 && !exits(&second,FINAL|7,start+0x58,start+0x83) && rights(start)==3 && *(UINT8 *)(second_vmcb+0x5c)==3);
      name="store of a started vCPU in 64-bit code into an image"; CHECK(!phase()); place(n,at); CHECK(!fetch(entry_of(n,at)));
      second.index=1;
      CHECK(!exits(&second,FINAL|7,code+0x100,start+0x83) && rights(code)==3 && *(UINT8 *)(second_vmcb+0x5c)==3);
      CHECK(!stock_pe_record(arena)->count && !stock_dxe_registry_count && stock_npt_owned(vmcb,arena,FALSE)); }

    /* The fixture guest makes this store; it never enters the phase. */
    name="store into its own start page outside the phase"; CHECK(cold());
    CHECK(!start_fetch(Flat,0x7fb00010ull) && !started(Flat,FINAL|7,0x7fb00200ull,0x7fb00040ull));
    CHECK(rights(0x7fb00000ull)==7 && second.start_flips==1);
    return 0;
}

/* The same nested fault again (stock_npf_judge()) on pages these two owners
 * decide. After each change both vCPUs look at their leaf, as the run loop does
 * before an entry. */
static UINT64 epoch;
static void changed(void)
{
    ++epoch;
    stock_npf_look(vmcb,arena,&vcpu.npf_retry,&epoch,0);
    stock_npf_look(second_vmcb,arena,&second.npf_retry,&epoch,1);
}
static int repeats(void)
{
    enum { Times=50 };
    const unsigned n=core?0:1;
    const UINT64 at=MODULE_AT(n), entry=entry_of(n,at), code=entry&~0xfffull;
    /* One vCPU enters an image, the other one writes to it: each takes the right
     * from the other. Every entry is judged by content, however often it comes. */
    name="image entered and voided in turn"; CHECK(!phase()); place(n,at); second.index=1; epoch=0; changed();
    for (unsigned i=0;i<Times;++i) {
        CHECK(!fetch(entry) && rights(code)==5 && stock_pe_record(arena)->count==1); changed();
        CHECK(!exits(&second,FINAL|7,code+0x100,0x7fb00010ull) && rights(code)==3 && !stock_pe_record(arena)->count); changed();
    }
    CHECK(vcpu.npf_retry.longest==Times-1 && second.npf_retry.longest==Times-1 && stock_npt_owned(vmcb,arena,FALSE));
    name="the same entry of an image that has changed"; snapshot();
    dram[entry]^=1; CHECK(refused(fetch(entry),OTHER_STOP,"CONTENT") && vcpu.npf_retry.reports==Times+1); dram[entry]^=1;

    /* A start page, an image over it, the image void. While the image lies there
     * the start is refused, by the owner and not by the repeat rule; the board
     * ends there. Were it to go on, the second report would be the stop. */
    name="start page under an image that became void"; CHECK(!phase()); epoch=0; changed();
    CHECK(!start_fetch(Flat,code+0x10) && rights(code)==5); changed();
    CHECK(!store(code+0x20,0x7fc60010ull) && rights(code)==3); changed();
    place(n,at); CHECK(!fetch(entry) && rights(code)==5); changed();
    CHECK(!store(code+0x20,0x7fc60010ull) && rights(code)==3 && !stock_pe_record(arena)->count); changed();
    CHECK(stops_as(start_fetch(Flat,code+0x10),"NESTED PAGE FAULT") && strstr(serial,"HV:NPF:GPA=") && rights(code)==3);
    CHECK(second.npf_retry.reports==2 && second.npf_retry.lost==1); changed();
    CHECK(stops_as(start_fetch(Flat,code+0x10),"NPF NOT GRANTED REPEAT") && rights(code)==3 && stock_apstart_grant_count==1);

    /* The image is gone from that memory: a start page as before. */
    name="start page after a void"; dram[at]=0; second.npf_retry.pending=0; second.npf_retry.longest=0; changed();
    for (unsigned i=0;i<Times;++i) {
        CHECK(!start_fetch(Flat,code+0x10) && rights(code)==5 && stock_apstart_grant_count==1); changed();
        CHECK(!store(code+0x58,0x7fc60010ull) && rights(code)==3); changed();
    }
    CHECK(second.npf_retry.longest==Times-1 && !stock_dxe_registry_count && stock_npt_owned(vmcb,arena,FALSE));
    return 0;
}

/* A disk command: the guest's MOV to the command register, the AHCI model, the
 * board's block callback and the copy into guest memory. */
#define ABAR 0xc1000000ull
static UINT8 sector[512];
static unsigned disk_calls;
static StockDiskResult disk_rw(StockDiskOp op, uint64_t lba, uint32_t count, uint8_t *buf)
{
    if (op==StockDiskSize) { const uint64_t sectors=1; memcpy(buf,&sectors,sizeof sectors); return StockDiskOk; }
    if (op!=StockDiskRead || lba || count!=1) return StockDiskError;
    ++disk_calls; memcpy(buf,sector,sizeof sector);
    return StockDiskOk;
}
/* mov [rax],ecx (89h) or mov ecx,[rax] (8Bh) on a register of the controller. */
static const char *disk_access(UINT8 opcode, UINT32 reg, UINT32 value)
{
    FIELD(UINT8,0xd0)=2; FIELD(UINT8,0xd1)=opcode; FIELD(UINT8,0xd2)=0x08;
    FIELD(UINT64,Rax)=ABAR+reg; frame[1]=value;
    return exits(&vcpu,FINAL|(opcode==0x89?6:4),ABAR+reg,0x7fc60010ull);
}
static int disk_before_core(void)
{
    static const char STOP[]="DISK COMMAND BEFORE DXE CORE";
    const UINT64 base=bases[1], to=0x7fb00000ull;
    UINT8 *const list=dram+DATA+0x9000, *const table=dram+DATA+0xa000;
    name="disk registers while the phase lasts"; CHECK(!phase());
    memset(sector,0xa5,sizeof sector); memset(dram+to,0,sizeof sector); disk_calls=0;
    memset(list,0,32); memset(table,0,0x100);
    put32(list,5|(1u<<16)); put64(list+8,DATA+0xa000);
    table[0]=0x27; table[1]=0x80; table[2]=0x25; table[7]=0x40; table[12]=1; /* READ DMA EXT, one sector */
    put64(table+0x80,to); put32(table+0x8c,sizeof sector-1);
    board.ports.pci.ahci_bar=(uint32_t)ABAR; board.ports.pci.ahci_cmd=6; board.ports.disk_rw=disk_rw;
    CHECK(!disk_access(0x89,0x100,(UINT32)(DATA+0x9000)) && board.ports.ahci.pxclb==DATA+0x9000);
    CHECK(!disk_access(0x89,0x118,1) && board.ports.ahci.pxcmd==1);
    CHECK(!disk_access(0x8b,0x138,~0u) && !frame[1]);
    name="disk command while the phase lasts";
    CHECK(stops_as(disk_access(0x89,0x138,1),STOP) && !disk_calls && !board.ports.ahci.cmd_count && !dram[to]);
    name="the same store with the controller's memory off"; board.ports.pci.ahci_cmd=0;
    { const char *got=disk_access(0x89,0x138,1); CHECK(got && !stops_as(got,STOP) && !disk_calls); }
    board.ports.pci.ahci_cmd=6;
    name="disk command after the DXE core"; place_core(base); CHECK(!fetch(entry_of(core,base)));
    CHECK(!disk_access(0x89,0x138,1) && disk_calls==1 && board.ports.ahci.last_ok && !memcmp(dram+to,sector,sizeof sector));
    return 0;
}
#endif

/* The shape rules one by one, and what the relocation table may say. */
static int shapes(void)
{
    static _Alignas(8) UINT8 m[0x25000+64];
    const UINT32 bytes=stock_image_pins[core].bytes;
    StockImageShape s;
    const UINT32 pe=get32(files[core]+0x3c), opt=pe+24, sec=opt+240, table=get32(files[core]+opt+152);
    const UINT32 end=table+get32(files[core]+opt+156);
    const struct { const char *what; UINT32 at, value; } bad[]={
        {"first byte of the DOS signature",0,0x5a00},{"second byte of the DOS signature",0,0x4d},
        {"PE signature",pe,0x4551},{"machine",pe+4,0x0003014c},{"no sections",pe+4,0x00008664},{"optional header size",pe+20,0x00e0},
        {"PE32",opt,0x10b},{"no relocation directory",opt+108,5},{"headers that reach into the code",opt+60,0x1040},
        {"section table outside the headers",opt+60,sec},{"length that cuts the last section",opt+56,bytes-64},{"length beyond the record",opt+56,bytes+64},
        {"table before the headers",opt+152,0x40},{"table outside the image",opt+156,bytes},{"table longer than the image",opt+156,bytes+64},
        {"section in the headers",sec+12,0x40},{"section outside the image",sec+8,bytes},{"section longer than the image",sec+8,bytes+64},
        {"code that is not executable",sec+36,0x40000040},{"code that is writable",sec+36,0xe0000020},{"the one writable section holds code",sec+40+36,0xe0000040},
        {"second writable section",sec+80+36,0xc0000040},
        {"second code section apart",sec+80+36,0x60000020},{"entry outside the code",opt+16,table}};
    memcpy(m,files[core],bytes); memset(m+bytes,0xff,64); name="shape of the file"; CHECK(stock_image_shape(m,bytes,&s));
    CHECK(s.bytes==bytes && s.entry==stock_image_pins[core].entry && s.reloc==table && s.reloc_end==end);
    CHECK(s.data==get32(m+sec+40+12) && s.data_end==s.data+get32(m+sec+40+8));
    const UINT32 code_end=s.exec_end;
    for (unsigned i=0;i<sizeof bad/sizeof bad[0];++i) {
        memcpy(m,files[core],bytes); put32(m+bad[i].at,bad[i].value);
        name=bad[i].what; CHECK(!stock_image_shape(m,bytes,&s));
    }
    memcpy(m,files[core],bytes); put32(m+sec+8,0x10); put32(m+sec+12,table);
    put32(m+sec+40+36,0x60000020); put32(m+opt+16,get32(m+sec+40+12));
    name="second code section in front of the first"; CHECK(!stock_image_shape(m,bytes,&s));
    memcpy(m,files[core],bytes); put32(m+sec+40+8,0x10); put32(m+sec+40+12,get32(m+sec+12)); put32(m+sec+40+36,0x60000020);
    name="second code section inside the first"; CHECK(stock_image_shape(m,bytes,&s) && s.exec_end==code_end);
    /* No read leaves the memory the caller names: behind `edge` nothing can be
     * read, so one that does ends this program. */
    {
        UINT8 *edge=dram+HIGH+HighPages*4096ull-0x1000;
        const StockImageShape t={0x1000,0,0x240,0,0xffc,0x1000,0,0};
        StockFixups f={0xffc,0xffc,0,0x240}; UINT32 word;
        memset(edge,0,0x1000); edge[0]='M'; edge[1]='Z';
        put32(edge+0x3c,0xff0); put32(edge+0xff0,0x4550); put32(edge+0xff4,0x00018664);
        name="headers that run out of the page"; CHECK(!stock_image_shape(edge,0x1000,&s));
        name="table that ends inside a block header"; CHECK(stock_image_next_fixup(edge,&t,&f,&word)<0);
        memset(edge,0,0x1000);
    }
    StockImagePin pin=stock_image_pins[core];
    memcpy(m,files[core],bytes); name="file against its pin";
    CHECK(stock_image_shape(m,bytes,&s) && stock_image_matches(m,&s,pin.preferred,&pin));
    for (unsigned i=0;i<32;++i) { pin.sha256[i]^=1; CHECK(!stock_image_matches(m,&s,pin.preferred,&pin)); pin.sha256[i]^=1; }
    pin.entry^=1; CHECK(!stock_image_matches(m,&s,pin.preferred,&pin)); pin.entry^=1;
    pin.bytes+=64; CHECK(!stock_image_matches(m,&s,pin.preferred,&pin)); pin.bytes-=64;
    /* Tables that are refused before the hash could tell. Each edit leaves the
     * walk inside the image; none may be accepted. AsIs: as in the file. */
    enum { AsIs=0x10000 };
    const struct { const char *what; UINT32 page, first, second; } fix[]={
        {"another type",AsIs,0x3000,AsIs},{"page behind the table",table,AsIs,AsIs},
        {"fixup that reaches into the table",(table-4)&~0xfffu,0xa000|((table-4)&0xfff),AsIs},
        {"fixup in the headers",0,0xa010,AsIs},{"a fixup twice",AsIs,AsIs,(UINT32)files[core][table+8]|(UINT32)files[core][table+9]<<8}};
    for (unsigned i=0;i<sizeof fix/sizeof fix[0];++i) {
        StockFixups f={table,table,0,s.headers}; UINT32 word; int r;
        memcpy(m,files[core],bytes);
        if (fix[i].page!=AsIs) put32(m+table,fix[i].page);
        if (fix[i].first!=AsIs) put16(m+table+8,fix[i].first);
        if (fix[i].second!=AsIs) put16(m+table+10,fix[i].second);
        name=fix[i].what;
        while ((r=stock_image_next_fixup(m,&s,&f,&word))>0) CHECK(word>=s.headers && word+8<=table);
        CHECK(r<0 && !stock_image_matches(m,&s,pin.preferred,&pin));
    }
    /* Block lengths: the rest of the table is padding, so only the length can
     * stop the walk, and it has to stop inside the table. */
    const UINT32 lengths[4]={0,4,9,end-table+4};
    for (unsigned i=0;i<4;++i) {
        StockFixups f={table,table,0,s.headers}; UINT32 word; int r;
        memcpy(m,files[core],bytes); memset(m+table,0,end-table); put32(m+table+4,lengths[i]);
        name="block length"; while ((r=stock_image_next_fixup(m,&s,&f,&word))>0) CHECK(word+8<=table);
        CHECK(r<0 && f.at<=end && !stock_image_matches(m,&s,pin.preferred,&pin)); /* and the comparison ends */
    }
    return 0;
}

static int prepare(int argc, char **argv)
{
#ifdef STOCK_STAGED_PINS
    FILE *in=argc==2 ? fopen(argv[1],"rb") : NULL;
    if (!in) { fprintf(stderr,"needs the file with the images\n"); return 0; }
    for (unsigned n=0;n<Pins;++n)
        if (stock_image_pins[n].bytes>sizeof files[n] || fread(files[n],1,stock_image_pins[n].bytes,in)!=stock_image_pins[n].bytes) return 0;
    fclose(in);
#else
    (void)argc; (void)argv;
    author(0,0x1e40,0x240,0x1940,0x1d80,0x1700,0x837ac0,0);
    author(1,0x5080,0x240,0x2000,0x5000,0x1234,0x84c040,0);  /* pages 2 to 5 hold no code */
    author(2,0x25000,0x1000,0x1a000,0x24000,0x12335,0,1);
    author(3,0xd00,0x240,0xa80,0xcc0,0x6b6,0x83d340,0);      /* one page for everything */
#endif
    for (unsigned n=0;n<Pins;++n) if (stock_image_pins[n].core) core=n;
    return 1;
}

int main(int argc, char **argv)
{
    UINT8 *reserve=VirtualAlloc(NULL,(size_t)(Q35_LOW_DRAM_BYTES+Q35_LOW_DRAM_ALIGNMENT),MEM_RESERVE,PAGE_NOACCESS);
    if (!reserve) { fprintf(stderr,"cannot reserve the DRAM model\n"); return 2; }
    dram=(UINT8 *)(((UINTN)reserve+Q35_LOW_DRAM_ALIGNMENT-1)&~(UINTN)(Q35_LOW_DRAM_ALIGNMENT-1));
    if (!VirtualAlloc(dram,0xa00000,MEM_COMMIT,PAGE_READWRITE) || !VirtualAlloc(dram+HIGH,HighPages*4096ull,MEM_COMMIT,PAGE_READWRITE)) {
        fprintf(stderr,"cannot commit the DRAM model\n"); return 2;
    }
    if (!prepare(argc,argv)) return 2;
    if (HV_FAULT_DXE_CORE) {
        if (injected()) return 1;
        printf("stock firmware images: PASS (dxe-core-changed: one code byte changed, refused for its content at three load addresses)\n");
        return 0;
    }
    if (shapes() || served() || changed_core() || described_core() || other_code() || any_vcpu() || outside_phase() || volume_owner() || refused_store() || stores() || reloaded() || over_two_images() || kept_rights() || image_pages() || audited()) return 1;
#if HV_STOCK_SMP >= 2
    if (start_pages() || core_loaded_over_a_start_page() || start_pages_of_images() || repeats() || disk_before_core()) return 1;
#endif
    printf("stock firmware images: PASS (%u images%s; core at 7FC15000h, 7FC0A000h and across a block at 7FBF8000h; every other fetch before it stops by name)\n",
           (unsigned)Pins,
#ifdef STOCK_STAGED_PINS
           " of the pinned firmware"
#else
           " authored here"
#endif
           );
    return 0;
}
