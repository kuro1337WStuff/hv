/** @file The guest that shows what ip_track.h promises: a small packer of our own with three layers, at
 * CPL 3 in a watched process, and each layer copied before its first instruction.
 *
 * The stub unpacks layer 1 into the page TrTarget and jumps there. Layer 1 has the key of layer 2 and
 * unpacks it into TrOther, and layer 2 unpacks layer 3 over layer 1. So what the hypervisor has at the end
 * is more than any look at the memory afterwards could find. Every processor has pages of its own, so all
 * unpack at the same time and each knows what has to be caught from it. A second process has the same
 * programs at the same addresses in other pages, and nothing of it may be caught.
 *
 * A device writes too: an NVMe controller, over the first four bytes of a page that has run (ip_fixture_nvme.h).
 * They are the operand of an instruction that begins in the page before, so they run whatever they are, and the
 * program says which ones it has met. The device's own bytes are all that it can write without its medium.
 *
 * What it cannot show: a content that a device brings and another one replaces before the next look, a device that
 * does not snoop, and anything of real hardware as long as it runs in a virtual machine.
 *
 * This header has the call and the parts without a machine: the programs, the layers, the tables, what has
 * to be caught, the verdicts. Host tests: lab/tests/ip_fixture_track_test.c for these, and
 * lab/tests/ip_fixture_track_run_test.c for ip_fixture_track.c from its beginning to its end. */
#ifndef HV_IP_FIXTURE_TRACK_H
#define HV_IP_FIXTURE_TRACK_H
#include "ip_fixture_delivery.h"
#include "ip_track.h"

/** Run all parts on all processors, also on a single one. Called as ip_fixture_view() is, and leaves the
 * machine as that does. Lines, sums of all processors where nothing else is said:
 *
 *   IP:TRACK:<count>:EXITS=:IN=:OUT=:TIME=
 *       the packer TrRounds times in each process. NONE is without a watch, WATCH with one, OFF behind a
 *       tracking with the watch still on, AFTER behind both. No exit but those that the watch makes at
 *       its changes of the root (IN and OUT), so tracking costs nothing while it is off
 *   IP:TRACK:<part>:RECORDS=:COPIES=:KERNEL=:WRITTEN=:OUTSIDE=:OPENED=:PAGES=
 *       what has been caught since tracking began. LAYERS: the packer twice, whose second run brings the
 *       same layers again; ALIAS: a layer that is written through another address of the page; OUTSIDE:
 *       one that another processor writes from another process
 *   IP:TRACK:SELF:OPENED=:CHANGED=:LONGEST=:SPIN=
 *       every processor runs a loop at CPL 3 that writes into its own page. LONGEST and SPIN are the
 *       longest opening and the time of the loop in units of 100 ns
 *   IP:TRACK:LATER:LAYERS=:INSIDE=:OPENED=
 *       the same loop in another page, until that was opened more than TrManyOpens times. Then a layer is
 *       written there while it is open, and runs behind that, from the instruction whose write has opened
 *       it; and another one is written while it is closed. Both have to be caught from each. INSIDE counts
 *       those that the end of an opening has shown: one from each, but for a processor that stood still
 *   IP:TRACK:SHUT:... SELF on processor 0 at CPL 0 with IF = 0, while the others take interrupts
 *   IP:TRACK:DEVICE:RECORDS=:FOUND=:COMPARED=:LEFT=:GAP=:VERSION=
 *       a device writes into a page of each processor that has run, three times. Each has to be found: by the looks
 *       in turn, while the processors run something else in the watched process; at the next write of a processor;
 *       and at the end of the tracking. RECORDS is the sum for these pages. FOUND, COMPARED, LEFT and GAP are
 *       IpTrackSeen, GAP in units of 100 ns, and VERSION is that of the controller
 *   IP:TRACK:FULL:KEEP=:RECORDS=:COPIES=:FULL=:FIRST=
 *       TrFullRuns different pages, more than the store has room for: with each IpTrackKeep
 *   IP:TRACK:HOT:OVER=:RUNS=:SPENT=:TIME=
 *       a program on every processor that writes and runs as fast as it can, so each waits for the others.
 *       OVER is an IpTrackOver, RUNS a sum
 *   IP:TRACK:END:OVER=  the watch ends while tracking is on
 *
 * A failure is a line IP:TRACK:FAIL and a stop: "WRITE MISSED" (a content ran and was not caught);
 * "FRAME FLIP LIMIT" (tracking has ended because an instruction got nowhere); "TRACK OVER" (it has ended
 * for another reason); "TRACK RECORD" (one is not what it has to be); "TRACK RECORDS" (one too many:
 * another process was tracked, or a page twice); "TRACK COPY" (other bytes); "TRACK EXITS" (one that
 * tracking makes while it is off); "TRACK NOT OPENED"; "TRACK OPEN LONG" (ip_track_due() says how long at
 * most); "TRACK FULL" (the store does not keep or count what it should); "TRACK TOO BUSY";
 * "TRACK PROGRAM" (the wrong layer ran); "TRACK TRAP"; "TRACK STUCK"; "TRACK NOT STARTED"; "TRACK MEMORY";
 * "TRACK NO CONTROLLER" (this machine has none for DEVICE); "TRACK LEFT" (the end had no time for all pages);
 * "TRACK DEVICE" (it has not written what it should, or the page is not in state Run behind that); or a name of
 * ip_fixture_nvme.h, ip_watch(), ip_track_order() or ip_start_build().
 * @param send one message: the APIC ID and the low half of the ICR. */
