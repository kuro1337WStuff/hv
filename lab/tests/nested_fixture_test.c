/** @file Host-only exit traces for the isolated nested profile (APM vol. 2
 * ch. 15). Link with nf_nested_guest.obj from build.cmd l1-nested-svm. The
 * blob is input data only: no guest instruction or hardware access here. */
#include <stdio.h>
#include <string.h>
#include "../../firmware/nested_fixture.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n%s",__LINE__,#x,logbuf); return 1; } } while (0)
extern const uint8_t NfStart[], NfEnd[], NfUd[], NfTrap[];
#define OFFSET(label) ((uintptr_t)(label)-(uintptr_t)NfStart)
#define HBASE 0x40000000ull
#define V01 nf_page(&f,NF_VMCB01)
#define V02 nf_page(&f,NF_VMCB02)
#define RAM nf_page(&f,NF_RAM)
#define V12 (RAM+0x8000)
#define GPR ((uint64_t *)nf_page(&f,NF_GPR))
static _Alignas(4096) uint8_t arena[NF_PAGES*NV_PAGE];
static NestedFixture f;
static const NestedFixtureHost host={1,1,1,1,0,48,8,0x0007040600070406ull};
static char logbuf[8192];
static size_t used;

static void capture(void *ctx, char c)
{
    char *out=(char *)ctx;
    if (used<sizeof(logbuf)-1) { out[used++]=c; out[used]=0; }
}

static int boot(const NestedFixtureHost *h, uint64_t base_pa)
{
    used=0; logbuf[0]=0;
    return nested_fixture_build(&f,arena,base_pa,h,NfStart,OFFSET(NfEnd),OFFSET(NfUd),
                                OFFSET(NfTrap),capture,logbuf);
}

/* Supply one processor result at the boundary between entry and dispatch. */
static int step(uint64_t code, uint64_t info1, uint64_t info2, unsigned length)
{
    uint8_t *v=nested_fixture_prepare(&f);
    nv_w64(v,NV_EXITCODE,code);
    nv_w64(v,NV_EXITINFO1,info1); nv_w64(v,NV_EXITINFO2,info2);
    nv_w64(v,NV_NRIP,nv_r64(v,NV_RIP)+length);
    return nested_fixture_exit(&f);
}

static int insn(unsigned code) { return step(code,0,0,3); }
static int msr(unsigned id, int write, uint32_t value)
{
    GPR[1]=id; GPR[2]=0; nv_w64(V01,NV_RAX,value);
    return step(0x7c,write,0,2);
}

