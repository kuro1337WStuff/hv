/* Host test of firmware/ip_cost.h: least, median and 99th percentile, the empty loop taken off,
 * the exits of a row, which rows each CPUID flag and fact of the machine offers, by name, and
 * which of them the screen shows, in which order and with which characters.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_cost_test.c */
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_cost.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#e); return 1; } } while (0)

static int stat_is(uint64_t *sample, unsigned n, uint64_t min, uint64_t median, uint64_t high)
{
    const IpCostStat s=ip_cost_stat(sample,n);
    if (s.min==min && s.median==median && s.high==high) return 1;
    printf("got %llu %llu %llu\n",s.min,s.median,s.high);
    return 0;
}

static int check_statistics(void)
{
    uint64_t odd[5]={50,10,40,20,30}, even[6]={60,10,40,21,30,50}, one[1]={7}, two[2]={9,4};
    CHECK(stat_is(odd,5,10,30,50));
    CHECK(stat_is(even,6,10,35,60));
    CHECK(stat_is(one,1,7,7,7));
    CHECK(stat_is(two,2,4,6,9));
    uint64_t run[IpCostSamples], hundred[100], huge[2]={UINT64_MAX,UINT64_MAX-2};
    CHECK(IpCostSamples==101);
    /* 1000 to 1100, falling. One disturbed sample does not reach the percentile, two do. */
    for (unsigned i=0;i<101;++i) run[i]=1100-i;
    CHECK(stat_is(run,101,1000,1050,1099));
    for (unsigned i=0;i<101;++i) run[i]=1100-i;
    run[50]=9000000;                                  /* was the median, 1050 */
    CHECK(stat_is(run,101,1000,1051,1100));
    run[3]=8000000;
    CHECK(stat_is(run,101,1000,1052,8000000));
    for (unsigned i=0;i<100;++i) hundred[i]=i+1;
    CHECK(stat_is(hundred,100,1,50,99));
    CHECK(stat_is(huge,2,UINT64_MAX-2,UINT64_MAX-1,UINT64_MAX));
    return 0;
}

static int check_arithmetic(void)
{
    const IpCostStat loop={5000,9000,20000}, empty={1000,3000,7000}, none={0,0,0};
    IpCostStat s=ip_cost_over(loop,empty);
    CHECK(s.min==4000 && s.median==6000 && s.high==17000);
    s=ip_cost_over(empty,loop);
    CHECK(s.min==0 && s.median==0 && s.high==0);
    s=ip_cost_over(loop,none);
    CHECK(s.min==5000 && s.median==9000 && s.high==20000);
    for (unsigned i=0;i<IpCostRowCount;++i) {
        const uint8_t kind=ip_cost_rows[i].kind;
        const char *name=ip_cost_rows[i].name;
        const int cache=!strcmp(name,"WBINVD") || !strcmp(name,"WBNOINVD");
        const int wait=!strcmp(name,"APIC-TIMER") || !strcmp(name,"HLT-TIMER");
        const int twice=!strcmp(name,"SWAPGS") || !strncmp(name,"CR3-",4);
        const uint32_t runs=cache?8u:wait?16u:256u;
        CHECK(ip_cost_runs(kind)==runs && ip_cost_instructions(kind)==(twice?2*runs:runs));
    }
    /* The count was 7 when the first request answered; 101 x 256 exits, then the second request. */
    CHECK(ip_cost_exits(7,7+25856+1)==25856);
    CHECK(ip_cost_exits(7,8)==0);
    return 0;
}

/* The rows offered beyond those of `before`, as their names in the order of the table. */
static int adds(const IpCostFacts *before, const IpCostFacts *after, const char *want)
{
    char got[1024]="";
    for (unsigned i=0;i<IpCostRowCount;++i) {
        const int was=before && ip_cost_offered(&ip_cost_rows[i],before), is=ip_cost_offered(&ip_cost_rows[i],after);
        if (was && !is) { printf("lost %s\n",ip_cost_rows[i].name); return 0; }
        if (is && !was) { if (*got) strcat_s(got,sizeof got," "); strcat_s(got,sizeof got,ip_cost_rows[i].name); }
    }
    if (!strcmp(got,want)) return 1;
    printf("got  '%s'\nwant '%s'\n",got,want);
    return 0;
}

