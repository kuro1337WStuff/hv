/* Host test of firmware/ip_tracking.h: the order of the lock, the gate, the copy and the flush at a fault of a
 * tracked page, whose faults are judged, who closes a page that is open, and the intercept of INTR behind a hit.
 * The map, both roots, the walk, the store and the listening are the real ones. The lock, the gate, the log, the
 * clock and the guest's memory are made here, and note what is asked of them. Offsets and bits are written here
 * from AMD APM vol. 2 (24593 Rev. 3.46), not taken from the headers: physical pp. 1241-1250 for the VMCB, 988 for
 * the attributes of CS, 1014 for TLB_CONTROL, 1038 for EXITINFO1, 1264 for the exit code, 517 for RF, 519-520 for
 * EFER, 511 for CR4.PAE, 692 for the types in the PAT, 618-619 for the entries of the guest's tables.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_tracking_test.c */
#include <intrin.h>
#include <malloc.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#define HV_INPLACE 1 /* the image `track`: hv_config.h makes HV_TRACKS of these */
#define HV_WIRE 1
#define HV_IP_TRACK 1
#include "../../firmware/hv_sha256.h"
#include "../../firmware/ip_debug.h"
#include "../../firmware/ip_gate.h"
#include "../../firmware/ip_listen.h"
#include "../../firmware/ip_mov_store.h"
#include "../../firmware/ip_pci_hide.h"
#include "../../firmware/ip_track_map.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: failed: %s\n", __LINE__, #x); return 1; } } while (0)
#define OK(x) do { if (x) return 1; } while (0)
static int is(const char *got, const char *want) { return got && !strcmp(got, want); }

/* ---- what ip_host.h, ip_processors.h and ip_breakpoint.h give it ---- */
typedef struct {
    uint8_t vmcb[0x1000];
    uint32_t index;
    IpBank bank;
    uint8_t sx;
    IpDebugCpu debug;
    IpViewCpu view;
    IpListen listen;
    IpTrackCpu track;
} IpCpu;
typedef struct {
    uint32_t cpus;
    uint64_t apic;
    struct { long closed; } board;
    struct { uint64_t hz; } clock;
    struct { uint32_t svm_edx; } admit;
    struct { uint64_t phys_limit; } cpu;
    IpDebugList sites;
    volatile long watch_lines;
    IpPciHide hide;
    IpMap map;
    IpView view;
    IpTrack *track;
    volatile long track_lines;
} IpHv;
static IpTrack store;
static IpHv board, *ip_hv = &board;
static IpCpu one, two;
static IpMapCpu kinds;

/* The guest's memory: its page tables, and code behind them. */
enum { Ram = 0x200000, Code = 4, RamPages = Code + IpTrackLooks + 16, Block = 0x40000000, BlockBytes = 0x1800000, Hz = 1000000 };
#define TOP ((uint64_t)Ram)
#define APIC UINT64_C(0xfee00000)
#define LINEAR UINT64_C(0x400000) /* of the first page of code */
static uint64_t ram[RamPages][512];
static uint64_t *block;

static uint64_t clock_now, slow, each; /* slow: ticks that each closing of the gate takes; each: of a word that is read */
#define __rdtsc() (clock_now)
static char steps[64];     /* t: lock taken, l: taken without a wait, c: gate closed, r: a page of code read, k: read while the guest runs,
                            * g: given back, G: with a flush for all, f: own flush */
static char told[0x8000];
static int held, wrong, leaves; /* wrong: out of order; leaves: an INIT comes in the wait */
static int taken;               /* another processor has the lock */
static void (*meanwhile)(void); /* what another processor does, once, before this one gets the lock */
static uint64_t unreadable;     /* a page that is no plain memory any more */

