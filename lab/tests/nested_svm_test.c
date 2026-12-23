/* Host model test for firmware/nested_svm.h: a fake guest hypervisor (RAM,
 * VMCB12, NPT12, permission maps) on a fake host (NPT01, private pages).
 * The test plays the processor: it presents intercepts on VMCB01 and exits
 * on VMCB02 and checks what the session does. Admission, MSRs, every
 * emulated instruction, VMRUN refusal/validation/entry, exit reflection,
 * host-owned exits, flush decisions. No VM or privileged instruction. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../../firmware/nested_svm.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)

enum { HOST_PAGES=512, TABLE_PAGES=32, RAM_FIRST=128, RAM_PAGES=256, ARENA_PAGES=64,
       P_VMCB01=32, P_VMCB02, P_SNAP, P_MSRPM02, P_IOPM02=P_MSRPM02+2, P_MSRPM12=P_IOPM02+3,
       P_IOPM12=P_MSRPM12+2, P_MSRPM01=P_IOPM12+3, P_IOPM01=P_MSRPM01+2, P_SECRET=P_IOPM01+3 };
#define HBASE 0x40000000ull
#define HPA(i) (HBASE+(uint64_t)(i)*4096)
#define RAM_HPA HPA(RAM_FIRST)
#define ARENA_HPA 0x7000000000ull
/* Guest-hypervisor physical layout. */
enum { G_VMCB12=0x8000, G_VMCB12B=0x9000, G_NCR3=0xa000, G_NCR3B=0xb000, G_CODE=0x10000, G_DATA=0x11000,
       G_MSRPM=0x20000, G_IOPM=0x22000, G_TABLES=0x80000, G_ROM=0x30000, G_PDPT=0x31000 };

static _Alignas(4096) uint8_t hostmem[HOST_PAGES][4096];
static _Alignas(4096) uint64_t arena[NN_BINDINGS*ARENA_PAGES*512];
static NestedNptPage meta[NN_BINDINGS*ARENA_PAGES];
static unsigned next_table, next_guest_table;
static NestedSvm s;
static NestedSvmSetup setup;
#define V01 (hostmem[P_VMCB01])
#define V02 (hostmem[P_VMCB02])

static void *mem(void *ctx, uint64_t hpa, NestedNptMem kind)
{
    (void)ctx;
    if (hpa<HBASE || (hpa&0xfff) || (hpa-HBASE)>>12>=HOST_PAGES) return NULL;
    unsigned i=(unsigned)((hpa-HBASE)>>12);
    if (kind==NN_MEM_NPT01_TABLE && i>=TABLE_PAGES) return NULL;
    return hostmem[i];
}
static int private_frame(void *ctx, uint64_t hpa)
{
    (void)ctx;
    return hpa<RAM_HPA || hpa>=RAM_HPA+(uint64_t)RAM_PAGES*4096;
}
static uint8_t *gp(uint64_t gpa1) { return hostmem[RAM_FIRST+(gpa1>>12)]+(gpa1&0xfff); }
static uint64_t *pte01(uint64_t gpa1)
{
    uint64_t *t=(uint64_t *)hostmem[0];
    for (unsigned level=4;level>1;--level) {
        uint64_t *e=&t[(gpa1>>(12+9*(level-1)))&511];
        if (!(*e&1)) *e=HPA(next_table++)|7;
        t=(uint64_t *)hostmem[((*e&NN_ADDR)-HBASE)>>12];
    }
    return &t[(gpa1>>12)&511];
}
static uint64_t *pte12(uint64_t root, uint64_t g)
{
    uint64_t *t=(uint64_t *)gp(root);
    for (unsigned level=4;level>1;--level) {
        uint64_t *e=&t[(g>>(12+9*(level-1)))&511];
        if (!(*e&1)) *e=((uint64_t)G_TABLES+(uint64_t)(next_guest_table++)*4096)|7;
        t=(uint64_t *)gp(*e&NN_ADDR);
    }
    return &t[(g>>12)&511];
}
static uint64_t leaf02(uint64_t g)
{
    const NestedNptBinding *x=&s.npt.b[s.binding];
    const uint64_t *t=x->tables;
    for (unsigned level=4;level>1;--level) {
        uint64_t e=t[(g>>(12+9*(level-1)))&511];
        if (!(e&1)) return 0;
        t=x->tables+(((e&NN_ADDR)-x->tables_hpa)>>12)*512;
    }
    return t[(g>>12)&511];
}
static void w16(uint8_t *p, unsigned off, uint16_t v) { memcpy(p+off,&v,2); }

/* The guest hypervisor's VMCB for a real-mode nested guest behind NPT12. */
static void vmcb12(uint64_t gpa)
{
    uint8_t *p=gp(gpa);
    memset(p,0,4096);
    nv_w32(p,NV_INTERCEPT_3,1u<<24);            /* HLT */
    nv_w32(p,NV_INTERCEPT_4,NV_I4_VMRUN);
    nv_w32(p,NV_ASID,5);
    nv_w64(p,NV_INT_CTL,NV_INT_V_INTR_MASKING);
    nv_w64(p,NV_NP,1); nv_w64(p,NV_NCR3,G_NCR3);
    for (unsigned seg=NV_ES;seg<=NV_DS;seg+=16) { w16(p,seg+2,seg==NV_CS?0x9b:0x93); nv_w32(p,seg+4,0xffff); }
    nv_w64(p,NV_EFER,NV_EFER_SVME); nv_w64(p,NV_CR0,0x10);
    nv_w64(p,NV_DR6,0xffff0ff0); nv_w64(p,NV_DR7,0x400);
    nv_w64(p,NV_RFLAGS,2); nv_w64(p,NV_RIP,0x1000); nv_w64(p,NV_RSP,0xff0);
    nv_w64(p,NV_G_PAT,0x0007040600070406ull); nv_w64(p,NV_TSC_OFFSET,0x100);
}

