/** @file Host control for per-processor SVM admission and enable with a fake
 * CPUID/MSR provider. Four fake processors: one without SVM, one with
 * VM_CR.SVMDIS set, two good. No real privileged instruction is executed. */
#include <stdio.h>
#include <string.h>
#include "../../firmware/stock_smp_admit.h"
#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)

typedef struct {
    uint32_t apic_id, ext_ecx, svm_edx, nasid, max_ext, phys_bits, vendor_b;
    uint64_t vm_cr, efer, hsave, pat;
    int efer_sticky, hsave_sticky; /* 0 = writes are lost */
    unsigned vm_cr_reads, writes, efer_writes, hsave_writes, illegal;
} FakeCpu;

static void fake_cpuid(void *ctx, uint32_t leaf, uint32_t sub, uint32_t out[4])
{
    FakeCpu *c=ctx; (void)sub;
    out[0]=out[1]=out[2]=out[3]=0;
    switch (leaf) {
    case 0: out[0]=0x10; out[1]=c->vendor_b; out[3]=0x69746e65u; out[2]=0x444d4163u; break;
    case 1: out[1]=c->apic_id<<24; out[2]=0x80202001u; out[3]=0x0789f3fdu; break;
    case 0x80000000u: out[0]=c->max_ext; break;
    case 0x80000001u: out[2]=c->ext_ecx; out[3]=0x21108b61u; break;
    case 0x80000008u: out[0]=0x3000u|c->phys_bits; break;
    case 0x8000000au: out[0]=1; out[1]=c->nasid; out[3]=c->svm_edx; break;
    default: break;
    }
}
static uint64_t fake_rdmsr(void *ctx, uint32_t msr)
{
    FakeCpu *c=ctx;
    if (msr==STOCK_SMP_MSR_VM_CR) {
        ++c->vm_cr_reads;
        if (!(c->ext_ecx&4u)) ++c->illegal; /* MSR absent without SVM: #GP on hardware */
        return c->vm_cr;
    }
    if (msr==STOCK_SMP_MSR_EFER) return c->efer;
    if (msr==STOCK_SMP_MSR_HSAVE) return c->hsave;
    if (msr==STOCK_SMP_MSR_PAT) return c->pat;
    ++c->illegal; return 0;
}
static void fake_wrmsr(void *ctx, uint32_t msr, uint64_t value)
{
    FakeCpu *c=ctx; ++c->writes;
    if (msr==STOCK_SMP_MSR_EFER) { ++c->efer_writes; if (c->efer_sticky) c->efer=value; }
    else if (msr==STOCK_SMP_MSR_HSAVE) {
        ++c->hsave_writes;
        if ((value&0xfff) || (value>>c->phys_bits)) ++c->illegal; /* #GP per 15.30.4 */
        else if (c->hsave_sticky) c->hsave=value;
    } else ++c->illegal;
}
static FakeCpu good(uint32_t id)
{
    FakeCpu c; memset(&c,0,sizeof c);
    c.apic_id=id; c.ext_ecx=4u|1u; c.svm_edx=0x89u; c.nasid=0x8000; c.max_ext=0x8000001fu;
    c.phys_bits=48; c.vendor_b=0x68747541u; c.efer=0xd01; c.pat=0x0007040600070406ull;
    c.efer_sticky=c.hsave_sticky=1;
    return c;
}
static StockSmpCpuOps ops_for(FakeCpu *c)
{
    StockSmpCpuOps o={fake_cpuid,fake_rdmsr,fake_wrmsr,c};
    return o;
}

