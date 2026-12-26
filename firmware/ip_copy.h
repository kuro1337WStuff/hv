/** @file A copy of the memory of one process as it was at one moment: the store, the list, the walk through
 * all of its page tables, and the rules for what one hold takes. ip_copying.h stops the machine for it.
 *
 * The hold. The gate of the nested map is closed (ip_smp.h), and every other processor is outside the guest
 * until it opens. Nothing of the guest runs then, so all that one hold reads was there at the same moment:
 *
 *   it runs guest code       a kick gets it out between two instructions, or between two steps of a repeated
 *                            string instruction. Such a one can be interrupted (p. 713); that this is between
 *                            two steps is an inference
 *   it is in a delivery      the exit interrupts it (p. 993), and behind the hold it is made again (ip_event.h).
 *                            A part of its frame can be on the stack by then: an inference, no page says it
 *   an interrupt is pending  it stays so: an exit clears GIF (p. 991), which holds it (p. 1015). A wait sets GIF
 *                            again for moments (ip_window()), and IF is 0 in them
 *   it sleeps in HLT         the kick gets it out as well
 *   it is being started      it has no guest code to run before it comes to the gate, and waits there
 *   it was never started     it is where the firmware left it (IpSmpForeign), and is not held. It runs no code
 *                            of the guest's, but it has the memory
 *
 * How long. IP_COPY_HOLD for the work, looked at behind every entry and every page, whatever was asked for. The
 * list and the first read of its pages have half of that, so that there is time for the second one.
 * Before it comes the time until all are out, most often far less; it has the bound of every closing
 * (IP_WAIT_KICK, KICK LOST). Each copy tells both. Nothing here runs, and nothing exits, unless it is ordered.
 *
 * How often. A bound for one hold is none for a stream of them: with each hold right behind the last one the
 * guest would have next to no time. So behind a hold the gate stays open for as long as the hold was, with its
 * closing, and for IP_COPY_PAUSE at least. An order before that is refused (ip_copy_soon) and holds nobody. However
 * many copies are ordered, and by whatever carrier, they take at most half of the machine's time. Behind every order
 * of the PC, whatever it is for, the machine runs as long as it has lasted (ip_serial_rest()). That has no shortest
 * time, and this one holds for whoever orders a copy.
 *
 * More than one hold can take. Two ways were compared:
 *
 *   parts   each hold copies what fits, and the next one goes on behind it. Each part is of one moment, and
 *           two parts are of two. It costs nothing between the holds and changes no nested table.
 *   a log   the machine runs while the parts are fetched, and what was written since is copied again in a
 *           last hold. That would be one moment for all, if the log had every write. The D bit of a nested
 *           entry is set by a processor's write (pp. 619, 621). A device's write sets none there: an IOMMU
 *           that can set one does it in its own host table, if the device's entry asks for it (HDSup and
 *           HAD, 48882 Rev. 3.11, physical p. 88), and none is set up here. So a page that a disk has
 *           filled since would pass as unchanged, unless all are read once more, and that takes what the
 *           log was to save. The walk of a guest's table sets it without a write of the guest (p. 1036).
 *           It needs leaves of 4 KiB for each page of the process, and a last hold that grows with what the
 *           process writes in the hours of a serial line.
 *
 * Parts it is: they say less, and what they say is true. The store is large enough for a small program in one
 * hold, and with a range the analyst decides what has to be in one part.
 *
 * The list and the pages are made in the same hold, so a page is always that of its entry, however often the
 * guest gives the address another frame.
 *
 * What the analyst can conclude: two pages of the same part were in memory together. What he cannot: anything
 * about two pages of different parts; that a page was not there because it is missing from the list (an entry
 * of zero says nothing and is not listed); that one with IpCopyAbsent was not in memory. The clocks run on, so the
 * guest can notice a hold.
 *
 * Devices. DMA goes on during a hold, and so does the firmware's SMM: an external SMI is held while GIF is 0
 * (p. 1015), and a wait sets it. So behind the last page all are read once more. What is the same both times was in
 * memory together at the moment between the two reads, unless a device has put the old bytes back meanwhile. A page
 * that is not the same has the mark `changing`: the store has it as the second read has found it, and parts of it can
 * be older than others. One that was all zeros before has the mark alone. There is no third read, for a device that
 * goes on would need a fourth. `compared` tells whether the time was enough for all. Not found is what has the old
 * bytes again by the second read. Who has written cannot be told, only that no processor of the guest did.
 *
 * Absent means that the entry is not present in the page tables, and no more. The page can still be in memory:
 * Windows keeps one that it has taken from a process in RAM until it is used again or the frame is needed
 * (learn.microsoft.com/en-us/windows/win32/memory/working-set), and a program can have its own pages taken, on
 * purpose too, to hide them from a copy. So the record has the entry as it is. Whether it names a frame, and in which
 * bits, is the format of that system and not known here. The analyst can take one from it and order that frame
 * (IpSerialFrames). That is another hold, and by then the frame can belong to somebody else.
 *
 * Another process at the same address. The frame of a top table is given to somebody else when a process has
 * ended. So the entries of the top table are kept, and the next part of the same process counts those that
 * lead elsewhere now (`moved`). With none it is as good as certain the same one, and no more than that.
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46.
 *
 * Pure: the caller reads the guest's memory. Host test: lab/tests/ip_copy_test.c. */
