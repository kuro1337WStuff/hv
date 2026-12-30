/** @file The machine of the host tests of the looks in firmware/ip_serial.h: ip_serial_test.c, whose PC is on the
 * serial line, and ip_packets_test.c, whose PC sends packets. The orders, the line and the session are the real ones.
 * The clock is made here, and so is whatever closes the gate of the nested map.
 *
 * Before it: HV_NPT_HOST_TYPES, and HV_IP_ORDERS or HV_IP_PACKETS as 2, for the guest is the PC. Behind it:
 * board_new(), then leaves() for each exit. */
#ifndef HV_IP_SERIAL_BOARD_H
#define HV_IP_SERIAL_BOARD_H
#include <intrin.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#ifndef HV_TRAPS /* as hv_config.h has them with the orders, if it is not there itself */
#define HV_TRAPS 1
#define HV_CALLS 1
#endif
#ifndef HV_LOG_PARTS /* the same: the parts of a page trap are off */
#define HV_LOG_PARTS(...)
#endif
#include "../../firmware/ip_calls.h"
#include "../../firmware/ip_clock.h"
#include "../../firmware/ip_copy.h"
#include "../../firmware/ip_debug.h"
#include "../../firmware/ip_mov_store.h"
#include "../../firmware/ip_order.h"
#include "../../firmware/ip_outside.h"
#include "../../firmware/ip_smp.h"
#include "../../firmware/ip_track.h"
#include "../../firmware/ip_view.h"
#if HV_IP_PACKETS
#include "../../firmware/ip_net_guest.h"
#define IP_LINK_PORT_WINDOW() ((void)0)
#include "../../firmware/ip_link_port.h"
#endif

#define CHECK(x) do { if (!(x)) { printf("line %d: failed: %s\n", __LINE__, #x); return 1; } } while (0)

/* ---- what ip_host.h and the files before ip_serial.h give it ---- */
enum { IpLogRing = 16384 };
typedef struct {
    uint8_t vmcb[0x1000];
    IpBank bank;
    uint32_t index;
    uint64_t exits;
    uint32_t used;
    volatile uint8_t sx;
    IpDebugCpu debug;
    IpViewCpu view;
    IpOutside outside;
} IpCpu;
typedef struct {
    IpSmpCpu *smp;
    uint32_t cpus;
    volatile long log_lock;
    IpClock clock;
    int way;
    IpDebugList sites;
    IpDebugRing hits;
    IpView view;
    IpTrack *track;
    IpSerialLine line;
    IpSerialList met;
    uint8_t hears;
    uint32_t window, knocks;
    uint64_t look;
    struct { uint64_t listened, looks, busy, gone, bytes, begun; } heard;
#if HV_IP_PACKETS
    IpLinkPort packets;
    volatile long packets_lock;
#else
    struct { uint8_t in[16], out[16]; uint32_t in_count, out_count, out_next; } port;
#endif
} IpHv;
static IpHv board, *ip_hv = &board;
static IpCpu one, other; /* processor 0, which looks, and processor 1 */
static IpSmpCpu smp[74]; /* a test may set board.cpus higher: all behind the first are `other` then */
static IpCopy store;
static IpTrack track;
static struct { uint32_t gone, written; char ring[IpLogRing]; } ip_log;

enum { Hz = 10000000, Step = 200 };  /* a tick is a unit of ip_clock.h; of the guest between two exits */
static uint64_t ticks, slow, stood;  /* now; of what closes the gate; together */
static int map_fails;                /* an INIT for processor 0 has come while it waits for the map */
#define __rdtsc() (ticks)
#define ip_clock_ticks(clock, units) (units)

