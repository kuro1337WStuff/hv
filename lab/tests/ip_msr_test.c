/* Host-only: the MSR table, permission map and exit handler of the hypervisor
 * under the machine's own operating system (firmware/ip_msr.h), with the test
 * as the machine, and the fault-safe access (firmware/ip_msr_access.asm) with
 * the privileged instruction fault of user mode in place of the #GP. What is
 * expected is written here from the APM, not taken from the table. Every check
 * runs once on the real code and then on planted defects, which it must catch:
 * one row too many, one missing, the wrong half of the map, a reserved bit let
 * through, SVME visible.
 *
 * ml64 /nologo /c /Fobuild\ip_msr_access.obj firmware\ip_msr_access.asm
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_msr_test.c /link build\ip_msr_access.obj */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <windows.h>

static int fake_read(uint32_t msr, uint64_t *value);
static int fake_write(uint32_t msr, uint64_t value);
static void fake_cpuid(int r[4], uint32_t leaf);
static uint64_t fake_tsc;
#define IP_MSR_READ(msr,value) fake_read(msr,value)
#define IP_MSR_WRITE(msr,value) fake_write(msr,value)
#define IP_MSR_CPUID(regs,leaf) fake_cpuid(regs,(uint32_t)(leaf))
#define IP_MSR_TSC() fake_tsc
#include "../../firmware/ip_msr.h"

static int failures, quiet;
#define CHECK(x) do { if (!(x)) { ++failures; if (!quiet) fprintf(stderr,"line %d: %s\n",__LINE__,#x); } } while (0)

/* ---- the machine ---- */

enum { Registers=64 };
static struct { uint32_t msr; uint64_t value; } machine[Registers];
static unsigned registers;
static uint32_t faulting;       /**< this MSR faults, read and write */
static unsigned reads, writes;
static uint32_t read_last, written;

static uint64_t *held(uint32_t msr)
{
    for (unsigned i=0;i<registers;++i) if (machine[i].msr==msr) return &machine[i].value;
    machine[registers].msr=msr; machine[registers].value=0;
    return &machine[registers++].value;
}
static int fake_read(uint32_t msr, uint64_t *value)
{
    ++reads; read_last=msr;
    if (msr==faulting) return 1;
    *value=*held(msr);
    return 0;
}
static int fake_write(uint32_t msr, uint64_t value)
{
    if (msr==faulting) return 1;
    ++writes; written=msr;
    *held(msr)=value;
    return 0;
}

/** CPUID words, by leaf and register. */
static struct { uint32_t leaf, reg[4]; } leaves[]={
    {0,{0}},{7,{0}},{0x80000000u,{0}},{0x80000001u,{0}},{0x80000008u,{0}},{0x8000000au,{0}},{0x80000021u,{0}}
};
static void fake_cpuid(int r[4], uint32_t leaf)
{
    memset(r,0,4*sizeof r[0]);
    for (unsigned i=0;i<sizeof leaves/sizeof leaves[0];++i)
        if (leaves[i].leaf==leaf) memcpy(r,leaves[i].reg,sizeof leaves[i].reg);
}
static uint32_t *cpuid_word(uint32_t leaf, unsigned reg)
{
    for (unsigned i=0;;++i) if (leaves[i].leaf==leaf) return &leaves[i].reg[reg];
}
enum { EAX, EBX, ECX, EDX };

