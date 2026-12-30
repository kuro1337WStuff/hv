/** @file Host test of firmware/ip_net_82574.h against a model of the chip: its registers, its configuration
 * space, its two rings and a clock. The model is made from the pages that the header names. Where they leave
 * a value open behind a reset, it takes the one that does harm. It refuses what the data sheet forbids: an
 * access too early behind a reset, a ring moved while it runs, an address that is not in the caller's memory,
 * a tail before its descriptor, transfers cut off before the chip has said that none is open.
 * Kinder than a chip may be: it writes each descriptor back at once and alone, and fetches none ahead. It shows
 * nothing of a PHY, of half duplex, of ASPM or of the errata. In one test a device changes a descriptor behind its read.
 *
 * From the repository root:
 *   cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_net_82574_test.c && ip_net_82574_test.exe */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "ip_link_ring.h"

static int failed;
#define RULE(what, name) do { if (!(what)) { printf("line %d: failed: %s\n", __LINE__, name); failed = 1; } } while (0)
#define CHECK(what) RULE(what, #what)

static uint64_t chip_time;
static uint64_t tsc(void) { return chip_time += 50; }
static uint32_t chip_read(uint32_t at);
static void chip_write(uint32_t at, uint32_t value);
static uint32_t pci_read(uint32_t at);
static void pci_write16(uint32_t at, uint32_t value);
#define IP_CLOCK_TSC() tsc()
#define IP_NET_READ(n, at) ((void)(n), chip_read(at))
#define IP_NET_WRITE(n, at, value) ((void)(n), chip_write(at, value))
#define IP_NET_PCI_READ(config, at) ((void)(config), pci_read(at))
#define IP_NET_PCI_WRITE16(config, at, value) ((void)(config), pci_write16(at, value))
#include "../../firmware/ip_net_82574.h"

#define Bar 0xfe600000u /* an enum is an int, which does not hold it */
enum { Us = 1000 /* ticks of the clock below */, Most = 1600, Wires = 64 };
static const IpClock clock = {1000000000u, 0, 0, 0};
static const uint8_t own[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55}, other[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x56};
static const uint8_t all[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff}, many[6] = {0x01, 0x00, 0x5e, 0, 0, 1};
static __declspec(align(4096)) IpNetRings rings;

/* ---- the chip ---- */
typedef struct { uint32_t at, value; } Write;
static struct {
    uint32_t reg[0x6000 / 4], config[64];
    uint32_t phy, phy16, page, bias[2], mask; /* the PHY's registers 0, 16 on page 0, 22, and 29 with 30 */
    uint32_t receives, buffers;               /* PBA and PBS as the last reset found them, in KB */
    uint64_t reset_end, settled, nvm_end, phy_end, awake;
    uint64_t quiet;    /* CTRL has forbidden new transfers, and the open ones last until then */
    uint64_t phy_free; /* until then the hardware has the PHY (p. 78, 312) */
    int loading;       /* the NVM has not been read since the reset */
    uint32_t low, high; /* the address in the NVM, as RAL and RAH get it */
    /* what is wrong with it */
    int gone, reset_stuck, nvm_stuck, master_stuck, mask_stuck, command_stuck, power_stuck, loses, phy_held, phy_stuck,
        phy_error, cable;
    unsigned resets, missed, phy_writes, count;
    Write write[1024];
    uint8_t wire[Wires][Most];
    uint32_t wire_bytes[Wires];
    unsigned wires;
} chip;

static uint32_t reg(uint32_t at) { return chip.reg[at / 4]; }
static uint32_t command(void) { return chip.config[1] & 0xffff; }
/** The number of the last write to a register, from 1; 0 for none. */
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
    if (chip.count < sizeof chip.write / sizeof *chip.write) chip.write[chip.count++] = (Write){at, value};
}
/** Has the chip ended its transfers, as p. 37 describes it? */
static int no_transfers(void) { return !chip.master_stuck && reg(IpNetCtrl) & IpNetNoMaster && chip_time >= chip.quiet; }
/** What the NVM holds gets into the registers only when its reading ends, and over what was written before. */
static void nvm_read(void)
{
    if (!chip.loading || chip.nvm_stuck || chip_time < chip.nvm_end) return;
    chip.loading = 0;
    chip.reg[IpNetRal / 4] = chip.low;
    chip.reg[IpNetRah / 4] = chip.high;
    chip.reg[IpNetWuc / 4] |= 1; /* APME */
}
static int our_rings(void)
{
    const uint64_t in = (uint64_t)reg(IpNetRdbah) << 32 | reg(IpNetRdbal);
    const uint64_t out = (uint64_t)reg(IpNetTdbah) << 32 | reg(IpNetTdbal);
    return in == (uint64_t)(uintptr_t)rings.in && out == (uint64_t)(uintptr_t)rings.out &&
           reg(IpNetRdlen) == sizeof rings.in && reg(IpNetTdlen) == sizeof rings.out;
}