static void step(char what)
{
    const size_t n = strlen(steps);
    if (n + 1 < sizeof steps && !((what == 'r' || what == 'k') && n && steps[n - 1] == what)) steps[n] = what;
}
static void others(void)
{
    void (*const now)(void) = meanwhile;
    meanwhile = 0;
    if (now) now();
}
static int ip_map_take(IpCpu *c, int quit)
{
    if (quit && leaves) { c->sx = 1; return 0; }
    others();
    wrong += held;
    held = 1;
    step('t');
    return 1;
}
static int ip_smp_lock(void *b, uint32_t me)
{
    (void)b; (void)me;
    if (taken) return 0;
    others();
    wrong += held;
    held = 1;
    step('l');
    return 1;
}
static void ip_map_close(IpCpu *c) { (void)c; wrong += !held || board.board.closed; board.board.closed = 1; clock_now += slow; step('c'); }
static void ip_map_done(int changed) { wrong += !held; held = 0; board.board.closed = 0; step(changed ? 'G' : 'g'); }
static void ip_flush(IpCpu *c) { c->vmcb[0x05c] = 3; step('f'); }
static const char *ip_resume(IpCpu *c) { (void)c; wrong += held; return 0; }
static const IpMapCpu *ip_types(IpCpu *c) { (void)c; return &kinds; }
static int ip_gets_line(uint32_t n) { return n <= 32 || !(n & (n - 1)); }
static void ip_out(const char *text) { wrong += held; strcat_s(told, sizeof told, text); }
static void ip_field(const char *name, uint64_t value)
{
    char digits[17];
    ip_out(name);
    snprintf(digits, sizeof digits, "%llX", (unsigned long long)value);
    ip_out(digits);
}
static int ip_guest_word(IpCpu *c, uint64_t at, uint64_t *value)
{
    (void)c;
    if (at < Ram || at >= Ram + RamPages * 0x1000 || (at & ~UINT64_C(0xfff)) == unreadable) return 0;
    /* With the gate open another processor could still write there, unless the page is one that none may write. */
    const int open = board.cpus > 1 && !board.board.closed;
    const IpTrackFrame *p = open ? ip_track_find(&store, at & ~UINT64_C(0xfff), 0) : 0;
    wrong += !held || (open && (!p || p->state != IpTrackRun));
    if (at >= Ram + Code * 0x1000) step(open ? 'k' : 'r');
    clock_now += each;
    *value = ram[(at - Ram) >> 12][at >> 3 & 511];
    return 1;
}
static void ip_guest_done(IpCpu *c) { (void)c; }
static IpWalkStep ip_guest_walk(IpCpu *c, IpWalkStep next, IpWalk *w)
{
    uint64_t word;
    while (next == IpWalkOn)
        next = ip_guest_word(c, ip_walk_slot(w) & ~UINT64_C(7), &word) ? ip_walk_step(c->vmcb, w, word) : IpWalkNo;
    return next;
}
static const char *ip_breakpoint_enter(IpCpu *c) { (void)ip_debug_entry(c->vmcb, &c->debug); return 0; }
#include "../../firmware/ip_tracking.h"
static void ip_map_give(int changed) { ip_track_roots(&board.map, &board.view, board.track); ip_map_done(changed); }
static void ip_site_line(const IpCpu *c, const char *what, unsigned site, const IpDebugSite *was, const char *why)
{
    (void)c; (void)what; (void)site; (void)was; (void)why;
}
static const char *ip_done(IpCpu *c, uint64_t next) { return ip_exit_done(c->vmcb, next, 0); }
#include "../../firmware/ip_watch.h"

