/** @file A driver for the second generation of the Marvell (aQuantia) AQtion network chips, AQC113 to AQC116: the
 * same surface as ip_net_82574.h, one receive ring, one send ring, no interrupt, no offload. The hypervisor owns
 * the port alone, asks it and is never asked. The first generation (AQC100 to AQC112) is started in another way and
 * is refused by a name of its own.
 *
 * THERE IS NO PUBLIC MANUAL of this chip. What stands here is what three free drivers do, and nothing more is known:
 *   i, ih, ia, iah   iPXE 449d2acf3d3a41ff1d6e3a74c2f122b70601dd94, src/drivers/net/marvell/ atl2_hw.c, atl2_hw.h,
 *                    aqc1xx.c, aqc1xx.h. By the maker, polled like this one;
 *   o                OpenBSD 683aaae1de4c024fb9678e9dc3e21ce30b886e17, sys/dev/pci/if_aq_pci.c (1.42);
 *   f2, h2, fh, fi, fl, fr, fm   FreeBSD 873a495d2643dc3e103649e9817caa00ac776df3, sys/dev/aq/ aq2_fw.c, aq2_hw.h,
 *                    aq_hw.c, aq_hw_llh_internal.h, aq_hw_llh.c, aq_ring.c, aq_main.c.
 * "o:1984" is a line of such a file. The two BSDs are not two witnesses: f2 and h2 are adapted from o (f2:4).
 * No GPL source was read for this file. "DS p." is a physical page of Intel's data sheet 317694 Rev. 3.4, for the
 * registers in configuration space: that this chip has them at the same places is from memory, the specifications of
 * PCI and PCI Express are not at hand. The notices of the authors stand at the end of this comment.
 *
 * Where the three disagree, the choice is the one that fails without harm to memory; it is said at the place.
 *
 * REFUSED BY NAME: another ID (iPXE also has 00C0h and 03C0h, ia:624, 630; the BSDs have not, and iPXE lacks two of
 * theirs), another firmware interface than the two that have a name, a version that is not there. There is no list of
 * chip revisions or least firmware versions of this generation in any of the three: OpenBSD prints register 1Ch for
 * debugging (o:2069), and the decoding in fh:100 is for the first generation. So nothing here can refuse a revision
 * that is known to be bad. The program aq-look prints both.
 *
 * MEMORY. The chip gets the addresses of `IpNetRings` alone. The caller gives write-back memory, identity mapped. The
 * chip has to snoop: No Snoop and Relaxed Ordering are switched off in its Device Control (DS p. 276, 277). The
 * order of the processor's own accesses is as in ip_net_82574.h: reads of write-back memory stay in order, writes to
 * it too, and an uncached write does not pass them (AMD64 APM vol. 2, 24593 Rev. 3.46, physical p. 665, rules a
 * and g). So the compiler alone has to be held. A register is read back behind the writes in front of it (rule f).
 * A read of the rings may pass an uncached write (rule i): no harm, a place that is not done is looked at again.
 *
 * WHAT ENDS A TRANSFER. None of the three asks the chip whether a request is still open. Here ip_net_quiet() does:
 * rings off and read back, bus mastering off and read back, then Transaction Pending (DS p. 277) has to be 0. That bit
 * is about requests that wait for an answer. A write of the chip needs none; that the answer to a later read of the
 * processor cannot pass such a write is the order of PCI, from memory. UEFI 2.11 has such a read "to flush all PCI
 * write buffers" at the end of a bus master write operation (physical p. 715); for a common buffer, which our rings
 * are, its steps name none (p. 715, 716). The descriptors that the chip has fetched to receive hold addresses as
 * well (fh:70); ip_net_forget() empties that store and waits for the chip's word. Whether there is one for sending,
 * none of the three says. So the stop does not rest on it: it leaves bus mastering off, every ring off, and none of
 * our addresses in the registers of the rings. All three together, for the next driver may switch bus mastering on
 * before it resets the chip: iPXE calls adjust_pci_device() first (ia:516, 545), which does that, from memory.
 *
 * TIME. Each wait has an end, the longest of the three drivers. For the boot of the chip's firmware iPXE allows
 * 0.68 s, OpenBSD 22 s, and twice the start waits up to 10 s for an answer of that firmware. So the caller must be able
 * to stand still for IpNetStartMost, 44 s, and at the stop for IpNetStopMost, 22.4 s.
 *
 * Used by the program aq-look (`inplace aq-look`, ip_net_echo.c with HV_IP_NET = 4). The loader has no word for this
 * chip yet. Host test: lab/tests/ip_net_aqtion_test.c, against a model written from o alone. Neither has met a chip.
 *
 * ---- Notices ----
 * From iPXE (i, ih, ia, iah): Copyright(C) 2017-2024 Marvell. SPDX-License-Identifier: BSD-2-Clause
 *
 * Redistribution and use in source and binary forms, with or without modification, are permitted provided that the
 * following conditions are met:
 *  1. Redistributions of source code must retain the above copyright notice, this list of conditions and the
 *     following disclaimer.
 *  2. Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the
 *     following disclaimer in the documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHORS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING,
 * BUT NOT LIMITED TO,THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 * IN NO EVENT SHALL THE AUTHOR HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
 * LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *
 * From OpenBSD (o) and FreeBSD (f2, h2):
 * Copyright (c) 2021 Jonathan Matthew <jonathan@d14n.org>
 * Copyright (c) 2021 Mike Larkin <mlarkin@openbsd.org>
 *
 * Permission to use, copy, modify, and distribute this software for any purpose with or without fee is hereby
 * granted, provided that the above copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES WITH REGARD TO THIS SOFTWARE INCLUDING ALL
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT,
 * INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN
 * AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE OR
 * PERFORMANCE OF THIS SOFTWARE.
 *
 * From OpenBSD (o) and FreeBSD (fh, fi, fl, fr, fm): aQuantia Corporation Network Driver
 * Copyright (C) 2014-2017 aQuantia Corporation. All rights reserved (fr: 2014-2018, fm: 2019)
 *
 * Redistribution and use in source and binary forms, with or without modification, are permitted provided that the
 * following conditions are met:
 *   (1) Redistributions of source code must retain the above copyright notice, this list of conditions and the
 *   following disclaimer.
 *   (2) Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the
 *   following disclaimer in the documentation and/or other materials provided with the distribution.
 *   (3) The name of the author may not be used to endorse or promote products derived from this software without
 *   specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED
 * TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL
 * THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING,
 * BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 *
 * From OpenBSD (o): Copyright (c) 2020 Ryo Shimizu <ryo@nerv.org>. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without modification, are permitted provided that the
 * following conditions are met:
 * 1. Redistributions of source code must retain the above copyright notice, this list of conditions and the following
 *    disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the
 *    following disclaimer in the documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED
 * TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL
 * THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING,
 * BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE. */
