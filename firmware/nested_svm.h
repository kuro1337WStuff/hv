/** @file Nested SVM session: what the host does when its guest acts as a
 * hypervisor.
 *
 * Role names as in nested_vmcb.h: the *host* is this hypervisor, the *guest
 * hypervisor* is its guest (runs on VMCB01 + NPT01), the *nested guest* is
 * the guest's guest (runs on the host's VMCB02 + NPT02, described by the
 * guest hypervisor's VMCB12 + NPT12).
 *
 * This file holds the state machine only: admission (CPUID, EFER.SVME,
 * VM_CR, VM_HSAVE_PA), the emulated VMRUN, VMLOAD, VMSAVE, STGI, CLGI,
 * INVLPGA and SKINIT, the virtual GIF, and the handling of every #VMEXIT
 * taken on VMCB02. It executes no privileged instruction: the host run loop
 * performs the actual VMRUN on whichever VMCB nested_svm_vmcb() names, with
 * the same general-purpose register frame and extended-state bank for both
 * (VMRUN/#VMEXIT switch only RAX, RSP and RIP), and feeds the exits back.
 * All guest memory is reached through nested_guest_ptr (NPT01 translation
 * plus the host's ownership predicate).
 *
 * One vCPU, one session, one VMCB02. AMD64 APM Vol. 2 (24593 r3.46) §15.4,
 * §15.5, §15.6, §15.7, §15.16, §15.17, §15.20, §15.25, §15.30; Vol. 3
 * VMRUN/VMLOAD/VMSAVE/STGI/CLGI/INVLPGA/SKINIT.
 */
#ifndef HV_NESTED_SVM_H
#define HV_NESTED_SVM_H
#include "nested_vmcb.h"
#include "nested_reflect.h"
#include "nested_npt.h"

#define NESTED_MSR_EFER      0xc0000080u
#define NESTED_MSR_VM_CR     0xc0010114u
#define NESTED_MSR_HSAVE_PA  0xc0010117u
#define NESTED_VM_CR_LOCK    (1ull<<3)
#define NESTED_VM_CR_SVMDIS  (1ull<<4)

enum {
    /** Smallest NPT02 arena per binding the session accepts: one instruction
     * can touch about twenty unrelated 4 KiB pages (code, operands, stack,
     * descriptor tables, the nested guest's own page-table pages), each of
     * which may need its own PDPT, PD and PT. A smaller arena could retire a
     * page the same instruction still needs and never make progress. */
    NESTED_ARENA_MIN_PAGES=64,
    /** Composed-table faults handled in a row at one nested-guest RIP and
     * RCX before the host stops: an instruction that keeps faulting without
     * its string count moving is not making progress. */
    NESTED_NPF_STREAK_LIMIT=256
};

/** Named reasons for a host stop. Values are stable: they appear in markers. */
typedef enum {
    NESTED_STOP_NONE=0,
    NESTED_STOP_VMCB02_INVALID=1,   /**< hardware VMEXIT_INVALID on VMCB02: host composition error */
    NESTED_STOP_NPT01_DENIED=2,     /**< NPT01 denies what NPT12 allows */
    NESTED_STOP_NPT01_TERMINAL=3,   /**< NPT01 reserved bit / unavailable / private frame / corrupt arena */
    NESTED_STOP_NPF_REPEAT=4,       /**< the same spurious nested page fault twice in a row */
    NESTED_STOP_NPF_LIVELOCK=5,     /**< NESTED_NPF_STREAK_LIMIT exceeded */
    NESTED_STOP_SVM_IN_NESTED=6,    /**< nested guest executed an SVM instruction or INVLPGA unintercepted */
    NESTED_STOP_SHUTDOWN=7,         /**< nested-guest shutdown the guest hypervisor does not intercept */
    NESTED_STOP_UNKNOWN_EXIT=8,     /**< EXITCODE the host never enabled */
    NESTED_STOP_VMCB12_LOST=9,      /**< VMCB12 no longer writable guest RAM at copy-back */
    NESTED_STOP_SINGLE_STEP=10,     /**< RFLAGS.TF set on an emulated SVM instruction */
    NESTED_STOP_PREFIX=11,          /**< emulated SVM instruction is not exactly three bytes */
    NESTED_STOP_NPT12_MODE=12,      /**< NP_ENABLE while the guest hypervisor is not in 4-level long mode */
    NESTED_STOP_EVENT_PENDING=13,   /**< a virtual interrupt for the guest hypervisor is armed at VMRUN/CLGI */
    NESTED_STOP_EXCEPTION_NESTING=14,/**< host-owned exception intercepted during another delivery */
    NESTED_STOP_ASID=15,            /**< VMCB01 uses the ASID reserved for VMCB02 */
    NESTED_STOP_MISUSE=16           /**< caller broke a precondition */
} NestedStop;