/* ---- a machine ---- */
static void put(IpCpu *c, unsigned at, uint64_t value) { memcpy(c->vmcb + at, &value, 8); }
static uint64_t frame_of(unsigned page) { return Ram + 0x1000 * (uint64_t)(Code + page); }
static void put_cpu(IpCpu *c, uint32_t index)
{
    memset(c, 0, sizeof *c);
    c->index = index;
    put(c, 0x410, UINT64_C(1) << 25);           /* CS.L */
    c->vmcb[0x4cb] = 3;                         /* CPL */
    put(c, 0x4d0, 0x1500);                      /* EFER: SVME, LMA, LME */
    put(c, 0x548, 0x20);                        /* CR4.PAE */
    put(c, 0x550, TOP);
    put(c, 0x558, 0x80010001);                  /* CR0: PG, WP, PE */
    put(c, 0x570, 0x202);                       /* IF */
    put(c, 0x668, UINT64_C(0x0007040600070406)); /* PAT */
}
/* The entry of a processor. @param in 1: the watched process runs there, in W. */
static const char *enter(IpCpu *c, int in)
{
    (void)ip_view_enter(c->vmcb, &board.map, &board.view, &c->view);
    ip_view_set(c->vmcb, &board.map, &board.view, &c->view, in);
    const char *why = ip_track_enter(c, 0);
    if (!why) why = ip_track_gate(board.track, &c->track, c->vmcb);
    c->vmcb[0x05c] = 0;
    memset(steps, 0, sizeof steps);
    return why;
}
static int fresh(uint32_t cpus)
{
    static const uint64_t top[2] = {TOP, 0};
    IpMapHidden hidden = {Block, BlockBytes, Block + BlockBytes};
    BOOLEAN flush = FALSE;
    uint32_t msr;
    memset(&board, 0, sizeof board);
    memset(&store, 0, sizeof store);
    memset(&kinds, 0, sizeof kinds);
    memset(steps, 0, sizeof steps);
    told[0] = 0;
    held = wrong = leaves = taken = 0;
    meanwhile = 0;
    clock_now = slow = each = 0;
    ip_map_cpu_init(&kinds, 0x2fd3fbff, 0x3028, 0, 0x0007040600070406ull);
    for (unsigned i = 0; (msr = ip_map_cpu_msr(&kinds, i)) != 0; ++i)
        ip_map_cpu_set(&kinds, msr, msr == 0xfe ? 0x508 : msr == 0x2ff ? 0xc06 : msr >= 0x250 && msr <= 0x26f ? 0x0606060606060606ull : 0);
    if (!block) block = _aligned_malloc(BlockBytes, 4096);
    CHECK(block);
    memset(block, 0, BlockBytes);
    StockNptPool pool = {.virt = block, .phys = Block, .pages = BlockBytes >> 12};
    CHECK(!ip_map_build(&board.map, &kinds, &hidden, 1, pool));
    board.cpus = cpus;
    board.apic = cpus > 1 ? APIC : 0;
    board.clock.hz = Hz;
    board.admit.svm_edx = 1 << 7; /* decode assists */
    board.cpu.phys_limit = UINT64_C(1) << 40;
    board.track = &store;
    memset(ram, 0, sizeof ram);
    ram[0][0] = (Ram + 0x1000) | 7;
    ram[1][0] = (Ram + 0x2000) | 7;
    ram[2][LINEAR >> 21] = (Ram + 0x3000) | 7;
    for (unsigned i = 0; i < RamPages - Code; ++i) {
        ram[3][i] = frame_of(i) | 7;
        for (unsigned k = 0; k < 512; ++k) ram[Code + i][k] = 1000 * i + k;
    }
    put_cpu(&one, 0);
    put_cpu(&two, 1);
    CHECK(!ip_view_begin(&board.map, &kinds, &board.view, top, &flush));
    ip_view_sync(&board.map, &board.view);
    CHECK(!enter(&one, 1) && !enter(&two, 1));
    return 0;
}
static int begin(IpTrackKeep keep)
{
    CHECK(!ip_track_order(&one, keep) && store.on);
    CHECK(!enter(&one, 1));
    two.vmcb[0x05c] = 3; /* its gate has seen the new epoch */
    CHECK(!enter(&two, 1));
    return 0;
}
/* A fault: a fetch has bit 4 and a write bit 1, with bits 0 and 2 for a page that is there and CPL 3 in the nested walk. */
enum { Fetch = 0x15, Write = 0x07 };
static int fault(IpCpu *c, uint64_t gpa, uint64_t rip, uint64_t info1)
{
    const char *why = "not touched";
    put(c, 0x070, 0x400);
    put(c, 0x078, info1 | UINT64_C(1) << 32);
    put(c, 0x080, gpa);
    put(c, 0x578, rip);
    memset(steps, 0, sizeof steps);
    const int ours = ip_track_exit(c, &why);
    return ours ? (why ? -1 : 1) : 0;
}
static unsigned state(uint64_t frame) { const IpTrackFrame *p = ip_track_find(&store, frame, 0); return p ? p->state : 99u; }
static int intr(const IpCpu *c) { return c->vmcb[0x00c] & 1; }

/* ---- an order ---- */
static int check_orders(void)
{
    OK(fresh(2));
    CHECK(is(ip_track_order(&one, 3), "TRACK KEEP") && !steps[0] && is(ip_track_order(&one, 0), "TRACK NONE"));
    memset(steps, 0, sizeof steps);
    CHECK(!ip_track_order(&one, IpTrackKeepFirst) && !strcmp(steps, "tcGf") && store.on);
    CHECK(is(ip_track_order(&two, IpTrackKeepLast), "TRACK TWICE") && store.keep == IpTrackKeepFirst);
    CHECK(!ip_track_order(&one, 0) && !store.on && store.over == IpTrackOverOrder);
    CHECK(is(told, "HV:IP:TRACK:ON:ID=1:CPU=0:N=1:RECORDS=0:COPIES=0:FULL=0:OPENED=0:DEVICE=0:FRAMES=0:PAGES=0\r\n"
                   "HV:IP:TRACK:OFF=ORDER:ID=1:CPU=0:N=2:RECORDS=0:COPIES=0:FULL=0:OPENED=0:DEVICE=0:FRAMES=0:PAGES=0\r\n"));
    /* an INIT in the wait: nothing has changed */
    leaves = 1;
    CHECK(!ip_track_order(&one, IpTrackKeepFirst) && one.sx && !store.on && store.number == 1);
    leaves = 0;
    BOOLEAN flush;
    CHECK(!ip_view_end(&board.map, &board.view, IpViewOverOrder, &flush));
    CHECK(is(ip_track_order(&two, IpTrackKeepFirst), "TRACK NO WATCH") && !wrong);
    return 0;
}

