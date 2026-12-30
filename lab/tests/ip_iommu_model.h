/** @file A model of the IOMMU for host tests of the code that starts it: its registers, its command buffer, its event
 * log, what it has read before, and a clock. For ip_iommu_start_test.c, ip_iommu_take_test.c and
 * ip_fixture_iommu_test.c. ip_iommu_unit.h, below it, says what the unit does with an access of a device.
 *
 * The registers and the table IVRS of the bench are those that trial 528 has recorded
 * (journal/reports/528/with-iommu-serial.txt; trial 382 has the same control register).
 *
 * The model is made from the pages of 48882 Rev. 3.11 that ip_iommu_start.h names. It remembers the first thing that
 * the manual forbids: a register changed while it is in use, a tail on the head, a head beyond the tail, an offset that
 * is not to be touched. Where the manual leaves something open it does what is worse for the hypervisor.
 * Kinder than a real unit: it carries out commands in one go, and it is one unit alone. That a real one
 * answers like this is not shown here.
 *
 * The test includes ip_iommu_start.h with IP_CLOCK_TSC(), IP_IOMMU_READ() and IP_IOMMU_WRITE() as tsc(), unit_read()
 * and unit_write() first, and defines UNIT_BUFFERS, a pointer to the IpIommuBuffers, and UNIT_BUFFERS_AT, the address
 * at which the unit has to find them. */
#ifndef HV_IP_IOMMU_MODEL_H
#define HV_IP_IOMMU_MODEL_H
#include <stdlib.h>
#include <string.h>
#include "ip_iommu_unit.h"

/* ---- the unit ---- */
enum { Second = 1000000000, Never = 0x7fffffff };
static const IpClock clock = {Second, 0, 0, 0};
typedef struct {
    uint64_t table, commands, events, control, exclusion, limit, features, features2, status;
    uint64_t head, tail, event_head, event_tail; /* bytes */
    uint64_t now, due;
    const char *broken;
    uint32_t reads, writes, order[32], ons; /* offsets of the first writes; how often control had IommuEn */
    uint64_t queue[256][2];                 /* the command buffer as it was when the tail was written */
    uint8_t stale[IpIommuDevices];          /* entries that it has read before the start */
    uint32_t stale_devices, stale_domains;  /* bits of the DomainIDs 1 and 2 */
    /* what it does wrong or late */
    uint32_t delay;     /* ticks until commands are done; Never */
    uint32_t stuck;     /* a register that keeps its value */
    uint32_t refuses;   /* INVALIDATE_IOMMU_ALL is unknown to it, whatever its features say */
    uint32_t still;     /* Run bits that do not come */
    uint32_t keeps;     /* EventLogRun does not go away: 1 behind an overflow (p. 256), 2 with EventLogEn = 0 too */
    uint64_t drops;     /* bits of control that stay 0 */
    uint32_t gone;      /* from the moment it is switched on every register reads as ones */
    uint32_t wakes;     /* ticks until the Run bits come */
    uint64_t waking, awake; /* those bits, and when */
    uint32_t storm;     /* events in the moment it is switched on, */
    uint64_t storm_of;  /* and their first quadword; 0: a page fault of the device 0010h */
    uint64_t *stray;    /* a write of a device that it has passed while it was off, */
    uint64_t strays;    /* and what that puts there; it comes while the first commands run (pp. 49, 139) */
    uint64_t falls, fallen; /* ticks that EventLogRun stays behind an overflow, for records are still written; until when */
    uint32_t late;      /* ticks from the tail to its record; Never */
    uint64_t hold;      /* once, ticks that the processor is away while it waits for the next commands */
    uint32_t held;      /* readings of the clock until then: the first one behind the tail makes the deadline */
    uint32_t late_slot;
    uint64_t late_due, late_record[2];
} Unit;
static Unit unit;
static void breaks(const char *rule) { if (!unit.broken) unit.broken = rule; }

