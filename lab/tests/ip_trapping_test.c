/* Host test of firmware/ip_trapping.h with the real ip_tracking.h around it: the way of a page from its first run to a
 * visit and out of it again, who has to leave the guest for what, the root at each entry, a page that costs too much,
 * and the orders with their refusals. The map, all roots, the walk and the rules are the real ones. The lock, the
 * gate, the log, the clock, the record of a hit and the guest's memory are made here, and note what is asked of them.
 * Offsets and bits are written here from AMD APM vol. 2 (24593 Rev. 3.46), not taken from the headers: physical
 * pp. 1241-1250 for the VMCB, 988 for the attributes of CS, 1014 for TLB_CONTROL, 1038 for EXITINFO1, 1264 for the
 * exit code, 517 for RF, 519-520 for EFER, 511 for CR4.PAE.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_trapping_test.c */
#include <intrin.h>
#include <malloc.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#define HV_INPLACE 1 /* the image `trap`: hv_config.h makes HV_TRAPS of these */
#define HV_WIRE 1
#define HV_IP_TRAP 1
#include "../../firmware/hv_config.h" /* first: ip_debug.h has more sites with HV_TRAPS */
#include "../../firmware/hv_sha256.h"
#include "../../firmware/ip_debug.h"
#include "../../firmware/ip_gate.h"
#include "../../firmware/ip_listen.h"
#include "../../firmware/ip_mov_store.h"
#include "../../firmware/ip_pci_hide.h"
#include "../../firmware/ip_trap_map.h"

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
    IpDebugRecord *hit;
    IpViewCpu view;
    IpListen listen;
    IpTrackCpu track;
    IpTrapCpu trap;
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
    volatile long track_lines, trap_lines;
} IpHv;
static IpTrack store;
static IpHv board, *ip_hv = &board;
static IpCpu cpu[2];
#define one cpu[0]
#define two cpu[1]
static IpMapCpu kinds;
static IpCpu *ip_cpu_at(const IpHv *hv, uint32_t index) { (void)hv; return &cpu[index]; }

enum { Ram = 0x200000, Code = 4, RamPages = 16, Block = 0x40000000, BlockBytes = 0x1800000, Hz = 1000000 };
#define TOP ((uint64_t)Ram)
#define APIC UINT64_C(0xfee00000)
#define LINEAR UINT64_C(0x400000) /* of the first page of code */
static uint64_t ram[RamPages][512];
static uint64_t *block;

static uint64_t clock_now;
#define __rdtsc() (clock_now)
static char steps[64]; /* t: lock taken, c: gate closed, g: given back, G: with a flush for all, f: own flush */
static char told[0x2000];
static int held, wrong, leaves; /* wrong: out of order; leaves: an INIT comes in the wait */
static int full;                /* the ring of the records */
static unsigned recorded;

static void step(char what)
{
    const size_t n = strlen(steps);
    if (n + 1 < sizeof steps) steps[n] = what;
}
static int ip_map_take(IpCpu *c, int quit)
{
    if (quit && leaves) { c->sx = 1; return 0; }
    wrong += held;
    held = 1;
    step('t');
    return 1;
}
static int ip_smp_lock(void *b, uint32_t me)
{
    (void)b; (void)me;
    wrong += held;
    held = 1;
    return 1;
}
static void ip_map_close(IpCpu *c) { (void)c; wrong += !held || board.board.closed; board.board.closed = 1; step('c'); }
static void ip_map_done(int changed) { wrong += !held; held = 0; board.board.closed = 0; step(changed ? 'G' : 'g'); }
static void ip_map_give(int changed);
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
    wrong += !held;
    if (at < Ram || at >= Ram + RamPages * 0x1000) return 0;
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
static uint64_t top_words[IpDebugWords]; /* the top of the guest's stack */
static unsigned ip_guest_stack(IpCpu *c, uint64_t word[IpDebugWords])
{
    (void)c;
    wrong += !held;
    memcpy(word, top_words, sizeof top_words);
    return IpDebugWords;
}
static unsigned last_site;
static void ip_hit_record(IpCpu *c, unsigned site, const uint64_t reg[IpDebugRegisters], int guest_first)
{
    static IpDebugRecord record;
    (void)reg; (void)guest_first;
    last_site = site;
    c->hit = full ? 0 : &record;
    recorded += !full;
}
static const char *ip_breakpoint_enter(IpCpu *c) { (void)ip_debug_entry(c->vmcb, &c->debug); return 0; }
#include "../../firmware/ip_trapping.h"
#include "../../firmware/ip_tracking.h"
static void ip_map_give(int changed)
{
    ip_track_roots(&board.map, &board.view, board.track);
    ++board.track->traps.epoch;
    ip_map_done(changed);
}
static void ip_site_line(const IpCpu *c, const char *what, unsigned site, const IpDebugSite *was, const char *why)
{
    (void)c; (void)what; (void)site; (void)was; (void)why;
}
static const char *ip_done(IpCpu *c, uint64_t next) { return ip_exit_done(c->vmcb, next, 0); }
#include "../../firmware/ip_watch.h"

