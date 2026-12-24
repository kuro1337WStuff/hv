/* Host test of firmware/ip_admit.h: a machine made here answers CPUID and RDMSR. Bits
 * and offsets are written from APM vol. 3 (24594 Rev. 3.39), physical pp. 1975-1976,
 * 1985-1988 and 2001, and vol. 2 (24593 Rev. 3.46), pp. 1070-1071, 1116 and 1244-1250.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_admit_test.c */
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_admit.h"

#define CHECK(e) do { if (!(e)) { printf("line %d: failed: %s\n",__LINE__,#e); return 1; } } while (0)

typedef struct {
    uint32_t vendor_c, extended, x1_c, x1_d, x8_b, xa_b, xa_c, xa_d, x21_a;
    uint64_t vm_cr, spec;
    unsigned vm_cr_reads, spec_reads, other;    /* `other`: anything a machine might not have */
} Machine;

static void cpuid(void *ctx, uint32_t leaf, uint32_t subleaf, uint32_t out[4])
{
    Machine *m=ctx;
    (void)subleaf;
    out[0]=out[1]=out[2]=out[3]=0;
    if (leaf>0x80000000u && leaf>m->extended) { ++m->other; return; }
    switch (leaf) {
    case 0: out[0]=0x10; out[1]=0x68747541; out[2]=m->vendor_c; out[3]=0x69746e65; break;
    case 0x80000000u: out[0]=m->extended; break;
    case 0x80000001u: out[2]=m->x1_c; out[3]=m->x1_d; break;
    case 0x80000008u: out[1]=m->x8_b; break;
    case 0x8000000au: out[1]=m->xa_b; out[2]=m->xa_c; out[3]=m->xa_d; break;
    case 0x80000021u: out[0]=m->x21_a; break;
    default: ++m->other;
    }
}
static uint64_t rdmsr(void *ctx, uint32_t msr)
{
    Machine *m=ctx;
    if (msr==0xc0010114u) { ++m->vm_cr_reads; return m->vm_cr; }
    if (msr==0x48) { ++m->spec_reads; return m->spec; }
    ++m->other;
    return 0;
}
static void wrmsr(void *ctx, uint32_t msr, uint64_t value) { (void)msr; (void)value; ++((Machine*)ctx)->other; }

/* SVM and NX, nested paging and next RIP, two ASIDs; nothing else. */
static Machine plain(void)
{
    Machine m={0};
    m.vendor_c=0x444d4163; m.extended=0x8000000a; m.x1_c=1u<<2; m.x1_d=1u<<20; m.xa_b=2; m.xa_d=1u<<0|1u<<3;
    return m;
}
static const char *admit(Machine *m, IpAdmit *a)
{
    const StockSmpCpuOps ops={cpuid,rdmsr,wrmsr,m};
    return ip_admit(&ops,a);
}
static int refused(Machine m, const char *name, unsigned vm_cr_reads)
{
    IpAdmit a, before;
    memset(&a,0x5a,sizeof a); before=a;
    const char *got=admit(&m,&a);
    return got && !strcmp(got,name) && !memcmp(&a,&before,sizeof a) && m.vm_cr_reads==vm_cr_reads && !m.other;
}

static int check_refusals(void)
{
    Machine m;
    m=plain(); m.vendor_c^=1;          CHECK(refused(m,"ADMIT NOT AMD",0));
    m=plain(); m.extended=0x80000009;  CHECK(refused(m,"ADMIT NO SVM",0));
    m=plain(); m.x1_c=0;               CHECK(refused(m,"ADMIT NO SVM",0));   /* VM_CR might not exist */
    m=plain(); m.x1_d=0;               CHECK(refused(m,"ADMIT NO NX",0));
    m=plain(); m.vm_cr=1u<<4;          CHECK(refused(m,"ADMIT SVM DISABLED",1));
    m=plain(); m.xa_d=1u<<3;           CHECK(refused(m,"ADMIT NO NESTED PAGING",1));
    m=plain(); m.xa_d=1u<<0;           CHECK(refused(m,"ADMIT NO NEXT RIP",1));
    m=plain(); m.xa_b=1;               CHECK(refused(m,"ADMIT NO ASID",1));
    /* The two feature words of family 1Ah model 44h stepping 0, read with no hypervisor
     * beneath, EDX[11] among them: it passes. One more unknown bit does not. */
    IpAdmit real;
    m=plain(); m.xa_c=0; m.xa_d=0xfebfbdffu; CHECK(!admit(&m,&real) && real.svm_edx==0xfebfbdffu);
    m=plain(); m.xa_c=0; m.xa_d=0xfebfbfffu; CHECK(refused(m,"ADMIT UNKNOWN SVM FEATURE",1));
    /* Every reserved bit of the two feature words, one at a time; every named one passes. */
    for (unsigned bit=0;bit<32;++bit) {
        const int reserved_d=bit==9 || bit==14 || bit==22;
        IpAdmit a;
        m=plain(); m.xa_d|=1u<<bit;
        if (reserved_d) CHECK(refused(m,"ADMIT UNKNOWN SVM FEATURE",1)); else CHECK(!admit(&m,&a));
        m=plain(); m.xa_c=1u<<bit;
        if (bit>6) CHECK(refused(m,"ADMIT UNKNOWN SVM FEATURE",1)); else CHECK(!admit(&m,&a));
    }
    return 0;
}

