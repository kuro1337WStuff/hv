/** @file Stopped, ordinary single-BSP CPU for the cold stock OVMF board.
 * AMD APM vol. 2 §§15.5–15.12, 15.20, Appendix B; vol. 3 CPUID, MOV CR,
 * MOV DR, RDMSR, WRMSR, RDTSC, XSETBV. State is the guest VMCB plus
 * RunGprGuest's private integer bank. Each handler owns one exit kind
 * (stock_exit_table.h) and returns a verdict that the loop applies
 * (stock_exit_dispatch.h). Input outside a contract table is never answered
 * with dummy data: it stops or injects, with a named marker. The one
 * exception is a CPUID leaf outside the policy, which has no fault to
 * inject and is answered with zero (stock_exit_cpuid).
 */
#ifndef HV_STOCK_CPU_EXIT_H
#define HV_STOCK_CPU_EXIT_H
#include "hv_config.h"
#include "stock_gpr.h"
#include "stock_cr4.h"
#include "stock_xapic.h"
#include "stock_event.h"
#include "stock_hypercall.h"
#include "stock_exit_dispatch.h"
#include "stock_exit_cpuid.h"
#include "stock_exit_msr.h"
#include "w01_memory.h" /* StockArena, w01_page; after the VMCB layout */

#define STOCK_CPU_EFER      (SVME|0xd01ull) /* LME, LMA, NXE, SCE; SVME internal only */
#define STOCK_EFER_RAZ      0xfeull         /* bits 7:1 */
_Static_assert((STOCK_APIC_BASE|0x900u)==UINT64_C(0xfee00900),"APIC_BASE contract row");

/* Cold BSP admission only. The caller also owns CPU identity, actual host
 * SVM/XSAVE/debug/interrupt/GDT admission and lifetime of the BSP. A non-SEV
 * VMLOAD does not switch TSC_AUX and there is no RDPID intercept: require the
 * actual dedicated BSP's auxiliary value to equal the board's ID. Refuse when
 * we cannot check it. The guest's TSC and TSC_AUX MSRs are software values (MSR
 * contract); RDTSCP is not in the virtual CPU and injects #UD.
 * Every flag of STOCK_CPU_BASIC_EDX and STOCK_CPU_EXT_EDX is required of
 * the host, so those two words tell the guest of nothing the processor
 * under it lacks. The flags of STOCK_CPU_BASIC_ECX and STOCK_CPU_EXT_ECX
 * are not required here. */
#ifdef _MSC_VER
static inline int stock_cpu_host_ready(UINT32 *vector5)
{
    int h[4];
    __cpuid(h,0);
    if (!vector5 || (UINT32)h[0]<7 || h[1]!=0x68747541 || h[3]!=0x69746e65 || h[2]!=0x444d4163) return 0;
    __cpuid(h,1);
    if (((UINT32)h[3]&(STOCK_CPU_BASIC_EDX|0x80u))!=(STOCK_CPU_BASIC_EDX|0x80u)) return 0;
    __cpuidex(h,7,0);
    UINT32 mask=(h[1]&(1u<<10))?(1u<<2):0; /* INVPCID */
    int rdpid=(h[2]&(1u<<22))!=0;
    __cpuid(h,(int)0x80000000u);
    if ((UINT32)h[0]<0x8000000au) return 0;
    __cpuid(h,(int)0x80000001u);
    if (((UINT32)h[3]&STOCK_CPU_EXT_EDX)!=STOCK_CPU_EXT_EDX || !(h[2]&4) ||
        (!rdpid && !(h[3]&(1u<<27)))) return 0;
    __cpuid(h,(int)0x80000008u);
    if (h[1]&(1u<<3)) mask|=1u; /* INVLPGB */
    __cpuid(h,(int)0x8000000au);
    if ((h[3]&0x89)!=0x89 || (UINT32)h[1]<2 || ((mask&1) && !(h[3]&(1u<<24)))) return 0;
    if (h[3]&(1u<<24)) mask|=1u<<4; /* TLBSYNC intercept present */
    if (__readmsr(0xc0000103u)!=0) return 0;
    *vector5=mask;
    return 1;
}

/** Read the calling processor's CPUID for the guest's table and the boot line.
 * Call once, on the first processor, before the first entry. A leaf above the
 * processor's largest function stays zero: the manual gives no value for it
 * (vol. 3 §E.2, p. 1954). Fn8000_001D is read only with TopologyExtensions, up
 * to the subleaf of cache type 0 (p. 1993), Fn8000_0026 up to that of level
 * type 0 (p. 2005); what does not fit StockCpuidListed is not shown. */