#ifndef HV_IP_NET_AQTION_H
#define HV_IP_NET_AQTION_H
#define IP_NET_BOOTS
#include "ip_net_chip.h"

enum {
    IpNetPlaces = 64,        /**< descriptors of a ring: iPXE's number (iah:42); a multiple of 8 (o:2998). One stays
                              *   empty (ia:104) */
    IpNetBuffer = 2048,      /**< a multiple of 1024 (o:3036) */
    IpNetFrame = 1514,       /**< a frame without its check sequence */
    IpNetLeast = 14,         /**< an Ethernet header; ip_net_send() fills up to IpNetFill */
    IpNetFill = 60,          /**< the least Ethernet frame without its check sequence */
    IpNetRegisters = 0x15000 /**< bytes behind BAR 0 that are used here; iPXE maps 256 KiB (iah:41) */
};

/* An IpNetPlace, sending (o:917, iah:183; written back: iah:205). `rest`: type 1 in 2:0, length from bit 4, done 20,
 * end of the frame 21, check sequence 23, write back 27, length of the whole frame from bit 46. iPXE puts the first
 * length at bit 5 (iah:200) with a mask from bit 4 on, both BSDs at bit 4 (o:922, fr:78). Bit 4 it is: if that is
 * wrong, the chip reads half of what stands in the buffer, and with the other choice it would read behind the end.
 * Receiving (o:889, iah:213): the address, then 0. Written back (o:894, iah:219), `at` has an error of the transfer
 * in bit 12, `rest`: done 0, end 1, error of the MAC 2, length 31:16. */
#define IP_NET_SEND (UINT64_C(1) << 27 | UINT64_C(1) << 23 | UINT64_C(1) << 21 | 1)
#define IP_NET_SENT (UINT64_C(1) << 20)
#define IP_NET_DONE UINT64_C(1)
#define IP_NET_LAST UINT64_C(2)
#define IP_NET_BAD UINT64_C(4)
#define IP_NET_TORN (UINT64_C(1) << 12) /**< in `at` */

/** What the chip reads and writes, and nothing else: on a page boundary. A ring needs 128 (iah:43). */
struct IpNetRings {
    IpNetPlace in[IpNetPlaces], out[IpNetPlaces];
    uint8_t page[4096 - 2 * IpNetPlaces * sizeof(IpNetPlace)];
    uint8_t get[IpNetPlaces][IpNetBuffer], put[IpNetPlaces][IpNetBuffer];
};
_Static_assert(sizeof(IpNetPlace) == 16 && !(IpNetPlaces % 8) && !(IpNetBuffer % 1024), "o:2998, o:3036");

/* Registers. Those behind 12000h are a window to the chip's firmware: 12xxxh the host writes, 13xxxh it reads. */
enum {
    IpNetRevision = 0x001c,   /**< of the chip; o:137, only printed */
    IpNetFpga = 0x00f4,       /**< o:138 */
    IpNetTableOwner = 0x03ac, /**< semaphore 3: a read that gives 1 has taken it, a written 1 gives it back (o:3955) */
    IpNetCommit = 0x0e00, IpNetAck = 0x0e04, /**< o:426, h2:57 */
    IpNetAsk = 0x0f00, IpNetAskClear = 0x0f08, /**< o:430, h2:61 */
    IpNetMask = 0x2070,       /**< a 1 switches that interrupt off; o:154 */
    IpNetIrq = 0x2300,        /**< o:179 */
    IpNetBoot = 0x3040,       /**< h2:66, ih:34 */

    IpNetCastTag = 0x50f0,    /**< h2:118 */
    IpNetCast = 0x5100,       /**< broadcast; o:217 */
    IpNetEngine = 0x5104,     /**< h2:121 */
    IpNetOwnLow = 0x5110, IpNetOwnHigh = 0x5114, /**< IpNetOwns pairs, 8 apart; o:226 */
    IpNetMulti = 0x5250, IpNetMultiMask = 0x5270, /**< 8 registers and one; o:234 */
    IpNetVlan = 0x5280, IpNetVlanTypes = 0x5284, /**< o:240 */
    IpNetSpread = 0x54c0, IpNetPriority = 0x54c4, IpNetHash = 0x54c8, /**< o:257, o:260, h2:124 */
    IpNetSumsIn = 0x5580, IpNetJoinIn = 0x5590, /**< o:276, fi:2465 */
    IpNetStoreIn = 0x5700, IpNetStoreInSize = 0x5710, IpNetStoreInMarks = 0x5714, /**< o:280 */
    IpNetClassIn = 0x5900,    /**< 4 registers; h2:139 */
    IpNetForget = 0x5a00, IpNetForgot = 0x5a10, /**< fi:386, 399 */
    IpNetBackIn = 0x5a30,     /**< o:296 */
    IpNetIn = 0x5b00,         /**< IpNetChipRings of them, 20h apart; o:305 */
    IpNetHintIn = 0x6100, IpNetHintsIn = 0x6180, /**< o:320, 326 */
    IpNetTarget = 0x6200,     /**< 64 registers; h2:143 */
    IpNetTables = 0x6ff0,     /**< h2:146 */

    IpNetByData = 0x7100, IpNetDataShare = 0x7110, IpNetByPlace = 0x7200, IpNetPlaceShare = 0x7210, /**< o:341 */
    IpNetByGuest = 0x7300, IpNetRate = 0x7310, /**< o:336 */
    IpNetSumsOut = 0x7800, IpNetCutOut = 0x7810, /**< o:362, fi:2246 */
    IpNetStoreOut = 0x7900, IpNetStoreOutSize = 0x7910, IpNetStoreOutMarks = 0x7914, /**< o:372 */
    IpNetClassOut = 0x799c,   /**< 8 registers; h2:140 */
    IpNetLaunch = 0x7a1c,     /**< h2:149 */
    IpNetBackOut = 0x7b40,    /**< o:389 */
    IpNetOut = 0x7c00,        /**< IpNetChipRings of them, 40h apart; o:393 */
    IpNetHintOut = 0x8400, IpNetHintsOut = 0x8480, /**< o:404, 408 */