/** What the host run loop must do next. */
typedef enum {
    NESTED_NOT_MINE=0,        /**< not an SVM matter: continue with the loop's own dispatch */
    NESTED_RETIRE,            /**< MSR access done: the caller retires the instruction */
    NESTED_FAULTED,           /**< #UD or #GP(0) queued in VMCB01.EVENTINJ; RIP unchanged; run VMCB01 */
    NESTED_RESUME_GUEST_HV,   /**< VMCB01 is complete (instruction retired or #VMEXIT reflected): run it */
    NESTED_RESUME_NESTED,     /**< run VMCB02 */
    NESTED_HOST_EVENT,        /**< physical INTR/NMI/SMI/INIT while the nested guest ran: the loop's policy */
    NESTED_HOST_POLICY,       /**< exit only the host's own plan asked for: the loop emulates or stops */
    NESTED_HOST_NPT01_FAULT,  /**< NPT01 fault of a nested guest without NPT12: the loop's NPT01 owner */
    NESTED_STOPPED            /**< terminal for the host; reason in NestedSvm.stop */
} NestedAction;

/** One-time wiring. Every pointer is host-private memory that no guest
 * mapping reaches; `*_pa` are the host-physical addresses hardware needs. */
typedef struct {
    NestedCaps caps;            /**< offer to the guest hypervisor; asid02 != VMCB01's ASID */
    NestedNptEnv env;           /**< NPT01 root, memory callbacks, widths, host PAT */
    uint8_t *vmcb01;            /**< the host's VMCB for the guest hypervisor */
    uint8_t *vmcb02;            /**< one page */
    uint8_t *snap12;            /**< one page: VMCB12 snapshot */
    uint8_t *msrpm02;           /**< two pages: merged MSRPM for VMCB02 */
    uint8_t *iopm02;            /**< three pages: merged IOPM for VMCB02 */
    uint8_t *msrpm12;           /**< two pages: snapshot of the guest hypervisor's MSRPM */
    uint8_t *iopm12;            /**< three pages: snapshot of its IOPM */
    uint64_t msrpm02_pa, iopm02_pa;
    const uint8_t *msrpm01;     /**< the host's MSRPM for the guest hypervisor (policy), 8 KiB */
    const uint8_t *iopm01;      /**< the host's IOPM for the guest hypervisor (policy), 12 KiB */
    uint64_t *arena;            /**< NN_BINDINGS * arena_pages pages for NPT02 */
    uint64_t arena_pa;
    NestedNptPage *arena_meta;  /**< NN_BINDINGS * arena_pages records */
    uint32_t arena_pages;       /**< per binding, >= NESTED_ARENA_MIN_PAGES */
    /* Host facts, read from CPUID/CR/MSR at run time by the caller. */
    uint8_t host_np;            /**< CPUID Fn8000_000A_EDX[0] */
    uint8_t host_nrips;         /**< CPUID Fn8000_000A_EDX[3] */
    uint8_t host_nxe;           /**< host EFER.NXE (NX honoured in nested tables) */
    uint8_t host_la57;          /**< host CR4.LA57 (must be 0: four-level nested walk) */
    uint32_t host_nasid;        /**< CPUID Fn8000_000A_EBX */
} NestedSvmSetup;

typedef struct {
    NestedSvmSetup w;           /**< wiring (env.pat12 / env.nxe12 refreshed at each VMRUN) */
    NestedNpt npt;
    /* guest-visible architectural state */
    uint8_t admitted;           /**< this processor may host a nested guest */
    uint8_t svme;               /**< guest-visible EFER.SVME (VMCB01.EFER.SVME itself is always 1) */
    uint8_t gif;                /**< guest hypervisor's global interrupt flag */
    uint64_t vm_cr, hsave_pa;
    /* the current or last nested run */
    uint8_t in_guest;           /**< VMCB02 is the VMCB to run */
    uint8_t np12, have_msrpm12, have_iopm12, last_valid, last_np12;
    unsigned binding;
    uint64_t vmcb12_gpa, inj02, next_rip12;
    uint32_t ctl12[6];          /**< VMCB12 intercept words as snapshotted */
    uint32_t last_asid12;
    uint64_t last_ncr3_12, last_vmcb12_gpa;
    NestedHost host;
    /* nested-page-fault progress trackers */
    uint8_t spur_armed;
    uint64_t spur_gpa, spur_info, streak_rip, streak_rcx;
    uint32_t streak;
    /* observations for markers and tests */
    NestedStop stop;
    NestedVmcbCheck last_check; /**< why the last VMRUN was reflected as VMEXIT_INVALID */
    uint8_t last_vector;        /**< exception queued by the last NESTED_FAULTED (6 or 13) */
    NestedNptFault last_fault;
    uint64_t last_exitcode, last_info1, last_info2;
    uint64_t vmruns, invalids, reflected, hidden, refused;
} NestedSvm;

