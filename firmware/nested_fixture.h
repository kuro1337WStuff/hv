/** @file Nested SVM bring-up profile (build.cmd l1-nested-svm): the host runs
 * a small guest hypervisor (firmware/nested_guest.asm) instead of OVMF.
 *
 * Role names as in nested_vmcb.h: the *host* is this firmware, the *guest
 * hypervisor* is the fixture blob on VMCB01 + NPT01, the *nested guest* is
 * the eight real-mode bytes the blob runs through its VMCB12 + NPT12.
 *
 * Two parts. The first is pure (no privileged instruction, no EFI type): it
 * lays out one private arena, builds NPT01, the guest hypervisor's boot
 * state and VMCB01, and dispatches every #VMEXIT of either VMCB through the
 * nested session (nested_svm.h). A host test drives it with a software
 * exit trace. The second part, compiled only with HV_NESTED_FIXTURE,
 * is the firmware glue that enables SVM and performs the real VMRUNs.
 *
 * Serial markers (COM1), all prefixed HV:NESTED: — RUN, FAULT (#UD/#GP given
 * to the guest hypervisor), VMRUN, L0 (exit handled by the host), REFLECT
 * (exit written to VMCB12, with EXIT/INFO1/INFO2/RIP/RAX), STOP, DONE. The
 * guest hypervisor's own text is forwarded byte for byte.
 * AMD64 APM Vol. 2 (24593 r3.46) ch. 15; Appendix B for the VMCB01 fields.
 */
#ifndef HV_NESTED_FIXTURE_H
#define HV_NESTED_FIXTURE_H
#include "nested_svm.h"

/** Page indices in the fixture arena (4 KiB each, from its base), and the
 * guest-physical addresses of the guest hypervisor's boot state. Only
 * NF_RAM..NF_RAM+NF_RAM_PAGES-1 is reachable by any guest, as guest-physical
 * 0..3FFFFh; everything else is host-private. */
enum {
    NF_VMCB01=0, NF_HOSTSAVE=1, NF_NPT01=2, NF_GPR=6, NF_IOPM01=7, NF_MSRPM01=10,
    NF_VMCB02=12, NF_SNAP12, NF_MSRPM02, NF_IOPM02=NF_MSRPM02+2, NF_MSRPM12=NF_IOPM02+3,
    NF_IOPM12=NF_MSRPM12+2, NF_HOSTGDT=NF_IOPM12+3, NF_EXTHOST, NF_META, NF_ARENA,
    NF_ARENA_PAGES=NESTED_ARENA_MIN_PAGES,
    NF_RAM=NF_ARENA+NN_BINDINGS*NF_ARENA_PAGES, NF_RAM_PAGES=64, NF_PAGES=NF_RAM+NF_RAM_PAGES,
    NF_G_CODE=0x1000, NF_G_PML4=0x2000, NF_G_PDPT=0x3000, NF_G_PD=0x4000,
    NF_G_GDT=0x6000, NF_G_IDT=0x6100, NF_G_RSP=0x7ff0,
    NF_ENTRY_BUDGET=4096
};
_Static_assert(NN_BINDINGS*NF_ARENA_PAGES*sizeof(NestedNptPage)<=NV_PAGE, "arena records fit one page");

/** Host facts the caller reads from CPUID, CR4, EFER and the PAT MSR. */
typedef struct {
    uint8_t np, nrips, flush_by_asid; /**< CPUID Fn8000_000A_EDX bits 0, 3, 6 */
    uint8_t nxe, la57;                /**< EFER.NXE while guests run; CR4.LA57 */
    uint8_t pa_bits;                  /**< CPUID Fn8000_0008_EAX[7:0] */
    uint32_t nasid;                   /**< CPUID Fn8000_000A_EBX */
    uint64_t pat;                     /**< host PAT MSR (277h) */
} NestedFixtureHost;

typedef struct {
    uint8_t *base;        /**< host pointer to the arena */
    uint64_t base_pa;     /**< its host-physical address (equal to the pointer in firmware) */
    void (*put)(void *ctx, char c);  /**< serial output */
    void *put_ctx;
    NestedSvm svm;
    uint64_t entries;     /**< guest entries dispatched so far */
    uint32_t ud, gp;      /**< #UD / #GP(0) given to the guest hypervisor */
    unsigned stage;       /**< controls, then reflected HLT / NPF / HLT, in order */
    size_t serial_bytes;  /**< bytes matched in the fixture's own PASS line */
    uint64_t rip02, rax02;/**< nested guest's RIP and RAX at the last reflected exit */
    const char *stop;     /**< named host stop, or NULL */
} NestedFixture;

