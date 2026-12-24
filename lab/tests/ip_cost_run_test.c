/* Host test of firmware/ip_cost_run.h on a machine made of variables: the MSRs, control registers,
 * page tables, IDT and local APIC registers that it reads and writes. The loops of ip_cost.asm are
 * replaced by functions that look at what their contracts ask for and leave behind what the real
 * ones leave. Shown: which run is kept, what stands when a loop is called, that every row puts
 * everything back, what a row without an answer stops, and the lines. Not shown: the loops
 * themselves, the order of two writes to the APIC, and any time.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_cost_run_test.c */
#include <intrin.h>
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_call.h"
#define HV_NPT_HOST_TYPES 1
#include "../../firmware/ip_tables.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#e); return 1; } } while (0)

/* ---- the machine ---- */
typedef struct { uint64_t efer, star, lstar, sfmask, spec, cr0, cr3, cr4, cr8; } Registers;
static Registers m;
static __declspec(align(4096)) uint64_t firmware_root[512];
static __declspec(align(4096)) uint32_t apic[1024];
static uint32_t std_max, ext_max, std1_c, std1_d, ext1_d, ext8_b;
static uint32_t timer_kept;             /* what 380h has to hold behind a row that uses the timer */
static int timer_used;                  /* by the row that runs */
static unsigned wrong, turns, asked;    /* asked: exits, as the hypervisor counts them */
static uint64_t other_msr;

/* One place that says what was not as it should be; the run goes on. */
static void bad(const char *what, uint64_t value)
{
    if (wrong++<5) printf("FAIL machine: %s %llX\n",what,value);
}
static uint64_t *msr_at(unsigned long msr)
{
    switch (msr) {
    case 0x48: return &m.spec;
    case 0xc0000080u: return &m.efer;
    case 0xc0000081u: return &m.star;
    case 0xc0000082u: return &m.lstar;
    case 0xc0000084u: return &m.sfmask;
    default: return &other_msr;
    }
}
static uint64_t read_msr(unsigned long msr)
{
    if (!(std1_d>>5&1)) bad("RDMSR without the CPUID flag",msr);
    return msr==0x1b ? (uint64_t)apic|0x900 : *msr_at(msr);
}
static void write_msr(unsigned long msr, uint64_t value) { *msr_at(msr)=value; }
static void write_cr3(uint64_t value) { m.cr3=value; }
static void write_cr4(uint64_t value)
{
    if (((value^m.cr4)>>17&1) && (m.cr3&0xfff)) bad("PCIDE changes with a PCID in CR3",m.cr3);
    m.cr4=value;
}
static void ask_cpuid(int r[4], int leaf, int sub)
{
    memset(r,0,16);
    if (leaf==0) r[0]=(int)std_max;
    else if (leaf==1) { r[2]=(int)std1_c; r[3]=(int)std1_d; }
    else if (leaf==(int)0x80000000u) r[0]=(int)ext_max;
    else if (leaf==(int)0x80000001u && ext_max>=0x80000001u) r[3]=(int)ext1_d;
    else if (leaf==(int)0x80000008u && ext_max>=0x80000008u) r[1]=(int)ext8_b;
    else if (leaf!=7 || sub || std_max<7) bad("CPUID leaf",(uint32_t)leaf);
}
static void store_idtr(void *to) { memset(to,0,16); ((uint8_t *)to)[0]=0xff; ((uint8_t *)to)[1]=0x0f; }
void ip_selectors(uint16_t out[8]) { memset(out,0,16); out[1]=0x38; }
/* A request is an exit itself, counted before it is answered. */
uint64_t ip_call(uint64_t op, uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
    if (op!=IpCallAsk || a!=IpAskExits || b || c || d) bad("request",op);
    if (turns<3) bad("the hypervisor asked before the entry",turns);
    return ++asked;
}

