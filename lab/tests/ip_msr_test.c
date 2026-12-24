/* Host-only: the MSR table, permission map and exit handler of the hypervisor
 * under the machine's own operating system (firmware/ip_msr.h), with the test
 * as the machine, and the fault-safe access (firmware/ip_msr_access.asm) with
 * the privileged instruction fault of user mode in place of the #GP: the handler
 * pushes the frame the processor would push and runs ip_msr_gp_gate. What is
 * expected is written here from the manuals' pages, not taken from the table.
 * Every check runs once on the real code and then on planted defects, which it
 * must catch:
 * one row too many, one missing, the wrong half of the map, a reserved bit let
 * through, SVME visible.
 *
 * ml64 /nologo /c /Fobuild\ip_msr_access.obj firmware\ip_msr_access.asm
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_msr_test.c /link build\ip_msr_access.obj */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <windows.h>
#include <intrin.h>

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
#define CHECK(x) do { if (!(x)) { ++failures; if (!quiet) fprintf(stderr,"line %d: failed: %s\n",__LINE__,#x); } } while (0)

/* ---- the machine ---- */

enum { Registers=256 };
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

/** The CPUID flag of each EFER bit a write may set (APM vol. 2 pp. 520-521 and
 * the functions of vol. 3 Appendix E that ip_msr_cpu_read() names). */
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
    *held(0xfe)=0x520; /* MTRRcap: 32 pairs, fixed ranges, write-combining (p. 689) */
}

/* ---- the permission map ---- */

/** What has to exit, 1 reads and 2 writes, register by register, each with the
 * page that gives its number ("PPR": 57896 Rev. 3.00, Family 1Ah Model 44h B0 only).
 * Written from those pages and from what the hypervisor owes its guest, never from
 * ip_msr_rows. */
static const struct { uint32_t msr; unsigned exits; } expected[]={
    {0x00000010u,3},                                     /* TSC, p. 1218 */
    {0x0000001bu,2},                                     /* APIC_BASE, p. 1218 */
    {0x0000003bu,3},                                     /* TSC_ADJUST, PPR p. 121 */
    /* The MTRRs are read too, for values held back. */
    {0x200,3},{0x201,3},{0x202,3},{0x203,3},{0x204,3},{0x205,3},{0x206,3},{0x207,3},
    {0x208,3},{0x209,3},{0x20a,3},{0x20b,3},{0x20c,3},{0x20d,3},{0x20e,3},{0x20f,3}, /* variable MTRRs, p. 1219 */
    /* MTRRcap may report more (p. 689): up to the 32 pairs the map records. */
    {0x210,3},{0x211,3},{0x212,3},{0x213,3},{0x214,3},{0x215,3},{0x216,3},{0x217,3},
    {0x218,3},{0x219,3},{0x21a,3},{0x21b,3},{0x21c,3},{0x21d,3},{0x21e,3},{0x21f,3},
    {0x220,3},{0x221,3},{0x222,3},{0x223,3},{0x224,3},{0x225,3},{0x226,3},{0x227,3},
    {0x228,3},{0x229,3},{0x22a,3},{0x22b,3},{0x22c,3},{0x22d,3},{0x22e,3},{0x22f,3},
    {0x230,3},{0x231,3},{0x232,3},{0x233,3},{0x234,3},{0x235,3},{0x236,3},{0x237,3},
    {0x238,3},{0x239,3},{0x23a,3},{0x23b,3},{0x23c,3},{0x23d,3},{0x23e,3},{0x23f,3},
    {0x250,3},{0x258,3},{0x259,3},                       /* fixed MTRRs 64K and 16K, p. 1220 */
    {0x268,3},{0x269,3},{0x26a,3},{0x26b,3},{0x26c,3},{0x26d,3},{0x26e,3},{0x26f,3}, /* fixed 4K */
    {0x2ff,3},                                           /* MTRRdefType, p. 1220; read for a value held back */
    {0x830,3},                                           /* x2APIC ICR, p. 1151 */
    {0xc0000080u,3},                                     /* EFER, p. 1221 */
    {0xc0000104u,3},                                     /* TSC ratio, p. 1222 */
    {0xc0010010u,2},                                     /* SYSCFG, p. 1224 */
    {0xc0010016u,2},{0xc0010017u,2},{0xc0010018u,2},{0xc0010019u,2}, /* IORRs, p. 1224 */
    {0xc001001au,2},{0xc001001du,2},                     /* TOP_MEM, TOP_MEM2, p. 1224 */
    {0xc0010112u,2},{0xc0010113u,2},                     /* SMM_ADDR, SMM_MASK, p. 1224 */
    {0xc0010020u,2},                                     /* microcode, PPR p. 206 */
    {0xc0010064u,2},                                     /* P0 definition, PPR p. 212 */
    {0xc0010114u,3},{0xc0010117u,3},{0xc0010118u,3},     /* VM_CR, VM_HSAVE_PA, SVM_KEY, p. 1224 */
    {0xc0010130u,3}                                      /* GHCB, p. 1225 */
};