static inline uint8_t *nf_page(const NestedFixture *f, unsigned n) { return f->base+(size_t)n*NV_PAGE; }
static inline uint64_t nf_pa(const NestedFixture *f, unsigned n) { return f->base_pa+(uint64_t)n*NV_PAGE; }

static inline void nf_text(const NestedFixture *f, const char *s) { while (*s) f->put(f->put_ctx,*s++); }
static inline void nf_kv(const NestedFixture *f, const char *key, uint64_t value)
{
    nf_text(f,key);
    for (unsigned shift=64;shift;) { shift-=4; f->put(f->put_ctx,"0123456789ABCDEF"[(value>>shift)&15]); }
}

/* NestedNptEnv callbacks: only NPT01's four table pages and the guest RAM
 * window are ever handed out; a host-physical address is turned into a
 * pointer only after that range check. */
static inline void *nested_fixture_mem(void *ctx, uint64_t hpa, NestedNptMem kind)
{
    const NestedFixture *f=(const NestedFixture *)ctx;
    const unsigned first=kind==NN_MEM_NPT01_TABLE ? NF_NPT01 : NF_RAM;
    const unsigned count=kind==NN_MEM_NPT01_TABLE ? 4 : NF_RAM_PAGES;
    if ((hpa&0xfff) || hpa<nf_pa(f,first) || hpa>=nf_pa(f,first+count)) return NULL;
    return f->base+(size_t)(hpa-f->base_pa);
}
static inline int nested_fixture_private(void *ctx, uint64_t hpa)
{
    const NestedFixture *f=(const NestedFixture *)ctx;
    return hpa<nf_pa(f,NF_RAM) || hpa>=nf_pa(f,NF_RAM+NF_RAM_PAGES);
}

/** Lay out the arena and build the cold machine.
 *
 * @param f            fixture state; must stay at this address afterwards.
 * @param base         NF_PAGES contiguous private pages (host pointer).
 * @param base_pa      their host-physical address, 4 KiB aligned.
 * @param host         host facts; decide nested admission (nested_svm_init).
 * @param blob         guest-hypervisor code, copied to guest-physical 1000h.
 * @param blob_bytes   its size, 1..4096.
 * @param ud_offset    offset in the blob of its #UD handler (IDT vector 6).
 * @param trap_offset  offset of the handler for every other vector below 32.
 * @param put          serial byte output.
 * @return 1 when built (admission is in f->svm.admitted and may be 0: SVM
 *         then stays hidden and the blob reports its own failure); 0 when
 *         the arguments are refused, with nothing written.
 *
 * Result: NPT01 maps guest-physical 0..3FFFFh to the RAM window in 4 KiB
 * leaves. Only the read-only fixture page and the nested guest code page
 * written by the fixture can execute. The guest hypervisor starts at
 * 1000h, CPL 0, RSP 7FF0h, interrupts off, identity paging over one 2 MiB
 * leaf (tables at 2000h..4FFFh), GDT at 6000h, IDT at 6100h. VMCB01
 * intercepts physical events, CPUID, HLT, INVD, INVLPGA, all I/O and MSRs
 * (all-ones maps), FERR, shutdown, every SVM instruction, MONITOR/MWAIT,
 * XSETBV, #DB and #AC; it runs with ASID 1 on NPT01.
 */
