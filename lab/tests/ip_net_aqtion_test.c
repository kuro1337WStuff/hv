/** @file Host test of firmware/ip_net_aqtion.h against a model of the chip: its registers, its configuration space, its
 * firmware's window, its two rings and a clock.
 *
 * The model is written from OpenBSD's if_aq_pci.c alone (revision 1.42, 683aaae1de4c024fb9678e9dc3e21ce30b886e17; "o:"
 * is a line of it), with numbers of its own, while the driver leans on iPXE and FreeBSD. A register that the driver
 * has at a wrong place is found here. Two exceptions, for which o has nothing: that the chip says when it has forgotten
 * its descriptors (FreeBSD, aq_hw.c:79), and Transaction Pending (Intel's data sheet 317694 Rev. 3.4, physical p. 277).
 *
 * WHAT IT CANNOT SHOW. Nobody here has the chip or its manual. FreeBSD's part for this generation is made from
 * OpenBSD's, so an error in one is likely in the other and in this model. It says nothing of the PHY and its
 * negotiation, of what the chip's firmware really does and how long it takes, whether a request is over when the chip
 * says so, of the order in which the chip writes a frame and its descriptor, or of a revision with a fault.
 * How the table picks a row (the first one that fits) is a guess that both the driver and o are consistent with.
 *
 * It refuses: an access without memory decoding, transfers on before the rings are ours or while a foreign ring runs,
 * a ring moved while it runs, a table row without the right to it, a tail before its descriptor, an address that is
 * not in the caller's memory. In one test a device changes a descriptor behind its read.
 *
 * From the repository root:
 *   cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_net_aqtion_test.c && ip_net_aqtion_test.exe */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "ip_link_ring.h"

static int failed;
#define RULE(what, name) do { if (!(what)) { printf("line %d: failed: %s\n", __LINE__, name); failed = 1; } } while (0)
#define CHECK(what) RULE(what, #what)

static uint64_t tsc(void);
static uint32_t chip_read(uint32_t at);
static void chip_write(uint32_t at, uint32_t value);
static uint32_t pci_read(uint32_t at);
static void pci_write16(uint32_t at, uint32_t value);
#define IP_CLOCK_TSC() tsc()
#define IP_NET_READ(n, at) ((void)(n), chip_read(at))
#define IP_NET_WRITE(n, at, value) ((void)(n), chip_write(at, value))
#define IP_NET_PCI_READ(config, at) ((void)(config), pci_read(at))
#define IP_NET_PCI_WRITE16(config, at, value) ((void)(config), pci_write16(at, value))
#include "../../firmware/ip_net_aqtion.h"

#define Bar UINT64_C(0x0000007c40000000) /* above 4 GiB, as a BAR of 64 bits may be */
enum { Us = 1000 /* ticks of the clock below */, Ms = 1000 * Us, Most = 1600, Wires = 80, Never = 0x7fffffff };
static const IpClock clock = {1000000000u, 0, 0, 0};
static const uint8_t own[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55}, other[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x56};
static const uint8_t all[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff}, many[6] = {0x01, 0x00, 0x5e, 0, 0, 1};
static __declspec(align(4096)) IpNetRings rings;

/* ---- the chip, in the numbers of o ---- */
enum {
    oSemaphore = 0x3ac,                                 /* o:145, 147 */
    oIrqMaskClear = 0x2070, oIrq = 0x2300,              /* o:154, 179 */
    oCommit = 0xe00, oAck = 0xe04, oAsk = 0xf00, oAskClear = 0xf08, oBoot = 0x3040, /* o:419 to 434 */
    oCast = 0x5100, oOwnLow = 0x5110, oOwnHigh = 0x5114, oMulti = 0x5250, oMultiMask = 0x5270, oVlan = 0x5280, /* o:217 */
    oSpread = 0x54c0, oPriority = 0x54c4,               /* o:257 */
    oStoreIn = 0x5700, oStoreInSize = 0x5710, oStoreInMarks = 0x5714, oForget = 0x5a00, /* o:280 */
    oIn = 0x5b00, oOut = 0x7c00,                        /* o:305, 393 */
    oStoreOut = 0x7900, oStoreOutSize = 0x7910, oStoreOutMarks = 0x7914, /* o:372 */
    oCastTag = 0x50f0, oEngine = 0x5104, oTables = 0x6ff0, oRows = 0x14000, oTarget = 0x6200, /* o:471 on */
    oMtu = 0x12000, oMac = 0x12008, oMode = 0x12010, oOptions = 0x12018, oPolicy = 0x12a58, /* o:520 on */
    oTurn = 0x13000, oVersion = 0x13004, oInterface = 0x13010, oLink = 0x13014, oLimits = 0x1377c,
    oForgot = 0x5a10, /* FreeBSD */
    pciPower = 0x40, pciMessage = 0x50, pciExpress = 0x70, pciVectors = 0xb0
};
#define On 0x80000000u
typedef struct { uint32_t at, value; } Write;
static struct {
    uint32_t reg[0x15000 / 4], config[64];
    uint64_t time, began, booted, acked, irq, forgot, quiet, awake;
    uint32_t options, idle, partner; /* what the firmware has taken; readings since a write; speeds of the other end */
    uint32_t first;                  /* where the heads of ring 0 stand behind a boot */
    uint64_t whole, granted;         /* the slow one: when the window is quiet, when it gives the right to the table */
    unsigned accesses, dies, revives, boots, forgets, count, wires, turns;
    int held;       /* somebody has the right to write the table */
    int knows;      /* the chip has fetched descriptors of ring 0 */
    int cable;
    int unasked;    /* the last write that asks for a boot was lost */
    uint32_t deaf;  /* a register that keeps nothing of what is written; 0: none */
    int slow;       /* everything that has a bound of its own takes nearly as long: see late() */
    /* what is wrong with it */
    int boot_stuck, boot_endless, wants, ack_stuck, irq_stuck, pending, forget_stuck, rings_stuck, turning, command_stuck,
        power_stuck, loses, boot_leaves, boot_holds;
    unsigned keeps; /* bits: which half of an address of ring 0 does not go to 0, two to receive, two to send */
    uint32_t boot_failure;
    Write write[2048];
    uint8_t wire[Wires][Most];
    uint32_t wire_bytes[Wires];
} chip;