    IpNetMtu = 0x12000, IpNetMac = 0x12008, IpNetMode = 0x12010, IpNetOptions = 0x12018, /**< h2:163 to 174 */
    IpNetPolicy = 0x12a58,    /**< h2:202 */
    IpNetTurn = 0x13000, IpNetVersion = 0x13004, IpNetInterface = 0x13010, IpNetLink = 0x13014, /**< h2:215 to 249 */
    IpNetLimits = 0x1377c,    /**< the third word of the filters' limits; h2:265, o:2062 */
    IpNetTable = 0x14000      /**< IpNetRows rows of 10h bytes: tag, mask, action; h2:269 */
};
/* Of a ring, behind its first register: the address in two halves, then (o:307, o:395) */
enum { IpNetRing = 0x08, IpNetHead = 0x0c, IpNetTail = 0x10, IpNetSize = 0x18 };
enum {
    IpNetChipRings = 32,      /**< of each kind (o:3667 with aq_hw.h:241 of FreeBSD) */
    IpNetOwns = 34,           /**< o:232; FreeBSD has 33 */
    IpNetRows = 128,          /**< h2:274 */
    IpNetTargets = 64,        /**< h2:142 */
    IpNetAhead = 0xfff,       /**< a head or tail (o:314) */

    IpNetBegun = 1 << 24, IpNetFailed = 7 << 27, /**< h2:68 to 75 */
    IpNetModeActive = 1,      /**< h2:169 */
    IpNetLinkUp = 1, IpNetDownshift = 1 << 27, /**< h2:175 to 195; the speeds are bits 15:8 */
    IpNetEngineOn = 1 << 11   /**< h2:122 */
};
/* Times in 100 ns: the longest that one of the three waits. */
enum {
    IpNetWake = 100000,       /**< D3 to D0, 10 ms (DS p. 78) */
    IpNetMost = 1000000,      /**< 100 ms, where they have 10 ms or 100 ms (o:2087, 3955, fh:79, o:1947) */
    IpNetBeginMost = 20000000, /**< 2 s, o:1986 */
    IpNetBootMost = 200000000, /**< 20 s, o:1997 */
    IpNetAckMost = 100000000, /**< 10 s, o:2308 */
    /** All waits of ip_net_start(), one behind the other. Of IpNetMost there are 17: ip_net_quiet() twice, the
     * interrupts, ip_net_forget(), three words of the window, ten rows of the table. */
    IpNetStartMost = IpNetWake + IpNetBeginMost + IpNetBootMost + 2 * IpNetAckMost + 17 * IpNetMost,
    /** And of ip_net_stop(): the last settings, ip_net_quiet() twice, ip_net_forget(). */
    IpNetStopMost = IpNetBeginMost + IpNetBootMost + 4 * IpNetMost
};
#define IP_NET_ON (1u << 31) /**< of a ring, of an entry of the filter, of the firmware that has booted */

/** Is it a chip for this driver? @param id register 0 of configuration space.
 * @param rates receives the speeds it can do, as bits of IpNetOptions (o:1109 to 1131, fm:1316 to 1338): with
 *              each of 5 and 2.5 Gb/s also the older way to it (f2:283).
 * @return NULL; "NET FIRST GENERATION" (ia:599 to 621, o:1060 to 1107, fm:80 to 98); "NET CARD". */
static inline const char *ip_net_known(uint32_t id, uint32_t *rates)
{
    *rates = 0;
    if ((id & 0xffff) != 0x1d6a) return "NET CARD";
    switch (id >> 16) {
    case 0x04c0: case 0x14c0: case 0x34c0: case 0x94c0: *rates = 0xff00; return 0; /* AQC113, 113C, 113CA, 113CS */
    case 0x93c0: *rates = 0x7f00; return 0; /* AQC114CS: 5 Gb/s at most */
    case 0x12c0: *rates = 0x1f00; return 0; /* AQC115C: 2.5 Gb/s */
    case 0x11c0: *rates = 0x0700; return 0; /* AQC116C: 1 Gb/s */
    case 0x0001: case 0xd100: case 0xd107: case 0xd108: case 0xd109: case 0x00b1: case 0x07b1: case 0x08b1: case 0x09b1:
    case 0x11b1: case 0x12b1: case 0x80b1: case 0x87b1: case 0x88b1: case 0x89b1: case 0x91b1: case 0x92b1:
        return "NET FIRST GENERATION";
    default: return "NET CARD";
    }
}

/** Where BAR 0 is, 0 for none that can be used. It may have 64 bits (o:1296): then the next register is its high half.
 * @param config the function's page in configuration space. */
static inline uint64_t ip_net_registers(uint64_t config)
{
    const uint32_t bar = IP_NET_PCI_READ(config, 0x10);
    if ((bar & 1) || (bar >> 1 & 3) == 1 || (bar >> 1 & 3) == 3) return 0; /* DS p. 266 */
    return (uint64_t)((bar & 4) ? IP_NET_PCI_READ(config, 0x14) : 0) << 32 | (bar & ~(uint32_t)0xf);
}

/** Change some bits of a register. */
static inline void ip_net_bits(const IpNet *n, uint32_t at, uint32_t bits, uint32_t value)
{
    IP_NET_WRITE(n, at, (IP_NET_READ(n, at) & ~bits) | value);
}

/** Read words of the firmware's window that belong together. The firmware counts its changes in two halves: while they
 * differ it writes, and if they moved the words are of two states (o:1947, f2:53). iPXE reads without it.
 * @return 0: it was never quiet for IpNetMost, or does not answer. */
static inline int ip_net_window(const IpNet *n, uint32_t at, uint32_t *word)
{
    const uint64_t end = ip_clock_deadline(n->clock, IpNetMost);
    for (;;) {
        const int late = ip_clock_due(end);
        const uint32_t before = IP_NET_READ(n, IpNetTurn);
        if (before != ~0u && (before & 0xffff) == before >> 16) {
            *word = IP_NET_READ(n, at);
            if (IP_NET_READ(n, IpNetTurn) == before) return 1;
        }
        if (late) return 0;
        _mm_pause();
    }
}
/** Tell the firmware that the host has written into its window, and wait until it has read it (o:2306, f2:194, i:71).
 * @return 0: no answer in `units`. */
static inline int ip_net_commit(const IpNet *n, uint32_t units)
{
    IP_NET_WRITE(n, IpNetCommit, 1);
    return ip_net_wait(n, IpNetAck, 1, 0, units);
}