#ifndef HV_IP_COPY_H
#define HV_IP_COPY_H
#include "ip_walk.h"

/** 50 ms, in units of ip_clock.h. A starting value, not measured. */
#define IP_COPY_HOLD UINT64_C(500000)
/** 10 ms, the shortest time between two holds. A starting value too. */
#define IP_COPY_PAUSE UINT64_C(100000)
/** Why an order is refused that comes before the pause is over. The same one is good later. */
static const char ip_copy_soon[] = "COPY TOO SOON";
enum {
    IpCopyPages = 4096,    /**< of 4 KiB that the store has room for */
    IpCopyRecords = 8192,
    IpCopyLevels = 5
};

typedef enum {
    IpCopyKept = 1, /**< in the store */
    IpCopyZero,     /**< all zeros, and so not in the store */
    IpCopyAbsent,   /**< the entry is not present, and not zero. The page can still be in memory. It is not fetched */
    IpCopyRefused   /**< not read: not plain memory of the guest (ip_walk_plain()), or an entry that the
                     *   processor would not take or that is not WB (ip_walk_step()) */
} IpCopyWhat;
enum { IpCopyW = 1, IpCopyU = 2, IpCopyX = 4 }; /**< rights by the entries of all levels together (pp. 618-620) */

/** So many pages of 4 KiB from an address on. Those with a copy have a record each; neighbours without one that
 * have the same entry share one. */
typedef struct {
    uint64_t linear; /**< the physical one in a copy of frames */
    uint64_t frame;  /**< physical, as the guest sees it; 0 where no entry says it */
    uint64_t entry;  /**< the last one of the walk, as it is; 0 in a copy of frames */
    uint64_t pages;
    uint32_t copy;   /**< its number in the store, from 1; 0: none */
    uint8_t what;    /**< IpCopyWhat */
    uint8_t rights;  /**< IpCopyW and so on; 0 for IpCopyAbsent */
    uint8_t shift;   /**< the entry covers 1 << shift bytes: 12, or more for a large page */
    uint8_t changing; /**< 1: the second read has found another content */
} IpCopyRecord;
_Static_assert(sizeof(IpCopyRecord) == 40, "goes to the PC as it is");

typedef enum {
    IpCopyNever,    /**< there is no copy */
    IpCopyDone,     /**< all that was asked for */
    IpCopyFull,     /**< no room for another page */
    IpCopyListFull, /**< or for another record */
    IpCopyTime      /**< IP_COPY_HOLD is over */
} IpCopyEnd;