/* What exits besides while a hidden breakpoint is held: writes of DebugCtl (p. 862), both ways of
 * DR1-DR3_ADDR_MASK and DR0_ADDR_MASK (p. 1227). */
static const struct { uint32_t msr; unsigned exits; } expected_debug[]={
    {0x1d9,2}, {0xc0011019u,3}, {0xc001101au,3}, {0xc001101bu,3}, {0xc0011027u,3}
};

/** Both bits of every MSR of the three ranges of Table 15-8 (p. 1002). */
static void check_map_of(const uint8_t *map, int debug)
{
    static const struct { uint32_t base; unsigned byte; } ranges[3]={{0,0},{0xc0000000u,0x800},{0xc0010000u,0x1000}};
    for (unsigned r=0;r<3;++r) {
        unsigned wrong=0;
        for (uint32_t i=0;i<0x2000;++i) {
            const uint32_t msr=ranges[r].base+i;
            unsigned want=0;
            for (unsigned k=0;k<sizeof expected/sizeof expected[0];++k)
                if (msr==expected[k].msr) want=expected[k].exits;
            for (unsigned k=0;debug && k<sizeof expected_debug/sizeof expected_debug[0];++k)
                if (msr==expected_debug[k].msr) want=expected_debug[k].exits;
            const unsigned got=(map[ranges[r].byte+i/4]>>(i%4*2))&3u;
            wrong+=got!=want;
        }
        CHECK(!wrong);
    }
}
static void check_map(const uint8_t *map) { check_map_of(map,0); }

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
    machine_reset(0,0,0); *held(0xc0010114u)=0x7; *held(0xc0010117u)=0x7000;
    ip_msr_cpu_read(&cpu); ip_msr_guest_init(&cpu,&guest);
    CHECK(rd(0xc0010114u)==IpMsrNext && value==0x1f);   /* DPD, R_INIT, DIS_A20M of the firmware */
    CHECK(rd(0xc0010117u)==IpMsrNext && value==0x7000);
    /* VM_HSAVE_PA: its own copy, with the processor's two checks. */
    start(0,0,0);
    CHECK(wr(0xc0010117u,0x3000)==IpMsrNext && rd(0xc0010117u)==IpMsrNext && value==0x3000);
    CHECK(wr(0xc0010117u,(1ull<<PhysBits)-0x1000)==IpMsrNext);
    refused(0xc0010117u,1ull<<PhysBits);
    refused(0xc0010117u,0x3001);
    refused(0xc0010117u,0x3800);
    CHECK(!writes);
    /* SVM_KEY with SVM-Lock: reads zero, a write does nothing. */
    start(1,0,0);
    CHECK(rd(0xc0010118u)==IpMsrNext && !value);
    CHECK(wr(0xc0010118u,0x1234)==IpMsrNext && rd(0xc0010114u)==IpMsrNext && value==0x18);
    CHECK(!writes);
    /* TSC ratio: the guest's own, 1.0 at first. */
    start(0,0,0);
    CHECK(guest.tsc_ratio==1ull<<32);
    machine_reset(0,1,0); *held(0xc0000104u)=3ull<<31; /* a firmware that left 1.5 */
    ip_msr_cpu_read(&cpu); ip_msr_guest_init(&cpu,&guest);
    writes=0;
    CHECK(rd(0xc0000104u)==IpMsrNext && value==3ull<<31);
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

