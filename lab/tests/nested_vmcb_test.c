/* Host contract test for firmware/nested_vmcb.h: the VMRUN consistency
 * checks on a VMCB12 image (one valid image per mode, one mutation per
 * check), the VMCB12 -> VMCB02 merge rules, the saved guest-hypervisor
 * state and the #VMEXIT copy-back. No VM, SVM or privileged instruction. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../../firmware/nested_vmcb.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)

static const NestedCaps caps={
    .guest_pa_bits=32, .flush_by_asid=1, .page1gb=0, .asid02=2, .guest_nasid=16,
    .efer_valid=0x1d01, .cr4_valid=0x6ff
};
#define L1_CR0 0x80010033ull /* guest hypervisor paging on */

static _Alignas(4096) uint8_t v12[4096], v01[4096], v02[4096], guest[4096];

static void w16(uint8_t *p, unsigned off, uint16_t v) { memcpy(p+off,&v,2); }

/* A real-mode nested guest behind nested paging: the M5 fixture's shape. */
static void valid_real(uint8_t *p)
{
    memset(p,0,4096);
    nv_w32(p,NV_INTERCEPT_3,1u<<24);            /* HLT */
    nv_w32(p,NV_INTERCEPT_4,NV_I4_VMRUN);
    nv_w32(p,NV_ASID,1);
    nv_w64(p,NV_INT_CTL,NV_INT_V_INTR_MASKING);
    nv_w64(p,NV_NP,1);
    nv_w64(p,NV_NCR3,0xa000);
    for (unsigned seg=NV_ES;seg<=NV_DS;seg+=16) { w16(p,seg+2,seg==NV_CS?0x9b:0x93); nv_w32(p,seg+4,0xffff); }
    nv_w64(p,NV_EFER,NV_EFER_SVME);
    nv_w64(p,NV_CR0,0x10);
    nv_w64(p,NV_DR6,0xffff0ff0); nv_w64(p,NV_DR7,0x400);
    nv_w64(p,NV_RFLAGS,2); nv_w64(p,NV_RIP,0x1000); nv_w64(p,NV_RSP,0xff0);
    nv_w64(p,NV_G_PAT,0x0007040600070406ull);
}

/* A 64-bit nested guest without nested paging, with both permission maps. */
static void valid_long(uint8_t *p)
{
    valid_real(p);
    nv_w32(p,NV_INTERCEPT_3,NV_I3_MSR|NV_I3_IOIO);
    nv_w64(p,NV_MSRPM_PA,0xfffe0000); nv_w64(p,NV_IOPM_PA,0xfffd0000);
    nv_w64(p,NV_NP,0);
    w16(p,NV_CS+2,0x29b);                        /* L=1, D=0 */
    nv_w64(p,NV_EFER,NV_EFER_SVME|NV_EFER_LME|NV_EFER_LMA|NV_EFER_NXE|1);
    nv_w64(p,NV_CR0,0x80010033); nv_w64(p,NV_CR4,0x6a0); nv_w64(p,NV_CR3,0x2000);
    nv_w64(p,NV_EVENTINJ,(1u<<31)|(3u<<8)|(1u<<11)|13); /* #GP with error code */
}

static NestedVmcbCheck chk(void) { return nested_vmcb12_check(v12,&caps,L1_CR0); }