/** The longer nobody writes, the faster it runs: so a wait of 20 s is over after some thousand readings. */
static uint64_t tsc(void) { return chip.time += 50 + (uint64_t)chip.idle * Us; }
static uint32_t reg(uint32_t at) { return chip.reg[at / 4]; }
static uint32_t command(void) { return chip.config[1] & 0xffff; }
/** The number of the last or first write to a register, from 1; 0 for none. */
static unsigned last(uint32_t at)
{
    unsigned i = chip.count;
    while (i && chip.write[i - 1].at != at) --i;
    return i;
}
static unsigned first(uint32_t at)
{
    for (unsigned i = 0; i < chip.count; ++i)
        if (chip.write[i].at == at) return i + 1;
    return 0;
}
static void note(uint32_t at, uint32_t value)
{
    chip.idle = 0;
    if (chip.count < sizeof chip.write / sizeof *chip.write) chip.write[chip.count++] = (Write){at, value};
}
/** It answers no more: for good, or until the access `revives`. */
static int gone(void)
{
    return chip.dies && chip.accesses >= chip.dies && (!chip.revives || chip.accesses < chip.revives);
}
/** When something is done that takes `usual`: the slow chip needs all but 1 ms of the driver's 100 ms. */
static uint64_t late(uint64_t usual) { return chip.time + (chip.slow ? 99 * Ms : usual); }
static int any_ring(void)
{
    for (unsigned i = 0; i < 32; ++i)
        if ((reg(oIn + 0x20 * i + 8) | reg(oOut + 0x40 * i + 8)) & On) return 1;
    return 0;
}
static int our_rings(void)
{
    const uint64_t in = (uint64_t)reg(oIn + 4) << 32 | reg(oIn), out = (uint64_t)reg(oOut + 4) << 32 | reg(oOut);
    return in == (uint64_t)(uintptr_t)rings.in && out == (uint64_t)(uintptr_t)rings.out &&
           (reg(oIn + 8) & 0x1ff8) == sizeof rings.in / 16 && (reg(oOut + 8) & 0xff8) == sizeof rings.out / 16;
}
/** The settings of a boot. */
static void boot_ends(void)
{
    uint32_t low, high = 0;
    chip.reg[oBoot / 4] = chip.boot_failure ? chip.boot_failure | 1 << 24 : On | 1 << 24;
    if (chip.wants) chip.reg[oAsk / 4] = 1, chip.reg[oBoot / 4] = 1 << 24;
    if (chip.boot_leaves) { /* the ring that the driver uses, and another; the addresses stay in any case */
        for (unsigned i = 0; i < 6; i += 3) chip.reg[(oIn + 0x20 * i + 8) / 4] |= On, chip.reg[(oOut + 0x40 * i + 8) / 4] |= On;
        chip.reg[oStoreIn / 4] |= 1;
        chip.reg[oStoreOut / 4] |= 1;
    }
    if (chip.boot_holds) chip.rings_stuck = 1;
    chip.reg[(oIn + 0xc) / 4] = chip.reg[(oOut + 0xc) / 4] = chip.first;
    chip.reg[(oIn + 0x10) / 4] = chip.reg[(oOut + 0x10) / 4] = 0;
    memcpy(&low, own, 4);
    memcpy(&high, own + 4, 2);
    if (!chip.reg[oMac / 4]) chip.reg[oMac / 4] = low, chip.reg[(oMac + 4) / 4] = high | 0xabcd0000;
    chip.reg[oOptions / 4] = 0x0100ff01; /* its own idea of a link */
    chip.reg[oMode / 4] = 0x30;
    chip.reg[oMtu / 4] = 1518;
    chip.reg[oPolicy / 4] = 0x007c7c7f;
    ++chip.boots;
}
static void clock_moves(void)
{
    if (chip.booted && chip.time >= chip.booted) chip.booted = 0, boot_ends();
}

static uint32_t pci_read(uint32_t at)
{
    ++chip.accesses, ++chip.idle;
    RULE(!(at & 3) && at < 256, "configuration space is read as aligned 32 bits");
    if (gone()) return ~0u;
    RULE(chip.time >= chip.awake, "no access within 10 ms from D3");
    /* The requests that were open when the last ring went off end some time behind that. */
    if (at == pciExpress + 8)
        return (chip.config[at / 4] & ~(1u << 21)) | (chip.pending || chip.time < chip.quiet ? 1u << 21 : 0);
    return chip.config[at / 4];
}
static void pci_write16(uint32_t at, uint32_t value)
{
    const unsigned shift = at & 2 ? 16 : 0;
    uint32_t *to = &chip.config[at / 4];
    const uint32_t old = *to >> shift & 0xffff;
    ++chip.accesses;
    RULE(!(value >> 16), "16 bits for configuration space");
    note(0x20000 + at, value);
    if (gone()) return;
    RULE(chip.time >= chip.awake, "no access within 10 ms from D3");
    switch (at) {
    case 4:
        if (chip.command_stuck) return;
        value &= 0x547;
        if (value & 4 && !(old & 4)) {
            RULE(our_rings() && !any_ring(), "transfers on before the rings are ours, or while a ring runs");
            RULE(chip.forgets, "transfers on while the chip knows places of somebody else");
        }
        break;
    case pciPower + 4:
        if (chip.power_stuck) return;
        if ((old & 3) == 3 && !(value & 3)) {
            chip.awake = chip.time + 10 * Ms;
            chip.config[1] &= ~7u;
            if (chip.loses) chip.config[1] = 0, chip.config[4] = 4, chip.config[5] = 0;
        }
        value = (value & 0x103) | (old & 0x8000 & ~value);
        break;
    case pciMessage + 2: case pciVectors + 2: case pciExpress + 8: break;
    default: RULE(0, "a write to configuration space that the driver has no reason for");
    }
    *to = (*to & ~(0xffffu << shift)) | value << shift;
}

