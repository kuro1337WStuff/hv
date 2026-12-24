/* Host test of firmware/ip_cost.h: least and median, the empty loop taken off, the exits
 * of a row, and which rows each CPUID flag and fact of the machine offers, by name.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_cost_test.c */
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_cost.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#e); return 1; } } while (0)

static int stat_is(uint64_t *sample, unsigned n, uint64_t min, uint64_t median)
{
    const IpCostStat s=ip_cost_stat(sample,n);
    return s.min==min && s.median==median;
}

static int check_statistics(void)
{
    uint64_t odd[5]={50,10,40,20,30}, even[6]={60,10,40,21,30,50}, one[1]={7}, two[2]={9,4};
    CHECK(stat_is(odd,5,10,30));
    CHECK(stat_is(even,6,10,35));
    CHECK(stat_is(one,1,7,7));
    CHECK(stat_is(two,2,4,6));
    uint64_t outlier[15], equal[15], huge[2]={UINT64_MAX,UINT64_MAX-2};
    for (unsigned i=0;i<15;++i) { outlier[i]=1000+i; equal[i]=123; }
    outlier[3]=1000000;
    CHECK(stat_is(outlier,15,1000,1008));
    CHECK(stat_is(equal,15,123,123));
    CHECK(stat_is(huge,2,UINT64_MAX-2,UINT64_MAX-1));
    return 0;
}

static int check_arithmetic(void)
{
    CHECK(ip_cost_one(10240+2048,2048,1024)==10);
    CHECK(ip_cost_one(2048+1023,2048,1024)==0);
    CHECK(ip_cost_one(2048,2048,1024)==0);
    CHECK(ip_cost_one(100,2048,1024)==0);
    CHECK(ip_cost_one(0,1,1)==0);
    const IpCostStat loop={5000,9000}, empty={1000,3000}, none={0,0};
    IpCostStat s=ip_cost_each(loop,empty,1000);
    CHECK(s.min==4 && s.median==6);
    s=ip_cost_each(empty,loop,1000);
    CHECK(s.min==0 && s.median==0);
    s=ip_cost_each(loop,none,1000);
    CHECK(s.min==5 && s.median==9);
    CHECK(ip_cost_runs(IpCostRdmsr)==1024 && ip_cost_instructions(IpCostRdmsr)==1024);
    CHECK(ip_cost_runs(IpCostWbinvd)==64 && ip_cost_instructions(IpCostWbinvd)==64);
    CHECK(ip_cost_runs(IpCostSwapgs)==1024 && ip_cost_instructions(IpCostSwapgs)==2048);
    /* The count was 7 when the first request answered; 15 x 1024 exits, then the second request. */
    CHECK(ip_cost_exits(7,7+15360+1)==15360);
    CHECK(ip_cost_exits(7,8)==0);
    return 0;
}

/* The rows offered beyond those of `before`, as their names in the order of the table. */
static int adds(const IpCostFacts *before, const IpCostFacts *after, const char *want)
{
    char got[512]="";
    for (unsigned i=0;i<IpCostRowCount;++i) {
        const int was=ip_cost_offered(&ip_cost_rows[i],before), is=ip_cost_offered(&ip_cost_rows[i],after);
        if (was && !is) { printf("lost %s\n",ip_cost_rows[i].name); return 0; }
        if (is && !was) { if (*got) strcat_s(got,sizeof got," "); strcat_s(got,sizeof got,ip_cost_rows[i].name); }
    }
    if (!strcmp(got,want)) return 1;
    printf("got  '%s'\nwant '%s'\n",got,want);
    return 0;
}

static int check_selection(void)
{
    static const char plain[]="EMPTY CPUID0 MOV-TO-CR3 MOV-FROM-CR0 MOV-TO-CR0 MOV-FROM-CR4 MOV-TO-CR4 "
                              "MOV-FROM-CR8 MOV-TO-CR8 INVLPG WBINVD PAUSE";
    const IpCostFacts none={0};
    IpCostFacts msr=none, f;
    CHECK(ip_cost_rows[0].kind==IpCostEmpty);
    for (unsigned i=0;i<IpCostRowCount;++i) {
        CHECK(ip_cost_rows[i].kind<IpCostKinds);
        for (unsigned j=0;j<i;++j) CHECK(strcmp(ip_cost_rows[i].name,ip_cost_rows[j].name));
    }
    /* With nothing, exactly the rows that need nothing. */
    char got[512]="";
    for (unsigned i=0;i<IpCostRowCount;++i) if (ip_cost_offered(&ip_cost_rows[i],&none)) {
        if (*got) strcat_s(got,sizeof got," ");
        strcat_s(got,sizeof got,ip_cost_rows[i].name);
    }
    CHECK(!strcmp(got,plain));
    msr.std1_d=1u<<5;
    CHECK(adds(&none,&msr,""));

    f=none; f.std1_d=1u<<4; CHECK(adds(&none,&f,"RDTSC"));
    f=none; f.ext1_d=1u<<4; CHECK(adds(&none,&f,"RDTSC"));
    f=none; f.pm_port=0x448; CHECK(adds(&none,&f,"IN-PMTIMER"));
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
    {
        IpCostFacts lm=f;
        f.ext1_d|=1u<<11; CHECK(adds(&lm,&f,"RDMSR-LSTAR WRMSR-LSTAR"));
        f.ext1_d=1u<<11; CHECK(adds(&msr,&f,""));
    }
    f=msr; f.std1_d|=1u<<9; CHECK(adds(&msr,&f,"RDMSR-APICBASE"));
    f=none; f.apic_base=UINT64_C(0xfee00900); CHECK(adds(&none,&f,"APIC-ID APIC-EOI"));
    f.in_service=1; CHECK(adds(&none,&f,"APIC-ID"));
    f.in_service=0; f.apic_base=UINT64_C(0xfee00d00); CHECK(adds(&none,&f,""));  /* x2APIC */
    f.apic_base=UINT64_C(0xfee00100); CHECK(adds(&none,&f,""));                  /* disabled */
    f.apic_base=UINT64_C(0xfee00500); CHECK(adds(&none,&f,""));
    return 0;
}

int main(void)
{
    if (check_statistics() || check_arithmetic() || check_selection()) return 1;
    puts("ip_cost_test: PASS");
    return 0;
}