/* ---- in place of ip_firmware.h and ip_host.h ---- */
#define HV_IP_FIRMWARE_H
typedef struct { Registers was; uint32_t apic[1024]; } Probe;
static uint64_t probe_idt[512];
static int inside;
static const char *probe_refuses;
static const char *probe_begin(Probe *p)
{
    if (probe_refuses) return probe_refuses;
    p->was=m;
    memcpy(p->apic,apic,sizeof apic);
    memset(probe_idt,0,sizeof probe_idt);
    inside=1;
    timer_used=0;
    return 0;
}
/* The end of a row: everything as at its start. */
static void probe_end(Probe *p)
{
    inside=0;
    if (timer_used) p->apic[0x380/4]=timer_kept;
    if (memcmp(&p->was,&m,sizeof m)) bad("a register is not put back; CR3",m.cr3);
    if (memcmp(p->apic,apic,sizeof apic)) bad("the local APIC is not put back; 380h",apic[0x380/4]);
}
static char printed[16384];
static void ip_out(const char *text) { strcat_s(printed,sizeof printed,text); }
static void ip_field(const char *name, uint64_t value)
{
    char digits[17];
    sprintf_s(digits,sizeof digits,"%016llX",value);
    ip_out(name); ip_out(digits);
}

#define __readmsr read_msr
#define __writemsr write_msr
#define __readcr0() m.cr0
#define __readcr3() m.cr3
#define __readcr4() m.cr4
#define __readcr8() m.cr8
#define __writecr3 write_cr3
#define __writecr4 write_cr4
#define __writecr8(value) (void)(m.cr8=(value))
#define __cpuid(r,leaf) ask_cpuid(r,leaf,0)
#define __cpuidex ask_cpuid
#define __sidt store_idtr
#include "../../firmware/ip_cost_run.h"

/* ---- the loops ---- */
/* Bodies that differ, so that the linker does not make one of them. */
static volatile int entered;
void ip_cost_ud_gate(void) { entered=1; }
void ip_cost_bp_gate(void) { entered=2; }
void ip_cost_pf_gate(void) { entered=3; }
void ip_cost_irq_gate(void) { entered=4; }
void ip_cost_syscall_in(void) { entered=5; }
void ip_cost_entry_in(void) { entered=6; }

static unsigned calls[IpCostKinds]; /* a loop that several kinds share counts for the one it is given for here */
static int silent=-1;               /* the loop that gets no answer */
static unsigned silent_from;        /* in this turn and later */

static uint64_t gate(unsigned vector)
{
    const uint64_t *g=&probe_idt[2*vector];
    return (g[0]&0xffff)|g[0]>>48<<16|g[1]<<32;
}
/* The entry that maps `va` below `root`; *rights: the bits that all levels have. */
static uint64_t *walk(uint64_t root, uint64_t va, uint64_t *rights)
{
    uint64_t *at=0;
    *rights=~UINT64_C(0);
    for (int shift=39;shift>=12;shift-=9) {
        at=&((uint64_t *)(root&UINT64_C(0x000ffffffffff000)))[va>>shift&511];
        *rights&=*at;
        if (!(*at&1)) break;
        root=*at;
    }
    return at;
}
/* Our root: the firmware's entries, and one more. */
static int ours(uint64_t root)
{
    const uint64_t *page=(const uint64_t *)(root&UINT64_C(0x000ffffffffff000));
    unsigned more=0;
    if (page==firmware_root) return 0;
    for (unsigned i=0;i<512;++i) if (page[i]!=firmware_root[i]) { ++more; if (firmware_root[i]) return 0; }
    return more==1;
}
/* What the loops with a page for CPL 3 need: `operand` is a SYSCALL that CPL 3 may run. */
static int user_ready(uint64_t operand, uint64_t entry)
{
    uint64_t rights;
    const uint64_t *leaf=walk(m.cr3,operand,&rights);
    return ours(m.cr3) && (rights&5)==5 && *(const uint16_t *)(*leaf&UINT64_C(0x000ffffffffff000))==0x050f &&
           (m.efer&1) && (m.star>>32&0xffff)==0x38 && m.star>>48==0x3b && m.lstar==entry && (m.sfmask&0x200);
}