/** The CPUID flag of each EFER bit a write may set (APM vol. 2 p. 519). */
static const struct { uint32_t leaf; unsigned reg, flag, efer; } features[]={
    {0x80000001u,EDX,11,0},  /* SysCallSysRet: SCE */
    {0x80000001u,EDX,29,8},  /* LM: LME, and LMSLE unless 8000_0008 EBX[20] */
    {0x80000001u,EDX,20,11}, /* NX */
    {0x80000001u,EDX,25,14}, /* FFXSR */
    {0x80000001u,ECX,17,15}, /* TCE */
    {0x80000008u,EBX,8,17},  /* MCOMMIT */
    {0x80000008u,EBX,13,18}, /* INT_WBINVD */
    {0x80000021u,EAX,7,20},  /* UpperAddressIgnore */
    {0x80000021u,EAX,8,21},  /* AutomaticIBRS */
    {0x8000000au,ECX,5,24},  /* EnhancedTlbi */
};
enum { Features=sizeof features/sizeof features[0], PhysBits=40 };
#define EVERY_EFER (1ull<<0|1ull<<8|1ull<<11|1ull<<13|1ull<<14|1ull<<15|1ull<<17|1ull<<18|1ull<<20|1ull<<21|1ull<<24)

static void machine_reset(int svm_lock, int ratio, int adjust)
{
    registers=reads=writes=0; faulting=0xffffffffu; fake_tsc=1000;
    for (unsigned i=0;i<sizeof leaves/sizeof leaves[0];++i) memset(leaves[i].reg,0,sizeof leaves[i].reg);
    *cpuid_word(0,EAX)=7;
    *cpuid_word(0x80000000u,EAX)=0x80000021u;
    for (unsigned i=0;i<Features;++i) *cpuid_word(features[i].leaf,features[i].reg)|=1u<<features[i].flag;
    *cpuid_word(0x80000008u,EAX)=48u<<8|PhysBits;
    *cpuid_word(0x8000000au,EDX)=(svm_lock?1u<<2:0)|(ratio?1u<<4:0);
    *cpuid_word(7,EBX)=adjust?1u<<1:0;
}

/* ---- the permission map ---- */

/** What exits, from the list of this hypervisor: 1 reads, 2 writes. */
static const struct { uint32_t first,last; unsigned exits; } expected[]={
    {0x10,0x10,3}, {0x1b,0x1b,2}, {0x3b,0x3b,3}, {0x200,0x20f,2}, {0x250,0x250,2},
    {0x258,0x259,2}, {0x268,0x26f,2}, {0x2ff,0x2ff,2}, {0x830,0x830,2},
    {0xc0000080u,0xc0000080u,3}, {0xc0000104u,0xc0000104u,3},
    {0xc0010010u,0xc0010010u,2}, {0xc0010016u,0xc001001au,2}, {0xc001001du,0xc001001du,2},
    {0xc0010020u,0xc0010020u,2}, {0xc0010114u,0xc0010114u,3}, {0xc0010117u,0xc0010118u,3}
};

/** Both bits of every MSR of the three ranges of Table 15-8 (p. 1002). */
static void check_map(const uint8_t *map)
{
    static const struct { uint32_t base; unsigned byte; } ranges[3]={{0,0},{0xc0000000u,0x800},{0xc0010000u,0x1000}};
    for (unsigned r=0;r<3;++r) {
        unsigned wrong=0;
        for (uint32_t i=0;i<0x2000;++i) {
            const uint32_t msr=ranges[r].base+i;
            unsigned want=0;
            for (unsigned k=0;k<sizeof expected/sizeof expected[0];++k)
                if (msr>=expected[k].first && msr<=expected[k].last) want=expected[k].exits;
            const unsigned got=(map[ranges[r].byte+i/4]>>(i%4*2))&3u;
            wrong+=got!=want;
        }
        CHECK(!wrong);
    }
}

/* ---- the exits ---- */

typedef IpMsrResult (*Exit)(const IpMsrCpu*, IpMsrGuest*, uint8_t*, uint32_t, int, uint64_t*);
static Exit subject;
static IpMsrCpu cpu;
static IpMsrGuest guest;
static uint8_t vmcb[4096], before[4096];
static uint64_t value;

enum { EFER=0x4d0, CR0=0x558, TSC_OFFSET=0x50 };
#define VMCB(offset) (*(uint64_t*)(vmcb+(offset)))
#define PG (1ull<<31)