static uint32_t chip_read(uint32_t at)
{
    ++chip.accesses, ++chip.idle;
    chip.time += Us / 2;
    clock_moves();
    RULE(!(at & 3) && at < sizeof chip.reg, "registers are read as aligned 32 bits");
    if (gone()) return ~0u;
    RULE(command() & 2 && !(chip.config[pciPower / 4 + 1] & 3), "a register without memory decoding or outside of D0");
    switch (at) {
    case oBoot:
        if (chip.began && chip.time >= chip.began) chip.began = 0, chip.reg[at / 4] |= 1 << 24;
        break;
    case oAck: return chip.ack_stuck || chip.time < chip.acked;
    case oIrq:
        if (!chip.irq_stuck && chip.time >= chip.irq) chip.reg[at / 4] &= ~On;
        break;
    case oSemaphore: /* o:3955 */
        if (!chip.granted) chip.granted = late(0);
        return chip.held || chip.time < chip.granted ? 0 : (chip.held = 1);
    case oForgot: return !chip.forget_stuck && chip.time >= chip.forgot;
    case oTurn: { /* o:1947: now and then the window changes while somebody reads it */
        if (chip.slow) { /* each word has to be waited for; then two equal readings, with the word between them */
            if (!chip.whole) chip.whole = late(0);
            if (chip.time < chip.whole) return 0x00070006;
            if (!(++chip.turns & 1)) chip.whole = 0;
            return 0x00070007;
        }
        const uint32_t turn = ++chip.turns;
        if (chip.turning) return turn;            /* it is never whole */
        if (turn % 7 == 1 || turn % 7 == 2) return 0x00070006; /* the firmware writes, for two readings */
        if (turn % 7 == 3) return 0x00060006;     /* the state before, */
        return 0x00070007;                        /* and this one behind the same reading */
    }
    /* The words of the window as they are while the count moves: only a reading between two equal counts is good. */
    case oVersion: case oInterface: case oLimits:
        return (chip.slow ? !(chip.turns & 1) : chip.turns % 7 - 1 < 3) ? 0xeeeeeeee : reg(at);
    case oLink: {
        uint32_t best = 0;
        const uint32_t speeds = chip.options >> 8 & chip.partner & 0xff;
        /* o:527 and o:2459: bit 0 is 10M, 1 100M, 2 1G, 3 and 4 2.5G, 5 and 6 5G, 7 10G */
        static const uint8_t rate[8] = {1, 2, 3, 4, 4, 5, 5, 6};
        for (unsigned i = 0; i < 8; ++i)
            if (speeds >> i & 1) best = rate[i];
        /* Without a link the last rate may stay: iPXE asks for the state as well (i:207), the BSDs for the rate alone. */
        return chip.cable && chip.options & 1 && best ? best << 4 | 1 << 11 | 1 : 3 << 4;
    }
    default: break;
    }
    return reg(at);
}
static void chip_write(uint32_t at, uint32_t value)
{
    ++chip.accesses;
    RULE(!(at & 3) && at < sizeof chip.reg, "registers are written as aligned 32 bits");
    note(at, value);
    clock_moves();
    if (gone()) {
        chip.unasked |= at == oBoot;
        return;
    }
    RULE(command() & 2 && !(chip.config[pciPower / 4 + 1] & 3), "a register without memory decoding or outside of D0");
    if (at >= oIn && at < oIn + 0x20 * 32 && at % 0x20 == 8 && reg(at) & On && !(value & On)) {
        if (chip.rings_stuck) return;
        chip.quiet = late(300 * Us);
    }
    if (at >= oOut && at < oOut + 0x40 * 32 && at % 0x40 == 8 && reg(at) & On && !(value & On)) chip.quiet = late(300 * Us);
    if ((at == oIn || at == oIn + 4) && value != reg(at)) RULE(!(reg(oIn + 8) & On), "a ring is not moved while it runs");
    if ((at == oOut || at == oOut + 4) && value != reg(at)) RULE(!(reg(oOut + 8) & On), "a ring is not moved while it runs");
    if (at >= oRows) RULE(chip.held && at < oRows + 0x10 * 128, "a row is written only by its owner");
    if (!value && ((chip.keeps & 1 && at == oIn) || (chip.keeps & 2 && at == oIn + 4) || (chip.keeps & 4 && at == oOut) ||
                   (chip.keeps & 8 && at == oOut + 4))) return;
    if (chip.deaf && at == chip.deaf) return;
    switch (at) {
    case oAskClear: if (value & 1) chip.reg[oAsk / 4] &= ~1u; return;
    case oAck: case oAsk: case oForgot: case oLink: case oVersion: case oInterface: case oTurn: case oLimits:
        RULE(0, "a register that belongs to the chip"); return;
    case oBoot:
        RULE(!any_ring() && !(command() & 4), "the chip is started anew only when it is quiet");
        chip.began = chip.booted = 0;
        chip.unasked = 0;
        if (chip.boot_stuck) return;
        chip.reg[at / 4] = value;
        chip.began = chip.time + (chip.slow ? 1990 : 40) * Ms;
        /* longer than iPXE waits, within the BSDs' time; the slow one: just within OpenBSD's 2 s and 20 s */
        if (!chip.boot_endless) chip.booted = chip.time + (chip.slow ? UINT64_C(21980) : 900) * Ms;
        return;
    case oCommit:
        chip.acked = chip.time + (chip.slow ? UINT64_C(9990) : 2) * Ms;
        if (!chip.ack_stuck) chip.options = (reg(oMode) & 15) == 1 ? reg(oOptions) : 0; /* o:2432 */
        return;
    case oIrq: chip.irq = late(100 * Us); break;
    case oSemaphore: if (value == 1) chip.held = 0, chip.granted = 0; return;
    case oForget:
        RULE(!any_ring(), "the chip forgets its places only when every ring is off");
        if ((value ^ reg(at)) & 1) {
            chip.forgot = late(20 * Us);
            if (!chip.forget_stuck) ++chip.forgets, chip.knows = 0;
        }
        break;
    case oIn + 0x10: /* every place that the chip owns now is ready for it */
        if (!(reg(oIn + 8) & On)) break;
        for (uint32_t i = reg(oIn + 0xc); i != value; i = (i + 1) % IpNetPlaces) {
            RULE(rings.in[i].at == (uint64_t)(uintptr_t)rings.get[i] && !rings.in[i].rest, "a tail before its descriptor");
            chip.knows = 1;
        }
        break;
    case oOut + 0x10: /* the chip may fetch every place in front of the tail at once */
        if (!(reg(oOut + 8) & On)) break;
        for (uint32_t i = reg(at); i != value; i = (i + 1) % IpNetPlaces)
            RULE(rings.out[i].at == (uint64_t)(uintptr_t)rings.put[i] && !(rings.out[i].rest >> 20 & 1), "a tail before its frame");
        break;
    case oIn + 0xc: case oOut + 0xc: RULE(0, "a head belongs to the chip"); return;
    default: break;
    }
    chip.reg[at / 4] = value;
}