static uint64_t loop(IpCostKind kind, uint64_t runs, uint64_t operand, uint64_t value, uint64_t other)
{
    int ready=inside;
    uint64_t rights;
    if (kind==IpCostEmpty) return 10*runs;
    ++calls[kind];
    switch (kind) {
    case IpCostUd2: ready&=gate(6)==(uint64_t)ip_cost_ud_gate; break;
    case IpCostInt3: ready&=gate(3)==(uint64_t)ip_cost_bp_gate; break;
    case IpCostFault:
        ready&=ours(m.cr3) && gate(14)==(uint64_t)ip_cost_pf_gate;
        ready&=walk(m.cr3,other,&rights)==(uint64_t *)operand && *(uint64_t *)operand==value;
        ready&=(rights&1) && !(value&4); /* read at CPL 0, where SMAP may be on */
        break;
    case IpCostRoots: /* also with PCIDs: 1 and 2, and bit 63 in both or in none */
        ready&=ours(value) && ours(other) && (value&UINT64_C(0x000ffffffffff000))!=(other&UINT64_C(0x000ffffffffff000));
        if (m.cr4>>17&1) {
            ready&=(value&0xfff)==1 && (other&0xfff)==2 && value>>63==other>>63 && ours(m.cr3);
            ++calls[value>>63 ? IpCostKeep : IpCostDrop];
        } else ready&=!((value|other)&0xfff) && !(value>>63) && !(other>>63);
        m.cr3=other&~(UINT64_C(1)<<63);
        break;
    case IpCostSyscall: ready&=user_ready(operand,(uint64_t)ip_cost_syscall_in); break;
    case IpCostEntry:
        ready&=user_ready(operand,(uint64_t)ip_cost_entry_in) && value==m.spec;
        ready&=((uint64_t *)other)[0]==m.cr3 && ours(((uint64_t *)other)[1]) && ((uint64_t *)other)[1]!=m.cr3;
        break;
    case IpCostSend: /* and the timer: the register says which */
    case IpCostHalt:
        ready&=m.cr8==14 && gate(IpCostVector)==(uint64_t)ip_cost_irq_gate && operand==(uint64_t)apic;
        if (other==(uint64_t)apic+0x380) {
            timer_used=1;
            ready&=apic[0x320/4]==IpCostVector && apic[0x3e0/4]==0xb && !apic[0x380/4] && value;
            if (kind==IpCostSend) { --calls[kind]; kind=IpCostTimer; ++calls[kind]; }
        } else ready&=kind==IpCostSend && other==(uint64_t)apic+0x300 && value==(1u<<18|IpCostVector);
        break;
    default: break;
    }
    if (!ready) bad("not ready for the loop of kind",kind);
    if (turns>2 && (kind==IpCostRdmsr || kind==IpCostWrmsr) && operand==0xc0000080u) asked+=(unsigned)runs;
    if ((int)kind==silent && turns>=silent_from) return 0;
    return (10+100ull*turns)*runs; /* a run of the table is known by its times */
}
#define LOOP(name,kind) uint64_t name(uint64_t runs, uint64_t operand, uint64_t value, uint64_t other) \
    { return loop(kind,runs,operand,value,other); }