/** What the chip's firmware says of itself. Reads only. */
typedef struct {
    uint32_t version; /**< major 7:0, minor 15:8, build 31:16 (o:2039) */
    uint32_t speaks;  /**< its interface: 0 A0, 1 B0 in bits 3:0 (o:2046) */
    uint32_t base;    /**< the first row of the table that is the host's (o:2064) */
} IpNetFirmware;
/** @param f written whole; 0 for what was not read.
 * @return NULL, or as for ip_net_start(): "NET WINDOW", "NET VERSION", "NET INTERFACE", "NET FILTER BASE". */
static inline const char *ip_net_firmware(const IpNet *n, IpNetFirmware *f)
{
    uint32_t limits = 0;
    f->version = f->speaks = f->base = 0;
    if (!ip_net_window(n, IpNetVersion, &f->version) || !ip_net_window(n, IpNetInterface, &f->speaks) ||
        !ip_net_window(n, IpNetLimits, &limits)) return "NET WINDOW";
    f->base = (limits >> 16 & 0xff) * 8;
    if (!f->version || f->version == ~0u) return "NET VERSION";
    if ((f->speaks & 15) > 1) return "NET INTERFACE";
    return f->base + 64 > IpNetRows ? "NET FILTER BASE" : 0;
}
/** The chip's own address, which its firmware has put there. Reads only.
 * @param mac written also with a refusal. @return NULL or "NET ADDRESS": none, or one of a group (o:2361, fh:349). */
static inline const char *ip_net_own(const IpNet *n, uint8_t mac[6])
{
    const uint32_t low = IP_NET_READ(n, IpNetMac), high = IP_NET_READ(n, IpNetMac + 4);
    for (unsigned i = 0; i < 6; ++i) mac[i] = (uint8_t)(i < 4 ? low >> 8 * i : high >> 8 * (i - 4));
    return (low & 1) || !(low & 0xffffff) ? "NET ADDRESS" : 0;
}

/** End every transfer, whoever began it: the chip may still have the rings of the firmware's driver.
 * In the order of OpenBSD (o:3709): interrupts, buffers, rings. Then bus mastering, and the question of the head.
 * @return NULL: no request is open and none can begin; "NET RINGS ON": a ring does not go off; "NET COMMAND";
 *         "NET EXPRESS": the capability with the answer is not there (any more); "NET PENDING". Everything is tried
 *         also behind a failure. */
static inline const char *ip_net_quiet(const IpNet *n)
{
    const char *why = 0;
    IP_NET_WRITE(n, IpNetMask, ~0u);
    ip_net_bits(n, IpNetStoreIn, 1, 0);
    ip_net_bits(n, IpNetStoreOut, 1, 0);
    for (uint32_t i = 0; i < IpNetChipRings; ++i) {
        ip_net_bits(n, IpNetIn + 0x20 * i + IpNetRing, IP_NET_ON, 0);
        ip_net_bits(n, IpNetOut + 0x40 * i + IpNetRing, IP_NET_ON, 0);
    }
    for (uint32_t i = 0; i < IpNetChipRings; ++i)
        if ((IP_NET_READ(n, IpNetIn + 0x20 * i + IpNetRing) | IP_NET_READ(n, IpNetOut + 0x40 * i + IpNetRing)) & IP_NET_ON)
            why = "NET RINGS ON";
    if (!ip_net_command(n, 0) && !why) why = "NET COMMAND";
    const uint32_t express = ip_net_capability(n, 0x10);
    if (!express) return why ? why : "NET EXPRESS";
    const uint64_t end = ip_clock_deadline(n->clock, IpNetMost);
    while (IP_NET_PCI_READ(n->config, express + 8) >> 21 & 1) {
        if (ip_clock_due(end)) return why ? why : "NET PENDING";
        _mm_pause();
    }
    return why;
}
/** Let the chip forget the descriptors that it has fetched; every ring is off. Each change of the bit asks for it, and
 * another one says that it is done (fh:62, fl:1721). Whether that one falls in between nobody says: if it stays from
 * the time before, the wait is empty, as it is in FreeBSD. OpenBSD does not wait (o:3650), iPXE does not do it.
 * So the bit is read back: if the chip has lost the change, the "done" is an old one. Both BSDs rely on it that the
 * bit can be read, for they turn over what they read.
 * @return NULL or "NET CACHE". */
static inline const char *ip_net_forget(const IpNet *n)
{
    const uint32_t before = IP_NET_READ(n, IpNetForget);
    if (before == ~0u) return "NET CACHE";
    IP_NET_WRITE(n, IpNetForget, before ^ 1);
    const uint32_t after = IP_NET_READ(n, IpNetForget);
    if (after == ~0u || !((before ^ after) & 1)) return "NET CACHE";
    return ip_net_wait(n, IpNetForgot, 1, 1, IpNetMost) ? 0 : "NET CACHE";
}

/** Start the chip's own firmware anew: this is the reset of this generation (i:112, o:1984, f2:88).
 * The drivers differ in what is a failure: bits 27 to 29 (i:160, f2:127) or 29 alone (o:2013). All three count.
 * Bus mastering is off here, and none of the three takes care to have it so. If the chip's firmware needs it to boot,
 * the start ends in one of these names, and nobody's memory was written.
 * If the chip loses the write that asks for the boot, the bits of the boot before may count for this one: nobody says
 * that they go away at once.
 * @return NULL; "NET RESET": it does not begin; "NET FIRMWARE FAILED"; "LINK WANTS FIRMWARE": the board has none for
 *         the chip, the host would have to load one, and there is none here (i:168, o:2019); "NET FIRMWARE TIME";
 *         "NET NO ANSWER". */
static inline const char *ip_net_boot(const IpNet *n)
{
    IP_NET_WRITE(n, IpNetAskClear, 1); /* o:1984, f2:96; iPXE does not */
    IP_NET_WRITE(n, IpNetBoot, 1);
    if (!ip_net_wait(n, IpNetBoot, IpNetBegun, IpNetBegun, IpNetBeginMost)) return "NET RESET";
    const uint64_t end = ip_clock_deadline(n->clock, IpNetBootMost);
    for (;;) {
        const int late = ip_clock_due(end);
        const uint32_t boot = IP_NET_READ(n, IpNetBoot), ask = IP_NET_READ(n, IpNetAsk);
        if (boot != ~0u && ask != ~0u) {
            if (boot & IpNetFailed) return "NET FIRMWARE FAILED";
            if (ask & 1) return "LINK WANTS FIRMWARE";
            if (boot & IP_NET_ON) return 0;
            if (late) return "NET FIRMWARE TIME";
        } else if (late) return "NET NO ANSWER";
        _mm_pause();
    }
}