/** A result that leaves the write to the caller: nothing written, value kept. */
static void left_to_caller(uint32_t msr, uint64_t in, IpMsrResult want)
{
    const unsigned count=writes;
    const uint64_t kept=*held(msr);
    CHECK(wr(msr,in)==want && writes==count && *held(msr)==kept && value==in);
}

/** Set each bit alone: those of `refuses` are #GP, the others are not. */
static void each_bit(uint32_t msr, uint64_t refuses, IpMsrResult want)
{
    for (unsigned bit=0;bit<64;++bit)
        if (refuses>>bit&1) refused(msr,1ull<<bit);
        else left_to_caller(msr,1ull<<bit,want);
}

static void check_memory_types(void)
{
    start(0,0,0);
    for (uint32_t msr=0x200;msr<0x240;msr+=2) {
        /* p. 686: base 63:52 and 11:8 and the type in 7:0; mask 63:52 and 10:0.
         * p. 682: types 0, 1, 4, 5, 6. */
        each_bit(msr,0xfff0000000000ffaull,IpMsrMtrr);
        each_bit(msr+1,0xfff00000000007ffull,IpMsrMtrr);
        for (unsigned type=0;type<256;++type)
            if (type<7 && type!=2 && type!=3) left_to_caller(msr,0x100000|type,IpMsrMtrr);
            else refused(msr,0x100000|type);
    }
    /* p. 682: eight types; bits 7:5 of each are reserved, 4:3 are RdMem and WrMem. */
    static const uint32_t fixed[]={0x250,0x258,0x259,0x268,0x269,0x26a,0x26b,0x26c,0x26d,0x26e,0x26f};
    for (unsigned i=0;i<sizeof fixed/sizeof fixed[0];++i) {
        each_bit(fixed[i],0xe2e2e2e2e2e2e2e2ull,IpMsrMtrr);
        left_to_caller(fixed[i],0x1e1d1c1918060504ull,IpMsrMtrr);
        refused(fixed[i],0x0700000000000000ull);
        refused(fixed[i],0x0000000300000000ull);
    }
    /* p. 688: E is bit 11, FE bit 10, the type 7:0. With E set the caller writes. */
    left_to_caller(0x2ff,0xc06,IpMsrMtrrOn);
    left_to_caller(0x2ff,0x800,IpMsrMtrrOn);
    refused(0x2ff,0xc07);
    for (unsigned bit=0;bit<64;++bit) {
        const uint64_t v=0x800|1ull<<bit;
        if ((~0xcffull|0x02|0xf8)>>bit&1 && bit!=11) refused(0x2ff,v);
        else left_to_caller(0x2ff,v,IpMsrMtrrOn);
    }
    each_bit(0xc0010010u,~0x07fc0000ull,IpMsrMtrr);                   /* p. 524 */
    /* pp. 699-701: the reserved bits of these are ignored. */
    static const uint32_t ignore[]={0xc0010016u,0xc0010017u,0xc0010018u,0xc0010019u,0xc001001au,0xc001001du};
    for (unsigned i=0;i<sizeof ignore/sizeof ignore[0];++i) each_bit(ignore[i],0,IpMsrMtrr);
    /* p. 797: the reserved bits of SMM_ADDR and SMM_MASK read as zero. */
    each_bit(0xc0010112u,0,IpMsrMtrr);
    each_bit(0xc0010113u,0,IpMsrMtrr);
    CHECK(!reads && !writes);
}