static inline int nested_fixture_build(NestedFixture *f, uint8_t *base, uint64_t base_pa,
                                       const NestedFixtureHost *host, const uint8_t *blob,
                                       size_t blob_bytes, size_t ud_offset, size_t trap_offset,
                                       void (*put)(void *ctx, char c), void *put_ctx)
{
    if (!f || !base || ((uintptr_t)base&0xfff) || (base_pa&0xfff) || !host || !blob || !put ||
        !blob_bytes || blob_bytes>NV_PAGE || ud_offset>=blob_bytes || trap_offset>=blob_bytes ||
        !host->np || !host->nrips || !host->nxe || host->la57 || host->nasid<2 ||
        host->pa_bits<32 || host->pa_bits>52 ||
        base_pa>(1ull<<host->pa_bits)-(uint64_t)NF_PAGES*NV_PAGE) return 0;
    NESTED_ZERO(f,sizeof(*f));
    NESTED_ZERO(base,(size_t)NF_PAGES*NV_PAGE);
    f->base=base; f->base_pa=base_pa; f->put=put; f->put_ctx=put_ctx;
    for (size_t i=0;i<5*(size_t)NV_PAGE;i+=8) *(volatile uint64_t *)(nf_page(f,NF_IOPM01)+i)=~0ull;

    uint64_t *npt=(uint64_t *)nf_page(f,NF_NPT01);
    for (unsigned level=0;level<3;++level) npt[level*512]=nf_pa(f,NF_NPT01+level+1)|7;
    for (unsigned i=0;i<NF_RAM_PAGES;++i) {
        const uint64_t rights=i==NF_G_CODE/NV_PAGE ? 5 : i==0x10000/NV_PAGE ? 7 : (1ull<<63)|7;
        npt[3*512+i]=nf_pa(f,NF_RAM+i)|rights;
    }

    uint8_t *ram=nf_page(f,NF_RAM);
    nv_w64(ram,NF_G_PML4,NF_G_PDPT|0x23);          /* P, R/W, A */
    nv_w64(ram,NF_G_PDPT,NF_G_PD|0x23);
    nv_w64(ram,NF_G_PD,0xe3);                      /* 2 MiB leaf at 0: P, R/W, A, D, PS */
    nv_w64(ram,NF_G_GDT+8,0x00af9b000000ffffull);  /* 64-bit code */
    nv_w64(ram,NF_G_GDT+16,0x00cf93000000ffffull); /* flat data */
    for (unsigned vector=0;vector<32;++vector) {
        const uint64_t handler=NF_G_CODE+(vector==6 ? ud_offset : trap_offset);
        nv_w64(ram,NF_G_IDT+16*vector,(handler&0xffff)|(8ull<<16)|(0x8eull<<40)|((handler&0xffff0000ull)<<32));
        nv_w64(ram,NF_G_IDT+16*vector+8,handler>>32);
    }
    NESTED_COPY(ram+NF_G_CODE,blob,blob_bytes);

    uint8_t *v=nf_page(f,NF_VMCB01);
    nv_w32(v,NV_INTERCEPT_EXC,NV_MANDATORY_EXC);
    nv_w32(v,NV_INTERCEPT_3,NV_MANDATORY_3|(1u<<18)|(1u<<24));
    nv_w32(v,NV_INTERCEPT_4,NV_MANDATORY_4|(1u<<1));
    nv_w64(v,NV_IOPM_PA,nf_pa(f,NF_IOPM01));
    nv_w64(v,NV_MSRPM_PA,nf_pa(f,NF_MSRPM01));
    nv_w32(v,NV_ASID,1);
    nv_w8(v,NV_TLB_CONTROL,1);
    nv_w64(v,NV_INT_CTL,NV_INT_V_INTR_MASKING);
    nv_w64(v,NV_NP,1);
    nv_w64(v,NV_NCR3,nf_pa(f,NF_NPT01));
    nv_w64(v,NV_EXITCODE,NV_EXIT_INVALID);
    for (unsigned seg=NV_ES;seg<=NV_DS;seg+=16) {
        *(uint16_t *)(v+seg)=(uint16_t)(seg==NV_CS ? 8 : 16);
        *(uint16_t *)(v+seg+2)=(uint16_t)(seg==NV_CS ? 0xa9b : 0xc93);
        nv_w32(v,seg+4,0xffffffffu);
    }
    nv_w32(v,NV_GDTR+4,3*8-1); nv_w64(v,NV_GDTR+8,NF_G_GDT);
    nv_w32(v,NV_IDTR+4,32*16-1); nv_w64(v,NV_IDTR+8,NF_G_IDT);
    nv_w64(v,NV_EFER,NV_EFER_SVME|NV_EFER_LME|NV_EFER_LMA|NV_EFER_NXE);
    nv_w64(v,NV_CR4,NV_CR4_PAE);
    nv_w64(v,NV_CR3,NF_G_PML4);
    nv_w64(v,NV_CR0,0x80010031ull);                /* PG, WP, NE, ET, PE */
    nv_w64(v,NV_DR7,0x400); nv_w64(v,NV_DR6,0xffff0ff0ull);
    nv_w64(v,NV_RFLAGS,2);
    nv_w64(v,NV_RIP,NF_G_CODE);
    nv_w64(v,NV_RSP,NF_G_RSP);
    nv_w64(v,NV_G_PAT,0x0007040600070406ull);

    NestedSvmSetup w;
    NESTED_ZERO(&w,sizeof(w));
    w.caps.guest_pa_bits=32; w.caps.flush_by_asid=host->flush_by_asid; w.caps.asid02=2;
    w.caps.guest_nasid=16;
    w.caps.efer_valid=NV_EFER_SVME|NV_EFER_LME|NV_EFER_LMA|NV_EFER_NXE|1; /* + SCE */
    w.caps.cr4_valid=0x6ff;                        /* VME..PGE, OSFXSR, OSXMMEXCPT */
    w.env.ctx=f; w.env.mem=nested_fixture_mem; w.env.private_frame=nested_fixture_private;
    w.env.npt01_root=nf_pa(f,NF_NPT01); w.env.host_pat=host->pat;
    w.env.guest_pa_bits=32; w.env.host_pa_bits=host->pa_bits;
    w.vmcb01=v; w.vmcb02=nf_page(f,NF_VMCB02); w.snap12=nf_page(f,NF_SNAP12);
    w.msrpm02=nf_page(f,NF_MSRPM02); w.iopm02=nf_page(f,NF_IOPM02);
    w.msrpm12=nf_page(f,NF_MSRPM12); w.iopm12=nf_page(f,NF_IOPM12);
    w.msrpm02_pa=nf_pa(f,NF_MSRPM02); w.iopm02_pa=nf_pa(f,NF_IOPM02);
    w.msrpm01=nf_page(f,NF_MSRPM01); w.iopm01=nf_page(f,NF_IOPM01);
    w.arena=(uint64_t *)nf_page(f,NF_ARENA); w.arena_pa=nf_pa(f,NF_ARENA);
    w.arena_meta=(NestedNptPage *)nf_page(f,NF_META); w.arena_pages=NF_ARENA_PAGES;
    w.host_np=host->np; w.host_nrips=host->nrips; w.host_nxe=host->nxe; w.host_la57=host->la57;
    w.host_nasid=host->nasid;
    (void)nested_svm_init(&f->svm,&w);
    return 1;
}