static inline NestedAction nested_stop(NestedSvm *s, NestedStop why)
{
    s->stop=why;
    return NESTED_STOPPED;
}

/** Wire the session and decide admission (figure "virtualization levels",
 * section 5). Eligible iff the host has nested paging and NRIPS, runs with
 * EFER.NXE = 1 and four-level paging, physical-address widths are 12..52
 * with the guest's not above the host's, the ASID reserved for VMCB02 exists,
 * the offered EFER mask contains SVME, and all private storage was reserved
 * with an arena of at least NESTED_ARENA_MIN_PAGES per binding.
 * @return 1 when admitted. On 0 the session stays fail-closed: CPUID shows
 *         no SVM and an EFER.SVME write is refused. */
static inline int nested_svm_init(NestedSvm *s, const NestedSvmSetup *setup)
{
    NESTED_ZERO(s,sizeof(*s));
    NESTED_COPY(&s->w,setup,sizeof(s->w));  /* no struct assignment: firmware has no memcpy */
    s->gif=1;
    const NestedSvmSetup *w=&s->w;
    if (!w->host_np || !w->host_nrips || !w->host_nxe || w->host_la57 ||
        w->env.host_pa_bits<12 || w->env.host_pa_bits>52 ||
        w->caps.guest_pa_bits<12 || w->caps.guest_pa_bits>w->env.host_pa_bits ||
        w->env.guest_pa_bits!=w->caps.guest_pa_bits ||
        !w->caps.asid02 || w->caps.asid02>=w->host_nasid || w->caps.guest_nasid<2 ||
        !(w->caps.efer_valid&NV_EFER_SVME) ||
        !w->env.mem || !w->env.private_frame ||
        !w->vmcb01 || !w->vmcb02 || !w->snap12 || !w->msrpm02 || !w->iopm02 ||
        !w->msrpm12 || !w->iopm12 || !w->msrpm01 || !w->iopm01 ||
        w->arena_pages<NESTED_ARENA_MIN_PAGES ||
        !nested_npt_init(&s->npt,w->arena,w->arena_pa,w->arena_meta,w->arena_pages)) return 0;
    s->admitted=1;
    return 1;
}

/** The VMCB the host loop must run next (VMCB02 while a nested guest is live). */
static inline uint8_t *nested_svm_vmcb(const NestedSvm *s) { return s->in_guest ? s->w.vmcb02 : s->w.vmcb01; }

/** Guest hypervisor's GIF. While it is 0 the host loop must hold every
 * virtual INTR, NMI and INIT for the guest hypervisor (APM §15.17). */
static inline int nested_svm_gif(const NestedSvm *s) { return s->gif; }

/** Adjust one guest CPUID leaf for nested SVM; a no-op unless admitted.
 * Only what is implemented is shown: Fn8000_0000 EAX reaches 8000_000Ah,
 * Fn8000_0001_ECX[2] SVM, Fn8000_000A = {SvmRev 1, NASID, 0, NP | NRIPS}.
 * @param leaf  the guest's EAX input; a..d hold the caller's reply so far. */
static inline void nested_svm_cpuid(const NestedSvm *s, uint32_t leaf, uint32_t *a, uint32_t *b,
                                    uint32_t *c, uint32_t *d)
{
    if (!s->admitted) return;
    if (leaf==0x80000000u) { if (*a<0x8000000au) *a=0x8000000au; }
    else if (leaf==0x80000001u) *c|=1u<<2;
    else if (leaf==0x8000000au) { *a=1; *b=s->w.caps.guest_nasid; *c=0; *d=(1u<<0)|(1u<<3); }
}

/* Queue a contributory exception for the guest hypervisor (APM §15.20). */
static inline NestedAction nested_fault(NestedSvm *s, unsigned vector)
{
    nv_w64(s->w.vmcb01,NV_EVENTINJ,vector|(3u<<8)|(vector==13?1u<<11:0u)|(1u<<31));
    s->last_vector=(uint8_t)vector;
    return NESTED_FAULTED;
}

/** Guest-visible EFER.SVME for an EFER read (the caller supplies the rest). */
static inline uint64_t nested_svm_efer_read(const NestedSvm *s, uint64_t other_bits)
{
    return (other_bits&~NV_EFER_SVME)|(s->svme?NV_EFER_SVME:0);
}

/** Apply the SVME bit of a guest EFER write (APM §15.4, §15.30.1).
 * @param requested  the full value the guest writes.
 * @return 1 accepted (the caller processes the other bits and retires);
 *         0 refused: SVME requested while not admitted or VM_CR.SVMDIS = 1.
 *         The caller then delivers #GP(0) (nested_svm_gp) and changes nothing.
 * Clearing SVME ends nested operation: composed tables dropped, GIF = 1. */
