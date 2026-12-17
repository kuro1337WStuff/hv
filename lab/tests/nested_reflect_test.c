/* Host contract test for firmware/nested_reflect.h: the exit-ownership
 * decision per EXITCODE and per VMCB12 intercept bit, plus the MSRPM and
 * IOPM lookups. No VM, SVM or privileged instruction. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../../firmware/nested_reflect.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)

/* Named anchors transcribed from APM Vol. 2 Appendix B (vector, bit) and
 * Appendix C (EXITCODE); independent of the arithmetic in the header. */
static const struct { uint64_t code; unsigned word, bit; const char *name; } anchors[]={
    {0x00,0,0,"CR0 read"},{0x08,0,8,"CR8 read"},{0x0f,0,15,"CR15 read"},
    {0x10,0,16,"CR0 write"},{0x14,0,20,"CR4 write"},{0x18,0,24,"CR8 write"},{0x1f,0,31,"CR15 write"},
    {0x20,1,0,"DR0 read"},{0x27,1,7,"DR7 read"},{0x30,1,16,"DR0 write"},{0x37,1,23,"DR7 write"},{0x3f,1,31,"DR15 write"},
    {0x40,2,0,"#DE"},{0x41,2,1,"#DB"},{0x46,2,6,"#UD"},{0x4d,2,13,"#GP"},{0x4e,2,14,"#PF"},{0x5f,2,31,"vector 31"},
    {0x64,3,4,"VINTR"},{0x65,3,5,"CR0_SEL_WRITE"},{0x66,3,6,"IDTR read"},{0x69,3,9,"TR read"},
    {0x6a,3,10,"IDTR write"},{0x6d,3,13,"TR write"},{0x6e,3,14,"RDTSC"},{0x6f,3,15,"RDPMC"},
    {0x70,3,16,"PUSHF"},{0x71,3,17,"POPF"},{0x72,3,18,"CPUID"},{0x73,3,19,"RSM"},{0x74,3,20,"IRET"},
    {0x75,3,21,"SWINT"},{0x76,3,22,"INVD"},{0x77,3,23,"PAUSE"},{0x78,3,24,"HLT"},{0x79,3,25,"INVLPG"},
    {0x7a,3,26,"INVLPGA"},{0x7b,3,27,"IOIO"},{0x7c,3,28,"MSR"},{0x7d,3,29,"TASK_SWITCH"},
    {0x7e,3,30,"FERR_FREEZE"},{0x7f,3,31,"SHUTDOWN"},
    {0x80,4,0,"VMRUN"},{0x81,4,1,"VMMCALL"},{0x82,4,2,"VMLOAD"},{0x83,4,3,"VMSAVE"},{0x84,4,4,"STGI"},
    {0x85,4,5,"CLGI"},{0x86,4,6,"SKINIT"},{0x87,4,7,"RDTSCP"},{0x88,4,8,"ICEBP"},{0x89,4,9,"WBINVD"},
    {0x8a,4,10,"MONITOR"},{0x8b,4,11,"MWAIT"},{0x8c,4,12,"MWAIT_CONDITIONAL"},{0x8d,4,13,"XSETBV"},
    {0x8e,4,14,"RDPRU"},{0x8f,4,15,"EFER_WRITE_TRAP"},{0x90,4,16,"CR0_WRITE_TRAP"},
    {0x93,4,19,"CR3_WRITE_TRAP"},{0x94,4,20,"CR4_WRITE_TRAP"},{0x9f,4,31,"CR15_WRITE_TRAP"},
    {0xa0,5,0,"INVLPGB"},{0xa1,5,1,"INVLPGB_ILLEGAL"},{0xa2,5,2,"INVPCID"},{0xa3,5,3,"MCOMMIT"},
    {0xa4,5,4,"TLBSYNC"},{0xa5,5,5,"BUSLOCK"},{0xa6,5,6,"IDLE_HLT"}
};

static uint8_t msrpm[8192], iopm[12288];

static NestedOwner own(uint64_t code, const uint32_t i[6]) { return nested_exit_owner(code,0,i,NULL,NULL,0); }

/* What the host does with an exit the guest hypervisor did not ask for. */
static NestedOwner host_owner(uint64_t code)
{
    if (code>=0x40 && code<0x60) return NESTED_OWNER_HOST_REINJECT;
    if (code==0x7a || code==0x80 || code==0x82 || code==0x83 || code==0x84 || code==0x85 || code==0x86)
        return NESTED_OWNER_STOP_SVM_INSN;
    if (code==0x7f) return NESTED_OWNER_STOP_SHUTDOWN;
    return NESTED_OWNER_HOST_POLICY;
}