static int test_validator(void)
{
    valid_real(v12); CHECK(chk()==NV_OK);
    valid_long(v12); CHECK(chk()==NV_OK);

    /* One mutation per consistency check; each must name its own check. */
    valid_real(v12); nv_w64(v12,NV_EFER,0);                          CHECK(chk()==NV_BAD_EFER_SVME);
    valid_real(v12); nv_w64(v12,NV_CR0,0x10|NV_CR0_NW);               CHECK(chk()==NV_BAD_CR0_CD_NW);
    valid_real(v12); nv_w64(v12,NV_CR0,0x10|(1ull<<32));              CHECK(chk()==NV_BAD_CR0_HIGH);
    valid_long(v12); nv_w64(v12,NV_CR3,0x2000|(1ull<<32));            CHECK(chk()==NV_BAD_CR3_MBZ);
    valid_long(v12); nv_w64(v12,NV_CR3,0x2000|(1ull<<63));            CHECK(chk()==NV_BAD_CR3_MBZ);
    valid_real(v12); nv_w64(v12,NV_CR4,1ull<<23);                     CHECK(chk()==NV_BAD_CR4_MBZ); /* CET */
    valid_real(v12); nv_w64(v12,NV_CR4,1ull<<18);                     CHECK(chk()==NV_BAD_CR4_MBZ); /* OSXSAVE not offered */
    valid_real(v12); nv_w64(v12,NV_DR6,0xffff0ff0|(1ull<<32));        CHECK(chk()==NV_BAD_DR6_HIGH);
    valid_real(v12); nv_w64(v12,NV_DR7,0x400|(1ull<<40));             CHECK(chk()==NV_BAD_DR7_HIGH);
    valid_real(v12); nv_w64(v12,NV_EFER,NV_EFER_SVME|(1ull<<13));     CHECK(chk()==NV_BAD_EFER_MBZ); /* LMSLE */
    valid_real(v12); nv_w64(v12,NV_EFER,NV_EFER_SVME|(1ull<<40));     CHECK(chk()==NV_BAD_EFER_MBZ);
    valid_long(v12); nv_w64(v12,NV_CR4,0x680);                        CHECK(chk()==NV_BAD_LME_PG_NO_PAE);
    valid_long(v12); nv_w64(v12,NV_CR0,0x80010032);                   CHECK(chk()==NV_BAD_LME_PG_NO_PE);
    valid_long(v12); w16(v12,NV_CS+2,0x69b);                          CHECK(chk()==NV_BAD_CS_L_D);
    valid_real(v12); nv_w32(v12,NV_INTERCEPT_4,0x7e);                 CHECK(chk()==NV_BAD_VMRUN_INTERCEPT);
    valid_long(v12); nv_w64(v12,NV_MSRPM_PA,0xffffe000+0x1000);       CHECK(chk()==NV_BAD_MAP_RANGE);
    valid_long(v12); nv_w64(v12,NV_MSRPM_PA,1ull<<40);                CHECK(chk()==NV_BAD_MAP_RANGE);
    valid_long(v12); nv_w64(v12,NV_IOPM_PA,0xffffd000+0x1000);        CHECK(chk()==NV_BAD_MAP_RANGE);
    valid_real(v12); nv_w64(v12,NV_EVENTINJ,(1u<<31)|(1u<<8)|32);     CHECK(chk()==NV_BAD_EVENT_INJECTION); /* reserved type 1 */
    valid_real(v12); nv_w64(v12,NV_EVENTINJ,(1u<<31)|(5u<<8)|32);     CHECK(chk()==NV_BAD_EVENT_INJECTION);
    valid_real(v12); nv_w64(v12,NV_EVENTINJ,(1u<<31)|(7u<<8)|32);     CHECK(chk()==NV_BAD_EVENT_INJECTION);
    valid_real(v12); nv_w64(v12,NV_EVENTINJ,(1u<<31)|(3u<<8)|2);      CHECK(chk()==NV_BAD_EVENT_INJECTION); /* NMI as exception */
    valid_real(v12); nv_w64(v12,NV_EVENTINJ,(1u<<31)|(3u<<8)|32);     CHECK(chk()==NV_BAD_EVENT_INJECTION); /* not an exception vector */
    valid_long(v12); nv_w64(v12,NV_EVENTINJ,(1u<<31)|(3u<<8)|5);      CHECK(chk()==NV_BAD_EVENT_INJECTION); /* #BR in 64-bit mode */
    valid_real(v12); nv_w32(v12,NV_ASID,0);                           CHECK(chk()==NV_BAD_ASID_ZERO);
    valid_real(v12); nv_w64(v12,NV_NCR3,0xa000|(1ull<<52));           CHECK(chk()==NV_BAD_NCR3_MBZ);
    valid_real(v12); nv_w64(v12,NV_NCR3,0xa000|(1ull<<32));           CHECK(chk()==NV_BAD_NCR3_MBZ); /* above guest PA width */
    valid_real(v12); nv_w64(v12,NV_G_PAT,0x0007040600070402ull);      CHECK(chk()==NV_BAD_G_PAT);    /* type 2 */
    valid_real(v12); nv_w64(v12,NV_G_PAT,0x0807040600070406ull);      CHECK(chk()==NV_BAD_G_PAT);    /* reserved bit */
    valid_real(v12); CHECK(nested_vmcb12_check(v12,&caps,0x11)==NV_BAD_NP_HOST_PAGING);

    /* The same values where the rule does not apply stay legal. */
    valid_real(v12); nv_w64(v12,NV_CR3,1ull<<40);                     CHECK(chk()==NV_OK); /* no long-mode paging */
    valid_real(v12); nv_w64(v12,NV_CR0,0x80000010);                   CHECK(chk()==NV_OK); /* paged real mode, §15.19 */
    valid_real(v12); nv_w64(v12,NV_CR0,0x10|NV_CR0_NW|NV_CR0_CD);     CHECK(chk()==NV_OK);
    valid_real(v12); nv_w64(v12,NV_MSRPM_PA,1ull<<40);                CHECK(chk()==NV_BAD_MAP_RANGE); /* even with MSR_PROT clear */
    valid_real(v12); nv_w64(v12,NV_IOPM_PA,0xffffe000);               CHECK(chk()==NV_BAD_MAP_RANGE); /* even with IOIO_PROT clear */
    valid_long(v12); nv_w64(v12,NV_MSRPM_PA,0xffffe000); nv_w64(v12,NV_IOPM_PA,0xffffd000); CHECK(chk()==NV_OK);
    valid_long(v12); nv_w64(v12,NV_MSRPM_PA,0xffffefff);              CHECK(chk()==NV_OK); /* low 12 bits ignored */
    valid_real(v12); nv_w64(v12,NV_EVENTINJ,(3u<<8)|2);               CHECK(chk()==NV_OK); /* V clear */
    valid_real(v12); nv_w64(v12,NV_EVENTINJ,(1u<<31)|(2u<<8));        CHECK(chk()==NV_OK); /* NMI */
    valid_real(v12); nv_w64(v12,NV_EVENTINJ,(1u<<31)|(4u<<8)|0x80);   CHECK(chk()==NV_OK); /* INTn */
    valid_real(v12); nv_w64(v12,NV_EVENTINJ,(1u<<31)|(3u<<8)|5);      CHECK(chk()==NV_OK); /* #BR outside 64-bit mode */
    valid_real(v12); nv_w64(v12,NV_NP,0); nv_w64(v12,NV_NCR3,~0ull); nv_w64(v12,NV_G_PAT,~0ull);
    CHECK(nested_vmcb12_check(v12,&caps,0x11)==NV_OK);               /* NP rules need NP_ENABLE */
    valid_long(v12); w16(v12,NV_CS+2,0x49b);                          CHECK(chk()==NV_OK); /* compatibility-mode CS */
    return 0;
}