static inline int nested_svm_efer_write(NestedSvm *s, uint64_t requested)
{
    const int want=(requested&NV_EFER_SVME)!=0;
    if (want && !s->svme) {
        if (!s->admitted || (s->vm_cr&NESTED_VM_CR_SVMDIS)) return 0;
        s->svme=1;
    } else if (!want && s->svme) {
        s->svme=0; s->gif=1; s->last_valid=0;
        nested_npt_invalidate_all(&s->npt);
    }
    return 1;
}

/** Queue #GP(0) for the guest hypervisor; RIP is left at the instruction. */
static inline NestedAction nested_svm_gp(NestedSvm *s) { return nested_fault(s,13); }

/** RDMSR/WRMSR of VM_CR (C001_0114h) and VM_HSAVE_PA (C001_0117h).
 * @param write  0 read (result in *value), nonzero write (*value is EDX:EAX).
 * @return NESTED_NOT_MINE for any other MSR; NESTED_RETIRE when done;
 *         NESTED_FAULTED when the write takes #GP(0):
 *         VM_CR: a bit above 4 set, or SVMDIS set while SVME = 1 (whatever
 *         LOCK says); with LOCK = 1 the LOCK and SVMDIS bits keep their
 *         values (§15.30.1). DPD, R_INIT and DIS_A20M are stored only.
 *         VM_HSAVE_PA: not 4 KiB aligned, or at/above the guest's physical
 *         address limit (§15.30.4). The value is stored, never dereferenced. */
static inline NestedAction nested_svm_msr(NestedSvm *s, uint32_t msr, int write, uint64_t *value)
{
    if (msr==NESTED_MSR_VM_CR) {
        if (!write) { *value=s->vm_cr; return NESTED_RETIRE; }
        if ((*value>>5) || ((*value&NESTED_VM_CR_SVMDIS) && s->svme)) return nested_svm_gp(s);
        s->vm_cr=(s->vm_cr&NESTED_VM_CR_LOCK)
            ? (*value&7)|(s->vm_cr&(NESTED_VM_CR_LOCK|NESTED_VM_CR_SVMDIS)) : *value;
        return NESTED_RETIRE;
    }
    if (msr==NESTED_MSR_HSAVE_PA) {
        if (!write) { *value=s->hsave_pa; return NESTED_RETIRE; }
        if ((*value&0xfff) || (*value>>s->w.caps.guest_pa_bits)) return nested_svm_gp(s);
        s->hsave_pa=*value;
        return NESTED_RETIRE;
    }
    return NESTED_NOT_MINE;
}

/* Copy `pages` whole pages of guest-hypervisor memory into a private snapshot. */
static inline int nested_snapshot(NestedSvm *s, uint8_t *dst, uint64_t gpa1, unsigned pages)
{
    for (unsigned i=0;i<pages;++i) {
        const uint8_t *p=nested_guest_ptr(&s->w.env,(gpa1&~0xfffull)+(uint64_t)i*NV_PAGE,0,NULL);
        if (!p) return 0;
        NESTED_COPY(dst+(size_t)i*NV_PAGE,p,NV_PAGE);
    }
    return 1;
}

/* §15.5.1: without nested paging, a legacy-PAE nested guest has its four
 * PDPEs read at VMRUN; a reserved bit is illegal state. VMCB02 always runs
 * with nested paging, so hardware would not perform this check for us. */
static inline int nested_pae_pdpes_ok(NestedSvm *s, const uint8_t *vmcb12)
{
    const uint64_t cr0=nv_r64(vmcb12,NV_CR0), cr4=nv_r64(vmcb12,NV_CR4), efer=nv_r64(vmcb12,NV_EFER);
    if ((nv_r64(vmcb12,NV_NP)&1) || !(cr0&NV_CR0_PG) || !(cr4&NV_CR4_PAE) || (efer&NV_EFER_LME)) return 1;
    const uint64_t rsv=0x1e6ull|~((1ull<<s->w.caps.guest_pa_bits)-1);
    const uint64_t *pdpt=(const uint64_t *)nested_guest_ptr(&s->w.env,nv_r64(vmcb12,NV_CR3)&0xffffffe0ull,0,NULL);
    if (!pdpt) return 0;
    for (unsigned i=0;i<4;++i) if ((pdpt[i]&1) && (pdpt[i]&rsv)) return 0;
    return 1;
}