static void unit_event(uint64_t first, uint64_t second)
{
    if ((unit.control & 5) != 5 || !(unit.status & 8) || unit.status & 1) return; /* discarded (pp. 222, 256) */
    const uint64_t next = (unit.event_tail + 16) % 4096;
    if (next == unit.event_head) { /* pp. 140, 142 */
        unit.status = (unit.status & ~(uint64_t)(unit.keeps || unit.falls ? 0 : 8)) | 3;
        if (unit.falls) unit.fallen = unit.now + unit.falls;
        return;
    }
    if ((unit.events & UINT64_C(0x000ffffffffff000)) != UNIT_BUFFERS_AT + 4096) { breaks("event log outside"); return; }
    volatile uint64_t *slot = UNIT_BUFFERS->event[unit.event_tail / 16];
    if (unit.late) {
        unit.late_slot = (uint32_t)(unit.event_tail / 16);
        unit.late_due = unit.now + unit.late;
        unit.late_record[0] = first;
        unit.late_record[1] = second;
    } else {
        slot[1] = second;
        slot[0] = first;
    }
    unit.event_tail = next;
    unit.status |= 2;
}
/** One command (pp. 123-137). @return 0: the unit stops there. */
static int unit_command(uint64_t first, uint64_t second)
{
    const uint32_t op = first >> 60, domain = first >> 32 & 0xffff;
    int known = 0;
    if (op == 1 && !(first >> 52 & 0xff)) {
        known = 1;
        if ((first & UINT64_C(0x000ffffffffffff8)) != UNIT_BUFFERS_AT + 8192) breaks("store outside");
        else if (first & 1) UNIT_BUFFERS->done = second;
    } else if (op == 2 && !(first << 4 >> 20) && !second) {
        known = 1;
        unit.stale_devices -= unit.stale[first & 0xffff];
        unit.stale[first & 0xffff] = 0;
    } else if (op == 3 && !(first & UINT64_C(0x0fff0000ffffffff)) && !(second & 0xffc)) {
        known = 1; /* what an entry that is still held would bring back stays (p. 138) */
        if (second == UINT64_C(0x7ffffffffffff003) && !unit.stale_devices && domain < 32) unit.stale_domains &= ~(1u << domain);
    } else if (op == 8 && !(first << 4) && !second && unit.features >> 6 & 1 && !unit.refuses) {
        known = 1;
        memset(unit.stale, 0, sizeof unit.stale);
        unit.stale_devices = unit.stale_domains = 0;
    }
    if (known) return 1;
    unit.status &= ~UINT64_C(0x10);
    unit_event(UINT64_C(5) << 60, (unit.commands & UINT64_C(0x000ffffffffff000)) + unit.head);
    return 0;
}
static void unit_moves(void)
{
    if (unit.waking && unit.now >= unit.awake) { unit.status |= unit.waking; unit.waking = 0; }
    if (unit.fallen && unit.now >= unit.fallen) { unit.status &= ~UINT64_C(8); unit.fallen = 0; }
    if (unit.late_due && unit.late != Never && unit.now >= unit.late_due) {
        UNIT_BUFFERS->event[unit.late_slot][1] = unit.late_record[1];
        UNIT_BUFFERS->event[unit.late_slot][0] = unit.late_record[0];
        unit.late_due = 0;
    }
    if (unit.delay == Never || unit.now < unit.due) return;
    if (unit.stray && unit.status & 0x10 && unit.head != unit.tail) { *unit.stray = unit.strays; unit.stray = 0; }
    while (unit.status & 0x10 && unit.head != unit.tail) {
        const uint64_t *c = unit.queue[unit.head / 16];
        if (!unit_command(c[0], c[1])) return;
        unit.head = (unit.head + 16) % 4096;
    }
}
static uint64_t tsc(void)
{
    unit.now += 1000; /* 1 us */
    if (unit.held && !--unit.held) { unit.now += unit.hold; unit.hold = 0; }
    unit_moves();
    return unit.now;
}
static uint64_t *unit_register(uint32_t at)
{
    switch (at) {
    case 0x0000: return &unit.table;
    case 0x0008: return &unit.commands;
    case 0x0010: return &unit.events;
    case 0x0018: return &unit.control;
    case 0x0020: return &unit.exclusion;
    case 0x0028: return &unit.limit;
    case 0x0030: return &unit.features;
    case 0x01a0: return &unit.features2;
    case 0x2000: return &unit.head;
    case 0x2008: return &unit.tail;
    case 0x2010: return &unit.event_head;
    case 0x2018: return &unit.event_tail;
    case 0x2020: return &unit.status;
    default: breaks("offset"); return &unit.table;
    }
}
static uint64_t unit_read(uint32_t at)
{
    ++unit.reads;
    unit_moves();
    if (unit.gone && unit.ons) return ~UINT64_C(0);
    return *unit_register(at);
}
static void unit_write(uint32_t at, uint64_t value)
{
    uint64_t *place = unit_register(at);
    if (unit.writes < 32) unit.order[unit.writes] = at;
    ++unit.writes;
    unit_moves();
    if (at == unit.stuck) return;
    if (at == 0x30 || at == 0x1a0) { breaks("read only"); return; }
    if ((at == 0x08 || at == 0x2000) && unit.status & 0x10) breaks("command buffer in use");       /* pp. 123, 252 */
    if ((at == 0x10 || at == 0x2018) && unit.status & 8) breaks("event log in use");               /* pp. 216, 254 */
    if ((at == 0x00 || at == 0x20 || at == 0x28) && unit.control & 1) breaks("table in use");
    if (at == 0x2020) { unit.status &= ~(value & 7); return; } /* RW1C */
    if (at == 0x18) {
        const uint64_t was = unit.control;
        unit.control = value & ~unit.drops;
        unit.ons += value & 1;
        if (was & 1 && !(value & 1)) breaks("switched off"); /* everything passes until it is on again (p. 49) */
        if (unit.fallen && !(value & 4)) breaks("log switched off while it writes"); /* the wait of p. 141 */
        if (value & 0x1000 && value & 1) unit.status |= 0x10 & ~unit.still; /* also where it was 1 before (p. 256) */
        if (!(value & 0x1000)) unit.status &= ~UINT64_C(0x10);
        if ((value & 5) == 5 && !(was & 4)) {
            if (was & 1 && unit.status & 1) breaks("log started again with its overflow"); /* a step of p. 141 */
            if (was & 1) unit.status &= ~UINT64_C(1); /* p. 222; with IommuEn = 0 it is not said, so an old one stays */
            unit.status |= 8 & ~unit.still;
        }
        if (!(value & 4) && unit.keeps < 2) unit.status &= ~UINT64_C(8);
        for (uint32_t i = 0; value & 1 && !(was & 1) && i < unit.storm; ++i) unit_event(unit.storm_of ? unit.storm_of : UINT64_C(2) << 60 | 0x10, i);
        if (unit.wakes) {
            unit.waking = unit.status & 0x18;
            unit.status &= ~UINT64_C(0x18);
            unit.awake = unit.now + unit.wakes;
            unit.held = unit.hold ? 2 : 0;
        }
        return;
    }
    if (at == 0x08 || at == 0x10) { /* clears both pointers (pp. 122, 140) */
        if (value >> 56 != 8) breaks("length");
        if (at == 0x08) { if (unit.stuck != 0x2000) unit.head = 0; if (unit.stuck != 0x2008) unit.tail = 0; }
        else { if (unit.stuck != 0x2010) unit.event_head = 0; if (unit.stuck != 0x2018) unit.event_tail = 0; }
    }
    if (at >= 0x2000 && value >= 4096) breaks("pointer beyond the end");
    if (at == 0x2008 && unit.status & 0x10) {
        if (value == unit.head) breaks("tail on the head"); /* p. 253 */
        for (uint32_t i = 0; i < 256; ++i) { unit.queue[i][0] = UNIT_BUFFERS->command[i][0]; unit.queue[i][1] = UNIT_BUFFERS->command[i][1]; }
        unit.due = unit.now + unit.delay;
        unit.tail = value;
        unit.held = unit.hold ? 2 : 0;
        return;
    }
    if (at == 0x2010 && (value - unit.event_head) % 4096 > (unit.event_tail - unit.event_head) % 4096) breaks("head beyond the tail");
    *place = value;
}
static UnitGo go(uint32_t device, uint64_t at)
{
    static const UnitGo open = {UnitPasses, 0};
    if (unit.control & 1) return unit_go(unit.table, ip_iommu_levels(unit.features), (int)(unit.features2 >> 11 & 1), device, at, 1);
    UnitGo g = open; /* off: everything passes (p. 49) */
    g.to = at;
    return g;
}