void ip_fixture_track(const IpFixtureSmp *with, void (*send)(uint32_t id, uint32_t low));

/* ---- memory ---- */
typedef enum { TrWatched, TrUnwatched, TrProcesses } TrProcess;
/** Pages of one processor in one process. */
typedef enum {
    TrStub,
    TrPacked,                /**< layers 1 to 3 */
    TrTarget = TrPacked + 3, /**< layers 1 and 3 run here */
    TrOther,                 /**< layer 2 */
    TrAlias,                 /**< another address of TrTarget: its own frame is not used */
    TrPackedMore,            /**< the content TrMore */
    TrWriter,                /**< unpacks it through TrAlias */
    TrSelf,                  /**< tr_loop() that writes into itself */
    TrFill,                  /**< tr_fill() */
    TrIdle,                  /**< tr_loop() that does not */
    TrOften,                 /**< as TrSelf, until TrLater takes its place: no other part can run it behind that */
    TrLead,                  /**< tr_lead() */
    TrBrought,               /**< tr_brought(), into which the device writes. Behind TrLead */
    TrEach = 16
} TrPage;
/** What can be in a page. 1 to 3 are the layers. */
typedef enum {
    TrStubCode, TrLayer1, TrLayer2, TrLayer3,
    TrMore,      /**< a last layer that comes through TrAlias */
    TrForeign,   /**< and one that another processor writes from another process */
    TrWriterCode,
    TrHidden,    /**< a last layer in the page TrOften, written while that is open */
    TrLater,     /**< and one while it is closed */
    TrContents
} TrContent;
enum {
    TrTables = 4,                          /**< of a process: top, and one on each level below */
    TrPages = TrTables * TrProcesses,      /**< where the pages of the processors begin in the region */
    TrRegion = 512,
    TrSpare = TrRegion - 8,                /**< and where they end: TrSpares */
    TrEntry = 254,                         /**< of the top table. The fixture's map leaves it empty */
    TrRegisters = 253,                     /**< the same, and for the device's registers in the fixture's own process */
    TrBroughtRan = 0x100,                  /**< the mark of tr_brought(), which no content has */
    TrCounterAt = 0x800                    /**< of a page with tr_loop(): what it writes to */
};
#define TR_AT ((uint64_t)TrEntry << 39)    /**< the pages of processor 0 */
#define TR_FULL (TR_AT + 0x200000)         /**< one page of 2 MiB for tr_fill() */
/** Pages of the region behind those of the processors, for the device. */
typedef enum {
    TrQueues,                /**< two */
    TrPlain = TrQueues + 2,  /**< where its data go once as a whole, */
    TrHead,                  /**< and all but the last four bytes of them behind that */
    TrMaps,                  /**< three tables for its registers */
    TrSpares = TrMaps + 3
} TrSparePage;
_Static_assert(TrSpare + TrSpares <= TrRegion && TrBrought < TrEach, "the region has room for all");