static inline void stock_cpuid_capture(StockCpuidMachine *m)
{
    int r[4];
    volatile UINT8 *bytes=(volatile UINT8 *)m; /* freestanding image: no memset call */
    for (unsigned i=0;i<sizeof(*m);++i) bytes[i]=0;
    __cpuid(r,0); m->max_std=(UINT32)r[0];
    __cpuid(r,1); m->signature=(UINT32)r[0]; m->basic_ecx=(UINT32)r[2]; m->basic_edx=(UINT32)r[3];
    __cpuid(r,(int)0x80000000u); m->max_ext=(UINT32)r[0];
    if (m->max_ext>=0x80000001u) {
        __cpuid(r,(int)0x80000001u); m->ext_ecx=(UINT32)r[2]; m->ext_edx=(UINT32)r[3];
    }
    for (unsigned i=0;i<StockCpuidTakenLeaves && m->max_ext>=STOCK_CPUID_TAKEN_FIRST+i;++i) {
        __cpuid(r,(int)(STOCK_CPUID_TAKEN_FIRST+i));
        for (unsigned k=0;k<4;++k) m->word[i][k]=(UINT32)r[k];
    }
    if (m->max_std>=0xbu) { __cpuidex(r,0xb,0); m->topology_ebx=(UINT32)r[1]; }
    if (m->max_ext>=0x80000008u) { __cpuid(r,(int)0x80000008u); m->ext8_ebx=(UINT32)r[1]; }
    if (m->max_ext>=0x80000021u) { __cpuid(r,(int)0x80000021u); m->ext21_eax=(UINT32)r[0]; }
    if (m->max_ext>=0x8000001du && (m->ext_ecx&STOCK_CPU_TOPOLOGY_EXTENSIONS))
        for (int sub=0;sub<StockCpuidListed;++sub) {
            __cpuidex(r,(int)0x8000001du,sub);
            if (!(r[0]&0x1f)) break;
            for (unsigned k=0;k<4;++k) m->cache[sub][k]=(UINT32)r[k];
        }
    if (m->max_ext>=0x80000026u)
        for (int sub=0;sub<StockCpuidListed;++sub) {
            __cpuidex(r,(int)0x80000026u,sub);
            if (!(r[2]&0xff00)) break;
            m->level_ecx[sub]=(UINT32)r[2];
        }
}
#endif

/** Write the VMCB01 intercept policy and permission maps on a private cold
 * VMCB (APM vol. 2 Appendix B, §15.10.1, §15.11). Intercept vectors 0-4 are
 * the OR of the rows of STOCK_INTERCEPT_POLICY; vector 5 is `vector5` from
 * stock_cpu_host_ready. The IOPM (3 pages at page index Iopm of the control
 * arena `arena`) is built from stock_port_rows and the MSRPM (2 pages at
 * Msrpm) from the MSR contract stock_msr_rows; both maps are L1-private, so
 * the guest cannot write either. The VMCB's IopmPa and MsrpmPa are not
 * written here. Returns 0 when a contract row cannot be expressed in
 * the MSRPM; the map is then intercept-all and the caller must not enter. */
static inline int stock_cpu_controls(UINT8 *vmcb, StockArena *arena, UINT32 vector5)
{
    FIELD(UINT32,0)=STOCK_POLICY_VECTOR0;
    FIELD(UINT32,4)=STOCK_POLICY_VECTOR1;
    FIELD(UINT32,Exceptions)=STOCK_POLICY_VECTOR2;
    FIELD(UINT32,Intercepts)=STOCK_POLICY_VECTOR3;
    FIELD(UINT32,SvmIntercepts)=STOCK_POLICY_VECTOR4;
    FIELD(UINT32,0x14)=vector5;
    stock_policy_build_iopm(w01_page(arena,Iopm),stock_port_rows,StockPortRowCount);
    return stock_msrpm_build(w01_page(arena,Msrpm),stock_msr_rows,StockMsrRowCount);
}

/** Cheap per-entry check that the control area still equals the policy.
 * vector5 is the immutable result of BSP admission. The exception vector
 * may lack the one bit stock_exit_inject dropped for this entry:
 * `inject_vec` is that vector as the vCPU of this VMCB records it
 * (StockVcpu.inject_vec; 32 or more means none). VMCB 060h,
 * the VINTR / IRET bits of vector 3 and the CR8-write bit of vector 0
 * belong to the guest event layer: they must have a legal shape and equal
 * what `events` requested for this entry (stock_event_entry_legal,
 * stock_event_cr_legal); every other bit of vectors 0 and 3 is the policy
 * table's, and the CR8-read bit is never set. Call after
 * stock_event_enter(). The permission maps are the board's one pair, at
 * pages Iopm and Msrpm of the control arena `arena`: the VMCB must name
 * those, wherever it lies itself. Caller separately owns the NPT, full-flush
 * policy, XSAVE and backing. */