static uint32_t pci_read(uint32_t at)
{
    RULE(!(at & 3) && at < 256, "configuration space is read as aligned 32 bits");
    RULE(chip_time >= chip.awake, "no access within 10 ms from D3");
    return chip.config[at / 4];
}
static void pci_write16(uint32_t at, uint32_t value)
{
    const unsigned shift = at & 2 ? 16 : 0;
    uint32_t *to = &chip.config[at / 4], old = *to >> shift & 0xffff;
    RULE(!(value >> 16), "16 bits for configuration space");
    RULE(chip_time >= chip.awake, "no access within 10 ms from D3");
    note(0x10000 + at, value);
    switch (at) {
    case 0x04:
        if (chip.command_stuck) return;
        value &= 0x547;
        if (value & 4 && !(old & 4)) RULE(our_rings(), "transfers on before the rings are ours");
        if (!(value & 4) && old & 4 && !chip.gone && !chip.master_stuck)
            RULE(no_transfers(), "transfers cut off before the chip has ended them");
        break;
    case 0xcc: /* PMCSR */
        if (chip.power_stuck) return;
        if ((old & 3) == 3 && !(value & 3)) {
            chip.awake = chip_time + 10000 * Us;
            chip.config[1] &= ~3u;
            if (chip.loses) chip.config[1] = 0, chip.config[4] = 0;
        }
        value = (value & 0x103) | (old & 0x8000 & ~value);
        break;
    case 0xd2: case 0xa2: case 0xf0: break;
    default: RULE(0, "a write to configuration space that the driver has no reason for");
    }
    *to = (*to & ~(0xffffu << shift)) | value << shift;
}

static uint32_t chip_read(uint32_t at)
{
    chip_time += Us / 2;
    if (chip.gone) return ~0u;
    RULE(!(at & 3) && at < 0x6000, "registers are read as aligned 32 bits");
    RULE(command() & 2 && !(chip.config[0xcc / 4] & 3), "a register without memory decoding or outside of D0");
    RULE(chip_time >= chip.settled, "no access within 1 us behind a reset");
    RULE(at != 0xc0, "ICR is not read");
    nvm_read();
    uint32_t value = reg(at);
    switch (at) {
    case IpNetCtrl:
        if (!chip.reset_stuck && chip_time >= chip.reset_end) value = chip.reg[0] &= ~(uint32_t)IpNetReset;
        break;
    case IpNetStatus:
        value = (chip.cable ? 0x83u : 0) | (no_transfers() ? 0 : IpNetMasters); /* p. 300: "Set otherwise" */
        break;
    case IpNetEec: value = !chip.nvm_stuck && chip_time >= chip.nvm_end ? IpNetNvmRead : 0; break;
    case IpNetMdic:
        if (!chip.phy_stuck && chip_time >= chip.phy_end) value |= 1u << 28 | (chip.phy_error ? 1u << 30 : 0);
        break;
    case IpNetIms: value = chip.mask; break;
    }
    return value;
}

static void chip_reset(void)
{
    ++chip.resets;
    chip.receives = reg(IpNetPba);
    chip.buffers = reg(IpNetPbs);
    if (!chip.mask_stuck) RULE(!(chip.mask & IpNetCauses), "interrupts off before the reset");
    if (!chip.master_stuck && !chip.command_stuck) RULE(!(command() & 4), "transfers ended before the reset");
    static const uint32_t cleared[] = {IpNetRctl, IpNetTctl, IpNetRdbal, IpNetRdbah, IpNetRdlen, IpNetRdh, IpNetRdt,
                                       IpNetTdbal, IpNetTdbah, IpNetTdlen, IpNetTdh, IpNetTdt, IpNetTxdctl};
    for (unsigned i = 0; i < sizeof cleared / sizeof *cleared; ++i) chip.reg[cleared[i] / 4] = 0;
    chip.reg[0] = IpNetReset;
    chip.reg[IpNetRxcsum / 4] = 0x300;
    chip.reg[IpNetGcr / 4] = 1u << 27 | 0x3f;
    chip.reg[IpNetGcr2 / 4] = 0;
    chip.reg[IpNetCtrlExt / 4] = 0;
    chip.reg[IpNetRal / 4] = chip.reg[IpNetRah / 4] = 0;
    chip.reg[IpNetExtcnf / 4] = 0;
    chip.loading = 1;
    chip.mask = 1u << 18 | 1u << 19; /* "X" on p. 328 */
    chip.settled = chip_time + Us;
    chip.reset_end = chip_time + 30 * Us;
    chip.nvm_end = chip_time + 2000 * Us;
    chip.phy_free = chip.nvm_end + 300 * Us;
}

