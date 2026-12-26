/** @file Hidden breakpoints: the list of sites, who has which of DR0-DR3, what the guest reads
 * and writes in the debug registers meanwhile, whose a #DB is, and how a hit goes on.
 *
 * Words. Site: an address with the process and the privilege level in which it counts. Hit: the
 * #DB at a site. Held: a register of DR0-DR3 that has the hypervisor's address in it.
 *
 * While nothing is armed, nothing here changes the VMCB, and nothing is intercepted.
 *
 * VMRUN loads DR6 and DR7 (p. 987) and not DR0-DR3; only a guest with SEV-ES and
 * DebugVirtualization has those swapped (p. 1101). So they hold the guest's values all the time,
 * but for the held ones, and each processor loads its own: ip_debug_load().
 *
 *   register            in the processor             the guest's value       exits while held
 *   held DRn            the address of the site      IpDebugCpu.own          read and write
 *   other DR0-DR3       the guest's                  the same                none
 *   DR6, DR4            no cause, at each entry      VMCB 568h (a)           read and write
 *   DR7, DR5            the guest's, with Gn for     VMCB 560h (a)           read and write
 *                       the held ones
 * (a) Between ip_debug_exit() and ip_debug_entry() the VMCB has the guest's values. Everything
 *     else that reads or writes them there, ip_exit.h and ip_event.h, needs to know nothing.
 *
 * DR6 goes in without a cause because the processor does not clear bits 15:13 (p. 857): only then
 * is every cause in it at the exit one of this #DB. Gn and not Ln, which a task switch clears
 * (p. 859). DR7.GD is the guest's in the register itself: the processor makes the #DB before the
 * MOV (p. 871) and clears the bit when a handler is entered (p. 860), also that of an INT1, which
 * does not exit (p. 1004).
 *
 * The guest's breakpoints stay where it has put them. The hypervisor takes a register that the
 * guest does not enable, the highest first, and moves when the guest wants that one. With all four
 * in use a site waits: only writes of DR7 exit then, by which one becomes free. What it misses
 * meanwhile causes no exit, so nobody can count it; IpDebugCount.waits says that there was such a
 * time.
 *
 * A hit goes on with RF = 1 and without an event. RF of the VMCB holds back the breakpoint of the
 * first instruction (p. 990), and the processor clears it behind that one (pp. 517, 713). An
 * interrupt that is due would come first with this RF in its frame, which no program sees on the
 * bare machine; so it exits for that entry, stays pending (p. 992), and gets in with RF = 0. The
 * site hits again afterwards, and the record of the first hit says "interrupted".
 *
 * Page numbers are physical pages of the AMD APM, 24593 Rev. 3.46 (vol. 2), 24594 Rev. 3.39
 * (vol. 3, from p. 1400 on) and 24592 Rev. 3.25 (vol. 1, p. 73 only).
 *
 * Pure: reads and writes the VMCB and its own records only. Zeroed records are valid ones.
 * NULL is success, everything else the name of a refusal or a stop. Host test:
 * lab/tests/ip_debug_test.c. */
#ifndef HV_IP_DEBUG_H
#define HV_IP_DEBUG_H
#include <intrin.h>
#include "ip_exit.h"

enum {
#if HV_TRAPS /* one more name changes the order in which cl lays out the constants of other images */
    IpDebugPlain = 4,            /**< for ip_debug_arm(): as many as there are registers */
    IpDebugSites = IpDebugPlain + 4, /**< and behind them those of the page that a processor is in: ip_trap.h */
#else
#define IpDebugPlain IpDebugSites
    IpDebugSites = 4,            /**< as many as there are registers */
#endif
    IpDebugRegisters = 16,       /**< general registers in a record, by their number */
    IpDebugWords = 4,            /**< of the stack in a record */
    IpDebugRecords = 64,         /**< that wait for their reader; a power of two */
    /** Hits on one processor in other processes or at other privilege levels after which a site is
     * taken down: each costs somebody else an exit. A starting value, not measured. */
    IpDebugForeignMost = 0x10000,
    /** Hits in a row with the same registers, and between them no sign of progress
     * (IpDebugCpu.other), after which a site is paused. Either the resume does not work, or the
     * program does nothing but pass the site: nobody here can tell the two apart, so the analyst
     * decides, with ip_debug_rearm(). A starting value, not measured. */
    IpDebugSameMost = 0x10000
};
#define IP_DR6_NONE UINT64_C(0xffff0ff0) /**< no cause: the value after a reset (p. 966) */
#define IP_DR6_TRAPS UINT64_C(0xe000)    /**< BD, BS, BT (p. 857) */
#define IP_DR6_BLD UINT64_C(0x800)       /**< 0: a bus lock (p. 857) */
#define IP_DR7_GD UINT64_C(0x2000)
#define IP_DR7_LIVE UINT64_C(0x20ff)     /**< the enable bits and GD: what has an effect in the host too */
#define IP_FLAG_IF UINT64_C(0x200)
#define IP_FLAG_RF UINT64_C(0x10000)
#define IP_CR3_BASE UINT64_C(0x000ffffffffff000) /**< bits 11:0 can hold a PCID (p. 622) */