_Static_assert(!(STOCK_POLICY_VECTOR3&STOCK_EVENT_DYNAMIC_INTERCEPTS),"VINTR and IRET intercepts are per-entry, not policy rows");
_Static_assert(!(STOCK_POLICY_VECTOR0&(StockEvtCr8ReadIntercept|StockEvtCr8WriteIntercept)),"CR8 is the processor's V_TPR, not a policy row");
static inline int stock_cpu_controls_ready(UINT8 *vmcb, StockArena *arena, UINT32 vector5, const StockEvents *events,
                                           unsigned inject_vec)
{
    return vmcb && arena && events && !(vector5&~STOCK_POLICY_VECTOR5_GATED) && (!(vector5&1) || (vector5&16)) &&
           stock_event_cr_legal(events,FIELD(UINT32,0),STOCK_POLICY_VECTOR0) && FIELD(UINT32,4)==STOCK_POLICY_VECTOR1 &&
           FIELD(UINT32,Exceptions)==(STOCK_POLICY_VECTOR2 & ~(inject_vec<32u ? (1u<<inject_vec) : 0u)) &&
           stock_event_entry_legal(events,FIELD(UINT64,IntControl),FIELD(UINT32,Intercepts),STOCK_POLICY_VECTOR3) &&
           FIELD(UINT32,SvmIntercepts)==STOCK_POLICY_VECTOR4 && FIELD(UINT32,0x14)==vector5 &&
           FIELD(UINT64,IopmPa)==(UINTN)w01_page(arena,Iopm) &&
           FIELD(UINT64,MsrpmPa)==(UINTN)w01_page(arena,Msrpm) &&
           FIELD(UINT64,NpEnable)==1 && FIELD(UINT32,Asid)==1 &&
           FIELD(UINT64,0xb8)==0 && FIELD(UINT32,0xc0)==0 &&
           !(FIELD(UINT64,GuestEfer)&~STOCK_CPU_EFER) && (FIELD(UINT64,GuestEfer)&SVME) &&
           !(FIELD(UINT64,Cr4)&~(UINT64)STOCK_CPU_CR4);
}

/* A 32-bit result clears the high half in 64-bit code. Preserve the
 * invisible high half when the architectural operand is a legacy E-register. */
static inline void stock_cpu_put32(volatile UINT64 *reg, UINT32 value, int wide)
{
    *reg=wide ? value : (*reg&0xffffffff00000000ull)|value;
}

/** The diagnostic-wire session and its counters: one of each per board.
 * (The software MSR storage is per vCPU: StockVcpu.msr, stock_vcpu.h.) */
static StockHvSession stock_wire_session;
static StockHvStats stock_wire_stats;
/** The leaves the guest reads from the machine: one image per board, filled
 * by run_standalone_l2 before the first entry and only read afterwards. */
static StockCpuidImage stock_cpuid_image;

/** Preconditions of the instruction exits that have retirement semantics
 * here (CPUID 72h, MSR 7Ch, MOV-to-CR4 14h, WBINVD 89h). Returns NULL when
 * the exit may be emulated, else the static stop reason; reads only.
 * Refused: CPL above 0 (CPUID alone is also taken at CPL 3); an interrupted
 * delivery (EXITINTINFO.V) or a queued event (EVENTINJ.V); VM; an armed DR7
 * breakpoint at CPL 0; CS.L without EFER.LMA; and an nRIP that is not a
 * plausible end of this instruction (2..15 bytes, 3 for MOV CR). Whether the
 * next instruction can be fetched there is not asked (stock_exit_retire).
 * Hardware NRIPS supplies the length, never a firmware site table. An
 * interrupt shadow and RFLAGS.TF are not refused: the completion ends the one
 * and delivers the trap of the other (stock_event_insn_done). Nor is RFLAGS.RF:
 * an instruction restarted after a fault starts with it, because the processor
 * sets it in the RFLAGS
 * image a fault pushes (APM vol. 2 §3.1.6, p. 517; §8.2.2, p. 713). It only
 * holds back instruction breakpoints, of which the guest can enable none,
 * and the completion clears it. */
static inline const char *stock_cpu_insn_gate(UINT8 *vmcb, UINT64 code)
{
    UINT8 cpl=FIELD(UINT8,0x4cb);
    if (cpl!=0 && !(code==0x72 && cpl==3)) return "INSTRUCTION EXIT ABOVE CPL0";
    if ((FIELD(UINT32,0x88)&(1u<<31)) || (FIELD(UINT32,0xa8)&(1u<<31)))
        return "INSTRUCTION EXIT WITH EVENT";
    if ((FIELD(UINT64,Flags)&0x20000u) || (cpl==0 && (FIELD(UINT64,Dr7)&0xff)))
        return "INSTRUCTION EXIT WITH DEBUG STATE";
    const UINT64 bytes=stock_exit_insn_bytes(vmcb);
    if (((FIELD(UINT16,Cs+2)&0x200) && !(FIELD(UINT64,GuestEfer)&0x400)) || bytes>15 || bytes<(code==0x14?3u:2u))
        return "NRIP OUT OF RANGE";
    return 0;
}

/** CPUID of vCPU `k` (StockVcpu.index) of `n` (StockPeiPorts.vcpus): the
 * words are stock_cpuid_answer()'s, and a pair it refuses is a terminal that
 * changes no guest register.
 * EXITCODE 72h, CPL 0 or 3. A diagnostic-wire v5 request (EAX=1,
 * R10 sentinel, nonzero R11 tag; stock_hypercall.h) is consumed first.
 * Otherwise the leaf in EAX and the subleaf in ECX are answered from the leaf
 * policy and stock_cpuid_image (stock_cpuid_answer). A leaf outside
 * every row is answered with zero in EAX, EBX, ECX and EDX (stock_exit_cpuid.h)
 * with marker `HV:CPUID:ZERO`; that line is written after the answer, so its RAX
 * and RCX are zero and only its RIP tells which instruction asked. Advance on
 * success; a refused precondition (stock_cpu_insn_gate) is a Terminal
 * verdict that changes no guest register.
 * @param xprof profile timeline of the vCPU that exited, for wire slot 33. */