/* ---- a fault ---- */
static int check_faults(void)
{
    uint8_t hash[32];
    OK(fresh(2));
    CHECK(!fault(&one, frame_of(0), LINEAR, Fetch) && !steps[0]); /* tracking is off */
    OK(begin(IpTrackKeepFirst));
    clock_now = 77;
    put(&one, 0x050, 1000); /* TSC_OFFSET */
    /* The page is copied, and its rights change, with every other processor outside the guest. */
    CHECK(fault(&one, frame_of(0) + 0x123, LINEAR + 0x123, Fetch) == 1 && !strcmp(steps, "tcrGf") && !wrong);
    const IpTrackRecord *r = ip_track_next(&store, 1);
    hv_sha256((const uint8_t *)ram[Code], 0x1000, hash);
    CHECK(r && r->frame == frame_of(0) && r->linear == LINEAR + 0x123 && r->rip == LINEAR + 0x123 && r->process == TOP);
    CHECK(r->tsc == 1077 && r->cpl == 3 && !r->cpu && r->why == IpTrackFirst && r->efer == 0x500 && r->cs == 0x200);
    CHECK(!memcmp(r->hash, hash, 32) && !memcmp(ip_track_copy(&store, r->copy), ram[Code], 0x1000));
    CHECK(state(frame_of(0)) == IpTrackRun && is(enter(&two, 1), "TRACK STALE")); /* without the flush that G asks for */
    /* An instruction at the end of a page reaches into the next one: the address is that of the page. */
    CHECK(fault(&one, frame_of(1), LINEAR + 0xffe, Fetch) == 1 && ip_track_next(&store, 2)->linear == LINEAR + 0x1000);
    /* Nothing leads there: no address. */
    CHECK(fault(&one, frame_of(3), LINEAR, Fetch) == 1 && ip_track_next(&store, 3)->linear == 0);
    /* a write by another processor, behind a last look at what has run, and the next run */
    CHECK(!enter(&one, 1) && fault(&one, frame_of(0), 0x9000, Write) == 1 && !strcmp(steps, "tcrGf") && state(frame_of(0)) == IpTrackWritten);
    ram[Code][0] = 4711;
    CHECK(fault(&one, frame_of(0), LINEAR, Fetch) == 1 && store.seen.records == 4);
    r = ip_track_next(&store, 4);
    CHECK(r->why == IpTrackAgain && *(const uint64_t *)ip_track_copy(&store, r->copy) == 4711);
    /* code below CPL 3 is counted, and leaves nothing */
    one.vmcb[0x4cb] = 0;
    CHECK(fault(&one, frame_of(2), LINEAR + 0x2000, Fetch) == 1 && store.seen.records == 4 && store.seen.kernel == 1);
    CHECK(state(frame_of(2)) == IpTrackRun && !wrong);
    one.vmcb[0x4cb] = 3;
    /* What is not of the tracking: no right is missing; a page with rights of its own; a watched table; above the reach. */
    CHECK(!fault(&one, frame_of(4), LINEAR, Fetch & ~1u) && !fault(&one, APIC + 0x80, LINEAR, Write));
    CHECK(!fault(&one, TOP, LINEAR, Write) && !fault(&one, board.map.reach, LINEAR, Fetch) && !steps[0]);
    /* a watched table as code cannot be copied: it has its name for the analyst */
    CHECK(fault(&one, TOP, LINEAR, Fetch) == 1 && state(TOP) == IpTrackBlind && store.seen.blind == 1 && store.seen.records == 4);
    uint64_t at = 0;
    CHECK(ip_track_missed(&store, &at) && store.frame[at].frame == TOP);
    /* An INIT in the wait for the lock comes first. */
    leaves = 1;
    CHECK(fault(&one, frame_of(5), LINEAR, Fetch) == 1 && !steps[0] && state(frame_of(5)) == 99);
    leaves = 0;

    /* one processor has nobody to wait for */
    OK(fresh(1));
    OK(begin(IpTrackKeepFirst));
    CHECK(fault(&one, frame_of(0), LINEAR, Fetch) == 1 && !strcmp(steps, "trGf") && store.seen.records == 1 && !wrong);
    return 0;
}

/* A fault belongs to the tracking of the last entry. If that is over, the next one must not judge it. */
static int check_stale(void)
{
    OK(fresh(2));
    OK(begin(IpTrackKeepFirst));
    CHECK(two.track.was == 1);
    CHECK(!ip_track_order(&one, 0) && !ip_track_order(&one, IpTrackKeepFirst) && store.number == 2);
    CHECK(fault(&two, frame_of(0), LINEAR, Fetch) == 1 && !strcmp(steps, "tgf"));
    CHECK(!store.seen.records && !store.seen.frames && state(frame_of(0)) == 99);
    CHECK(!ip_track_order(&one, 0) && fault(&two, frame_of(0), LINEAR, Fetch) == 1 && !strcmp(steps, "tgf"));
    CHECK(!enter(&two, 1) && !two.track.was && !fault(&two, frame_of(0), LINEAR, Fetch) && !wrong);
    /* Another processor has given the right by then. No table changes, and this one flushes, or it faults for ever. */
    OK(fresh(2));
    OK(begin(IpTrackKeepFirst));
    CHECK(fault(&one, frame_of(0), LINEAR, Fetch) == 1 && fault(&two, frame_of(0), LINEAR, Fetch) == 1);
    CHECK(!strcmp(steps, "tgf") && store.seen.stale == 1 && store.seen.records == 1 && !wrong);
    return 0;
}