/* ---- a machine ---- */
static void put(IpCpu *c, unsigned at, uint64_t value) { memcpy(c->vmcb + at, &value, 8); }
static uint64_t root_of(const IpCpu *c) { uint64_t v; memcpy(&v, c->vmcb + 0x0b0, 8); return v; }
static uint64_t frame_of(unsigned page) { return Ram + 0x1000 * (uint64_t)(Code + page); }
/** Does this frame run in W? */
static int runs(uint64_t gpa)
{
    uint64_t root = board.view.table[0];
    for (unsigned shift = 39;; shift -= 9) {
        const uint64_t e = block[(root - Block) / 8 + (gpa >> shift & 511)];
        if (!(e & 1) || e >> 63) return 0;
        if (shift == 12 || (shift != 39 && (e >> 7 & 1))) return 1;
        root = e & UINT64_C(0x000ffffffffff000);
    }
}
/** The entry of a processor, in the order of ip_enter(). @param in 1: the watched process runs there. */
static const char *enter(IpCpu *c, int in)
{
    if (ip_view_enter(c->vmcb, &board.map, &board.view, &c->view)) ip_flush(c);
    if (c->view.in != in) {
        ip_view_set(c->vmcb, &board.map, &board.view, &c->view, in);
        ip_flush(c);
    }
    ip_trap_enter(c);
    const char *why = ip_track_enter(c, 0);
    if (!why) why = ip_trap_gate(c->vmcb, &c->trap);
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
    memset(cpu, 0, sizeof cpu);
    memset(steps, 0, sizeof steps);
    told[0] = 0;
    held = wrong = leaves = full = 0;
    recorded = 0;
    clock_now = 0;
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
    for (unsigned i = 0; i < RamPages - Code; ++i) ram[3][i] = frame_of(i) | 7;
    for (uint32_t i = 0; i < 2; ++i) {
        IpCpu *c = &cpu[i];
        c->index = i;
        put(c, 0x410, UINT64_C(1) << 25);           /* CS.L */
        c->vmcb[0x4cb] = 3;                         /* CPL */
        put(c, 0x4d0, 0x1500);                      /* EFER: SVME, LMA, LME */
        put(c, 0x548, 0x20);                        /* CR4.PAE */
        put(c, 0x550, TOP);
        put(c, 0x558, 0x80010001);                  /* CR0: PG, WP, PE */
        put(c, 0x570, 0x202);                       /* IF */
        put(c, 0x668, UINT64_C(0x0007040600070406)); /* PAT */
    }
    CHECK(!ip_view_begin(&board.map, &kinds, &board.view, top, &flush));
    ip_view_sync(&board.map, &board.view);
    CHECK(!enter(&one, 1) && !enter(&two, 1));
    return 0;
}
static int begin(void)
{
    CHECK(!ip_track_order(&one, IpTrackKeepFirst) && store.on);
    two.vmcb[0x05c] = 3; /* its gate has seen the new epoch */
    CHECK(!enter(&one, 1) && !enter(&two, 1));
    told[0] = 0;
    return 0;
}
/** A fetch at CPL 3 that the nested tables do not allow: P, US and ID, at the final address. */
static int fetch(IpCpu *c, uint64_t frame, uint64_t rip)
{
    const char *why = "not touched";
    put(c, 0x070, 0x400);
    put(c, 0x078, UINT64_C(0x100000015));
    put(c, 0x080, frame);
    put(c, 0x578, rip);
    memset(steps, 0, sizeof steps);
    return ip_track_exit(c, &why) && !why;
}
static uint64_t answer[2];
static const char *order(IpTrapOrder what, uint64_t first, uint64_t most)
{
    memset(steps, 0, sizeof steps);
    told[0] = 0;
    return ip_trap_order(&one, what, first, 3, most, answer);
}
/** The first page has a site, has run on processor 0, and that one is in it. */
static int visiting(void)
{
    OK(fresh(2));
    OK(begin());
    CHECK(!order(IpTrapArm, LINEAR + 0x10, 1));
    two.vmcb[0x05c] = 3;
    CHECK(!enter(&one, 1) && !enter(&two, 1));
    CHECK(fetch(&one, frame_of(0), LINEAR));
    two.vmcb[0x05c] = 3;
    CHECK(!enter(&one, 1) && !enter(&two, 1) && !one.trap.code[0]);
    CHECK(fetch(&one, frame_of(0), LINEAR) && !enter(&one, 1) && one.trap.code[0] == frame_of(0));
    return 0;
}