static int check_selection(void)
{
    const IpCostFacts none={0};
    IpCostFacts msr=none, f, g;
    CHECK(ip_cost_rows[0].kind==IpCostEmpty);
    for (unsigned i=0;i<IpCostRowCount;++i) {
        CHECK(ip_cost_rows[i].kind<IpCostKinds && strlen(ip_cost_rows[i].name)<=IpCostName);
        for (unsigned j=0;j<i;++j) CHECK(strcmp(ip_cost_rows[i].name,ip_cost_rows[j].name));
        /* The run relies on it: HLT waits only behind a timer that was seen to come. */
        if (ip_cost_rows[i].kind==IpCostHalt) CHECK(ip_cost_rows[i-1].kind==IpCostTimer);
    }
    /* With nothing, exactly the rows that need nothing. */
    CHECK(adds(0,&none,"EMPTY CPUID0 MOV-TO-CR3 MOV-FROM-CR0 MOV-TO-CR0 MOV-FROM-CR4 MOV-TO-CR4 "
                       "MOV-FROM-CR8 MOV-TO-CR8 INVLPG WBINVD UD2 INT3 PAUSE"));
    msr.std1_d=1u<<5;
    CHECK(adds(&none,&msr,""));

    f=none; f.std1_d=1u<<4; CHECK(adds(&none,&f,"RDTSC"));
    f=none; f.ext1_d=1u<<4; CHECK(adds(&none,&f,"RDTSC"));
    f=none; f.pm_port=0x448; CHECK(adds(&none,&f,"IN-PMTIMER"));
    f=none; f.ext8_b=1u<<9; CHECK(adds(&none,&f,"WBNOINVD"));
    /* RDTSCP without MSR support: the instruction only. */
    f=none; f.ext1_d=1u<<27; CHECK(adds(&none,&f,"RDTSCP"));
    f=msr; f.ext1_d=1u<<27; CHECK(adds(&msr,&f,"RDTSCP RDMSR-TSCAUX WRMSR-TSCAUX"));
    f=msr; f.std7_c=1u<<22; CHECK(adds(&msr,&f,"RDMSR-TSCAUX WRMSR-TSCAUX"));
    static const unsigned spec[4]={14,15,24,28};
    for (unsigned i=0;i<4;++i) {
        f=msr; f.ext8_b=1u<<spec[i];
        CHECK(adds(&msr,&f,"RDMSR-SPECCTRL WRMSR-SPECCTRL"));
        f.std1_d=0; CHECK(adds(&none,&f,""));
    }
    f=msr; f.ext8_b=1u<<12; CHECK(adds(&msr,&f,"WRMSR-PREDCMD"));
    f.std1_d=0; CHECK(adds(&none,&f,""));
    f=msr; f.ext1_d=1u<<29;
    CHECK(adds(&msr,&f,"RDMSR-EFER WRMSR-EFER RDMSR-FSBASE WRMSR-FSBASE RDMSR-GSBASE WRMSR-GSBASE "
                      "RDMSR-KERNELGSBASE WRMSR-KERNELGSBASE SWAPGS"));
    g=f; g.ext1_d|=1u<<11; CHECK(adds(&f,&g,"RDMSR-LSTAR WRMSR-LSTAR"));
    f.ext1_d=1u<<11; CHECK(adds(&msr,&f,""));

    /* Our own page tables: a free entry, then one by one what else each row needs. */
    f=none; f.slot=255; CHECK(adds(&none,&f,"CR3-TWO-ROOTS"));
    g=f; g.gates=14; CHECK(adds(&f,&g,""));
    g.gates=15; CHECK(adds(&f,&g,"PAGE-FAULT"));
    g=f; g.std1_c=1u<<17; CHECK(adds(&f,&g,"CR3-PCID-KEEP CR3-PCID-DROP"));
    g.slot=0; CHECK(adds(&none,&g,""));
    f=msr; f.ext1_d=1u<<29|1u<<11;
    g=f; g.slot=1; CHECK(adds(&f,&g,"CR3-TWO-ROOTS SYSCALL-SYSRET"));
    f=g; g.ext8_b=1u<<24; CHECK(adds(&f,&g,"RDMSR-SPECCTRL WRMSR-SPECCTRL KERNEL-ENTRY"));
    f=g; f.slot=0; CHECK(adds(&f,&g,"CR3-TWO-ROOTS SYSCALL-SYSRET KERNEL-ENTRY"));
    f=none; f.slot=1; f.ext8_b=1u<<24; f.ext1_d=1u<<29|1u<<11; /* no RDMSR */
    CHECK(adds(&none,&f,"CR3-TWO-ROOTS SWAPGS"));

    /* The local APIC. */
    f=msr; f.std1_d|=1u<<9; CHECK(adds(&msr,&f,"RDMSR-APICBASE"));
    f=none; f.apic_base=UINT64_C(0xfee00900); CHECK(adds(&none,&f,"APIC-ID APIC-EOI"));
    g=f; g.spurious=0x1ff; CHECK(adds(&f,&g,""));      /* no gate */
    g.gates=0xf1; CHECK(adds(&f,&g,""));
    g.gates=0xf2; CHECK(adds(&f,&g,"APIC-SELF-IPI APIC-TIMER HLT-TIMER"));
    g.spurious=0xff; CHECK(adds(&f,&g,""));            /* switched off by software */
    g.spurious=0x1ff; g.in_service=1; CHECK(adds(&none,&g,"APIC-ID"));
    g.in_service=0; g.apic_base=UINT64_C(0xfee00d00); CHECK(adds(&none,&g,"")); /* x2APIC */
    g.apic_base=UINT64_C(0xfee00100); CHECK(adds(&none,&g,""));                  /* disabled */
    g.apic_base=UINT64_C(0xfee00500); CHECK(adds(&none,&g,""));
    return 0;
}