static void chip_write(uint32_t at, uint32_t value)
{
    static const uint32_t receiver[] = {IpNetRdbal, IpNetRdbah, IpNetRdlen, IpNetRdh, IpNetRxcsum, IpNetRfctl, IpNetMrqc};
    static const uint32_t sender[] = {IpNetTdbal, IpNetTdbah, IpNetTdlen, IpNetTdh};
    static const uint32_t plain[] = {IpNetCtrlExt, IpNetFcal, IpNetFcah, IpNetFct, IpNetTipg, IpNetRdtr, IpNetRxdctl,
                                     IpNetRadv, IpNetTidv, IpNetTxdctl, IpNetTadv, IpNetTarc, IpNetWufc, IpNetGcr,
                                     IpNetGcr2, IpNetRal, IpNetPba, IpNetPbs};
    chip_time += Us / 10;
    if (chip.gone) return;
    note(at, value);
    nvm_read();
    RULE(command() & 2 && !(chip.config[0xcc / 4] & 3), "a register without memory decoding or outside of D0");
    RULE(chip_time >= chip.settled, "no access within 1 us behind a reset");
    int known = 0;
    for (unsigned i = 0; i < sizeof receiver / sizeof *receiver; ++i)
        if (at == receiver[i]) {
            known = 1;
            RULE(!(reg(IpNetRctl) & 2), "a register of the ring while the receiver runs");
        }
    for (unsigned i = 0; i < sizeof sender / sizeof *sender; ++i)
        if (at == sender[i]) {
            known = 1;
            RULE(!(reg(IpNetTctl) & 2), "a register of the ring while the sender runs");
        }
    for (unsigned i = 0; i < sizeof plain / sizeof *plain; ++i)
        if (at == plain[i]) known = 1;
    if (at >= IpNetMta && at < IpNetMta + 0x200) known = 1;
    if (at >= IpNetRal && at < IpNetRal + 8 * 15) known = 1; /* the 16th belongs to the manageability firmware */

    switch (at) {
    case IpNetCtrl:
        known = 1;
        if (value & IpNetReset) { chip_reset(); return; }
        if (value & IpNetNoMaster && !(reg(at) & IpNetNoMaster)) chip.quiet = chip_time + 40 * Us;
        break;
    case IpNetMdic: {
        const uint32_t which = value >> 16 & 31;
        uint32_t *const place = !which ? &chip.phy : which == 16 ? &chip.phy16 : which == 22 ? &chip.page :
                                &chip.bias[which == 30];
        known = 1;
        RULE((value >> 21 & 31) == 1, "the PHY has address 1");
        RULE(reg(IpNetExtcnf) & IpNetPhyMine, "the PHY without the right to it");
        RULE(!which || which == 16 || which == 22 || which == 29 || which == 30,
             "a register of the PHY that this model does not have");
        RULE(which != 16 || !chip.page, "register 16 of another page");
        chip.phy_end = chip_time + 64 * Us;
        if ((value >> 26 & 3) == 1) {
            ++chip.phy_writes;
            *place = value & (which ? 0xffffu : 0xfdffu);
        } else value = (value & 0xffff0000) | *place;
        value &= ~(1u << 28 | 1u << 30);
        break;
    }
    case IpNetExtcnf:
        known = 1;
        if (chip.phy_held || chip_time < chip.phy_free) value &= ~(uint32_t)IpNetPhyMine;
        break;
    case IpNetImc:
        known = 1;
        RULE(!(value >> 25), "reserved bits of IMC");
        if (!chip.mask_stuck) chip.mask &= ~value;
        break;
    case IpNetWuc:
        known = 1;
        value = (value & ~4u) | (reg(at) & 4 & ~value);
        break;
    case IpNetRctl:
        known = 1;
        RULE(!(reg(at) & 2) || value & 2, "reception ends by a reset only");
        if (value & 2) RULE(our_rings() && command() & 4, "the receiver runs before its ring is ready");
        break;
    case IpNetTctl:
        known = 1;
        if (value & 2) RULE(our_rings() && command() & 4, "the sender runs before its ring is ready");
        break;
    case IpNetRdt:
        known = 1;
        RULE(value < IpNetPlaces, "the tail is inside the ring");
        for (uint32_t i = reg(IpNetRdh); i != value % IpNetPlaces; i = (i + 1) % IpNetPlaces) {
            RULE(!rings.in[i].rest, "a place given back without a cleared status");
            RULE(rings.in[i].at == (uint64_t)(uintptr_t)rings.get[i], "a place given back without its address");
        }
        /* p. 147 can be read in two ways: the chip owns [head ... tail], and the tail is beyond the last descriptor that
         * it can process, as on p. 146. This is the careful reading: the place at the tail has to be ready too. */
        RULE(!rings.in[value % IpNetPlaces].rest &&
             rings.in[value % IpNetPlaces].at == (uint64_t)(uintptr_t)rings.get[value % IpNetPlaces],
             "the tail is written before the descriptor at it");
        break;
    case IpNetTdt:
        known = 1;
        RULE(value < IpNetPlaces, "the tail is inside the ring");
        for (uint32_t i = reg(IpNetTdh); i != value % IpNetPlaces; i = (i + 1) % IpNetPlaces) /* p. 162: fetched at once */
            RULE(rings.out[i].rest >> 24 == 0x0b && rings.out[i].at == (uint64_t)(uintptr_t)rings.put[i],
                 "a place given to the chip before it was filled");
        break;
    }
    RULE(known, "a write to a register that the driver has no reason for");
    chip.reg[at / 4] = value;
}

/** Write one place as the chip does.
 * @return 0: it owns none. */
static int chip_place(const uint8_t *data, uint32_t bytes, uint32_t status, uint32_t errors)
{
    const uint32_t head = reg(IpNetRdh);
    if (head == reg(IpNetRdt)) return ++chip.missed, 0;
    RULE(command() & 4, "a transfer without bus mastering");
    RULE(rings.in[head].at == (uint64_t)(uintptr_t)rings.get[head], "an address outside of the caller's memory");
    memcpy(rings.get[head], data, bytes);
    rings.in[head].at = 0x5a5a5a5a5a5a5a5a; /* p. 147: nothing says that it stays */
    rings.in[head].rest = (uint64_t)errors << 40 | (uint64_t)status << 32 | 0x12340000u | bytes;
    chip.reg[IpNetRdh / 4] = (head + 1) % IpNetPlaces;
    return 1;
}
/** A frame comes over the cable, `bytes` without its check sequence.
 * @return 1: it is in memory. */