static int check_visit(void)
{
    OK(fresh(2));
    OK(begin());
    /* Nothing has run there: no right changes, and each processor gets its tables. */
    CHECK(!order(IpTrapArm, LINEAR + 0x10, 1) && !strcmp(steps, "tcg") && answer[0] == 0x40 && answer[1] == 1);
    CHECK(is(told, "HV:IP:TRAP:ARM=40:ID=1:CPU=0:N=1:AT=400010:FRAME=0:WHY=ORDER\r\n"));
    CHECK(one.trap.table[0] && two.trap.table[0] && one.trap.table[0] != two.trap.table[0]);
    CHECK(!enter(&one, 1) && !enter(&two, 1) && root_of(&one) == board.view.table[0]);
    /* The first run is the tracking's, with its record, and gives the page its frame. */
    CHECK(fetch(&one, frame_of(0), LINEAR) && store.seen.records == 1 && store.traps.page[0].frame == frame_of(0));
    CHECK(strchr(steps, 'c') && strchr(steps, 'G'));
    two.vmcb[0x05c] = 3;
    CHECK(!enter(&one, 1) && !enter(&two, 1) && root_of(&one) == board.view.table[0]);
    /* The next one is the visit: nobody else leaves the guest, and nobody else flushes. */
    CHECK(fetch(&one, frame_of(0), LINEAR) && !strcmp(steps, "tgf") && one.trap.visits[0] == 1 && store.seen.records == 1);
    CHECK(!enter(&one, 1) && root_of(&one) == one.trap.table[0]);
    CHECK(!enter(&two, 1) && root_of(&two) == board.view.table[0] && !two.trap.code[0]);
    CHECK(!enter(&one, 1) && root_of(&one) == one.trap.table[0]); /* the same A again, without a flush */
    /* A page without a site that has not run: first the tracking's record, then the way out. */
    CHECK(fetch(&one, frame_of(1), LINEAR + 0x1000) && store.seen.records == 2 && one.trap.code[0] == frame_of(0));
    two.vmcb[0x05c] = 3;
    CHECK(!enter(&one, 1) && !enter(&two, 1) && root_of(&one) == one.trap.table[0]);
    CHECK(fetch(&one, frame_of(1), LINEAR + 0x1000) && !strcmp(steps, "tgf") && !one.trap.code[0]);
    CHECK(!enter(&one, 1) && root_of(&one) == board.view.table[0]);
    /* An instruction from that page into the one with the site: both run. */
    ram[3][2] = frame_of(0) | 7;
    CHECK(fetch(&one, frame_of(0), LINEAR + 0x1ffe) && one.trap.code[0] == frame_of(0) && one.trap.code[1] == frame_of(1));
    CHECK(!enter(&one, 1) && root_of(&one) == one.trap.table[0] && !wrong);
    /* The process goes: O, and no site of the page. */
    CHECK(!enter(&one, 0) && root_of(&one) == board.map.root && !one.trap.code[0] && !wrong);

    /* The kernel of the watched process reads another top table: the sites were for the first one. */
    OK(visiting());
    put(&one, 0x550, 0x7000);
    memset(steps, 0, sizeof steps);
    ip_trap_enter(&one);
    CHECK(!strcmp(steps, "f") && root_of(&one) == board.view.table[0]); /* another root under the same ASID */
    CHECK(!enter(&one, 1) && !one.trap.code[0] && root_of(&one) == board.view.table[0] && !wrong);
    return 0;
}

/** The instruction reaches from page 1 into the page with the site, and by now the address of page 1 leads to a frame
 * that has never run: the processor has used an older translation. */
static int check_older(void)
{
    enum { Far = 0x600000 }; /* W has no table of 4 KiB there */
    OK(visiting());
    const uint64_t to[] = {frame_of(1), Far, board.map.reach};
    ram[3][2] = frame_of(0) | 7;
    for (unsigned n = 0; n < sizeof to / sizeof to[0]; ++n) {
        ram[3][1] = to[n] | 7;
        ip_trap_leave(&one.trap);
        CHECK(!enter(&one, 1) && root_of(&one) == board.view.table[0]);
        CHECK(fetch(&one, frame_of(0), LINEAR + 0x1ffe) && one.trap.code[0] == frame_of(0) && !one.trap.code[1]);
        CHECK(!enter(&one, 1) && root_of(&one) == one.trap.table[0] && store.seen.records == 1 && !wrong);
    }
    /* The program gets on: the first run of page 1, the way out, and then both. */
    ram[3][1] = frame_of(1) | 7;
    CHECK(fetch(&one, frame_of(1), LINEAR + 0x1ffe) && store.seen.records == 2);
    two.vmcb[0x05c] = 3;
    CHECK(!enter(&one, 1) && !enter(&two, 1));
    CHECK(fetch(&one, frame_of(1), LINEAR + 0x1ffe) && !one.trap.code[0] && !enter(&one, 1));
    CHECK(fetch(&one, frame_of(0), LINEAR + 0x1ffe) && one.trap.code[0] == frame_of(0) && one.trap.code[1] == frame_of(1));
    CHECK(!enter(&one, 1) && !wrong);
    return 0;
}