static void start(int svm_lock, int ratio, int adjust)
{
    machine_reset(svm_lock,ratio,adjust);
    ip_msr_cpu_read(&cpu);
    ip_msr_guest_init(&cpu,&guest);
    memset(vmcb,0x5a,sizeof vmcb);
    VMCB(EFER)=0x1d01; /* SVME, NXE, LMA, LME, SCE */
    VMCB(CR0)=0x80050033;
    VMCB(TSC_OFFSET)=0;
    reads=writes=0;
}

/** One exit; the VMCB may differ from before only in the field at `changes`
 * (~0: in none), and only when the result says so. */
static IpMsrResult run(uint32_t msr, int write, uint64_t in, unsigned changes)
{
    memcpy(before,vmcb,sizeof vmcb);
    value=write ? in : 0xfeedfacefeedfaceull;
    const IpMsrResult result=subject(&cpu,&guest,vmcb,msr,write,&value);
    if (changes!=~0u && result!=IpMsrGp) memcpy(before+changes,vmcb+changes,8);
    CHECK(!memcmp(before,vmcb,sizeof vmcb));
    return result;
}
static IpMsrResult rd(uint32_t msr) { return run(msr,0,0,~0u); }
static IpMsrResult wr(uint32_t msr, uint64_t in) { return run(msr,1,in,~0u); }
/** #GP(0): the VMCB, the machine and the guest's copies stay. */
static void refused(uint32_t msr, uint64_t in)
{
    const IpMsrGuest kept=guest;
    const unsigned count=writes;
    CHECK(wr(msr,in)==IpMsrGp);
    CHECK(writes==count && !memcmp(&kept,&guest,sizeof guest) && value==in);
}

static void check_efer(void)
{
    start(0,0,0);
    CHECK(rd(0xc0000080u)==IpMsrNext && value==0x0d01); /* SVME does not show */
    refused(0xc0000080u,0x1d01);                        /* and cannot be set */
    CHECK(!reads);
    for (unsigned bit=0;bit<64;++bit) {
        const uint64_t flag=1ull<<bit;
        if (flag&(EVERY_EFER|0xfe|1ull<<10)) continue; /* SVME and every reserved MBZ bit */
        refused(0xc0000080u,0x0d01|flag);
    }
    for (unsigned bit=0;bit<64;++bit) {
        const uint64_t flag=1ull<<bit;
        if (!(flag&EVERY_EFER) || bit==8) continue;
        start(0,0,0);
        CHECK(run(0xc0000080u,1,0x0d01^flag,EFER)==IpMsrEferSet && VMCB(EFER)==((0x0d01^flag)|0x1000));
    }
    start(0,0,0);
    CHECK(run(0xc0000080u,1,0x0dff,EFER)==IpMsrEferSet && VMCB(EFER)==0x1d01); /* 7:1 read as zero */
    refused(0xc0000080u,0x0901);                        /* LMA is the processor's */
    refused(0xc0000080u,0x0c01);                        /* LME with paging on */
    VMCB(CR0)&=~PG; VMCB(EFER)=0x1001;
    refused(0xc0000080u,0x0401);                        /* LMA again */
    CHECK(run(0xc0000080u,1,0x0101,EFER)==IpMsrEferSet && VMCB(EFER)==0x1101); /* LME before paging */
    CHECK(!writes);
}

