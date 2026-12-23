/* Host check of firmware/stock_svm_ud.h in the firmware's own run loop: which
 * #GP exits become #UD because the guest's EFER.SVME is 0, and that every other
 * one reaches the guest as it came. The script of stock_vcpu_harness.h gives the
 * exits; no guest instruction runs, so what a processor raises is not tested.
 *
 * Needs the staged build inputs (see the harness). From the checkout root:
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /Ibuild\tools\edk2\MdePkg\Include
 *    /Ibuild\tools\edk2\MdePkg\Include\X64 /Ibuild\stock-uefi-debug
 *    lab\tests\stock_svm_ud_test.c
 */
#include "stock_vcpu_harness.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)

static _Alignas(4096) UINT8 arena_bytes[(size_t)W01Flash*W01Page], arena_before[sizeof arena_bytes];
static StockArena *const arena=(StockArena *)arena_bytes;
static _Alignas(4096) UINT8 page[EFI_PAGE_SIZE];
static StockBoard board;
static StockCpu cpu;
static StockVcpu vcpu;

/* The guest's memory: tables at 1000h to 4FFFh. Linear 400000h and 401000h are
 * two pages that do not lie side by side, 402000h is not mapped, 403000h is the
 * local APIC. */
enum { Tables=0x1000, TableBytes=0x4000, First=0x400000, Second=0x401000, Absent=0x402000, Device=0x403000,
       CodePa=0x600000, SecondPa=0x700000, At=0x100 };
#define UD UINT64_C(0x80000306)
#define GP UINT64_C(0x80000b0d)
/* CS attributes: 64-bit and 32-bit code at CPL 3, 64-bit code at CPL 0. */
enum { User64=0x2fb, User32=0xcfb, Kernel64=0x29b };

typedef struct {
    const char *name;
    UINT64 rip, want;
    UINT8 bytes, code[16];
    UINT16 cs;
    UINT32 limit;          /* 0: FFFFFFFFh */
    UINT64 base, exit, info1, interrupted; /* exit 0: 4Dh */
    UINT64 cr0, efer;      /* 0: long mode with paging */
} Case;
#define C64(name,want,...) {name,First+At,want,sizeof((UINT8[]){__VA_ARGS__}),{__VA_ARGS__},User64}
#define X12 0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66
static const Case cases[]={
    C64("VMRUN",UD,0x0f,0x01,0xd8), C64("VMLOAD",UD,0x0f,0x01,0xda), C64("VMSAVE",UD,0x0f,0x01,0xdb),
    C64("STGI",UD,0x0f,0x01,0xdc), C64("CLGI",UD,0x0f,0x01,0xdd), C64("SKINIT",UD,0x0f,0x01,0xde),
    C64("INVLPGA",UD,0x0f,0x01,0xdf),
    {"VMRUN at CPL 0",First+At,UD,3,{0x0f,0x01,0xd8},Kernel64},
    /* neighbours in the opcode map */
    C64("VMMCALL",GP,0x0f,0x01,0xd9), C64("XSETBV",GP,0x0f,0x01,0xd1), C64("0F 01 D7",GP,0x0f,0x01,0xd7), C64("0F 01 E0",GP,0x0f,0x01,0xe0),
    C64("SWAPGS",GP,0x0f,0x01,0xf8), C64("LIDT",GP,0x0f,0x01,0x18), C64("LTR",GP,0x0f,0x00,0xd8), C64("MOV CR",GP,0x0f,0x22,0xd8),
    C64("HLT",GP,0xf4,0x0f,0x01,0xd8), C64("CLI",GP,0xfa,0x01,0xd8), C64("ADD",GP,0x01,0xd8),
    /* prefixes */
    C64("ES",UD,0x26,0x0f,0x01,0xd8), C64("CS",UD,0x2e,0x0f,0x01,0xd8), C64("SS",UD,0x36,0x0f,0x01,0xd8), C64("DS",UD,0x3e,0x0f,0x01,0xd8),
    C64("FS",UD,0x64,0x0f,0x01,0xd8), C64("GS",UD,0x65,0x0f,0x01,0xd8), C64("66",UD,0x66,0x0f,0x01,0xd8), C64("67",UD,0x67,0x0f,0x01,0xd8),
    C64("LOCK",UD,0xf0,0x0f,0x01,0xd8), C64("F2",UD,0xf2,0x0f,0x01,0xd8), C64("F3",UD,0xf3,0x0f,0x01,0xd8),
    C64("REX 40",UD,0x40,0x0f,0x01,0xd8), C64("66 REX 4F",UD,0x66,0x4f,0x0f,0x01,0xd8), C64("50",GP,0x50,0x0f,0x01,0xd8),
    C64("REX 40 66",UD,0x40,0x66,0x0f,0x01,0xd8), C64("REX 4F REX 48",UD,0x4f,0x48,0x0f,0x01,0xdd),
    C64("15 bytes",UD,X12,0x0f,0x01,0xd8), C64("16 bytes",GP,X12,0x66,0x0f,0x01,0xd8),
    /* compatibility mode: the base counts, the limit counts, 40h to 4Fh are INC and DEC */
    {"32-bit code",At,UD,3,{0x0f,0x01,0xd8},User32,0,First}, {"32-bit DEC EAX",At,GP,4,{0x48,0x0f,0x01,0xd8},User32,0,First},
    {"up to the limit",At,UD,3,{0x0f,0x01,0xd8},User32,At+2,First}, {"one byte past the limit",At,GP,3,{0x0f,0x01,0xd8},User32,At+1,First},
    {"64-bit code has no base and no limit",First+At,UD,3,{0x0f,0x01,0xd8},User64,1,0x5000},
    /* bytes in two pages, in one that is not there, in a device */
    {"page crossing",Second-1,UD,3,{0x0f,0x01,0xd8},User64}, {"next page absent",Absent-2,GP,2,{0x0f,0x01},User64},
    {"absent page",Absent,GP,0,{0},User64}, {"device",Device,GP,0,{0},User64}, {"not canonical",UINT64_C(0x800000000000),GP,0,{0},User64},
    /* the same bytes, another fault */
    {"error code",First+At,GP|(UINT64_C(0x18)<<32),3,{0x0f,0x01,0xd8},User64,0,0,0,0x18},
    {"#SS",First+At,UINT64_C(0x80000b0c),3,{0x0f,0x01,0xd8},User64,0,0,0x4c},
    {"#GP delivering INT 50h",First+At,GP,3,{0x0f,0x01,0xd8},User64,0,0,0,0,0x80000450u},
    {"#GP delivering #UD",First+At,GP,3,{0x0f,0x01,0xd8},User64,0,0,0,0,0x80000306u},
    {"#GP delivering #GP",First+At,UINT64_C(0x80000b08),3,{0x0f,0x01,0xd8},User64,0,0,0,0,GP},
    /* not long mode */
    {"protected mode",At,GP,3,{0x0f,0x01,0xd8},User32,0,First,0,0,0,0x80000033u,SVME|0x801},
    {"real mode",At,UINT64_C(0x8000030d),3,{0x0f,0x01,0xd8},0x9b,0,First,0,0,0,0x32u,SVME},
};
enum { Cases=sizeof cases/sizeof *cases };