/** The VMCB to enter next, with its exit fields reset so that a stale
 * EXITCODE can never be mistaken for a new exit.
 * @return host pointer; its host-physical address is base_pa plus the same
 *         offset from base. */
static inline uint8_t *nested_fixture_prepare(NestedFixture *f)
{
    uint8_t *v=nested_svm_vmcb(&f->svm);
    nv_w64(v,NV_CLEAN,0);
    nv_w64(v,NV_EXITCODE,NV_EXIT_INVALID);
    nv_w64(v,NV_EXITINFO1,0); nv_w64(v,NV_EXITINFO2,0);
    return v;
}

static inline int nf_stop(NestedFixture *f, const char *why, const uint8_t *v, const char *level)
{
    f->stop=why;
    nf_text(f,"HV:NESTED:STOP:"); nf_text(f,level);
    nf_kv(f,":EXIT=",nv_r64(v,NV_EXITCODE)); nf_kv(f,":INFO1=",nv_r64(v,NV_EXITINFO1));
    nf_kv(f,":INFO2=",nv_r64(v,NV_EXITINFO2)); nf_kv(f,":RIP=",nv_r64(v,NV_RIP));
    nf_kv(f,":WHY=",(uint64_t)f->svm.stop); nf_text(f,":"); nf_text(f,why); nf_text(f,"\r\n");
    return 0;
}

/* The fixture's virtual CPU: AuthenticAMD, long mode, NX, SYSCALL, 32-bit
 * physical addresses; SVM leaves come from the session only. */
static inline void nf_cpuid(const NestedFixture *f, uint32_t leaf, uint32_t r[4])
{
    r[0]=r[1]=r[2]=r[3]=0;
    if (leaf==0 || leaf==0x80000000u) {
        r[0]=leaf ? 0x80000008u : 1u; r[1]=0x68747541; r[3]=0x69746e65; r[2]=0x444d4163;
    } else if (leaf==1) { r[0]=0x00020f32u; r[3]=(1u<<0)|(1u<<5)|(1u<<6)|(1u<<13); }
    else if (leaf==0x80000001u) { r[0]=0x00020f32u; r[3]=(1u<<11)|(1u<<20)|(1u<<29); }
    else if (leaf==0x80000008u) r[0]=0x3020;
    nested_svm_cpuid(&f->svm,leaf,&r[0],&r[1],&r[2],&r[3]);
}