/* ---- the wire ---- */
/** Which class a frame gets by the table; -1: none (o:2676 to 2687, the tags from o:480 on). */
static int chip_table(const uint8_t *frame)
{
    const int vlan = frame[12] == 0x81 && !frame[13];
    uint32_t tag = 0;
    if (!(reg(oEngine) >> 11 & 1) || reg(oTables) != 0xffff) return -1;
    if (!memcmp(frame, all, 6) && reg(oCast) & 1 && (reg(oCast) >> 12 & 7) == 1 && reg(oCast) >> 16) tag |= reg(oCastTag) & 0x3f;
    for (unsigned i = 0; i < 34; ++i) {
        const uint32_t low = reg(oOwnLow + 8 * i), high = reg(oOwnHigh + 8 * i);
        const uint8_t entry[6] = {(uint8_t)(high >> 8), (uint8_t)high, (uint8_t)(low >> 24), (uint8_t)(low >> 16),
                                  (uint8_t)(low >> 8), (uint8_t)low};
        if (high & On && (high >> 16 & 7) == 1 && !memcmp(entry, frame, 6)) tag |= high >> 22 & 15;
    }
    if (*frame & 1 && ((reg(oMultiMask) >> 14 & 1) || reg(oMulti) & On)) tag |= 0x40;
    if (!vlan && (reg(oVlan) >> 2 & 1) && (reg(oVlan) >> 3 & 7) == 1) tag |= 0x4000;
    if (vlan) tag |= (uint32_t)frame[14] >> 5 << 29;
    for (uint32_t row = reg(oLimits) >> 16 & 0xff, i = row * 8; i < 128; ++i) {
        const uint32_t *r = &chip.reg[(oRows + 0x10 * i) / 4];
        if (!(r[2] & 1) || (tag & r[1]) != r[0]) continue;
        if (!(r[2] >> 8 & 7)) return -1;
        RULE(r[2] >> 7 & 1, "a class, not a ring");
        return (int)(r[2] >> 2 & 31);
    }
    return -1;
}
/** Put a frame into the next place. @param status done 1, end 2, error of the MAC 4; @param torn an error of the transfer. */
static int chip_place(const uint8_t *frame, uint32_t bytes, uint32_t status, int torn)
{
    const uint32_t head = reg(oIn + 0xc);
    if (!(command() & 4) || !(reg(oIn + 8) & On) || !(reg(oStoreIn) & 1)) return 0;
    if (head == reg(oIn + 0x10)) return 0; /* no place */
    IpNetPlace *place = &rings.in[head];
    RULE(place->at == (uint64_t)(uintptr_t)rings.get[head] && !place->rest, "an address outside of the caller's memory");
    RULE((reg(oIn + 0x18) & 15) * 1024 == IpNetBuffer && !(reg(oIn + 0x18) & 0xff0) && !(reg(oIn + 8) & 0x32000000),
         "2048 bytes a place, and no header apart");
    memcpy(rings.get[head], frame, bytes < IpNetBuffer ? bytes : IpNetBuffer);
    place->at = UINT64_C(0x5a5a5a5a00000000) | (torn ? 1 << 12 : 0) | 7;
    place->rest = UINT64_C(0x1234) << 48 | (uint64_t)((head + 1) % IpNetPlaces) << 32 | bytes << 16 | status | 0x20;
    chip.reg[(oIn + 0xc) / 4] = (head + 1) % IpNetPlaces;
    return 1;
}
/** A frame comes from the cable. @return 1: it was put into the ring. */
static int chip_hears(const uint8_t *frame, uint32_t bytes, int bad)
{
    if (!chip.cable || !(chip.options & 1) || chip_table(frame) != 0) return 0;
    for (unsigned i = 0; i < 64; ++i) RULE(!reg(oTarget + 4 * i), "every hash of class 0 leads to ring 0");
    if (reg(oStoreIn) >> 8 & 1 && reg(oSpread)) return 0;
    return chip_place(frame, bytes, bad ? 7 : 3, 0);
}
/** The chip fetches up to `most` frames of the sending ring (o:3376 to 3416). */
static void chip_sends(unsigned most)
{
    if (!chip.cable || !(chip.options & 1) || !(reg(oStoreOut) & 1) || !(reg(oOut + 8) & On)) return;
    for (; most && reg(oOut + 0xc) != reg(oOut + 0x10); --most) {
        const uint32_t head = reg(oOut + 0xc), one = (uint32_t)rings.out[head].rest, two = (uint32_t)(rings.out[head].rest >> 32);
        const uint32_t bytes = one >> 4 & 0xffff;
        RULE(command() & 4, "a transfer without bus mastering");
        RULE((one & 0x0ff0000f) == (1 | 1 << 21 | 1 << 23 | 1 << 27), "a frame, its end, a check sequence, write back, not done");
        RULE(two >> 14 == bytes && !(two & 0x3fff), "the length of the whole frame, and no context");
        RULE(rings.out[head].at == (uint64_t)(uintptr_t)rings.put[head], "an address outside of the caller's memory");
        RULE(bytes >= 60 && bytes <= IpNetFrame, "a length that the chip may not get");
        if (chip.wires < Wires && bytes <= Most) {
            memcpy(chip.wire[chip.wires], rings.put[head], bytes);
            chip.wire_bytes[chip.wires++] = bytes;
        }
        rings.out[head].rest |= 1 << 20;
        chip.reg[(oOut + 0xc) / 4] = (head + 1) % IpNetPlaces;
    }
}

/* ---- the tests ---- */
/** A chip as a firmware's driver may leave it: it runs, with rings of its own. */
static void left_by_firmware(void)
{
    memset(&chip, 0, sizeof chip);
    memset(&rings, 0xa5, sizeof rings);
    chip.config[0] = 0x04c01d6a;
    chip.config[1] = 0x00100147;
    chip.config[4] = (uint32_t)(Bar & 0xffffffff) | 0xc; /* 64 bits, prefetchable */
    chip.config[5] = (uint32_t)(Bar >> 32);
    chip.config[0x34 / 4] = pciPower;
    chip.config[pciPower / 4] = 0x0003 << 16 | pciMessage << 8 | 1;
    chip.config[pciPower / 4 + 1] = 0x8100;
    chip.config[pciMessage / 4] = 0x0081u << 16 | pciExpress << 8 | 5;
    chip.config[pciExpress / 4] = 0x0002 << 16 | pciVectors << 8 | 0x10;
    chip.config[pciExpress / 4 + 2] = 0x2810 | 0x000f; /* No Snoop, Relaxed Ordering, errors, 512 bytes a request */
    chip.config[pciVectors / 4] = 0x801fu << 16 | 0x11;
    chip.cable = 1;
    chip.partner = 0xff;
    chip.reg[oBoot / 4] = On | 1 << 24;
    chip.reg[oStoreIn / 4] = 0x111;
    chip.reg[oStoreOut / 4] = 0x25;
    for (unsigned i = 0; i < 32; ++i) {
        chip.reg[(oIn + 0x20 * i) / 4] = chip.reg[(oOut + 0x40 * i) / 4] = 0x1000 * (i + 1);
        chip.reg[(oIn + 0x20 * i + 8) / 4] = On | 0x30000200;
        chip.reg[(oOut + 0x40 * i + 8) / 4] = On | 0x200;
    }
    for (unsigned i = 0; i < 34; ++i) chip.reg[(oOwnHigh + 8 * i) / 4] = On | 1 << 22 | 1 << 16 | other[0] << 8 | other[1];
    chip.reg[(oOwnLow + 8 * 5) / 4] = 0x22334456; /* `other` */
    for (unsigned i = 0; i < 64; ++i) chip.reg[oTarget / 4 + i] = i;
    for (unsigned i = 0; i < 512; ++i) chip.reg[oRows / 4 + i] = 0;
    chip.reg[oMulti / 4] = On;
    chip.reg[oMultiMask / 4] = 1 << 14;
    chip.reg[oCast / 4] = 8;
    chip.reg[oSpread / 4] = 0xb3333333;
    chip.reg[oVersion / 4] = 0x002a0301;
    chip.reg[oInterface / 4] = 0x51;
    chip.reg[oLimits / 4] = 0x00080000 | 0x1234; /* the first row of the host is 64 */
    chip.reg[oForget / 4] = 1;
}
static const char *start(IpNet *n) { return ip_net_start(n, 0xe0100000, Bar, &rings, &clock); }
/** A start that has to succeed. Without one there are no rings, and nothing behind it could be tried. */
static void started(IpNet *n)
{
    const char *why = start(n);
    if (!why) return;
    printf("line %d: failed: the start says %s\n", __LINE__, why);
    exit(1);
}
static void good_start(IpNet *n)
{
    left_by_firmware();
    started(n);
}
static int same(const char *a, const char *b) { return a && b ? !strcmp(a, b) : a == b; }
/** Behind a stop that has said yes the chip can reach nobody's memory, and does not have the address of ours. */
static void silent(void)
{
    CHECK(!any_ring() && !(command() & 4) && !chip.knows && chip.time >= chip.quiet);
    CHECK(!(reg(oStoreIn) & 1) && !(reg(oStoreOut) & 1));
    if (last(oIn)) CHECK(!reg(oIn) && !reg(oIn + 4) && !reg(oOut) && !reg(oOut + 4));
}
/** The units of ip_clock.h, 100 ns, that have passed since then. */
static uint64_t since(uint64_t then) { return (chip.time - then) / 100; }
/** A frame whose bytes depend on its number. */
static uint8_t *made(uint8_t *frame, const uint8_t *to, uint32_t bytes, uint32_t number)
{
    for (uint32_t i = 0; i < bytes; ++i) frame[i] = (uint8_t)(number * 7 + i + (i >> 8));
    memcpy(frame, to, 6);
    frame[12] = 8;
    frame[13] = 0;
    return frame;
}