/** What is known of the last copy. Goes to the PC as it is, words of eight bytes. */
typedef struct {
    uint64_t number;  /**< from 1 since the start of the machine */
    uint64_t end;     /**< IpCopyEnd */
    uint64_t process; /**< 0: a copy of frames */
    uint64_t from, to; /**< as asked for; `to` is behind the last byte, 0 at the end of all addresses */
    uint64_t next;    /**< where the next part begins; 0 with IpCopyDone */
    uint64_t records;
    uint64_t kept, zero, absent, refused; /**< pages of 4 KiB. More than there are records, where some share one */
    uint64_t moved;   /**< entries of the top table that were present in the last copy and lead elsewhere now; all
                       *   ones: the last copy was of something else */
    uint64_t tsc;     /**< the guest's, when all were out */
    uint64_t closing; /**< ticks until they were */
    uint64_t hold;    /**< ticks from the order to close until the gate opens, with `closing` */
    uint64_t cr0, cr4, efer; /**< of the processor whose paging mode was used; without EFER.SVME, which is the
                              *   hypervisor's */
    uint64_t compared; /**< pages that were read twice: `kept` and `zero` together, unless the time was over */
    uint64_t changing; /**< of these, with another content the second time */
} IpCopyTold;
enum { IpCopyWords = sizeof(IpCopyTold) / 8 };

typedef struct {
    IpWalk at;
    uint64_t entry; /**< that has led to this table */
    uint8_t rights;
} IpCopyLevel;
/** Where the walk is. */
typedef struct {
    IpCopyLevel level[IpCopyLevels];
    unsigned deep;
    uint64_t linear;
    uint64_t left; /**< pages from there on */
} IpCopyWalk;

/** In the block. Zeroed: there is no copy. */
typedef struct {
    uint8_t page[IpCopyPages][0x1000];
    IpCopyRecord record[IpCopyRecords];
    uint64_t top[512]; /**< the top table of `told.process` */
    IpCopyTold told;
    uint64_t again;    /**< TSC: no hold before it */
} IpCopy;

/** @param hold ticks, with the closing. @param least IP_COPY_PAUSE in ticks.
 * @return ticks that the machine has to run behind it. */
static inline uint64_t ip_copy_pause(uint64_t hold, uint64_t least) { return hold > least ? hold : least; }

/* ---- the walk ---- */
/** Where the lower half of the addresses ends, which is all that a program has: with four levels, with five, and
 * outside long mode, where a system can give its programs more. */
static inline uint64_t ip_copy_half(const uint8_t *vmcb)
{
    if (!(ip_vmcb32(vmcb, 0x4d0) >> 10 & 1)) return UINT64_C(1) << 31;
    return UINT64_C(1) << (ip_vmcb64(vmcb, 0x548) >> 12 & 1 ? 56 : 47);
}
/** Begin at `from`. In long mode the range lies in one half of the addresses, so that the kernel's is copied only
 * if somebody asks for it.
 * @return NULL; "COPY RANGE": not whole pages, empty, or not in one half; "COPY NOT PAGED"; "COPY ROOT": the
 *         process has no top table that can be read (ip_walk_from()). */
static inline const char *ip_copy_walk(IpCopyWalk *w, const uint8_t *vmcb, uint64_t process, uint64_t from, uint64_t to)
{
    const int is_long = ip_vmcb32(vmcb, 0x4d0) >> 10 & 1;
    const uint64_t half = ip_copy_half(vmcb);
    IpWalk first;
    if ((from | to) & 0xfff || to - 1 < from || from == to) return "COPY RANGE";
    if (is_long ? to - 1 >= half && from < 0 - half : to - 1 > 0xffffffffu) return "COPY RANGE";
    const IpWalkStep step = ip_walk_from(vmcb, process, 0, from, &first);
    if (step == IpWalkDone) return "COPY NOT PAGED";
    if (step != IpWalkOn) return "COPY ROOT";
    w->deep = 0;
    w->linear = from;
    w->left = (to - from) >> 12;
    w->level[0].at = first;
    w->level[0].entry = 0;
    w->level[0].rights = IpCopyW | IpCopyU | IpCopyX;
    return 0;
}
/** Physical address of the eight bytes with the next entry. */
static inline uint64_t ip_copy_slot(const IpCopyWalk *w) { return ip_walk_slot(&w->level[w->deep].at) & ~UINT64_C(7); }