static int check_moved(void)
{
    OK(visiting());
    /* The address leads elsewhere, so nobody knows by which one this frame runs. It is asked twice, and then runs. */
    CHECK(fetch(&one, frame_of(3), LINEAR) && store.traps.page[0].frame == frame_of(0) && !runs(frame_of(3)));
    two.vmcb[0x05c] = 3;
    CHECK(!enter(&one, 1) && !enter(&two, 1));
    CHECK(fetch(&one, frame_of(3), LINEAR) && !strcmp(steps, "tgf") && !runs(frame_of(3)) && !enter(&one, 1));
    CHECK(fetch(&one, frame_of(3), LINEAR) && !strcmp(steps, "tcgf") && runs(frame_of(3)) && !enter(&one, 1));
    /* Another frame behind the address: it is the trap's, and the one before has to say its address. */
    ram[3][0] = frame_of(4) | 7;
    CHECK(fetch(&one, frame_of(4), LINEAR) && store.traps.page[0].frame == frame_of(4) && strchr(steps, 'G'));
    CHECK(!ip_trap_has(&store.traps, frame_of(0)) && ip_trap_has(&store.traps, frame_of(4)) && !wrong);
    CHECK(!runs(frame_of(0)) && !runs(frame_of(4)));
    two.vmcb[0x05c] = 3;
    CHECK(!enter(&one, 1) && !enter(&two, 1));
    CHECK(fetch(&one, frame_of(4), LINEAR) && one.trap.code[0] == frame_of(4) && one.trap.visits[0] == 2 && !enter(&one, 1));
    /* The first one again, with what it had: no fault of the tracking, and a visit all the same. */
    const uint64_t records = store.seen.records;
    ram[3][0] = frame_of(0) | 7;
    CHECK(fetch(&one, frame_of(0), LINEAR) && !strcmp(steps, "tcgf") && store.traps.page[0].frame == frame_of(0));
    CHECK(!runs(frame_of(0)) && !runs(frame_of(4)) && !enter(&one, 1));
    CHECK(fetch(&one, frame_of(0), LINEAR) && one.trap.code[0] == frame_of(0) && one.trap.visits[0] == 3 && !enter(&one, 1));
    CHECK(root_of(&one) == one.trap.table[0] && store.seen.records == records);
    /* The other one runs by an address without a site from now on: it is asked once, and the trap keeps its frame. */
    ram[3][5] = frame_of(4) | 7;
    CHECK(fetch(&one, frame_of(4), LINEAR + 0x5000) && runs(frame_of(4)) && store.traps.page[0].frame == frame_of(0));
    CHECK(!enter(&one, 1) && fetch(&one, frame_of(4), LINEAR + 0x5000) && !one.trap.code[0] && !enter(&one, 1));
    CHECK(root_of(&one) == board.view.table[0] && !wrong);
    return 0;
}

/** The page has run, and is absent when its site is armed, or set again. */
static int check_absent(void)
{
    OK(fresh(2));
    OK(begin());
    CHECK(fetch(&one, frame_of(0), LINEAR) && runs(frame_of(0)));
    for (unsigned again = 0; again < 2; ++again) {
        two.vmcb[0x05c] = 3;
        CHECK(!enter(&one, 1) && !enter(&two, 1) && runs(frame_of(0)));
        ram[3][0] = 0;
        CHECK(!order(again ? IpTrapAgain : IpTrapArm, again ? 0x40 : LINEAR + 0x10, 1) && !strcmp(steps, "tcGf"));
        CHECK(!store.traps.page[0].frame && !runs(frame_of(0)));
        two.vmcb[0x05c] = 3;
        CHECK(!enter(&one, 1) && !enter(&two, 1));
        ram[3][0] = frame_of(0) | 7;
        CHECK(fetch(&one, frame_of(0), LINEAR) && !strcmp(steps, "tcgf") && store.traps.page[0].frame == frame_of(0));
        CHECK(!enter(&one, 1) && fetch(&one, frame_of(0), LINEAR) && one.trap.code[0] == frame_of(0));
        CHECK(one.trap.visits[0] == 1 + again && !enter(&one, 1) && root_of(&one) == one.trap.table[0]);
        ip_trap_hot(&one, "TRAP HOT");
        CHECK(store.traps.page[0].hot && runs(frame_of(0)));
    }
    CHECK(store.seen.records == 1 && !wrong);
    return 0;
}

