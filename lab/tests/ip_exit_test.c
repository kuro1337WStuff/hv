/* Host test of firmware/ip_exit.h. After each call the whole VMCB is compared with one
 * changed by hand, so a field too many is found as well. Offsets and bits are written
 * here from AMD APM vol. 2 (24593 Rev. 3.46), physical pp. 1017 and 1244-1249.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_exit_test.c */
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_exit.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)
static __declspec(align(4096)) uint8_t vmcb[4096], want[4096];
static void w(unsigned at, uint64_t v, unsigned bytes) { memcpy(want+at,&v,bytes); }
static int same(void) { return !memcmp(vmcb,want,sizeof vmcb); }

/* A guest at `rip`; every other byte holds a pattern that has to survive. */
static void guest(int code64, uint64_t rip, uint64_t flags)
{
    for (unsigned i=0;i<sizeof want;++i) want[i]=(uint8_t)(i*5+1);
    w(0x088,0x7fffffff,4);                      /* EXITINTINFO without V */
    w(0x410,code64?0x0a9b0038:0x0c9b0038,4);    /* CS: L = 1, or D = 1 */
    w(0x4d0,0x1d01,8); w(0x578,rip,8); w(0x570,flags,8);
    w(0x068,3,4); w(0x568,0xffff0ff5u,8); w(0x560,0x2400,8); w(0x0a8,0,8);
    memcpy(vmcb,want,sizeof vmcb);
}

static int check_done(void)
{
    const uint64_t high=UINT64_C(0xfffff80012345678);
    guest(1,high,0x10246);                      /* RF set, TF clear */
    CHECK(!ip_exit_done(vmcb,high+3,0));
    w(0x578,high+3,8); w(0x570,0x246,8); w(0x068,2,4);
    CHECK(same());
    guest(1,high,0x10346);                      /* TF */
    CHECK(!ip_exit_done(vmcb,high+15,0));
    w(0x578,high+15,8); w(0x570,0x346,8); w(0x068,2,4);
    w(0x568,0xffff4ff0u,8); w(0x560,0x400,8); w(0x0a8,0x80000301u,8);
    CHECK(same());
    guest(1,high,0x346);                        /* TF with BTF: no trap */
    CHECK(!ip_exit_done(vmcb,high+2,1));
    w(0x578,high+2,8); w(0x068,2,4);
    CHECK(same());
    /* 32-bit code: the pointer wraps, whether nRIP was saved as 0 or as 2^32. */
    for (unsigned i=0;i<2;++i) {
        guest(0,0xfffffffeu,0x246);
        CHECK(!ip_exit_done(vmcb,i?UINT64_C(0x100000000):0,0));
        w(0x578,0,8); w(0x068,2,4);
        CHECK(same());
    }
    return 0;
}

static int check_refusals(void)
{
    static const int64_t off[]={0,16,-1};
    for (unsigned i=0;i<3;++i) {
        guest(1,0x5000,0x346);
        const char *stop=ip_exit_done(vmcb,(uint64_t)(0x5000+off[i]),0);
        CHECK(stop && !strcmp(stop,"EXIT NEXT RIP") && same());
    }
    guest(1,0xfffffffeu,0x246);                 /* 64-bit code does not wrap at 2^32 */
    CHECK(ip_exit_done(vmcb,0,0) && same());
    guest(1,0x5000,0x346); w(0x088,0x80000000u,4); memcpy(vmcb,want,sizeof vmcb);
    const char *a=ip_exit_done(vmcb,0x5002,0), *b=ip_exit_fault(vmcb,IP_EVENT_UD);
    CHECK(a && b && !strcmp(a,"EXIT DURING DELIVERY") && !strcmp(b,"EXIT DURING DELIVERY") && same());
    return 0;
}

static int check_fault_and_begin(void)
{
    guest(1,0x5000,0x10346);
    CHECK(!ip_exit_fault(vmcb,IP_EVENT_GP0));
    w(0x0a8,0x80000b0du,8); CHECK(same());      /* V, EV, type 3, vector 13, code 0 */
    ip_exit_begin(vmcb);
    w(0x0a8,0,8); w(0x05c,0,1); CHECK(same());  /* 05Dh, ALLOW_LARGER_RAP, survives */
    CHECK(!ip_exit_fault(vmcb,IP_EVENT_UD));
    w(0x0a8,0x80000306u,8); CHECK(same());      /* no error code */
    return 0;
}

static int check_svm(void)
{
    for (int unlocked=0;unlocked<2;++unlocked) for (uint64_t code=0;code<0x500;++code) {
        const int five=code==0x7a || code==0x80 || code==0x82 || code==0x83 || code==0x85;
        const IpSvmAnswer expect=five ? IpSvmUd :
            code==0x84 ? (unlocked?IpSvmNop:IpSvmUd) : code==0x86 ? (unlocked?IpSvmSkinit:IpSvmUd) : IpSvmNone;
        CHECK(ip_exit_svm(code,unlocked)==expect);
    }
    return 0;
}

int main(void)
{
    if (check_done() || check_refusals() || check_fault_and_begin() || check_svm()) return 1;
    puts("ip_exit: completion, faults, refusals and SVM answers passed");
    return 0;
}