static inline StockExitResult stock_exit_cpuid(UINT8 *vmcb, UINT64 frame[14], StockXprofTimeline *xprof, unsigned k, unsigned n)
{
    const char *gate=stock_cpu_insn_gate(vmcb,0x72);
    if (gate) return stock_exit_terminal(gate,"UNH");
    int wide=(FIELD(UINT16,Cs+2)&0x200)!=0;
    volatile UINT64 *rax=stock_cpu_gpr(vmcb,frame,0);
    volatile UINT64 *rcx=stock_cpu_gpr(vmcb,frame,1);
    volatile UINT64 *rdx=stock_cpu_gpr(vmcb,frame,2);
    volatile UINT64 *r8=stock_cpu_gpr(vmcb,frame,8);
    volatile UINT64 *r10=stock_cpu_gpr(vmcb,frame,10);
    volatile UINT64 *r11=stock_cpu_gpr(vmcb,frame,11);
    if (stock_wire_dispatch(rax,rcx,rdx,r8,r10,r11,FIELD(UINT8,0x4cb),&stock_wire_session,&stock_wire_stats,xprof))
        return stock_exit_advance();
    UINT32 w[4];
    const StockCpuidVerdict verdict=stock_cpuid_answer(&stock_cpuid_image,(UINT32)FIELD(UINT64,Rax),(UINT32)frame[1],k,n,w);
    if (verdict==StockCpuidBadVcpu) return stock_exit_terminal("CPUID VCPU OUT OF RANGE","UNH");
    stock_cpu_put32(&FIELD(UINT64,Rax),w[0],wide); stock_cpu_put32(&frame[0],w[1],wide);
    stock_cpu_put32(&frame[1],w[2],wide); stock_cpu_put32(&frame[2],w[3],wide);
    StockExitResult r=stock_exit_advance();
    if (verdict==StockCpuidUnlisted) r.marker=HV_CPU_MARK("CPUID:ZERO");
    return r;
}

/** Stock board clock: 25 guest TSC ticks per 100 ns of elapsed partition
 * reference time (Microsoft TLFS, Timers, Reference Counter). Both inputs
 * are from the same run. The exit loop has already checked monotonicity
 * and bounded the delta for its larger conversion to nanoseconds. */
static inline UINT64 stock_tsc_base(UINT64 start_clock, UINT64 last_clock)
{
    return (last_clock-start_clock)*25ull;
}

/** Read the guest TSC for RDTSC (6Eh) or RDMSR(10h). Use this exit's
 * checked base plus the guest's write bias, modulo 2^64. Write EDX:EAX,
 * clearing both upper halves, and request advance. RDTSC exceptions
 * precede the intercept; RDTSCP has a separate handler.
 * AMD APM vol. 2 §§13.2.4, 15.9 Table 15-7; vol. 3 RDTSC. */
static inline StockExitResult stock_exit_rdtsc(UINT8 *vmcb, UINT64 frame[14], const StockMsrBank *bank, UINT64 tsc_base)
{
    UINT64 tsc=tsc_base+bank->slot[StockMsrSlotTscBias];
    *stock_cpu_gpr(vmcb,frame,0)=(UINT32)tsc;
    *stock_cpu_gpr(vmcb,frame,2)=(UINT32)(tsc>>32);
    return stock_exit_advance();
}

/** RDPMC (EXITCODE 6Fh) at any CPL. The CPUID shown promises the core
 * counters 0-3, which every processor has, and no other (vol. 3 RDPMC,
 * p. 1766). Nothing counts here: a counter reads what the guest last wrote
 * to its MSR, C001_0004h + ECX (vol. 2 p. 1223), and zero before. EDX:EAX
 * as for RDTSC. Another index is #GP(0) (vol. 3 p. 1767) with marker
 * `HV:RDPMC:GP`. RDPMC above CPL 0 without CR4.PCE, like RDTSC and RDTSCP
 * with CR4.TSD, is the processor's own #GP(0), raised before the intercept
 * (vol. 2 Table 15-7, pp. 998, 1000). No precondition is checked: user mode
 * gets here. */
static inline StockExitResult stock_exit_rdpmc(UINT8 *vmcb, UINT64 frame[14], const StockMsrBank *bank)
{
    const UINT32 index=(UINT32)frame[1];
    if (index>3) return stock_exit_inject_gp0(HV_CPU_MARK("RDPMC:GP"));
    const UINT64 count=bank->slot[StockMsrSlotAmd+4+index];
    *stock_cpu_gpr(vmcb,frame,0)=(UINT32)count;
    *stock_cpu_gpr(vmcb,frame,2)=(UINT32)(count>>32);
    return stock_exit_advance();
}

