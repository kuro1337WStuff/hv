/** @file Nested page fault classification. Pure: no hardware access, no
 * table edit, no VMCB write. AMD64 APM Vol. 2 (24593 r3.46) §15.25.7
 * "Nested Page Faults and Fault Ordering", physical pp. 1037-1038; erratum
 * 1621 (Revision Guide for AMD Family 1Ah Models 00h-0Fh Processors, 58251
 * Rev. 1.30, physical p. 62; Models 10h-1Fh, 58730 Rev. 1.30, physical p. 60).
 *
 * Naming. The code calls this hypervisor L1 and its guest L2; the figure
 * set calls them L0 and L1. To keep both readable the classes use roles:
 * "host" is this hypervisor, "guest" is a guest hypervisor that owns a
 * nested table of its own. Figure 5 name -> class here:
 *   l1_denied -> StockNpfGuestDenied, l1_misconfiguration ->
 *   StockNpfGuestMisconfigured, cache_miss -> StockNpfCacheMiss,
 *   l0_denied -> StockNpfHostDenied, l0_terminal -> StockNpfHostTerminal,
 *   spurious P = 0 -> StockNpfSpurious.
 * Two classes are not rows of that table: StockNpfDevice (a page that is
 * not present by design and is emulated, Figure 5 panel C) and
 * StockNpfUnexplained (a permission fault the installed table grants; it
 * shares the retry bound of the spurious class, with a flush). */
#ifndef HV_STOCK_NPT_FAULT_H
#define HV_STOCK_NPT_FAULT_H
#include "stock_npt_types.h"

/** #VMEXIT code of a nested page fault (APM Vol. 2 Appendix C). */
#define STOCK_NPF_EXITCODE 0x400ull
/** EXITINFO1 bits of a nested page fault (APM Vol. 2 §15.25.7). */
#define STOCK_NPF_P     (1ull<<0)  /**< 0: the nested page was not present */
#define STOCK_NPF_RW    (1ull<<1)  /**< the nested-level access was a write */
#define STOCK_NPF_US    (1ull<<2)  /**< user access (every guest access is) */
#define STOCK_NPF_RSV   (1ull<<3)  /**< reserved bit set in a nested entry */
#define STOCK_NPF_ID    (1ull<<4)  /**< the nested-level access was a code read */
#define STOCK_NPF_FINAL (1ull<<32) /**< fault on the final guest-physical translation */
#define STOCK_NPF_TABLE (1ull<<33) /**< fault while translating guest page tables */
/** Every bit this classifier can decode. Shadow stack (6, 37), verify
 * paging-write (38) and the SNP bits belong to features that are never
 * enabled here; a fault carrying one of them is undecodable. */
#define STOCK_NPF_KNOWN (STOCK_NPF_P|STOCK_NPF_RW|STOCK_NPF_US|STOCK_NPF_RSV| \
                         STOCK_NPF_ID|STOCK_NPF_FINAL|STOCK_NPF_TABLE)

typedef enum {
    StockNpfGuestDenied,        /**< the guest hypervisor's table denies or lacks the page */
    StockNpfGuestMisconfigured, /**< reserved bit in the guest hypervisor's table */
    StockNpfCacheMiss,          /**< policy allows; the installed table has no such grant yet */
    StockNpfHostDenied,         /**< host policy denies: private, unbacked or beyond its rights */
    StockNpfHostTerminal,       /**< undecodable fault, reserved bit or unreadable host table */
    StockNpfSpurious,           /**< P = 0 reported although the installed leaf is valid */
    StockNpfDevice,             /**< an emulated device page: absent by design, or a ROM write */
    StockNpfUnexplained,        /**< P = 1 reported although the installed leaf grants the access */
    StockNpfClassCount
} StockNpfClass;

typedef enum {
    StockNpfReflect,     /**< deliver #VMEXIT(NPF) to the guest hypervisor */
    StockNpfMaterialize, /**< the owner of the page installs or changes the leaf, then resume */
    StockNpfEmulate,     /**< the device owner emulates the access */
    StockNpfResume,      /**< resume the guest with no change at all */
    StockNpfFlushResume, /**< flush this guest's cached translations, then resume */
    StockNpfTerminal     /**< stop this guest; nothing is reflected, mapped or widened */
} StockNpfOutcome;