static int layout(void)
{
    CHECK(boot(&host,HBASE) && f.svm.admitted);
    CHECK(!memcmp(RAM+NF_G_CODE,NfStart,OFFSET(NfEnd)));
    CHECK(nv_r16(RAM,NF_G_IDT+6*16)==NF_G_CODE+OFFSET(NfUd));
    CHECK(nv_r16(RAM,NF_G_IDT+13*16)==NF_G_CODE+OFFSET(NfTrap));
    CHECK(nv_r64(V01,NV_RIP)==NF_G_CODE && nv_r64(V01,NV_RSP)==NF_G_RSP);
    CHECK(nv_r64(V01,NV_NCR3)==nf_pa(&f,NF_NPT01));
    CHECK(nv_r64(V01,NV_IOPM_PA)==nf_pa(&f,NF_IOPM01));
    CHECK(nv_r64(V01,NV_MSRPM_PA)==nf_pa(&f,NF_MSRPM01));
    for (unsigned i=0;i<NV_IOPM_BYTES+NV_MSRPM_BYTES;++i) CHECK(nf_page(&f,NF_IOPM01)[i]==0xff);
    const NestedNptEnv *env=&f.svm.w.env;
    CHECK(nested_npt01_walk(env,NF_G_CODE,0,1).status==NN01_OK);
    CHECK(nested_npt01_walk(env,NF_G_CODE,1,0).status==NN01_DENIED);
    CHECK(nested_npt01_walk(env,0x10000,1,1).status==NN01_OK);
    CHECK(nested_npt01_walk(env,0x11000,0,1).status==NN01_DENIED);
    CHECK(nested_guest_ptr(env,0x3ffff,1,NULL)==RAM+0x3ffff);
    CHECK(!nested_guest_ptr(env,0x40000,0,NULL));
    CHECK(!nested_fixture_mem(&f,nf_pa(&f,NF_NPT01),NN_MEM_GUEST_FRAME));
    CHECK(!nested_fixture_mem(&f,nf_pa(&f,NF_RAM),NN_MEM_NPT01_TABLE));
    CHECK(!nested_fixture_build(&f,arena,HBASE,&host,NfStart,4097,0,0,capture,logbuf));
    CHECK(!nested_fixture_build(&f,arena,HBASE,&host,NfStart,8,8,0,capture,logbuf));
    CHECK(!nested_fixture_build(&f,arena,HBASE,&host,NfStart,8,0,8,capture,logbuf));
    CHECK(!boot(&host,HBASE+1) && !boot(&host,(1ull<<48)-NV_PAGE));
    NestedFixtureHost h=host;
    h.np=0; CHECK(!boot(&h,HBASE));
    h=host; h.nrips=0; CHECK(!boot(&h,HBASE));
    h=host; h.nxe=0; CHECK(!boot(&h,HBASE));
    h=host; h.la57=1; CHECK(!boot(&h,HBASE));
    h=host; h.pa_bits=31; CHECK(!boot(&h,HBASE));
    h.pa_bits=53; CHECK(!boot(&h,HBASE));
    h=host; h.nasid=1; CHECK(!boot(&h,HBASE));
    h.nasid=2; CHECK(boot(&h,HBASE) && !f.svm.admitted);
    nv_w64(V01,NV_RAX,0x80000001u); CHECK(step(0x72,0,0,2) && !(GPR[1]&4));
    nv_w64(V01,NV_RAX,0x8000000au); CHECK(step(0x72,0,0,2) && !GPR[2] && !GPR[0]);
    CHECK(msr(NESTED_MSR_EFER,1,(uint32_t)nv_r64(V01,NV_EFER)) && f.gp==1 && !f.svm.svme);
    return 0;
}

/* Guest-physical test image as written by the guest hypervisor: one mapped
 * nested code page, no data page, ASID zero for the invalid-entry control. */
static void image(void)
{
    nv_w64(RAM,0xa000,0xb007); nv_w64(RAM,0xb000,0xc007); nv_w64(RAM,0xc000,0xd007);
    nv_w64(RAM,0xd008,0x10005);
    nv_w32(V12,NV_INTERCEPT_3,1u<<24); nv_w32(V12,NV_INTERCEPT_4,NV_I4_VMRUN);
    nv_w64(V12,NV_INT_CTL,NV_INT_V_INTR_MASKING);
    nv_w64(V12,NV_NP,1); nv_w64(V12,NV_NCR3,0xa000);
    for (unsigned off=NV_ES;off<=NV_DS;off+=16) {
        nv_w32(V12,off,off==NV_CS ? 0x9b0000 : 0x930000); nv_w32(V12,off+4,0xffff);
    }
    nv_w64(V12,NV_EFER,NV_EFER_SVME); nv_w64(V12,NV_CR0,0x10);
    nv_w64(V12,NV_DR7,0x400); nv_w64(V12,NV_DR6,0xffff0ff0);
    nv_w64(V12,NV_RFLAGS,2); nv_w64(V12,NV_RIP,0x1000);
    nv_w64(V12,NV_RSP,0xff0); nv_w64(V12,NV_G_PAT,host.pat);
    nv_w64(V01,NV_RAX,0x8000);
}

/* Replay the intended control sequence. Vary one observation at a time so
 * the host verdict cannot pass on totals or the guest signature alone. */