static void check_features(void)
{
    /* Each flag alone allows its own bit, and LM allows LME and LMSLE. */
    for (unsigned i=0;i<Features;++i) {
        machine_reset(0,0,0);
        for (unsigned k=0;k<Features;++k) if (k!=i) *cpuid_word(features[k].leaf,features[k].reg)&=~(1u<<features[k].flag);
        ip_msr_cpu_read(&cpu);
        CHECK(cpu.efer==((1ull<<features[i].efer)|(features[i].efer==8 ? 1ull<<13 : 0)));
    }
    machine_reset(0,0,0);
    ip_msr_cpu_read(&cpu);
    CHECK(cpu.efer==EVERY_EFER && cpu.phys_limit==1ull<<PhysBits && !cpu.svm_lock && !cpu.tsc_ratio && !cpu.tsc_adjust);
    *cpuid_word(0x80000008u,EBX)|=1u<<20;
    ip_msr_cpu_read(&cpu);
    CHECK(cpu.efer==(EVERY_EFER&~(1ull<<13)));
    /* A leaf above the highest one is not believed. */
    machine_reset(1,1,1);
    *cpuid_word(0,EAX)=1; *cpuid_word(0x80000000u,EAX)=0x80000008u;
    ip_msr_cpu_read(&cpu);
    CHECK(!cpu.tsc_adjust && !cpu.svm_lock && !cpu.tsc_ratio && !(cpu.efer&(1ull<<20|1ull<<24)));
}

static void check_svm(void)
{
    /* VM_CR: SVMDIS and LOCK whatever the firmware left, writes of them ignored. */
    start(0,0,0);
    CHECK(rd(0xc0010114u)==IpMsrNext && value==0x18);
    CHECK(wr(0xc0010114u,0)==IpMsrNext && rd(0xc0010114u)==IpMsrNext && value==0x18);
    CHECK(wr(0xc0010114u,7)==IpMsrNext && rd(0xc0010114u)==IpMsrNext && value==0x1f);
    for (unsigned bit=5;bit<64;++bit) refused(0xc0010114u,1ull<<bit);
    CHECK(!writes);
    machine_reset(0,0,0); *held(0xc0010114u)=0x2; *held(0xc0010117u)=0x7000;
    ip_msr_cpu_read(&cpu); ip_msr_guest_init(&cpu,&guest);
    CHECK(rd(0xc0010114u)==IpMsrNext && value==0x1a);   /* R_INIT of the firmware */
    CHECK(rd(0xc0010117u)==IpMsrNext && value==0x7000);
    /* VM_HSAVE_PA: its own copy, with the processor's two checks. */
    start(0,0,0);
    CHECK(wr(0xc0010117u,0x3000)==IpMsrNext && rd(0xc0010117u)==IpMsrNext && value==0x3000);
    CHECK(wr(0xc0010117u,(1ull<<PhysBits)-0x1000)==IpMsrNext);
    refused(0xc0010117u,1ull<<PhysBits);
    refused(0xc0010117u,0x3001);
    refused(0xc0010117u,0x3800);
    CHECK(!writes);
    /* SVM_KEY: only with SVM-Lock; reads zero, a write does nothing. */
    start(0,0,0);
    CHECK(rd(0xc0010118u)==IpMsrGp); refused(0xc0010118u,0x1234);
    start(1,0,0);
    CHECK(rd(0xc0010118u)==IpMsrNext && !value);
    CHECK(wr(0xc0010118u,0x1234)==IpMsrNext && rd(0xc0010114u)==IpMsrNext && value==0x18);
    CHECK(!writes);
    /* TSC ratio: only where CPUID has it; the guest's own, 1.0 at first. */
    start(0,0,0);
    CHECK(rd(0xc0000104u)==IpMsrGp); refused(0xc0000104u,1ull<<32);
    CHECK(!reads);
    machine_reset(0,1,0); *held(0xc0000104u)=1ull<<32;
    ip_msr_cpu_read(&cpu); ip_msr_guest_init(&cpu,&guest);
    writes=0;
    CHECK(rd(0xc0000104u)==IpMsrNext && value==1ull<<32);
    CHECK(wr(0xc0000104u,0xffffffffffull)==IpMsrNext && rd(0xc0000104u)==IpMsrNext && value==0xffffffffffull);
    for (unsigned bit=40;bit<64;++bit) refused(0xc0000104u,1ull<<bit);
    CHECK(!writes);
}