static const char nf_pass_line[]="NESTED:FIXTURE:PASS\r\n";

/** Dispatch the #VMEXIT of the VMCB that nested_fixture_prepare returned and
 * the processor has just left. The 14-slot register frame at NF_GPR holds
 * RBX, RCX, RDX, RBP, RSI, RDI, R8..R15 of whichever guest ran (RAX and RSP
 * are in its VMCB), as RunGprGuest stores them.
 *
 * @return 1: enter again (nested_fixture_prepare names the VMCB);
 *         0: finished. f->stop is NULL when the guest hypervisor executed
 *         HLT, else the named host stop (a HV:NESTED:STOP line was written).
 * Guest-hypervisor exits handled: HLT (end), CPUID, RDMSR/WRMSR of EFER
 * (only SVME may change), VM_CR and VM_HSAVE_PA, OUT of one byte to port
 * 3F8h, and the SVM instructions through nested_svm_insn. Anything else
 * stops. Nested-guest exits go to nested_svm_exit; an exit that it returns
 * to the host loop (physical event, host-policy intercept, NPT01 fault)
 * stops here.
 */
static inline int nested_fixture_exit(NestedFixture *f)
{
    NestedSvm *s=&f->svm;
    uint8_t *v01=nf_page(f,NF_VMCB01), *v02=nf_page(f,NF_VMCB02);
    uint64_t *gpr=(uint64_t *)nf_page(f,NF_GPR);
    ++f->entries;
    if (s->in_guest) {
        const uint64_t code=nv_r64(v02,NV_EXITCODE), info2=nv_r64(v02,NV_EXITINFO2);
        const uint64_t rip=nv_r64(v02,NV_RIP), rax=nv_r64(v02,NV_RAX);
        nv_w8(v02,NV_TLB_CONTROL,0);        /* consumed by the entry */
        const NestedAction a=nested_svm_exit(s,gpr[1]);
        if (a==NESTED_RESUME_GUEST_HV) {
            f->rip02=rip; f->rax02=rax;
            if ((f->stage==3 && code==0x78 && rip==0x1003 && rax==0x4c32) ||
                (f->stage==4 && code==0x400 && rip==0x1004 && s->last_info2==0x2000 &&
                 (s->last_info1&0x30000001full)==0x100000006ull) ||
                (f->stage==5 && code==0x78 && rip==0x1007 && rax==0x4c32)) ++f->stage;
            nf_kv(f,"HV:NESTED:REFLECT:EXIT=",s->last_exitcode); nf_kv(f,":INFO1=",s->last_info1);
            nf_kv(f,":INFO2=",s->last_info2); nf_kv(f,":RIP=",rip); nf_kv(f,":RAX=",rax);
            nf_text(f,"\r\n");
            return 1;
        }
        if (a==NESTED_RESUME_NESTED) {
            nf_kv(f,"HV:NESTED:L0:EXIT=",code); nf_kv(f,":GPA=",info2);
            nf_kv(f,":CLASS=",code==0x400 ? (uint64_t)s->last_fault.status : 0);
            nf_text(f,"\r\n");
            return 1;
        }
        return nf_stop(f,a==NESTED_STOPPED ? "NESTED STOP" : a==NESTED_HOST_EVENT ? "HOST EVENT" :
                         a==NESTED_HOST_POLICY ? "HOST POLICY EXIT" : "NPT01 FAULT",v02,"L2");
    }
    const uint64_t code=nv_r64(v01,NV_EXITCODE), info1=nv_r64(v01,NV_EXITINFO1);
    const uint64_t rip=nv_r64(v01,NV_RIP), next=nv_r64(v01,NV_NRIP);
    nv_w8(v01,NV_TLB_CONTROL,0);            /* consumed by the entry */
    /* No asynchronous event delivery in this fixture. Do not repeat an
     * injection on the next VMRUN, or resume a partial delivery (§15.7.2). */
    nv_w64(v01,NV_EVENTINJ,0);
    if (nv_r32(v01,NV_EXITINTINFO)&(1u<<31)) return nf_stop(f,"INTERRUPTED EVENT",v01,"L1");
    if (code==0x78) return 0;
    if (code==0x72) {
        uint32_t r[4];
        nf_cpuid(f,(uint32_t)nv_r64(v01,NV_RAX),r);
        nv_w64(v01,NV_RAX,r[0]); gpr[0]=r[1]; gpr[1]=r[2]; gpr[2]=r[3];
        nv_w64(v01,NV_RIP,next);
        return 1;
    }
    if (code==0x7c) {
        const uint32_t msr=(uint32_t)gpr[1];
        const int write=(int)(info1&1);
        uint64_t value=((uint64_t)(uint32_t)gpr[2]<<32)|(uint32_t)nv_r64(v01,NV_RAX);
        NestedAction a=NESTED_RETIRE;
        if (msr==NESTED_MSR_EFER) {
            const uint64_t visible=nested_svm_efer_read(s,nv_r64(v01,NV_EFER));
            if (!write) value=visible;
            else if ((value^visible)&~NV_EFER_SVME) return nf_stop(f,"EFER BITS",v01,"L1");
            else if (!nested_svm_efer_write(s,value)) a=nested_svm_gp(s);
        } else a=nested_svm_msr(s,msr,write,&value);
        if (a==NESTED_FAULTED) {
            ++f->gp;
            nf_kv(f,"HV:NESTED:FAULT:VEC=",13); nf_kv(f,":EXIT=",code); nf_kv(f,":RIP=",rip);
            nf_kv(f,":MSR=",msr); nf_text(f,"\r\n");
            return 1;
        }
        if (a!=NESTED_RETIRE) return nf_stop(f,"MSR",v01,"L1");
        if (!write) { nv_w64(v01,NV_RAX,(uint32_t)value); gpr[2]=value>>32; }
        nv_w64(v01,NV_RIP,next);
        return 1;
    }
    if (code==0x7b) {
        /* EXITINFO1 (APM 15.10.2): bit 0 IN, 2 string, 3 REP, 4 8-bit; port in 31:16. */
        if ((info1>>16)!=0x3f8 || (info1&0x7d)!=0x10) return nf_stop(f,"IO",v01,"L1");
        const char c=(char)nv_r64(v01,NV_RAX);
        if (f->stage==6 && f->serial_bytes<sizeof(nf_pass_line)-1 &&
            c==nf_pass_line[f->serial_bytes]) ++f->serial_bytes;
        else f->serial_bytes=sizeof(nf_pass_line);
        f->put(f->put_ctx,c);
        nv_w64(v01,NV_RIP,nv_r64(v01,NV_EXITINFO2));
        return 1;
    }
    const uint64_t rax=nv_r64(v01,NV_RAX);
    const NestedAction a=nested_svm_insn(s,code,gpr[1]);
    if (a==NESTED_FAULTED) {
        if (s->last_vector==6) ++f->ud; else ++f->gp;
        if (s->last_vector==6 && ((!f->stage && code==0x80 && !s->svme) ||
            (f->stage==1 && code==0x86 && s->svme))) ++f->stage;
        nf_kv(f,"HV:NESTED:FAULT:VEC=",s->last_vector); nf_kv(f,":EXIT=",code); nf_kv(f,":RIP=",rip);
        nf_kv(f,":SVME=",s->svme); nf_text(f,"\r\n");
        return 1;
    }
    if (a==NESTED_RESUME_GUEST_HV) {
        if (code==0x80) {
            if (f->stage==2 && s->last_check==NV_BAD_ASID_ZERO) ++f->stage;
            nf_kv(f,"HV:NESTED:REFLECT:EXIT=",NV_EXIT_INVALID); nf_kv(f,":CHECK=",(uint64_t)s->last_check);
            nf_kv(f,":VMCB12=",rax); nf_text(f,"\r\n");
        }
        return 1;
    }
    if (a==NESTED_RESUME_NESTED) {
        nf_kv(f,"HV:NESTED:VMRUN:VMCB12=",rax);
        nf_kv(f,":FLUSH=",v02[NV_TLB_CONTROL]); nf_text(f,"\r\n");
        return 1;
    }
    return nf_stop(f,a==NESTED_STOPPED ? "NESTED STOP" : "GUEST HYPERVISOR EXIT",v01,"L1");
}