static void test_start(void)
{
    IpNet n;
    good_start(&n);
    CHECK(chip.count < sizeof chip.write / sizeof *chip.write); /* the whole start is in the log */
    CHECK(chip.boots == 1 && chip.forgets == 1);
    CHECK(!memcmp(n.mac, own, 6));
    CHECK(command() == (0x406 | 0x140));
    CHECK(chip.config[pciMessage / 4] >> 16 == 0x80 && chip.config[pciVectors / 4] >> 16 == 0x1f);
    CHECK((chip.config[pciExpress / 4 + 2] & 0xffff) == 0x200f); /* the size of a request stays */
    CHECK(reg(oIrqMaskClear) == ~0u && !(reg(oIrq) & On));
    /* o:2324, 2432, 2438, and what the policy means at o:2327 */
    CHECK(reg(oMtu) >= IpNetFrame + 4 && (reg(oMode) & 15) == 1 && (reg(oMode) & 0x30) == 0x30);
    CHECK(reg(oPolicy) == 0x00818180);
    CHECK(chip.options == (0x0000ff01 | 1u << 27));
    /* o:2853 to 2872 */
    CHECK(reg(oStoreInSize) == 192 && reg(oStoreInMarks) == (4055u << 16 | 3072));
    CHECK(reg(oStoreOutSize) == 128 && reg(oStoreOutMarks) == (2703u << 16 | 2048));
    CHECK((reg(oStoreOut) & 0x325) == 0x305 && (reg(oStoreIn) & 0x131) == 1);
    CHECK(reg(0x7110) == 0xfff00640 && reg(0x7210) == 0x0050001e && reg(0x7310) == 0xa); /* o:2826 */
    CHECK(reg(0x799c) == 0 && reg(0x79a4) == 0x01010101 && reg(0x79b8) == 0x03030303);   /* o:2886 */
    CHECK(reg(0x5900) == 0 && reg(0x5904) == 0x11111111 && reg(0x590c) == 0x33333333);   /* o:2895 */
    CHECK(!reg(oPriority) && (reg(0x7a1c) & 0xff00) == 0x100);                          /* o:2876, 2526 */
    CHECK(!reg(0x5580) && !reg(0x7800)); /* the chip checks and writes no sums */
    /* the order: silence, boot, addresses, transfers, rings, link */
    CHECK(first(oIrqMaskClear) < first(oBoot) && last(oForget) < first(oIn) && first(oBoot) < first(oCommit));
    CHECK(last(0x20004) > last(oIn + 4) && last(0x20004) > last(oOut + 4));
    CHECK(last(0x20004) < last(oIn + 8) && last(oIn + 8) < last(oIn + 0x10) && last(oOut + 8) > last(0x20004));
    CHECK(last(oIn + 0x10) < last(oOptions) && last(oOptions) < last(oCommit) && last(oCommit) == chip.count);
    CHECK(!ip_net_stop(&n));
    silent();
    CHECK(chip.boots == 2 && !chip.options);

    left_by_firmware(); /* from D3 */
    chip.config[pciPower / 4 + 1] = 0x8103;
    CHECK(!start(&n) && !ip_net_stop(&n));
    left_by_firmware(); /* nobody had started it */
    chip.config[1] = 0x00100000;
    CHECK(!start(&n) && !ip_net_stop(&n));
    left_by_firmware(); /* an old request for firmware, from before this boot */
    chip.reg[oAsk / 4] = 1;
    CHECK(!start(&n) && !ip_net_stop(&n));
    left_by_firmware(); /* its boot switches something on again: the one of the start, and the one of the stop */
    chip.boot_leaves = 1;
    CHECK(!start(&n) && !ip_net_stop(&n) && chip.boots == 2 && !n.boot);
    silent();
    left_by_firmware(); /* the older interface, and the versions of the logic of o:2529 */
    chip.reg[oInterface / 4] = 0x50;
    chip.reg[0xf4 / 4] = 0x01008502;
    CHECK(!start(&n) && (reg(0x7a1c) & 0xff00) == 0x200 && !ip_net_stop(&n));
    left_by_firmware();
    chip.reg[0xf4 / 4] = 0x01008501;
    CHECK(!start(&n) && (reg(0x7a1c) & 0xff00) == 0x400 && !ip_net_stop(&n));
}

/** A chip that is just in time everywhere, and whose boots leave rings on, so that every wait is needed: how long the
 * caller stands still. A bound that leaves out one wait of IpNetMost or longer would be too short. */
static void test_time(void)
{
    IpNet n;
    left_by_firmware();
    chip.slow = chip.boot_leaves = 1;
    chip.config[pciPower / 4 + 1] = 0x8103;
    uint64_t then = chip.time;
    CHECK(!start(&n));
    CHECK(since(then) <= IpNetStartMost && since(then) + IpNetMost > IpNetStartMost);
    then = chip.time;
    CHECK(!ip_net_stop(&n) && !n.boot);
    CHECK(since(then) <= IpNetStopMost && since(then) + IpNetMost > IpNetStopMost);
    silent();
}

/** A stop between two starts is what the driver asks for: then the second one is like the first. */
static void test_again(void)
{
    IpNet n;
    uint8_t frame[Most];
    uint32_t bytes = 0;
    good_start(&n);
    for (unsigned round = 1; round < 4; ++round) {
        CHECK(chip_hears(made(frame, own, 80, round), 80, 0));
        const uint8_t *got = ip_net_take(&n, &bytes);
        CHECK(got && bytes == 80 && !memcmp(got, frame, 80));
        CHECK(!ip_net_stop(&n) && chip.boots == 2 * round);
        silent();
        /* a start that fails behind it leaves nothing of ours either */
        chip.boot_stuck = 1;
        chip.reg[oBoot / 4] = 0;
        CHECK(same(start(&n), "NET RESET") && same(n.boot, "NET RESET") && !ip_net_stop(&n));
        silent();
        chip.boot_stuck = 0;
        started(&n);
    }
    CHECK(!ip_net_stop(&n));
    silent();
}