/* The guest hypervisor in 64-bit ring 0, stopped on a 3-byte SVM instruction. */
static void at_insn(uint64_t rax)
{
    nv_w64(V01,NV_RIP,0x1100); nv_w64(V01,NV_NRIP,0x1103); nv_w64(V01,NV_RAX,rax);
    nv_w64(V01,NV_EVENTINJ,0); s.last_vector=0;
}
static void world(void)
{
    memset(hostmem,0,sizeof(hostmem)); next_table=1; next_guest_table=0;
    for (uint64_t g=0;g<(uint64_t)RAM_PAGES*4096;g+=4096) *pte01(g)=(RAM_HPA+g)|7;
    memset(hostmem[P_MSRPM01],0xff,5*4096);    /* host policy: every MSR and port */
    memset(hostmem[P_SECRET],0x5e,4096);
    for (unsigned seg=NV_ES;seg<=NV_DS;seg+=16) { w16(V01,seg,seg==NV_CS?8:16); w16(V01,seg+2,seg==NV_CS?0x29b:0xc93); nv_w32(V01,seg+4,0xffffffff); }
    nv_w32(V01,NV_INTERCEPT_EXC,0xffffffffu);
    nv_w32(V01,NV_INTERCEPT_3,0x0fu|(1u<<18)|(1u<<24)|(1u<<26)|(1u<<27)|(1u<<28)|(1u<<30)|(1u<<31));
    nv_w32(V01,NV_INTERCEPT_4,0x7f);
    nv_w32(V01,NV_ASID,1); nv_w64(V01,NV_NP,1); nv_w64(V01,NV_NCR3,HBASE);
    nv_w64(V01,NV_INT_CTL,NV_INT_V_INTR_MASKING); nv_w64(V01,NV_TSC_OFFSET,0x1000);
    nv_w64(V01,NV_EFER,0x1d01); nv_w64(V01,NV_CR0,0x80010033); nv_w64(V01,NV_CR4,0x6a0);
    nv_w64(V01,NV_CR3,0x2000); nv_w64(V01,NV_RFLAGS,0x2); nv_w64(V01,NV_RSP,0x7ff0);
    nv_w64(V01,NV_DR7,0x400); nv_w64(V01,NV_DR6,0xffff0ff0); nv_w64(V01,NV_G_PAT,0x0007040600070406ull);
    nv_w64(V01,NV_STAR,0x1111); nv_w64(V01,NV_KERNEL_GS_BASE,0x2222); nv_w64(V01,NV_FS+8,0x3333);
    memset(&setup,0,sizeof(setup));
    setup.caps.guest_pa_bits=32; setup.caps.flush_by_asid=1; setup.caps.asid02=2; setup.caps.guest_nasid=16;
    setup.caps.efer_valid=0x1d01; setup.caps.cr4_valid=0x6ff;
    setup.env.mem=mem; setup.env.private_frame=private_frame; setup.env.npt01_root=HBASE;
    setup.env.host_pat=0x0007040600070406ull; setup.env.guest_pa_bits=32; setup.env.host_pa_bits=48;
    setup.vmcb01=V01; setup.vmcb02=V02; setup.snap12=hostmem[P_SNAP];
    setup.msrpm02=hostmem[P_MSRPM02]; setup.iopm02=hostmem[P_IOPM02];
    setup.msrpm12=hostmem[P_MSRPM12]; setup.iopm12=hostmem[P_IOPM12];
    setup.msrpm02_pa=HPA(P_MSRPM02); setup.iopm02_pa=HPA(P_IOPM02);
    setup.msrpm01=hostmem[P_MSRPM01]; setup.iopm01=hostmem[P_IOPM01];
    setup.arena=arena; setup.arena_pa=ARENA_HPA; setup.arena_meta=meta; setup.arena_pages=ARENA_PAGES;
    setup.host_np=1; setup.host_nrips=1; setup.host_nxe=1; setup.host_la57=0; setup.host_nasid=8;
    vmcb12(G_VMCB12);
    *pte12(G_NCR3,0x1000)=G_CODE|5;             /* nested guest code: read/execute */
    *pte12(G_NCR3,0x2000)=G_DATA|7;
    memcpy(gp(G_CODE),"\xb8\x32\x4c\xf4",4);
}
/* Fresh world with SVM enabled by the guest hypervisor. */
static int enabled(void)
{
    world();
    if (!nested_svm_init(&s,&setup) || !nested_svm_efer_write(&s,0x1d01)) return 0;
    at_insn(G_VMCB12);
    return 1;
}
static NestedAction vmrun(uint64_t rax) { at_insn(rax); return nested_svm_insn(&s,0x80,0); }
static NestedAction l2exit(uint64_t code, uint64_t info1, uint64_t info2, uint64_t rcx)
{
    nv_w64(V02,NV_EXITCODE,code); nv_w64(V02,NV_EXITINFO1,info1); nv_w64(V02,NV_EXITINFO2,info2);
    return nested_svm_exit(&s,rcx);
}

static int test_admission(void)
{
    uint32_t a,b,c,d;
    uint64_t v;
    world();
    CHECK(nested_svm_init(&s,&setup) && s.admitted && !s.svme && s.gif==1);
    a=0x80000008u; b=c=d=0; nested_svm_cpuid(&s,0x80000000u,&a,&b,&c,&d); CHECK(a==0x8000000au);
    a=0x8000001fu; nested_svm_cpuid(&s,0x80000000u,&a,&b,&c,&d); CHECK(a==0x8000001fu);
    a=0; c=1; d=0x21108b61; nested_svm_cpuid(&s,0x80000001u,&a,&b,&c,&d); CHECK(c==5 && d==0x21108b61 && a==0);
    a=b=c=d=0xffffffffu; nested_svm_cpuid(&s,0x8000000au,&a,&b,&c,&d);
    CHECK(a==1 && b==16 && c==0 && d==9);       /* SvmRev 1, NASID, NP | NRIPS and nothing else */
    a=b=c=d=7; nested_svm_cpuid(&s,1,&a,&b,&c,&d); CHECK(a==7 && b==7 && c==7 && d==7);
    CHECK(nested_svm_efer_read(&s,0xd01|NV_EFER_SVME)==0xd01);

    /* VM_CR and VM_HSAVE_PA (APM 15.30.1, 15.30.4). */
    v=~0ull; CHECK(nested_svm_msr(&s,NESTED_MSR_VM_CR,0,&v)==NESTED_RETIRE && v==0);
    v=0x20; CHECK(nested_svm_msr(&s,NESTED_MSR_VM_CR,1,&v)==NESTED_FAULTED && s.last_vector==13 && s.vm_cr==0);
    CHECK(nv_r64(V01,NV_EVENTINJ)==(13|(3u<<8)|(1u<<11)|(1u<<31)));
    v=0x17; CHECK(nested_svm_msr(&s,NESTED_MSR_VM_CR,1,&v)==NESTED_RETIRE && s.vm_cr==0x17);   /* SVMDIS */
    CHECK(!nested_svm_efer_write(&s,0x1d01) && !s.svme);                                      /* SVME is MBZ now */
    CHECK(nested_svm_efer_write(&s,0xd01));                                                   /* other bits still fine */
    v=0x08; CHECK(nested_svm_msr(&s,NESTED_MSR_VM_CR,1,&v)==NESTED_RETIRE && s.vm_cr==0x08);   /* LOCK, SVMDIS off */
    v=0x10; CHECK(nested_svm_msr(&s,NESTED_MSR_VM_CR,1,&v)==NESTED_RETIRE && s.vm_cr==0x08);   /* locked: ignored */
    v=0x07; CHECK(nested_svm_msr(&s,NESTED_MSR_VM_CR,1,&v)==NESTED_RETIRE && s.vm_cr==0x0f);   /* LOCK stays */
    CHECK(nested_svm_efer_write(&s,0x1d01) && s.svme && nested_svm_efer_read(&s,0xd01)==0x1d01);
    v=0x18; CHECK(nested_svm_msr(&s,NESTED_MSR_VM_CR,1,&v)==NESTED_FAULTED && s.vm_cr==0x0f);  /* SVMDIS with SVME=1, even locked */
    v=0x1001; CHECK(nested_svm_msr(&s,NESTED_MSR_HSAVE_PA,1,&v)==NESTED_FAULTED && s.hsave_pa==0);
    v=1ull<<32; CHECK(nested_svm_msr(&s,NESTED_MSR_HSAVE_PA,1,&v)==NESTED_FAULTED);
    v=0x9000; CHECK(nested_svm_msr(&s,NESTED_MSR_HSAVE_PA,1,&v)==NESTED_RETIRE);
    v=0; CHECK(nested_svm_msr(&s,NESTED_MSR_HSAVE_PA,0,&v)==NESTED_RETIRE && v==0x9000);
    CHECK(nested_svm_msr(&s,0xc0010115u,0,&v)==NESTED_NOT_MINE && nested_svm_msr(&s,NESTED_MSR_EFER,0,&v)==NESTED_NOT_MINE);

    /* Each missing precondition keeps the processor nested-ineligible. */
    for (unsigned n=0;n<9;++n) {
        world();
        if (n==0) setup.host_np=0;
        if (n==1) setup.host_nrips=0;
        if (n==2) setup.host_nxe=0;
        if (n==3) setup.host_la57=1;
        if (n==4) setup.host_nasid=2;            /* no ASID left for VMCB02 */
        if (n==5) setup.arena_pages=NESTED_ARENA_MIN_PAGES-1;
        if (n==6) setup.vmcb02=NULL;
        if (n==7) setup.env.host_pa_bits=53;
        if (n==8) setup.caps.guest_pa_bits=setup.env.guest_pa_bits=49; /* wider than the host */
        CHECK(!nested_svm_init(&s,&setup) && !s.admitted);
        a=0x80000008u; nested_svm_cpuid(&s,0x80000000u,&a,&b,&c,&d); CHECK(a==0x80000008u);
        c=1; nested_svm_cpuid(&s,0x80000001u,&a,&b,&c,&d); CHECK(c==1);
        a=b=c=d=0; nested_svm_cpuid(&s,0x8000000au,&a,&b,&c,&d); CHECK(!a && !b && !c && !d);
        CHECK(!nested_svm_efer_write(&s,0x1d01) && !s.svme);
        at_insn(G_VMCB12);
        CHECK(nested_svm_insn(&s,0x80,0)==NESTED_FAULTED && s.last_vector==6);
    }
    return 0;
}