static inline NestedAction nested_retire(NestedSvm *s)
{
    uint8_t *v=s->w.vmcb01;
    nv_w64(v,NV_RIP,nv_r64(v,NV_NRIP));
    nv_w64(v,NV_RFLAGS,nv_r64(v,NV_RFLAGS)&~(1ull<<16));
    return NESTED_RESUME_GUEST_HV;
}

/* The emulated VMRUN after the common instruction checks. */
static inline NestedAction nested_vmrun(NestedSvm *s, uint64_t rax)
{
    NestedSvmSetup *w=&s->w;
    uint8_t *v01=w->vmcb01, *snap=w->snap12;
    if ((rax&0xfff) || (rax>>w->caps.guest_pa_bits)) return nested_svm_gp(s);
    /* The page must be guest RAM the guest hypervisor itself may write:
     * #VMEXIT stores into it. Outside RAM or host-private: refused, unread. */
    uint8_t *live=nested_guest_ptr(&w->env,rax,1,NULL);
    if (!live) { ++s->refused; return nested_svm_gp(s); }
    if (nv_r32(v01,NV_ASID)==w->caps.asid02) return nested_stop(s,NESTED_STOP_ASID);
    if (nv_r64(v01,NV_INT_CTL)&NV_INT_V_IRQ) return nested_stop(s,NESTED_STOP_EVENT_PENDING);
    NESTED_COPY(snap,live,NV_PAGE);

    NestedVmcbCheck check=nested_vmcb12_check(snap,&w->caps,nv_r64(v01,NV_CR0));
    const uint32_t i3=nv_r32(snap,NV_INTERCEPT_3);
    const int np12=(int)(nv_r64(snap,NV_NP)&1);
    s->have_msrpm12=(i3&NV_I3_MSR)!=0;
    s->have_iopm12=(i3&NV_I3_IOIO)!=0;
    if (check==NV_OK && s->have_msrpm12 && !nested_snapshot(s,w->msrpm12,nv_r64(snap,NV_MSRPM_PA),2)) check=NV_BAD_MAP_ACCESS;
    if (check==NV_OK && s->have_iopm12 && !nested_snapshot(s,w->iopm12,nv_r64(snap,NV_IOPM_PA),3)) check=NV_BAD_MAP_ACCESS;
    if (check==NV_OK && !nested_pae_pdpes_ok(s,snap)) check=NV_BAD_PAE_PDPE;
    if (check!=NV_OK) {
        /* #VMEXIT(VMEXIT_INVALID), APM §15.5.1 and §15.6: the guest
         * hypervisor continues after its VMRUN with GIF = 0, breakpoints
         * disabled and the CR2/DR6 that VMRUN had already loaded. */
        nested_vmcb12_invalid(live);
        nv_w64(v01,NV_DR7,0x400);
        nv_w64(v01,NV_CR2,nv_r64(snap,NV_CR2));
        nv_w64(v01,NV_DR6,nv_r64(snap,NV_DR6));
        s->gif=0; s->last_check=check; ++s->invalids;
        s->last_exitcode=NV_EXIT_INVALID; s->last_info1=s->last_info2=0;
        return nested_retire(s);
    }
    /* NPT12 is walked as four-level long-mode tables (§15.25.3: the nested
     * walk uses the paging mode of the hypervisor that executed VMRUN). */
    if (np12 && (!(nv_r64(v01,NV_EFER)&NV_EFER_LMA) || (nv_r64(v01,NV_CR4)&(1ull<<12))))
        return nested_stop(s,NESTED_STOP_NPT12_MODE);

    const uint32_t asid12=nv_r32(snap,NV_ASID);
    const uint64_t ncr3_12=nv_r64(snap,NV_NCR3)&NN_ADDR;
    int flush=!s->last_valid || asid12!=s->last_asid12 || rax!=s->last_vmcb12_gpa ||
              np12!=s->last_np12 || (np12 && ncr3_12!=s->last_ncr3_12);
    if (snap[NV_TLB_CONTROL]) {
        /* TLB_CONTROL 01h flushes every ASID (§15.16.1): all compositions,
         * the nested ASID and the guest hypervisor's own translations. */
        nested_npt_invalidate_all(&s->npt);
        nv_w8(v01,NV_TLB_CONTROL,1);
        flush=1;
    }
    uint64_t root=0;
    if (np12) {
        w->env.pat12=nv_r64(v01,NV_G_PAT);
        w->env.nxe12=(uint8_t)((nv_r64(v01,NV_EFER)&NV_EFER_NXE)!=0);
        s->binding=nested_npt_bind(&s->npt,ncr3_12,asid12,0);
        if (nested_npt_take_flush(&s->npt,s->binding)) flush=1;
        root=nested_npt_root(&s->npt,s->binding);
    }
    nested_merge_map(w->msrpm02,s->have_msrpm12?w->msrpm12:NULL,w->msrpm01,NV_MSRPM_BYTES);
    nested_merge_map(w->iopm02,s->have_iopm12?w->iopm12:NULL,w->iopm01,NV_IOPM_BYTES);
    nested_host_save(&s->host,v01,nv_r64(v01,NV_NRIP));
    nested_vmcb02_build(w->vmcb02,snap,v01,&w->caps,w->iopm02_pa,w->msrpm02_pa,root,flush);

    static const unsigned words[]={NV_INTERCEPT_CR,NV_INTERCEPT_DR,NV_INTERCEPT_EXC,
                                   NV_INTERCEPT_3,NV_INTERCEPT_4,NV_INTERCEPT_5};
    for (unsigned i=0;i<6;++i) s->ctl12[i]=nv_r32(snap,words[i]);
    s->np12=(uint8_t)np12; s->vmcb12_gpa=rax;
    s->next_rip12=nv_r64(snap,NV_NRIP);
    s->inj02=(nv_r32(snap,NV_EVENTINJ)&(1u<<31)) ? nv_r64(snap,NV_EVENTINJ) : 0;
    s->last_valid=1; s->last_asid12=asid12; s->last_ncr3_12=ncr3_12; s->last_vmcb12_gpa=rax;
    s->last_np12=(uint8_t)np12;
    s->spur_armed=0; s->streak=0;
    s->in_guest=1; s->gif=1; ++s->vmruns;
    return NESTED_RESUME_NESTED;
}