enum { GOOD, WRONG_UD, WRONG_INVALID, WRONG_HLT, WRONG_SERIAL };
static int trace(unsigned variant)
{
    CHECK(boot(&host,HBASE));
    nv_w64(V01,NV_RAX,0x8000);
    CHECK(insn(variant==WRONG_UD ? 0x82 : 0x80));
    CHECK(nv_r64(V01,NV_EVENTINJ)==0x80000306 && nv_r64(V01,NV_RIP)==NF_G_CODE);
    nv_w64(V01,NV_RIP,NF_G_CODE+3); /* #UD handler advances its return address */
    nv_w64(V01,NV_RAX,0x80000001u); CHECK(step(0x72,0,0,2) && (GPR[1]&4));
    CHECK(!nv_r64(V01,NV_EVENTINJ));
    nv_w64(V01,NV_RAX,0x8000000au); CHECK(step(0x72,0,0,2) && GPR[2]==9 && GPR[0]==16);
    CHECK(msr(NESTED_MSR_EFER,0,0) && !(nv_r64(V01,NV_RAX)&NV_EFER_SVME));
    CHECK(msr(NESTED_MSR_EFER,1,(uint32_t)(nv_r64(V01,NV_RAX)|NV_EFER_SVME)) && f.svm.svme);
    CHECK(msr(NESTED_MSR_HSAVE_PA,1,0x9000));
    CHECK(msr(NESTED_MSR_HSAVE_PA,0,0) && nv_r64(V01,NV_RAX)==0x9000);
    CHECK(insn(0x86) && nv_r64(V01,NV_EVENTINJ)==0x80000306);
    nv_w64(V01,NV_RIP,nv_r64(V01,NV_RIP)+3);
    image();
    if (variant==WRONG_INVALID) nv_w64(V12,NV_EFER,0);
    CHECK(insn(0x85) && !f.svm.gif && insn(0x80));
    CHECK(nv_r64(V12,NV_EXITCODE)==NV_EXIT_INVALID && !f.svm.in_guest && !f.svm.vmruns);
    CHECK(insn(0x84) && f.svm.gif);
    nv_w64(V12,NV_EFER,NV_EFER_SVME); nv_w32(V12,NV_ASID,1); nv_w64(V12,NV_EXITCODE,0);
    CHECK(insn(0x83) && insn(0x82) && insn(0x85));
    const uint64_t resume=nv_r64(V01,NV_RIP)+3;
    CHECK(insn(0x80) && f.svm.in_guest && nv_r32(V02,NV_ASID)==2);
    CHECK((nv_r32(V02,NV_INTERCEPT_3)&NV_MANDATORY_3)==NV_MANDATORY_3);
    CHECK(step(0x400,0x100000014ull,0x1000,0) && f.svm.in_guest && f.svm.npt.fills==1);
    CHECK((f.svm.last_fault.leaf&(NN_ADDR|NN_W|NN_NX))==nf_pa(&f,NF_RAM+16));
    nv_w64(V02,NV_RIP,0x1003); nv_w64(V02,NV_RAX,variant==WRONG_HLT ? 0 : 0x4c32);
    CHECK(step(0x78,0,0,1) && !f.svm.in_guest && !f.svm.gif);
    CHECK(nv_r64(V12,NV_EXITCODE)==0x78 && nv_r64(V12,NV_NRIP)==0x1004);
    CHECK(nv_r64(V01,NV_RIP)==resume && nv_r64(V01,NV_RAX)==0x8000);
    CHECK(insn(0x84)); GPR[1]=1; CHECK(insn(0x7a));
    nv_w64(V12,NV_RIP,0x1004); nv_w64(V12,NV_RAX,0x4c32);
    CHECK(insn(0x85) && insn(0x80) && f.svm.in_guest && V02[NV_TLB_CONTROL]);
    CHECK(step(0x400,0x100000014ull,0x1004,0) && f.svm.in_guest);
    CHECK(step(0x400,0x100000006ull,0x2000,0) && !f.svm.in_guest);
    CHECK(nv_r64(V12,NV_EXITCODE)==0x400 && nv_r64(V12,NV_EXITINFO1)==0x100000006ull);
    CHECK(nv_r64(V12,NV_EXITINFO2)==0x2000 && nv_r64(V12,NV_RIP)==0x1004);
    CHECK(insn(0x84)); nv_w64(RAM,0xd010,0x11007);
    CHECK(insn(0x85) && insn(0x80) && f.svm.in_guest);
    CHECK(step(0x400,0x100000006ull,0x2000,0) && f.svm.in_guest);
    CHECK((f.svm.last_fault.leaf&(NN_ADDR|NN_W|NN_NX))==(nf_pa(&f,NF_RAM+17)|NN_W|NN_NX));
    CHECK((nv_r64(RAM,0xd010)&0x60)==0x60);
    nv_w64(V02,NV_RIP,0x1007);
    CHECK(step(0x78,0,0,1) && !f.svm.in_guest && insn(0x84));
    const char *line=variant==WRONG_SERIAL ? "NESTED:FIXTURE:FAIL\r\n" : "NESTED:FIXTURE:PASS\r\n";
    while (*line) {
        nv_w64(V01,NV_RAX,(uint8_t)*line++);
        CHECK(step(0x7b,0x3f80010,nv_r64(V01,NV_RIP)+1,1));
    }
    nv_w64(V01,NV_RAX,0x50415353); CHECK(!step(0x78,0,0,1));
    CHECK(nested_fixture_done(&f)==(variant==GOOD));
    if (variant==GOOD) {
        CHECK(strstr(logbuf,"HV:NESTED:FAULT:VEC=0000000000000006:EXIT=0000000000000080"));
        CHECK(strstr(logbuf,"HV:NESTED:REFLECT:EXIT=FFFFFFFFFFFFFFFF:CHECK=000000000000000F"));
        CHECK(strstr(logbuf,"HV:NESTED:REFLECT:EXIT=0000000000000078"));
        CHECK(strstr(logbuf,"NESTED:FIXTURE:PASS\r\nHV:NESTED:DONE:PASS"));
    } else CHECK(strstr(logbuf,"HV:NESTED:DONE:FAIL"));
    return 0;
}