static int check_findings(void)
{
    IpAdmit a;
    Machine m=plain();
    m.vm_cr=1u<<1|1u<<3;                        /* R_INIT and LOCK do not refuse */
    CHECK(!admit(&m,&a) && !a.guest_spec_ctrl && !a.invlpgb && !a.larger_rap && !a.unlocked && !a.spec_ctrl);
    CHECK(!m.spec_reads && !m.other);           /* MSR 48h may not exist */
    m=plain(); m.xa_d|=1u<<20; m.spec=0x85;
    CHECK(!admit(&m,&a) && a.guest_spec_ctrl && a.spec_ctrl==0x85 && m.spec_reads==1);
    m=plain(); m.x8_b=1u<<3;            CHECK(!admit(&m,&a) && !a.invlpgb);
    m=plain(); m.xa_d|=1u<<24;          CHECK(!admit(&m,&a) && !a.invlpgb);
    m.x8_b=1u<<3;                       CHECK(!admit(&m,&a) && a.invlpgb==1);
    m=plain(); m.x21_a=1u<<24;          CHECK(!admit(&m,&a) && !a.larger_rap && !m.other); /* no such leaf */
    m.extended=0x80000021;              CHECK(!admit(&m,&a) && a.larger_rap==1);
    m=plain(); m.x1_c|=1u<<12;          CHECK(!admit(&m,&a) && a.unlocked==1);
    m=plain(); m.xa_d|=1u<<2;           CHECK(!admit(&m,&a) && a.unlocked==1);
    /* Several processors: the APIC off, in xAPIC and in x2APIC mode, without and with EDX[7]. */
    m=plain();                          CHECK(!admit(&m,&a));
    const char *why=ip_admit_several(&a,0xfee00100);
    CHECK(why && !strcmp(why,"ADMIT APIC OFF"));
    why=ip_admit_several(&a,0xfee00900);
    CHECK(why && !strcmp(why,"ADMIT NO DECODE ASSISTS"));
    CHECK(!ip_admit_several(&a,0xfee00d00));
    m=plain(); m.xa_d|=1u<<7;           CHECK(!admit(&m,&a) && !ip_admit_several(&a,0xfee00900));
    return 0;
}

static __declspec(align(4096)) uint8_t vmcb[4096], want[4096];
static int check_vmcb(void)
{
    for (unsigned set=0;set<8;++set) {
        IpAdmit a={0};
        a.invlpgb=set&1; a.larger_rap=set>>1&1; a.guest_spec_ctrl=set>>2&1;
        a.spec_ctrl=UINT64_C(0x1122334455667785);
        memset(vmcb,0,sizeof vmcb);
        ip_state_controls(vmcb,0x1000,0x2000,0x3000,0,0);
        memcpy(want,vmcb,sizeof want);
        if (set&1) want[0x90]=0x81;             /* nested paging stays */
        if (set&2) want[0x5d]=0x01;             /* the ASID and the first flush stay */
        if (set&4) memcpy(want+0x6e0,&a.spec_ctrl,8);
        ip_admit_vmcb(vmcb,&a);
        CHECK(!memcmp(vmcb,want,sizeof vmcb));
    }
    return 0;
}

int main(void)
{
    if (check_refusals() || check_findings() || check_vmcb()) return 1;
    puts("ip_admit: refusals, findings and the VMCB fields passed");
    return 0;
}