/** Emulate one intercepted SVM instruction of the guest hypervisor.
 *
 * @param exitcode  VMCB01 EXITCODE: 7Ah INVLPGA, 80h VMRUN, 82h VMLOAD,
 *                  83h VMSAVE, 84h STGI, 85h CLGI, 86h SKINIT.
 * @param rcx       the guest's RCX (INVLPGA's ASID operand).
 * @return NESTED_NOT_MINE for any other code or while a nested guest is
 *   live; NESTED_FAULTED: #UD (SKINIT always; any of them with guest
 *   EFER.SVME = 0) or #GP(0) (CPL > 0; rAX not a 4 KiB-aligned address below
 *   the guest's limit; rAX not guest RAM with the access the instruction
 *   needs, which includes any host-private frame);
 *   NESTED_RESUME_GUEST_HV: retired (RIP <- nRIP), including a VMRUN whose
 *   VMCB12 failed a consistency check (VMCB12.EXITCODE = -1, GIF = 0);
 *   NESTED_RESUME_NESTED: VMRUN entered, VMCB02 built;
 *   NESTED_STOPPED: a case this host does not emulate (single-step over the
 *   instruction, a prefixed encoding, NP_ENABLE outside long mode, an armed
 *   virtual interrupt).
 * rAX is RAX in 64-bit code and EAX otherwise. VMLOAD/VMSAVE move the
 * §15.5.2 state between the named page and VMCB01's save area, where the
 * guest hypervisor's live values are kept. STGI/CLGI set and clear the
 * virtual GIF. INVLPGA with ECX = 0 requests a TLB flush for VMCB01, any
 * other ASID drops the compositions made for it.
 */
static inline NestedAction nested_svm_insn(NestedSvm *s, uint64_t exitcode, uint64_t rcx)
{
    uint8_t *v=s->w.vmcb01;
    if (s->in_guest || !(exitcode==0x7a || exitcode==0x80 || (exitcode>=0x82 && exitcode<=0x86)))
        return NESTED_NOT_MINE;
    if (!s->svme || exitcode==0x86) return nested_fault(s,6);
    if (v[NV_CPL]) return nested_svm_gp(s);
    if (nv_r64(v,NV_RFLAGS)&0x100) return nested_stop(s,NESTED_STOP_SINGLE_STEP);
    if (nv_r64(v,NV_NRIP)-nv_r64(v,NV_RIP)!=3) return nested_stop(s,NESTED_STOP_PREFIX);
    const int wide=(nv_r16(v,NV_CS+2)&0x200) && (nv_r64(v,NV_EFER)&NV_EFER_LMA);
    const uint64_t rax=wide ? nv_r64(v,NV_RAX) : (uint32_t)nv_r64(v,NV_RAX);
    switch (exitcode) {
    case 0x80: return nested_vmrun(s,rax);
    case 0x82: case 0x83: {
        if ((rax&0xfff) || (rax>>s->w.caps.guest_pa_bits)) return nested_svm_gp(s);
        uint8_t *page=nested_guest_ptr(&s->w.env,rax,exitcode==0x83,NULL);
        if (!page) { ++s->refused; return nested_svm_gp(s); }
        if (exitcode==0x82) nested_vmload_state_copy(v,page); else nested_vmload_state_copy(page,v);
        break;
    }
    case 0x84: s->gif=1; break;
    case 0x85:
        if (nv_r64(v,NV_INT_CTL)&NV_INT_V_IRQ) return nested_stop(s,NESTED_STOP_EVENT_PENDING);
        s->gif=0; break;
    default: /* 7Ah INVLPGA */
        if (!(uint32_t)rcx) nv_w8(v,NV_TLB_CONTROL,1);
        else nested_npt_invalidate_asid(&s->npt,(uint32_t)rcx);
        break;
    }
    return nested_retire(s);
}