/** The page of the region with a page of a processor. */
static inline unsigned tr_page(unsigned process, uint32_t cpu, unsigned page)
{
    if (page == TrAlias) page = TrTarget;
    return TrPages + (process * TrEach) + (unsigned)cpu * TrEach * TrProcesses + page;
}
static inline uint64_t tr_linear(uint32_t cpu, unsigned page) { return TR_AT + 0x1000 * ((uint64_t)cpu * TrEach + page); }
/** Have so many processors room in the region, and their addresses in one page table? */
static inline int tr_fits(uint32_t cpus) { return cpus && cpus <= 512 / TrEach && cpus <= (TrSpare - TrPages) / (TrEach * TrProcesses); }

/** Fill in the tables of a process.
 * @param at   the zeroed region, `phys` its address.
 * @param from the top table that is in use, with its entries for the memory one to one.
 * @param full the 2 MiB of TR_FULL. */
static inline void tr_tables(uint64_t *at, uint64_t phys, const uint64_t *from, unsigned process, uint32_t cpus, uint64_t full)
{
    volatile uint64_t *table = at + 512 * (uint64_t)TrTables * process; /* volatile: no memcpy call without a C runtime */
    const uint64_t self = phys + 0x1000 * (uint64_t)TrTables * process;
    for (unsigned i = 0; i < 512; ++i) table[i] = from[i];
    table[TrEntry] = (self + 0x1000) | 7;
    table[512] = (self + 0x2000) | 7;
    table[1024] = (self + 0x3000) | 7;
    table[1025] = full | 0x87; /* PS */
    for (uint32_t i = 0; i < cpus; ++i)
        for (unsigned p = 0; p < TrEach; ++p) table[1536 + i * TrEach + p] = (phys + 0x1000 * (uint64_t)tr_page(process, i, p)) | 7;
}

/* ---- the programs ---- */
/** Places in the block of a processor, which RBX has: dl_go(). */
typedef struct { uint32_t passes, mark, until, first, count, code, sum; } TrPlaces;

static inline volatile uint8_t *tr_put(volatile uint8_t *to, uint64_t value, unsigned bytes)
{
    for (unsigned i = 0; i < bytes; ++i) *to++ = (uint8_t)(value >> 8 * i);
    return to;
}
static inline uint8_t tr_key(unsigned what) { return (uint8_t)(0x3c ^ what * 0x1d); }

/** The 4 KiB of a content for one processor: code, and behind it bytes that no other one has.
 * A layer that is not the last: inc qword [rbx+passes]; lea rsi, [from]; lea rdi, [to]; mov ecx, 1000h;
 * again: lodsb; xor al, key; stosb; loop again; jmp there. The last one: inc qword [rbx+passes];
 * mov qword [rbx+mark], what; int DlEnd. */
static inline void tr_content(uint8_t *page, unsigned what, uint32_t cpu, const TrPlaces *in)
{
    static const struct { uint8_t here, from, to, there, next; } step[] = {
        [TrStubCode] = {TrStub, TrPacked, TrTarget, TrTarget, TrLayer1},
        [TrLayer1] = {TrTarget, TrPacked + 1, TrOther, TrOther, TrLayer2},
        [TrLayer2] = {TrOther, TrPacked + 2, TrTarget, TrTarget, TrLayer3},
        [TrWriterCode] = {TrWriter, TrPackedMore, TrAlias, TrTarget, TrMore}};
    volatile uint8_t *to = page;
    to = tr_put(to, 0x83ff48, 3);
    to = tr_put(to, in->passes, 4);
    if (what < sizeof step / sizeof step[0] && step[what].next) {
        const uint64_t here = 0x1000 * (uint64_t)step[what].here;
        to = tr_put(to, 0x358d48, 3);
        to = tr_put(to, 0x1000 * (uint64_t)step[what].from - (here + 14), 4);
        to = tr_put(to, 0x3d8d48, 3);
        to = tr_put(to, 0x1000 * (uint64_t)step[what].to - (here + 21), 4);
        to = tr_put(to, 0x1000b9, 5);
        to = tr_put(to, 0xfae2aa0034ac | (uint64_t)tr_key(step[what].next) << 16, 6);
        to = tr_put(to, 0xe9, 1);
        to = tr_put(to, 0x1000 * (uint64_t)step[what].there - (here + 37), 4);
    } else {
        to = tr_put(to, 0x83c748, 3);
        to = tr_put(to, in->mark, 4);
        to = tr_put(to, what, 4);
        to = tr_put(to, 0xcd | DlEnd << 8, 2);
    }
    for (uint32_t i = (uint32_t)(to - page); i < 0x1000; ++i) page[i] = (uint8_t)(i * 7 + (i >> 8) * 3 + what * 16 + cpu + 1); /* tr_fits(): cpu is below 16 */
}
/** The same as it waits to be unpacked. */
static inline void tr_pack(uint8_t *page, unsigned what, uint32_t cpu, const TrPlaces *in)
{
    tr_content(page, what, cpu, in);
    for (unsigned i = 0; i < 0x1000; ++i) page[i] ^= tr_key(what);
}