static int test_instructions(void)
{
    static const uint64_t codes[]={0x7a,0x80,0x82,0x83,0x84,0x85,0x86};
    uint8_t before[4096];
    /* EFER.SVME = 0: every one is #UD, nothing else changes. */
    world(); CHECK(nested_svm_init(&s,&setup));
    for (unsigned n=0;n<7;++n) {
        at_insn(G_VMCB12); memcpy(before,V01,4096);
        CHECK(nested_svm_insn(&s,codes[n],0)==NESTED_FAULTED && s.last_vector==6);
        CHECK(nv_r64(V01,NV_EVENTINJ)==(6|(3u<<8)|(1u<<31)) && nv_r64(V01,NV_RIP)==0x1100);
        nv_w64(V01,NV_EVENTINJ,0); CHECK(!memcmp(before,V01,4096));
        CHECK(!s.in_guest && s.gif==1 && !s.vmruns && nv_r64(gp(G_VMCB12),NV_EXITCODE)==0);
    }
    CHECK(nested_svm_insn(&s,0x72,0)==NESTED_NOT_MINE && nested_svm_insn(&s,0x81,0)==NESTED_NOT_MINE &&
          nested_svm_insn(&s,0x87,0)==NESTED_NOT_MINE);

    CHECK(enabled());
    at_insn(0); CHECK(nested_svm_insn(&s,0x86,0)==NESTED_FAULTED && s.last_vector==6);        /* SKINIT */
    for (unsigned n=0;n<6;++n) {                                                              /* CPL 3 */
        at_insn(G_VMCB12); V01[NV_CPL]=3;
        CHECK(nested_svm_insn(&s,codes[n],0)==NESTED_FAULTED && s.last_vector==13 && nv_r64(V01,NV_RIP)==0x1100);
        V01[NV_CPL]=0;
    }
    at_insn(G_VMCB12); nv_w64(V01,NV_RFLAGS,0x102);
    CHECK(nested_svm_insn(&s,0x84,0)==NESTED_STOPPED && s.stop==NESTED_STOP_SINGLE_STEP);
    nv_w64(V01,NV_RFLAGS,2); at_insn(G_VMCB12); nv_w64(V01,NV_NRIP,0x1104);                   /* 67h prefix */
    CHECK(nested_svm_insn(&s,0x80,0)==NESTED_STOPPED && s.stop==NESTED_STOP_PREFIX && !s.in_guest);

    /* STGI, CLGI, virtual GIF. */
    CHECK(enabled());
    CHECK(nested_svm_insn(&s,0x85,0)==NESTED_RESUME_GUEST_HV && !nested_svm_gif(&s) && nv_r64(V01,NV_RIP)==0x1103);
    at_insn(0); nv_w64(V01,NV_RFLAGS,0x10002);
    CHECK(nested_svm_insn(&s,0x84,0)==NESTED_RESUME_GUEST_HV && nested_svm_gif(&s) && nv_r64(V01,NV_RFLAGS)==2);
    at_insn(0); nv_w64(V01,NV_INT_CTL,NV_INT_V_INTR_MASKING|NV_INT_V_IRQ);
    CHECK(nested_svm_insn(&s,0x85,0)==NESTED_STOPPED && s.stop==NESTED_STOP_EVENT_PENDING && s.gif==1);

    /* VMSAVE then VMLOAD: exactly the 15.5.2 state, through checked access. */
    CHECK(enabled());
    memset(gp(0x40000),0xcc,4096); at_insn(0x40000);
    CHECK(nested_svm_insn(&s,0x83,0)==NESTED_RESUME_GUEST_HV);
    CHECK(nv_r64(gp(0x40000),NV_STAR)==0x1111 && nv_r64(gp(0x40000),NV_KERNEL_GS_BASE)==0x2222 &&
          nv_r64(gp(0x40000),NV_FS+8)==0x3333 && gp(0x40000)[NV_CS]==0xcc && gp(0x40000)[NV_RAX]==0xcc);
    nv_w64(gp(0x40000),NV_STAR,0x9999); nv_w64(gp(0x40000),NV_TR+8,0x7777); nv_w64(gp(0x40000),NV_RIP,0xdead);
    at_insn(0x40000);
    CHECK(nested_svm_insn(&s,0x82,0)==NESTED_RESUME_GUEST_HV && nv_r64(V01,NV_STAR)==0x9999 &&
          nv_r64(V01,NV_TR+8)==0x7777 && nv_r64(V01,NV_RIP)==0x1103 && nv_r64(V01,NV_EFER)==0x1d01);
    /* 32-bit code uses EAX only. */
    w16(V01,NV_CS+2,0xc9b); at_insn(0xffffffff00040000ull);
    CHECK(nested_svm_insn(&s,0x82,0)==NESTED_RESUME_GUEST_HV);
    w16(V01,NV_CS+2,0x29b); at_insn(0xffffffff00040000ull);
    CHECK(nested_svm_insn(&s,0x82,0)==NESTED_FAULTED && s.last_vector==13);
    /* Refusals: unaligned, outside RAM, host-private frame, read-only for VMSAVE. */
    at_insn(0x40008); CHECK(nested_svm_insn(&s,0x82,0)==NESTED_FAULTED && s.last_vector==13);
    at_insn(0x200000); CHECK(nested_svm_insn(&s,0x83,0)==NESTED_FAULTED && s.refused==1);
    *pte01(0x41000)=HPA(P_SECRET)|7; memcpy(before,V01,4096);
    at_insn(0x41000); CHECK(nested_svm_insn(&s,0x82,0)==NESTED_FAULTED && s.refused==2);
    CHECK(nv_r64(V01,NV_STAR)==nv_r64(before,NV_STAR) && nv_r64(V01,NV_FS+8)==nv_r64(before,NV_FS+8)); /* nothing loaded */
    at_insn(0x41000); CHECK(nested_svm_insn(&s,0x83,0)==NESTED_FAULTED && hostmem[P_SECRET][NV_STAR]==0x5e);
    *pte01(0x42000)&=~2ull;
    at_insn(0x42000); CHECK(nested_svm_insn(&s,0x83,0)==NESTED_FAULTED && gp(0x42000)[NV_STAR]==0);
    at_insn(0x42000); CHECK(nested_svm_insn(&s,0x82,0)==NESTED_RESUME_GUEST_HV);              /* reading it is fine */
    return 0;
}