/** Why a site is no longer armed. IpDebugDownRepeated is a pause: ip_debug_rearm(). With
 * IpDebugDownSession the PC that armed it is gone (ip_order.h), with IpDebugDownView the watch that it
 * was armed for is over (ip_view.h). */
typedef enum {
    IpDebugUp, IpDebugDownOrder, IpDebugDownRepeated, IpDebugDownForeign, IpDebugDownSession, IpDebugDownView
} IpDebugDown;

typedef struct {
    uint64_t process; /**< CR3 without bits 11:0 */
    uint64_t address; /**< linear */
    long id;          /**< number of the list when it was armed; stays when it is taken down */
    uint8_t cpl, armed;
    uint8_t down;     /**< IpDebugDown */
    uint8_t view;     /**< 1: only while the processor is in the root of a watched process (ip_view.h) */
} IpDebugSite;

/** One for all processors. Changed while every processor is outside the guest. */
typedef struct {
    long number;      /**< another one after each change; 0: nothing was ever armed */
    IpDebugSite site[IpDebugSites];
} IpDebugList;

/** DR0-DR3 and their address masks (p. 874), 0 where the processor has none. */
typedef struct { uint64_t dr[4], mask[4]; } IpDebugReal;

/** The registers of the last hit, to see that hits go on without progress. */
typedef struct { uint64_t rip, reg[IpDebugRegisters], other; uint32_t same; } IpDebugLast;

/** What one processor has counted at one site since it was armed. Only that processor writes it.
 * The guest has gone on to the instruction hits - interrupted times. One that raises a fault then has
 * not run, and does so without another hit when the handler returns with RF = 1 (p. 713). Where the
 * guest has a breakpoint of its own at the same address, the number holds only if that handler
 * returns with RF = 1, as one has to that wants to get past it; else both hit again, and each is
 * counted. */
typedef struct {
    long id;              /**< of the site; another one: these are the numbers of an earlier site */
    uint64_t hits;        /**< in the process and at the privilege level of the site */
    uint64_t interrupted; /**< of those, the ones before whose instruction an interrupt or an NMI came */
    uint64_t foreign;     /**< exits that it alone has cost somebody else */
    uint64_t waits;       /**< times that it has had to wait for a register: above 0, hits can be missing */
    uint64_t kicked;      /**< exits for an NMI between a hit and its instruction. If the processor has
                           *   saved RF there, the instruction has run without a second hit; if not,
                           *   it has hit twice and `interrupted` does not say so */
} IpDebugCount;

/** What each processor has loaded. It judges a #DB by this and not by the list, which may have
 * changed since its last entry. */
typedef struct {
    long number;                 /**< of the list that is loaded */
    uint8_t slot[IpDebugSites];  /**< 1 + n for DRn; 0: not armed, or it waits for a register */
    uint8_t held;                /**< bit n: DRn */
    uint8_t watch;               /**< something is armed, held or not */
    uint8_t waiting;             /**< bit s: site s is armed and has no register */
    uint8_t in;                  /**< in the root of a watched process: by the caller, before ip_debug_stale() */
    uint8_t was;                 /**< `in` when the list was loaded */
    uint8_t views;               /**< it has a site that depends on `in` */
    uint8_t merged;              /**< the VMCB has the processor's DR6 and DR7, not the guest's */
    uint8_t resume;              /**< the instruction at `at` still has to run behind its hit */
    uint8_t hit;                 /**< bit s: the hit that is resumed was one of site s */
#if HV_TRAPS
    uint32_t pages;              /**< which pages the sites behind IpDebugPlain are of, 0 for none: by the caller,
                                  *   before ip_debug_stale() */
    uint32_t pages_were;         /**< `pages` when the list was loaded */
#endif
    IpDebugSite site[IpDebugSites]; /**< of the list; one that waits for `in` is not armed here */
    IpDebugReal own;             /**< the guest's values of the held registers */
    uint64_t dr6, dr7;           /**< the guest's while `merged` */
    uint64_t seen;               /**< DR6 of the processor at the last exit */
    uint64_t at, count;          /**< RIP and RCX of the hit that is resumed */
    uint64_t other;              /**< signs of progress: exits but those for a #DB, an interrupt, a
                                  *   virtual one or an NMI, any with RIP or RCX past the hit that is
                                  *   resumed, new sites */
    IpDebugLast last;
    IpDebugCount counts[IpDebugSites];
} IpDebugCpu;