/** RDMSR/WRMSR (EXITCODE 7Ch; EXITINFO1 0 = read, 1 = write; ECX = MSR,
 * EDX:EAX = value) against the contract stock_msr_rows.
 * - TSC (10h): guest TSC = `tsc_base` (reference-derived, 25 ticks per
 *   100 ns) + the bias slot; a write sets the bias. As in the base this
 *   row alone skips stock_cpu_insn_gate.
 * - Vmcb / Slot / Const rows: read the backing value; write per the row.
 *   A Const row's value is the one of vCPU `k`: bits in the row's `where`
 *   read as zero for k >= 1. An accepted write of the value a Same row
 *   reads changes no guest state and with HV_DBG_CPU is counted in
 *   same_writes, with the MSR in same_msr.
 * - EFER: SVME is hidden; LME, NXE and SCE may be requested; a change
 *   flushes the TLB. Bits 7:1 read as zero whatever is written (vol. 2
 *   p. 519) and are dropped. #GP(0) with `HV:MSR:DENIED`, as on a processor
 *   with the CPUID shown: a reserved bit or the enable bit of a feature it
 *   lacks (p. 518; LMSLE by Fn8000_0008_EBX[20], p. 520), an LMA that
 *   differs (p. 520), an LME change under paging (Table 14-5, p. 975).
 * - Gp row, or no row: #GP(0) is injected at the unchanged RIP with marker
 *   `HV:MSR:DENIED` / `HV:MSR:UNLISTED`; no guest register changes.
 * - A value the row refuses (Canonical, DebugCtl, Pat, the MBZ bits of
 *   APIC_BASE) and any write of a ReadOnly row is the same #GP(0) with
 *   `HV:MSR:DENIED`: the register and RIP stay.
 * A refused precondition, EXITINFO1 above 1, a Stop write or an exit for a
 * Pass row is a Terminal verdict that changes nothing. Advance on success. */
static inline StockExitResult stock_exit_msr(UINT8 *vmcb, UINT64 frame[14], StockMsrBank *bank, UINT64 tsc_base,
                                             unsigned k)
{
    UINT64 dir=FIELD(UINT64,Info1);
    UINT32 msr=(UINT32)frame[1];
    if (dir>1) return stock_exit_terminal("MSR EXITINFO1","UNH");
    const StockMsrRow *row=stock_msr_find(msr);
    UINT64 requested=((UINT64)(UINT32)frame[2]<<32)|(UINT32)FIELD(UINT64,Rax);
    if (row && row->backing==StockMsrTsc) {
        if (!dir) return stock_exit_rdtsc(vmcb,frame,bank,tsc_base);
        bank->slot[row->where]=requested-tsc_base;
        return stock_exit_advance();
    }
    const char *gate=stock_cpu_insn_gate(vmcb,0x7c);
    if (gate) return stock_exit_terminal(gate,"UNH");
    if (!row) return stock_exit_inject_gp0(HV_CPU_MARK("MSR:UNLISTED"));
    UINT64 efer=FIELD(UINT64,GuestEfer), value;
    int wide=(FIELD(UINT16,Cs+2)&0x200)!=0;
    switch (row->backing) {
    case StockMsrGp: return stock_exit_inject_gp0(HV_CPU_MARK("MSR:DENIED"));
    case StockMsrEfer:
        if (!(efer&SVME) || (efer&~STOCK_CPU_EFER)) return stock_exit_terminal("GUEST EFER STATE","UNH");
        value=efer&~SVME; break;
    case StockMsrVmcb: value=FIELD(UINT64,row->where); break;
    case StockMsrSlot: value=bank->slot[row->where+(msr-row->first)]; break;
    case StockMsrConst: value=row->value&~(UINT64)(k?row->where:0); break;
    default: return stock_exit_terminal("MSR EXIT OUTSIDE MSRPM POLICY","UNH"); /* Pass row */
    }
    if (!dir) {
        stock_cpu_put32(&FIELD(UINT64,Rax),(UINT32)value,wide);
        stock_cpu_put32(&frame[2],(UINT32)(value>>32),wide);
        return stock_exit_advance();
    }
    if (row->backing==StockMsrEfer) {
        requested&=~STOCK_EFER_RAZ;
        if ((requested&~0xd01ull) || ((requested^value)&0x400) ||
            (((requested^value)&0x100) && (FIELD(UINT64,Cr0)&(1ull<<31))))
            return stock_exit_inject_gp0(HV_CPU_MARK("MSR:DENIED"));
        FIELD(UINT64,GuestEfer)=requested|SVME;
        if (requested!=value) FIELD(UINT8,TlbControl)=1;
        return stock_exit_advance();
    }
    if (row->write==StockMsrWriteIgnore) return stock_exit_advance();
    if (row->write==StockMsrWriteReadOnly) return stock_exit_inject_gp0(HV_CPU_MARK("MSR:DENIED"));
    if (row->write==StockMsrWriteSame && row->backing==StockMsrConst && requested==value) {
        HV_LOG_CPU( ++bank->same_writes; bank->same_msr=msr; );
        return stock_exit_advance();
    }
    if (msr==0x1bu && (requested&STOCK_APIC_BASE_MBZ)) return stock_exit_inject_gp0(HV_CPU_MARK("MSR:DENIED"));
    if (row->write>StockMsrWritePat || row->backing==StockMsrConst)
        return stock_exit_terminal("MSR WRITE REFUSED","UNH");
    /* The processor's own check of the value, before anything is stored. */
    if ((row->write==StockMsrWriteCanonical && !stock_canonical48(requested)) ||
        (row->write==StockMsrWriteDebugCtl && (requested&STOCK_MSR_DEBUGCTL_MBZ)) ||
        (row->write==StockMsrWritePat && !stock_msr_pat_legal(requested)))
        return stock_exit_inject_gp0(HV_CPU_MARK("MSR:DENIED"));
    if (row->backing==StockMsrVmcb) FIELD(UINT64,row->where)=requested&row->value;
    else bank->slot[row->where+(msr-row->first)]=requested&row->value;
    return stock_exit_advance();
}