static int test_merge(void)
{
    static const unsigned words[]={NV_INTERCEPT_CR,NV_INTERCEPT_DR,NV_INTERCEPT_EXC,
                                   NV_INTERCEPT_3,NV_INTERCEPT_4,NV_INTERCEPT_5};
    static const uint32_t need[]={0,0,NV_MANDATORY_EXC,NV_MANDATORY_3,NV_MANDATORY_4,0};
    /* A guest-hypervisor image that asks for nothing still gets the host's set. */
    valid_real(v12); memset(v01,0,sizeof(v01));
    nv_w32(v12,NV_INTERCEPT_3,0);
    nested_vmcb02_build(v02,v12,v01,&caps,0x111000,0x222000,0x333000,0);
    for (unsigned i=0;i<6;++i) CHECK(nv_r32(v02,words[i])==(need[i]|(i==4?NV_I4_VMRUN:0)));
    CHECK((NV_MANDATORY_3&0xf)==0xf && (NV_MANDATORY_4&0x7d)==0x7d);
    /* Named members: #DB, #AC; INVD, INVLPGA, both maps, FERR, shutdown;
     * every SVM instruction, MONITOR, both MWAIT forms, XSETBV. */
    CHECK(NV_MANDATORY_EXC==0x00020002u && NV_MANDATORY_3==0xdc40000fu && NV_MANDATORY_4==0x00003c7du);
    /* Each single host policy bit survives a VMCB12 that has it clear, and
     * each single VMCB12 bit reaches VMCB02; nothing else appears. Exception
     * intercepts 2 and 9, whose effect is undefined (APM vol. 2 physical
     * pp. 1004, 1005), never do. */
    for (unsigned i=0;i<6;++i) for (unsigned bit=0;bit<32;++bit) {
        const uint32_t passed=i==2 && (bit==2 || bit==9) ? 0 : 1u<<bit;
        valid_real(v12); nv_w32(v12,NV_INTERCEPT_3,0); memset(v01,0,sizeof(v01));
        nv_w32(v01,words[i],1u<<bit);
        nested_vmcb02_build(v02,v12,v01,&caps,0,0,0,0);
        for (unsigned j=0;j<6;++j)
            CHECK(nv_r32(v02,words[j])==(need[j]|(j==4?NV_I4_VMRUN:0)|(j==i?passed:0)));
        memset(v01,0,sizeof(v01));
        nv_w32(v12,words[i],nv_r32(v12,words[i])|(1u<<bit));
        nested_vmcb02_build(v02,v12,v01,&caps,0,0,0,0);
        for (unsigned j=0;j<6;++j)
            CHECK(nv_r32(v02,words[j])==(need[j]|(j==4?NV_I4_VMRUN:0)|(j==i?passed:0)));
    }
    /* All-ones host policy with an all-zero request: only the two undefined
     * exception intercepts are cleared. */
    valid_real(v12); nv_w32(v12,NV_INTERCEPT_3,0);
    memset(v01,0,sizeof(v01)); for (unsigned i=0;i<6;++i) nv_w32(v01,words[i],0xffffffffu);
    nested_vmcb02_build(v02,v12,v01,&caps,0,0,0,0);
    for (unsigned i=0;i<6;++i) CHECK(nv_r32(v02,words[i])==(i==2 ? 0xfffffdfbu : 0xffffffffu));

    /* Field rules. */
    valid_real(v12); memset(v01,0x5a,sizeof(v01));
    for (unsigned i=0;i<6;++i) nv_w32(v01,words[i],0);
    nv_w64(v01,NV_TSC_OFFSET,0xfffffffffffffff0ull); nv_w64(v12,NV_TSC_OFFSET,0x30);
    nv_w32(v12,NV_ASID,7); nv_w8(v12,NV_TLB_CONTROL,1);
    nv_w64(v12,NV_INT_CTL,0xffffffffffffffffull&~NV_INT_V_INTR_MASKING);
    nv_w64(v12,NV_INT_SHADOW,3); nv_w64(v12,NV_NP,0xff); nv_w64(v12,NV_VIRT_EXT,3);
    nv_w64(v12,NV_CLEAN,0xffffffff); nv_w32(v12,0x3c,0xffffffff); nv_w64(v12,0xe0,0x1000);
    nv_w64(v12,NV_NRIP,0x1234); nv_w64(v12,NV_RAX,0x77); nv_w64(v12,NV_CR2,0x88);
    v12[NV_CPL]=0;
    nv_w64(v01,NV_NCR3,0x999000); nv_w64(v01,NV_G_PAT,0x0606060606060606ull);
    nested_vmcb02_build(v02,v12,v01,&caps,0x111000,0x222000,0x333000,0);
    CHECK(nv_r64(v02,NV_IOPM_PA)==0x111000 && nv_r64(v02,NV_MSRPM_PA)==0x222000);
    CHECK(nv_r64(v02,NV_TSC_OFFSET)==0x20);
    CHECK(nv_r32(v02,NV_ASID)==2 && v02[NV_TLB_CONTROL]==0);       /* never VMCB12's ASID or flush byte */
    CHECK(nv_r64(v02,NV_ASID)==2);                                  /* RAP controls and reserved bits zero */
    CHECK(nv_r64(v02,NV_INT_CTL)==(0x0full|NV_INT_V_IRQ|(0xfull<<16)|(1ull<<20)|(0xffull<<32)|NV_INT_V_INTR_MASKING));
    CHECK((nv_r32(v02,NV_INTERCEPT_CR)&((1u<<8)|(1u<<24)))==((1u<<8)|(1u<<24))); /* CR8 guarded */
    CHECK(nv_r64(v02,NV_INT_SHADOW)==1 && nv_r64(v02,NV_NP)==1 && nv_r64(v02,NV_VIRT_EXT)==0);
    CHECK(nv_r64(v02,NV_CLEAN)==0 && nv_r32(v02,0x3c)==0 && nv_r64(v02,0xe0)==0);
    CHECK(nv_r64(v02,NV_NCR3)==0x333000 && nv_r64(v02,NV_G_PAT)==0x0007040600070406ull);
    CHECK(nv_r64(v02,NV_NRIP)==0x1234 && nv_r64(v02,NV_RAX)==0x77 && nv_r64(v02,NV_CR2)==0x88);
    CHECK(nv_r64(v02,NV_EXITCODE)==NV_EXIT_INVALID);
    CHECK(!memcmp(v02+NV_ES,v12+NV_ES,64) && !memcmp(v02+NV_GDTR,v12+NV_GDTR,16) && !memcmp(v02+NV_IDTR,v12+NV_IDTR,16));
    /* VMLOAD-class state is the guest hypervisor's live state, not VMCB12's. */
    CHECK(!memcmp(v02+NV_FS,v01+NV_FS,32) && !memcmp(v02+NV_LDTR,v01+NV_LDTR,16) && !memcmp(v02+NV_TR,v01+NV_TR,16));
    CHECK(!memcmp(v02+NV_STAR,v01+NV_STAR,64));
    CHECK(nv_r64(v02,0x5e0)==0 && nv_r64(v02,0x5e8)==0 && nv_r64(v02,0x670)==0); /* CET, DBGCTL */
    /* V_INTR_MASKING present: no CR8 intercepts added. */
    nv_w64(v12,NV_INT_CTL,NV_INT_V_INTR_MASKING);
    nested_vmcb02_build(v02,v12,v01,&caps,0,0,0x333000,1);
    CHECK(nv_r32(v02,NV_INTERCEPT_CR)==0 && v02[NV_TLB_CONTROL]==3);
    NestedCaps legacy=caps; legacy.flush_by_asid=0;
    nested_vmcb02_build(v02,v12,v01,&legacy,0,0,0x333000,1);
    CHECK(v02[NV_TLB_CONTROL]==1);
    /* Guest hypervisor without nested paging: host root and its own PAT. */
    nv_w64(v12,NV_NP,0);
    nested_vmcb02_build(v02,v12,v01,&caps,0,0,0x333000,0);
    CHECK(nv_r64(v02,NV_NP)==1 && nv_r64(v02,NV_NCR3)==0x999000 && nv_r64(v02,NV_G_PAT)==0x0606060606060606ull);

    /* Permission maps: OR of both, or the policy alone without a request. */
    static uint8_t a[64], b[64], d[64];
    for (unsigned i=0;i<64;++i) { a[i]=(uint8_t)(1u<<(i&7)); b[i]=(uint8_t)(i*37); }
    nested_merge_map(d,a,b,64);
    for (unsigned i=0;i<64;++i) CHECK(d[i]==(a[i]|b[i]));
    nested_merge_map(d,NULL,b,64);
    CHECK(!memcmp(d,b,64));
    return 0;
}