/** again: [inc dword [rip+TrCounterAt];] rdtsc; shl rdx, 32; or rax, rdx; cmp rax, [rbx+until]; jb again;
 * int DlEnd. No instruction of it exits.
 * @param writes 1: with the first one, which writes into the page that it is in. */
static inline void tr_loop(uint8_t *page, int writes, uint32_t until)
{
    volatile uint8_t *to = page;
    if (writes) {
        to = tr_put(to, 0x05ff, 2);
        to = tr_put(to, TrCounterAt - 6, 4);
    }
    to = tr_put(to, 0x20e2c148310f, 6);
    to = tr_put(to, 0x833b48d00948, 6);
    to = tr_put(to, until, 4);
    to = tr_put(to, 0x72 | (writes ? 0xe8 : 0xee) << 8, 2);
    (void)tr_put(to, 0xcd | DlEnd << 8, 2);
}

/** What tr_fill() writes into a page and calls: mov eax, n; ret. */
static inline uint64_t tr_return(uint64_t n) { return UINT64_C(0xc30000000000) | n << 8 | 0xb8; }
/** mov rdi, [rbx+first]; mov rcx, [rbx+count]; mov rdx, [rbx+code]; again: mov [rdi], rdx; call rdi;
 * add [rbx+sum], rax; add rdx, 100h; add rdi, 1000h; dec rcx; jnz again; int DlEnd. */
static inline void tr_fill(uint8_t *page, const TrPlaces *in)
{
    volatile uint8_t *to = page;
    to = tr_put(to, 0xbb8b48, 3); to = tr_put(to, in->first, 4);
    to = tr_put(to, 0x8b8b48, 3); to = tr_put(to, in->count, 4);
    to = tr_put(to, 0x938b48, 3); to = tr_put(to, in->code, 4);
    to = tr_put(to, 0xd7ff178948, 5);
    to = tr_put(to, 0x830148, 3); to = tr_put(to, in->sum, 4);
    to = tr_put(to, 0x100c28148, 7);
    to = tr_put(to, 0x1000c78148, 7);
    to = tr_put(to, 0xe175c9ff48, 5);
    (void)tr_put(to, 0xcd | DlEnd << 8, 2);
}

/** jmp last; and at the end of the page last: inc qword [rbx+passes]; and the first byte of mov eax, imm32, whose
 * operand is in the next page. */
static inline void tr_lead(uint8_t *page, const TrPlaces *in)
{
    (void)tr_put(page, 0xe9 | (uint64_t)(0xff8 - 5) << 8, 5);
    volatile uint8_t *to = tr_put(page + 0xff8, 0x83ff48, 3);
    to = tr_put(to, in->passes, 4);
    (void)tr_put(to, 0xb8, 1);
}
/** That operand; add [rbx+sum], rax; mov qword [rbx+mark], TrBroughtRan; int DlEnd. Behind it bytes that no other
 * processor has. */
static inline void tr_brought(uint8_t *page, uint32_t operand, uint32_t cpu, const TrPlaces *in)
{
    volatile uint8_t *to = tr_put(page, operand, 4);
    to = tr_put(to, 0x830148, 3); to = tr_put(to, in->sum, 4);
    to = tr_put(to, 0x83c748, 3); to = tr_put(to, in->mark, 4); to = tr_put(to, TrBroughtRan, 4);
    to = tr_put(to, 0xcd | DlEnd << 8, 2);
    for (uint32_t i = (uint32_t)(to - page); i < 0x1000; ++i) page[i] = (uint8_t)(i * 5 + (i >> 8) + cpu + 1);
}