/* ---- openings ---- */
/* Processor 0 has an instruction that writes into its own page. */
static int open_page(unsigned cpl)
{
    one.vmcb[0x4cb] = (uint8_t)cpl;
    CHECK(fault(&one, frame_of(0), LINEAR, Fetch) == 1 && fault(&one, frame_of(0), LINEAR, Write) == 1);
    CHECK(state(frame_of(0)) == IpTrackOpen && store.opens == 1 && store.opening[0].cpl == cpl);
    two.vmcb[0x05c] = 3;
    return 0;
}
static int check_openings(void)
{
    OK(fresh(2));
    OK(begin(IpTrackKeepFirst));
    OK(open_page(3));
    CHECK(!enter(&one, 1) && intr(&one)); /* the opener exits at its interrupts, */
    CHECK(!enter(&two, 1) && intr(&two)); /* as does who can run the page, */
    CHECK(!enter(&two, 0) && !intr(&two)); /* and nobody else */
    /* The opener closes it once it is due and behind the instruction: a look, and the right to run is gone. */
    clock_now = store.opening[0].due;
    ip_track_look(&one);
    CHECK(!strcmp(steps, "lg") && store.opens == 1); /* no page to compare either */
    ram[Code][1] = 99;
    put(&one, 0x578, LINEAR + 6);
    memset(steps, 0, sizeof steps);
    ip_track_look(&one);
    CHECK(!strcmp(steps, "tcrGf") && !store.opens && state(frame_of(0)) == IpTrackWritten && store.seen.changed == 1);
    const IpTrackRecord *r = ip_track_next(&store, 2);
    CHECK(r && r->why == IpTrackClosed && ((const uint64_t *)ip_track_copy(&store, r->copy))[1] == 99);
    CHECK(!enter(&one, 1) && intr(&one)); /* it can run other pages, which a device can write */
    CHECK(!enter(&one, 0) && !intr(&one));

    /* The opener sleeps. The other one is made to exit, and closes the page a second behind its time. */
    OK(fresh(2));
    OK(begin(IpTrackKeepFirst));
    OK(open_page(3));
    CHECK(!enter(&two, 1) && intr(&two));
    clock_now = store.opening[0].last - 1;
    ip_track_look(&two);
    CHECK(store.opens == 1);
    ++clock_now;
    memset(steps, 0, sizeof steps);
    ip_track_look(&two);
    CHECK(!strcmp(steps, "tcrGf") && !store.opens && !wrong);

    /* Code below CPL 3 can keep interrupts away for ever: one that is not even in W does it. */
    OK(fresh(2));
    OK(begin(IpTrackKeepFirst));
    OK(open_page(0));
    CHECK(!enter(&two, 0) && intr(&two));
    clock_now = store.opening[0].last;
    ip_track_look(&two);
    CHECK(!strcmp(steps, "tcGf") && !store.opens && !store.seen.records && !wrong);

    /* The tracking ends while a page is open, by an order, by itself or with the watch: what came into the page
     * has its record. */
    static const uint32_t ends[] = {IpTrackOverOrder, IpTrackOverBusy, IpTrackOverWatch};
    (void)ip_exit_cr3; /* ip_watch_test.c */
    for (unsigned how = 0; how < 3; ++how) {
        const unsigned busy = ends[how] == IpTrackOverBusy;
        OK(fresh(2));
        OK(begin(IpTrackKeepFirst));
        OK(open_page(3));
        ram[Code][1] = 77;
        memset(steps, 0, sizeof steps);
        if (busy) {
            slow = 5 * Hz;
            CHECK(fault(&two, frame_of(1), LINEAR + 0x1000, Fetch) == 1);
        } else {
            CHECK(!(how ? ip_watch(&one, 0, IpViewOverOrder) : ip_track_order(&one, 0)));
            CHECK(!strcmp(steps, "tcrGf"));
        }
        CHECK(!store.on && store.over == ends[how] && !store.opens && !wrong);
        r = ip_track_next(&store, 2 + busy);
        CHECK(r && r->why == IpTrackClosed && r->frame == frame_of(0) && store.seen.changed == 1);
        CHECK(((const uint64_t *)ip_track_copy(&store, r->copy))[1] == 77);
    }
    return 0;
}