/** Whose a #DB is. Bit s of a set is site s. */
typedef struct {
    uint8_t mine;    /**< sites in their own process and at their own privilege level */
    uint8_t foreign; /**< sites whose address somebody else has reached */
    uint8_t guest;   /**< 1: the guest gets a #DB */
} IpDebugVerdict;

/** Bits of IpDebugRecord.state. */
enum { IpDebugInterrupted = 1, IpDebugGuestFirst = 2, IpDebugWhole = 4, IpDebugStateBits = 3 };

typedef struct {
    uint64_t tsc, rip, rflags, cr3;
    uint64_t reg[IpDebugRegisters];
    uint64_t stack[IpDebugWords];
    uint32_t cpu;
    volatile long state;         /**< 0: free, or still being written. Else IpDebugWhole, the flags,
                                  *   and above them the number of the record */
    uint8_t site, cpl, words;    /**< words: how many of `stack` could be read */
#if HV_TRAPS
    uint8_t silent;              /**< 1: no hit. The instruction ran with RF = 1: ip_trap_silent() */
#endif
    long id;                     /**< of the site */
} IpDebugRecord;

/** The records of all processors, in the order in which they were begun. Many write, one reads.
 * Full: the new one is lost and counted, for the reader wants the first ones too. Zeroed: empty. */
typedef struct {
    volatile long next, read;    /**< numbers of the next record to write and to read */
    volatile long lost;
    IpDebugRecord record[IpDebugRecords];
} IpDebugRing;

/* ---- the list ---- */
static inline void ip_debug_change(IpDebugList *list) { list->number = list->number == 0x7fffffff ? 1 : list->number + 1; }

/** @param which written on success: the site. A paused one keeps its place as long as there is
 *         another, for ip_debug_rearm().
 * @return NULL; "SITE ADDRESS": not canonical with 48 bits; "SITE PROCESS": 0 or not a multiple of
 *         4 KiB within 52 bits; "SITE PRIVILEGE"; "SITE TWICE"; "SITE LIST FULL". */
static inline const char *ip_debug_arm(IpDebugList *list, uint64_t process, unsigned cpl, uint64_t address, unsigned *which)
{
    unsigned free = IpDebugPlain;
    if ((address + (UINT64_C(1) << 47)) >> 48) return "SITE ADDRESS";
    if (!process || (process & ~IP_CR3_BASE)) return "SITE PROCESS";
    if (cpl > 3) return "SITE PRIVILEGE";
    for (unsigned s = IpDebugPlain; s-- > 0;) {
        const IpDebugSite *site = &list->site[s];
        if (!site->armed) {
            if (free == IpDebugPlain || site->down != IpDebugDownRepeated || list->site[free].down == IpDebugDownRepeated) free = s;
        } else if (site->process == process && site->cpl == cpl && site->address == address) return "SITE TWICE";
    }
    if (free == IpDebugPlain) return "SITE LIST FULL";
    list->site[free].process = process;
    list->site[free].address = address;
    list->site[free].cpl = (uint8_t)cpl;
    list->site[free].armed = 1;
    list->site[free].view = 0;
    list->site[free].down = IpDebugUp;
    ip_debug_change(list);
    list->site[free].id = list->number;
    *which = free;
    return 0;
}
/** Set a paused site again, with a new ID: its counts begin at 0, and so does the row of equal hits.
 * @return NULL; "SITE NOT PAUSED"; "SITE TWICE": another one has its address by now. */