/** Effective rights of one nested table for one guest-physical page, as a
 * software walk of that table found them. The walker fills this in; the
 * classifier never reads a table. */
typedef struct {
    UINT8 walked;   /**< 0: the table could not be read; the other fields are void */
    UINT8 reserved; /**< a reserved bit is set on the path (APM §5.3.3-5.3.5) */
    UINT8 present;  /**< P = 1 at every level */
    UINT8 write;    /**< R/W = 1 at every level */
    UINT8 user;     /**< U/S = 1 at every level; 0 denies every guest access (§15.25.5) */
    UINT8 exec;     /**< NX = 0 at every level */
} StockNptRights;

/** What the host's own policy says backs a guest-physical page. */
typedef enum {
    StockGpaUnbacked, /**< nothing: neither memory nor a device decodes here */
    StockGpaRam,      /**< guest-owned memory (RAM or flash contents) */
    StockGpaDevice,   /**< emulated device; never present in a nested table */
    StockGpaPrivate   /**< a frame the hypervisor keeps for itself */
} StockGpaKind;

/** One fresh nested page fault and the three views it is judged against.
 * All addresses are guest-physical except rip, which is guest-virtual. */
typedef struct {
    UINT64 exitcode;          /**< VMCB 070h; must be STOCK_NPF_EXITCODE */
    UINT64 info1;             /**< VMCB 078h, the error code */
    UINT64 info2;             /**< VMCB 080h, the faulting guest-physical address */
    UINT64 rip;               /**< guest RIP of the faulting instruction (save area 178h) */
    BOOLEAN nested;           /**< a guest hypervisor's nested table takes part */
    StockNptRights guest;     /**< that table's walk of the faulting address; used only if nested */
    StockGpaKind kind;        /**< host policy: what backs the page */
    StockNptRights host;      /**< host policy: the most it may ever grant there */
    StockNptRights installed; /**< the table hardware walked */
} StockNpfInput;

/** Retry record of the spurious and unexplained classes. Zero-initialised
 * = no retry pending. */
typedef struct {
    UINT64 gpa;    /**< guest-physical address of the fault that was resumed */
    UINT64 rip;    /**< guest RIP of that fault */
    UINT8 pending; /**< 1: that fault was resumed unchanged and has not been superseded */
#if HV_STOCK_SMP >= 2
    /* The rest is used on a board with several vCPUs only (stock_npf_judge()).
     * There `pending` also covers a fault the owners of the page answered. */
    UINT8 need;     /**< the right the access needs, one STOCK_NPF_LEAF_ bit */
    UINT8 entry;    /**< the leaf the vCPU last entered on (stock_npf_leaf()) */
    UINT8 granted;  /**< rights that leaf had at any entry prepared since the last answer */
    UINT16 met;     /**< bit n: the fault was answered after an entry on leaf n; empty again when the
                     *   vCPU had the right and lost it */
    UINT32 vcpu;    /**< number of the vCPU, for the lines */
    UINT32 reports; /**< reports of this fault in a row, the present one included; 0: another verdict */
    UINT32 lost;    /**< the last so many of them each followed the loss of the right */
    UINT32 longest; /**< largest `lost` of this vCPU since it was cold */
    UINT64 seen;    /**< the last four reports, 16 bits each, the latest lowest (stock_npf_judge()) */
    UINT64 looked;  /**< epoch of the tables at the vCPU's last entry */
    const volatile UINT64 *tables; /**< that epoch now. NULL: no entry has looked, the board has one vCPU */
#endif
} StockNpfRetry;

typedef struct {
    StockNpfClass cls;
    StockNpfOutcome outcome;
    /** EXITINFO1 for a reflected fault, built from the guest hypervisor's
     * own walk; 0 for every other outcome. EXITINFO2 is input info2. */
    UINT64 reflect_info1;
} StockNpfVerdict;

/** Class name for a serial line. Never NULL. */
static inline const char *stock_npf_class_name(StockNpfClass cls)
{
    static const char *const names[StockNpfClassCount]={
        "guest_denied","guest_misconfiguration","cache_miss","host_denied",
        "host_terminal","spurious","device","unexplained"};
    return (unsigned)cls<StockNpfClassCount ? names[cls] : "host_terminal";
}

