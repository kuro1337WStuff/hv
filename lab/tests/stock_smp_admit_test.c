/** @file Host control for per-processor SVM admission and enable with a fake
 * CPUID/MSR provider. Four fake processors: one without SVM, one with
 * VM_CR.SVMDIS set, two good. No real privileged instruction is executed. */
#include <stdio.h>
#include <string.h>
#include "../../firmware/stock_smp_admit.h"
#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)

typedef struct {
    uint32_t apic_id, ext_ecx, svm_edx, nasid, max_ext, phys_bits, vendor_b;
    uint32_t max_basic, basic_ecx; /* CPUID.1.ECX: bit 26 XSAVE, bit 27 mirrors CR4.OSXSAVE */
    uint64_t xcr0_supported;       /* CPUID.0Dh.0 EDX:EAX when XSAVE exists */
    uint64_t vm_cr, efer, hsave, pat, tsc_aux, debugctl, lbr_select, mtrr_cap, mtrr_def, mtrr[0x100];
    uint32_t leaf7_ebx, leaf7_ecx, leaf7_edx, ext8_ebx, leaf1a_eax, leaf21_eax, leaf22_eax;
    int efer_sticky, hsave_sticky, vm_cr_sticky; /* 0 = writes are lost */
    uint32_t xsave_bytes;          /* CPUID.0Dh.0 EBX */
    unsigned vm_cr_reads, writes, efer_writes, hsave_writes, illegal;
} FakeCpu;

static void fake_cpuid(void *ctx, uint32_t leaf, uint32_t sub, uint32_t out[4])
{
    FakeCpu *c=ctx; (void)sub;
    out[0]=out[1]=out[2]=out[3]=0;
    switch (leaf) {
    case 0: out[0]=c->max_basic; out[1]=c->vendor_b; out[3]=0x69746e65u; out[2]=0x444d4163u; break;
    case 1: out[1]=c->apic_id<<24; out[2]=c->basic_ecx; out[3]=0x0789f3fdu; break;
    case 0xd: if (c->max_basic<0xd) ++c->illegal; /* beyond the maximum leaf: undefined data */
        if (c->basic_ecx&STOCK_SMP_CPUID1_XSAVE) { out[0]=(uint32_t)c->xcr0_supported; out[1]=c->xsave_bytes; out[3]=(uint32_t)(c->xcr0_supported>>32); }
        break;
    case 0x80000000u: out[0]=c->max_ext; break;
    case 0x80000001u: out[2]=c->ext_ecx; out[3]=0x21108b61u; break;
    case 7: if (c->max_basic<7) ++c->illegal;
        out[1]=c->leaf7_ebx; out[2]=c->leaf7_ecx; out[3]=c->leaf7_edx; break;
    case 0x80000008u: out[0]=0x3000u|c->phys_bits; out[1]=c->ext8_ebx; break;
    case 0x8000001au: if (c->max_ext<leaf) ++c->illegal;
        out[0]=c->leaf1a_eax; break;
    case 0x80000021u: if (c->max_ext<leaf) ++c->illegal;
        out[0]=c->leaf21_eax; break;
    case 0x80000022u: out[0]=c->leaf22_eax; break;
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
    if (msr==STOCK_SMP_MSR_TSC_AUX) { if (!(c->leaf7_ecx&(1u<<22))) ++c->illegal; return c->tsc_aux; }
    if (msr==STOCK_SMP_MSR_DEBUGCTL) return c->debugctl;
    if (msr==STOCK_SMP_MSR_LBR_SELECT) { if (!(c->leaf22_eax&2u) || c->max_ext<0x80000022u) ++c->illegal; return c->lbr_select; }
    if (msr==STOCK_SMP_MSR_MTRRCAP) return c->mtrr_cap;
    if (msr==STOCK_SMP_MSR_MTRRDEF) return c->mtrr_def;
    if (msr>=0x200u && msr<0x200u+2u*(uint32_t)(c->mtrr_cap&0xff)) return c->mtrr[msr-0x200u];
    if (msr>=0x250u && msr<0x270u && (c->mtrr_cap&0x100u)) return c->mtrr[msr-0x200u];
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
    } else if (msr==STOCK_SMP_MSR_VM_CR) { if (c->vm_cr_sticky) c->vm_cr=value; }
    else ++c->illegal;
}
static FakeCpu good(uint32_t id)
{
    FakeCpu c; memset(&c,0,sizeof c);
    c.apic_id=id; c.ext_ecx=4u|1u; c.svm_edx=0x89u; c.nasid=0x8000; c.max_ext=0x80000022u;
    c.phys_bits=48; c.vendor_b=0x68747541u; c.efer=0xd01; c.pat=0x0007040600070406ull;
    c.max_basic=0x10; c.basic_ecx=0x80202001u|STOCK_SMP_CPUID1_XSAVE; c.xcr0_supported=7;
    c.efer_sticky=c.hsave_sticky=1;
    c.leaf7_ebx=1u<<10; c.leaf7_ecx=1u<<22; c.ext8_ebx=1u<<2; c.leaf22_eax=2;
    c.mtrr_cap=0x508; c.mtrr_def=0xc06;
    for (unsigned i=0;i<16;++i) c.mtrr[i]=0x80000000ull*(i+1)+6;
    for (unsigned i=0x50;i<0x70;++i) c.mtrr[i]=0x0606060606060606ull;
    return c;
}
static StockSmpCpuOps ops_for(FakeCpu *c)
{
    StockSmpCpuOps o={fake_cpuid,fake_rdmsr,fake_wrmsr,c};
    return o;
}