static void test_link(void)
{
    /* what the other end can do, as bits of the options, and the speed of o:2459 */
    static const struct { uint32_t id, partner, speed; } way[] = {
        {0x04c0, 0xff, 10000}, {0x14c0, 0x80, 10000}, {0x34c0, 0x67, 5000}, {0x94c0, 0x1f, 2500}, {0x04c0, 0x07, 1000},
        {0x04c0, 0x03, 100}, {0x04c0, 0x01, 10}, {0x93c0, 0xff, 5000}, {0x12c0, 0xff, 2500}, {0x11c0, 0xff, 1000},
        {0x11c0, 0x80, 0}};
    IpNet n;
    for (unsigned i = 0; i < sizeof way / sizeof *way; ++i) {
        left_by_firmware();
        chip.config[0] = way[i].id << 16 | 0x1d6a;
        chip.partner = way[i].partner;
        CHECK(!start(&n));
        CHECK(ip_net_speed(&n) == way[i].speed && ip_net_up(&n) == (way[i].speed != 0));
        CHECK(!ip_net_stop(&n));
    }
    good_start(&n);
    chip.cable = 0; /* down: a frame waits, */
    CHECK(!ip_net_up(&n) && !ip_net_speed(&n));
    memset(ip_net_room(&n), 1, 100);
    ip_net_send(&n, 100);
    chip_sends(9);
    CHECK(!ip_net_idle(&n) && !chip.wires);
    chip.cable = 1; /* and up again */
    CHECK(ip_net_up(&n));
    chip_sends(9);
    CHECK(ip_net_idle(&n) && chip.wires == 1);
    chip.dies = 1;
    CHECK(!ip_net_up(&n));

    good_start(&n);
    chip.cable = 0;
    memset(ip_net_room(&n), 1, 100);
    ip_net_send(&n, 100);
    chip_sends(9);
    CHECK(!ip_net_idle(&n));
    const uint64_t then = chip.time;
    CHECK(!ip_net_stop(&n) && !chip.wires); /* and the stop does not: it takes the time of the boot, 900 ms here */
    CHECK(since(then) < 10000000); /* 1 s */
    silent();
}

static void test_filter(void)
{
    IpNet n;
    uint8_t frame[Most];
    uint32_t bytes = 0;
    good_start(&n);
    CHECK(!chip_hears(made(frame, other, 60, 1), 60, 0));
    CHECK(!chip_hears(made(frame, many, 60, 2), 60, 0));
    made(frame, own, 60, 3);
    frame[12] = 0x81; /* with a VLAN tag, of priority 5 */
    frame[14] = 0xa0;
    CHECK(!chip_hears(frame, 60, 0));
    CHECK(!ip_net_take(&n, &bytes));
    CHECK(chip_hears(made(frame, all, 60, 5), 60, 0));
    const uint8_t *got = ip_net_take(&n, &bytes);
    CHECK(got && bytes == 60 && !memcmp(got, frame, 60));
    ip_net_taken(&n);
    CHECK(chip_hears(made(frame, own, 60, 6), 60, 0));
    got = ip_net_take(&n, &bytes);
    CHECK(got && bytes == 60 && !memcmp(got, frame, 60));
    CHECK(!ip_net_stop(&n));
}

static void test_receive(void)
{
    IpNet n;
    uint8_t frame[Most];
    uint32_t bytes = 0;
    good_start(&n);
    CHECK(!ip_net_take(&n, &bytes));
    for (uint32_t size = 60; size <= IpNetFrame; ++size) { /* every size, many times around the ring */
        CHECK(chip_hears(made(frame, own, size, size), size, 0));
        const uint8_t *got = ip_net_take(&n, &bytes);
        CHECK(got && bytes == size && !memcmp(got, frame, size));
        if (!got) return;
        ip_net_taken(&n);
        CHECK(!ip_net_take(&n, &bytes));
    }
    for (unsigned round = 0; round < 3; ++round) { /* a full ring: one place is the chip's no more, and nothing is lost but that */
        unsigned put = 0, took = 0;
        while (put < 1000 && chip_hears(made(frame, own, 100, put), 100, 0)) ++put;
        CHECK(put == IpNetPlaces - 1);
        for (const uint8_t *got; (got = ip_net_take(&n, &bytes)) != 0; ++took) {
            CHECK(bytes == 100 && !memcmp(got, made(frame, own, 100, took), 100));
            ip_net_taken(&n);
        }
        CHECK(took == put);
        CHECK(chip_hears(made(frame, own, 70, 1), 70, 0) && ip_net_take(&n, &bytes)); /* so that the rounds begin elsewhere */
        ip_net_taken(&n);
    }
    CHECK(!n.errors && !n.spans && !n.lengths);

    /* wrong descriptors: each is dropped and counted, and the good one behind them comes */
    made(frame, own, 200, 9);
    CHECK(chip_hears(frame, 200, 1) && chip_place(frame, 200, 3, 1));                  /* of the MAC, of the transfer */
    CHECK(chip_place(frame, 0, 3, 0) && chip_place(frame, IpNetFrame + 1, 3, 0));      /* empty, too long */
    CHECK(chip_place(frame, 0xffff, 3, 0));
    CHECK(chip_place(frame, 2048, 1, 0) && chip_place(frame, 2048, 1, 0) && chip_place(frame, 200, 3, 0)); /* over three */
    CHECK(chip_place(frame, 200, 3, 0));
    const uint8_t *got = ip_net_take(&n, &bytes);
    CHECK(got && bytes == 200 && !memcmp(got, frame, 200));
    CHECK(n.errors == 2 && n.lengths == 3 && n.spans == 1);
    ip_net_taken(&n);
    for (unsigned i = 0; i < 1000 && chip_place(frame, 200, 7, 0); ++i) {} /* nothing but bad ones: it comes back */
    CHECK(!ip_net_take(&n, &bytes) && n.errors == 2 + IpNetPlaces - 1);
    CHECK(!ip_net_stop(&n));
    silent();
}

/** Whoever can write to the rings can change a descriptor at any moment. What comes out is the length that was judged:
 * the word is read once, and what a device writes there behind that does not count. */
static uint32_t word; /* its place in the pages */
static uint64_t later;
static void changes(void) { if (watch.at == word) memcpy(ring_ + word, &later, sizeof later); }
static void test_one_read(void)
{
    static const uint64_t then[] = {0xffff0003, 3, 60 << 16 | 1, 60 << 16 | 7, 0}; /* too long, empty, no end, bad, none */
    IpNet n;
    uint8_t frame[Most];
    for (unsigned i = 0; i < sizeof then / sizeof *then; ++i) {
        uint32_t bytes = 0;
        good_start(&n);
        CHECK(chip_hears(made(frame, own, 60, i), 60, 0));
        word = (uint32_t)((uint8_t *)&rings.in[n.in].rest - ring_);
        later = then[i];
        ring_watch(changes);
        const uint8_t *got = ip_net_take(&n, &bytes);
        ring_rest();
        CHECK(watch.read[word] == 1 && rings.in[n.in].rest == later); /* the device had its turn */
        CHECK(got == rings.get[n.in] && bytes == 60 && !n.errors && !n.spans && !n.lengths);
        CHECK(!ip_net_stop(&n));
    }
}