static inline const char *ip_debug_rearm(IpDebugList *list, unsigned which)
{
    if (which >= IpDebugSites || list->site[which].armed || list->site[which].down != IpDebugDownRepeated) return "SITE NOT PAUSED";
    IpDebugSite *site = &list->site[which];
    for (unsigned s = 0; s < IpDebugSites; ++s) {
        const IpDebugSite *other = &list->site[s];
        if (other->armed && other->process == site->process && other->cpl == site->cpl && other->address == site->address) return "SITE TWICE";
    }
    site->armed = 1;
    site->down = IpDebugUp;
    ip_debug_change(list);
    site->id = list->number;
    return 0;
}
/** @return 0: that site is not armed, and nothing has changed. */
static inline int ip_debug_disarm(IpDebugList *list, unsigned which, IpDebugDown why)
{
    if (which >= IpDebugSites || !list->site[which].armed) return 0;
    list->site[which].armed = 0;
    list->site[which].down = (uint8_t)why;
    ip_debug_change(list);
    return 1;
}
static inline const char *ip_debug_down_name(IpDebugDown why)
{
    return why == IpDebugDownRepeated ? "BREAKPOINT REPEATED" : why == IpDebugDownForeign ? "FOREIGN HITS" :
           why == IpDebugDownSession ? "SESSION" : why == IpDebugDownView ? "WATCH ENDED" : why == IpDebugDownOrder ? "ORDER" : "UP";
}

/* ---- the registers ---- */
/** Bit n: DR7 enables DRn, by Ln or Gn (pp. 859-860). */
static inline uint32_t ip_debug_enabled(uint64_t dr7)
{
    uint32_t used = 0;
    for (unsigned n = 0; n < 4; ++n) if (dr7 >> 2 * n & 3) used |= 1u << n;
    return used;
}
/** The bits of DR7 that belong to these registers: Ln, Gn, R/Wn, LENn. */
static inline uint64_t ip_debug_fields(uint32_t slots)
{
    uint64_t bits = 0;
    for (unsigned n = 0; n < 4; ++n) if (slots >> n & 1) bits |= UINT64_C(3) << 2 * n | UINT64_C(0xf) << (16 + 4 * n);
    return bits;
}
/** DR7 for the processor: Gn of each held register, R/Wn = 00 for execution and LENn = 00, which
 * goes with it (pp. 860-861). The rest is the guest's. */
static inline uint64_t ip_debug_merged(uint64_t guest, uint32_t held)
{
    uint64_t dr7 = guest & ~ip_debug_fields(held);
    for (unsigned n = 0; n < 4; ++n) if (held >> n & 1) dr7 |= UINT64_C(2) << 2 * n;
    return dr7;
}

/** Does this processor have to load before its next VMRUN?
 * @param number of the list now. @param dr7 the guest's. */
static inline int ip_debug_stale(const IpDebugCpu *d, long number, uint64_t dr7)
{
    if (d->number != number || (d->views && d->in != d->was)) return 1;
#if HV_TRAPS
    if (d->pages != d->pages_were) return 1;
#endif
    if (!d->watch) return 0;
    const uint32_t used = ip_debug_enabled(dr7);
    return (d->held & used) || (d->waiting && (used | d->held) != 0xf);
}

/** Give the guest its values back, choose a register for each armed site, and take those. A site
 * keeps the one it has unless the guest enables it. The counts of a new site begin at 0; those of
 * one that was taken down stay.
 * @param dr7  the guest's.
 * @param real what the processor has; changed to what it has to get.
 * @return the set of sites that found no register: they do not hit until one is free. */
static inline unsigned ip_debug_load(IpDebugCpu *d, const IpDebugList *list, uint64_t dr7, IpDebugReal *real)
{
    const uint32_t used = ip_debug_enabled(dr7);
    uint32_t held = 0, waited = d->waiting;
    for (unsigned n = 0; n < 4; ++n) if (d->held >> n & 1) {
        real->dr[n] = d->own.dr[n];
        real->mask[n] = d->own.mask[n];
    }
    d->watch = d->waiting = d->views = 0;
    d->was = d->in;
#if HV_TRAPS
    d->pages_were = d->pages;
#endif
    for (unsigned s = 0; s < IpDebugSites; ++s) {
        d->site[s] = list->site[s];
        if (d->site[s].armed && d->site[s].view) {
            d->views = 1;
            d->site[s].armed = d->in;
        }
        if (d->counts[s].id != d->site[s].id) {
            ++d->other; /* the equal hits in a row were those of the site before it */
            d->counts[s].id = d->site[s].id;
            d->counts[s].hits = d->counts[s].interrupted = d->counts[s].foreign = d->counts[s].waits = d->counts[s].kicked = 0;
            d->hit &= (uint8_t)~(1u << s); /* and so was the one that is resumed */
            waited &= ~(1u << s);
        }
        if (d->slot[s] && (!d->site[s].armed || used >> (d->slot[s] - 1) & 1)) d->slot[s] = 0;
        if (d->slot[s]) held |= 1u << (d->slot[s] - 1);
        d->watch |= d->site[s].armed;
    }
    for (unsigned s = 0; s < IpDebugSites; ++s) {
        if (!d->site[s].armed || d->slot[s]) continue;
        for (unsigned n = 4; n-- > 0 && !d->slot[s];) if (!((used | held) >> n & 1)) d->slot[s] = (uint8_t)(n + 1);
        if (d->slot[s]) held |= 1u << (d->slot[s] - 1);
        else {
            d->waiting |= (uint8_t)(1u << s);
            if (!(waited >> s & 1)) ++d->counts[s].waits;
        }
    }
    for (unsigned s = 0; s < IpDebugSites; ++s) if (d->slot[s]) {
        const unsigned n = d->slot[s] - 1u;
        d->own.dr[n] = real->dr[n];
        d->own.mask[n] = real->mask[n];
        real->dr[n] = d->site[s].address;
        real->mask[n] = 0; /* a mask would make more addresses hit (p. 874) */
    }
    d->held = (uint8_t)held;
    d->number = list->number;
    return d->waiting;
}