static void shut(void) { ticks += slow; stood += slow; }
static IpCpu *ip_cpu_at(const IpHv *hv, uint32_t index) { (void)hv; return index ? &other : &one; }
static int ip_map_take(IpCpu *c, int quit) { (void)c; (void)quit; if (map_fails) shut(); return !map_fails; }
static void ip_map_close(IpCpu *c) { (void)c; shut(); }
static void ip_map_give(int changed) { (void)changed; }
static void ip_map_done(int changed) { (void)changed; }
static int ip_sites_end(IpCpu *c) { (void)c; shut(); return 1; }
static const char *ip_site_change(IpCpu *c, const IpDebugSite *want, int again, uint64_t answer[2])
{
    (void)c; (void)want; (void)again; (void)answer;
    shut();
    return 0;
}
static const char *ip_watch(IpCpu *c, const uint64_t *top, IpViewOver over)
{
    (void)c; (void)over;
    ip_hv->view.top[0] = top ? top[0] : 0;
    shut();
    return 0;
}
static const char *ip_track_order(IpCpu *c, uint64_t keep) { (void)c; (void)keep; shut(); return 0; }
static struct { IpTrapOrder what; uint64_t first; unsigned cpl; uint64_t most; } trapped; /* the last one that was asked for */
static const char *ip_trap_order(IpCpu *c, IpTrapOrder what, uint64_t first, unsigned cpl, uint64_t most, uint64_t answer[2])
{
    (void)c; (void)answer;
    trapped.what = what;
    trapped.first = first;
    trapped.cpl = cpl;
    trapped.most = most;
    shut();
    return 0;
}
static int ip_trap_tell(uint64_t *which, IpTrapTold *to) { return ip_trap_next(&ip_hv->track->traps, which, to); }
static IpCalls counts;
static struct { IpCallsOrder what; uint64_t from, to; } called; /* the last one that was asked for */
static const IpCalls *ip_calls_store(const IpHv *hv) { (void)hv; return &counts; }
static const char *ip_calls_order(IpCpu *c, IpCallsOrder what, uint64_t from, uint64_t to)
{
    (void)c;
    called.what = what;
    called.from = from;
    called.to = to;
    shut();
    return 0;
}
static const char *ip_copy_process(IpCpu *c, uint64_t process, uint64_t from, uint64_t to)
{
    (void)c; (void)process; (void)from; (void)to;
    shut();
    return 0;
}
static const char *ip_copy_frames(IpCpu *c, uint64_t at, uint64_t pages) { return ip_copy_process(c, at, pages, 0); }
static const IpCopy *ip_copy_store(const IpHv *hv) { (void)hv; return &store; }
static int ip_guest_word(IpCpu *c, uint64_t at, uint64_t *value) { (void)c; *value = at; return 1; }
static void ip_guest_done(IpCpu *c) { (void)c; }
static IpWalkStep ip_guest_walk(IpCpu *c, IpWalkStep step, IpWalk *w) { (void)c; (void)step; (void)w; return IpWalkDone; }
static int ip_gets_line(uint32_t n) { return n <= 32; }
static unsigned lines;
static void ip_out(const char *text) { lines += *text == '\r'; }
static void ip_field(const char *name, uint64_t value) { (void)name; (void)value; }
#if HV_IP_PACKETS
static int ip_log_take_lock(void) { return !_InterlockedCompareExchange(&board.log_lock, 1, 0); } /* without its wait */
#else
static void ip_pci_log_way(int *way, const void *log) { (void)way; (void)log; }
#endif
static void ip_log_give(int taken) { if (taken) board.log_lock = 0; }
#pragma warning(disable : 4701) /* `order` is set whenever `carry` is, which this build of the look does not see */
#include "../../firmware/ip_serial.h"

/** What ip_order.h promises, in ticks and not by the names of ip_serial.h: a silent line is looked at once in 1 ms. A
 * PC that goes on within 15 ms finds a look at each exit, and behind 25 ms the line is silent. */
enum { Look = 10000, Reply = 150000, Silent = 250000 };
static uint64_t looked; /* when the last exit looked at the port */
/** One exit of processor 0. */
static void leaves(void)
{
    const uint64_t now = ticks, looks = board.heard.looks;
    ++one.exits;
    ip_serial_look(&one);
    if (board.heard.looks != looks) looked = now;
}

/** A board that nobody has spoken to. @param closing ticks for which the gate is closed each time. */
static void board_new(uint64_t closing)
{
    memset(&board, 0, sizeof board);
    memset(&one, 0, sizeof one);
    memset(&other, 0, sizeof other);
    memset(&ip_log, 0, sizeof ip_log);
    board.cpus = 2;
    board.smp = smp;
    board.track = &track;
    board.clock.hz = Hz;
    smp[0].state = smp[1].state = IpSmpGuest;
    one.vmcb[0x070] = 0x60; /* INTR (AMD APM vol. 2, 24593 Rev. 3.46, physical pp. 1245 and 1262) */
    slow = closing;
    ticks = looked = 0ull - 50000; /* it wraps */
    stood = lines = 0;
    map_fails = 0;
}

/** Every order that closes the gate, and Hello, which takes down what a session has left. */
static const struct { uint8_t kind; uint64_t word[3]; } closes[] = {
    {IpSerialRegisters, {1}}, {IpSerialProcesses, {0}}, {IpSerialArm, {0x1000, 0x2000, 3}}, {IpSerialAgain, {0}}, {IpSerialDisarm, {0}},
    {IpSerialWatch, {0x1000, 0}}, {IpSerialTrack, {1}}, {IpSerialTrap, {0x2000, 3, 16}}, {IpSerialTrapAgain, {IpTrapFirst}},
    {IpSerialUntrap, {IpTrapFirst}}, {IpSerialCalls, {0x7000, 0x9000}}, {IpSerialCallsAgain, {0}}, {IpSerialUncalls, {0}},
    {IpSerialUntrack, {0}}, {IpSerialUnwatch, {0}}, {IpSerialPart, {0x1000, 0, 0x1000}},
    {IpSerialFrames, {0x1000, 1}}, {IpSerialHello, {0}}};
enum { Closes = sizeof closes / sizeof closes[0] };
#endif