static void check_carried_out(void)
{
    check_memory_types();

    /* APIC_BASE (p. 1149): reserved bits and EXTD without AE are judged, the
     * write is the caller's. */
    start(0,0,0);
    for (unsigned bit=0;bit<64;++bit) {
        const uint64_t in=0xfee00800ull|1ull<<bit;
        if (bit<8 || bit==9 || bit>=52) refused(0x1b,in);
        else left_to_caller(0x1b,in,IpMsrApicBase);
    }
    refused(0x1b,0xfee00400u);
    left_to_caller(0x1b,0xfee00d00u,IpMsrApicBase);
    left_to_caller(0x1b,0,IpMsrApicBase);

    start(0,0,0);
    CHECK(wr(0xc0010020u,0xffff800000001000ull)==IpMsrMicrocode && value==0xffff800000001000ull && !writes);

    /* P0 definition: carried out and named. */
    CHECK(wr(0xc0010064u,0x8000000012345678ull)==IpMsrPState && writes==1 && written==0xc0010064u &&
          *held(0xc0010064u)==0x8000000012345678ull);
    faulting=0xc0010064u;
    refused(0xc0010064u,1);

    /* x2APIC ICR: outside x2APIC mode the machine answers, which is #GP (p. 1151);
     * inside, a reserved bit is #GP (p. 1155). */
    static const uint64_t modes[]={0,0xfee00800u,0xfee00400u};
    for (unsigned i=0;i<3;++i) {
        start(0,0,0); *held(0x1b)=modes[i]; faulting=0x830;
        CHECK(wr(0x830,0x4500)==IpMsrGp && !writes);
        CHECK(rd(0x830)==IpMsrGp && value==0xfeedfacefeedfaceull);
    }
    start(0,0,0); *held(0x1b)=0xfee00d00u;
    left_to_caller(0x830,0xffffffff000ccfffull,IpMsrIcr);
    for (unsigned bit=0;bit<32;++bit)
        if (bit==12 || bit==13 || bit==16 || bit==17 || bit>=20) refused(0x830,(1ull<<bit)|0x4500);
    /* A read is the guest's last message, not what the register holds. */
    *held(0x830)=0x4608; /* hv's STARTUP */
    CHECK(rd(0x830)==IpMsrNext && !value);
    guest.icr=0x300000000004500ull;
    CHECK(rd(0x830)==IpMsrNext && value==0x300000000004500ull && !writes);
}

/** A register that a row lists for a feature, on a processor without the feature:
 * the guest gets what the machine gives, be it zero, another value or a fault, and
 * nothing of the guest's copies or of the VMCB changes. */
static void check_not_offered(void)
{
    static const uint32_t msr[]={0x3b,0x830,0xc0000104u,0xc0010118u,0xc0010130u, /* and with 8 pairs, no fixed: */
                                 0x210,0x211,0x23f,0x250,0x258,0x26f};
    static const uint64_t answer[]={0,1ull<<32,0x1122334455667788ull};
    for (unsigned i=0;i<sizeof msr/sizeof msr[0];++i)
        for (unsigned k=0;k<sizeof answer/sizeof answer[0];++k) {
            machine_reset(0,0,0);
            *held(0xfe)=0x408; *held(0x1b)=0xfee00900u; *held(msr[i])=answer[k]; /* write-combining, no FIX */
            ip_msr_cpu_read(&cpu); ip_msr_guest_init(&cpu,&guest);
            const IpMsrGuest kept=guest;
            writes=0;
            CHECK(rd(msr[i])==IpMsrNext && value==answer[k] && read_last==msr[i] && !writes);
            CHECK(wr(msr[i],~0ull)==IpMsrNext && writes==1 && written==msr[i] && *held(msr[i])==~0ull);
            faulting=msr[i];
            CHECK(rd(msr[i])==IpMsrGp && value==0xfeedfacefeedfaceull);
            CHECK(wr(msr[i],1)==IpMsrGp && writes==1 && *held(msr[i])==~0ull);
            CHECK(guest.unlisted==kept.unlisted+4);
            guest.unlisted=kept.unlisted;
            CHECK(!memcmp(&kept,&guest,sizeof guest));
        }
    /* The last pair the processor has is still the caller's to write. */
    machine_reset(0,0,0); *held(0xfe)=0x408;
    ip_msr_cpu_read(&cpu); ip_msr_guest_init(&cpu,&guest);
    left_to_caller(0x20f,0x800,IpMsrMtrr);
}

/** What the guest's copies start with: the message in the register where the
 * processor is in x2APIC mode, and HWCR. */