/** The page of a site is absent, and what has run there has another address by now, or never had one that is known. */
static int check_address(void)
{
    enum { Foreign = Ram + 0xf000 }; /* the top table of another process, with the same pages */
    OK(fresh(2));
    OK(begin());
    CHECK(fetch(&one, frame_of(4), LINEAR + 0x4000) && runs(frame_of(4)));
    ram[3][6] = 0;
    CHECK(fetch(&one, frame_of(6), LINEAR + 0x6000) && runs(frame_of(6))); /* it leads nowhere already */
    ram[3][4] = 0;
    CHECK(!order(IpTrapArm, LINEAR + 0x4010, 1) && !runs(frame_of(4)) && !runs(frame_of(6)));
    two.vmcb[0x05c] = 3;
    CHECK(!enter(&one, 1) && !enter(&two, 1));
    /* Another process says an address. It is none of the watched one, so the frame is asked for this page again. */
    ram[15][0] = ram[0][0];
    ram[3][5] = frame_of(4) | 7;
    put(&one, 0x550, Foreign);
    CHECK(fetch(&one, frame_of(4), LINEAR + 0x5000) && runs(frame_of(4)));
    put(&one, 0x550, TOP);
    CHECK(!enter(&one, 1) && !order(IpTrapArm, LINEAR + 0x4020, 1) && !runs(frame_of(4)));
    two.vmcb[0x05c] = 3;
    CHECK(!enter(&one, 1) && !enter(&two, 1));
    /* The watched one runs it there. A site at that address finds it, though the page is absent again. */
    CHECK(fetch(&one, frame_of(4), LINEAR + 0x5000) && runs(frame_of(4)) && !enter(&one, 1));
    ram[3][5] = 0;
    CHECK(!order(IpTrapArm, LINEAR + 0x5010, 1) && answer[0] == 0x44 && !runs(frame_of(4)));
    two.vmcb[0x05c] = 3;
    CHECK(!enter(&one, 1) && !enter(&two, 1));
    ram[3][5] = frame_of(4) | 7;
    CHECK(fetch(&one, frame_of(4), LINEAR + 0x5000) && store.traps.page[1].frame == frame_of(4) && !enter(&one, 1));
    CHECK(fetch(&one, frame_of(4), LINEAR + 0x5000) && one.trap.visits[1] == 1 && !enter(&one, 1) && !wrong);
    return 0;
}

/** A frame has run by another address, and is found at that of a site when it is armed. The page is absent at the next
 * order for it: the pages are set again, or the site is armed anew. */
static int check_twice(void)
{
    for (unsigned anew = 0; anew < 2; ++anew) {
        OK(fresh(2));
        OK(begin());
        ram[3][7] = frame_of(4) | 7;
        CHECK(fetch(&one, frame_of(4), LINEAR + 0x7000) && runs(frame_of(4)));
        CHECK(!order(IpTrapArm, LINEAR + 0x4010, 1) && store.traps.page[0].frame == frame_of(4) && !runs(frame_of(4)));
        two.vmcb[0x05c] = 3;
        CHECK(!enter(&one, 1) && !enter(&two, 1));
        CHECK(fetch(&one, frame_of(4), LINEAR + 0x4000) && one.trap.visits[0] == 1 && !enter(&one, 1));
        if (anew) CHECK(!order(IpTrapDisarm, 0x40, 0));
        else ip_trap_hot(&one, "TRAP HOT");
        two.vmcb[0x05c] = 3;
        CHECK(!enter(&one, 1) && !enter(&two, 1) && runs(frame_of(4)));
        ram[3][4] = 0;
        CHECK(!order(anew ? IpTrapArm : IpTrapAgain, anew ? LINEAR + 0x4010 : 0x40, 1) && !runs(frame_of(4)));
        two.vmcb[0x05c] = 3;
        CHECK(!enter(&one, 1) && !enter(&two, 1));
        ram[3][4] = frame_of(4) | 7;
        CHECK(fetch(&one, frame_of(4), LINEAR + 0x4000) && store.traps.page[0].frame == frame_of(4) && !enter(&one, 1));
        CHECK(fetch(&one, frame_of(4), LINEAR + 0x4000) && one.trap.code[0] == frame_of(4) && !enter(&one, 1) && !wrong);
    }
    return 0;
}

/** A fetch whose address is not found is made again and goes elsewhere. The next one that is not found is a first one. */
static int check_asked(void)
{
    OK(visiting());
    CHECK(fetch(&one, frame_of(3), LINEAR) && !runs(frame_of(3)));
    two.vmcb[0x05c] = 3;
    CHECK(!enter(&one, 1) && !enter(&two, 1));
    CHECK(fetch(&one, frame_of(3), LINEAR) && !runs(frame_of(3)) && !enter(&one, 1));
    CHECK(fetch(&one, frame_of(0), LINEAR) && !enter(&one, 1));
    CHECK(fetch(&one, frame_of(3), LINEAR) && !runs(frame_of(3)) && !enter(&one, 1));
    CHECK(fetch(&one, frame_of(3), LINEAR + 0x10) && !runs(frame_of(3)) && !enter(&one, 1));
    CHECK(fetch(&one, frame_of(3), LINEAR + 0x10) && runs(frame_of(3)) && !enter(&one, 1) && !wrong);
    return 0;
}

/** In A the program goes on in frame 0, which has no place in the list of the tracking. */
static int check_zero(void)
{
    OK(visiting());
    told[0] = 0;
    CHECK(fetch(&one, 0, LINEAR + 0x10) && !strcmp(steps, "tgftcGf") && !one.trap.code[0] && store.traps.page[0].hot);
    CHECK(is(told, "HV:IP:TRAP:PAUSED=40:ID=1:CPU=0:N=2:AT=400000:FRAME=204000:WHY=TRAP FRAME 0\r\n"));
    two.vmcb[0x05c] = 3;
    CHECK(!enter(&one, 1) && !enter(&two, 1) && root_of(&one) == board.view.table[0] && !store.seen.blind);
    /* From W it is the tracking's, as without a trap, and runs. */
    CHECK(fetch(&one, 0, LINEAR + 0x10) && store.seen.blind == 1 && runs(0) && !wrong);
    return 0;
}