static int refusals(void)
{
    CHECK(boot(&host,HBASE));
    CHECK(msr(NESTED_MSR_VM_CR,1,0x20) && f.gp==1 && nv_r64(V01,NV_EVENTINJ)==0x80000b0d);
    CHECK(msr(NESTED_MSR_EFER,1,(uint32_t)nv_r64(V01,NV_EFER)));
    nv_w64(V01,NV_RAX,0x40000); CHECK(insn(0x80) && f.gp==2 && !f.svm.in_guest);
    nv_w64(nf_page(&f,NF_NPT01+3),8*8,nf_pa(&f,NF_VMCB02)|7);
    nv_w64(V01,NV_RAX,0x8000); CHECK(insn(0x80) && f.gp==3 && f.svm.refused==2);
    CHECK(!msr(0x123,0,0) && strstr(logbuf,"HV:NESTED:STOP:L1") && !strcmp(f.stop,"MSR"));
    CHECK(boot(&host,HBASE) && !msr(NESTED_MSR_EFER,1,0) && !strcmp(f.stop,"EFER BITS"));
    CHECK(boot(&host,HBASE) && !step(0x7b,0x3f80011,0,1) && !strcmp(f.stop,"IO"));
    CHECK(boot(&host,HBASE) && !step(0x7b,0x3f80020,0,1) && !strcmp(f.stop,"IO"));
    CHECK(boot(&host,HBASE) && !step(0x7b,0x3f90010,0,1) && !strcmp(f.stop,"IO"));
    CHECK(boot(&host,HBASE)); nv_w64(V01,NV_EXITINTINFO,0x80000306);
    CHECK(!step(0x72,0,0,2) && !strcmp(f.stop,"INTERRUPTED EVENT"));
    CHECK(boot(&host,HBASE)); image(); nv_w32(V12,NV_ASID,1);
    CHECK(msr(NESTED_MSR_EFER,1,(uint32_t)nv_r64(V01,NV_EFER)));
    nv_w64(V01,NV_RAX,0x8000); CHECK(insn(0x80) && f.svm.in_guest);
    nv_w64(nf_page(&f,NF_NPT01+3),16*8,nf_pa(&f,NF_HOSTSAVE)|7);
    CHECK(!step(0x400,0x100000014ull,0x1000,0) && f.svm.stop==NESTED_STOP_NPT01_TERMINAL);
    CHECK(!f.svm.reflected && !f.svm.npt.fills && !nv_r64(V12,NV_EXITCODE));
    CHECK(strstr(logbuf,"HV:NESTED:STOP:L2") && !nested_fixture_done(&f));
    return 0;
}

int main(void)
{
    if (layout() || refusals()) return 1;
    for (unsigned i=GOOD;i<=WRONG_SERIAL;++i) if (trace(i)) return 1;
    puts("nested_fixture PASS (host exit traces; linked guest blob not executed)");
    return 0;
}