/** One row of the table that decides about a received frame. The chip gives a frame a tag for each filter it has met;
 * a row counts if the tag is the same in the bits of its mask (o:3947, fh:631). Its right to write is asked for each
 * row, as both do. @return NULL or "NET TABLE OWNER". */
static inline const char *ip_net_row(const IpNet *n, uint32_t row, uint32_t tag, uint32_t mask, uint32_t action)
{
    if (!ip_net_wait(n, IpNetTableOwner, ~0u, 1, IpNetMost)) return "NET TABLE OWNER";
    IP_NET_WRITE(n, IpNetTable + 0x10 * row, tag);
    IP_NET_WRITE(n, IpNetTable + 0x10 * row + 4, mask);
    IP_NET_WRITE(n, IpNetTable + 0x10 * row + 8, action);
    IP_NET_WRITE(n, IpNetTableOwner, 1);
    return 0;
}

/** What the chip takes: frames to its own address and to all, without a VLAN tag. As OpenBSD does with one queue
 * (o:2601); iPXE takes everything (ia:198), and FreeBSD spreads over queues.
 * @param base the first row that is the host's, from the firmware. @return NULL or "NET TABLE OWNER". */
static inline const char *ip_net_filter(const IpNet *n, uint32_t base)
{
    ip_net_bits(n, IpNetStoreIn, 1 << 8 | 3 << 4, 0); /* one class, no flow control; o:2606 */
    /* Every hash leads to ring 0, for the rows below spread by a hash (o:2686), and a ring that is off would swallow
     * the frame. OpenBSD leaves the 64 as they are when it has one queue (o:2911). */
    IP_NET_WRITE(n, IpNetSpread, 0);
    ip_net_bits(n, IpNetHash, 1 << 12 | 0x1ff, 0x1ff); /* o:2610, 2915 */
    for (uint32_t i = 0; i < IpNetTargets; ++i) IP_NET_WRITE(n, IpNetTarget + 4 * i, 0);
    IP_NET_WRITE(n, IpNetPriority, 0);

    /* The address: the first two bytes in the high half, 1 "to the host", tag 1 (o:2725 to 2739). */
    const uint8_t *mac = n->mac;
    for (uint32_t i = 0; i < IpNetOwns; ++i) IP_NET_WRITE(n, IpNetOwnHigh + 8 * i, 0);
    IP_NET_WRITE(n, IpNetOwnLow, (uint32_t)mac[2] << 24 | mac[3] << 16 | mac[4] << 8 | mac[5]);
    IP_NET_WRITE(n, IpNetOwnHigh, IP_NET_ON | 1 << 22 | 1 << 16 | mac[0] << 8 | mac[1]);
    for (uint32_t i = 1; i < 8; ++i) IP_NET_WRITE(n, IpNetMulti + 4 * i, 0);
    IP_NET_WRITE(n, IpNetMultiMask, 0);
    IP_NET_WRITE(n, IpNetMulti, 0x00010fff); /* bit 31, on, is 0; o:2652 */
    IP_NET_WRITE(n, IpNetVlanTypes, 0x88a88100); /* o:2655, fh:714 */
    IP_NET_WRITE(n, IpNetVlan, 1 << 3 | 1 << 2 | 1 << 1); /* o:2659; row 1 drops the ones with a tag */
    IP_NET_WRITE(n, IpNetCastTag, 1);
    IP_NET_WRITE(n, IpNetCast, 0xffffu << 16 | 1 << 12 | 1); /* o:2701, fh:757; bit 3, every address, is 0 */
    IP_NET_WRITE(n, IpNetTables, 0xffff); /* o:2669 */

    /* 1 is "drop", 181h "class 0, by hash" (h2:83 to 95). */
    const char *why = ip_net_row(n, base, 0, 0x6f, 1); /* neither an address of ours nor multicast; o:2676 */
    if (!why) why = ip_net_row(n, base + 1, 0, 0x7c00, 1); /* neither a known VLAN nor untagged; o:2679 */
    for (uint32_t i = 0; i < 8 && !why; ++i) why = ip_net_row(n, base + 56 + i, i << 29, 7u << 29, 0x181); /* o:2683 */
    /* iPXE writes bit 0 and nothing else (ia:242, iah:88), both BSDs bit 11 (o:2550, h2:122). iPXE takes every
     * address by the old filter, so its bit may do nothing. A wrong one costs the frames. */
    if (!why) ip_net_bits(n, IpNetEngine, IpNetEngineOn, IpNetEngineOn);
    return why;
}

/** The chip's packet buffers and the order of sending, for one class, as both BSDs (o:2820, fh:446). iPXE gives the
 * first generation's sizes (iah:106, 130), more than the other two say there is (h2:53). */
static inline void ip_net_stores(const IpNet *n)
{
    IP_NET_WRITE(n, IpNetRate, 0xa); /* bit 31 off; o:2827 */
    IP_NET_WRITE(n, IpNetByGuest, 0);
    IP_NET_WRITE(n, IpNetByPlace, 0);
    IP_NET_WRITE(n, IpNetByData, 0);
    IP_NET_WRITE(n, IpNetDataShare, 0xfff0u << 16 | 0x640);
    IP_NET_WRITE(n, IpNetPlaceShare, 0x50 << 16 | 0x1e);
    /* Sizes in KiB; the marks are 66 and 50 of 100 of it in units of 32 bytes. Bit 31, pause frames, is 0. */
    IP_NET_WRITE(n, IpNetStoreOutSize, 128);
    IP_NET_WRITE(n, IpNetStoreOutMarks, (128 * 32 * 66 / 100) << 16 | 128 * 32 * 50 / 100);
    IP_NET_WRITE(n, IpNetStoreInSize, 192);
    IP_NET_WRITE(n, IpNetStoreInMarks, (192 * 32 * 66 / 100) << 16 | 192 * 32 * 50 / 100);
    /* Eight rings a class (o:2882, fh:512). */
    for (uint32_t i = 0; i < 8; ++i) IP_NET_WRITE(n, IpNetClassOut + 4 * i, i / 2 * 0x01010101u);
    for (uint32_t i = 0; i < 4; ++i) IP_NET_WRITE(n, IpNetClassIn + 4 * i, i * 0x11111111u);
}