/** A window ends, and all of it went into the traps of the first page. */
static void all_of_it(void)
{
    clock_now = IpTrapWindow * Hz;
    store.traps.page[0].sum = store.traps.page[0].cost = IpTrapWindow * Hz;
}
static int check_hot(void)
{
    OK(visiting());
    ip_trap_leave(&one.trap);
    CHECK(!enter(&one, 1));
    all_of_it();
    told[0] = 0;
    CHECK(fetch(&one, frame_of(0), LINEAR) && !strcmp(steps, "tgftcGf") && !one.trap.code[0] && !one.trap.hot);
    CHECK(is(told, "HV:IP:TRAP:PAUSED=40:ID=1:CPU=0:N=2:AT=400000:FRAME=204000:WHY=TRAP HOT\r\n"));
    CHECK(store.traps.page[0].hot && !store.traps.page[0].frame && !wrong);
    two.vmcb[0x05c] = 3;
    CHECK(!enter(&one, 1) && !enter(&two, 1) && root_of(&one) == board.view.table[0]);
    /* Set again, it is found at once, as it has run, and what it took before does not count. */
    store.traps.page[0].took = store.traps.page[0].sum = store.traps.page[0].cost = 1;
    CHECK(!order(IpTrapAgain, 0x40, 0) && !strcmp(steps, "tcGf") && store.traps.page[0].frame == frame_of(0));
    CHECK(is(order(IpTrapAgain, 0x40, 0), "TRAP NOT PAUSED"));
    CHECK(!store.traps.page[0].took && !store.traps.page[0].sum && !store.traps.page[0].cost);
    /* Behind a hit too, and at once if nothing runs between two of them. */
    for (int same = 0; same < 2; ++same) {
        OK(visiting());
        told[0] = 0;
        if (!same) {
            ip_trap_behind(&one, 0);
            CHECK(!told[0] && !store.traps.page[0].hot && one.trap.code[0] == frame_of(0));
            all_of_it();
        }
        ip_trap_behind(&one, same);
        CHECK(strstr(told, ":PAUSED=40:") && strstr(told, same ? ":WHY=BREAKPOINT REPEATED\r\n" : ":WHY=TRAP HOT\r\n"));
        CHECK(store.traps.page[0].hot && !one.trap.code[0] && !one.trap.hot && !wrong);
    }
    /* A visit and the hit of its first instruction say what a way in costs. A visit with RF = 1 does not: its instruction
     * runs, and the next hit there comes behind the program. */
    for (unsigned rf = 0; rf < 2; ++rf) {
        OK(visiting());
        ip_trap_leave(&one.trap);
        put(&one, 0x570, rf ? 0x10202 : 0x202);
        CHECK(!enter(&one, 1) && fetch(&one, frame_of(0), LINEAR + 0x10) && !enter(&one, 1));
        clock_now += 100;
        ip_trap_behind(&one, 0);
        CHECK(store.traps.way == (rf ? 0u : 100u) && one.trap.was_hit);
        clock_now += 10;
        ip_trap_behind(&one, 0);
        CHECK(store.traps.least[1] == 10 && store.traps.way == (rf ? 0u : 100u) && !wrong);
    }
    OK(visiting());
    /* An INIT comes first: nothing changes. */
    leaves = 1;
    ip_trap_hot(&one, "TRAP HOT");
    CHECK(!store.traps.page[0].hot && !wrong);
    /* The line names a site that is armed. */
    OK(visiting());
    CHECK(!order(IpTrapArm, LINEAR + 0x20, 1) && answer[0] == 0x41);
    const unsigned long long id = answer[1];
    char line[64];
    CHECK(!order(IpTrapDisarm, 0x40, 0) && one.trap.code[0] == frame_of(0));
    told[0] = 0;
    ip_trap_hot(&one, "TRAP HOT");
    snprintf(line, sizeof line, "HV:IP:TRAP:PAUSED=41:ID=%llX:", id);
    CHECK(!strncmp(told, line, strlen(line)) && !order(IpTrapAgain, 0x41, 0) && !wrong);
    /* An instruction lies in two pages with sites: both are paused, and each has its line. */
    OK(visiting());
    CHECK(!order(IpTrapArm, LINEAR + 0x1010, 1) && answer[0] == 0x44);
    CHECK(fetch(&one, frame_of(1), LINEAR + 0x1000)); /* its first run */
    two.vmcb[0x05c] = 3;
    CHECK(!enter(&one, 1) && !enter(&two, 1));
    CHECK(fetch(&one, frame_of(1), LINEAR + 0xffe) && one.trap.code[0] == frame_of(1) && one.trap.code[1] == frame_of(0));
    told[0] = 0;
    ip_trap_hot(&one, "TRAP HOT");
    CHECK(strstr(told, ":PAUSED=40:") && strstr(told, ":PAUSED=44:") && store.traps.page[0].hot && store.traps.page[1].hot && !wrong);
    /* The page whose traps cost the most is paused, also from another one and behind a hit there: the processor stays where it is. */
    for (int hit = 0; hit < 2; ++hit) {
        OK(visiting());
        CHECK(!order(IpTrapArm, LINEAR + 0x1010, 1) && answer[0] == 0x44);
        CHECK(fetch(&one, frame_of(1), LINEAR + 0x1000)); /* its first run */
        two.vmcb[0x05c] = 3;
        CHECK(!enter(&one, 1) && !enter(&two, 1));
        CHECK(!hit || (fetch(&one, frame_of(1), LINEAR + 0x1000) && !enter(&one, 1))); /* a hit is inside the page */
        all_of_it();
        told[0] = 0;
        if (hit) ip_trap_behind(&one, 0);
        else CHECK(fetch(&one, frame_of(1), LINEAR + 0x1000));
        CHECK(strstr(told, ":PAUSED=40:") && !strstr(told, ":PAUSED=44:"));
        CHECK(store.traps.page[0].hot && !store.traps.page[1].hot && one.trap.code[0] == frame_of(1) && !one.trap.hot);
        CHECK(!enter(&one, 1) && root_of(&one) == one.trap.table[0] && runs(frame_of(0)) && !runs(frame_of(1)) && !wrong);
    }
    /* What a trap costs holds for a further site, and is measured anew for the first one behind all others. */
    OK(visiting());
    store.traps.way = store.traps.least[0] = store.traps.least[1] = 5;
    CHECK(!order(IpTrapArm, LINEAR + 0x1010, 1) && store.traps.way == 5 && store.traps.least[0] == 5 && store.traps.least[1] == 5);
    CHECK(!order(IpTrapDisarm, 0x44, 0) && !order(IpTrapDisarm, 0x40, 0) && !order(IpTrapArm, LINEAR + 0x10, 1));
    CHECK(!store.traps.way && !store.traps.least[0] && !store.traps.least[1] && !wrong);
    return 0;
}