LOOP(ip_cost_empty,IpCostEmpty) LOOP(ip_cost_rdtsc,IpCostRdtsc) LOOP(ip_cost_rdtscp,IpCostRdtscp)
LOOP(ip_cost_cpuid,IpCostCpuid) LOOP(ip_cost_rdmsr,IpCostRdmsr) LOOP(ip_cost_wrmsr,IpCostWrmsr)
LOOP(ip_cost_from_cr0,IpCostFromCr0) LOOP(ip_cost_to_cr0,IpCostToCr0) LOOP(ip_cost_to_cr3,IpCostToCr3)
LOOP(ip_cost_two_roots,IpCostRoots) LOOP(ip_cost_from_cr4,IpCostFromCr4) LOOP(ip_cost_to_cr4,IpCostToCr4)
LOOP(ip_cost_from_cr8,IpCostFromCr8) LOOP(ip_cost_to_cr8,IpCostToCr8) LOOP(ip_cost_invlpg,IpCostInvlpg)
LOOP(ip_cost_wbinvd,IpCostWbinvd) LOOP(ip_cost_wbnoinvd,IpCostWbnoinvd) LOOP(ip_cost_swapgs,IpCostSwapgs)
LOOP(ip_cost_in,IpCostIn) LOOP(ip_cost_read,IpCostRead) LOOP(ip_cost_write,IpCostWrite)
LOOP(ip_cost_pause,IpCostPause) LOOP(ip_cost_ud2,IpCostUd2) LOOP(ip_cost_int3,IpCostInt3)
LOOP(ip_cost_fault,IpCostFault) LOOP(ip_cost_syscall,IpCostSyscall) LOOP(ip_cost_entry,IpCostEntry)
LOOP(ip_cost_interrupt,IpCostSend) LOOP(ip_cost_halt,IpCostHalt)

/* ---- the cases ---- */
static void turn(void) { ++turns; }

/* A machine that offers every row. The timer of the firmware is periodic, or runs once. */
static void machine(int periodic)
{
    const Registers start={0xd00,0x1111,0x2222,0x3333,0x4,0x80010033,(uint64_t)firmware_root,0x668,0};
    m=start;
    for (unsigned i=0;i<512;++i) firmware_root[i]=0x1000*(i+1)|3;
    firmware_root[100]=0; firmware_root[7]=0; firmware_root[300]=0; /* the last free one below 256 is taken */
    memset(apic,0,sizeof apic);
    apic[0xf0/4]=0x1ff;
    apic[0x320/4]=periodic ? 0x20040 : 0x40;
    apic[0x380/4]=5000;
    apic[0x390/4]=1200;
    apic[0x3e0/4]=3;
    timer_kept=periodic ? 5000 : 1200;
    std_max=7; ext_max=0x80000008u;
    std1_c=1u<<17; std1_d=1u<<4|1u<<5|1u<<9; ext1_d=1u<<11|1u<<27|1u<<29; ext8_b=1u<<9|1u<<12|1u<<24;
    memset(&ip_cost_facts,0,sizeof ip_cost_facts);
    memset(ip_cost_result,0,sizeof ip_cost_result);
    memset(calls,0,sizeof calls);
    memset(printed,0,sizeof printed);
    wrong=turns=asked=0;
    silent=-1; probe_refuses=0;
}
static const IpCostResult *result(const char *name)
{
    for (unsigned i=0;i<IpCostRowCount;++i) if (!strcmp(ip_cost_rows[i].name,name)) return &ip_cost_result[i];
    bad(name,0);
    return ip_cost_result;
}
static unsigned lines(const char *with)
{
    unsigned n=0;
    for (const char *at=printed;(at=strstr(at,with))!=0;++at) ++n;
    return n;
}