static int chip_hears(const uint8_t *frame, uint32_t bytes, uint32_t errors)
{
    const uint32_t control = reg(IpNetRctl);
    if (!chip.cable || !(control & 2)) return 0;
    int wanted = control >> (*frame & 1 ? 4 : 3) & 1;
    if (!memcmp(frame, all, 6)) wanted |= control >> 15 & 1;
    else if (*frame & 1) wanted |= reg(IpNetMta) != 0;
    for (unsigned i = 0; i < 16; ++i) {
        const uint32_t low = reg(IpNetRal + 8 * i), high = reg(IpNetRah + 8 * i);
        uint8_t entry[6];
        memcpy(entry, &low, 4);
        memcpy(entry + 4, &high, 2);
        if (high >> 31 && !memcmp(entry, frame, 6)) wanted = 1;
    }
    if (!wanted || (bytes + 4 > 1522 && !(control >> 5 & 1)) || (errors && !(control >> 2 & 1))) return 0;
    RULE(!(control & 0x7a030c00), "places of 2048 bytes and legacy descriptors");
    return chip_place(frame, bytes + (control >> 26 & 1 ? 0 : 4), 3, errors);
}
/** The chip fetches up to `most` frames of the sending ring. */
static void chip_sends(unsigned most)
{
    if (!chip.cable || !(reg(IpNetTctl) & 2)) return;
    for (; most && reg(IpNetTdh) != reg(IpNetTdt); --most) {
        const uint32_t head = reg(IpNetTdh), bytes = rings.out[head].rest & 0xffff;
        RULE(command() & 4, "a transfer without bus mastering");
        RULE(rings.out[head].rest >> 24 == 0x0b, "RS, IFCS and EOP, and a cleared status");
        RULE(rings.out[head].at == (uint64_t)(uintptr_t)rings.put[head], "an address outside of the caller's memory");
        RULE(bytes >= IpNetLeast && bytes <= IpNetFrame, "a length that the chip may not get");
        if (chip.wires < Wires && bytes <= Most) {
            memcpy(chip.wire[chip.wires], rings.put[head], bytes);
            chip.wire_bytes[chip.wires++] = bytes;
        }
        rings.out[head].rest |= IP_NET_DONE;
        chip.reg[IpNetTdh / 4] = (head + 1) % IpNetPlaces;
    }
}

/* ---- the tests ---- */
/** A card as a firmware's driver may leave it: it runs, with rings of its own. */
static void left_by_firmware(void)
{
    memset(&chip, 0, sizeof chip);
    memset(&rings, 0xa5, sizeof rings);
    chip.config[0] = 0x10d38086;
    chip.config[1] = 0x00100147;
    chip.config[4] = Bar;
    chip.config[0x34 / 4] = 0xc8;
    chip.config[0xc8 / 4] = 0x0000d001;
    chip.config[0xcc / 4] = 0x8100;
    chip.config[0xd0 / 4] = 0x0081e005;
    chip.config[0xe0 / 4] = 0x0001a010;
    chip.config[0xf0 / 4] = 0x10110043;
    chip.config[0xa0 / 4] = 0x80040011;
    chip.cable = 1;
    chip.phy = 0x1140;
    chip.phy16 = 0x3060;
    chip.bias[0] = chip.bias[1] = 0x5a;
    chip.mask = 0x01f782d7;
    memcpy(&chip.low, own, 4);
    chip.high = 1u << 31 | (uint32_t)own[5] << 8 | own[4];
    chip.reg[IpNetRctl / 4] = 0x801a;
    chip.reg[IpNetTctl / 4] = 2;
    chip.reg[IpNetRdbal / 4] = 0x1000;
    chip.reg[IpNetWuc / 4] = 7;
    chip.reg[IpNetWufc / 4] = 0xff;
    chip.reg[IpNetPba / 4] = 30; /* 2 KB to send: p. 313 wants more than 4 */
    chip.reg[IpNetPbs / 4] = 32;
    chip.reg[IpNetMrqc / 4] = 1;
    chip.reg[IpNetRfctl / 4] = 0x8000;
    for (unsigned i = 0; i < 128; ++i) chip.reg[IpNetMta / 4 + i] = ~0u;
    chip.reg[(IpNetRal + 8 * 3) / 4] = chip.low;
    chip.reg[(IpNetRah + 8 * 3) / 4] = chip.high + 0x100; /* `other` */
}
static const char *start(IpNet *n) { return ip_net_start(n, 0xe0100000, Bar, &rings, &clock); }
static void good_start(IpNet *n)
{
    left_by_firmware();
    const char *why = start(n);
    if (why) printf("line %d: failed: the start says %s\n", __LINE__, why), failed = 1;
}
/** A frame whose bytes depend on its number. */
static uint8_t *made(uint8_t *frame, const uint8_t *to, uint32_t bytes, uint32_t number)
{
    for (uint32_t i = 0; i < bytes; ++i) frame[i] = (uint8_t)(number * 7 + i + (i >> 8));
    memcpy(frame, to, 6);
    return frame;
}