/** MOV CR exits the board requests (APM vol. 2 §15.8.1: EXITINFO1 bits
 * 3:0 = GPR number, bit 63 = MOV CR).
 * - CR8 write 18h, 64-bit code only. Requested per entry by the guest
 *   event layer while the board xAPIC TPR `*tpr` has a nonzero sub-class
 *   (stock_event.h): the write sets TPR[7:4] and clears TPR[3:0] (§16.6.4);
 *   the next entry loads V_TPR from it. A CR8 write in any other state, and
 *   every CR8 read, is the processor's own access to V_TPR (§15.21.2) and
 *   never exits; a CR8 read that arrives here was not requested and is
 *   refused like any other CR code.
 * - CR4 write 14h: pre-effect. A change inside STOCK_CPU_CR4 is stored and
 *   flushes the TLB. The host CR4 is not loaded. #GP(0) with `HV:CR4:GP`,
 *   as on a processor with the CPUID shown: a reserved bit (vol. 2 p. 510;
 *   vol. 3 p. 1753), the bit of a feature it lacks (stated for UMIP alone,
 *   vol. 2 p. 637, and taken for the others), and PAE cleared under long
 *   mode (Table 14-5, p. 975). A processor checks before the
 *   intercept (Table 15-7), but against its own features, not the ones
 *   shown. TSD and PCE are the processor's to enforce (stock_exit_rdpmc).
 * Any other CR code reaching here was not requested by the policy and is
 * refused. Advance on success; a refusal changes nothing. */
static inline StockExitResult stock_exit_cr(UINT8 *vmcb, UINT64 frame[14], UINT32 *tpr)
{
    UINT64 code=FIELD(UINT64,ExitCode);
    if (code==0x18) {
        if (!(FIELD(UINT16,Cs+2)&0x200)) return stock_exit_terminal("CR8 OUTSIDE LONG MODE","UNH");
        UINT64 value=*stock_cpu_gpr(vmcb,frame,(unsigned)(FIELD(UINT64,Info1)&15));
        /* Bits 63:4 are MBZ (§8.5.2). A processor checks that before the
         * intercept (Table 15-7: all normal exception checks take
         * precedence for MOV CRn), so this is for a host that does not. */
        if (value>>4) return stock_exit_inject_gp0(HV_CPU_MARK("CR8:GP"));
        *tpr=(UINT32)value<<4;
        return stock_exit_advance();
    }
    if (code!=0x14) return stock_exit_terminal("CR ACCESS WITHOUT HANDLER","UNH");
    const char *gate=stock_cpu_insn_gate(vmcb,0x14);
    if (gate) return stock_exit_terminal(gate,"UNH");
    /* APM Table 15-2: bit 63 plus four-bit register, unlike LMSW/CLTS.
     * The CR4 intercept is pre-effect; all normal CPU exceptions precede
     * it. Match legacy vs 64-bit MOV width. */
    int wide=(FIELD(UINT16,Cs+2)&0x200)!=0;
    UINT64 info=FIELD(UINT64,Info1), efer=FIELD(UINT64,GuestEfer);
    if ((info&~15ull)!=(1ull<<63) || (!wide && (info&8))) return stock_exit_terminal("CR4 EXITINFO1","UNH");
    UINT64 value=*stock_cpu_gpr(vmcb,frame,(unsigned)(info&15));
    if (!wide) value=(UINT32)value;
    if ((value&~(UINT64)STOCK_CPU_CR4) || ((efer&0x400) && !(value&0x20)))
        return stock_exit_inject_gp0(HV_CPU_MARK("CR4:GP"));
    if (value!=FIELD(UINT64,Cr4)) FIELD(UINT8,TlbControl)=1;
    FIELD(UINT64,Cr4)=value;
    return stock_exit_advance();
}

/** MOV DR exits 20h-3Fh (EXITINFO1 bits 3:0 = GPR number). Guest debug
 * registers live only in the VMCB: DR6/DR7 read and write the save area;
 * DR0-DR3 read as zero and writes are dropped (no hardware breakpoint is
 * ever armed for the guest); a DR7 write that enables a breakpoint, a
 * write to DR4/DR5 and any access to DR8-DR15 stop.
 * Outside 64-bit code (EFER.LMA and CS.L) the operand is 32 bits (APM vol. 3
 * MOV DRn, p. 1754) and the register's upper half is undefined (vol. 1
 * §3.4.5, p. 114), so a write takes bits 31:0: VMRUN refuses ones in bits
 * 63:32 of DR6 or DR7 (vol. 2 §15.5.1, p. 989). In 64-bit code such ones
 * are #GP ahead of the intercept (vol. 3 p. 1755; vol. 2 Table 15-7,
 * p. 998). Advance on success. */