/** Address bits that one table of this level decides, with those below. */
static inline unsigned ip_copy_span(const IpWalk *at) { return at->shift + (at->mode == IpWalkShort ? 10 : 9); }
/** The rest of an area from the current address on, in pages, as far as it was asked for. */
static inline uint64_t ip_copy_rest(const IpCopyWalk *w, unsigned shift)
{
    const uint64_t rest = ((UINT64_C(1) << shift) - (w->linear & ((UINT64_C(1) << shift) - 1))) >> 12;
    return rest < w->left ? rest : w->left;
}
/** Go on behind so many pages, and up out of each table that ends there. */
static inline void ip_copy_pass(IpCopyWalk *w, uint64_t pages)
{
    const uint64_t was = w->linear;
    w->linear += pages << 12;
    w->left -= pages;
    while (w->deep && (was ^ w->linear) >> ip_copy_span(&w->level[w->deep].at)) --w->deep;
    w->level[w->deep].at.linear = w->linear;
}

/** Take an entry.
 * @param word at ip_copy_slot().
 * @param r    filled in unless the answer is IpWalkOn; `what` and `copy` are for the caller where it is
 *             IpWalkDone. ip_copy_pass() has to follow with r->pages.
 * @return IpWalkOn: it leads to another table. IpWalkDone: r->frame is the page. IpWalkAbsent, IpWalkNo. */
static inline IpWalkStep ip_copy_step(IpCopyWalk *w, const uint8_t *vmcb, uint64_t word, IpCopyRecord *r)
{
    const IpCopyLevel *l = &w->level[w->deep];
    const int is_short = l->at.mode == IpWalkShort, first_pae = l->at.mode == IpWalkPae && l->at.shift == 30;
    const uint64_t entry = is_short ? (uint32_t)(word >> 8 * (ip_walk_slot(&l->at) & 4)) : word;
    uint8_t rights = l->rights;
    IpWalk at = l->at;
    if (!first_pae) rights &= (uint8_t)((entry >> 1 & 3) | (is_short || !(entry >> 63) ? IpCopyX : 0));
    const IpWalkStep step = ip_walk_step(vmcb, &at, word);
    if (step == IpWalkOn) {
        IpCopyLevel *next = &w->level[++w->deep];
        next->at = at;
        next->entry = entry;
        next->rights = rights;
        return step;
    }
    r->linear = w->linear;
    r->frame = step == IpWalkDone ? at.at & ~UINT64_C(0xfff) : 0;
    r->entry = entry;
    r->pages = step == IpWalkDone ? 1 : ip_copy_rest(w, l->at.shift);
    r->copy = 0;
    r->what = step == IpWalkAbsent ? IpCopyAbsent : IpCopyRefused;
    r->rights = step == IpWalkAbsent ? 0 : rights;
    r->shift = (uint8_t)l->at.shift;
    r->changing = 0;
    return step;
}
/** The table itself cannot be read: a record for all that it would have decided. */
static inline void ip_copy_shut(const IpCopyWalk *w, IpCopyRecord *r)
{
    const IpCopyLevel *l = &w->level[w->deep];
    const unsigned span = ip_copy_span(&l->at);
    r->linear = w->linear;
    r->frame = l->at.at;
    r->entry = l->entry;
    r->pages = ip_copy_rest(w, span);
    r->copy = 0;
    r->what = IpCopyRefused;
    r->rights = l->rights;
    r->shift = (uint8_t)span;
    r->changing = 0;
}

/* ---- the store ---- */
/** A new copy. The pages and the list of the one before are gone. */
static inline void ip_copy_begin(IpCopy *s, const uint8_t *vmcb, uint64_t process, uint64_t from, uint64_t to)
{
    IpCopyTold *t = &s->told;
    const uint64_t number = t->number + 1;
    const int same = process && t->process == process;
    for (unsigned i = 0; i < IpCopyWords; ++i) ((volatile uint64_t *)t)[i] = 0; /* volatile: no memset */
    t->number = number;
    t->process = process;
    t->from = t->next = from;
    t->to = to;
    t->moved = same ? 0 : ~UINT64_C(0);
    t->cr0 = ip_vmcb64(vmcb, 0x558);
    t->cr4 = ip_vmcb64(vmcb, 0x548);
    t->efer = ip_vmcb64(vmcb, 0x4d0) & ~(uint64_t)IpEferSvme;
}
/** Words of the top table: in PAE mode it has four, and need not begin with a page (pp. 596, 600). */
static inline unsigned ip_copy_tops(const IpCopy *s)
{
    return !(s->told.efer >> 10 & 1) && (s->told.cr4 >> 5 & 1) ? 4 : 512;
}
/** One of them, before the walk. Only entries of the half with `from` count: the kernel changes its own for
 * reasons that say nothing of the process. */