int main(void)
{
    unsigned word, bit;
    uint32_t none[6]={0,0,0,0,0,0}, all[6];
    memset(all,0xff,sizeof(all));
    memset(msrpm,0xff,sizeof(msrpm)); memset(iopm,0xff,sizeof(iopm));

    for (unsigned n=0;n<sizeof(anchors)/sizeof(anchors[0]);++n) {
        word=bit=99;
        CHECK(nested_exit_intercept(anchors[n].code,&word,&bit));
        if (word!=anchors[n].word || bit!=anchors[n].bit) { fprintf(stderr,"anchor %s\n",anchors[n].name); return 1; }
    }
    /* Codes without an intercept bit, and the fixed precedence rows: no
     * VMCB12 request changes them. */
    static const uint64_t unknown[]={0xa7,0xff,0x100,0x3ff,0x401,0x402,0x403,0x404,0x407,0x1000,~0ull-1};
    for (unsigned n=0;n<sizeof(unknown)/sizeof(unknown[0]);++n) {
        word=bit=99;
        CHECK(!nested_exit_intercept(unknown[n],&word,&bit) && word==99 && bit==99);
        CHECK(own(unknown[n],all)==NESTED_OWNER_STOP_UNKNOWN && own(unknown[n],none)==NESTED_OWNER_STOP_UNKNOWN);
    }
    CHECK(own(~0ull,all)==NESTED_OWNER_STOP_INVALID && own(~0ull,none)==NESTED_OWNER_STOP_INVALID);
    CHECK(own(0x400,all)==NESTED_OWNER_NPF && own(0x400,none)==NESTED_OWNER_NPF);
    for (uint64_t c=0x60;c<=0x63;++c)
        CHECK(own(c,all)==NESTED_OWNER_HOST_EVENT && own(c,none)==NESTED_OWNER_HOST_EVENT);

    /* Per intercept bit: with exactly one VMCB12 bit set, exactly the one
     * EXITCODE of that bit is reflected and every other code is host-owned
     * with its host disposition. 6 x 32 bits against all 0xA7 codes. */
    unsigned reflected=0;
    for (unsigned w=0;w<6;++w) for (unsigned b=0;b<32;++b) {
        uint32_t one[6]={0,0,0,0,0,0};
        one[w]=1u<<b;
        unsigned hits=0;
        for (uint64_t c=0;c<=0xa6;++c) {
            NestedOwner o=nested_exit_owner(c,0x10,one,msrpm,iopm,0x10);
            if (c>=0x60 && c<=0x63) { CHECK(o==NESTED_OWNER_HOST_EVENT); continue; }
            unsigned cw, cb;
            CHECK(nested_exit_intercept(c,&cw,&cb));
            if (cw==w && cb==b) { CHECK(o==NESTED_OWNER_REFLECT); ++hits; }
            else CHECK(o==host_owner(c));
        }
        /* Vector 3 bits 0..3 are the physical events; vector 5 bits 7..31 are reserved. */
        CHECK(hits==((w==3 && b<4) || (w==5 && b>6) ? 0u : 1u));
        reflected+=hits;
    }
    CHECK(reflected==0xa7-4);
    /* Per EXITCODE: everything requested reflects, nothing requested does not. */
    for (uint64_t c=0;c<=0xa6;++c) {
        if (c>=0x60 && c<=0x63) continue;
        CHECK(nested_exit_owner(c,0x10,all,msrpm,iopm,0x10)==NESTED_OWNER_REFLECT);
        CHECK(nested_exit_owner(c,0x10,none,msrpm,iopm,0x10)==host_owner(c));
    }

    /* MSR exits: MSR_PROT alone is not enough; the map bit of (MSR, direction) decides. */
    uint32_t prot[6]={0,0,0,(1u<<27)|(1u<<28),0,0};
    memset(msrpm,0,sizeof(msrpm));
    CHECK(nested_exit_owner(0x7c,0,prot,msrpm,iopm,0xc0000080u)==NESTED_OWNER_HOST_POLICY);
    CHECK(nested_exit_owner(0x7c,0,prot,NULL,iopm,0xc0000080u)==NESTED_OWNER_HOST_POLICY);
    msrpm[0x800+(0x80*2)/8]|=1u<<((0x80*2)&7);                 /* EFER read */
    CHECK(nested_exit_owner(0x7c,0,prot,msrpm,iopm,0xc0000080u)==NESTED_OWNER_REFLECT);
    CHECK(nested_exit_owner(0x7c,1,prot,msrpm,iopm,0xc0000080u)==NESTED_OWNER_HOST_POLICY);
    CHECK(nested_exit_owner(0x7c,0,prot,msrpm,iopm,0xc0000081u)==NESTED_OWNER_HOST_POLICY);
    CHECK(nested_exit_owner(0x7c,0,prot,msrpm,iopm,0x80u)==NESTED_OWNER_HOST_POLICY); /* other range */
    memset(msrpm,0,sizeof(msrpm));
    msrpm[0x1000+(0x117*2+1)/8]|=1u<<((0x117*2+1)&7);          /* VM_HSAVE_PA write */
    CHECK(nested_msrpm_intercepts(msrpm,0xc0010117u,1) && !nested_msrpm_intercepts(msrpm,0xc0010117u,0));
    msrpm[(0x1fff*2+1)/8]|=0x80;                               /* last MSR of range 1, write */
    CHECK(nested_msrpm_intercepts(msrpm,0x1fff,1) && !nested_msrpm_intercepts(msrpm,0x1fff,0) &&
          !nested_msrpm_intercepts(msrpm,0xc0000000u,0));
    /* Outside the three ranges every access intercepts (APM 15.11). */
    CHECK(nested_msrpm_intercepts(msrpm,0x2000,0) && nested_msrpm_intercepts(msrpm,0x40000000u,1) &&
          nested_msrpm_intercepts(msrpm,0xc0002000u,0) && nested_msrpm_intercepts(msrpm,0xc0012000u,1));
    CHECK(nested_exit_owner(0x7c,0,prot,msrpm,iopm,0x40000000u)==NESTED_OWNER_REFLECT);
    CHECK(nested_exit_owner(0x7c,0,none,msrpm,iopm,0x40000000u)==NESTED_OWNER_HOST_POLICY); /* MSR_PROT clear */

    /* IOIO exits: any touched port bit; operand size from EXITINFO1 bits 4..6. */
    memset(iopm,0,sizeof(iopm));
    #define IO(port,szbit) (((uint64_t)(port)<<16)|(szbit))
    CHECK(nested_exit_owner(0x7b,IO(0x3f8,0x10),prot,msrpm,iopm,0)==NESTED_OWNER_HOST_POLICY);
    CHECK(nested_exit_owner(0x7b,IO(0x3f8,0x10),prot,msrpm,NULL,0)==NESTED_OWNER_HOST_POLICY);
    iopm[0x3f8/8]|=1u<<(0x3f8&7);
    CHECK(nested_exit_owner(0x7b,IO(0x3f8,0x10),prot,msrpm,iopm,0)==NESTED_OWNER_REFLECT);
    CHECK(nested_exit_owner(0x7b,IO(0x3f9,0x10),prot,msrpm,iopm,0)==NESTED_OWNER_HOST_POLICY);
    CHECK(nested_exit_owner(0x7b,IO(0x3f7,0x10),prot,msrpm,iopm,0)==NESTED_OWNER_HOST_POLICY);
    CHECK(nested_exit_owner(0x7b,IO(0x3f7,0x20),prot,msrpm,iopm,0)==NESTED_OWNER_REFLECT);  /* word spans 3F8h */
    CHECK(nested_exit_owner(0x7b,IO(0x3f5,0x40),prot,msrpm,iopm,0)==NESTED_OWNER_REFLECT);  /* dword spans 3F8h */
    CHECK(nested_exit_owner(0x7b,IO(0x3f4,0x40),prot,msrpm,iopm,0)==NESTED_OWNER_HOST_POLICY);
    CHECK(nested_exit_owner(0x7b,IO(0x3f8,0x10),none,msrpm,iopm,0)==NESTED_OWNER_HOST_POLICY); /* IOIO_PROT clear */
    memset(iopm,0,sizeof(iopm));
    iopm[0x10000/8]|=1;                                         /* first bit past port FFFFh */
    CHECK(nested_iopm_intercepts(iopm,IO(0xffff,0x20)) && !nested_iopm_intercepts(iopm,IO(0xffff,0x10)));

    printf("nested reflection: %u anchors, 192 intercept bits x 167 exit codes, MSRPM/IOPM PASS\n",
           (unsigned)(sizeof(anchors)/sizeof(anchors[0])));
    return 0;
}