/* ---- what has to be caught ---- */
typedef struct { uint8_t page, why, stored, content; } TrCaught;
/** From each processor, in this order. The parts follow each other in one tracking. */
static const TrCaught tr_caught[] = {
    {TrStub, IpTrackFirst, IpTrackKept, TrStubCode},
    {TrTarget, IpTrackFirst, IpTrackKept, TrLayer1},
    {TrOther, IpTrackFirst, IpTrackKept, TrLayer2},
    {TrTarget, IpTrackAgain, IpTrackKept, TrLayer3},
    {TrTarget, IpTrackAgain, IpTrackKnown, TrLayer1}, /* the second run */
    {TrOther, IpTrackAgain, IpTrackKnown, TrLayer2},
    {TrTarget, IpTrackAgain, IpTrackKnown, TrLayer3},
    {TrWriter, IpTrackFirst, IpTrackKept, TrWriterCode},
    {TrTarget, IpTrackAgain, IpTrackKept, TrMore},
    {TrTarget, IpTrackAgain, IpTrackKept, TrForeign}};
enum { TrLayersEnd = 7, TrAliasEnd = 9, TrOutsideEnd = 10 }; /**< how many of them behind each part */
_Static_assert(sizeof tr_caught / sizeof tr_caught[0] == TrOutsideEnd, "the parts have all of them");

/** Tracking has to be on still. @return NULL or the name of a stop. */
static inline const char *tr_on(uint64_t over)
{
    return over == IpTrackOn ? 0 : over == IpTrackOverFlips ? "FRAME FLIP LIMIT" : "TRACK OVER";
}
/** Compare the n-th record from a processor, but for its content.
 * @param frame   of a page in the watched process.
 * @param process its top table.
 * @param copies  the number of the copy of each content so far, 0 for none; a new one is noted. */
static inline const char *tr_record(const IpTrackRecord *r, const TrCaught *want, uint32_t cpu, uint64_t frame, uint64_t process,
                                    uint64_t copies[TrWriterCode + 1])
{
    const uint64_t at = tr_linear(cpu, want->page);
    if (r->frame != frame || r->linear != at || r->rip != at || r->process != process || r->why != want->why ||
        r->stored != want->stored || r->cpl != 3 || r->opens || r->cs_base || !(r->cs >> 9 & 1) || !(r->efer >> 10 & 1))
        return "TRACK RECORD";
    if (want->stored == IpTrackKept) copies[want->content] = r->copy;
    return r->copy && copies[want->content] == r->copy ? 0 : "TRACK RECORD";
}
/** @param got records from one processor, `want` as many as there should be. */
static inline const char *tr_count(uint64_t got, uint64_t want)
{
    return got < want ? "WRITE MISSED" : got > want ? "TRACK RECORDS" : 0;
}

/** The part DEVICE: from the page TrBrought of each processor, in this order. `content` is 1 with the operand that
 * the device has written, and 0 with the other one. */
static const TrCaught tr_devices[] = {
    {TrBrought, IpTrackFirst, IpTrackKept, 0},
    {TrBrought, IpTrackDevice, IpTrackKept, 1},  /* found in turn, */
    {TrBrought, IpTrackAgain, IpTrackKnown, 1},  /* and then it runs */
    {TrBrought, IpTrackAgain, IpTrackKnown, 0},
    {TrBrought, IpTrackDevice, IpTrackKnown, 1}, /* found at the write of a processor, which brings the other one. That
                                                  * is certain for the first one that goes back: for the others a look
                                                  * in turn can come before their write */
    {TrBrought, IpTrackAgain, IpTrackKnown, 0},
    {TrBrought, IpTrackDevice, IpTrackKnown, 1}}; /* found at the end */
enum {
    TrDevicesEnd = sizeof tr_devices / sizeof tr_devices[0],
    TrDevicesFound = 3 /**< of them by comparing, and nothing else in the whole tracking */
};
/** Compare one of them, but for its content. Nothing is known to have run what a device has written: no RIP and no
 * mode, but since when the page may have been another one.
 * @param copies the numbers of the copies of both contents so far, as for tr_record(). */
static inline const char *tr_device(const IpTrackRecord *r, const TrCaught *want, uint32_t cpu, uint64_t frame, uint64_t process,
                                    uint64_t copies[2])
{
    const int device = want->why == IpTrackDevice;
    if (r->frame != frame || r->linear != tr_linear(cpu, TrBrought) || r->process != process || r->why != want->why ||
        r->stored != want->stored || r->cpl != 3 || r->marks || r->opens || r->cs_base ||
        r->rip != (device ? 0 : tr_linear(cpu, TrLead) + 0xfff) ||
        (r->cs >> 9 & 1) == (unsigned)device || (r->efer >> 10 & 1) == (unsigned)device ||
        (device ? !r->since || r->since > r->tsc : r->since != 0))
        return "TRACK RECORD";
    if (want->stored == IpTrackKept) copies[want->content] = r->copy;
    return r->copy && copies[want->content] == r->copy ? 0 : "TRACK RECORD";
}