/** An INIT has reset DR0-DR3 (p. 966), and the VMCB has the values of DR6 and DR7 after one:
 * nothing is loaded, and the next look at the list loads again. The masks are not reset ("Other
 * Model-Specific Registers", p. 966), so the guest's have to go back.
 * @param real what the processor has; its masks are changed to what it has to get. */
static inline void ip_debug_init(IpDebugCpu *d, IpDebugReal *real)
{
    for (unsigned n = 0; n < 4; ++n) if (d->held >> n & 1) real->mask[n] = d->own.mask[n];
    for (unsigned s = 0; s < IpDebugSites; ++s) d->slot[s] = 0;
    d->held = d->watch = d->waiting = d->merged = d->resume = d->hit = 0;
    d->number = 0;
}

/* ---- in and out of the guest ---- */
/** The intercepts of 004h: reads in 15:0, writes in 31:16, bit n for DRn (p. 1241). DR4 and DR5
 * are other names of DR6 and DR7 (p. 1754). */
static inline uint32_t ip_debug_intercepts(const IpDebugCpu *d)
{
    if (d->held) return (d->held | 0xf0u) * 0x10001u;
    return d->watch ? 0xa0u << 16 : 0;
}
static inline void ip_debug_intr(uint8_t *vmcb, int on)
{
    const uint32_t vector3 = ip_vmcb32(vmcb, IpVmcbVector3) & ~1u;
    ip_vmcb_put32(vmcb, IpVmcbVector3, vector3 | (on ? 1u : 0u));
}

/** Before every VMRUN, behind everything that writes EVENTINJ. Without a site it only takes its
 * own intercepts away.
 *
 * An event at the entry that resumes a hit: an NMI or an interrupt comes before the instruction,
 * so it goes in with RF = 0 and the site hits again. An exception is one that the instruction has
 * raised; its frame has RF = 1 on the bare machine too (p. 713).
 * @return 1: the hit that was to be resumed is interrupted. */
static inline int ip_debug_entry(uint8_t *vmcb, IpDebugCpu *d)
{
    const uint64_t flags = ip_vmcb64(vmcb, 0x570), event = ip_vmcb64(vmcb, 0x0a8);
    int interrupted = 0, wait = 0;
    ip_vmcb_put32(vmcb, 0x004, ip_debug_intercepts(d));
    ip_vmcb_put32(vmcb, 0x008, (ip_vmcb32(vmcb, 0x008) & ~2u) | (d->held ? 2u : 0));
    if (d->resume && (!(flags & IP_FLAG_RF) || ip_vmcb64(vmcb, 0x578) != d->at)) d->resume = 0;
    if (d->resume && (event >> 31 & 1)) {
        const unsigned type = event >> 8 & 7;
        interrupted = type == 0 || type == 2;
        d->resume = 0;
    } else if (d->resume && !d->held) {
        d->resume = 0; /* taken down meanwhile: RF as the hit had saved it */
        ip_vmcb_put64(vmcb, 0x570, flags & ~IP_FLAG_RF);
    }
    if (interrupted) ip_vmcb_put64(vmcb, 0x570, flags & ~IP_FLAG_RF);
    /* With the shadow the processor takes no interrupt before the instruction (p. 1019). */
    if (d->resume) wait = (flags & IP_FLAG_IF) && !(ip_vmcb32(vmcb, 0x068) & 1);
    ip_debug_intr(vmcb, wait);
    if (!d->held) return interrupted;
    d->dr6 = ip_vmcb64(vmcb, 0x568);
    d->dr7 = ip_vmcb64(vmcb, 0x560);
    ip_vmcb_put64(vmcb, 0x568, IP_DR6_NONE);
    ip_vmcb_put64(vmcb, 0x560, ip_debug_merged(d->dr7, d->held));
    d->merged = 1;
    return interrupted;
}