static inline void ip_copy_top(IpCopy *s, unsigned i, uint64_t word)
{
    const int is_long = s->told.efer >> 10 & 1;
    const uint64_t was = s->top[i], other = was ^ word;
    s->top[i] = word;
    if (s->told.moved == ~UINT64_C(0) || i / (ip_copy_tops(s) / 2) != (s->told.from >> (is_long ? 63 : 31) & 1)) return;
    if (is_long || ip_copy_tops(s) == 4) s->told.moved += (was & 1) && (other & (IP_WALK_BASE | 1));
    else { /* two entries of four bytes */
        s->told.moved += (was & 1) && (other & 0xfffff001u);
        s->told.moved += (was >> 32 & 1) && (other >> 32 & 0xfffff001u);
    }
}
/** Where the next page goes; NULL: the store is full. */
static inline uint8_t *ip_copy_room(IpCopy *s) { return s->told.kept < IpCopyPages ? s->page[s->told.kept] : 0; }

/** Put a record on the list, and count it. One with IpCopyKept is for the page that is in ip_copy_room().
 * @return 0: the list has no room, and nothing has changed. */
static inline int ip_copy_note(IpCopy *s, IpCopyRecord *r)
{
    IpCopyTold *t = &s->told;
    IpCopyRecord *last = t->records ? &s->record[t->records - 1] : 0;
    const int none = r->what == IpCopyAbsent || r->what == IpCopyRefused;
    if (r->what == IpCopyAbsent && !r->entry) return 1;
    if (none && last && last->what == r->what && last->entry == r->entry && last->shift == r->shift && last->rights == r->rights &&
        last->linear + (last->pages << 12) == r->linear && (!r->frame || last->frame + (last->pages << 12) == r->frame))
        last->pages += r->pages;
    else {
        if (t->records == IpCopyRecords) return 0;
        if (r->what == IpCopyKept) r->copy = (uint32_t)++t->kept;
        s->record[t->records++] = *r;
    }
    if (r->what == IpCopyZero) t->zero += r->pages;
    if (r->what == IpCopyAbsent) t->absent += r->pages;
    if (r->what == IpCopyRefused) t->refused += r->pages;
    return 1;
}
/** A page on the list was read again. @param other 1: with another content. */
static inline void ip_copy_compared(IpCopy *s, IpCopyRecord *r, int other)
{
    ++s->told.compared;
    s->told.changing += other != 0;
    r->changing = other != 0;
}
/** @param next where the next part goes on. */
static inline void ip_copy_end(IpCopy *s, IpCopyEnd end, uint64_t next)
{
    s->told.end = end;
    s->told.next = end == IpCopyDone ? 0 : next;
}

/* ---- for whoever fetches it ---- */
/** @param number from 1. @return NULL: there is none. */
static inline const uint8_t *ip_copy_page(const IpCopy *s, uint64_t number)
{
    return number - 1 < s->told.kept ? s->page[number - 1] : 0;
}
static inline const IpCopyRecord *ip_copy_record(const IpCopy *s, uint64_t number)
{
    return number - 1 < s->told.records ? &s->record[number - 1] : 0;
}
/** For a guest that asks word by word (IpCallPart). */
typedef enum {
    IpCopyTellTold,   /**< word: of IpCopyTold */
    IpCopyTellRecord, /**< which: its number; word: of 5 */
    IpCopyTellPage    /**< which: its number; word: of 512 */
} IpCopyTell;
/** @return 0: there is none. */
static inline int ip_copy_word(const IpCopy *s, IpCopyTell what, uint64_t which, uint64_t word, uint64_t *value)
{
    const uint64_t *from = what == IpCopyTellTold ? (const uint64_t *)&s->told :
                           what == IpCopyTellRecord ? (const uint64_t *)ip_copy_record(s, which) :
                           what == IpCopyTellPage ? (const uint64_t *)ip_copy_page(s, which) : 0;
    const uint64_t words = what == IpCopyTellTold ? IpCopyWords : what == IpCopyTellRecord ? sizeof(IpCopyRecord) / 8 : 512;
    if (!from || word >= words) return 0;
    *value = from[word];
    return 1;
}
#endif