/** Does a walk grant this nested-level access? Every guest access is a
 * user access at the nested level (APM §15.25.5), so U/S is always needed. */
static inline BOOLEAN stock_npt_grants(const StockNptRights *r, BOOLEAN write, BOOLEAN fetch)
{
    return r->walked && !r->reserved && r->present && r->user &&
           (!write || r->write) && (!fetch || r->exec);
}

#if HV_STOCK_SMP >= 2
/** A leaf in four bits, as StockNpfRetry holds it. */
#define STOCK_NPF_LEAF_P    1u /**< present */
#define STOCK_NPF_LEAF_W    2u /**< and writable */
#define STOCK_NPF_LEAF_X    4u /**< and executable */
#define STOCK_NPF_LEAF_NONE 8u /**< grants nothing although it may be present: U/S = 0, or no usable walk */
#define STOCK_NPF_LEAF_UNKNOWN 15u /**< of a first fault only: the tables changed after the entry */

/** The last digit of a report in StockNpfRetry.seen: how it was answered. */
enum { StockNpfSeenStop, StockNpfSeenFirst, StockNpfSeenAgain, StockNpfSeenLost };

/** The rights of one leaf in the record's four bits: 0 not present, 1 read
 * only, 3 writable, 5 executable, 7 both, 8 unusable. */
static inline UINT8 stock_npf_leaf(const StockNptRights *r)
{
    if (!r->walked || r->reserved || (r->present && !r->user)) return STOCK_NPF_LEAF_NONE;
    if (!r->present) return 0;
    return (UINT8)(STOCK_NPF_LEAF_P | (r->write ? STOCK_NPF_LEAF_W : 0) | (r->exec ? STOCK_NPF_LEAF_X : 0));
}

/** The repeat rule of a board with several vCPUs, for a fault on guest RAM
 * whose access policy allows. It is hypervisor policy, not an AMD rule.
 *
 * What it rests on:
 *  - while a vCPU is in guest mode nobody changes the tables
 *    (stock_npt_world.h), so a fault was taken on the leaf the vCPU entered
 *    on. What the gate finds may be newer: other vCPUs changed the table while
 *    this one waited for the board lock;
 *  - the vCPU looks at that leaf before every entry (stock_npf_look()), and
 *    the lock is held from the answer of a fault to the first look after it. So
 *    the first look sees what the answer left, before another vCPU can take it
 *    away.
 *
 * A fault is the same as the last one when address, RIP and access (read,
 * write, fetch) are, no other nested fault of this vCPU was classified in
 * between, and nothing showed that the guest went on: an exit its own
 * instruction caused, one the board completed among them, and an entry at
 * another RIP end the record (stock_npf_look()). The reported P bit does not
 * count, as with one vCPU.
 *
 * The same fault again:
 *  1 lost: the leaf granted the access at a look since the last answer and
 *    refused it at the entry of this fault. Another vCPU took the right away.
 *    That is legal however often it happens. It is answered, and what was met
 *    before is forgotten;
 *  2 else nothing explains it, and it is answered once for each leaf the vCPU
 *    entered on. A second answer can be needed: the leaf can have changed from
 *    one that refuses the access to another one that does. Every resume
 *    flushes, so a second fault on a leaf that grants is not a translation of
 *    before;
 *  3 a leaf met before is the stop. An owner that says it answered and does not
 *    grant, and a processor that goes on reporting a leaf that grants, both end
 *    here at the second report.
 * The first report has no look of its own. When the epoch has not moved since
 * the entry, the leaf now is the leaf of the entry. When it has, the leaf is
 * unknown, which counts as one more leaf: the stop then comes at the third
 * report. Every later report has a look behind it, so this happens once.
 *
 * A report of a page that is not present can be looked at after another vCPU
 * has mapped it. The leaf then grants a read or a write, and the fault is
 * resumed like every other one that was repaired meanwhile. A fetch goes to the
 * owners. None of them makes a page of the legacy hole executable, the only RAM
 * that starts absent, so the board stops as it does with one vCPU.
 *
 * Bound. Rule 2: the leaves are 0, 1, 3, 5, 7, 8 and the unknown one, so after
 * at most seven answers in a row the eighth report stops.
 * With the leaves the owners write (0, 3, 5, 7) it is the sixth, and an owner
 * that does not grant leaves the leaf as it was: the second, or the third after
 * an unknown first (lab/tests/stock_npf_repeat_test.c). Rule 1 has no number of
 * its own: each use costs another vCPU a nested fault that took the right away,
 * and two vCPUs that write and execute one page can go on doing that. It ends
 * with the entry limit of the run loop. That the vCPU gets an instruction done
 * in between is not guaranteed; `longest` counts how often in a row it had the
 * right, lost it and came back to the same fault.
 *
 * Each report leaves four hexadecimal digits in `seen`: what was reported (1 P,
 * 2 write, 4 guest-table stage, 8 fetch), the leaf at the entry, the leaf now
 * (STOCK_NPF_LEAF_), and the answer (StockNpfSeen).
 *
 * @param was   the record before this fault.
 * @param retry the record; rewritten. After a stop it is no longer pending and
 *              holds what the stop line prints.
 * @return StockNpfMaterialize, StockNpfFlushResume or StockNpfTerminal. The
 *         class of a stop is that of the leaf at the entry: cache_miss when it
 *         refused the access, spurious or unexplained when it granted it. */