/* One flag at a time missing on a processor whose BSP has every one. Literal
 * here: which bits count, and that INVPCID (EBX[10]) has a reason of its own.
 * OSPKE (ECX[4]) never counts. Of the last three words only the bits that a
 * guest reads do. A flag the BSP lacks is no reason to refuse. */
static int each_flag(void)
{
    FakeCpu b=good(0), c=good(5);
    const struct { uint32_t *bsp, *cpu, counts; } t[]={
        {&b.leaf7_ebx,&c.leaf7_ebx,0xffffffffu},{&b.leaf7_ecx,&c.leaf7_ecx,0xffffffefu},{&b.leaf7_edx,&c.leaf7_edx,0x00000010u},
        {&b.leaf1a_eax,&c.leaf1a_eax,0x0000000fu},{&b.leaf21_eax,&c.leaf21_eax,0x6019ce66u}};
    StockSmpCpuOps bo=ops_for(&b), o=ops_for(&c);
    StockSmpRow br, r;
    for (unsigned i=0;i<sizeof t/sizeof t[0];++i) for (unsigned bit=0;bit<32;++bit) {
        const uint32_t flag=1u<<bit;
        b=good(0); c=good(5);
        *t[i].bsp=0xffffffffu; *t[i].cpu=~flag;
        const StockSmpAdmit want=!(t[i].counts&flag) ? StockSmpAdmitted : !i && bit==10 ? StockSmpInterceptRow : StockSmpCpuRow;
        CHECK(stock_smp_admit(&bo,0,0,0,&br)==StockSmpAdmitted && stock_smp_admit(&o,5,&br,0,&r)==want && !c.writes && !c.illegal);
        if (!i && bit==10) continue; /* the intercept word has to be equal, not only sufficient */
        CHECK(stock_smp_admit(&o,5,0,0,&br)==StockSmpAdmitted && stock_smp_admit(&bo,0,&br,0,&r)==StockSmpAdmitted);
    }
    /* A processor whose largest extended leaf lies below the two is not asked for them. */
    b=good(0); c=good(5); b.leaf1a_eax=b.leaf21_eax=c.leaf1a_eax=c.leaf21_eax=0xffffffffu; b.max_ext=c.max_ext=0x80000019u;
    CHECK(stock_smp_admit(&bo,0,0,0,&br)==StockSmpAdmitted && !br.ext1a_eax && !br.ext21_eax);
    CHECK(stock_smp_admit(&o,5,&br,0,&r)==StockSmpAdmitted && !b.illegal && !c.illegal);
    b.max_ext=0x80000021u;
    CHECK(stock_smp_admit(&bo,0,0,0,&br)==StockSmpAdmitted && br.ext1a_eax && br.ext21_eax);
    CHECK(stock_smp_admit(&o,5,&br,0,&r)==StockSmpCpuRow && !c.illegal);
    return 0;
}