/* ---- what a device writes ---- */
/* The first page of code has run on processor 0, at tick 1000, and both processors are in W. */
static int has_run(unsigned cpl)
{
    OK(fresh(2));
    OK(begin(IpTrackKeepFirst));
    clock_now = 1000;
    put(&one, 0x050, 500); /* TSC_OFFSET */
    one.vmcb[0x4cb] = (uint8_t)cpl;
    CHECK(fault(&one, frame_of(0), LINEAR + 0x10, Fetch) == 1 && state(frame_of(0)) == IpTrackRun);
    two.vmcb[0x05c] = 3;
    CHECK(!enter(&one, 1) && !enter(&two, 1));
    return 0;
}
/* The last record is that of the device, whose content is 5555. */
static int by_device(uint64_t number, uint64_t since)
{
    const IpTrackRecord *r = ip_track_next(&store, number);
    CHECK(r && r->number == number && store.seen.records == number && r->why == IpTrackDevice && r->frame == frame_of(0));
    CHECK(r->process == TOP && r->since == since + 500 && r->tsc == clock_now + 500 && r->cpl == 3 && !r->rip);
    CHECK(((const uint64_t *)ip_track_copy(&store, r->copy))[3] == 5555 && store.seen.device == 1);
    uint64_t at = 0;
    const IpTrackFrame *p = ip_track_missed(&store, &at);
    CHECK(p && p->frame == frame_of(0) && p->device == 1 && !wrong);
    return 0;
}
static int check_devices(void)
{
    /* The same content: the guest goes on meanwhile, and nobody flushes. */
    OK(has_run(3));
    clock_now = 2000;
    ip_track_look(&one);
    CHECK(!strcmp(steps, "lkg") && !one.vmcb[0x05c] && store.seen.compared == 1 && !store.seen.hashed && store.seen.gap == 1000);
    CHECK(state(frame_of(0)) == IpTrackRun && !store.seen.device && store.seen.records == 1 && !wrong);
    /* Another one: every processor leaves the guest, and the page is copied and loses the right to run. */
    ram[Code][3] = 5555;
    clock_now = 3000;
    taken = 1; /* nobody waits for the lock */
    memset(steps, 0, sizeof steps);
    ip_track_look(&one);
    CHECK(!steps[0] && store.seen.compared == 1);
    taken = 0;
    CHECK(!enter(&two, 0));
    ip_track_look(&two); /* nor does one compare that cannot run the page */
    CHECK(!steps[0] && store.seen.compared == 1);
    ip_track_look(&one);
    CHECK(!strcmp(steps, "lkcrGf") && state(frame_of(0)) == IpTrackWritten);
    OK(by_device(2, 2000));
    CHECK(!ip_track_next(&store, 2)->marks);
    CHECK(ip_track_next(&store, 2)->linear == LINEAR + 0x10 && is(enter(&two, 1), "TRACK STALE"));
    /* When it runs, that is a run like any other. */
    CHECK(fault(&one, frame_of(0), LINEAR, Fetch) == 1 && store.seen.records == 3);
    CHECK(ip_track_next(&store, 3)->why == IpTrackAgain && ip_track_next(&store, 3)->stored == IpTrackKnown && !ip_track_next(&store, 3)->since);

    /* The last word of a page counts as each other one does. */
    OK(has_run(3));
    ram[Code][511] ^= 1;
    clock_now = 3000;
    ip_track_look(&one);
    CHECK(!strcmp(steps, "lkcrGf") && store.seen.device == 1 && store.seen.records == 2 && !wrong);
    /* A page that cannot be read any more is not one with the old content: it loses the right to run, and is counted for
     * itself. Nobody says that a device wrote it. */
    OK(has_run(3));
    unreadable = frame_of(0);
    clock_now = 3000;
    ip_track_look(&one);
    unreadable = 0;
    CHECK(!strcmp(steps, "lcGf") && state(frame_of(0)) == IpTrackWritten && store.seen.gone == 1 && !store.seen.device && !wrong);
    CHECK(store.seen.records == 1 && ip_track_find(&store, frame_of(0), 0)->lost == 1 && !ip_track_find(&store, frame_of(0), 0)->device);

    /* The address leads to another frame by now, or to none: the content need not be of this process. That is known
     * of a page that has run at CPL 0 only as well, though that run has no record. */
    for (unsigned how = 0; how < 4; ++how) {
        const unsigned gone = how & 1, below = how >> 1;
        OK(has_run(below ? 0 : 3));
        ram[3][0] = gone ? 0 : frame_of(1) | 7;
        ram[Code][3] = 5555;
        clock_now = 3000;
        ip_track_look(&one);
        OK(by_device(2 - below, 1000));
        const IpTrackRecord *r = ip_track_next(&store, 2 - below);
        CHECK(r->marks == (below ? IpTrackPassed | IpTrackKernel : IpTrackPassed) && r->linear == LINEAR + 0x10);
        CHECK(state(frame_of(0)) == IpTrackWritten);
    }
    /* It ran at CPL 3, was written, and ran at CPL 0 at another address. That one counts: it still leads there. */
    OK(has_run(3));
    CHECK(fault(&two, frame_of(0), 0x9000, Write) == 1);
    ram[Code][7] = 777;
    ram[3][0] = frame_of(1) | 7;
    ram[3][9] = frame_of(0) | 7;
    one.vmcb[0x4cb] = 0;
    CHECK(fault(&one, frame_of(0), LINEAR + 0x9010, Fetch) == 1 && !enter(&one, 1));
    ram[Code][3] = 5555;
    clock_now = 3000;
    ip_track_look(&one);
    OK(by_device(2, 1000));
    CHECK(ip_track_next(&store, 2)->marks == IpTrackKernel && ip_track_next(&store, 2)->linear == LINEAR + 0x9010);
    /* It leads elsewhere by the first top table only. By the second one of the same process it is still this frame. */
    OK(has_run(3));
    ram[3][0] = frame_of(1) | 7;
    ram[Code + 76][0] = frame_of(77) | 7;
    ram[Code + 77][0] = frame_of(78) | 7;
    ram[Code + 78][LINEAR >> 21] = frame_of(79) | 7;
    ram[Code + 79][0] = frame_of(0) | 7;
    board.view.top[1] = frame_of(76);
    ram[Code][3] = 5555;
    clock_now = 3000;
    ip_track_look(&one);
    OK(by_device(2, 1000));
    CHECK(!ip_track_next(&store, 2)->marks);
    /* The last look was that of a processor whose TSC is ahead: `since` is not behind `tsc`. */
    OK(has_run(3));
    ip_track_find(&store, frame_of(0), 0)->checked = 9000;
    ram[Code][3] = 5555;
    clock_now = 3000;
    ip_track_look(&one);
    CHECK(store.seen.records == 2 && ip_track_next(&store, 2)->tsc == 3500 && ip_track_next(&store, 2)->since == 3500);

    /* A processor writes to the page before anybody has compared it: the last look comes first. */
    OK(has_run(3));
    ram[Code][3] = 5555;
    clock_now = 4000;
    CHECK(fault(&two, frame_of(0), 0x9000, Write) == 1 && !strcmp(steps, "tcrGf") && state(frame_of(0)) == IpTrackWritten);
    put(&two, 0x050, 500);
    CHECK(store.seen.records == 2 && ip_track_next(&store, 2)->why == IpTrackDevice && ip_track_next(&store, 2)->since == 1000);
    CHECK(!store.seen.written && !store.seen.stale && !wrong);

    /* The tracking ends before. */
    OK(has_run(3));
    ram[Code][3] = 5555;
    clock_now = 5000;
    CHECK(!ip_track_order(&one, 0) && !strcmp(steps, "tcrGf"));
    OK(by_device(2, 1000));
    /* It ends with no time for that: the page is counted, and has its name. */
    OK(has_run(3));
    ram[Code][3] = 5555;
    store.ticks.end = 0;
    clock_now = 5000;
    CHECK(!ip_track_order(&one, 0) && store.seen.left == 1 && !store.seen.device && !store.seen.compared && !wrong);
    CHECK(store.seen.gap == 4000 && !store.seen.gap_hashed); /* so long nobody has looked at it */
    uint64_t at = 0;
    CHECK(ip_track_missed(&store, &at) == ip_track_find(&store, frame_of(0), 0));

    /* The page has run below CPL 3 only, so the store has no copy: its hash tells. */
    OK(has_run(0));
    clock_now = 2000;
    ip_track_look(&one);
    CHECK(!strcmp(steps, "lkg") && store.seen.hashed == 1 && store.seen.gap_hashed == 1000 && !store.seen.gap && !store.seen.records);
    ram[Code][3] = 5555;
    clock_now = 3000;
    memset(steps, 0, sizeof steps);
    ip_track_look(&one);
    CHECK(!strcmp(steps, "lkcrGf") && state(frame_of(0)) == IpTrackWritten);
    OK(by_device(1, 2000));
    CHECK(ip_track_next(&store, 1)->marks == IpTrackKernel);
    return 0;
}
/* What another processor does while this one waits for the lock. */
static void two_ends(void)
{
    slow = 5 * Hz;
    (void)fault(&two, frame_of(1), LINEAR + 0x1000, Fetch);
    slow = 0;
}
static void two_looks(void) { ip_track_look(&two); }
static int check_waits(void)
{
    /* It ends the tracking, as that has taken too much time. Nobody ends it once more: not the one that wants to
     * compare, nor the one that wants to close a page. */
    for (unsigned due = 0; due < 2; ++due) {
        OK(has_run(3));
        if (due) {
            CHECK(fault(&one, frame_of(0), LINEAR + 0x10, Write) == 1 && store.opens == 1 && !enter(&one, 1));
            two.vmcb[0x05c] = 3;
            CHECK(!enter(&two, 1));
            clock_now = store.opening[0].last;
        }
        told[0] = 0;
        meanwhile = two_ends;
        ip_track_look(&one);
        const char *line = strstr(told, "HV:IP:TRACK:OFF=BUSY:");
        CHECK(!meanwhile && !store.on && store.over == IpTrackOverBusy && line && !strstr(line + 1, "HV:IP:TRACK:OFF="));
        CHECK(!strcmp(steps, due ? "tcrGftg" : "tcrGflg") && !held && !wrong);
    }
    /* It has compared the pages: they are not compared again before all have rested. */
    OK(has_run(3));
    clock_now = 2000;
    each = 1;
    meanwhile = two_looks;
    ip_track_look(&one);
    CHECK(!meanwhile && !strcmp(steps, "lkglg") && store.seen.compared == 1 && !held && !wrong);
    return 0;
}
/* How much one exit compares, and when the next one does. */
static int check_limits(void)
{
    enum { Copied = IpTrackLooks + 6, Hashed = IpTrackHashes + 2, Words = (IpTrackLooks + IpTrackHashes) * 512 };
    OK(fresh(2));
    OK(begin(IpTrackKeepFirst));
    for (unsigned i = 0; i < Copied + Hashed; ++i) {
        one.vmcb[0x4cb] = i < Copied ? 3 : 0;
        CHECK(fault(&one, frame_of(i), LINEAR + 0x1000 * (uint64_t)i, Fetch) == 1 && state(frame_of(i)) == IpTrackRun);
    }
    CHECK(store.seen.records == Copied && store.seen.frames == Copied + Hashed && !enter(&one, 1));
    clock_now = 1000;
    each = 1;
    ip_track_look(&one);
    CHECK(store.seen.compared == IpTrackLooks + IpTrackHashes && store.seen.hashed == IpTrackHashes);
    CHECK(clock_now == 1000 + Words && store.seen.comparing == Words && !wrong);
    /* All rest for fifteen times as long. */
    clock_now += (IpTrackShare - 1) * (uint64_t)Words - 1;
    ip_track_look(&one);
    CHECK(store.seen.compared == IpTrackLooks + IpTrackHashes);
    ++clock_now;
    ip_track_look(&one);
    CHECK(store.seen.compared == 2 * (IpTrackLooks + IpTrackHashes) && store.seen.hashed == 2 * IpTrackHashes);
    /* The second one has gone on where the first one ended, so each page had its turn. */
    for (unsigned i = 0; i < Copied + Hashed; ++i) CHECK(ip_track_find(&store, frame_of(i), 0)->checked >= 1000);
    CHECK(!store.seen.device && !store.seen.gone && store.on && !wrong);

    /* One exit does not go through more than so many frames to find a page that can run. */
    OK(fresh(2));
    OK(begin(IpTrackKeepFirst));
    for (unsigned i = 0; i < IpTrackSearch; ++i) CHECK(ip_track_find(&store, 0x10000000 + 0x1000 * (uint64_t)i, 1));
    CHECK(fault(&one, frame_of(0), LINEAR, Fetch) == 1 && store.seen.frames == IpTrackSearch + 1 && !enter(&one, 1));
    clock_now = 1000;
    ip_track_look(&one);
    CHECK(!store.seen.compared);
    ip_track_look(&one);
    CHECK(store.seen.compared == 1 && !store.seen.hashed && !wrong);
    return 0;
}