static int test_vmrun_refusal_and_validation(void)
{
    uint8_t before[4096], vmcb[4096];
    CHECK(enabled());
    memcpy(before,V01,4096);
    /* rAX not a usable VMCB address: #GP(0), nothing read or written. */
    static const uint64_t bad[]={0x8008,1ull<<32,1ull<<52,0x200000 /* beyond RAM */};
    for (unsigned n=0;n<4;++n) {
        CHECK(vmrun(bad[n])==NESTED_FAULTED && s.last_vector==13 && !s.in_guest && !s.vmruns && nv_r64(V01,NV_RIP)==0x1100);
    }
    *pte01(0x41000)=HPA(P_SECRET)|7;             /* NPT01 (wrongly) exposes a host-private page */
    CHECK(vmrun(0x41000)==NESTED_FAULTED && s.last_vector==13 && !s.in_guest);
    for (unsigned i=0;i<4096;++i) CHECK(hostmem[P_SECRET][i]==0x5e && hostmem[P_SNAP][i]==0);
    *pte01(G_VMCB12B)&=~2ull; vmcb12(G_VMCB12B); /* a VMCB12 the guest could not write itself */
    memcpy(vmcb,gp(G_VMCB12B),4096);
    CHECK(vmrun(G_VMCB12B)==NESTED_FAULTED && !memcmp(vmcb,gp(G_VMCB12B),4096));
    CHECK(s.refused==3 && s.gif==1);

    /* Invalid VMCB12: reflected VMEXIT_INVALID, guest hypervisor continues after VMRUN. */
    CHECK(enabled());
    nv_w32(gp(G_VMCB12),NV_ASID,0); nv_w64(gp(G_VMCB12),NV_CR2,0x1234); nv_w64(V01,NV_RFLAGS,0x10002);
    memcpy(vmcb,gp(G_VMCB12),4096);
    CHECK(vmrun(G_VMCB12)==NESTED_RESUME_GUEST_HV && s.last_check==NV_BAD_ASID_ZERO && s.invalids==1);
    CHECK(!s.in_guest && s.gif==0 && !s.vmruns && s.last_exitcode==~0ull);
    CHECK(nv_r64(gp(G_VMCB12),NV_EXITCODE)==~0ull && !nv_r64(gp(G_VMCB12),NV_EXITINFO1) && !nv_r64(gp(G_VMCB12),NV_EXITINFO2));
    nv_w64(vmcb,NV_EXITCODE,~0ull); CHECK(!memcmp(vmcb,gp(G_VMCB12),4096));
    CHECK(nv_r64(V01,NV_RIP)==0x1103 && nv_r64(V01,NV_RAX)==G_VMCB12 && nv_r64(V01,NV_RFLAGS)==2 &&
          nv_r64(V01,NV_CR2)==0x1234 && nv_r64(V01,NV_DR7)==0x400);
    for (unsigned i=0;i<4096;++i) CHECK(V02[i]==0);                          /* VMCB02 never built */
    /* One representative of each validator family reaches the guest the same way. */
    vmcb12(G_VMCB12); nv_w64(gp(G_VMCB12),NV_EFER,0);
    CHECK(vmrun(G_VMCB12)==NESTED_RESUME_GUEST_HV && s.last_check==NV_BAD_EFER_SVME);
    vmcb12(G_VMCB12); nv_w32(gp(G_VMCB12),NV_INTERCEPT_4,0);
    CHECK(vmrun(G_VMCB12)==NESTED_RESUME_GUEST_HV && s.last_check==NV_BAD_VMRUN_INTERCEPT);
    vmcb12(G_VMCB12); nv_w64(V01,NV_CR0,0x11);                               /* its own paging off, NP_ENABLE on */
    CHECK(vmrun(G_VMCB12)==NESTED_RESUME_GUEST_HV && s.last_check==NV_BAD_NP_HOST_PAGING);
    nv_w64(V01,NV_CR0,0x80010033);
    /* Permission maps that are in range but not readable guest RAM. */
    vmcb12(G_VMCB12); nv_w32(gp(G_VMCB12),NV_INTERCEPT_3,(1u<<24)|NV_I3_MSR); nv_w64(gp(G_VMCB12),NV_MSRPM_PA,0xff000);
    CHECK(vmrun(G_VMCB12)==NESTED_RESUME_GUEST_HV && s.last_check==NV_BAD_MAP_ACCESS); /* second page beyond RAM */
    *pte01(0x41000)=HPA(P_SECRET)|7;
    vmcb12(G_VMCB12); nv_w32(gp(G_VMCB12),NV_INTERCEPT_3,(1u<<24)|NV_I3_IOIO); nv_w64(gp(G_VMCB12),NV_IOPM_PA,0x40000);
    CHECK(vmrun(G_VMCB12)==NESTED_RESUME_GUEST_HV && s.last_check==NV_BAD_MAP_ACCESS); /* host-private frame */
    CHECK(hostmem[P_IOPM12][0]==0);
    /* Legacy PAE nested guest without nested paging: PDPE reserved bits (15.5.1). */
    vmcb12(G_VMCB12);
    nv_w64(gp(G_VMCB12),NV_NP,0); nv_w64(gp(G_VMCB12),NV_CR0,0x80000011); nv_w64(gp(G_VMCB12),NV_CR4,0x20);
    nv_w64(gp(G_VMCB12),NV_CR3,G_PDPT);
    ((uint64_t *)gp(G_PDPT))[0]=0x50000|1; ((uint64_t *)gp(G_PDPT))[3]=0x51000|1|2;   /* R/W is reserved in a PAE PDPE */
    CHECK(vmrun(G_VMCB12)==NESTED_RESUME_GUEST_HV && s.last_check==NV_BAD_PAE_PDPE);
    ((uint64_t *)gp(G_PDPT))[3]=0x51000|6;                                           /* not present: not checked */
    CHECK(vmrun(G_VMCB12)==NESTED_RESUME_NESTED && nv_r64(V02,NV_NCR3)==HBASE);      /* runs on the host's NPT01 root */
    CHECK(nv_r64(V02,NV_NP)==1 && nv_r64(V02,NV_G_PAT)==nv_r64(V01,NV_G_PAT));
    CHECK(l2exit(0x400,0x14|(1ull<<32),0x1000,0)==NESTED_HOST_NPT01_FAULT);
    nv_w64(gp(G_VMCB12),NV_CR3,0x200000);                                            /* PDPT outside RAM */
    CHECK(enabled()); vmcb12(G_VMCB12);
    nv_w64(gp(G_VMCB12),NV_NP,0); nv_w64(gp(G_VMCB12),NV_CR0,0x80000011); nv_w64(gp(G_VMCB12),NV_CR4,0x20);
    nv_w64(gp(G_VMCB12),NV_CR3,0x200000);
    CHECK(vmrun(G_VMCB12)==NESTED_RESUME_GUEST_HV && s.last_check==NV_BAD_PAE_PDPE);

    /* Named stops instead of a silent wrong emulation. */
    CHECK(enabled()); nv_w64(V01,NV_INT_CTL,NV_INT_V_INTR_MASKING|NV_INT_V_IRQ);
    CHECK(vmrun(G_VMCB12)==NESTED_STOPPED && s.stop==NESTED_STOP_EVENT_PENDING && !s.in_guest);
    CHECK(enabled()); nv_w32(V01,NV_ASID,2);
    CHECK(vmrun(G_VMCB12)==NESTED_STOPPED && s.stop==NESTED_STOP_ASID);
    CHECK(enabled()); nv_w64(V01,NV_EFER,0x1801); w16(V01,NV_CS+2,0xc9b);            /* 32-bit guest hypervisor with NPT12 */
    CHECK(vmrun(G_VMCB12)==NESTED_STOPPED && s.stop==NESTED_STOP_NPT12_MODE && !s.in_guest);
    (void)before;
    return 0;
}