/** Give a place to the chip again: the chip has written over the address. */
static inline void ip_net_give(IpNet *n, uint32_t i)
{
    n->rings->in[i].at = (uint64_t)(uintptr_t)n->rings->get[i];
    n->rings->in[i].rest = 0;
}
/** Tell a ring where it is, while it is off, and find its first place. iPXE and FreeBSD take 0; OpenBSD reads the head
 * to receive and the tail to send (o:3051, 3001). Here the head decides for both and the tail is put there, so the ring
 * is empty: with a head elsewhere the chip would send places that nobody has filled.
 * @param ring its first register. @return the place, IpNetPlaces or more: it is none of this ring. */
static inline uint32_t ip_net_ring(const IpNet *n, uint32_t ring, const IpNetPlace *places)
{
    const uint64_t at = (uint64_t)(uintptr_t)places;
    IP_NET_WRITE(n, ring, (uint32_t)at);
    IP_NET_WRITE(n, ring + 4, (uint32_t)(at >> 32));
    /* The length in units of 8 from bit 3 on. No header apart (28), no VLAN tag taken out (29), no reset (25). */
    IP_NET_WRITE(n, ring + IpNetRing, IpNetPlaces / 8 << 3);
    const uint32_t head = IP_NET_READ(n, ring + IpNetHead) & IpNetAhead;
    if (head < IpNetPlaces) IP_NET_WRITE(n, ring + IpNetTail, head);
    return head;
}
/** Has a ring that is off kept its address and length? A chip that was silent for a moment has lost what was written
 * then, and the ring would run in memory that is not ours. None of the three asks; the length is 12:3 (fi:351, 2358).
 * @param ring, places as for ip_net_ring(). */
static inline int ip_net_ring_kept(const IpNet *n, uint32_t ring, const IpNetPlace *places)
{
    const uint64_t at = (uint64_t)(uintptr_t)places;
    return IP_NET_READ(n, ring) == (uint32_t)at && IP_NET_READ(n, ring + 4) == (uint32_t)(at >> 32) &&
           (IP_NET_READ(n, ring + IpNetRing) & (IP_NET_ON | 0x1ff8)) == IpNetPlaces / 8 << 3;
}

/** Take the chip over and start it. IpNetStartMost at the longest.
 * @param n         written whole. After a failure only ip_net_stop() may get it. Not a second time without
 *                  ip_net_stop() in between: it would forget that the chip has the rings.
 * @param config    the function's page in configuration space.
 * @param registers BAR 0, mapped uncached for IpNetRegisters bytes; see ip_net_registers().
 * @return NULL, or the name of the stop, and then the chip has none of our addresses in use once
 *         ip_net_stop() has returned NULL:
 *         "NET CARD", "NET FIRST GENERATION" see ip_net_known();
 *         "NET BAR"        `registers` is not where BAR 0 is, or the chip lost it on its way to D0;
 *         "NET RINGS"      the memory is not on a page boundary;
 *         "NET POWER"      it does not come to D0;
 *         "NET EXPRESS"    it has no PCI Express capability, so it could not be asked for open requests;
 *         "NET COMMAND"    its command register does not keep what was written;
 *         "NET NO ANSWER"  its registers read as ones;
 *         "NET INTERRUPTS" the reset of its interrupts does not end;
 *         "NET WINDOW"     the firmware's window never holds still;
 *         "NET VERSION"    the firmware does not say which it is;
 *         "NET INTERFACE"  its interface is neither of the two that the BSDs know, A0 and B0 (o:2046, h2:234). They
 *                          go on with a third one, but the window's places might mean something else there;
 *         "NET FILTER BASE" there is no room for our rows in the table (fh:635; o does not look);
 *         "NET SETTINGS"   the firmware does not take what was written;
 *         "NET ADDRESS"    it has no address of its own;
 *         "NET RING HEAD"  a ring that is off does not begin at one of its places;
 *         "NET RING ADDRESS" a ring does not give back the address or the length that it got;
 *         "NET RING SIZE"  nor the size of its places;
 *         and those of ip_net_quiet(), ip_net_forget(), ip_net_boot() and ip_net_row(). */