/** Prepare VMCB02 for another run without telling the guest hypervisor
 * (figure step 6a). An event whose delivery the exit interrupted is put back
 * (APM §15.7.2): the event the guest hypervisor injected is re-injected
 * whatever its type, with its nRIP; otherwise external interrupts, NMIs and
 * exceptions other than INT3/INTO are re-injected and instruction-raised
 * events simply re-execute. A pending NPT02 flush becomes TLB_CONTROL.
 * Also the tail a host loop uses after it handled NESTED_HOST_POLICY or
 * NESTED_HOST_EVENT itself.
 * @return NESTED_RESUME_NESTED, or NESTED_STOPPED on misuse. */
static inline NestedAction nested_svm_rerun(NestedSvm *s)
{
    uint8_t *v=s->w.vmcb02;
    if (!s->in_guest) return nested_stop(s,NESTED_STOP_MISUSE);
    const uint64_t intinfo=nv_r64(v,NV_EXITINTINFO);
    uint64_t inject=0;
    if (intinfo&(1u<<31)) {
        const unsigned type=(unsigned)(intinfo>>8)&7, vector=(unsigned)intinfo&0xff;
        if (s->inj02 && (uint32_t)intinfo==(uint32_t)s->inj02) {
            inject=s->inj02;
            nv_w64(v,NV_NRIP,s->next_rip12);
        } else {
            s->inj02=0;
            if (type==0 || type==2 || (type==3 && vector!=3 && vector!=4)) inject=intinfo;
        }
    } else s->inj02=0;
    nv_w64(v,NV_EVENTINJ,inject);
    const int flush=s->np12 && nested_npt_take_flush(&s->npt,s->binding);
    nv_w8(v,NV_TLB_CONTROL,(uint8_t)(flush ? (s->w.caps.flush_by_asid ? 3 : 1) : 0));
    nv_w64(v,NV_CLEAN,0);
    nv_w64(v,NV_EXITCODE,NV_EXIT_INVALID);
    ++s->hidden;
    return NESTED_RESUME_NESTED;
}

/* Figure step 6b: copy the exit into VMCB12 and make VMCB01 the guest
 * hypervisor just after its VMRUN, GIF = 0. */
static inline NestedAction nested_reflect(NestedSvm *s, uint64_t exitcode, uint64_t info1,
                                          uint64_t info2, uint64_t intinfo)
{
    NestedSvmSetup *w=&s->w;
    uint8_t *live=nested_guest_ptr(&w->env,s->vmcb12_gpa,1,NULL);
    if (!live) return nested_stop(s,NESTED_STOP_VMCB12_LOST);
    nested_vmcb12_exit(live,w->vmcb02,s->np12,exitcode,info1,info2,intinfo);
    nested_vmload_state_copy(w->vmcb01,w->vmcb02);
    nv_w64(w->vmcb01,NV_CR2,nv_r64(w->vmcb02,NV_CR2));
    nv_w64(w->vmcb01,NV_DR6,nv_r64(w->vmcb02,NV_DR6));
    nested_host_restore(w->vmcb01,&s->host);
    s->gif=0; s->in_guest=0; s->inj02=0; ++s->reflected;
    s->last_exitcode=exitcode; s->last_info1=info1; s->last_info2=info2;
    return NESTED_RESUME_GUEST_HV;
}

/** Handle the #VMEXIT just taken on VMCB02.
 *
 * @param rcx  the nested guest's RCX at the exit (MSR number for 7Ch; string
 *             count for the progress tracker).
 * @return
 *  - NESTED_RESUME_GUEST_HV: reflected. VMCB12 holds the nested guest's
 *    state, EXITCODE, EXITINFO1, EXITINFO2, EXITINTINFO and nRIP; VMCB01 is
 *    the guest hypervisor after its VMRUN with GIF = 0.
 *  - NESTED_RESUME_NESTED: handled by the host (composed-table miss
 *    materialized, spurious fault, or a host-only exception given back to
 *    the nested guest); VMCB01 and VMCB12 untouched.
 *  - NESTED_HOST_EVENT / NESTED_HOST_POLICY / NESTED_HOST_NPT01_FAULT: the
 *    exit belongs to the host loop; VMCB02 is unchanged. After handling it
 *    the loop calls nested_svm_rerun, or stops.
 *  - NESTED_STOPPED: terminal; NestedSvm.stop names it. Nothing was
 *    reflected and no mapping was widened.
 * A nested page fault is classified by nested_npt_fault: denied or
 * misconfigured by NPT12 -> reflected with EXITINFO1 from that walk and
 * EXITINFO2 = the faulting address; denied by NPT01 -> stop.
 */