static int test_host_and_exit(void)
{
    NestedHost h;
    for (unsigned i=0;i<4096;++i) v01[i]=(uint8_t)(i*7+3);
    nv_w64(v01,NV_RFLAGS,0x30202); nv_w64(v01,NV_CR0,0x80010032); nv_w64(v01,NV_EFER,0x1d01);
    uint8_t before[4096]; memcpy(before,v01,4096);
    nested_host_save(&h,v01,0xabc);
    memset(v01+NV_ES,0xee,0x100); nv_w64(v01,NV_EFER,0); nv_w64(v01,NV_CR0,0); nv_w64(v01,NV_CR3,0);
    nv_w64(v01,NV_CR4,0); nv_w64(v01,NV_RFLAGS,0); nv_w64(v01,NV_RIP,0); nv_w64(v01,NV_RSP,0);
    nv_w64(v01,NV_RAX,0); v01[NV_CPL]=3; nv_w64(v01,NV_DR7,0xff); nv_w64(v01,NV_INT_SHADOW,1);
    nv_w64(v01,NV_EVENTINJ,~0ull);
    uint8_t fs[32]; memcpy(fs,v01+NV_FS,32);
    nested_host_restore(v01,&h);
    CHECK(!memcmp(v01+NV_ES,before+NV_ES,64) && !memcmp(v01+NV_GDTR,before+NV_GDTR,16) && !memcmp(v01+NV_IDTR,before+NV_IDTR,16));
    CHECK(!memcmp(v01+NV_FS,fs,32));                          /* not host state: untouched */
    CHECK(nv_r64(v01,NV_EFER)==0x1d01 && nv_r64(v01,NV_CR0)==0x80010033); /* PE forced */
    CHECK(nv_r64(v01,NV_CR3)==nv_r64(before,NV_CR3) && nv_r64(v01,NV_CR4)==nv_r64(before,NV_CR4));
    CHECK(nv_r64(v01,NV_RFLAGS)==0x202);                     /* VM and RF cleared */
    CHECK(nv_r64(v01,NV_RIP)==0xabc && nv_r64(v01,NV_RSP)==nv_r64(before,NV_RSP) && nv_r64(v01,NV_RAX)==nv_r64(before,NV_RAX));
    CHECK(v01[NV_CPL]==0 && nv_r64(v01,NV_DR7)==0x400 && nv_r64(v01,NV_INT_SHADOW)==0 && nv_r64(v01,NV_EVENTINJ)==0);

    /* Copy-back writes exactly the #VMEXIT fields. */
    for (unsigned i=0;i<4096;++i) { guest[i]=(uint8_t)(i*5+1); v02[i]=(uint8_t)(i*11+9); }
    nv_w64(guest,NV_EVENTINJ,(1ull<<31)|(3u<<8)|6); nv_w64(guest,NV_INT_CTL,0xffff00ff00ff0000ull);
    nv_w64(v02,NV_INT_CTL,0x10f); nv_w64(v02,NV_INT_SHADOW,0xff);
    uint8_t old[4096]; memcpy(old,guest,4096);
    nested_vmcb12_exit(guest,v02,0,0x78,0x11,0x22,0x33);
    CHECK(nv_r64(guest,NV_EXITCODE)==0x78 && nv_r64(guest,NV_EXITINFO1)==0x11 &&
          nv_r64(guest,NV_EXITINFO2)==0x22 && nv_r64(guest,NV_EXITINTINFO)==0x33);
    CHECK(nv_r64(guest,NV_NRIP)==nv_r64(v02,NV_NRIP));
    CHECK(nv_r64(guest,NV_INT_CTL)==(0xffff00ff00ff0000ull|0x10f) && nv_r64(guest,NV_INT_SHADOW)==1);
    CHECK(nv_r32(guest,NV_EVENTINJ)==((3u<<8)|6));
    static const unsigned q[]={NV_EFER,NV_CR4,NV_CR3,NV_CR0,NV_DR7,NV_DR6,NV_RFLAGS,NV_RIP,NV_RSP,NV_RAX,NV_CR2};
    for (unsigned i=0;i<sizeof(q)/sizeof(q[0]);++i) CHECK(nv_r64(guest,q[i])==nv_r64(v02,q[i]));
    CHECK(!memcmp(guest+NV_ES,v02+NV_ES,64) && guest[NV_CPL]==v02[NV_CPL]);
    /* Untouched: intercepts, maps, ASID, N_CR3, VMLOAD-class state, G_PAT. */
    CHECK(!memcmp(guest,old,NV_INT_CTL) && nv_r64(guest,NV_NCR3)==nv_r64(old,NV_NCR3) && nv_r64(guest,NV_NP)==nv_r64(old,NV_NP));
    CHECK(!memcmp(guest+NV_FS,old+NV_FS,32) && !memcmp(guest+NV_STAR,old+NV_STAR,64) && nv_r64(guest,NV_G_PAT)==nv_r64(old,NV_G_PAT));

    nested_vmcb12_exit(guest,v02,1,0x78,0x11,0x22,0x33);   /* with nested paging G_PAT is guest state too */
    CHECK(nv_r64(guest,NV_G_PAT)==nv_r64(v02,NV_G_PAT) && nv_r64(guest,NV_G_PAT)!=nv_r64(old,NV_G_PAT));

    memcpy(guest,old,4096);
    nested_vmcb12_invalid(guest);
    CHECK(nv_r64(guest,NV_EXITCODE)==~0ull && !nv_r64(guest,NV_EXITINFO1) && !nv_r64(guest,NV_EXITINFO2) && !nv_r64(guest,NV_EXITINTINFO));
    memcpy(old+NV_EXITCODE,guest+NV_EXITCODE,32);
    CHECK(!memcmp(guest,old,4096));                          /* nothing else changed */

    /* VMLOAD/VMSAVE state list: FS, GS, LDTR, TR, 600h..63Fh, nothing else. */
    memset(guest,0,4096); memset(v02,0xff,4096);
    nested_vmload_state_copy(guest,v02);
    unsigned set=0; for (unsigned i=0;i<4096;++i) set+=guest[i]==0xff;
    CHECK(set==32+16+16+64);
    CHECK(guest[NV_FS]==0xff && guest[NV_GS+15]==0xff && guest[NV_LDTR]==0xff && guest[NV_TR+15]==0xff &&
          guest[NV_STAR]==0xff && guest[NV_CR2-1]==0xff && guest[NV_GDTR]==0 && guest[NV_IDTR]==0 && guest[NV_CR2]==0);
    return 0;
}

int main(void)
{
    if (test_validator() || test_merge() || test_host_and_exit()) return 1;
    printf("nested VMCB: validator (18 checks), merge, host state, exit copy-back PASS\n");
    return 0;
}