static inline const char *ip_net_start(IpNet *n, uint64_t config, uint64_t registers, IpNetRings *rings,
                                       const IpClock *clock)
{
    uint32_t rates = 0;
    IpNetFirmware firmware;
    n->registers = 0;
    n->config = config;
    n->rings = 0; /* until the chip's firmware gets the first setting of ours: ip_net_stop() asks */
    n->clock = clock;
    n->in = n->out = n->sent = n->inside = n->errors = n->spans = n->lengths = 0;
    n->left = 0;
    n->boot = 0;
    const char *why = ip_net_known(IP_NET_PCI_READ(config, 0), &rates);
    if (why) return why;
    if ((uintptr_t)rings & 0xfff) return "NET RINGS";

    const uint32_t power = ip_net_capability(n, 0x01);
    if (power) { /* PMCSR (DS p. 270): D0, PME_En off, a 1 clears PME_Status */
        const uint32_t state = IP_NET_PCI_READ(config, power + 4) & 3;
        IP_NET_PCI_WRITE16(config, power + 4, 0x8000);
        if (state) ip_net_rest(n, IpNetWake);
        if (IP_NET_PCI_READ(config, power + 4) & 3) return "NET POWER";
    }
    if (!registers || ip_net_registers(config) != registers) return "NET BAR";
    const uint32_t message = ip_net_capability(n, 0x05), vectors = ip_net_capability(n, 0x11);
    const uint32_t express = ip_net_capability(n, 0x10);
    if (!express) return "NET EXPRESS";
    if (message) IP_NET_PCI_WRITE16(config, message + 2, IP_NET_PCI_READ(config, message) >> 16 & ~1u);
    if (vectors) IP_NET_PCI_WRITE16(config, vectors + 2, IP_NET_PCI_READ(config, vectors) >> 16 & 0x7fff);
    const uint32_t was = IP_NET_PCI_READ(config, 4) & 4;
    if (!ip_net_command(n, was)) return "NET COMMAND"; /* transfers as they were: ip_net_quiet() ends them */
    n->registers = registers;
    if (IP_NET_READ(n, IpNetBoot) == ~0u) return "NET NO ANSWER";

    why = ip_net_quiet(n);
    if (!why) why = n->boot = ip_net_boot(n);
    if (why) return why;
    /* The interrupts (o:2080, fh:424): bit 29 off, 31 on, which goes off by itself. Then 29 again (o:2555, ia:176). */
    ip_net_bits(n, IpNetIrq, 1 << 29, 1u << 31);
    if (!ip_net_wait(n, IpNetIrq, 1u << 31, 0, IpNetMost)) return "NET INTERRUPTS";
    IP_NET_WRITE(n, IpNetIrq, 1 << 29);
    IP_NET_WRITE(n, IpNetMask, ~0u);
    /* Again behind the boot: nobody says what it leaves on, and our addresses are not in place yet. */
    why = ip_net_quiet(n);
    if (!why) why = ip_net_forget(n);
    if (why) return why;
    IP_NET_PCI_WRITE16(config, express + 8, IP_NET_PCI_READ(config, express + 8) & 0xffff & ~(1u << 11 | 1u << 4));
    if (IP_NET_PCI_READ(config, express + 8) & (1u << 11 | 1u << 4)) return "NET COMMAND";

    why = ip_net_firmware(n, &firmware);
    if (why) return why;

    /* The settings: active, and the link down as in iPXE (i:96 to 107). The longest frame is OpenBSD's (o:2324); the
     * other two allow 16352. The policy is FreeBSD's (f2:217): what the firmware lets through is accepted and goes by
     * class, to class 0, and nobody asks for all. OpenBSD has it too, with a `~` missing in o:2332; iPXE leaves it.
     * Bit 13 of the mode, which iPXE sets without a name, stays as it is. */
    n->rings = rings;
    ip_net_bits(n, IpNetMode, 0xf, IpNetModeActive);
    IP_NET_WRITE(n, IpNetMtu, 2048 + 14);
    ip_net_bits(n, IpNetPolicy, 0x007c0000 | 0x00007c00 | 0x0000007c | 3,
                0x00800000 | 0x00010000 | 0x00008000 | 0x00000100 | 0x00000080);
    IP_NET_WRITE(n, IpNetOptions, 0);
    if (!ip_net_commit(n, IpNetAckMost)) return "NET SETTINGS";
    why = ip_net_own(n, n->mac);
    if (why) return why;

    /* Sending (o:2526 to 2597): the clock's ratio by the version of the logic; classes on (8) and mapped by ring (9),
     * short frames filled up (2), its clock never gated (5). No sums, no cutting, no joining, no hints for a cache. */
    const uint32_t fpga = IP_NET_READ(n, IpNetFpga);
    ip_net_bits(n, IpNetLaunch, 0xff00, (fpga < 0x01000000 ? 1 : fpga >= 0x01008502 ? 2 : 4) << 8);
    ip_net_bits(n, IpNetStoreOut, 1 << 5, 1 << 9 | 1 << 8 | 1 << 2);
    IP_NET_WRITE(n, IpNetSumsIn, 0);
    IP_NET_WRITE(n, IpNetJoinIn, 0);
    IP_NET_WRITE(n, IpNetSumsOut, 0);
    IP_NET_WRITE(n, IpNetCutOut, 0);
    ip_net_bits(n, IpNetHintsIn, 1u << 31 | 0xf, 0);
    ip_net_bits(n, IpNetHintsOut, 1u << 31 | 0xf, 0);
    IP_NET_WRITE(n, IpNetHintIn, 0);
    IP_NET_WRITE(n, IpNetHintOut, 0);
    why = ip_net_filter(n, firmware.base);
    if (why) return why;
    ip_net_stores(n);

    /* The rings. The write-back is switched on as in iPXE, which looks at the descriptors too (ia:185, 188, and
     * fh:613, 722); in OpenBSD it is an interrupt that is off (o:1525). */
    for (uint32_t i = 0; i < IpNetPlaces; ++i) {
        ip_net_give(n, i);
        rings->out[i].at = rings->out[i].rest = 0;
    }
    ip_net_bits(n, IpNetBackIn, 1 << 2, 1 << 2);
    ip_net_bits(n, IpNetBackOut, 1 << 1, 1 << 1);
    n->in = ip_net_ring(n, IpNetIn, rings->in);
    n->out = n->sent = ip_net_ring(n, IpNetOut, rings->out);
    if (n->in >= IpNetPlaces || n->out >= IpNetPlaces) return "NET RING HEAD";
    IP_NET_WRITE(n, IpNetIn + IpNetSize, IpNetBuffer / 1024); /* and no header apart; o:3036 */
    IP_NET_WRITE(n, IpNetOut + IpNetSize, 0);                 /* each place is written back at once; o:3003 */

    /* Our addresses are in place: from here on the chip may start transfers. The rings go on with their whole value:
     * a silent chip reads as ones, and those would be a length. A larger size would let it write behind a place; the
     * size is 4:0 (fi:239). That of a header is not asked: no header goes apart, and the BSDs have it at different
     * bits (fi:296, o:318). */
    if (!ip_net_ring_kept(n, IpNetIn, rings->in) || !ip_net_ring_kept(n, IpNetOut, rings->out))
        return "NET RING ADDRESS";
    if ((IP_NET_READ(n, IpNetIn + IpNetSize) & 0x1f) != IpNetBuffer / 1024) return "NET RING SIZE";
    if (!ip_net_command(n, 1)) return "NET COMMAND";
    IP_NET_WRITE(n, IpNetOut + IpNetRing, IP_NET_ON | IpNetPlaces / 8 << 3);
    IP_NET_WRITE(n, IpNetIn + IpNetRing, IP_NET_ON | IpNetPlaces / 8 << 3);
    ip_net_bits(n, IpNetStoreOut, 1, 1);
    ip_net_bits(n, IpNetStoreIn, 1, 1);
    IP_NET_WRITE(n, IpNetIn + IpNetTail, (n->in + IpNetPlaces - 1) % IpNetPlaces);
    /* The link last (ia:247). Every speed of this chip, no half duplex, which OpenBSD offers (o:2410), no pause
     * frames, no sleeping between frames (EEE); a lower speed on a bad cable (i:186). */
    IP_NET_WRITE(n, IpNetOptions, rates | IpNetDownshift | IpNetLinkUp);
    return ip_net_commit(n, IpNetAckMost) ? 0 : "NET SETTINGS";
}

/** The speed of the link in Mb/s, 0 for no partner or a chip that does not answer. The BSDs look at the rate alone
 * (o:2458, f2:336), iPXE wants the state too (i:207), and so it is here. */