static inline StockNpfVerdict stock_npf_judge(const StockNpfInput *in, const StockNpfRetry *was, StockNpfRetry *retry)
{
    const UINT8 need=(UINT8)((in->info1&STOCK_NPF_RW) ? STOCK_NPF_LEAF_W :
                             (in->info1&STOCK_NPF_ID) ? STOCK_NPF_LEAF_X : STOCK_NPF_LEAF_P);
    const UINT8 now=stock_npf_leaf(&in->installed);
    const BOOLEAN same=was->pending && was->gpa==in->info2 && was->rip==in->rip && was->need==need;
    const UINT8 entry=(UINT8)(same ? was->entry : was->looked==*was->tables ? now : STOCK_NPF_LEAF_UNKNOWN);
    const BOOLEAN lost=same && (was->granted&need) && !(entry&need);
    const UINT32 met=1u<<entry;
    const BOOLEAN stop=same && !lost && (was->met&met);
    const UINT32 report=((in->info1&STOCK_NPF_P) ? 1u : 0) | (need==STOCK_NPF_LEAF_W ? 2u : 0) |
                        ((in->info1&STOCK_NPF_TABLE) ? 4u : 0) | (need==STOCK_NPF_LEAF_X ? 8u : 0);
    const UINT32 answer=stop ? StockNpfSeenStop : lost ? StockNpfSeenLost : same ? StockNpfSeenAgain : StockNpfSeenFirst;
    StockNpfVerdict v={StockNpfCacheMiss,StockNpfTerminal,0};
    if ((stop ? entry : now)&need) v.cls=(in->info1&STOCK_NPF_P) ? StockNpfUnexplained : StockNpfSpurious;
    retry->reports=same ? was->reports+1u : 1u;
    retry->seen=(same ? was->seen<<16 : 0) | report<<12 | (UINT32)entry<<8 | (UINT32)now<<4 | answer;
    if (stop) return v;
    retry->gpa=in->info2; retry->rip=in->rip; retry->need=need; retry->pending=1;
    retry->granted=0;
    retry->met=(UINT16)((same && !lost ? was->met : 0) | met);
    retry->lost=lost ? was->lost+1u : 0;
    if (retry->lost>retry->longest) retry->longest=retry->lost;
    v.outcome=(now&need) ? StockNpfFlushResume : StockNpfMaterialize;
    return v;
}
#endif