static UINT8 tables_before[TableBytes], state[EFI_PAGE_SIZE-0x400];
static unsigned bad;

static void raise_fault(UINT8 *vmcb, UINT64 *frame)
{
    const Case *c=&cases[harness_entries-1];
    (void)frame;
    UINT8 *code=harness_dram()+CodePa, *second=harness_dram()+SecondPa;
    memset(code,0xcc,W01Page); memset(second,0xcc,W01Page);
    const UINT64 linear=c->cs==User64 || c->cs==Kernel64 ? c->rip : c->base+c->rip;
    for (unsigned i=0;i<c->bytes;++i) (linear+i<Second ? code+(linear+i-First) : second+(linear+i-Second))[0]=c->code[i];
    FIELD(UINT64,Rip)=c->rip; FIELD(UINT16,Cs+2)=c->cs; FIELD(UINT32,Cs+4)=c->limit ? c->limit : 0xffffffffu; FIELD(UINT64,Cs+8)=c->base;
    FIELD(UINT64,Cr0)=c->cr0 ? c->cr0 : 0x80000033u; FIELD(UINT64,GuestEfer)=c->efer ? c->efer : SVME|0xd01;
    FIELD(UINT64,0x88)=c->interrupted;
    memcpy(state,page+0x400,sizeof state);
}

/* What the entry behind case n - 1 injects, and that it changed nothing else. */
static void look(unsigned n)
{
    UINT8 *vmcb=page;
    if (!n) { memcpy(arena_before,arena_bytes,sizeof arena_bytes); return; }
    const UINT64 got=FIELD(UINT64,0xa8);
    if (got!=cases[n-1].want) { ++bad; fprintf(stderr,"%s: injects %llx, not %llx\n",cases[n-1].name,got,cases[n-1].want); }
    if (memcmp(state,page+0x400,sizeof state)) { ++bad; fprintf(stderr,"%s: the guest's state changed\n",cases[n-1].name); }
}

int main(void)
{
    static HarnessExit script[Cases];
    for (unsigned i=0;i<Cases;++i) {
        script[i].exitcode=cases[i].exit ? cases[i].exit : 0x4d; script[i].info1=cases[i].info1; script[i].prepare=raise_fault;
    }
    CHECK(!harness_arena_cold(page,arena));
    stock_cpu_bind_first(&cpu,arena,HarnessXstateBytes,harness_xcr0);
    stock_vcpu_cold_first(&vcpu,arena);
    vcpu.vmcb=page;
    CHECK(!stock_board_cold(&board,arena,HARNESS_FEATURES,HarnessVector5,1,harness_records,&cpu.clock));
    UINT64 *table=(UINT64 *)harness_ram(Tables,TableBytes);
    CHECK(table && harness_ram(CodePa,W01Page) && harness_ram(SecondPa,W01Page));
    memset(table,0,TableBytes);
    table[0]=0x2007; table[512]=0x3007; table[1024+(First>>21)]=0x4007;
    table[1536]=CodePa|7; table[1537]=SecondPa|7; table[1539]=STOCK_APIC_BASE|7;
    memcpy(tables_before,table,TableBytes);
    { UINT8 *vmcb=page; FIELD(UINT64,Cr3)=Tables; }
    harness_on_entry=look;
    const char *stop=harness_run(&board,&cpu,&vcpu,script,Cases);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==Cases+1 && !bad);
    /* The reads set no accessed bit, admitted no page and asked no device. */
    CHECK(!memcmp(tables_before,table,TableBytes));
    CHECK(!memcmp(arena_before,arena_bytes,sizeof arena_bytes));
#if HV_DBG_CPU
    CHECK(strstr(harness_serial,"HV:SVM:UD"));
#endif
    printf("stock svm ud: PASS (%u #GP exits)\n",(unsigned)Cases);
    return 0;
}