static void check_start(void)
{
    machine_reset(0,0,0); *held(0x1b)=0xfee00d00u; *held(0x830)=0x200000000004500ull;
    ip_msr_cpu_read(&cpu); ip_msr_guest_init(&cpu,&guest);
    CHECK(rd(0x830)==IpMsrNext && value==0x200000000004500ull);
    CHECK(!strcmp(ip_msr_smm_open(&guest),"SMM REGISTERS OPEN"));
    machine_reset(0,0,0); *held(0x1b)=0xfee00900u; *held(0x830)=0x77; *held(0xc0010015u)=1u<<21|1;
    ip_msr_cpu_read(&cpu); ip_msr_guest_init(&cpu,&guest);
    CHECK(!guest.icr && guest.hwcr==(1u<<21|1) && !ip_msr_smm_open(&guest));
    /* Only bit 0 closes the SMM registers. */
    machine_reset(0,0,0); *held(0xc0010015u)=1u<<21;
    ip_msr_cpu_read(&cpu); ip_msr_guest_init(&cpu,&guest);
    CHECK(ip_msr_smm_open(&guest));
}

/** MTRRdefType with E clear (bit 11, p. 688): the guest reads what it wrote, the
 * processor keeps its value, reserved bits are #GP as ever, and the caller ends it. */
static void check_mtrr_off(void)
{
    static const uint64_t off[]={0,0x406,0x006,0x400};
    start(0,0,0); *held(0x2ff)=0xc06;
    CHECK(rd(0x2ff)==IpMsrNext && value==0xc06);
    for (unsigned i=0;i<sizeof off/sizeof off[0];++i) {
        left_to_caller(0x2ff,off[i],IpMsrMtrrOff);
        CHECK(rd(0x2ff)==IpMsrNext && value==off[i] && *held(0x2ff)==0xc06);
        for (unsigned bit=0;bit<64;++bit)
            if ((~0xcffull|0xf8)>>bit&1 && bit!=11) refused(0x2ff,off[i]|1ull<<bit);
        refused(0x2ff,0x402); refused(0x2ff,0x407); /* no type */
        CHECK(rd(0x2ff)==IpMsrNext && value==off[i]);
    }
    left_to_caller(0x2ff,0xc05,IpMsrMtrrOn);
    CHECK(rd(0x2ff)==IpMsrNext && value==0x400);      /* until the caller has written */
    guest.mtrr_off=0; *held(0x2ff)=0xc05;
    CHECK(rd(0x2ff)==IpMsrNext && value==0xc05);
    faulting=0x2ff;
    CHECK(rd(0x2ff)==IpMsrGp && value==0xfeedfacefeedfaceull);
}

enum { Ranges=64+11 };
/** The MSR of range i, and a value for it that no other range gets. The fixed ones keep
 * RdMem and WrMem (bits 4:3 of each type, p. 696) set, as the register has them here. */
static uint32_t range_msr(unsigned i)
{
    static const uint32_t fixed[]={0x250,0x258,0x259,0x268,0x269,0x26a,0x26b,0x26c,0x26d,0x26e,0x26f};
    return i<64 ? 0x200+i : fixed[i-64];
}
#define FIXED_WB 0x1e1e1e1e1e1e1e1eull
static uint64_t range_live(unsigned i) { return i>=64 ? FIXED_WB : i&1 ? 0xffc0000800ull : 0x40000006ull; }
static uint64_t range_mine(unsigned i)
{
    if (i<64) return (uint64_t)(i+1)<<20|(i&1 ? 0x800 : 4);
    const unsigned at=8*((i-64)%8);
    return (FIXED_WB&~(7ull<<at))|(i-64<8 ? 0ull : 4ull)<<at;
}

/** A range written while E is clear: the guest reads its own value, the register keeps the
 * old one, and the caller gets every held value when E is set. */