/** Classify one nested page fault.
 *
 * Order (the order of the Figure 5 fault table, which follows §15.25.7):
 * undecodable -> the guest hypervisor's table -> host policy -> the
 * installed table. A guest hypervisor therefore sees only faults that its
 * own table proves, and a host denial is never reflected or widened.
 *
 * @param in    the fault and its three views; not modified.
 * @param retry retry record of this vCPU; may be NULL, in which case a
 *              spurious or unexplained fault is terminal at once. Updated:
 *              armed by a first such fault, cleared by every other verdict.
 * @return class and outcome. StockNpfTerminal means: stop, change nothing.
 *
 * Spurious rule (erratum 1621): P = 0 is reported while the installed leaf
 * grants the access. The first such fault is resumed unchanged. The same
 * guest-physical address at the same RIP again, with no other nested fault
 * classified in between, is terminal. That bound of one retry is hypervisor
 * policy, not an AMD rule. No rule here needs the erratum to occur. The two
 * guides list it for Models 00h-1Fh; a bench with another model can neither
 * show it nor rule it out.
 *
 * Unexplained rule: P = 1 is reported for an access the installed leaf
 * grants. No table explains it; the only benign source is a translation
 * cached before the leaf got its present value. The first such fault is
 * answered with a flush of this guest's translations (APM §15.16) and a
 * resume; a repeat under the same bound is terminal. Also hypervisor
 * policy.
 *
 * On a board with several vCPUs (HV_STOCK_SMP = 2 and StockNpfRetry.tables set)
 * stock_npf_judge() decides instead, for these two classes and for cache_miss:
 * its repeat, too, is terminal there when nothing explains it.
 *
 * Preconditions: the caller filled every view from tables it owns or has
 * validated; the vCPU is stopped. No side effect other than *retry. */
static inline StockNpfVerdict stock_npf_classify(const StockNpfInput *in, StockNpfRetry *retry)
{
    StockNpfVerdict v={StockNpfHostTerminal,StockNpfTerminal,0};
    StockNpfRetry was={0,0,0};
    if (retry) { was=*retry; retry->pending=0; }
#if HV_STOCK_SMP >= 2
    if (retry) retry->reports=0;
#endif
    if (!in || in->exitcode!=STOCK_NPF_EXITCODE || (in->info1&~STOCK_NPF_KNOWN)) return v;
    const UINT64 stage=in->info1&(STOCK_NPF_FINAL|STOCK_NPF_TABLE);
    const BOOLEAN write=(in->info1&STOCK_NPF_RW)!=0, fetch=(in->info1&STOCK_NPF_ID)!=0;
    /* Exactly one translation stage faults; a code read is never a write;
     * a guest-table access is always a data write (§15.25.5, §15.25.7). */
    if ((stage!=STOCK_NPF_FINAL && stage!=STOCK_NPF_TABLE) || (write && fetch) ||
        (stage==STOCK_NPF_TABLE && fetch)) return v;

    if (in->nested) {
        const UINT64 access=(in->info1&(STOCK_NPF_RW|STOCK_NPF_ID))|STOCK_NPF_US|stage;
        if (in->guest.walked && in->guest.reserved) {
            v.cls=StockNpfGuestMisconfigured; v.outcome=StockNpfReflect;
            v.reflect_info1=access|STOCK_NPF_RSV|STOCK_NPF_P;
            return v;
        }
        if (!stock_npt_grants(&in->guest,write,fetch)) {
            v.cls=StockNpfGuestDenied; v.outcome=StockNpfReflect;
            v.reflect_info1=access|((in->guest.walked && in->guest.present)?STOCK_NPF_P:0);
            return v;
        }
    }
    /* From here on the fault is the host's own business. */
    if ((in->info1&STOCK_NPF_RSV) || !in->host.walked || in->host.reserved ||
        !in->installed.walked || in->installed.reserved) return v;
    if (in->kind==StockGpaDevice) {
        /* A device page is absent, or (ROM) present without the right the
         * access needs. A leaf that grants the access is not a device. */
        if (stock_npt_grants(&in->installed,write,fetch)) { v.cls=StockNpfUnexplained; return v; }
        v.cls=StockNpfDevice; v.outcome=StockNpfEmulate;
        return v;
    }
    if (in->kind!=StockGpaRam || !stock_npt_grants(&in->host,write,fetch)) {
        v.cls=StockNpfHostDenied;
        return v;
    }
#if HV_STOCK_SMP >= 2
    if (retry && retry->tables) return stock_npf_judge(in,&was,retry);
#endif
    if (!stock_npt_grants(&in->installed,write,fetch)) {
        v.cls=StockNpfCacheMiss; v.outcome=StockNpfMaterialize;
        return v;
    }
    v.cls=(in->info1&STOCK_NPF_P) ? StockNpfUnexplained : StockNpfSpurious;
    if (!retry || (was.pending && was.gpa==in->info2 && was.rip==in->rip)) return v;
    retry->gpa=in->info2; retry->rip=in->rip; retry->pending=1;
    v.outcome=(in->info1&STOCK_NPF_P) ? StockNpfFlushResume : StockNpfResume;
    return v;
}
#endif