static int test_entry_and_reflection(void)
{
    uint8_t v01_before[4096], v12_before[4096];
    CHECK(enabled());
    nv_w64(V01,NV_RFLAGS,0x10202);
    memcpy(v12_before,gp(G_VMCB12),4096);
    CHECK(vmrun(G_VMCB12)==NESTED_RESUME_NESTED && s.in_guest && s.gif==1 && s.vmruns==1);
    CHECK(nested_svm_vmcb(&s)==V02);
    memcpy(v01_before,V01,4096);
    /* VMCB02 as composed. */
    CHECK(nv_r32(V02,NV_ASID)==2 && V02[NV_TLB_CONTROL]==3);                 /* first entry flushes */
    CHECK(nv_r64(V02,NV_NCR3)==nested_npt_root(&s.npt,s.binding) && nv_r64(V02,NV_NCR3)>=ARENA_HPA);
    CHECK(nv_r64(V02,NV_MSRPM_PA)==HPA(P_MSRPM02) && nv_r64(V02,NV_IOPM_PA)==HPA(P_IOPM02));
    CHECK(nv_r32(V02,NV_INTERCEPT_EXC)==0xfffffdfbu); /* not the undefined bits 2 and 9 */
    CHECK((nv_r32(V02,NV_INTERCEPT_3)&(nv_r32(V01,NV_INTERCEPT_3)|NV_MANDATORY_3))==(nv_r32(V01,NV_INTERCEPT_3)|NV_MANDATORY_3));
    CHECK((nv_r32(V02,NV_INTERCEPT_4)&NV_MANDATORY_4)==NV_MANDATORY_4);
    CHECK(nv_r64(V02,NV_TSC_OFFSET)==0x1100 && nv_r64(V02,NV_RIP)==0x1000 && nv_r64(V02,NV_STAR)==0x1111);
    for (unsigned i=0;i<8192;++i) CHECK(hostmem[P_MSRPM02][i]==0xff);
    for (unsigned i=0;i<12288;++i) CHECK(hostmem[P_IOPM02][i]==0xff);

    /* Composed-table miss: handled by the host, invisible to the guest hypervisor. */
    CHECK(l2exit(0x400,0x14|(1ull<<32),0x1000,0)==NESTED_RESUME_NESTED && s.hidden==1 && s.in_guest);
    CHECK(s.last_fault.status==NN_FILLED && (leaf02(0x1000)&NN_ADDR)==RAM_HPA+G_CODE && !(leaf02(0x1000)&NN_W));
    CHECK(!memcmp(v01_before,V01,4096));
    uint8_t now[4096]; memcpy(now,gp(G_VMCB12),4096);
    CHECK(!memcmp(now,v12_before,4096));
    CHECK(nv_r64(V02,NV_EXITCODE)==~0ull && V02[NV_TLB_CONTROL]==0 && nv_r64(V02,NV_EVENTINJ)==0);

    /* HLT: the guest hypervisor asked for it. Play the hardware exit. */
    nv_w64(V02,NV_RIP,0x1003); nv_w64(V02,NV_NRIP,0x1004); nv_w64(V02,NV_RAX,0x4c32);
    nv_w64(V02,NV_CR2,0xc2c2); nv_w64(V02,NV_DR6,0xffff4ff0); nv_w64(V02,NV_STAR,0xabcd);
    nv_w64(V02,NV_EXITINTINFO,0); nv_w64(V02,NV_INT_SHADOW,1);
    CHECK(l2exit(0x78,0,0,0)==NESTED_RESUME_GUEST_HV && !s.in_guest && s.gif==0 && s.reflected==1);
    CHECK(nested_svm_vmcb(&s)==V01);
    const uint8_t *g=gp(G_VMCB12);
    CHECK(nv_r64(g,NV_EXITCODE)==0x78 && nv_r64(g,NV_EXITINFO1)==0 && nv_r64(g,NV_EXITINFO2)==0 && nv_r64(g,NV_EXITINTINFO)==0);
    CHECK(nv_r64(g,NV_RIP)==0x1003 && nv_r64(g,NV_NRIP)==0x1004 && nv_r64(g,NV_RAX)==0x4c32 && nv_r64(g,NV_INT_SHADOW)==1);
    CHECK(nv_r32(g,NV_ASID)==5 && nv_r64(g,NV_NCR3)==G_NCR3 && nv_r32(g,NV_INTERCEPT_3)==(1u<<24)); /* its controls are its own */
    /* The guest hypervisor is back just after its VMRUN. */
    CHECK(nv_r64(V01,NV_RIP)==0x1103 && nv_r64(V01,NV_RAX)==G_VMCB12 && nv_r64(V01,NV_RSP)==0x7ff0);
    CHECK(nv_r64(V01,NV_RFLAGS)==0x202 && nv_r64(V01,NV_EFER)==0x1d01 && nv_r64(V01,NV_CR0)==0x80010033 && nv_r64(V01,NV_CR3)==0x2000);
    CHECK(!memcmp(V01+NV_ES,v01_before+NV_ES,64) && V01[NV_CPL]==0 && nv_r64(V01,NV_DR7)==0x400);
    CHECK(nv_r64(V01,NV_CR2)==0xc2c2 && nv_r64(V01,NV_DR6)==0xffff4ff0);     /* not host state: the nested guest's */
    CHECK(nv_r64(V01,NV_STAR)==0xabcd);                                      /* VMRUN/#VMEXIT do not switch it */
    CHECK(!memcmp(V01,v01_before,NV_INT_CTL) && nv_r64(V01,NV_NCR3)==HBASE && nv_r32(V01,NV_ASID)==1);
    CHECK(s.last_exitcode==0x78);

    /* Second identical VMRUN: no flush, the composed leaf is reused. */
    CHECK(vmrun(G_VMCB12)==NESTED_RESUME_NESTED && V02[NV_TLB_CONTROL]==0 && leaf02(0x1000) && s.npt.fills==1);
    /* NPT12 denies: reflected NPF with fault information from the NPT12 walk. */
    CHECK(l2exit(0x400,0x6|(1ull<<32),0x1234,0)==NESTED_RESUME_GUEST_HV);    /* write to the read-only code page */
    CHECK(nv_r64(g,NV_EXITCODE)==0x400 && nv_r64(g,NV_EXITINFO1)==(0x7|(1ull<<32)) && nv_r64(g,NV_EXITINFO2)==0x1234);
    CHECK(vmrun(G_VMCB12)==NESTED_RESUME_NESTED);
    CHECK(l2exit(0x400,0x4|(1ull<<33),0x7654321,0)==NESTED_RESUME_GUEST_HV); /* not mapped by NPT12 at all */
    CHECK(nv_r64(g,NV_EXITCODE)==0x400 && nv_r64(g,NV_EXITINFO1)==(0x4|(1ull<<33)) && nv_r64(g,NV_EXITINFO2)==0x7654321);
    *pte12(G_NCR3,0x3000)=G_DATA|7|(1ull<<40);                               /* reserved bit in its entry */
    CHECK(vmrun(G_VMCB12)==NESTED_RESUME_NESTED);
    CHECK(l2exit(0x400,0x4|(1ull<<32),0x3000,0)==NESTED_RESUME_GUEST_HV && nv_r64(g,NV_EXITINFO1)==(0xd|(1ull<<32)));

    /* NPT01 denies what NPT12 allows: terminal, nothing reflected, nothing mapped. */
    *pte12(G_NCR3,0x4000)=0x200000|7;                                        /* names memory it does not have */
    CHECK(vmrun(G_VMCB12)==NESTED_RESUME_NESTED);
    memcpy(v12_before,gp(G_VMCB12),4096); memcpy(v01_before,V01,4096);
    CHECK(l2exit(0x400,0x4|(1ull<<32),0x4000,0)==NESTED_STOPPED && s.stop==NESTED_STOP_NPT01_DENIED);
    memcpy(now,gp(G_VMCB12),4096);
    CHECK(!memcmp(now,v12_before,4096) && !memcmp(V01,v01_before,4096) && s.in_guest && !leaf02(0x4000));
    /* NPT12 names a host-private frame: terminal, not a mapping. */
    CHECK(enabled()); *pte01(0x41000)=HPA(P_SECRET)|7; *pte12(G_NCR3,0x5000)=0x41000|7;
    CHECK(vmrun(G_VMCB12)==NESTED_RESUME_NESTED);
    CHECK(l2exit(0x400,0x4|(1ull<<32),0x5000,0)==NESTED_STOPPED && s.stop==NESTED_STOP_NPT01_TERMINAL && !leaf02(0x5000));
    CHECK(nv_r64(gp(G_VMCB12),NV_EXITCODE)==0);
    /* VMCB12 no longer writable at copy-back. */
    CHECK(enabled()); CHECK(vmrun(G_VMCB12)==NESTED_RESUME_NESTED);
    *pte01(G_VMCB12)&=~2ull;
    CHECK(l2exit(0x78,0,0,0)==NESTED_STOPPED && s.stop==NESTED_STOP_VMCB12_LOST && nv_r64(gp(G_VMCB12),NV_EXITCODE)==0);
    return 0;
}