static void test_start(void)
{
    IpNet n;
    good_start(&n);
    CHECK(chip.resets == 1);
    CHECK(chip.receives == 20 && chip.buffers == 40);
    CHECK(!memcmp(n.mac, own, 6));
    /* interrupts, wake-up and power saving of the link */
    CHECK(command() == (0x406 | 0x140));
    CHECK(!(chip.mask & IpNetCauses));
    CHECK(chip.config[0xd0 / 4] >> 16 == 0x80);
    CHECK(chip.config[0xa0 / 4] >> 16 == 0x0004);
    CHECK((chip.config[0xf0 / 4] & 0xffff) == 0x40);
    CHECK((chip.config[0xcc / 4] & 0xffff) == 0);
    CHECK(reg(IpNetWuc) == 0 && reg(IpNetWufc) == 0);
    /* what the data sheet demands */
    CHECK(reg(IpNetGcr) == 1u << 22 && reg(IpNetGcr2) == 1);
    CHECK((reg(IpNetCtrl) & 0xfc1018ec) == 0x100048);
    CHECK((reg(IpNetCtrlExt) & 0x8901c000) == 0 && reg(IpNetCtrlExt) >> 28 & 1);
    CHECK(reg(IpNetCtrlExt) >> 17 & 1); /* RO_DIS, p. 304: no transfer may pass another one */
    CHECK(reg(IpNetTxdctl) == 1u << 22 && reg(IpNetTidv) && reg(IpNetTarc) >> 26 & 1 && reg(IpNetTarc) & 0x7f);
    /* A received descriptor is written back alone, and the timers that this needs run, at their shortest. */
    CHECK(reg(IpNetRxdctl) == (1u << 24 | 1u << 16) && reg(IpNetRdtr) == 1 && reg(IpNetRadv) == 1);
    CHECK(reg(IpNetRxcsum) == 0 && reg(IpNetRfctl) == 0 && reg(IpNetMrqc) == 0);
    /* the order */
    CHECK(first(IpNetImc) < first(IpNetCtrl) && last(IpNetImc) > first(IpNetCtrl));
    CHECK(last(0x10004) > last(IpNetRdbah) && last(0x10004) > last(IpNetTdbah));
    CHECK(last(0x10004) < last(IpNetRdt) && last(IpNetRdt) < last(IpNetRctl) && last(IpNetTctl) > last(IpNetTdt));
    CHECK(last(IpNetRctl) == chip.count);
    /* a PHY that negotiates gets its two settings and is not made to begin anew; the right to it is given back */
    CHECK(chip.bias[0] == 3 && !chip.bias[1]);
    CHECK(chip.phy_writes == 2 && !(reg(IpNetExtcnf) & IpNetPhyMine));
    ip_net_stop(&n);

    /* a PHY that does not: registers 0, 16 and 22, and the writes that it takes besides those two */
    static const uint16_t asleep[][4] = {
        {0x1940, 0x3060, 0, 1}, {0x5140, 0x3060, 0, 1}, {0x0140, 0x3060, 0, 1}, /* off, looped back, fixed speed */
        {0x1140, 0x3064, 0, 2}, {0x1940, 0x3064, 0, 2}, {0x1140, 0x3068, 0, 2}, /* off by 16, by both; silent */
        {0x1140, 0xb060, 0, 2}, {0x1140, 0x3460, 0, 2},                         /* no pulses; link pretended */
        {0x1140, 0x3060, 2, 1}, {0x1140, 0x3064, 2, 3}};                        /* another page was left chosen */
    for (unsigned i = 0; i < sizeof asleep / sizeof *asleep; ++i) {
        left_by_firmware();
        chip.phy = asleep[i][0];
        chip.phy16 = asleep[i][1];
        chip.page = asleep[i][2];
        CHECK(!start(&n));
        CHECK(chip.phy_writes == asleep[i][3] + 2u && chip.phy == 0x1140 && chip.phy16 == 0x3060 && !chip.page);
        ip_net_stop(&n);
    }
    left_by_firmware(); /* from D3 */
    chip.config[0xcc / 4] = 0x8103;
    CHECK(!start(&n));
    ip_net_stop(&n);
    left_by_firmware(); /* nobody had started it */
    chip.config[1] = 0x00100000;
    CHECK(!start(&n));
    ip_net_stop(&n);
}