static unsigned row_of(const char *name)
{
    for (unsigned i=0;i<IpCostRowCount;++i) if (!strcmp(ip_cost_rows[i].name,name)) return i;
    printf("no row %s\n",name);
    return 0;
}
/* The medians for one instruction; `odd` counts more in the whole sample behind the entry. */
static void set(IpCostResult *r, const char *name, uint64_t before, uint64_t after, uint64_t odd, uint64_t exits)
{
    const unsigned i=row_of(name);
    const uint32_t each=ip_cost_instructions(ip_cost_rows[i].kind);
    r[i].state=IpCostRan;
    r[i].before.median=before*each;
    r[i].after.median=after*each+odd;
    r[i].exits=exits;
}

static int check_choice(void)
{
    static IpCostResult r[IpCostRowCount];
    uint8_t order[IpCostRowCount];
    char text[IpCostScreen], got[512]="";
    memset(r,0,sizeof r);
    set(r,"RDTSC",1000,1100,0,0);              /* exactly 1.10 is not above it */
    set(r,"CPUID0",1000,1100,1,0);             /* one count of the sample above */
    set(r,"WRMSR-SPECCTRL",200,3400,0,50);     /* stray exits, in fewer than half of 101 samples */
    set(r,"MOV-FROM-CR0",10,20,0,0);           /* twice, but ten counts */
    set(r,"MOV-FROM-CR4",10,20,1,0);
    set(r,"MOV-FROM-CR8",4,8,0,0);             /* as a read of CR0 in trial 459 */
    set(r,"WRMSR-EFER",130,2600,0,25856);
    set(r,"INVLPG",300,150,0,0);
    set(r,"WBINVD",1000000,2000000,0,51);
    set(r,"SWAPGS",50,100,0,0);                /* as WBINVD: in the order of the table */
    set(r,"PAUSE",0,11,0,0);                   /* nothing before: in front of all */
    set(r,"APIC-TIMER",2024641,5513094,0,0);   /* noisy, however much slower */
    r[row_of("HLT-TIMER")].state=IpCostSilent; /* no numbers count without an answer */
    r[row_of("HLT-TIMER")].after.median=1000000;
    r[row_of("APIC-SELF-IPI")].state=IpCostSilent;
    r[row_of("APIC-SELF-IPI")].after.median=1000000;
    r[row_of("WBNOINVD")].after.median=1000000; /* absent */
    const unsigned n=ip_cost_order(r,order);
    for (unsigned i=0;i<n;++i) { strcat_s(got,sizeof got,ip_cost_rows[order[i]].name); strcat_s(got,sizeof got," "); }
    if (strcmp(got,"PAUSE WRMSR-EFER WRMSR-SPECCTRL MOV-FROM-CR4 WBINVD SWAPGS CPUID0 ")) { printf("FAIL order %s\n",got); return 1; }
    CHECK(ip_cost_ratio(&r[row_of("WRMSR-SPECCTRL")])==1700 && ip_cost_ratio(&r[row_of("INVLPG")])==50);
    CHECK(ip_cost_ratio(&r[row_of("PAUSE")])==UINT64_MAX && ip_cost_ratio(&r[row_of("RDTSCP")])==100);
    ip_cost_screen(r,text);
    static const char want[]=
        "SLOWER AS A GUEST: median TSC counts, before and as a guest. * = our own exits\r\n"
        "PAUSE                  0     11   >999 \r\n"
        "WRMSR-EFER           130   2600  20.00*\r\n"
        "WRMSR-SPECCTRL       200   3400  17.00 \r\n"
        "MOV-FROM-CR4          10     20   2.00 \r\n"
        "WBINVD             1000K  2000K   2.00*\r\n"
        "SWAPGS                50    100   2.00 \r\n"
        "CPUID0              1000   1100   1.10 \r\n"
        "NOISY, not compared: APIC-TIMER 2024K 5513K\r\n"
        "REST: 4 up to 1.10 or 10 counts more, 32 not offered, 2 without an answer\r\n";
    if (strcmp(text,want)) { printf("FAIL text of the screen, got\n%s",text); return 1; }
    return 0;
}