/** Exits of one processor while tracking is off: only those of the watch. */
static inline const char *tr_exits(int watch, uint64_t exits, uint64_t in, uint64_t out, uint64_t rounds)
{
    const uint64_t want = watch ? rounds : 0;
    return in == want && out == want && exits == in + out ? 0 : "TRACK EXITS";
}

/* ---- openings ---- */
enum {
    TrSelfMs = 700,   /**< each length of an opening comes at least once */
    TrManyOpens = 16,
    TrMoreRounds = 20, /**< of TrSelfMs each, at most, for more than TrManyOpens */
    TrShutMs = 3000,
    TrLateMs = 900,   /**< how late an opening may end behind what ip_track_due() says: a virtual processor
                       *   can stand still that long */
    TrRounds = 50,
    TrLookMs = 50,    /**< in the watched process, so that what a device wrote is found in turn, */
    TrLookRounds = 20 /**< and so often at most */
};
/** One page that writes into itself, in units of 100 ns.
 * @param alone 1: the code has IF = 0 and there is no other processor, so nobody can close the page before
 *              the loop ends. */
static inline const char *tr_opened(uint64_t opens, uint64_t changed, uint64_t longest, int kernel, int alone, uint64_t spin)
{
    const uint64_t unit = 10000;
    if (!opens) return "TRACK NOT OPENED";
    if (alone) return longest < spin - spin / 10 ? "TRACK NOT OPENED" : 0;
    if (!kernel && !changed) return "TRACK RECORD";
    return longest > (kernel ? 1100 + TrLateMs : 100 + TrLateMs) * unit ? "TRACK OPEN LONG" : 0;
}

/* ---- the store ---- */
enum { TrFullPages = 512, TrFullRuns = IpTrackCopies + 128 };
/** TrFullRuns pages with tr_return(1) and so on, behind the one with tr_fill(): copy k + 1 is the page
 * that returns k.
 * @param copy the first quadwords of the copies with the numbers of tr_full_ask(), all ones for none. */
static inline uint64_t tr_full_ask(IpTrackKeep keep, unsigned n)
{
    const uint64_t last = TrFullRuns + 1, gone = last - IpTrackCopies;
    return keep == IpTrackKeepFirst ? (n == 0 ? 2 : n == 1 ? IpTrackCopies : IpTrackCopies + 1) : (n == 0 ? gone + 1 : n == 1 ? last : gone);
}
static inline const char *tr_full(IpTrackKeep keep, uint64_t records, uint64_t copies, uint64_t full, uint64_t first,
                                  const uint64_t copy[3])
{
    const uint64_t all = TrFullRuns + 1, lost = all - IpTrackCopies;
    if (records != all) return tr_count(records, all);
    if (keep == IpTrackKeepFirst ? copies != IpTrackCopies || full != lost || first != IpTrackCopies + 1 : copies != all || full || first)
        return "TRACK FULL";
    for (unsigned n = 0; n < 2; ++n) if (copy[n] != tr_return(tr_full_ask(keep, n) - 1)) return "TRACK COPY";
    return copy[2] == ~UINT64_C(0) ? 0 : "TRACK FULL";
}

/* ---- as fast as it can ---- */
enum { TrHotPages = TrFullPages / (512 / TrEach), TrHotMs = 12000 }; /**< pages of each processor: tr_fits() */
/** Tracking has either ended or kept to the bound of ip_track_spent(): less than five seconds in the first
 * two windows of five together, and in TrHotMs there are at most two seconds of a third. For 12 s that is
 * half of the time and one second.
 * @param spent,time in units of 100 ns. */
static inline const char *tr_hot(uint64_t over, uint64_t spent, uint64_t time)
{
    if (over == IpTrackOverBusy) return 0;
    if (over != IpTrackOn) return tr_on(over);
    return spent > time / 2 + 10000000 ? "TRACK TOO BUSY" : 0;
}
#endif