/** The host's own verdict after the guest hypervisor halted: its PASS value
 * in EAX and its exact serial PASS line, two #UD (VMRUN without SVME, SKINIT), no #GP, one
 * VMEXIT_INVALID, three entries and three reflected exits (HLT, the NPF the
 * guest hypervisor's own NPT12 causes, HLT), the last one EXITCODE 78h at
 * nested RIP 1007h with AX = 4C32h, and at least two composed leaves. */
static inline int nested_fixture_passed(const NestedFixture *f)
{
    const uint8_t *v=nf_page(f,NF_VMCB01);
    return !f->stop && nv_r64(v,NV_EXITCODE)==0x78 && (uint32_t)nv_r64(v,NV_RAX)==0x50415353u &&
           f->stage==6 && f->serial_bytes==sizeof(nf_pass_line)-1 &&
           f->ud==2 && !f->gp && f->svm.invalids==1 && f->svm.vmruns==3 && f->svm.reflected==3 &&
           f->svm.last_exitcode==0x78 && f->rip02==0x1007 && (uint16_t)f->rax02==0x4c32 &&
           f->svm.npt.fills>=2 && !f->svm.in_guest;
}

/** Write the final HV:NESTED:DONE line. @return nested_fixture_passed(f). */
static inline int nested_fixture_done(const NestedFixture *f)
{
    const int pass=nested_fixture_passed(f);
    nf_text(f,pass ? "HV:NESTED:DONE:PASS" : "HV:NESTED:DONE:FAIL");
    nf_kv(f,":REFLECTED=",f->svm.reflected); nf_kv(f,":HIDDEN=",f->svm.hidden);
    nf_kv(f,":FILLS=",f->svm.npt.fills); nf_kv(f,":UD=",f->ud); nf_kv(f,":GP=",f->gp);
    nf_kv(f,":INVALID=",f->svm.invalids); nf_kv(f,":ENTRIES=",f->entries);
    nf_kv(f,":RAX=",nv_r64(nf_page(f,NF_VMCB01),NV_RAX)); nf_text(f,"\r\n");
    return pass;
}