static void test_filter(void)
{
    IpNet n;
    uint8_t frame[Most];
    uint32_t bytes = 0;
    good_start(&n);
    CHECK(!chip_hears(made(frame, other, 60, 1), 60, 0));
    CHECK(!chip_hears(made(frame, many, 60, 2), 60, 0));
    CHECK(!chip_hears(made(frame, own, 1519, 3), 1519, 0)); /* jumbo */
    CHECK(!chip_hears(made(frame, own, 60, 4), 60, 1));     /* bad */
    CHECK(!ip_net_take(&n, &bytes));
    CHECK(chip_hears(made(frame, all, 60, 5), 60, 0));
    const uint8_t *got = ip_net_take(&n, &bytes);
    CHECK(got && bytes == 60 && !memcmp(got, frame, 60));
    ip_net_taken(&n);
    ip_net_stop(&n);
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
    /* The ring full while one frame is held: that one stays, 15 are there, the rest is missed. */
    for (uint32_t i = 0; i < 40; ++i) CHECK(chip_hears(made(frame, own, 100, i), 100, 0) == (i < IpNetPlaces - 1));
    CHECK(chip.missed == 40 - (IpNetPlaces - 1));
    for (uint32_t i = 0; i < IpNetPlaces - 1; ++i) {
        const uint8_t *got = ip_net_take(&n, &bytes);
        CHECK(got && bytes == 100 && !memcmp(got, made(frame, own, 100, i), 100));
        if (!got) return;
        CHECK(chip_hears(made(frame, own, 100, 200 + i), 100, 0) == (i != 0)); /* only what was given back */
        CHECK(!memcmp(got, made(frame, own, 100, i), 100));
        ip_net_taken(&n);
    }
    for (uint32_t i = 1; i < IpNetPlaces - 1; ++i) {
        const uint8_t *got = ip_net_take(&n, &bytes);
        CHECK(got && !memcmp(got, made(frame, own, 100, 200 + i), 100));
        if (!got) return;
        ip_net_taken(&n);
    }
    CHECK(!ip_net_take(&n, &bytes));
    CHECK(!n.errors && !n.spans && !n.lengths);
    ip_net_stop(&n);
}

static void test_bad_frames(void)
{
    IpNet n;
    uint8_t frame[2048] = {0}, good[Most];
    uint32_t bytes = 0;
    made(good, own, 60, 9);
    good_start(&n);
    /* Each error bit, though the chip is told to keep such frames to itself. Those of an offload do not count. */
    unsigned bad = 0;
    for (unsigned bit = 0; bit < 8; ++bit) {
        const int counts = bit != 3 && bit != 5 && bit != 6;
        bad += counts;
        CHECK(chip_place(frame, 60, 3, 1u << bit) && chip_place(good, 60, 3, 0));
        if (!counts) {
            CHECK(ip_net_take(&n, &bytes) != 0);
            ip_net_taken(&n);
        }
        const uint8_t *got = ip_net_take(&n, &bytes);
        CHECK(got && bytes == 60 && !memcmp(got, good, 60));
        CHECK(n.errors == bad);
        ip_net_taken(&n);
    }
    /* A frame over three places, in one go and with a look between its parts; its end is not a frame. */
    for (unsigned looks = 0; looks < 2; ++looks) {
        CHECK(chip_place(frame, 2048, 1, 0x97)); /* without EOP the errors say nothing */
        if (looks) CHECK(!ip_net_take(&n, &bytes));
        CHECK(chip_place(frame, 2048, 1, 0));
        if (looks) CHECK(!ip_net_take(&n, &bytes));
        CHECK(chip_place(frame, 700, 3, 0) && chip_place(good, 60, 3, 0));
        const uint8_t *got = ip_net_take(&n, &bytes);
        CHECK(got && bytes == 60 && !memcmp(got, good, 60));
        CHECK(n.spans == looks + 1 && n.errors == bad && !n.lengths);
        ip_net_taken(&n);
    }
    CHECK(chip_place(frame, 0, 3, 0) && chip_place(frame, IpNetFrame + 1, 3, 0) && chip_place(good, 60, 3, 0));
    CHECK(ip_net_take(&n, &bytes) && bytes == 60 && n.lengths == 2);
    ip_net_taken(&n);
    /* A ring full of bad ones: one call ends, and the chip has its places back. */
    for (unsigned i = 0; i < IpNetPlaces - 1; ++i) CHECK(chip_place(frame, 60, 3, 1));
    CHECK(!ip_net_take(&n, &bytes) && n.errors == bad + IpNetPlaces - 1);
    CHECK(chip_place(good, 60, 3, 0) && ip_net_take(&n, &bytes) && bytes == 60);
    ip_net_stop(&n);
}

/** Whoever can write to the rings can change a descriptor at any moment. What comes out is the length that was judged:
 * the word is read once, and what a device writes there behind that does not count. */
static uint32_t word; /* its place in the pages */
static uint64_t later;
static void changes(void) { if (watch.at == word) memcpy(ring_ + word, &later, sizeof later); }
static void test_one_read(void)
{
    static const uint64_t then[] = {IP_NET_DONE | IP_NET_LAST | 0xffff, IP_NET_DONE | IP_NET_LAST, IP_NET_DONE | 60,
                                    IP_NET_DONE | IP_NET_LAST | IP_NET_BAD | 60, 0}; /* too long, empty, no end, bad, none */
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
        ip_net_stop(&n);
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
        made(room, other, size, size);
        ip_net_send(&n, size);
        CHECK(!ip_net_idle(&n));
        chip.wires = 0;
        chip_sends(1);
        CHECK(ip_net_idle(&n));
        CHECK(chip.wires == 1 && chip.wire_bytes[0] == size && !memcmp(chip.wire[0], made(frame, other, size, size), size));
    }
    /* full, and one place for each frame that is fetched */
    chip.wires = 0;
    uint32_t given = 0;
    for (uint8_t *room; given < 40 && (room = ip_net_room(&n)) != 0; ++given) made(room, other, 90, given), ip_net_send(&n, 90);
    CHECK(given == IpNetPlaces - 1);
    CHECK(!ip_net_idle(&n));
    for (; given < 40; ++given) {
        chip_sends(1);
        uint8_t *room = ip_net_room(&n);
        CHECK(room != 0);
        if (!room) return;
        made(room, other, 90, given);
        ip_net_send(&n, 90);
        CHECK(!ip_net_room(&n));
    }
    chip_sends(IpNetPlaces - 2);
    CHECK(!ip_net_idle(&n));
    chip_sends(1);
    CHECK(ip_net_idle(&n) && chip.wires == 40);
    for (uint32_t i = 0; i < 40; ++i) CHECK(!memcmp(chip.wire[i], made(frame, other, 90, i), 90));
    /* lengths that are not sent */
    const uint32_t tail = reg(IpNetTdt);
    CHECK(ip_net_room(&n) != 0);
    ip_net_send(&n, IpNetLeast - 1);
    ip_net_send(&n, IpNetFrame + 1);
    CHECK(reg(IpNetTdt) == tail && ip_net_idle(&n));
    ip_net_stop(&n);
}