static int check_all(void)
{
    static char text[IpCostScreen];
    machine(1);
    const Registers start=m;
    CHECK(!ip_cost_before(0x408,turn) && turns==2 && !asked);
    CHECK(ip_cost_facts.slot==100 && ip_cost_facts.gates==256 && !printed[0]);
    CHECK(!strcmp(ip_cost_behind(text,turn),"COST DONE") && turns==4);
    CHECK(!wrong && !memcmp(&start,&m,sizeof m));
    /* Every row ran, and of each two runs the second is kept. */
    for (unsigned i=1;i<IpCostRowCount;++i) {
        const uint32_t runs=ip_cost_runs(ip_cost_rows[i].kind);
        const IpCostResult *r=&ip_cost_result[i];
        const int efer=ip_cost_rows[i].at==0xc0000080u;
        if (r->state!=IpCostRan || r->before.median!=200*runs || r->after.median!=400*runs ||
            r->exits!=(efer ? 101*256 : 0)) {
            printf("FAIL row %s: %u %llu %llu %llu\n",ip_cost_rows[i].name,r->state,r->before.median/runs,
                   r->after.median/runs,r->exits);
            return 1;
        }
    }
    CHECK(calls[IpCostKeep]==4*101 && calls[IpCostDrop]==4*101 && calls[IpCostTimer]==4*101 && calls[IpCostHalt]==4*101);
    CHECK(lines("HV:IP:COST:")==IpCostRowCount && lines("\r\n")==IpCostRowCount && !lines("ABSENT") && !lines("NOANSWER"));
    /* For one instruction; the writes of CR3 are two in a turn. */
    CHECK(strstr(printed,"HV:IP:COST:RDMSR-EFER:BEFORE=00000000000000C8/00000000000000C8/00000000000000C8"
                     ":AFTER=0000000000000190/0000000000000190/0000000000000190:EXITS=0000000000006500\r\n"));
    CHECK(strstr(printed,"HV:IP:COST:CR3-TWO-ROOTS:BEFORE=0000000000000064/0000000000000064/0000000000000064"
                     ":AFTER=00000000000000C8/00000000000000C8/00000000000000C8:EXITS=0000000000000000\r\n"));
    CHECK(!strncmp(text,"SLOWER AS A GUEST",17) && strstr(text,"NOISY, not compared: APIC-TIMER 200 400, HLT-TIMER 200 400\r\n"));
    return 0;
}

/* The timer's interrupt does not come: that row and HLT have no numbers, HLT is not run, and
 * neither is asked again. `from`: the run of the table in which it begins. */
static int check_silence(unsigned from, unsigned timer_calls, unsigned halt_calls)
{
    static char text[IpCostScreen];
    machine(0);
    silent=IpCostTimer; silent_from=from;
    CHECK(!ip_cost_before(0x408,turn) && !strcmp(ip_cost_behind(text,turn),"COST DONE"));
    CHECK(!wrong && calls[IpCostTimer]==timer_calls && calls[IpCostHalt]==halt_calls);
    CHECK(lines("HV:IP:COST:APIC-TIMER:NOANSWER\r\n")==1 && lines("HV:IP:COST:HLT-TIMER:NOANSWER\r\n")==1 && lines("NOANSWER")==2);
    CHECK(result("APIC-SELF-IPI")->state==IpCostRan && strstr(text,", 2 without an answer") && !strstr(text,"NOISY"));
    return 0;
}

/* A processor with nothing but leaf 1, no MSRs and no free entry for our tables. */
static int check_poor(void)
{
    static char text[IpCostScreen];
    machine(1);
    std_max=1; ext_max=0x80000000u; std1_c=0; std1_d=0;
    for (unsigned i=1;i<256;++i) firmware_root[i]=3;
    CHECK(!ip_cost_before(0,turn) && !strcmp(ip_cost_behind(text,turn),"COST DONE") && !wrong);
    CHECK(!ip_cost_facts.slot && !ip_cost_facts.apic_base && !calls[IpCostRdmsr] && !calls[IpCostWrmsr]);
    CHECK(!calls[IpCostRoots] && !calls[IpCostSyscall] && !calls[IpCostSend] && !calls[IpCostHalt] && !calls[IpCostIn]);
    CHECK(calls[IpCostToCr3]==4*101 && lines("HV:IP:COST:RDMSR-EFER:ABSENT\r\n")==1);
    return 0;
}

/* The IDT of probe_begin() is refused: its name comes back, and there is no answer to show. */
static int check_refusal(void)
{
    static char text[IpCostScreen]="old";
    machine(1);
    probe_refuses="FIRMWARE IDT";
    CHECK(!strcmp(ip_cost_before(0,turn),"FIRMWARE IDT") && turns==1);
    CHECK(!strcmp(ip_cost_behind(text,turn),"FIRMWARE IDT") && !text[0] && !printed[0]);
    return 0;
}

int main(void)
{
    if (check_all() || check_silence(1,1,0) || check_silence(2,101+1,101) || check_silence(4,3*101+1,3*101) ||
        check_poor() || check_refusal()) return 1;
    puts("ip_cost_run_test: PASS");
    return 0;
}