static void check_tsc(void)
{
    start(0,0,0);
    CHECK(rd(0x10)==IpMsrNext && value==1000);
    CHECK(run(0x10,1,5000,TSC_OFFSET)==IpMsrTscSet && VMCB(TSC_OFFSET)==4000);
    fake_tsc=1100;
    CHECK(rd(0x10)==IpMsrNext && value==5100);
    CHECK(run(0x10,1,7,TSC_OFFSET)==IpMsrTscSet && rd(0x10)==IpMsrNext && value==7); /* backwards */
    CHECK(!writes && !reads);
    /* Without TSC_ADJUST the register does not exist. */
    CHECK(rd(0x3b)==IpMsrGp); refused(0x3b,5);
    CHECK(!reads);
    machine_reset(0,0,1); *held(0x3b)=70;
    ip_msr_cpu_read(&cpu); ip_msr_guest_init(&cpu,&guest);
    VMCB(TSC_OFFSET)=0; reads=writes=0;
    CHECK(rd(0x3b)==IpMsrNext && value==70);
    CHECK(run(0x3b,1,170,TSC_OFFSET)==IpMsrTscSet && VMCB(TSC_OFFSET)==100);
    CHECK(rd(0x10)==IpMsrNext && value==1100 && rd(0x3b)==IpMsrNext && value==170);
    CHECK(run(0x10,1,6100,TSC_OFFSET)==IpMsrTscSet && rd(0x3b)==IpMsrNext && value==5170);
    CHECK(run(0x3b,1,70,TSC_OFFSET)==IpMsrTscSet && rd(0x10)==IpMsrNext && value==1000);
    CHECK(!writes && !reads);
}

static void check_carried_out(void)
{
    static const uint32_t types[]={0x200,0x201,0x20f,0x250,0x258,0x259,0x268,0x26f,0x2ff,
        0xc0010010u,0xc0010016u,0xc0010017u,0xc0010018u,0xc0010019u,0xc001001au,0xc001001du};
    for (unsigned i=0;i<sizeof types/sizeof types[0];++i) {
        start(0,0,0);
        CHECK(wr(types[i],0x806)==IpMsrMtrr && writes==1 && written==types[i] && *held(types[i])==0x806);
        faulting=types[i];
        refused(types[i],0x807);
        CHECK(*held(types[i])==0x806);
    }
    start(0,0,0);
    CHECK(wr(0x1b,0xfee00d00u)==IpMsrApicBase && writes==1 && written==0x1b && *held(0x1b)==0xfee00d00u);
    faulting=0x1b;
    refused(0x1b,0xfee00100u);
    start(0,0,0);
    CHECK(wr(0xc0010020u,0xffff800000001000ull)==IpMsrMicrocode && value==0xffff800000001000ull && !writes);

    /* x2APIC ICR: #GP outside x2APIC mode and on a reserved bit (p. 1155). */
    static const uint64_t modes[]={0,0xfee00800u,0xfee00400u};
    for (unsigned i=0;i<3;++i) {
        start(0,0,0); *held(0x1b)=modes[i];
        refused(0x830,0x4500);
    }
    start(0,0,0); *held(0x1b)=0xfee00d00u;
    CHECK(wr(0x830,0xffffffff000ccfffull)==IpMsrIcr && value==0xffffffff000ccfffull && !writes);
    for (unsigned bit=0;bit<32;++bit)
        if (bit==12 || bit==13 || bit==16 || bit==17 || bit>=20) refused(0x830,(1ull<<bit)|0x4500);
    faulting=0x1b;
    refused(0x830,0x4500);
}