static int test_host_owned(void)
{
    uint8_t v12_before[4096], now[4096];
    CHECK(enabled()); CHECK(vmrun(G_VMCB12)==NESTED_RESUME_NESTED);
    memcpy(v12_before,gp(G_VMCB12),4096);
    /* Physical events and the host's own composition error are never reflected. */
    for (uint64_t c=0x60;c<=0x63;++c) CHECK(l2exit(c,0,0,0)==NESTED_HOST_EVENT && s.in_guest);
    CHECK(l2exit(0x72,0,0,0)==NESTED_HOST_POLICY && s.in_guest);             /* CPUID: only the host's plan */
    CHECK(l2exit(0x7c,0,0,0xc0000080u)==NESTED_HOST_POLICY);                 /* no MSR_PROT in VMCB12 */
    CHECK(l2exit(0x7b,0x03f80010,0,0)==NESTED_HOST_POLICY);
    CHECK(nested_svm_rerun(&s)==NESTED_RESUME_NESTED && nv_r64(V02,NV_EXITCODE)==~0ull);
    /* Exception only the host intercepts: back into the nested guest. */
    nv_w64(V02,NV_EXITINTINFO,0); nv_w64(V02,NV_RIP,0x1001); nv_w64(V02,NV_NRIP,0);
    CHECK(l2exit(0x4d,0x18,0,0)==NESTED_RESUME_NESTED);                      /* #GP(18h) */
    CHECK(nv_r64(V02,NV_EVENTINJ)==((13|(3u<<8)|(1u<<11)|(1u<<31))|(0x18ull<<32)) && nv_r64(V02,NV_RIP)==0x1001);
    CHECK(l2exit(0x4e,0x2,0xbeef000,0)==NESTED_RESUME_NESTED);               /* #PF: CR2 first */
    CHECK(nv_r64(V02,NV_CR2)==0xbeef000 && (uint32_t)nv_r64(V02,NV_EVENTINJ)==(14|(3u<<8)|(1u<<11)|(1u<<31)));
    CHECK(l2exit(0x46,0,0,0)==NESTED_RESUME_NESTED && nv_r64(V02,NV_EVENTINJ)==(6|(3u<<8)|(1u<<31)));
    nv_w64(V02,NV_RIP,0x1002); nv_w64(V02,NV_NRIP,0x1003);
    CHECK(l2exit(0x43,0,0,0)==NESTED_RESUME_NESTED && nv_r64(V02,NV_RIP)==0x1003);   /* INT3 is a trap */
    nv_w64(V02,NV_EXITINTINFO,(1u<<31)|(3u<<8)|13);
    CHECK(l2exit(0x4e,0,0x1000,0)==NESTED_STOPPED && s.stop==NESTED_STOP_EXCEPTION_NESTING);
    nv_w64(V02,NV_EXITINTINFO,0);
    /* Stops. */
    static const uint64_t svm[]={0x7a,0x82,0x83,0x84,0x85,0x86};
    for (unsigned n=0;n<6;++n) { s.stop=NESTED_STOP_NONE; CHECK(l2exit(svm[n],0,0,0)==NESTED_STOPPED && s.stop==NESTED_STOP_SVM_IN_NESTED); }
    CHECK(l2exit(0x7f,0,0,0)==NESTED_STOPPED && s.stop==NESTED_STOP_SHUTDOWN);
    CHECK(l2exit(~0ull,0,0,0)==NESTED_STOPPED && s.stop==NESTED_STOP_VMCB02_INVALID);
    CHECK(l2exit(0x401,0,0,0)==NESTED_STOPPED && s.stop==NESTED_STOP_UNKNOWN_EXIT);
    memcpy(now,gp(G_VMCB12),4096);
    CHECK(!memcmp(now,v12_before,4096) && s.reflected==0 && s.in_guest);     /* none of the above reached the guest hypervisor */
    /* VMRUN from the nested guest is always the guest hypervisor's (its bit is mandatory). */
    CHECK(l2exit(0x80,0,0,0)==NESTED_RESUME_GUEST_HV && nv_r64(gp(G_VMCB12),NV_EXITCODE)==0x80);

    /* Guest hypervisor with permission maps: its bits decide, the merge is an OR. */
    CHECK(enabled());
    memset(hostmem[P_MSRPM01],0,8192); memset(hostmem[P_IOPM01],0,12288);
    hostmem[P_MSRPM01][0x1000+(0x117*2)/8]|=(uint8_t)(1u<<((0x117*2)&7));    /* host: VM_HSAVE_PA read */
    hostmem[P_IOPM01][0x70/8]|=1;                                            /* host: port 70h */
    nv_w32(gp(G_VMCB12),NV_INTERCEPT_3,(1u<<24)|NV_I3_MSR|NV_I3_IOIO);
    nv_w64(gp(G_VMCB12),NV_MSRPM_PA,G_MSRPM); nv_w64(gp(G_VMCB12),NV_IOPM_PA,G_IOPM);
    gp(G_MSRPM)[0x800+(0x80*2)/8]|=(uint8_t)(1u<<((0x80*2)&7));              /* its: EFER read */
    gp(G_IOPM)[0x3f8/8]|=(uint8_t)(1u<<(0x3f8&7));                           /* its: port 3F8h */
    CHECK(vmrun(G_VMCB12)==NESTED_RESUME_NESTED);
    for (unsigned i=0;i<8192;++i) CHECK(hostmem[P_MSRPM02][i]==(hostmem[P_MSRPM01][i]|gp(G_MSRPM)[i]));
    for (unsigned i=0;i<12288;++i) CHECK(hostmem[P_IOPM02][i]==(hostmem[P_IOPM01][i]|gp(G_IOPM)[i]));
    CHECK(hostmem[P_MSRPM02][0x820]==1 && hostmem[P_MSRPM02][0x1000+0x45]==0x40 && hostmem[P_IOPM02][0x70/8]==1);
    gp(G_MSRPM)[0x800+(0x80*2)/8]=0; gp(G_IOPM)[0x3f8/8]=0;                  /* edits after VMRUN do not count */
    CHECK(l2exit(0x7c,0,0,0xc0010117u)==NESTED_HOST_POLICY);                 /* host's bit only */
    CHECK(l2exit(0x7c,1,0,0xc0000080u)==NESTED_HOST_POLICY);                 /* EFER write: not its bit */
    CHECK(l2exit(0x7b,0x00700010,0,0)==NESTED_HOST_POLICY);
    CHECK(l2exit(0x7c,0,0,0xc0000080u)==NESTED_RESUME_GUEST_HV && nv_r64(gp(G_VMCB12),NV_EXITCODE)==0x7c);
    CHECK(vmrun(G_VMCB12)==NESTED_RESUME_NESTED);
    CHECK(l2exit(0x7b,0x03f80010,0x1002,0)==NESTED_HOST_POLICY);             /* this VMRUN snapshotted the cleared map */
    gp(G_IOPM)[0x3f8/8]|=(uint8_t)(1u<<(0x3f8&7));
    CHECK(l2exit(0x78,0,0,0)==NESTED_RESUME_GUEST_HV && vmrun(G_VMCB12)==NESTED_RESUME_NESTED);
    CHECK(l2exit(0x7b,0x03f80010,0x1002,0)==NESTED_RESUME_GUEST_HV && nv_r64(gp(G_VMCB12),NV_EXITINFO1)==0x03f80010 &&
          nv_r64(gp(G_VMCB12),NV_EXITINFO2)==0x1002);
    return 0;
}