int main(void)
{
    if (each_flag()) return 1;
    /* Machine: 0 = BSP, 1 = no SVM, 2 = SVMDIS, 3 = good AP. The BSP has
     * already set CR4.OSXSAVE and runs with XCR0 = x87|SSE|YMM, so its
     * CPUID.1.ECX[27] reads 1; the APs are admitted on the start page's
     * CR4, where the same bit reads 0. */
    const uint64_t bsp_xcr0=7;
    FakeCpu cpu[4]={good(0),good(1),good(2),good(3)};
    cpu[0].basic_ecx|=STOCK_SMP_CPUID1_OSXSAVE;
    cpu[1].ext_ecx&=~4u; cpu[2].vm_cr=STOCK_SMP_VM_CR_SVMDIS;
    StockSmpRow row[4]; StockSmpAdmit verdict[4]; unsigned launched=0;
    for (unsigned i=0;i<4;++i) {
        StockSmpCpuOps o=ops_for(&cpu[i]); uint64_t efer=0;
        verdict[i]=stock_smp_admit(&o,i,i?&row[0]:0,bsp_xcr0,&row[i]);
        if (verdict[i]==StockSmpAdmitted) {
            verdict[i]=stock_smp_enable(&o,0x100000ull+0x1000ull*i,&row[i],&efer);
            if (verdict[i]==StockSmpAdmitted) { ++launched; CHECK(efer&STOCK_SMP_EFER_SVME); }
        }
    }
    CHECK(verdict[0]==StockSmpAdmitted && verdict[3]==StockSmpAdmitted && launched==2);
    CHECK((row[0].basic_ecx&STOCK_SMP_CPUID1_OSXSAVE) && !(row[3].basic_ecx&STOCK_SMP_CPUID1_OSXSAVE) &&
          row[0].xcr0_supported==7 && row[3].xcr0_supported==7);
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
        {StockSmpCpuRow,"CPU FEATURE ROW"},{StockSmpInterceptRow,"INTERCEPT ROW"},{StockSmpTscAuxRow,"TSC AUX ROW"},
        {StockSmpDebugCtl,"DEBUGCTL ROW"},{StockSmpLbrStack,"LBR STACK"},{StockSmpMtrrRow,"MTRR ROW"},
        {StockSmpNoXsave,"NO XSAVE"},{StockSmpXcr0Row,"XCR0 COMPONENT"} };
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
        case StockSmpInterceptRow: c.leaf7_ebx=0; break;      /* no INVPCID: other vector-5 word */
        case StockSmpTscAuxRow: c.tsc_aux=3; break;
        case StockSmpDebugCtl: c.debugctl=1; break;
        case StockSmpLbrStack: c.lbr_select=0x40; break;
        case StockSmpMtrrRow: c.mtrr[0x68]^=1; break;         /* one fixed range differs */
        case StockSmpNoXsave: c.basic_ecx&=~STOCK_SMP_CPUID1_XSAVE; break; /* XSETBV would not exist */
        case StockSmpXcr0Row: c.xcr0_supported=3; break;      /* no YMM component: XSETBV(7) would #GP */
        default: c.ext_ecx&=~1u; break;                /* BSP has LAHF/SAHF */
        }
        StockSmpCpuOps o=ops_for(&c);
        StockSmpAdmit a=stock_smp_admit(&o,5,&row[0],bsp_xcr0,&r);
        CHECK(a==gate[g].want && !strcmp(stock_smp_admit_name(a),gate[g].name) && !c.writes && !c.illegal);
    }
    /* The same processor with nothing altered is admitted against the BSP row. */
    { FakeCpu c=good(5); StockSmpRow r; StockSmpCpuOps o=ops_for(&c);
      CHECK(stock_smp_admit(&o,5,&row[0],bsp_xcr0,&r)==StockSmpAdmitted && r.apic_id==5 && r.nasid==0x8000 && r.phys_bits==48); }
    /* CPUID.1.ECX[27] and CPUID.7.ECX[4] mirror CR4.OSXSAVE and CR4.PKE,
     * which an AP has not adopted yet: a difference in either direction
     * is not a missing capability. */
    { FakeCpu b=good(0), c=good(5); StockSmpRow br, r; StockSmpCpuOps bo=ops_for(&b), o=ops_for(&c);
      b.basic_ecx|=STOCK_SMP_CPUID1_OSXSAVE; b.leaf7_ecx|=STOCK_SMP_CPUID7_OSPKE|(1u<<3); c.leaf7_ecx|=1u<<3;
      CHECK(stock_smp_admit(&bo,0,0,bsp_xcr0,&br)==StockSmpAdmitted);
      CHECK(stock_smp_admit(&o,5,&br,bsp_xcr0,&r)==StockSmpAdmitted && !c.illegal);
      b.basic_ecx&=~STOCK_SMP_CPUID1_OSXSAVE; b.leaf7_ecx&=~STOCK_SMP_CPUID7_OSPKE;
      c.basic_ecx|=STOCK_SMP_CPUID1_OSXSAVE; c.leaf7_ecx|=STOCK_SMP_CPUID7_OSPKE;
      CHECK(stock_smp_admit(&bo,0,0,0,&br)==StockSmpAdmitted);
      CHECK(stock_smp_admit(&o,5,&br,0,&r)==StockSmpAdmitted);
      /* XSAVE itself stays a capability even when no XCR0 is to be loaded,
       * and so does every other bit of the two leaf-7 words: the BSP's
       * CR4.SMEP (EBX[7]) or CR4.PKE (ECX[3]) would #GP on an AP without it. */
      c=good(5); c.basic_ecx&=~STOCK_SMP_CPUID1_XSAVE; c.leaf7_ecx|=1u<<3;
      CHECK(stock_smp_admit(&o,5,&br,0,&r)==StockSmpCpuRow);
      c=good(5);
      CHECK(stock_smp_admit(&o,5,&br,0,&r)==StockSmpCpuRow);       /* no PKU, BSP has it */
      c=good(5); c.leaf7_ecx|=1u<<3; b.leaf7_ebx|=1u<<7;
      CHECK(stock_smp_admit(&bo,0,0,0,&br)==StockSmpAdmitted);
      CHECK(stock_smp_admit(&o,5,&br,0,&r)==StockSmpCpuRow && !c.writes);  /* no SMEP, BSP has it */
      c.leaf7_ebx|=1u<<7;
      CHECK(stock_smp_admit(&o,5,&br,0,&r)==StockSmpAdmitted); }
    /* XCR0 the BSP runs with must fit this processor before XSETBV: a
     * component in the upper half, a maximum leaf below 0Dh and the BSP
     * itself are all checked; the supported mask is only read with XSAVE. */
    { FakeCpu c=good(5); StockSmpRow r; StockSmpCpuOps o=ops_for(&c);
      c.xcr0_supported=7|UINT64_C(1)<<62;
      CHECK(stock_smp_admit(&o,5,&row[0],7|UINT64_C(1)<<62,&r)==StockSmpAdmitted && r.xcr0_supported==(7|UINT64_C(1)<<62));
      c.xcr0_supported=7;
      CHECK(stock_smp_admit(&o,5,&row[0],7|UINT64_C(1)<<62,&r)==StockSmpXcr0Row);
      CHECK(stock_smp_admit(&o,5,&row[0],0xe7,&r)==StockSmpXcr0Row && stock_smp_admit(&o,5,&row[0],3,&r)==StockSmpAdmitted);
      c.max_basic=7;
      CHECK(stock_smp_admit(&o,5,&row[0],bsp_xcr0,&r)==StockSmpXcr0Row && !r.xcr0_supported && !c.illegal);
      c=good(0); c.xcr0_supported=3;
      CHECK(stock_smp_admit(&o,0,0,bsp_xcr0,&r)==StockSmpXcr0Row && !c.writes);
      c=good(5); c.basic_ecx&=~STOCK_SMP_CPUID1_XSAVE; c.xcr0_supported=7;
      CHECK(stock_smp_admit(&o,5,&row[0],bsp_xcr0,&r)==StockSmpNoXsave && !r.xcr0_supported && !c.illegal); }

    /* Enable: range errors refuse before any MSR write (would #GP). */
    { FakeCpu c=good(7); StockSmpRow r; StockSmpCpuOps o=ops_for(&c); uint64_t efer=1;
      CHECK(stock_smp_admit(&o,7,0,0,&r)==StockSmpAdmitted);
      CHECK(stock_smp_enable(&o,0,&r,&efer)==StockSmpHsaveRange && !efer);
      CHECK(stock_smp_enable(&o,0x100800ull,&r,&efer)==StockSmpHsaveRange);
      CHECK(stock_smp_enable(&o,1ull<<48,&r,&efer)==StockSmpHsaveRange);
      CHECK(!c.writes && !(c.efer&STOCK_SMP_EFER_SVME) && !c.illegal);
      CHECK(stock_smp_enable(&o,(1ull<<48)-0x1000,&r,&efer)==StockSmpAdmitted && c.hsave==(1ull<<48)-0x1000); }
    /* EFER.SVME that does not stick: refused, VM_HSAVE_PA never written. */
    { FakeCpu c=good(7); c.efer_sticky=0; StockSmpRow r; StockSmpCpuOps o=ops_for(&c); uint64_t efer=0;
      CHECK(stock_smp_admit(&o,7,0,0,&r)==StockSmpAdmitted);
      CHECK(stock_smp_enable(&o,0x200000,&r,&efer)==StockSmpEferStuck && !c.hsave_writes && !(efer&STOCK_SMP_EFER_SVME)); }
    /* VM_HSAVE_PA that does not stick: refused after SVME had been set, and
     * SVME written back to 0: two EFER writes, one VM_HSAVE_PA write. */
    { FakeCpu c=good(7); c.hsave_sticky=0; StockSmpRow r; StockSmpCpuOps o=ops_for(&c); uint64_t efer=0;
      CHECK(stock_smp_admit(&o,7,0,0,&r)==StockSmpAdmitted);
      CHECK(stock_smp_enable(&o,0x200000,&r,&efer)==StockSmpHsaveStuck && !(c.efer&STOCK_SMP_EFER_SVME) &&
            !(efer&STOCK_SMP_EFER_SVME) && !strcmp(stock_smp_admit_name(StockSmpHsaveStuck),"HSAVE STUCK"));
      CHECK(c.efer_writes==2 && c.hsave_writes==1); }
    /* A matching HLT alone cannot authorize the stock guest. Use addresses
     * with identical low words to detect truncated comparisons as well. */
    for (int matched=0; matched<=1; ++matched) {
        FakeCpu c=good(0); StockSmpCpuOps o=ops_for(&c); uint32_t passed=0;
        const uint64_t probe=0x200000, stock=0x100200000ull;
        c.efer|=STOCK_SMP_EFER_SVME; c.hsave=probe; c.hsave_sticky=0;
        const char *stop=stock_smp_finish_bsp_probe(&o,stock,matched,&passed);
        CHECK(stop && !strcmp(stop,"FAIL:HSAVE RESTORE") && !passed && c.hsave==probe);
        c.hsave_sticky=1;
        CHECK(!stock_smp_finish_bsp_probe(&o,stock,matched,&passed));
        CHECK(passed==(uint32_t)matched && c.hsave==stock && !c.illegal);
    }
    /* MTRR rows: a variable-range difference, a default-type difference and
     * more variable ranges than the row can hold are each refused; a
     * processor without RDTSCP/RDPID or the LBR leaf never reads those MSRs. */
    { FakeCpu c=good(5); StockSmpRow r; StockSmpCpuOps o=ops_for(&c);
      c.mtrr[9]^=0x1000; CHECK(stock_smp_admit(&o,5,&row[0],bsp_xcr0,&r)==StockSmpMtrrRow);
      c=good(5); c.mtrr_def=0x806; CHECK(stock_smp_admit(&o,5,&row[0],bsp_xcr0,&r)==StockSmpMtrrRow);
      c=good(5); c.mtrr_cap=0x511; CHECK(stock_smp_admit(&o,5,&row[0],bsp_xcr0,&r)==StockSmpMtrrRow && !c.illegal);
      /* Without RDTSCP/RDPID or the LBR leaf those MSRs are never read. The
       * BSP row of this case has no RDPID either, so only TSC_AUX is at issue. */
      FakeCpu b=good(0); StockSmpRow br; StockSmpCpuOps bo=ops_for(&b); b.leaf7_ecx=0;
      CHECK(stock_smp_admit(&bo,0,0,bsp_xcr0,&br)==StockSmpAdmitted && !b.illegal && br.tsc_aux==0);
      c=good(5); c.leaf7_ecx=0; c.tsc_aux=9; c.max_ext=0x8000001fu; c.leaf22_eax=0; c.lbr_select=0x40;
      CHECK(stock_smp_admit(&o,5,&br,bsp_xcr0,&r)==StockSmpAdmitted && !c.illegal && r.tsc_aux==0 && !r.lbr_stack);
      CHECK(row[0].mtrr_count==8 && row[0].mtrr_def==0xc06 && row[0].mtrr_var[15]==0x80000000ull*16+6 &&
            row[0].mtrr_fixed[10]==0x0606060606060606ull && stock_smp_intercept_inputs(&row[0])==1); }
    /* XSAVE area size under the first processor's XCR0 (CPUID 0Dh.0 EBX):
     * equal passes, any other size is refused by name; nothing is written. */
    { FakeCpu c=good(5); StockSmpCpuOps o=ops_for(&c);
      c.xsave_bytes=832;
      CHECK(stock_smp_xstate_row(&o,832)==StockSmpAdmitted);
      CHECK(stock_smp_xstate_row(&o,2432)==StockSmpXstateRow && stock_smp_xstate_row(&o,576)==StockSmpXstateRow);
      CHECK(!strcmp(stock_smp_admit_name(StockSmpXstateRow),"XSTATE ROW") && !c.writes && !c.illegal); }
    /* INIT redirection: VM_CR bit 1 is set, every other bit is written back
     * as read and the old value is handed out; a bit that does not stay is
     * refused by name. */
    { FakeCpu c=good(5); StockSmpCpuOps o=ops_for(&c); uint64_t old=~0ull;
      c.vm_cr=(1u<<0)|(1u<<2)|(1u<<3); c.vm_cr_sticky=1;
      CHECK(stock_smp_redirect_init(&o,&old)==StockSmpAdmitted && old==0xdu && c.vm_cr==0xfu && c.writes==1);
      CHECK(stock_smp_redirect_init(&o,&old)==StockSmpAdmitted && old==0xfu && c.vm_cr==0xfu);
      c=good(5); c.vm_cr=1u<<3; o=ops_for(&c);
      CHECK(stock_smp_redirect_init(&o,&old)==StockSmpRInitStuck && old==8 && c.vm_cr==8 && c.writes==1 && !c.illegal);
      CHECK(!strcmp(stock_smp_admit_name(StockSmpRInitStuck),"VM CR R_INIT STUCK")); }
    CHECK(!strcmp(stock_smp_admit_name((StockSmpAdmit)99),"UNKNOWN"));
    puts("stock SMP admission: SVM absent and SVMDIS refused by name, rest enabled with own host save area; 17 gates; OSXSAVE/OSPKE mirrors ignored, XSAVE and XCR0 components required; enable range/stuck; XSAVE area size; VM_CR.R_INIT set, kept bits, stuck; BSP HSAVE restore gate: PASS");
    return 0;
}