static int check_orders(void)
{
    uint64_t which = 0;
    IpTrapTold site;
    OK(fresh(2));
    CHECK(is(order(IpTrapArm, LINEAR, 1), "TRAP NO TRACK") && !strcmp(steps, "tcg") && !told[0] && !one.trap.table[0]);
    OK(begin());
    CHECK(is(order(IpTrapDisarm, 0x3f, 0), "SITE NUMBER") && !steps[0] && is(order(IpTrapAgain, 0x80, 0), "SITE NUMBER"));
    CHECK(is(order(IpTrapDisarm, 0x40, 0), "SITE NOT ARMED") && !told[0]);
    const uint32_t pages = store.pages;
    store.pages = IpTrackTables - 13; /* one short for two processors */
    CHECK(is(order(IpTrapArm, LINEAR, 1), "TRAP TABLES OUT") && !one.trap.table[0] && !store.traps.page[0].sites);
    store.pages = IpTrackTables - 14;
    CHECK(!order(IpTrapArm, LINEAR, 1) && store.pages == IpTrackTables);
    store.pages = pages + 14;
    CHECK(!order(IpTrapArm, LINEAR + 1, 1)); /* they have them */
    leaves = 1;
    CHECK(!order(IpTrapArm, LINEAR + 2, 1) && one.sx && !steps[0] && store.traps.page[0].sites == 3);
    leaves = one.sx = 0;
    CHECK(ip_map_take(&one, 0) && ip_trap_tell(&which, &site) && !which && site.number == 0x40 && site.address == LINEAR);
    which = 1;
    CHECK(ip_trap_tell(&which, &site) && which == 1 && site.number == 0x41 && ++which && !ip_trap_tell(&which, &site));
    ip_map_done(0);

    /* The last site of a page that has run: it runs in W again, on every processor. */
    OK(visiting());
    CHECK(!runs(frame_of(0)) && !order(IpTrapDisarm, 0x40, 0) && !strcmp(steps, "tcGf") && runs(frame_of(0)));
    CHECK(!ip_trap_has(&store.traps, frame_of(0)) && !wrong);

    /* The end of the tracking is that of the traps. */
    OK(visiting());
    told[0] = 0;
    CHECK(!ip_track_order(&one, 0) && strstr(told, ":TRAPS=1\r\n") && !store.traps.page[0].sites && store.traps.over == IpTrapOverTrack);
    CHECK(!enter(&one, 1) && !one.trap.code[0] && root_of(&one) == board.view.table[0] && !wrong);
    OK(visiting());
    CHECK(!ip_watch(&one, 0, IpViewOverOrder) && !store.traps.page[0].sites && !wrong);
    (void)ip_exit_cr3; /* ip_watch_test.c */
    return 0;
}