static int test_events_and_progress(void)
{
    CHECK(enabled());
    nv_w64(gp(G_VMCB12),NV_EVENTINJ,(1u<<31)|(4u<<8)|0x21); nv_w64(gp(G_VMCB12),NV_NRIP,0x1002); /* INT 21h injected */
    CHECK(vmrun(G_VMCB12)==NESTED_RESUME_NESTED && nv_r64(V02,NV_EVENTINJ)==((1u<<31)|(4u<<8)|0x21) && nv_r64(V02,NV_NRIP)==0x1002);
    /* Its delivery hits a composed-table miss: the same event goes in again, with its nRIP. */
    nv_w64(V02,NV_EVENTINJ,0); nv_w64(V02,NV_NRIP,0); nv_w64(V02,NV_EXITINTINFO,(1u<<31)|(4u<<8)|0x21);
    CHECK(l2exit(0x400,0x6|(1ull<<32),0x2000,0)==NESTED_RESUME_NESTED);
    CHECK(nv_r64(V02,NV_EVENTINJ)==((1u<<31)|(4u<<8)|0x21) && nv_r64(V02,NV_NRIP)==0x1002);
    /* Later the nested guest's own INT n is interrupted the same way: it re-executes. */
    nv_w64(V02,NV_EXITINTINFO,0); nv_w64(V02,NV_NRIP,0);
    CHECK(l2exit(0x400,0x14|(1ull<<32),0x1000,1)==NESTED_RESUME_NESTED && nv_r64(V02,NV_EVENTINJ)==0);
    *pte12(G_NCR3,0x6000)=G_DATA|7;
    nv_w64(V02,NV_EXITINTINFO,(1u<<31)|(4u<<8)|0x21);
    CHECK(l2exit(0x400,0x6|(1ull<<32),0x6000,2)==NESTED_RESUME_NESTED && nv_r64(V02,NV_EVENTINJ)==0);
    /* An exception or external interrupt in delivery is put back. */
    *pte12(G_NCR3,0x7000)=G_DATA|7; *pte12(G_NCR3,0x8000)=G_DATA|7; *pte12(G_NCR3,0x9000)=G_DATA|7;
    nv_w64(V02,NV_EXITINTINFO,(1u<<31)|(3u<<8)|(1u<<11)|14|(0x6ull<<32));
    CHECK(l2exit(0x400,0x6|(1ull<<32),0x7000,3)==NESTED_RESUME_NESTED &&
          nv_r64(V02,NV_EVENTINJ)==((1u<<31)|(3u<<8)|(1u<<11)|14|(0x6ull<<32)));
    nv_w64(V02,NV_EXITINTINFO,(1u<<31)|0x30);
    CHECK(l2exit(0x400,0x6|(1ull<<32),0x8000,4)==NESTED_RESUME_NESTED && nv_r64(V02,NV_EVENTINJ)==((1u<<31)|0x30));
    nv_w64(V02,NV_EXITINTINFO,(1u<<31)|(3u<<8)|3);                           /* INT3: re-executes */
    CHECK(l2exit(0x400,0x6|(1ull<<32),0x9000,5)==NESTED_RESUME_NESTED && nv_r64(V02,NV_EVENTINJ)==0);
    nv_w64(V02,NV_EXITINTINFO,0);

    /* Spurious fault: once is resumed with a flush, the same one again stops. */
    CHECK(l2exit(0x400,0x6|(1ull<<32),0x2000,6)==NESTED_RESUME_NESTED && s.last_fault.status==NN_SPURIOUS && V02[NV_TLB_CONTROL]==3);
    CHECK(l2exit(0x400,0x6|(1ull<<32),0x2000,6)==NESTED_STOPPED && s.stop==NESTED_STOP_NPF_REPEAT);
    CHECK(enabled()); CHECK(vmrun(G_VMCB12)==NESTED_RESUME_NESTED);
    CHECK(l2exit(0x400,0x6|(1ull<<32),0x2000,0)==NESTED_RESUME_NESTED);
    CHECK(l2exit(0x400,0x6|(1ull<<32),0x2000,0)==NESTED_RESUME_NESTED);      /* spurious #1 */
    CHECK(l2exit(0x400,0x14|(1ull<<32),0x1000,0)==NESTED_RESUME_NESTED);     /* something else in between */
    CHECK(l2exit(0x400,0x6|(1ull<<32),0x2000,0)==NESTED_RESUME_NESTED);      /* not "twice in a row" */

    /* No progress: one instruction (same RIP, same RCX) keeps faulting. */
    CHECK(enabled());
    for (unsigned i=0;i<=NESTED_NPF_STREAK_LIMIT;++i) *pte12(G_NCR3,0x100000+(uint64_t)i*4096)=G_DATA|7;
    CHECK(vmrun(G_VMCB12)==NESTED_RESUME_NESTED);
    for (unsigned i=0;i<NESTED_NPF_STREAK_LIMIT;++i)
        CHECK(l2exit(0x400,0x4|(1ull<<32),0x100000+(uint64_t)i*4096,9)==NESTED_RESUME_NESTED);
    CHECK(l2exit(0x400,0x4|(1ull<<32),0x100000+(uint64_t)NESTED_NPF_STREAK_LIMIT*4096,9)==NESTED_STOPPED &&
          s.stop==NESTED_STOP_NPF_LIVELOCK);
    /* A string instruction whose count moves is progress. */
    CHECK(enabled());
    for (unsigned i=0;i<=2*NESTED_NPF_STREAK_LIMIT;++i) *pte12(G_NCR3,0x100000+(uint64_t)i*4096)=G_DATA|7;
    CHECK(vmrun(G_VMCB12)==NESTED_RESUME_NESTED);
    for (unsigned i=0;i<=2*NESTED_NPF_STREAK_LIMIT;++i)
        CHECK(l2exit(0x400,0x4|(1ull<<32),0x100000+(uint64_t)i*4096,100000-i)==NESTED_RESUME_NESTED);
    return 0;
}