/** The guest's DR6 behind a #DB: B3-B0 are those of this one, the others add up, and BLD is
 * cleared by a bus lock only (p. 857). A cause that is the hypervisor's alone changes nothing. */
static inline uint64_t ip_debug_dr6(uint64_t old, uint64_t seen, uint32_t held)
{
    const uint64_t hit = seen & 0xf & ~(uint64_t)held;
    if (!hit && !(seen & IP_DR6_TRAPS) && (seen & IP_DR6_BLD)) return old;
    return ((old & ~UINT64_C(0xf)) | hit | (seen & IP_DR6_TRAPS)) & (seen & IP_DR6_BLD ? ~UINT64_C(0) : ~IP_DR6_BLD);
}

/** After every #VMEXIT, before anything reads DR6, DR7 or RFLAGS in the VMCB.
 *
 * Is the instruction behind a hit still to run? RIP alone does not say it: a REP is interrupted
 * with RF = 1 (p. 517) and RIP at the instruction (p. 870), but RCX has counted (p. 73); and a
 * jump to itself leaves RF = 0.
 * @param code EXITCODE. @param rcx the guest's.
 * @return 1: the exit is for an interrupt that comes before the instruction, and the hit is
 *         interrupted. */
static inline int ip_debug_exit(uint8_t *vmcb, IpDebugCpu *d, uint64_t code, uint64_t rcx)
{
    ip_debug_intr(vmcb, 0);
    if (code != 0x41 && code != 0x60 && code != 0x61 && code != 0x64) ++d->other;
    if (d->merged) {
        const uint64_t dr7 = ip_vmcb64(vmcb, 0x560), ours = ip_debug_fields(d->held);
        d->seen = ip_vmcb64(vmcb, 0x568);
        /* The processor may have cleared GD, and Ln at a task switch. */
        ip_vmcb_put64(vmcb, 0x560, (dr7 & ~ours) | (d->dr7 & ours));
        ip_vmcb_put64(vmcb, 0x568, ip_debug_dr6(d->dr6, d->seen, d->held));
        d->merged = 0;
    }
    if (!d->resume) return 0;
    const uint64_t flags = ip_vmcb64(vmcb, 0x570);
    const int there = ip_vmcb64(vmcb, 0x578) == d->at && rcx == d->count;
    if (!there) ++d->other; /* the resume works, also if this exit is for an interrupt or an NMI */
    if (there && code == 0x61) for (unsigned s = 0; s < IpDebugSites; ++s) if (d->hit >> s & 1) ++d->counts[s].kicked;
    d->resume = there && (flags & IP_FLAG_RF);
    if (!d->resume || code != 0x60) return 0;
    ip_vmcb_put64(vmcb, 0x570, flags & ~IP_FLAG_RF);
    d->resume = 0;
    return 1;
}

/** The last check before VMRUN, behind ip_debug_entry(): will the held registers hit?
 * @param real what the processor has now.
 * @return NULL, or "BREAKPOINT LOST". */
static inline const char *ip_debug_gate(const uint8_t *vmcb, const IpDebugCpu *d, const IpDebugReal *real)
{
    const uint64_t dr7 = ip_vmcb64(vmcb, 0x560);
    uint32_t held = 0;
    for (unsigned s = 0; s < IpDebugSites; ++s) {
        if (!d->slot[s]) continue;
        const unsigned n = d->slot[s] - 1u;
        held |= 1u << n;
        if (real->dr[n] != d->site[s].address || real->mask[n]) return "BREAKPOINT LOST";
        if ((dr7 & ip_debug_fields(1u << n)) != UINT64_C(2) << 2 * n) return "BREAKPOINT LOST";
    }
    return held == d->held && (!held || (ip_vmcb32(vmcb, 0x008) >> 1 & 1)) ? 0 : "BREAKPOINT LOST";
}