static inline StockExitResult stock_exit_dr(UINT8 *vmcb, UINT64 frame[14])
{
    UINT64 code=FIELD(UINT64,ExitCode);
    unsigned n=(unsigned)(code&7);
    volatile UINT64 *reg=stock_cpu_gpr(vmcb,frame,(unsigned)(FIELD(UINT64,Info1)&15));
    if (code>=0x20 && code<0x28) {
        *reg=(n==6)?FIELD(UINT64,Dr6):((n==7)?FIELD(UINT64,Dr7):0);
        return stock_exit_advance();
    }
    if (code>=0x30 && code<0x38) {
        const int wide=(FIELD(UINT64,GuestEfer)&0x400) && (FIELD(UINT16,Cs+2)&0x200);
        UINT64 v=wide?*reg:(UINT32)*reg;
        if (n==6) FIELD(UINT64,Dr6)=v;
        else if (n==7) {
            if (v&0xffu) return stock_exit_terminal("DEBUG BREAKPOINT","UNH");
            FIELD(UINT64,Dr7)=v;
        } else if (n>=4) return stock_exit_terminal("DR4/DR5","UNH");
        return stock_exit_advance();
    }
    return stock_exit_terminal("DR8-DR15 ACCESS","UNH");
}

/** Intercepted exception (EXITCODE 40h + vector; APM vol. 2 §15.12):
 * re-inject it at the saved RIP. EXITINFO1 is the error code for vectors
 * that define one. Changes no guest state. #BP, #OF and #PF are not
 * intercepted (stock_exit_policy.h) and never get here, so nothing steps
 * over an INT3 and nothing loads CR2 from EXITINFO2. Returns Inject; the
 * loop queues it. */
static inline StockExitResult stock_exit_exception(UINT8 *vmcb)
{
    unsigned vec=(unsigned)(FIELD(UINT64,ExitCode)-0x40);
    if (vec>=32) return stock_exit_terminal("EXCEPTION VECTOR","UNH");
    StockExitResult r={StockOutcomeInject,0,0,(uint8_t)vec,stock_exception_rows[vec].has_error,(UINT32)FIELD(UINT64,Info1)};
    return r;
}

/** XSETBV (EXITCODE 8Dh; the intercept is checked before #GP, APM vol. 2
 * Table 15-7). The virtual CPU has no XSAVE and STOCK_CPU_CR4 refuses
 * CR4.OSXSAVE, so XSETBV is an undefined opcode for the guest: inject #UD
 * with marker `HV:XSETBV:UD`. Guest CR4.OSXSAVE = 1 contradicts the CR4
 * policy and stops. XCR0 is never written. */
static inline StockExitResult stock_exit_xsetbv(UINT8 *vmcb)
{
    if (FIELD(UINT64,Cr4)&(1ull<<18)) return stock_exit_terminal("XSETBV WITH OSXSAVE","UNH");
    return stock_exit_inject_ud(HV_CPU_MARK("XSETBV:UD"));
}

/** Instructions of features the virtual CPU does not offer: the guest
 * sees EFER.SVME = 0 and no RDTSCP, so each is an undefined opcode for it.
 * INVLPGA 7Ah, VMRUN 80h, VMLOAD 82h, VMSAVE 83h, STGI 84h, CLGI 85h,
 * SKINIT 86h -> `HV:SVM:UD`; VMMCALL 81h (#UD when not intercepted, APM
 * vol. 2 §15.18) -> `HV:VMMCALL:UD`; RDTSCP 87h -> `HV:RDTSCP:UD`.
 * Inject #UD at the unchanged RIP; no guest state changes. Replace these
 * when nested SVM, a VMMCALL interface or RDTSCP is offered. */
static inline StockExitResult stock_exit_svm_insn(void) { return stock_exit_inject_ud(HV_CPU_MARK("SVM:UD")); }
static inline StockExitResult stock_exit_vmmcall(void) { return stock_exit_inject_ud(HV_CPU_MARK("VMMCALL:UD")); }
static inline StockExitResult stock_exit_rdtscp(void) { return stock_exit_inject_ud(HV_CPU_MARK("RDTSCP:UD")); }