static int test_flush_rules(void)
{
    CHECK(enabled());
    vmcb12(G_VMCB12B); nv_w64(gp(G_VMCB12B),NV_NCR3,G_NCR3B); nv_w32(gp(G_VMCB12B),NV_ASID,6);
    *pte12(G_NCR3B,0x2000)=G_DATA|7|NN_A|NN_D;
    /* Y = (NCR3B, ASID 6): cache a writable leaf. */
    CHECK(vmrun(G_VMCB12B)==NESTED_RESUME_NESTED && V02[NV_TLB_CONTROL]==3);
    CHECK(l2exit(0x400,0x6|(1ull<<32),0x2000,0)==NESTED_RESUME_NESTED && (leaf02(0x2000)&NN_W));
    const unsigned by=s.binding;
    CHECK(l2exit(0x78,0,0,0)==NESTED_RESUME_GUEST_HV);
    /* X = (NCR3, ASID 5): another binding; switching flushes the nested ASID. */
    CHECK(vmrun(G_VMCB12)==NESTED_RESUME_NESTED && V02[NV_TLB_CONTROL]==3 && s.binding!=by);
    CHECK(l2exit(0x78,0,0,0)==NESTED_RESUME_GUEST_HV);
    CHECK(vmrun(G_VMCB12)==NESTED_RESUME_NESTED && V02[NV_TLB_CONTROL]==0);  /* same again: nothing to flush */
    CHECK(l2exit(0x78,0,0,0)==NESTED_RESUME_GUEST_HV);
    /* The guest hypervisor revokes write in Y, then asks for a TLB flush on an X entry. */
    *pte12(G_NCR3B,0x2000)=G_DATA|5|NN_A|NN_D;
    gp(G_VMCB12)[NV_TLB_CONTROL]=1; V01[NV_TLB_CONTROL]=0;
    CHECK(vmrun(G_VMCB12)==NESTED_RESUME_NESTED && V02[NV_TLB_CONTROL]==3);
    CHECK(V01[NV_TLB_CONTROL]==1);                                           /* its own translations too (01h = all ASIDs) */
    CHECK(!s.npt.b[by].valid || s.npt.b[by].ncr3_12!=G_NCR3B);               /* Y's composition is gone */
    CHECK(l2exit(0x78,0,0,0)==NESTED_RESUME_GUEST_HV);
    gp(G_VMCB12)[NV_TLB_CONTROL]=0;
    /* Back to Y without any flush request: the revoked write must fault to it. */
    CHECK(vmrun(G_VMCB12B)==NESTED_RESUME_NESTED && V02[NV_TLB_CONTROL]==3 && !leaf02(0x2000));
    CHECK(l2exit(0x400,0x6|(1ull<<32),0x2000,0)==NESTED_RESUME_GUEST_HV && nv_r64(gp(G_VMCB12B),NV_EXITCODE)==0x400 &&
          nv_r64(gp(G_VMCB12B),NV_EXITINFO1)==(0x7|(1ull<<32)));
    /* A failed VMRUN does not execute the TLB command (checks come first). */
    CHECK(enabled()); CHECK(vmrun(G_VMCB12)==NESTED_RESUME_NESTED && l2exit(0x400,0x14|(1ull<<32),0x1000,0)==NESTED_RESUME_NESTED);
    CHECK(l2exit(0x78,0,0,0)==NESTED_RESUME_GUEST_HV);
    gp(G_VMCB12)[NV_TLB_CONTROL]=1; nv_w32(gp(G_VMCB12),NV_ASID,0); V01[NV_TLB_CONTROL]=0;
    CHECK(vmrun(G_VMCB12)==NESTED_RESUME_GUEST_HV && s.last_check==NV_BAD_ASID_ZERO && V01[NV_TLB_CONTROL]==0 && s.npt.b[s.binding].valid);
    /* New ASID12 for the same nCR3 (the "fresh ASID" flush idiom): flush, empty composition. */
    gp(G_VMCB12)[NV_TLB_CONTROL]=0; nv_w32(gp(G_VMCB12),NV_ASID,9);
    CHECK(vmrun(G_VMCB12)==NESTED_RESUME_NESTED && V02[NV_TLB_CONTROL]==3 && !leaf02(0x1000));
    CHECK(l2exit(0x400,0x14|(1ull<<32),0x1000,0)==NESTED_RESUME_NESTED && l2exit(0x78,0,0,0)==NESTED_RESUME_GUEST_HV);
    /* INVLPGA: ASID 0 is its own space; another ASID drops that composition. */
    V01[NV_TLB_CONTROL]=0; at_insn(0x1000);
    CHECK(nested_svm_insn(&s,0x7a,0)==NESTED_RESUME_GUEST_HV && V01[NV_TLB_CONTROL]==1 && s.npt.b[s.binding].valid);
    V01[NV_TLB_CONTROL]=0; at_insn(0x1000);
    CHECK(nested_svm_insn(&s,0x7a,0xffffffff00000007ull)==NESTED_RESUME_GUEST_HV && s.npt.b[s.binding].valid && V01[NV_TLB_CONTROL]==0);
    at_insn(0x1000);
    CHECK(nested_svm_insn(&s,0x7a,9)==NESTED_RESUME_GUEST_HV && !s.npt.b[s.binding].valid);
    CHECK(vmrun(G_VMCB12)==NESTED_RESUME_NESTED && V02[NV_TLB_CONTROL]==3 && !leaf02(0x1000));
    CHECK(l2exit(0x400,0x14|(1ull<<32),0x1000,0)==NESTED_RESUME_NESTED && l2exit(0x78,0,0,0)==NESTED_RESUME_GUEST_HV);
    /* Leaving SVM drops everything and reopens GIF. */
    CHECK(s.gif==0 && nested_svm_efer_write(&s,0xd01) && !s.svme && s.gif==1 && !s.npt.b[0].valid && !s.npt.b[1].valid);
    CHECK(vmrun(G_VMCB12)==NESTED_FAULTED && s.last_vector==6);
    CHECK(nested_svm_exit(&s,0)==NESTED_STOPPED && s.stop==NESTED_STOP_MISUSE);
    return 0;
}

int main(void)
{
    if (test_admission() || test_instructions() || test_vmrun_refusal_and_validation() ||
        test_entry_and_reflection() || test_host_owned() || test_events_and_progress() || test_flush_rules()) return 1;
    printf("nested SVM session: admission, MSRs, instructions, VMRUN, reflection, host-owned exits, flush rules PASS\n");
    return 0;
}
