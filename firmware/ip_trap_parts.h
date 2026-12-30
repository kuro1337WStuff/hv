/** @file Where the time of a page trap goes, for an image with HV_TRAP_PARTS: ticks of the TSC for each part of
 * the three exits that one call of a function with a site makes.
 *
 *   in    400h, a fetch from a page with sites: the processor goes into A (ip_trap.h)
 *   hit   41h, the site at its instruction
 *   out   400h, a fetch from another page: it goes back to W
 *
 * One reading ends a part and begins the next, so nothing lies between two parts, and the parts from IpPartExit to
 * IpPartLast add up to IpPartWhole. A part that an exit does not come to has no reading of its own and is 0.
 * Which of the three an exit is turns out in the middle of it. So its parts wait in `piece`, and are added to the row
 * of its kind at the entry behind it. An exit of another kind is in no row, nor is one that pauses a page.
 *
 * IpPartOutside is the time from the last reading of one exit to the first of the next: the entry (ip_entry.asm),
 * VMRUN, the guest, and the way out of it. It is counted between a way in and its hit, and between a hit and its way
 * out, if no other exit came in between: there the guest runs one function at most. In front of a way in it runs
 * whatever it likes, so that is not counted.
 *
 * IpTrapCpu.stored counts the entries that ip_trap_build() stores in IpPartStore. Other work on the machine makes a
 * time longer, and not this number for one visit. A further visit does add to it, and an interrupt can cause one: it
 * goes before an instruction breakpoint (24593 Rev. 3.46, Table 8-9, physical p. 729), and its handler is in another page.
 *
 * What it does not say:
 *  - what a flush costs. The hypervisor only asks for one, in TLB_CONTROL, and VMRUN does it (24593 Rev. 3.46,
 *    physical pp. 1013-1014). It is in IpPartOutside, with the walks for the translations that are gone;
 *  - the beginning of a way in up to its first reading, and the end of a way out behind its last. Only the guest can
 *    time these two, as the rest of its own measurement;
 *  - its own cost. A reading waits for what stands in front of it (IP_CLOCK_TSC()), and to add the parts up falls into
 *    the IpPartOutside behind. An image without the switch beside this one shows that;
 *  - beneath another hypervisor, whose work it is. A part holds whatever that one does for an instruction in it.
 *
 * Pure. Host tests: lab/tests/ip_trap_parts_test.c, and ip_outside_run_test.c with /DHV_TRAP_PARTS=1 for the places
 * that read the clock. */
#ifndef HV_IP_TRAP_PARTS_H
#define HV_IP_TRAP_PARTS_H
#include <intrin.h>
#include <stdint.h>

/** In the order of an exit. Each ends where the next one begins. */
typedef enum {
    IpPartExit,    /**< from the first reading of IpExit() to the handler of the exit */
    IpPartTake,    /**< in and out: until the lock of the map is taken */
    IpPartJudge,   /**< whose exit is it? At a hit with its record */
    IpPartControl, /**< hit: DebugCtl is read, and put back if the #DB has changed it */
    IpPartDone,    /**< the rest of the handler; in and out: the lock is given back */
    IpPartLook,    /**< ip_track_look(): some tracked pages are compared, if it is their turn */
    IpPartOrder,   /**< processor 0: ip_serial_look() */
    IpPartEnter,   /**< the gate of the map, and the root of the watch */
    IpPartStore,   /**< in: ip_trap_build(), the entries of A are compared, and those that differ are stored */
    IpPartRoot,    /**< in and out: N_CR3 is loaded and a flush asked for */
    IpPartRead,    /**< in and out: DR0-DR3 and their masks are read */
    IpPartSites,   /**< in and out: which register gets which site */
    IpPartWrite,   /**< in and out: DR0-DR3 and their masks are written */
    IpPartCheck,   /**< in and hit: DebugCtl and the registers are read, for ip_debug_gate() */
    IpPartLast,    /**< the gates of the entry, up to its last reading */
    IpPartWhole,   /**< from the first reading to the last */
    IpPartOutside, /**< hit and out: from the last reading of the exit before */
    IpParts
} IpPart;
typedef enum { IpPartsIn, IpPartsHit, IpPartsOut, IpPartsKinds } IpPartsKind;

/** All exits of one kind. Ticks. Zeroed: none yet. `least` and `most` end at FFFFFFFFh, which stands for that and all
 * above it, about a second: so the record fits into what IpCpu leaves of its last page, and a processor takes no more
 * memory than the look program judges (ip_loader.c asserts it). `sum` has every tick. */