static void test_send(void)
{
    IpNet n;
    uint8_t frame[Most];
    good_start(&n);
    CHECK(ip_net_idle(&n));
    for (uint32_t size = IpNetLeast; size <= IpNetFrame; ++size) {
        uint8_t *room = ip_net_room(&n);
        CHECK(room && room == ip_net_room(&n));
        if (!room) return;
        memset(room, 0xee, IpNetBuffer); /* an older frame */
        memcpy(room, made(frame, other, size, size), size);
        chip.wires = 0;
        ip_net_send(&n, size);
        CHECK(!ip_net_idle(&n));
        chip_sends(9);
        CHECK(ip_net_idle(&n) && chip.wires == 1 && chip.wire_bytes[0] == (size < 60 ? 60 : size));
        CHECK(!memcmp(chip.wire[0], frame, size));
        for (uint32_t i = size; i < 60; ++i) CHECK(!chip.wire[0][i]);
    }
    chip.wires = 0; /* lengths that are not sent */
    (void)ip_net_room(&n);
    ip_net_send(&n, IpNetLeast - 1);
    ip_net_send(&n, IpNetFrame + 1);
    chip_sends(9);
    CHECK(ip_net_idle(&n) && !chip.wires);
    for (unsigned round = 0; round < 3; ++round) { /* a full ring, emptied in parts */
        unsigned put = 0;
        chip.wires = 0;
        for (uint8_t *room; put < 1000 && (room = ip_net_room(&n)) != 0; ++put) {
            memcpy(room, made(frame, other, 300, put), 300);
            ip_net_send(&n, 300);
        }
        CHECK(put == IpNetPlaces - 1);
        if (put >= Wires) return; /* the model keeps no more frames */
        chip_sends(1);
        CHECK(!ip_net_idle(&n) && ip_net_room(&n));
        memcpy(ip_net_room(&n), made(frame, other, 300, put), 300);
        ip_net_send(&n, 300);
        CHECK(!ip_net_room(&n));
        chip_sends(IpNetPlaces);
        CHECK(ip_net_idle(&n) && chip.wires == put + 1);
        for (unsigned i = 0; i <= put; ++i) CHECK(!memcmp(chip.wire[i], made(frame, other, 300, i), 300));
    }
    CHECK(!ip_net_stop(&n));
}

/** Rings whose heads do not stand at 0 behind the boot: o:3001 and 3051 read them. */
static void test_heads(void)
{
    IpNet n;
    uint8_t frame[Most];
    uint32_t bytes = 0;
    left_by_firmware();
    chip.first = 61;
    started(&n);
    chip_sends(9);
    CHECK(!chip.wires); /* nothing was given */
    for (unsigned i = 0; i < 2 * IpNetPlaces; ++i) {
        CHECK(chip_hears(made(frame, own, 90, i), 90, 0));
        const uint8_t *got = ip_net_take(&n, &bytes);
        CHECK(got && bytes == 90 && !memcmp(got, frame, 90));
        if (!got) return;
        chip.wires = 0;
        memcpy(ip_net_room(&n), got, 90);
        ip_net_taken(&n);
        ip_net_send(&n, 90);
        chip_sends(1);
        CHECK(ip_net_idle(&n) && chip.wires == 1 && !memcmp(chip.wire[0], frame, 90));
    }
    CHECK(!ip_net_stop(&n));
    left_by_firmware();
    chip.first = IpNetPlaces;
    CHECK(same(start(&n), "NET RING HEAD") && chip.boots == 1 && chip.forgets == 1);
    /* No ring was on, but the chip has our addresses: the whole stop. */
    CHECK(!ip_net_stop(&n) && chip.boots == 2 && chip.forgets == 2);
    silent();
}

/** Each refusal, and what the stop says behind it. */
static void refuse(const char *why, const char *left, int line)
{
    IpNet n;
    const char *said = start(&n);
    if (!same(said, why)) printf("line %d: failed: the start says %s and not %s\n", line, said ? said : "yes", why), failed = 1;
    const char *said_left = ip_net_stop(&n);
    if (!same(said_left, left)) printf("line %d: failed: the stop says %s\n", line, said_left ? said_left : "yes"), failed = 1;
    const unsigned accesses = chip.accesses;
    CHECK(same(ip_net_stop(&n), left) && chip.accesses == accesses);
    /* A refusal in front of the first register leaves the chip as it was found; behind it, it is silent. If it had a
     * setting of ours, it has those of a boot again. */
    if (!left) CHECK(!(command() & 4) || !first(oIrqMaskClear));
    if (!left && first(oMode)) CHECK(chip.boots == 2 && !n.boot && reg(oMode) == 0x30 && reg(oMtu) == 1518);
}
#define REFUSED(change, why, left) do { left_by_firmware(); change; refuse(why, left, __LINE__); } while (0)
static void test_refusals(void)
{
    IpNet n;
    static const uint16_t old[] = {0x0001, 0xd100, 0xd107, 0xd108, 0xd109, 0x00b1, 0x07b1, 0x08b1, 0x09b1, 0x11b1, 0x12b1,
                                   0x80b1, 0x87b1, 0x88b1, 0x89b1, 0x91b1, 0x92b1}; /* o:1060 to 1107, and iPXE's 0001 */
    for (unsigned i = 0; i < sizeof old / sizeof *old; ++i) {
        REFUSED(chip.config[0] = (uint32_t)old[i] << 16 | 0x1d6a, "NET FIRST GENERATION", 0);
        CHECK(!chip.count);
    }
    static const uint32_t strange[] = {0x00c01d6a, 0x03c01d6a, 0x04c11d6a, 0x04c08086, 0x10d38086, ~0u};
    for (unsigned i = 0; i < sizeof strange / sizeof *strange; ++i) {
        REFUSED(chip.config[0] = strange[i], "NET CARD", 0);
        CHECK(!chip.count);
    }
    REFUSED(chip.power_stuck = 1; chip.config[pciPower / 4 + 1] = 3, "NET POWER", 0);
    REFUSED(chip.config[pciPower / 4 + 1] = 3; chip.loses = 1, "NET BAR", 0);
    REFUSED(chip.config[4] |= 1, "NET BAR", 0);
    REFUSED(chip.config[5] = 0, "NET BAR", 0);
    REFUSED(chip.config[pciMessage / 4] &= 0xffff00ff, "NET EXPRESS", 0);
    REFUSED(chip.command_stuck = 1, "NET COMMAND", 0);
    REFUSED(chip.rings_stuck = 1, "NET RINGS ON", "NET RINGS ON");
    REFUSED(chip.pending = 1, "NET PENDING", "NET PENDING");
    /* the reset that does not end, in both of its halves, and the firmware that fails or is not there */
    REFUSED(chip.boot_stuck = 1; chip.reg[oBoot / 4] = 0, "NET RESET", 0);
    REFUSED(chip.boot_endless = 1, "NET FIRMWARE TIME", 0);
    for (unsigned i = 27; i < 30; ++i) REFUSED(chip.boot_failure = 1u << i, "NET FIRMWARE FAILED", 0);
    REFUSED(chip.boot_failure = On | 1 << 27, "NET FIRMWARE FAILED", 0);
    REFUSED(chip.wants = 1, "LINK WANTS FIRMWARE", 0);
    REFUSED(chip.irq_stuck = 1, "NET INTERRUPTS", 0);
    REFUSED(chip.forget_stuck = 1, "NET CACHE", 0);
    REFUSED(chip.turning = 1, "NET WINDOW", 0);
    REFUSED(chip.reg[oVersion / 4] = 0, "NET VERSION", 0);
    REFUSED(chip.reg[oVersion / 4] = ~0u, "NET VERSION", 0);
    REFUSED(chip.reg[oInterface / 4] = 2, "NET INTERFACE", 0);
    REFUSED(chip.reg[oLimits / 4] = 0x00090000, "NET FILTER BASE", 0);
    REFUSED(chip.ack_stuck = 1, "NET SETTINGS", 0);
    REFUSED(chip.reg[oMac / 4] = 0x44332201, "NET ADDRESS", 0); /* a group's */
    REFUSED(chip.reg[oMac / 4] = 0x44000000, "NET ADDRESS", 0);
    REFUSED(chip.held = 1, "NET TABLE OWNER", 0);
    /* what the rings got does not stay: no transfer goes on, and an address that cannot be taken away is no yes */
    for (unsigned i = 0; i < 8; i += 4) {
        REFUSED(chip.deaf = oIn + i, "NET RING ADDRESS", i ? 0 : "NET RING ADDRESS");
        REFUSED(chip.deaf = oOut + i, "NET RING ADDRESS", i ? 0 : "NET RING ADDRESS");
    }
    REFUSED(chip.deaf = oIn + 0x18, "NET RING SIZE", 0);
    REFUSED(chip.deaf = oIn + 0x18; chip.reg[(oIn + 0x18) / 4] = 0x12, "NET RING SIZE", 0); /* 18 KB by fi:239 */
    left_by_firmware();
    CHECK(same(ip_net_start(&n, 0xe0100000, Bar, (IpNetRings *)((uint8_t *)&rings + 16), &clock), "NET RINGS") && !ip_net_stop(&n));
    CHECK(same(ip_net_start(&n, 0xe0100000, 0, &rings, &clock), "NET BAR") && !ip_net_stop(&n));
    CHECK(same(ip_net_start(&n, 0xe0100000, Bar + 0x1000, &rings, &clock), "NET BAR") && !ip_net_stop(&n));
}