static inline uint32_t ip_net_speed(const IpNet *n)
{
    static const uint16_t rate[] = {0, 10, 100, 1000, 2500, 5000, 10000}; /* h2:255 */
    const uint32_t link = IP_NET_READ(n, IpNetLink), i = link >> 4 & 15;
    return link == ~0u || !(link & 15) || i >= sizeof rate / sizeof *rate ? 0 : rate[i];
}
/** Is there a partner at the other end of the cable? The negotiation takes its time behind a start. */
static inline int ip_net_up(IpNet *n) { return ip_net_speed(n) != 0; }

/** Give the frame's place back to the chip. The tail is the place that was just given back: the chip owns
 * everything before it (ia:117, o:3118). */
static inline void ip_net_taken(IpNet *n)
{
    ip_net_give(n, n->in);
    _ReadWriteBarrier(); /* the descriptor before the tail; the processor keeps that order for an uncached write */
    IP_NET_WRITE(n, IpNetIn + IpNetTail, n->in);
    n->in = (n->in + 1) % IpNetPlaces;
}
/** The next frame that has come. Frames with an error, of more than one place or of a wrong length are
 * dropped and counted here. It looks at each place once at most.
 * @param bytes its length without the check sequence, 1 to IpNetFrame; written on success only.
 * @return NULL: none. Else valid and unchanged until ip_net_taken(), which has to come before the next call. */
static inline const uint8_t *ip_net_take(IpNet *n, uint32_t *bytes)
{
    for (uint32_t left = IpNetPlaces; left; --left) {
        const uint64_t rest = n->rings->in[n->in].rest;
        if (!(rest & IP_NET_DONE)) return 0; /* ia:417, fr:266 */
        _ReadWriteBarrier(); /* the first half and the frame behind the word that says "done" */
        const uint32_t length = rest >> 16 & 0xffff, spans = n->inside || !(rest & IP_NET_LAST);
        const int bad = (rest & IP_NET_BAD) || (n->rings->in[n->in].at & IP_NET_TORN); /* o:3221, fr:337 */
        n->inside = !(rest & IP_NET_LAST);
        if (!spans && !bad && length && length <= IpNetFrame) {
            *bytes = length;
            return n->rings->get[n->in];
        }
        if (!n->inside) {
            if (spans) ++n->spans;
            else if (bad) ++n->errors;
            else ++n->lengths;
        }
        ip_net_taken(n);
    }
    return 0;
}

/** Has the chip fetched every frame that was given to it? iPXE gives a buffer back at this bit (ia:386), the BSDs ask
 * the head (o:3278, fr:585). It does not say that the frame is on the cable. Without a partner frames may stay, so
 * the caller bounds its wait. */
static inline int ip_net_idle(IpNet *n)
{
    while (n->sent != n->out && n->rings->out[n->sent].rest & IP_NET_SENT) n->sent = (n->sent + 1) % IpNetPlaces;
    return n->sent == n->out;
}
/** A place for a frame of up to IpNetFrame bytes, the same one until ip_net_send().
 * @return NULL: the ring is full. One place stays empty (ia:104). */
static inline uint8_t *ip_net_room(IpNet *n)
{
    (void)ip_net_idle(n);
    return (n->out + 1) % IpNetPlaces == n->sent ? 0 : n->rings->put[n->out];
}
/** Send what was written into the last ip_net_room(), which was not NULL. A short frame is filled up with zeros here
 * as well as by the chip, so that nothing of an older frame can go out behind it.
 * @param bytes IpNetLeast to IpNetFrame, without the check sequence; another length is not sent. */
static inline void ip_net_send(IpNet *n, uint32_t bytes)
{
    if (bytes < IpNetLeast || bytes > IpNetFrame) return;
    IpNetPlace *place = &n->rings->out[n->out];
    volatile uint8_t *frame = n->rings->put[n->out]; /* volatile: no memset call without a C runtime */
    for (; bytes < IpNetFill; ++bytes) frame[bytes] = 0;
    place->at = (uint64_t)(uintptr_t)frame;
    place->rest = (uint64_t)bytes << 46 | (uint64_t)bytes << 4 | IP_NET_SEND;
    n->out = (n->out + 1) % IpNetPlaces;
    _ReadWriteBarrier();
    IP_NET_WRITE(n, IpNetOut + IpNetTail, n->out);
}

/** Stop the chip: link down, no transfer, no ring. Frames that it has not sent yet are lost; nobody waits for a cable.
 * If its firmware got any setting of ours it is started anew behind that, as iPXE and FreeBSD do (ia:282, fm:855), so
 * that the next driver finds the settings of a boot. If that fails the next driver has to do it: n->boot has the name,
 * and the answer here is about the memory alone. A chip that is not quiet is not started anew: nobody knows what it
 * does then.
 * Both of them free their memory right behind the boot. Here the chip is made quiet once more, as at the start, for
 * nobody says what a boot leaves on; and our addresses go, for nobody says that it takes them away. None of the three
 * reads those registers: if a chip does not give back the 0, the answer is no. IpNetStopMost at the longest.
 * @return NULL: the memory of the rings is the caller's again. No request is open, bus mastering and every ring are off,
 *         and no ring has our address. Otherwise the name of what failed, one of ip_net_quiet() and ip_net_forget(),
 *         "NET RING ADDRESS" or "NET NO ANSWER", and the chip may still read and write the rings: nobody else may use
 *         that memory until the machine is reset. A second call says the same and touches nothing. */
static inline const char *ip_net_stop(IpNet *n)
{
    if (!n->registers) return n->left;
    if (IP_NET_READ(n, IpNetBoot) == ~0u) {
        (void)ip_net_command(n, 0);
        n->boot = n->left = "NET NO ANSWER";
    } else {
        if (n->rings) { /* i:192. Nothing below rests on the firmware's answer: it may have crashed */
            n->boot = "NOT STARTED";
            IP_NET_WRITE(n, IpNetOptions, 0);
            (void)ip_net_commit(n, IpNetMost);
        }
        n->left = ip_net_quiet(n);
        if (n->rings && !n->left) n->left = ip_net_forget(n);
        if (n->rings && !n->left) {
            n->boot = ip_net_boot(n);
            n->left = ip_net_quiet(n);
        }
        if (n->rings && !n->left) {
            uint32_t rest = 0;
            for (uint32_t half = 0; half < 8; half += 4) {
                IP_NET_WRITE(n, IpNetIn + half, 0);
                IP_NET_WRITE(n, IpNetOut + half, 0);
                rest |= IP_NET_READ(n, IpNetIn + half) | IP_NET_READ(n, IpNetOut + half);
            }
            if (rest) n->left = "NET RING ADDRESS";
        }
    }
    n->registers = 0;
    return n->left;
}
#endif