typedef struct {
    uint64_t exits;
    uint64_t gaps;  /**< those of them with IpPartOutside */
    uint64_t sum[IpParts];
    uint32_t least[IpParts], most[IpParts];
} IpPartsRow;
/** One processor. It alone writes here; processor 0 reads the rows for an answer, which can be one exit behind or have
 * the parts of the last one in half. Zeroed: no exit yet. */
typedef struct {
    uint64_t last;   /**< the reading that has ended the last part */
    uint64_t exited; /**< the first reading of this exit; 0: the processor is not in one */
    uint64_t left;   /**< the last reading of the exit before; 0: there is none */
    uint8_t kind;    /**< of this exit: 1 + IpPartsKind, 0 for another one */
    uint8_t was;     /**< of the exit before */
    uint64_t piece[IpParts];
    IpPartsRow row[IpPartsKinds];
} IpPartsCpu;

/** The guest has exited. @param tsc the first reading, never 0. */
static inline void ip_parts_exit(IpPartsCpu *c, uint64_t tsc)
{
    __stosq((unsigned long long *)c->piece, 0, IpParts);
    c->piece[IpPartOutside] = c->left ? tsc - c->left : 0;
    c->last = c->exited = tsc;
    c->kind = 0;
}
/** This part ends now. What an exit does twice is added up. */
static inline void ip_parts_end(IpPartsCpu *c, IpPart part, uint64_t tsc)
{
    c->piece[part] += tsc - c->last;
    c->last = tsc;
}
static inline void ip_parts_is(IpPartsCpu *c, IpPartsKind kind) { c->kind = (uint8_t)(1 + kind); }
/** The processor starts. The exit for its INIT, and what that has cut off, is in no row. */
static inline void ip_parts_start(IpPartsCpu *c) { c->exited = c->left = 0; }
/** It pauses a page as well: its time is not that of a trap. */
static inline void ip_parts_none(IpPartsCpu *c) { c->kind = 0; }

/** The guest is entered next: the last part ends, and the exit goes to its row. Behind the start of a processor there
 * is no exit, and nothing to add. */
static inline void ip_parts_enter(IpPartsCpu *c, uint64_t tsc)
{
    ip_parts_end(c, IpPartLast, tsc);
    if (c->exited && c->kind) {
        IpPartsRow *row = &c->row[c->kind - 1];
        const int gap = (c->kind == 1 + IpPartsHit && c->was == 1 + IpPartsIn) ||
                        (c->kind == 1 + IpPartsOut && c->was == 1 + IpPartsHit);
        c->piece[IpPartWhole] = tsc - c->exited;
        for (unsigned i = 0; i < IpParts; ++i) {
            const uint64_t ticks = c->piece[i], before = i == IpPartOutside ? row->gaps : row->exits;
            const uint32_t bound = ticks < UINT32_MAX ? (uint32_t)ticks : UINT32_MAX;
            if (i == IpPartOutside && !gap) continue;
            row->sum[i] += ticks;
            if (!before || bound < row->least[i]) row->least[i] = bound;
            if (bound > row->most[i]) row->most[i] = bound;
        }
        ++row->exits;
        row->gaps += gap;
    }
    c->was = c->exited ? c->kind : 0;
    c->exited = 0;
    c->left = tsc;
}

/** For an answer: the exits of one processor to those of the others. @param to zeroed in front of the first one. */
static inline void ip_parts_add(IpPartsRow *to, const IpPartsRow *from)
{
    for (unsigned i = 0; i < IpParts; ++i) {
        const uint64_t have = i == IpPartOutside ? to->gaps : to->exits, more = i == IpPartOutside ? from->gaps : from->exits;
        if (!more) continue;
        to->sum[i] += from->sum[i];
        if (!have || from->least[i] < to->least[i]) to->least[i] = from->least[i];
        if (from->most[i] > to->most[i]) to->most[i] = from->most[i];
    }
    to->exits += from->exits;
    to->gaps += from->gaps;
}
/** @return the part as a field of a line. */
static inline const char *ip_parts_field(IpPart part)
{
    static const char *const name[IpParts] = {
        ":EXIT=", ":TAKE=", ":JUDGE=", ":CONTROL=", ":DONE=", ":LOOK=", ":ORDER=", ":ENTER=", ":STORE=", ":ROOT=",
        ":READ=", ":SITES=", ":WRITE=", ":CHECK=", ":LAST=", ":WHOLE=", ":OUTSIDE="};
    return name[part];
}
static inline const char *ip_parts_kind(IpPartsKind kind)
{
    return kind == IpPartsIn ? "IN" : kind == IpPartsHit ? "HIT" : "OUT";
}
#endif