static int check_note(void)
{
    static const uint64_t reg[IpDebugRegisters] = {0};
    IpDebugList list;
    OK(visiting());
    ip_trap_list(&store.traps, &one.trap, &board.sites, &list);
    memcpy(one.debug.site, list.site, sizeof list.site);
    full = 1; /* what finds no room takes nothing of the number that was ordered */
    ip_trap_note(&one, 4, reg, 0);
    CHECK(!recorded && !store.traps.page[0].site[0].made && one.trap.count[0].hits == 1);
    full = 0;
    ip_trap_note(&one, 4, reg, 0);
    ip_trap_note(&one, 4, reg, 0);
    CHECK(recorded == 1 && store.traps.page[0].site[0].made == 1 && one.trap.count[0].hits == 3);
    /* the site is another one by now: a hit of the old one makes no record of the new one */
    store.traps.page[0].site[0].id = 99;
    store.traps.page[0].site[0].made = 0;
    ip_trap_note(&one, 4, reg, 0);
    CHECK(recorded == 1 && !store.traps.page[0].site[0].made);
    ip_trap_note(&one, 0, reg, 0); /* an ordinary one */
    CHECK(recorded == 2);
    return 0;
}

/** The program comes to the instruction of the site with RF = 1. */
static int comes(void)
{
    one.vmcb[0x4cb] = 3;
    put(&one, 0x5d8, 0x9000);
    put(&one, 0x570, 0x10202);
    return fetch(&one, frame_of(0), LINEAR + 0x10) && !enter(&one, 1) && one.trap.code[0] == frame_of(0);
}
/** And goes on in the other page, at this level and with this stack. */
static int goes(uint8_t cpl, uint64_t stack)
{
    one.vmcb[0x4cb] = cpl;
    put(&one, 0x5d8, stack);
    put(&one, 0x570, 0x2);
    return fetch(&one, frame_of(1), LINEAR + 0x1000) && !enter(&one, 1) && !one.trap.code[0];
}
static int check_silent(void)
{
    const IpTrapSite *site = &store.traps.page[0].site[0];
    const IpTrapCount *n = &one.trap.count[0];
    CHECK(offsetof(IpDebugRecord, silent) == 203 && sizeof(IpDebugRecord) == 208); /* hit() of lab/hvorder.py */
    OK(visiting());
    CHECK(fetch(&one, frame_of(1), LINEAR + 0x1000)); /* it has not run: the tracking's */
    two.vmcb[0x05c] = 3;
    CHECK(!enter(&one, 1) && !enter(&two, 1) && goes(3, 0x9000));
    full = 1;
    CHECK(comes() && n->silent == 1 && !recorded && !site->made);
    full = 0;
    CHECK(goes(3, 0x9000) && comes() && n->silent == 2 && recorded == 1 && last_site == 0x40 && site->made == 1 && !one.hit);
    CHECK(goes(3, 0x9000) && comes() && n->silent == 3 && recorded == 1); /* one record was ordered */
    /* Now its instruction raises a #PF, and the way back is the same run. */
    memcpy(top_words, ((uint64_t[IpDebugWords]){6, LINEAR + 0x10, 0x33, 0x10202}), sizeof top_words);
    CHECK(goes(0, 0x5000) && comes() && n->silent == 3 && !n->hits && one.trap.resumed[0] == 4);
    CHECK(goes(3, 0x9000) && comes() && n->silent == 4 && !wrong);
    /* The same words at the entry of a SYSCALL are the program's (LSTAR and CSTAR, p. 1249). */
    for (unsigned at = 0x608; at <= 0x610; at += 8) {
        put(&one, at, LINEAR + 0x1000);
        CHECK(goes(0, 0x5000) && comes() && n->silent == 5 + (at - 0x608) / 8);
        put(&one, at, 0);
    }
    CHECK(goes(0, 0x5000) && comes() && n->silent == 6 && !wrong);
    return 0;
}

/** A site at CPL 0, where a SYSCALL of the watched process enters. The page runs there for the first time. */
static int check_calls(void)
{
    const uint64_t entry = LINEAR + 0x2040;
    IpDebugList list;
    OK(fresh(2));
    OK(begin());
    put(&one, 0x608, entry); /* LSTAR */
    CHECK(!ip_trap_order(&one, IpTrapArm, entry, 0, 1, answer));
    two.vmcb[0x05c] = 3;
    CHECK(!enter(&one, 1) && !enter(&two, 1));
    one.vmcb[0x4cb] = 0;
    CHECK(fetch(&one, frame_of(2), entry) && store.traps.page[0].frame == frame_of(2) && !runs(frame_of(2)));
    two.vmcb[0x05c] = 3;
    CHECK(!enter(&one, 1) && !enter(&two, 1));
    CHECK(fetch(&one, frame_of(2), entry) && one.trap.visits[0] == 1 && one.trap.code[0] == frame_of(2) && !enter(&one, 1));
    ip_trap_list(&store.traps, &one.trap, &board.sites, &list);
    const IpDebugSite *site = &list.site[IpDebugPlain];
    CHECK(site->armed && site->address == entry && !site->cpl && site->process == TOP && !wrong);
    return 0;
}

int main(void)
{
    if (check_visit() || check_older() || check_moved() || check_absent() || check_address() || check_twice() ||
        check_asked() || check_zero() || check_hot() || check_orders() || check_note() || check_silent() || check_calls()) return 1;
    puts("ip_trapping: all checks passed");
    return 0;
}