/** More instructions of features the virtual CPU does not offer, each an
 * undefined opcode for the guest, so that a user-mode program cannot end
 * the run with one. Inject #UD at the unchanged RIP; no guest state
 * changes and no precondition is checked, as above.
 * - RSM 73h -> `HV:RSM:UD`. The board has no guest SMM, and RSM outside SMM
 *   is #UD (vol. 3 RSM, physical p. 1791). The intercept takes priority
 *   over any exception (vol. 2 Table 15-7, p. 999).
 * - RDPRU 8Eh -> `HV:RDPRU:UD`. Fn8000_0008_EBX[4] is 0 (vol. 3 RDPRU,
 *   p. 1635).
 * - MONITOR, MONITORX 8Ah -> `HV:MONITOR:UD`; MWAIT, MWAITX 8Bh and 8Ch ->
 *   `HV:MWAIT:UD`. Fn0000_0001_ECX[3] and Fn8000_0001_ECX[29] are 0 (vol. 3
 *   MONITOR p. 1751, MONITORX pp. 1565-1566, MWAITX pp. 1595-1596).
 * - INVLPGB A0h, INVPCID A2h, TLBSYNC A4h -> `HV:TLB:UD`.
 *   Fn8000_0008_EBX[3] and Fn0000_0007_EBX[10] are 0 (vol. 3 pp. 1725,
 *   1728, 1825). Above CPL 0 a processor that has the instruction raises
 *   #GP before the intercept (Table 15-7, p. 1000), not the #UD of one that
 *   lacks it.
 * A processor that lacks the instruction raises #UD by itself; that one is
 * an exception exit (46h, stock_exit_exception re-injects it) with no
 * `HV:<name>:UD` line. Limit: for the MONITOR/MWAIT family the processor "checks all
 * exceptions before the intercept" (Table 15-7, p. 1000), so where it has
 * the instruction a bad operand (ECX, or the address of MONITOR/MONITORX:
 * #GP, #SS, #PF) reaches the guest as that exception, not as #UD. */
static inline StockExitResult stock_exit_rsm(void) { return stock_exit_inject_ud(HV_CPU_MARK("RSM:UD")); }
static inline StockExitResult stock_exit_rdpru(void) { return stock_exit_inject_ud(HV_CPU_MARK("RDPRU:UD")); }
static inline StockExitResult stock_exit_monitor(void) { return stock_exit_inject_ud(HV_CPU_MARK("MONITOR:UD")); }
static inline StockExitResult stock_exit_mwait(void) { return stock_exit_inject_ud(HV_CPU_MARK("MWAIT:UD")); }
static inline StockExitResult stock_exit_tlb_insn(void) { return stock_exit_inject_ud(HV_CPU_MARK("TLB:UD")); }

#if defined(HV_STOCK_UEFI) && HV_DBG_BOOT
static void stock_uart(const char *s);
static void stock_uart_hex(UINT64 v);
/** COM1 record, once per boot, of the processor under the board and of the one
 * the guest is shown: signature, largest standard and extended function, and
 * ECX and EDX of leaves 1 and 8000_0001h.
 *   HV:CPUID:HOST:SIG=..:STD=..:EXT=..:C1=..:D1=..:C81=..:D81=..:GUEST:SIG=.. (the same names)
 * The guest's half goes through stock_cpuid_answer() as vCPU 0 of one, so the
 * fields that depend on the vCPU count are those of a board with one. */
static inline void stock_cpuid_boot_line(const StockCpuidMachine *m)
{
    static const char *const names[7]={":SIG=",":STD=",":EXT=",":C1=",":D1=",":C81=",":D81="};
    UINT32 std[4], one[4], ext[4], ext1[4];
    (void)stock_cpuid_answer(&stock_cpuid_image,0,0,0,1,std);
    (void)stock_cpuid_answer(&stock_cpuid_image,1,0,0,1,one);
    (void)stock_cpuid_answer(&stock_cpuid_image,0x80000000u,0,0,1,ext);
    (void)stock_cpuid_answer(&stock_cpuid_image,0x80000001u,0,0,1,ext1);
    const UINT32 host[7]={m->signature,m->max_std,m->max_ext,m->basic_ecx,m->basic_edx,m->ext_ecx,m->ext_edx};
    const UINT32 guest[7]={one[0],std[0],ext[0],one[2],one[3],ext1[2],ext1[3]};
    stock_uart("HV:CPUID:HOST");
    for (unsigned i=0;i<7;++i) { stock_uart(names[i]); stock_uart_hex(host[i]); }
    stock_uart(":GUEST");
    for (unsigned i=0;i<7;++i) { stock_uart(names[i]); stock_uart_hex(guest[i]); }
    stock_uart("\r\n");
}
#endif

#if defined(HV_STOCK_UEFI) && HV_DBG_CPU
static void stock_uart(const char *s);
static void stock_uart_hex(UINT64 v);
/** COM1 record of the first StockMsrSameLogLimit accepted same-value
 * writes: `HV:MSR:SAME:MSR=<msr>:N=<count so far>:RIP=<guest RIP of the
 * WRMSR>`. Call right after stock_exit_msr() with bank->same_writes as
 * sampled before it; RIP is not yet advanced then. Host serial output
 * only; no guest-visible effect. */
static inline void stock_msr_trace_same(const StockMsrBank *bank, UINT8 *vmcb, UINT64 before)
{
    if (!stock_msr_same_log_due(before,bank->same_writes)) return;
    stock_uart("HV:MSR:SAME:MSR="); stock_uart_hex(bank->same_msr);
    stock_uart(":N="); stock_uart_hex(bank->same_writes);
    stock_uart(":RIP="); stock_uart_hex(FIELD(UINT64,Rip)); stock_uart("\r\n");
}
#endif
#endif