static void test_link(void)
{
    IpNet n;
    uint32_t bytes;
    left_by_firmware();
    chip.cable = 0;
    CHECK(!start(&n)); /* a cable without a partner is no failure */
    CHECK(!ip_net_up(&n));
    CHECK(ip_net_room(&n) != 0);
    memset(ip_net_room(&n), 0, 60);
    ip_net_send(&n, 60);
    chip_sends(9);
    CHECK(!ip_net_idle(&n) && !ip_net_take(&n, &bytes));
    chip.cable = 1;
    CHECK(ip_net_up(&n));
    chip_sends(9);
    CHECK(ip_net_idle(&n) && chip.wires == 1);
    chip.cable = 0;
    ip_net_send(&n, 60);
    CHECK(!ip_net_up(&n));
    ip_net_stop(&n); /* with a frame that nobody fetched */
    CHECK(!(command() & 4) && !(reg(IpNetTctl) & 2));
    good_start(&n);
    chip.gone = 1;
    CHECK(!ip_net_up(&n));
    ip_net_stop(&n);
    CHECK(!(command() & 4));
}

/** What has to hold behind a stop. */
static void stopped(void)
{
    uint8_t frame[60];
    CHECK((command() & 0x404) == 0x400);
    CHECK(!(reg(IpNetRctl) & 2) && !(reg(IpNetTctl) & 2));
    CHECK(!(reg(IpNetWuc) & 7) && !reg(IpNetWufc) && !(chip.mask & IpNetCauses));
    memset(&rings, 0xee, sizeof rings);
    CHECK(!chip_hears(made(frame, own, 60, 1), 60, 0));
    CHECK(rings.in[0].rest == UINT64_C(0xeeeeeeeeeeeeeeee));
}
/** A stop that fails says so, in time, each time it is asked, and touches the chip only once. */
static void not_stopped(const char *name, int *wrong)
{
    IpNet n;
    good_start(&n);
    *wrong = 1;
    const uint64_t from = chip_time;
    const char *why = ip_net_stop(&n);
    if (!why || strcmp(why, name)) printf("line %d: failed: %s, but the stop says %s\n", __LINE__, name, why ? why : "0"), failed = 1;
    CHECK(chip_time - from < UINT64_C(350000) * Us);
    CHECK(!(command() & 4) || chip.command_stuck);
    const unsigned count = chip.count;
    CHECK(ip_net_stop(&n) == why && chip.count == count);
}
static void test_stop(void)
{
    IpNet n;
    good_start(&n);
    const unsigned resets = chip.resets;
    CHECK(!ip_net_stop(&n));
    CHECK(chip.resets == resets + 1);
    stopped();
    const unsigned count = chip.count;
    CHECK(!ip_net_stop(&n));
    CHECK(chip.count == count);
    not_stopped("NET MASTER", &chip.master_stuck);
    not_stopped("NET RESET", &chip.reset_stuck);
    not_stopped("NET NVM", &chip.nvm_stuck);
    not_stopped("NET COMMAND", &chip.command_stuck);
    not_stopped("NET NO ANSWER", &chip.gone);
    /* The name does not outlive the next start. */
    good_start(&n);
    CHECK(!ip_net_stop(&n));
    /* One that never got an address has nothing to stop, whatever the memory of `n` held before. */
    left_by_firmware();
    chip.config[0] = 0x100f8086;
    memset(&n, 0xa5, sizeof n);
    CHECK(start(&n) && !ip_net_stop(&n) && !chip.count);
}