int main(void)
{
    /* Machine: 0 = BSP, 1 = no SVM, 2 = SVMDIS, 3 = good AP. */
    FakeCpu cpu[4]={good(0),good(1),good(2),good(3)};
    cpu[1].ext_ecx&=~4u; cpu[2].vm_cr=STOCK_SMP_VM_CR_SVMDIS;
    StockSmpRow row[4]; StockSmpAdmit verdict[4]; unsigned launched=0;
    for (unsigned i=0;i<4;++i) {
        StockSmpCpuOps o=ops_for(&cpu[i]); uint64_t efer=0;
        verdict[i]=stock_smp_admit(&o,i,i?&row[0]:0,&row[i]);
        if (verdict[i]==StockSmpAdmitted) {
            verdict[i]=stock_smp_enable(&o,0x100000ull+0x1000ull*i,&row[i],&efer);
            if (verdict[i]==StockSmpAdmitted) { ++launched; CHECK(efer&STOCK_SMP_EFER_SVME); }
        }
    }
    CHECK(verdict[0]==StockSmpAdmitted && verdict[3]==StockSmpAdmitted && launched==2);
    CHECK(verdict[1]==StockSmpSvmAbsent && !strcmp(stock_smp_admit_name(verdict[1]),"SVM ABSENT"));
    CHECK(verdict[2]==StockSmpSvmDisabled && !strcmp(stock_smp_admit_name(verdict[2]),"SVMDIS SET"));
    /* Refused processors: never written, never SVM-enabled; VM_CR is not
     * touched on the processor without SVM. */
    CHECK(!cpu[1].writes && !cpu[2].writes && !cpu[1].vm_cr_reads && cpu[2].vm_cr_reads==1);
    CHECK(!(cpu[1].efer&STOCK_SMP_EFER_SVME) && !(cpu[2].efer&STOCK_SMP_EFER_SVME) && !cpu[1].hsave && !cpu[2].hsave);
    /* Admitted processors: SVME set, each its own host save page, order EFER then HSAVE. */
    CHECK((cpu[0].efer&STOCK_SMP_EFER_SVME) && (cpu[3].efer&STOCK_SMP_EFER_SVME));
    CHECK(cpu[0].hsave==0x100000ull && cpu[3].hsave==0x103000ull && cpu[0].hsave!=cpu[3].hsave);
    CHECK(cpu[0].efer_writes==1 && cpu[0].hsave_writes==1 && cpu[3].writes==2);
    for (unsigned i=0;i<4;++i) CHECK(!cpu[i].illegal);

    /* Each remaining gate: wrong input refuses with its own reason, no write. */
    struct { StockSmpAdmit want; const char *name; } gate[]={
        {StockSmpNotAmd,"NOT AMD"},{StockSmpNoSvmLeaf,"NO SVM LEAF"},{StockSmpNoNestedPaging,"NO NESTED PAGING"},
        {StockSmpNoNrips,"NO NRIPS"},{StockSmpNoAsid,"NO GUEST ASID"},{StockSmpWrongApicId,"WRONG APIC ID"},
        {StockSmpSvmRow,"SVM FEATURE ROW"},{StockSmpPhysBits,"PHYS BITS"},{StockSmpPatRow,"PAT ROW"},
        {StockSmpCpuRow,"CPU FEATURE ROW"} };
    for (unsigned g=0;g<sizeof gate/sizeof gate[0];++g) {
        FakeCpu c=good(5); StockSmpRow r;
        switch (gate[g].want) {
        case StockSmpNotAmd: c.vendor_b=0x756e6547u; break;
        case StockSmpNoSvmLeaf: c.max_ext=0x80000008u; break;
        case StockSmpNoNestedPaging: c.svm_edx&=~1u; break;
        case StockSmpNoNrips: c.svm_edx&=~8u; break;
        case StockSmpNoAsid: c.nasid=1; break;
        case StockSmpWrongApicId: c.apic_id=6; break;
        case StockSmpSvmRow: c.svm_edx&=~0x80u; break; /* BSP has decode assists */
        case StockSmpPhysBits: c.phys_bits=40; break;
        case StockSmpPatRow: c.pat=0x0007040600070407ull; break;
        default: c.ext_ecx&=~1u; break;                /* BSP has LAHF/SAHF */
        }
        StockSmpCpuOps o=ops_for(&c);
        StockSmpAdmit a=stock_smp_admit(&o,5,&row[0],&r);
        CHECK(a==gate[g].want && !strcmp(stock_smp_admit_name(a),gate[g].name) && !c.writes && !c.illegal);
    }
    /* The same processor with nothing altered is admitted against the BSP row. */
    { FakeCpu c=good(5); StockSmpRow r; StockSmpCpuOps o=ops_for(&c);
      CHECK(stock_smp_admit(&o,5,&row[0],&r)==StockSmpAdmitted && r.apic_id==5 && r.nasid==0x8000 && r.phys_bits==48); }

    /* Enable: range errors refuse before any MSR write (would #GP). */
    { FakeCpu c=good(7); StockSmpRow r; StockSmpCpuOps o=ops_for(&c); uint64_t efer=1;
      CHECK(stock_smp_admit(&o,7,0,&r)==StockSmpAdmitted);
      CHECK(stock_smp_enable(&o,0,&r,&efer)==StockSmpHsaveRange && !efer);
      CHECK(stock_smp_enable(&o,0x100800ull,&r,&efer)==StockSmpHsaveRange);
      CHECK(stock_smp_enable(&o,1ull<<48,&r,&efer)==StockSmpHsaveRange);
      CHECK(!c.writes && !(c.efer&STOCK_SMP_EFER_SVME) && !c.illegal);
      CHECK(stock_smp_enable(&o,(1ull<<48)-0x1000,&r,&efer)==StockSmpAdmitted && c.hsave==(1ull<<48)-0x1000); }
    /* EFER.SVME that does not stick: refused, VM_HSAVE_PA never written. */
    { FakeCpu c=good(7); c.efer_sticky=0; StockSmpRow r; StockSmpCpuOps o=ops_for(&c); uint64_t efer=0;
      CHECK(stock_smp_admit(&o,7,0,&r)==StockSmpAdmitted);
      CHECK(stock_smp_enable(&o,0x200000,&r,&efer)==StockSmpEferStuck && !c.hsave_writes && !(efer&STOCK_SMP_EFER_SVME)); }
    /* VM_HSAVE_PA that does not stick: refused and SVME cleared again. */
    { FakeCpu c=good(7); c.hsave_sticky=0; StockSmpRow r; StockSmpCpuOps o=ops_for(&c); uint64_t efer=0;
      CHECK(stock_smp_admit(&o,7,0,&r)==StockSmpAdmitted);
      CHECK(stock_smp_enable(&o,0x200000,&r,&efer)==StockSmpHsaveStuck && !(c.efer&STOCK_SMP_EFER_SVME) &&
            !(efer&STOCK_SMP_EFER_SVME) && !strcmp(stock_smp_admit_name(StockSmpHsaveStuck),"HSAVE STUCK")); }
    CHECK(!strcmp(stock_smp_admit_name((StockSmpAdmit)99),"UNKNOWN"));
    puts("stock SMP admission: SVM absent and SVMDIS refused by name, rest enabled with own host save area; 10 gates; enable range/stuck: PASS");
    return 0;
}