#ifdef HV_NESTED_FIXTURE
/* ---- firmware glue: real SVM on the BSP, after ExitBootServices ---- */

/** Microsoft x64. vmcb_pa: VMCB to run; gpr: the 14-slot frame; host_ext_pa:
 * a distinct private page for the host's VMSAVE. Returns at #VMEXIT with the
 * host's VMLOAD-class state restored (firmware/w01_switch.asm). */
extern void W01Switch(UINTN vmcb_pa, UINT64 gpr[14], UINTN host_ext_pa);
extern int W01PrepareHostGdt(UINT8 *page, UINT8 gdtrs[20]);
extern void W01LoadGdtr(const UINT8 *gdtr);
extern const UINT8 NfStart[], NfUd[], NfTrap[], NfEnd[];

enum { StandaloneGuestPages=NF_PAGES };
typedef struct { UINT64 exitcode, rip, rax; } StandaloneSample;

static NestedFixture nested_fixture_state;

/* Polled COM1, as the stock profile's stock_uart: no interrupt, no init. */
static void nested_fixture_uart(void *ctx, char c)
{
    (void)ctx;
    for (unsigned n=0;n<1000000 && !(__inbyte(0x3f8+5)&0x20);++n) _mm_pause();
    __outbyte(0x3f8,(UINT8)c);
}

/** Read-only host preflight for this profile: AMD, running under a known
 * outer hypervisor (the same gate as EfiMain), BSP, SVM present and not in
 * use or disabled, interrupts and single-step off. Fills the host facts;
 * no MSR is written. Returns NULL or the refusal. */
static const char *nested_fixture_host(NestedFixtureHost *h, UINT64 *saved_efer)
{
    int r[4];
    __cpuid(r,0);
    if (r[0]<1 || r[1]!=0x68747541 || r[3]!=0x69746e65 || r[2]!=0x444d4163) return "AMD REQUIRED";
    __cpuid(r,1);
    if (!((UINT32)r[2]&(1u<<31)) || !(r[3]&(1u<<16)) || !(r[3]&(1u<<5))) return "VM PAT MSR REQUIRED";
    if (!(r[3]&(1u<<9)) || !(__readmsr(0x1b)&(1u<<8))) return "BSP REQUIRED";
    __cpuid(r,0x40000000);
    if ((r[1]!=0x7263694d || r[2]!=0x666f736f || r[3]!=0x76482074) &&
        (r[1]!=0x61774d56 || r[2]!=0x4d566572 || r[3]!=0x65726177)) return "VMWARE/HYPER V REQUIRED";
    __cpuid(r,(int)0x80000000u);
    if ((UINT32)r[0]<0x8000000au) return "NO SVM LEAF";
    __cpuid(r,(int)0x80000001u);
    if (!(r[2]&4) || !(r[3]&(1u<<20))) return "SVM NX REQUIRED";
    __cpuid(r,(int)0x80000008u);
    h->pa_bits=(uint8_t)r[0];
    __cpuid(r,(int)0x8000000au);
    h->np=(uint8_t)(r[3]&1); h->nrips=(uint8_t)((r[3]>>3)&1); h->flush_by_asid=(uint8_t)((r[3]>>6)&1);
    h->nasid=(UINT32)r[1];
    h->la57=(uint8_t)((__readcr4()>>12)&1);
    h->pat=__readmsr(0x277);
    if (__readmsr(MSR_VM_CR)&(1u<<4)) return "SVM DISABLED";
    const UINT64 efer=__readmsr(MSR_EFER);
    if (efer&SVME) return "SVM IN USE";
    if (__readeflags()&(0x100u|0x200u)) return "HOST DEBUG OR IF";
    *saved_efer=efer;
    return NULL;
}