/* ---- exit 41h ---- */
/** @param cr3 the guest's, with whatever bits 11:0 hold. */
static inline IpDebugVerdict ip_debug_judge(const IpDebugCpu *d, uint64_t cr3, unsigned cpl)
{
    IpDebugVerdict v = {0, 0, 0};
    for (unsigned s = 0; s < IpDebugSites; ++s) {
        if (!d->slot[s] || !(d->seen >> (d->slot[s] - 1) & 1)) continue;
        const int mine = (cr3 & IP_CR3_BASE) == d->site[s].process && cpl == d->site[s].cpl;
        if (mine) v.mine |= (uint8_t)(1u << s);
        else v.foreign |= (uint8_t)(1u << s);
    }
    /* One without any cause is not the hypervisor's. */
    v.guest = (uint8_t)((d->seen & 0xf & ~(uint64_t)d->held) || (d->seen & IP_DR6_TRAPS) || !(d->seen & IP_DR6_BLD) ||
                        !(v.mine | v.foreign));
    return v;
}
/** Count a #DB. Sites of several processes can have the same address, and each has its bit in DR6
 * then (p. 857): the exit is that of the site whose process it is, and costs nobody else one.
 * @return the sites that have had IpDebugForeignMost foreign ones. */
static inline unsigned ip_debug_count(IpDebugCpu *d, IpDebugVerdict v)
{
    unsigned many = 0;
    for (unsigned s = 0; s < IpDebugSites; ++s) {
        if (v.mine >> s & 1) ++d->counts[s].hits;
        else if (!v.mine && (v.foreign >> s & 1) && ++d->counts[s].foreign >= IpDebugForeignMost) many |= 1u << s;
    }
    d->hit = v.guest ? 0 : v.mine;
    return many;
}
/** ip_debug_entry() or ip_debug_exit() has said that the hit is interrupted. */
static inline void ip_debug_again(IpDebugCpu *d)
{
    for (unsigned s = 0; s < IpDebugSites; ++s) if (d->hit >> s & 1) ++d->counts[s].interrupted;
    d->hit = 0;
}
/** The guest gets its #DB. The frame of one has RF = 0 (p. 713); DR6 and DR7 are right already. */
static inline void ip_debug_give(uint8_t *vmcb, IpDebugCpu *d)
{
    ip_vmcb_put64(vmcb, 0x570, ip_vmcb64(vmcb, 0x570) & ~IP_FLAG_RF);
    ip_vmcb_put64(vmcb, 0x0a8, IP_EVENT_DB);
    d->resume = 0;
}
/** The hit was for nobody but the hypervisor: the instruction runs now. Also after a foreign one.
 * The saved DR7 is what a handler would see (p. 1004), so GD is clear in it; no handler runs, and
 * the guest's comes back. An INT1 since the last entry, which clears GD without an exit, is not
 * seen here. */
static inline void ip_debug_go_on(uint8_t *vmcb, IpDebugCpu *d, uint64_t rcx)
{
    ip_vmcb_put64(vmcb, 0x570, ip_vmcb64(vmcb, 0x570) | IP_FLAG_RF);
    ip_vmcb_put64(vmcb, 0x560, ip_vmcb64(vmcb, 0x560) | (d->dr7 & IP_DR7_GD));
    d->at = ip_vmcb64(vmcb, 0x578);
    d->count = rcx;
    d->resume = 1;
}

/** Count hits without progress. An interrupt between two hits is none: with a resume that does not
 * work the timer would come again and again, and the count would never end.
 * @return 1: IpDebugSameMost of them in a row. */
static inline int ip_debug_same(IpDebugCpu *d, uint64_t rip, const uint64_t reg[IpDebugRegisters])
{
    IpDebugLast *last = &d->last;
    int same = last->rip == rip && last->other == d->other;
    for (unsigned i = 0; i < IpDebugRegisters; ++i) {
        same &= last->reg[i] == reg[i];
        last->reg[i] = reg[i];
    }
    last->rip = rip;
    last->other = d->other;
    last->same = same ? last->same + 1 : 0;
    return last->same >= IpDebugSameMost;
}

/* ---- records ---- */
/** A place for the next record. The caller fills it and calls ip_debug_whole().
 * @param number written with it.
 * @return NULL: the ring is full, and the hit is in `lost`. */
static inline IpDebugRecord *ip_debug_claim(IpDebugRing *ring, long *number)
{
    for (;;) {
        const long next = ring->next;
        if ((uint32_t)next - (uint32_t)ring->read >= IpDebugRecords) {
            _InterlockedIncrement(&ring->lost);
            return 0;
        }
        if (_InterlockedCompareExchange(&ring->next, (long)((uint32_t)next + 1), next) != next) continue;
        *number = next;
        return &ring->record[(uint32_t)next % IpDebugRecords];
    }
}
/** The record is complete, and the reader may have it.
 * @param flags 0 or IpDebugGuestFirst.
 * @return for ip_debug_mark(). */