static inline NestedAction nested_svm_exit(NestedSvm *s, uint64_t rcx)
{
    NestedSvmSetup *w=&s->w;
    uint8_t *v=w->vmcb02;
    if (!s->in_guest) return nested_stop(s,NESTED_STOP_MISUSE);
    const uint64_t code=nv_r64(v,NV_EXITCODE), info1=nv_r64(v,NV_EXITINFO1);
    const uint64_t info2=nv_r64(v,NV_EXITINFO2), intinfo=nv_r64(v,NV_EXITINTINFO);
    const NestedOwner owner=nested_exit_owner(code,info1,s->ctl12,
        s->have_msrpm12?w->msrpm12:NULL,s->have_iopm12?w->iopm12:NULL,(uint32_t)rcx);
    if (owner!=NESTED_OWNER_NPF) { s->spur_armed=0; s->streak=0; }
    switch (owner) {
    case NESTED_OWNER_REFLECT: return nested_reflect(s,code,info1,info2,intinfo);
    case NESTED_OWNER_HOST_EVENT: return NESTED_HOST_EVENT;
    case NESTED_OWNER_HOST_POLICY: return NESTED_HOST_POLICY;
    case NESTED_OWNER_STOP_INVALID: return nested_stop(s,NESTED_STOP_VMCB02_INVALID);
    case NESTED_OWNER_STOP_SVM_INSN: return nested_stop(s,NESTED_STOP_SVM_IN_NESTED);
    case NESTED_OWNER_STOP_SHUTDOWN: return nested_stop(s,NESTED_STOP_SHUTDOWN);
    case NESTED_OWNER_STOP_UNKNOWN: return nested_stop(s,NESTED_STOP_UNKNOWN_EXIT);
    case NESTED_OWNER_HOST_REINJECT: {
        /* Only the host intercepts this vector: the nested guest takes its
         * own exception. INT3/INTO report the instruction's RIP (§15.12)
         * and inject as traps (§15.20), so RIP moves to nRIP first. */
        const unsigned vector=(unsigned)(code-0x40);
        const int has_error=vector==8 || (vector>=10 && vector<=14) || vector==17 || vector==21 ||
                            vector==29 || vector==30;
        if (intinfo&(1u<<31)) return nested_stop(s,NESTED_STOP_EXCEPTION_NESTING);
        if (vector==3 || vector==4) nv_w64(v,NV_RIP,nv_r64(v,NV_NRIP));
        if (vector==14) nv_w64(v,NV_CR2,info2);
        const NestedAction a=nested_svm_rerun(s);
        nv_w64(v,NV_EVENTINJ,vector|(3u<<8)|(has_error?1u<<11:0u)|(1u<<31)|
                             (has_error?(uint64_t)(uint32_t)info1<<32:0));
        return a;
    }
    default: break; /* NESTED_OWNER_NPF */
    }
    if (!s->np12) return NESTED_HOST_NPT01_FAULT;
    const NestedNptFault f=nested_npt_fault(&s->npt,s->binding,&w->env,info2,info1);
    NESTED_COPY(&s->last_fault,&f,sizeof(f));
    switch (f.status) {
    case NN_L1_DENIED: case NN_L1_MISCONFIG:
        s->spur_armed=0; s->streak=0;
        return nested_reflect(s,0x400,f.info1,info2,intinfo);
    case NN_L0_DENIED: return nested_stop(s,NESTED_STOP_NPT01_DENIED);
    case NN_L0_TERMINAL: return nested_stop(s,NESTED_STOP_NPT01_TERMINAL);
    case NN_SPURIOUS:
        if (s->spur_armed && s->spur_gpa==info2 && s->spur_info==info1)
            return nested_stop(s,NESTED_STOP_NPF_REPEAT);
        s->spur_armed=1; s->spur_gpa=info2; s->spur_info=info1;
        break;
    default: s->spur_armed=0; break; /* NN_FILLED */
    }
    const uint64_t rip=nv_r64(v,NV_RIP);
    if (s->streak && rip==s->streak_rip && rcx==s->streak_rcx) {
        if (++s->streak>NESTED_NPF_STREAK_LIMIT) return nested_stop(s,NESTED_STOP_NPF_LIVELOCK);
    } else { s->streak=1; s->streak_rip=rip; s->streak_rcx=rcx; }
    return nested_svm_rerun(s);
}
#endif