static void check_unlisted(void)
{
    static const uint32_t others[]={0x48,0x174,0x277,0xc0000100u,0xc0002001u,0x4b564d00u};
    for (unsigned i=0;i<sizeof others/sizeof others[0];++i) {
        start(0,0,0); *held(others[i])=0x1122334455667788ull;
        CHECK(rd(others[i])==IpMsrNext && value==0x1122334455667788ull && read_last==others[i]);
        CHECK(wr(others[i],0x99)==IpMsrNext && writes==1 && written==others[i] && *held(others[i])==0x99);
        CHECK(guest.unlisted==2);
        faulting=others[i];
        CHECK(rd(others[i])==IpMsrGp && value==0xfeedfacefeedfaceull);
        CHECK(wr(others[i],1)==IpMsrGp && writes==1 && guest.unlisted==4);
    }
}

/** A row that lists only the write says nothing about a read: it is carried
 * out, and no read ever writes. */
static void check_reads_never_write(void)
{
    static const uint32_t write_only[]={0x1b,0x200,0x2ff,0x830,0xc0010010u,0xc0010020u};
    for (unsigned i=0;i<sizeof write_only/sizeof write_only[0];++i) {
        start(0,0,0); *held(write_only[i])=0xc06;
        CHECK(rd(write_only[i])==IpMsrNext && value==0xc06 && !writes && *held(write_only[i])==0xc06);
    }
}

static void check_exits(Exit exit)
{
    subject=exit;
    check_efer();
    check_svm();
    check_tsc();
    check_carried_out();
    check_unlisted();
    check_reads_never_write();
}

/* ---- planted defects ---- */

static uint32_t through_msr;
static uint64_t through_bit;
/** A reserved bit of `through_msr` is let through: it does not reach the check. */
static IpMsrResult lets_through(const IpMsrCpu *c, IpMsrGuest *g, uint8_t *v, uint32_t msr, int write, uint64_t *x)
{
    if (write && msr==through_msr) *x&=~through_bit;
    return ip_msr_exit(c,g,v,msr,write,x);
}
/** EFER reads with the VMCB's SVME. */
static IpMsrResult shows_svme(const IpMsrCpu *c, IpMsrGuest *g, uint8_t *v, uint32_t msr, int write, uint64_t *x)
{
    const IpMsrResult result=ip_msr_exit(c,g,v,msr,write,x);
    if (!write && msr==0xc0000080u) *x|=1u<<12;
    return result;
}

static int caught(const char *name)
{
    const int found=failures!=0;
    if (!found) fprintf(stderr,"planted defect not caught: %s\n",name);
    failures=0;
    return found;
}

static int planted(void)
{
    static uint8_t map[StockMsrpmBytes];
    IpMsrRow rows[IpMsrRowCount+1];
    int ok=1;
    quiet=1;

    memcpy(rows,ip_msr_rows,sizeof ip_msr_rows);
    rows[IpMsrRowCount]=(IpMsrRow){0x174,0x174,IpMsrW,IpMsrMtrrWrite};
    ip_msrpm_build(map,rows,IpMsrRowCount+1);
    check_map(map); ok&=caught("one row too many");

    for (unsigned gone=0;gone<IpMsrRowCount;++gone) {
        unsigned n=0;
        for (unsigned i=0;i<IpMsrRowCount;++i) if (i!=gone) rows[n++]=ip_msr_rows[i];
        ip_msrpm_build(map,rows,n);
        check_map(map); ok&=caught("one row missing");
    }

    /* Read and write halves of each row that has only one. */
    for (unsigned r=0;r<IpMsrRowCount;++r) {
        if (ip_msr_rows[r].exits==IpMsrRW) continue;
        memcpy(rows,ip_msr_rows,sizeof ip_msr_rows);
        rows[r].exits^=IpMsrRW;
        ip_msrpm_build(map,rows,IpMsrRowCount);
        check_map(map); ok&=caught("read bit for write bit");
    }
    /* The C000 and C001 ranges exchanged. */
    static uint8_t half[0x800];
    ip_msrpm_build(map,ip_msr_rows,IpMsrRowCount);
    memcpy(half,map+0x800,0x800);
    memcpy(map+0x800,map+0x1000,0x800);
    memcpy(map+0x1000,half,0x800);
    check_map(map); ok&=caught("wrong half of the map");

    static const struct { uint32_t msr; uint64_t bit; const char *name; } reserved[]={
        {0xc0000080u,1u<<9,"EFER bit 9"}, {0xc0010114u,1u<<5,"VM_CR bit 5"},
        {0xc0010117u,1u<<11,"VM_HSAVE_PA bit 11"}, {0xc0000104u,1ull<<40,"TSC ratio bit 40"},
        {0x830,1u<<12,"ICR bit 12"}
    };
    for (unsigned i=0;i<sizeof reserved/sizeof reserved[0];++i) {
        through_msr=reserved[i].msr; through_bit=reserved[i].bit;
        check_exits(lets_through); ok&=caught(reserved[i].name);
    }
    check_exits(shows_svme); ok&=caught("SVME visible");
    quiet=0;
    return ok;
}