/* An opening ends at the exit of a hit. The entry behind it still needs the intercept of INTR, or an interrupt gets
 * in with RF = 1. */
static int check_hit(void)
{
    static const IpListen before[] = {IpListenNo, IpListenIntr, IpListenReady};
    for (unsigned i = 0; i < 3; ++i) {
        OK(fresh(2));
        if (before[i] != IpListenNo) ip_listen_set(one.vmcb, &one.listen, before[i]);
        one.debug.held = 8;
        ip_debug_go_on(one.vmcb, &one.debug, 7);
        CHECK(!enter(&one, 1) && one.vmcb[0x572] == 1 && intr(&one) && one.listen == IpListenNo);
    }
    return 0;
}

/* ---- the ends that nobody has ordered ---- */
static int check_ends(void)
{
    OK(fresh(2));
    OK(begin(IpTrackKeepFirst));
    CHECK(fault(&one, frame_of(0), LINEAR, Fetch) == 1);
    store.pages = IpTrackTables;
    told[0] = 0;
    CHECK(fault(&one, UINT64_C(0x8000000000), LINEAR, Fetch) == 1 && !store.on && store.over == IpTrackOverTables);
    CHECK(!strncmp(told, "HV:IP:TRACK:OFF=TABLES:ID=1:", 28) && !strcmp(steps, "tcrGf") && !wrong); /* r: the first page once more */
    /* It has taken five seconds: over, at the end of the work that was one too many. */
    OK(fresh(2));
    OK(begin(IpTrackKeepFirst));
    slow = 5 * Hz;
    told[0] = 0;
    CHECK(fault(&one, frame_of(0), LINEAR, Fetch) == 1 && !store.on && store.over == IpTrackOverBusy && store.seen.records == 1);
    CHECK(!strncmp(told, "HV:IP:TRACK:OFF=BUSY:ID=1:", 26) && !wrong);
    return 0;
}

int main(void)
{
    if (check_orders() || check_faults() || check_stale() || check_openings() || check_devices() || check_waits() || check_limits() ||
        check_hit() || check_ends()) return 1;
    puts("ip_tracking: all checks passed");
    return 0;
}