/* ---- the bench as it was recorded ---- */
static const char recorded[] =
    "495652538001000001BB564D57415245564D57204956525301000406564D5720"
    "0100000003281400000000000000000011005001100040000000C1FE00000000"
    "0000000000000000C40000000040000000000000000000000300000004FF0000"
    "430001000008000004FF0100430002000088000004FF02000300030004FF0300"
    "0300040004FF04000300050004FF05000300060004FF06000300070004FF0700"
    "0300080004FF08000300090004FF090003000A0004FF0A0003000B0004FF0B00"
    "03000C0004FF0C0003000D0004FF0D0003000E0004FF0E0003000F0004FF0F00"
    "0300100004FF10000300110004FF11000300120004FF12000300130004FF1300"
    "0300140004FF14000300150004FF15000300160004FF16000300170004FF1700"
    "0300180004FF18000300190004FF190003001A0004FF1A0003001B0004FF1B00"
    "03001C0004FF1C0003001D0004FF1D0003001E0004FF1E0003001F0004FF1F00"
    "0300200004FF20000300210004FF21000300220004FF22004800000004A00001";

static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put64(uint8_t *p, uint64_t v) { for (unsigned i = 0; i < 8; ++i) p[i] = (uint8_t)(v >> (8 * i)); }
static uint32_t digit(char c) { return c <= '9' ? c - '0' : c - 'A' + 10; }

/** The unit behind the bench's firmware, but with something left in each register that has to be written. */
static void reset(void)
{
    memset(&unit, 0, sizeof unit);
    unit.control = 0x400;
    unit.features = UINT64_C(0x00004000000000c4);
    unit.stuck = ~0u;
    unit.delay = 5000;
    memset(unit.stale, 1, sizeof unit.stale);
    unit.stale_devices = IpIommuDevices;
    unit.stale_domains = 6;
    unit.table = 0x1003;
    unit.commands = UINT64_C(9) << 56 | 0x2000;
    unit.events = UINT64_C(9) << 56 | 0x4000;
    unit.exclusion = 0x5002; /* Allow without ExEn */
    unit.limit = 0x7000;
    unit.head = unit.tail = 0x120;
    unit.event_head = unit.event_tail = 0x130;
    unit.status = 7; /* an old overflow too */
}
#endif