/* ---- the access that survives a fault ---- */

static struct { int emulate; unsigned faults, emulated; uint32_t msr; uint64_t value; } hw;
/** RDMSR and WRMSR fault in user mode. Either the gate of ip_msr_access.asm
 * takes the fault, or the test carries the instruction out. */
static LONG CALLBACK on_fault(EXCEPTION_POINTERS *e)
{
    if (e->ExceptionRecord->ExceptionCode!=EXCEPTION_PRIV_INSTRUCTION) return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT *c=e->ContextRecord;
    const uint8_t *at=(const uint8_t*)c->Rip;
    if (at[0]!=0x0f || (at[1]!=0x32 && at[1]!=0x30)) return EXCEPTION_CONTINUE_SEARCH;
    ++hw.faults;
    hw.msr=(uint32_t)c->Rcx;
    if (!hw.emulate) {
        uint64_t rip=c->Rip;
        if (!ip_msr_fault_rip(&rip)) return EXCEPTION_CONTINUE_SEARCH;
        c->Rip=rip;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    ++hw.emulated;
    if (at[1]==0x32) { c->Rax=(uint32_t)hw.value; c->Rdx=hw.value>>32; }
    else hw.value=(uint64_t)(uint32_t)c->Rdx<<32|(uint32_t)c->Rax;
    c->Rip+=2;
    return EXCEPTION_CONTINUE_EXECUTION;
}

static void check_access(void)
{
    void *handler=AddVectoredExceptionHandler(1,on_fault);
    uint64_t out=0x5151515151515151ull;
    hw.emulate=0;
    CHECK(ip_msr_read(0xc0000080u,&out)==1 && out==0x5151515151515151ull && hw.msr==0xc0000080u);
    CHECK(ip_msr_write(0x277,0x0007040600070406ull)==1 && hw.msr==0x277 && hw.faults==2);
    hw.emulate=1; hw.value=0x8877665544332211ull;
    CHECK(ip_msr_read(0x1b,&out)==0 && out==0x8877665544332211ull && hw.msr==0x1b);
    CHECK(ip_msr_write(0x10,0xfedcba9876543210ull)==0 && hw.value==0xfedcba9876543210ull && hw.msr==0x10);
    CHECK(hw.faults==4 && hw.emulated==2);
    uint64_t rip=(uint64_t)(uintptr_t)&check_access;
    CHECK(!ip_msr_fault_rip(&rip) && rip==(uint64_t)(uintptr_t)&check_access);
    RemoveVectoredExceptionHandler(handler);
}

int main(void)
{
    static uint8_t map[StockMsrpmBytes];
    memset(map,0xa5,sizeof map);
    ip_msrpm_build(map,ip_msr_rows,IpMsrRowCount);
    check_map(map);
    check_features();
    check_exits(ip_msr_exit);
    check_access();
    if (failures) return 1;
    if (!planted()) return 1;
    printf("ip msr: PASS (map from the table; SVM off; guest's TSC; unlisted carried out; planted defects caught)\n");
    return 0;
}