/** The chip refuses or is gone at the stop: the memory stays the chip's. */
static void test_stop(void)
{
    IpNet n;
    uint32_t bytes = 0;
#define LEFT(change, why) do { \
        good_start(&n); change; \
        CHECK(same(ip_net_stop(&n), why)); \
        CHECK(same(ip_net_stop(&n), why)); \
    } while (0)
    LEFT(chip.pending = 1, "NET PENDING");
    CHECK(chip.boots == 1 && same(n.boot, "NOT STARTED"));
    LEFT(chip.rings_stuck = 1, "NET RINGS ON");
    LEFT(chip.command_stuck = 1, "NET COMMAND");
    LEFT(chip.forget_stuck = 1, "NET CACHE");
    LEFT(chip.dies = 1, "NET NO ANSWER");
    CHECK(same(n.boot, "NET NO ANSWER"));
    LEFT(chip.boot_leaves = chip.boot_holds = 1, "NET RINGS ON"); /* only behind the boot of the stop */
    CHECK(chip.boots == 2 && !n.boot);
    for (unsigned i = 0; i < 4; ++i) LEFT(chip.keeps = 1u << i, "NET RING ADDRESS");
    /* its firmware is dead, and the memory is ours all the same */
    LEFT(chip.ack_stuck = 1, 0);
    CHECK(!n.boot);
    silent();
    LEFT(chip.boot_stuck = 1; chip.reg[oBoot / 4] = 0, 0);
    CHECK(same(n.boot, "NET RESET"));
    silent();
    LEFT(chip.boot_failure = 1u << 28, 0);
    CHECK(same(n.boot, "NET FIRMWARE FAILED"));
    silent();
    /* a chip that stops while it runs gives no frame and takes none, and nobody waits for it */
    good_start(&n);
    chip.dies = 1;
    CHECK(!ip_net_take(&n, &bytes) && !ip_net_up(&n));
    unsigned put = 0;
    while (ip_net_room(&n) && put < 1000) ip_net_send(&n, 60), ++put;
    CHECK(put == IpNetPlaces - 1 && !ip_net_idle(&n));
}

/** A ring runs that is not ours, or places of another size. */
static int strange_ring(void)
{
    const uint64_t in = (uint64_t)reg(oIn + 4) << 32 | reg(oIn), out = (uint64_t)reg(oOut + 4) << 32 | reg(oOut);
    for (unsigned i = 1; i < 32; ++i)
        if ((reg(oIn + 0x20 * i + 8) | reg(oOut + 0x40 * i + 8)) & On) return 1;
    return (reg(oIn + 8) & On && (in != (uint64_t)(uintptr_t)rings.in || (reg(oIn + 8) & 0x1ff8) != sizeof rings.in / 16 ||
                                 (reg(oIn + 0x18) & 0x1f) * 1024 != IpNetBuffer)) ||
           (reg(oOut + 8) & On && (out != (uint64_t)(uintptr_t)rings.out || (reg(oOut + 8) & 0x1ff8) != sizeof rings.out / 16));
}
/** The chip is silent from each access of a start and a stop on, for good or for a while; then what was written in
 * between is lost, and it answers again. A start that says yes all the same has a chip behind it that knows our memory
 * and no other. A stop that says yes has no ring, no transfer and none of our addresses in the chip, and if it says
 * that the firmware was started anew, none of our settings: but for a boot whose request was lost, see ip_net_boot().
 * And every wait has an end. */
static void test_silence(void)
{
    static const unsigned whiles[] = {0, 1, 2, 4, 16, 300};
    IpNet n;
    good_start(&n);
    const unsigned starts = chip.accesses;
    CHECK(!ip_net_stop(&n));
    const unsigned most = chip.accesses;
    CHECK(starts > 500 && most - starts > 500);
    for (unsigned at = 1; at <= most && !failed; ++at)
        for (unsigned i = 0; i < sizeof whiles / sizeof *whiles; ++i) {
            const char *what = 0;
            left_by_firmware();
            chip.dies = at;
            chip.revives = whiles[i] ? at + whiles[i] : 0;
            if (!start(&n)) {
                if (at <= starts && !whiles[i]) what = "the start says yes without a chip";
                else if (command() & 4 && strange_ring()) what = "a ring that is not ours runs behind a start";
            }
            if (!ip_net_stop(&n)) {
                if (!whiles[i] && first(oIn)) what = "the memory is free without a chip";
                if (first(oIrqMaskClear) && (any_ring() || command() & 4)) what = "a transfer is on behind a stop";
                if (first(oIn) && (reg(oIn) || reg(oIn + 4) || reg(oOut) || reg(oOut + 4))) what = "an address stays";
                if (!n.boot && !chip.unasked && first(oMode) &&
                    ((reg(oMode) & 15) == 1 || reg(oMtu) == 2048 + 14 || reg(oPolicy) != 0x007c7c7f)) what = "a setting stays";
            }
            if (chip.time >= UINT64_C(80) * 1000 * Ms) what = "a wait without an end";
            if (!what) continue;
            printf("line %d: failed: %s: silent at access %u of %u and %u, for %u\n", __LINE__, what, at, starts, most, whiles[i]);
            failed = 1;
        }
}

int main(void)
{
    ring_new(&rings);
    test_start();
    test_time();
    test_again();
    test_link();
    test_filter();
    test_receive();
    test_one_read();
    test_send();
    test_heads();
    test_refusals();
    test_stop();
    test_silence();
    if (!failed) printf("ip_net_aqtion_test: all checks passed\n");
    return failed;
}