static inline long ip_debug_whole(IpDebugRecord *record, long number, long flags)
{
    const long state = (long)((uint32_t)number << IpDebugStateBits) | IpDebugWhole | flags;
    record->state = state;
    return state;
}
/** The hit of this record was interrupted. Nothing happens if the reader has it already, also when
 * another hit has its place by now; IpDebugCount has the number in any case. */
static inline void ip_debug_mark(IpDebugRecord *record, long state)
{
    _InterlockedCompareExchange(&record->state, state | IpDebugInterrupted, state);
}
/** Take the oldest record. One reader at a time.
 * @return 0: there is none, or the oldest is still being written. */
static inline int ip_debug_take(IpDebugRing *ring, IpDebugRecord *out)
{
    IpDebugRecord *record = &ring->record[(uint32_t)ring->read % IpDebugRecords];
    if (ring->read == ring->next || !record->state) return 0;
    __movsb((unsigned char *)out, (const unsigned char *)record, sizeof *out); /* no memcpy in the images */
    out->state = _InterlockedExchange(&record->state, 0); /* with a mark that came during the copy */
    ring->read = (long)((uint32_t)ring->read + 1);
    return 1;
}

/* ---- MOV DR ---- */
/** The register of an exit 20h-3Fh: bit 4 of the code is a write (p. 1241 has the same order).
 * @return 0-3, 6 or 7; 8: not one that is intercepted here. */
static inline unsigned ip_debug_register(const IpDebugCpu *d, uint64_t code)
{
    unsigned n = (unsigned)code & 0xf;
    if (code < 0x20 || code > 0x3f) return 8;
    if (n == 4 || n == 5) n += 2;
    return n > 7 || (n < 4 && !(d->held >> n & 1)) ? 8 : n;
}
/** "All normal exception checks take precedence" over these intercepts (p. 998), and general detect
 * should be one of them. Should an exit come with GD = 1 all the same, the #DB is made here: B3-B0
 * are updated, BD is set, GD is cleared (pp. 857, 871).
 * @return 1: the guest has its #DB, and the instruction has not executed. */
static inline int ip_debug_detect(uint8_t *vmcb, IpDebugCpu *d)
{
    const uint64_t dr7 = ip_vmcb64(vmcb, 0x560);
    if (!(dr7 & IP_DR7_GD)) return 0;
    ip_vmcb_put64(vmcb, 0x560, dr7 & ~IP_DR7_GD);
    ip_vmcb_put64(vmcb, 0x568, (ip_vmcb64(vmcb, 0x568) & ~UINT64_C(0xf)) | 1u << 13);
    ip_debug_give(vmcb, d);
    return 1;
}
/** In 64-bit code all 64 bits count, else the lower 32 (pp. 856, 1754). EFER.LMA with CS.L. */
static inline uint64_t ip_debug_width(const uint8_t *vmcb, uint64_t value)
{
    const int code64 = (ip_vmcb32(vmcb, 0x4d0) >> 10 & 1) && (ip_vmcb32(vmcb, 0x410) >> 25 & 1);
    return code64 ? value : (uint32_t)value;
}
/** @param n of ip_debug_register(), not 8. */
static inline uint64_t ip_debug_read(const uint8_t *vmcb, const IpDebugCpu *d, unsigned n)
{
    return ip_debug_width(vmcb, n < 4 ? d->own.dr[n] : ip_vmcb64(vmcb, n == 6 ? 0x568 : 0x560));
}
/** The guest writes. DR6 and DR7 have bits that hold what the processor wants. Which ones those
 * are is asked of the processor: the caller writes ip_debug_ask() into its own register and passes
 * what it reads there. What has an effect in the host is left out of that and added here.
 * @param back for n = 6 and 7 only. */
static inline uint64_t ip_debug_ask(unsigned n, uint64_t value) { return n == 7 ? value & ~IP_DR7_LIVE : value; }
static inline void ip_debug_write(uint8_t *vmcb, IpDebugCpu *d, unsigned n, uint64_t value, uint64_t back)
{
    if (n < 4) d->own.dr[n] = value;
    else if (n == 6) ip_vmcb_put64(vmcb, 0x568, back);
    else ip_vmcb_put64(vmcb, 0x560, (back & ~IP_DR7_LIVE) | (value & IP_DR7_LIVE));
}
#endif