static void check_ranges_held(void)
{
    start(0,0,0); *held(0x2ff)=0xc06;
    for (unsigned i=0;i<Ranges;++i) *held(range_msr(i))=range_live(i);
    CHECK(wr(0x2ff,0)==IpMsrMtrrOff);
    for (unsigned i=0;i<Ranges;++i) CHECK(rd(range_msr(i))==IpMsrNext && value==range_live(i));
    for (unsigned i=0;i<Ranges;++i) CHECK(wr(range_msr(i),range_mine(i))==IpMsrNext);
    CHECK(wr(0x2ff,0x400)==IpMsrMtrrOff);             /* E clear once more: they stay held */
    refused(0x200,0x100002); refused(0x201,1); refused(0x250,7);
    left_to_caller(0x2ff,0xc06,IpMsrMtrrOn);
    for (unsigned i=0;i<Ranges;++i) {
        const uint32_t msr=range_msr(i);
        CHECK(rd(msr)==IpMsrNext && value==range_mine(i) && *held(msr)==range_live(i));
        CHECK(ip_msr_range_value(&guest,msr,range_live(i))==range_mine(i));
    }
    CHECK(!writes);
    /* No range: what the register holds. */
    CHECK(ip_msr_range_value(&guest,0xfe,7)==7 && ip_msr_range_value(&guest,0xc0010010u,7)==7 &&
          ip_msr_range_value(&guest,0x2ff,7)==7);

    /* RdMem and WrMem work without E (p. 688): such a write is the caller's, and what was
     * held for this range is over. The neighbour's value stays. */
    left_to_caller(0x258,0x0606060606060606ull,IpMsrMtrr);
    *held(0x258)=0x0606060606060606ull;
    ip_msr_range_written(&guest,0x258);
    CHECK(rd(0x258)==IpMsrNext && value==0x0606060606060606ull);
    CHECK(rd(0x259)==IpMsrNext && value==range_mine(66));
    CHECK(wr(0x258,0)==IpMsrNext && !writes && rd(0x258)==IpMsrNext && !value);
    *held(0x258)=FIXED_WB;                            /* another thread of the core set them */
    CHECK(rd(0x258)==IpMsrNext && value==0x1818181818181818ull);
    faulting=0x201;
    CHECK(rd(0x201)==IpMsrGp && wr(0x201,0x800)==IpMsrGp);
    faulting=0xffffffffu;

    /* The caller is done: the registers again, also when E is cleared the next time. */
    guest.mtrr_off=0;
    for (unsigned i=0;i<Ranges;++i) CHECK(rd(range_msr(i))==IpMsrNext && value==range_live(i));
    CHECK(wr(0x2ff,0)==IpMsrMtrrOff);
    for (unsigned i=0;i<Ranges;++i) CHECK(rd(range_msr(i))==IpMsrNext && value==range_live(i));
    CHECK(!writes);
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
    static const uint32_t write_only[]={0x1b,0x200,0x2ff,0xc0010010u,0xc0010020u,0xc0010064u,0xc0010112u,0xc0010113u};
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
    check_not_offered();
    check_start();
    check_mtrr_off();
    check_ranges_held();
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

    /* The map of a processor that holds a breakpoint. */
    for (unsigned gone=0;gone<IpMsrDebugRowCount;++gone) {
        ip_msrpm_build(map,ip_msr_rows,IpMsrRowCount);
        for (unsigned i=0;i<IpMsrDebugRowCount;++i) if (i!=gone) ip_msrpm_add(map,&ip_msr_debug_rows[i],1);
        check_map_of(map,1); ok&=caught("one row for breakpoints missing");
    }
    ip_msrpm_build(map,ip_msr_debug_rows,IpMsrDebugRowCount);
    check_map_of(map,1); ok&=caught("only the rows for breakpoints");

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

/** A routine that faults or is not its own #GP comes here from the gate. */
void ip_msr_gp_other(void) { __debugbreak(); }

enum { Flags=0x8c1 /* CF, ZF, SF, OF */, IstWords=16384 };
static __declspec(align(16)) uint64_t ist[IstWords];
static struct {
    int emulate, in_gate;
    unsigned faults, emulated, passed_on;
    uint32_t msr;
    uint64_t value;
    CONTEXT at;       /**< the registers at the fault */
    uint64_t *frame;  /**< what the gate was entered with */
    uint64_t pushed[6];
} hw;
/** RDMSR and WRMSR fault in user mode. Either the test carries the instruction
 * out, or it delivers the fault to ip_msr_gp_gate as the processor would: the
 * error code, RIP, CS, RFLAGS, RSP and SS on an aligned stack of its own (vol. 2
 * pp. 746-748). CS and SS hold what no IRET would load. */
static LONG CALLBACK on_fault(EXCEPTION_POINTERS *e)
{
    const DWORD code=e->ExceptionRecord->ExceptionCode;
    CONTEXT *c=e->ContextRecord;
    if (hw.in_gate && code==EXCEPTION_BREAKPOINT && c->Rip-(uint64_t)(uintptr_t)&ip_msr_gp_other<4) {
        /* Passed on: the stack and every general register as at entry. */
        const CONTEXT *a=&hw.at;
        hw.in_gate=0; ++hw.passed_on;
        CHECK(c->Rsp==(uint64_t)(uintptr_t)hw.frame && !memcmp(hw.frame,hw.pushed,sizeof hw.pushed));
        CHECK(c->Rax==a->Rax && c->Rcx==a->Rcx && c->Rdx==a->Rdx && c->Rbx==a->Rbx && c->Rbp==a->Rbp &&
              c->Rsi==a->Rsi && c->Rdi==a->Rdi && c->R8==a->R8 && c->R9==a->R9 && c->R10==a->R10 &&
              c->R11==a->R11 && c->R12==a->R12 && c->R13==a->R13 && c->R14==a->R14 && c->R15==a->R15);
        *c=hw.at;
        c->Rip+=2;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (hw.in_gate) {
        fprintf(stderr,"the #GP gate faulted: %08lx\n",code);
        ExitProcess(1);
    }
    if (code!=EXCEPTION_PRIV_INSTRUCTION) return EXCEPTION_CONTINUE_SEARCH;
    const uint8_t *at=(const uint8_t*)c->Rip;
    if (at[0]!=0x0f || (at[1]!=0x32 && at[1]!=0x30)) return EXCEPTION_CONTINUE_SEARCH;
    ++hw.faults;
    hw.msr=(uint32_t)c->Rcx;
    if (!hw.emulate) {
        hw.at=*c;
        hw.frame=ist+IstWords-8;
        hw.pushed[0]=0; hw.pushed[1]=c->Rip; hw.pushed[2]=0xfff8;
        hw.pushed[3]=0x202|Flags; hw.pushed[4]=c->Rsp; hw.pushed[5]=0xfff8;
        memcpy(hw.frame,hw.pushed,sizeof hw.pushed);
        hw.in_gate=1;
        c->Rsp=(uint64_t)(uintptr_t)hw.frame;
        c->Rip=(uint64_t)(uintptr_t)&ip_msr_gp_gate;
        c->EFlags=0x202;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    ++hw.emulated;
    if (at[1]==0x32) { c->Rax=(uint32_t)hw.value; c->Rdx=hw.value>>32; }
    else hw.value=(uint64_t)(uint32_t)c->Rdx<<32|(uint32_t)c->Rax;
    c->Rip+=2;
    return EXCEPTION_CONTINUE_EXECUTION;
}

/** What a call of an access routine left, with a sentinel in each nonvolatile
 * register before it. */
typedef struct { uint64_t result, flags, kept[8]; } Left;
typedef void (*Thunk)(uint32_t msr, uint64_t second, void *routine, Left *left);
#define SENTINEL(i) (0x5e5e000000000000ull+(i))

static Thunk make_thunk(void)
{
    static const uint8_t push[]={0x53,0x55,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57,
                                 0x41,0x51,0x48,0x83,0xec,0x20};
    static const uint8_t load[8][2]={{0x48,0xbb},{0x48,0xbd},{0x48,0xbe},{0x48,0xbf},
                                     {0x49,0xbc},{0x49,0xbd},{0x49,0xbe},{0x49,0xbf}};
    static const uint8_t call[]={0x41,0xff,0xd0,                 /* call r8 */
                                 0x48,0x8b,0x4c,0x24,0x20,       /* mov rcx,[rsp+32] */
                                 0x48,0x89,0x01,                 /* mov [rcx],rax */
                                 0x9c,0x58,0x48,0x89,0x41,0x08}; /* the flags */
    static const uint8_t store[8][3]={{0x48,0x89,0x59},{0x48,0x89,0x69},{0x48,0x89,0x71},{0x48,0x89,0x79},
                                      {0x4c,0x89,0x61},{0x4c,0x89,0x69},{0x4c,0x89,0x71},{0x4c,0x89,0x79}};
    static const uint8_t pop[]={0x48,0x83,0xc4,0x20,0x59,0x41,0x5f,0x41,0x5e,0x41,0x5d,0x41,0x5c,
                                0x5f,0x5e,0x5d,0x5b,0xc3};
    uint8_t *code=VirtualAlloc(0,4096,MEM_COMMIT|MEM_RESERVE,PAGE_EXECUTE_READWRITE), *at=code;
    if (!code) return 0;
    memcpy(at,push,sizeof push); at+=sizeof push;
    for (unsigned i=0;i<8;++i) {
        const uint64_t sentinel=SENTINEL(i);
        memcpy(at,load[i],2); memcpy(at+2,&sentinel,8); at+=10;
    }
    memcpy(at,call,sizeof call); at+=sizeof call;
    for (unsigned i=0;i<8;++i) { memcpy(at,store[i],3); at[3]=(uint8_t)(16+8*i); at+=4; }
    memcpy(at,pop,sizeof pop);
    return (Thunk)(uintptr_t)code;
}

static Left through(Thunk thunk, uint32_t msr, uint64_t second, void *routine)
{
    Left left={0};
    thunk(msr,second,routine,&left);
    hw.in_gate=0;
    for (unsigned i=0;i<8;++i) CHECK(left.kept[i]==SENTINEL(i));
    return left;
}

static void check_access(void)
{
    const Thunk thunk=make_thunk();
    CHECK(thunk);
    if (!thunk) return;
    void *handler=AddVectoredExceptionHandler(1,on_fault);
    uint64_t out=0x5151515151515151ull;
    Left left;
    /* A fault goes through the gate: 1, nothing written, the flags of the frame. */
    hw.emulate=0;
    left=through(thunk,0xc0000080u,(uint64_t)(uintptr_t)&out,(void*)&ip_msr_read);
    CHECK((uint32_t)left.result==1 && (left.flags&0x8d5)==Flags && out==0x5151515151515151ull && hw.msr==0xc0000080u);
    left=through(thunk,0x277,0x0007040600070406ull,(void*)&ip_msr_write);
    CHECK((uint32_t)left.result==1 && (left.flags&0x8d5)==Flags && hw.msr==0x277 && hw.faults==2 && !hw.passed_on);
    /* A #GP from anywhere else is passed on. */
    (void)__readmsr(0x10);
    _ReadWriteBarrier(); /* the handler wrote hw */
    hw.in_gate=0;
    CHECK(hw.faults==3 && hw.passed_on==1);
    hw.emulate=1; hw.value=0x8877665544332211ull;
    left=through(thunk,0x1b,(uint64_t)(uintptr_t)&out,(void*)&ip_msr_read);
    CHECK(!(uint32_t)left.result && out==0x8877665544332211ull && hw.msr==0x1b);
    left=through(thunk,0x10,0xfedcba9876543210ull,(void*)&ip_msr_write);
    CHECK(!(uint32_t)left.result && hw.value==0xfedcba9876543210ull && hw.msr==0x10);
    CHECK(hw.faults==5 && hw.emulated==2);
    RemoveVectoredExceptionHandler(handler);
    VirtualFree((void*)(uintptr_t)thunk,0,MEM_RELEASE);
}

int main(void)
{
    static uint8_t map[StockMsrpmBytes];
    memset(map,0xa5,sizeof map);
    ip_msrpm_build(map,ip_msr_rows,IpMsrRowCount);
    check_map(map);
    ip_msrpm_add(map,ip_msr_debug_rows,IpMsrDebugRowCount);
    check_map_of(map,1);
    check_features();
    check_exits(ip_msr_exit);
    check_access();
    if (failures) return 1;
    if (!planted()) return 1;
    printf("ip msr: PASS (map from the table; SVM off; guest's TSC; unlisted carried out; planted defects caught)\n");
    return 0;
}