/** One thing wrong with the card: the start has to say its name, in time, and a stop behind it is safe. */
static void refused(const char *name, int *wrong)
{
    IpNet n;
    *wrong = 1;
    const uint64_t from = chip_time;
    const char *why = start(&n);
    if (!why || strcmp(why, name)) printf("line %d: failed: %s, but the start says %s\n", __LINE__, name, why ? why : "0"), failed = 1;
    CHECK(chip_time - from < UINT64_C(450000) * Us);
    /* Bus mastering is off by now. Where the chip itself has failed, that alone is no answer: the stop still says so. */
    const int open = wrong == &chip.master_stuck || wrong == &chip.reset_stuck || wrong == &chip.nvm_stuck || wrong == &chip.gone;
    const char *left = ip_net_stop(&n);
    CHECK(open ? left && !strcmp(left, name) : !left);
    CHECK(chip_time - from < UINT64_C(800000) * Us);
    if (n.registers || !(reg(IpNetRctl) & 2) || our_rings()) CHECK(!(command() & 4) || chip.command_stuck);
    CHECK(!(reg(IpNetRctl) & 2) || !our_rings());
}
static void test_refusals(void)
{
    static int none;
    left_by_firmware(); refused("NET RESET", &chip.reset_stuck);
    left_by_firmware(); refused("NET NVM", &chip.nvm_stuck);
    left_by_firmware(); refused("NET MASTER", &chip.master_stuck);
    left_by_firmware(); refused("NET INTERRUPTS", &chip.mask_stuck);
    left_by_firmware(); refused("NET NO ANSWER", &chip.gone);
    left_by_firmware(); refused("NET PHY OWNER", &chip.phy_held);
    left_by_firmware(); refused("NET PHY", &chip.phy_stuck);
    left_by_firmware(); refused("NET PHY", &chip.phy_error);
    left_by_firmware(); refused("NET COMMAND", &chip.command_stuck);
    left_by_firmware(); chip.config[0xcc / 4] = 3; refused("NET POWER", &chip.power_stuck);
    left_by_firmware(); chip.config[0xcc / 4] = 3; refused("NET BAR", &chip.loses);
    static const unsigned managed[] = {17, 19, 21};
    for (unsigned i = 0; i < 3; ++i) {
        left_by_firmware(); chip.reg[IpNetManc / 4] = 1u << managed[i]; refused("NET MANAGED", &none);
    }
    left_by_firmware(); chip.high &= 0xffff; refused("NET ADDRESS", &none);
    left_by_firmware(); chip.low |= 1; refused("NET ADDRESS", &none);
    left_by_firmware(); chip.low = 0, chip.high = 1u << 31; refused("NET ADDRESS", &none);
    left_by_firmware(); chip.config[0] = 0x100f8086; refused("NET CARD", &none);
    CHECK(!chip.count);

    IpNet n;
    left_by_firmware();
    CHECK(!strcmp(ip_net_start(&n, 0xe0100000, Bar + 0x20000, &rings, &clock), "NET BAR"));
    CHECK(!strcmp(ip_net_start(&n, 0xe0100000, 0, &rings, &clock), "NET BAR"));
    CHECK(!strcmp(ip_net_start(&n, 0xe0100000, Bar, (IpNetRings *)((uint8_t *)&rings + 128), &clock), "NET RINGS"));
    CHECK(ip_net_registers(0) == Bar);
    chip.config[4] = Bar | 1;
    CHECK(!ip_net_registers(0));
    chip.config[4] = Bar | 4;
    CHECK(!ip_net_registers(0));
    ip_net_stop(&n);
    CHECK(!chip.resets);
    left_by_firmware(); /* a list of capabilities that goes round */
    chip.config[0xa0 / 4] = 0x8004c811;
    chip.config[0xe0 / 4] = 0x0001a0ff;
    CHECK(!start(&n));
    ip_net_stop(&n);
}

/** Both rings in any order of steps, against two counters. */
static void test_mixed(void)
{
    IpNet n;
    uint8_t frame[Most];
    uint32_t seed = 1, heard = 0, taken = 0, given = 0, seen = 0, bytes;
    good_start(&n);
    for (unsigned round = 0; round < 200000 && !failed; ++round) {
        seed = seed * 1103515245 + 12345;
        const uint32_t dice = seed >> 16 & 0x7fff, size = 60 + dice % 200;
        if (dice % 5 == 0) {
            if (chip_hears(made(frame, own, 60 + heard % 90, heard), 60 + heard % 90, 0)) ++heard;
        } else if (dice % 5 == 1) {
            (void)chip_place(frame, size, 3, 1);
        } else if (dice % 5 == 2) {
            const uint8_t *got = ip_net_take(&n, &bytes);
            if (got) {
                CHECK(bytes == 60 + taken % 90 && !memcmp(got, made(frame, own, bytes, taken), bytes));
                ++taken;
                ip_net_taken(&n);
            } else CHECK(taken == heard);
        } else if (dice % 5 == 3) {
            uint8_t *room = ip_net_room(&n);
            CHECK(!room == (given - seen == IpNetPlaces - 1));
            if (room) made(room, other, 60 + given % 90, given), ip_net_send(&n, 60 + given % 90), ++given;
        } else {
            chip.wires = 0;
            chip_sends(dice % 7);
            for (unsigned i = 0; i < chip.wires; ++i, ++seen)
                CHECK(chip.wire_bytes[i] == 60 + seen % 90 &&
                      !memcmp(chip.wire[i], made(frame, other, 60 + seen % 90, seen), chip.wire_bytes[i]));
            CHECK(ip_net_idle(&n) == (seen == given));
        }
    }
    CHECK(taken > 1000 && seen > 1000);
    ip_net_stop(&n);
}

int main(void)
{
    ring_new(&rings);
    test_start();
    test_filter();
    test_receive();
    test_bad_frames();
    test_one_read();
    test_send();
    test_link();
    test_stop();
    test_refusals();
    test_mixed();
    if (!failed) puts("ip_net_82574_test: ok");
    return failed;
}