/** Post-ExitBootServices entry of the l1-nested-svm profile. BSP only,
 * interrupts off; only the built-in integer-only blob (no XSTATE or DR0–3
 * switching). `reservation` is NF_PAGES contiguous identity-mapped
 * private pages. Enables EFER.SVME and NXE, runs the fixture under a bounded
 * entry budget, restores CR2, DR6, DR7, GDTR, VM_HSAVE_PA and EFER, and
 * returns NULL only when both the guest hypervisor and the host verdict
 * pass. `sample` receives the last reflected EXITCODE and the nested
 * guest's RIP and RAX for the screen. No EFI call, no device access except
 * polled COM1 output. */
static const char *run_standalone_l2(void *reservation, StandaloneSample *sample)
{
    UINT8 *base=(UINT8 *)reservation;
    NestedFixture *f=&nested_fixture_state;
    NestedFixtureHost host;
    UINT64 efer;
    sample->exitcode=~0ull; sample->rip=sample->rax=0;
    if (!base || ((UINTN)base&(EFI_PAGE_SIZE-1))) return "GUEST RESERVATION";
    __stosb((UINT8 *)&host,0,sizeof(host));
    const char *reason=nested_fixture_host(&host,&efer);
    if (reason) return reason;
    host.nxe=1; /* set together with SVME below */
    if (!nested_fixture_build(f,base,(UINTN)base,&host,NfStart,(UINTN)NfEnd-(UINTN)NfStart,
                              (UINTN)NfUd-(UINTN)NfStart,(UINTN)NfTrap-(UINTN)NfStart,
                              nested_fixture_uart,NULL)) return "FIXTURE LAYOUT";
    UINT8 gdtrs[20];
    if (!W01PrepareHostGdt(nf_page(f,NF_HOSTGDT),gdtrs)) return "HOST GDT";
    nf_kv(f,"HV:NESTED:RUN:ADMIT=",f->svm.admitted); nf_kv(f,":NASID=",host.nasid);
    nf_kv(f,":PA=",host.pa_bits); nf_text(f,"\r\n");

    const UINT64 cr2=__readcr2(), dr6=__readdr(6), dr7=__readdr(7);
    __writemsr(MSR_EFER,efer|SVME|0x800);
    const UINT64 hsave=__readmsr(MSR_HSAVE);
    __svm_clgi(); W01LoadGdtr(gdtrs+10);
    __writemsr(MSR_HSAVE,(UINTN)nf_page(f,NF_HOSTSAVE));
    do {
        if (f->entries>=NF_ENTRY_BUDGET) { f->stop="ENTRY BUDGET"; break; }
        UINT8 *vmcb=nested_fixture_prepare(f);
        W01Switch((UINTN)vmcb,(UINT64 *)nf_page(f,NF_GPR),(UINTN)nf_page(f,NF_EXTHOST));
    } while (nested_fixture_exit(f));
    __writecr2(cr2); __writedr(6,dr6); __writedr(7,dr7);
    __writemsr(MSR_HSAVE,hsave); W01LoadGdtr(gdtrs);
    __svm_stgi(); __writemsr(MSR_EFER,efer);

    sample->exitcode=f->svm.last_exitcode; sample->rip=f->rip02; sample->rax=f->rax02;
    if (nested_fixture_done(f)) return NULL;
    return f->stop ? f->stop : "FIXTURE VERDICT";
}
#endif
#endif