static int counts_are(uint64_t value, const char *want)
{
    char got[32]="";
    IpCostText t={got,got+sizeof got-1};
    ip_cost_counts(&t,value,6);
    *t.at=0;
    if (!strcmp(got,want)) return 1;
    printf("%llu is '%s'\n",value,got);
    return 0;
}

/* Five characters of digits, then thousands, then millions. */
static int check_counts(void)
{
    CHECK(counts_are(0,"     0"));
    CHECK(counts_are(99999," 99999"));
    CHECK(counts_are(100000,"  100K"));
    CHECK(counts_are(9999999," 9999K"));
    CHECK(counts_are(10000000,"   10M"));
    return 0;
}

/* Is every line ended, none wider than 79 characters, and are there `want` of them? */
static int shape_is(const char *text, unsigned want)
{
    unsigned lines=0, width=0, widest=0;
    for (const char *c=text;*c;++c) {
        if (*c=='\n') { ++lines; if (width>widest) widest=width; width=0; }
        else if (*c!='\r') ++width;
    }
    if (!width && widest<=79 && lines==want) return 1;
    printf("FAIL lines %u widest %u\n%s",lines,widest,text);
    return 0;
}

/* Every row slower: two full columns, the count of the rest, and no line that wraps. */
static int check_screen(void)
{
    static IpCostResult r[IpCostRowCount];
    char text[IpCostScreen+1];
    for (unsigned i=0;i<IpCostRowCount;++i) set(r,ip_cost_rows[i].name,99999,UINT64_C(9999000000)-i*1000000,0,51);
    text[IpCostScreen]='#';
    ip_cost_screen(r,text);
    CHECK(text[IpCostScreen]=='#');
    if (!shape_is(text,1+16+1+1+1)) return 1;
    char more[32];
    sprintf_s(more,sizeof more,"\n%u more above 1.10",(unsigned)IpCostRowCount-2-32); /* two are noisy */
    CHECK(strstr(text,more));
    CHECK(strstr(text,"\nNOISY, not compared: APIC-TIMER 99999 9956M*, HLT-TIMER 99999 9955M*\r\n"));
    CHECK(strstr(text,"\nREST: 0 up to 1.10 or 10 counts more, 0 not offered, 0 without an answer\r\n"));
    /* The first and the 17th share the first line; the 32nd is the last one shown. */
    const char *second=strchr(text,'\n')+1;
    CHECK(!strncmp(second,"EMPTY ",6) && !strncmp(second+40,ip_cost_rows[16].name,strlen(ip_cost_rows[16].name)));
    CHECK(strstr(text,ip_cost_rows[31].name) && !strstr(text,ip_cost_rows[33].name));
    CHECK(second[38]=='*' && second[39]==' ' && second[78]=='*');

    /* The line about the rest at its widest: two digits in each of its numbers. */
    for (unsigned i=0;i<IpCostRowCount;++i) {
        r[i].after=r[i].before;
        r[i].state=(uint8_t)(i<12?IpCostSilent:i<24?IpCostAbsent:IpCostRan);
    }
    ip_cost_screen(r,text);
    if (!shape_is(text,3)) return 1;
    CHECK(strstr(text,"\nREST: 20 up to 1.10 or 10 counts more, 12 not offered, 12 without an answer\r\n"));
    return 0;
}

int main(void)
{
    if (check_statistics() || check_arithmetic() || check_selection() || check_choice() || check_counts() ||
        check_screen()) return 1;
    puts("ip_cost_test: PASS");
    return 0;
}
