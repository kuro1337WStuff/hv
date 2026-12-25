/** @file What a guest could do to bring a device back that ip_shut.h has closed, without touching it:
 * give the buses other numbers, move configuration space in memory, or send the machine to sleep and
 * wake up without the hypervisor.
 *
 * Each of these is a stop by name, and only if it is really asked for: what writes the old value
 * goes on, and so does a guest that gives a bridge its old numbers back after a reset.
 *  - Bus numbers, 18h to 1Ah of a visible bridge on the way. Its pages are read-only in the nested
 *    map, so a write is a nested page fault (APM p. 1038) and a read has no exit; CF8h and CFCh exit
 *    already. Every other write is carried out.
 *  - C001_0058h. A write exits by the permission map. Only CPL 0 can execute WRMSR.
 *  - PM1 control. Its upper byte exits, which holds SLP_TYP and SLP_EN (ACPI p. 153). A program
 *    in user mode gets there only if the kernel gave it the port.
 *
 * Limits, in plain words:
 *  - On two other processor models PM1 control also answers in memory, and its port can be moved
 *    (N8 of the design). Neither is watched: a guest at CPL 0 that does it sleeps unseen.
 *  - Hibernation, and "Shut down" with Fast Startup on, are sleep to the hypervisor and end in LINK
 *    SLEEP ASKED if the guest sets a waking vector for them, as it does before S1 to S4 (ACPI p. 901).
 *    They have to be off in the guest.
 *  - A guest that sets a waking vector and then switches the machine off is stopped as if it had
 *    asked for sleep: the hypervisor cannot tell the two apart by the value of SLP_TYP, which only
 *    AML explains.
 *  - With a PM1b the write to the first block waits for the one to the second. A guest that never
 *    makes that one stays awake.
 *
 * "ACPI p." is a physical page of ACPI 6.6, "PPR p." of 57896 Rev. 3.00, which speaks for Family 1Ah
 * Model 44h B0 only, "TI p." of the XIO2001 data sheet SCPS212J, "APM p." of the volumes 1-5 PDF
 * (24593 Rev. 3.46), which does not list C001_0058h.
 *
 * Pure. Host test: lab/tests/ip_shut_moves_test.c. */
#ifndef HV_IP_SHUT_MOVES_H
#define HV_IP_SHUT_MOVES_H
#include <intrin.h>
#include "ip_look_link.h"    /* ip_link_base(), IpLinkSleep */
#include "ip_smp.h"          /* IpSmpCpu */
#include "stock_exit_ioio.h" /* StockIoio */

/* ---- bus numbers ---- */
enum { IpShutBuses = 0x18 }; /**< primary, secondary, subordinate in three bytes (TI p. 49) */
/** Would this write give a bridge another bus number? By memory or by port; a write may cover them in
 * part. Each byte may be what the register holds, or what it held at the start.
 *
 * The second is for a bridge that was reset. A hot reset clears every bit that is neither sticky nor
 * loaded from the EEPROM (TI p. 27). The three bytes have no such mark (TI pp. 42, 49), so they read 0
 * until the guest writes the old ones back, as without the hypervisor. The bit for a secondary bus reset
 * resets what is behind a bridge and not the bridge itself (TI pp. 27, 56).
 *
 * What is closed reads as ones all the time. The device behind the bridge does not answer meanwhile,
 * neither to the guest nor to the hypervisor: by the secondary and the subordinate number the bridge
 * decides what it passes on (TI p. 49), and 0 in both is taken for no bus behind it. With only some of
 * the bytes back, each number is the old one or 0. No request for bus 0 comes to a bridge from above
 * (from memory of the PCI specification), so the device answers at its old place, which is closed, or
 * nowhere. TI describes one bridge; that others do the same is an assumption.
 *
 * Ones in the whole register are no numbers but a bridge that does not answer, because one above it was
 * reset. They are not taken for what it holds: another processor could bring it back between the look
 * and the write.
 * @param offset of the first byte in the function's 4 KiB.
 * @param bytes  1, 2 or 4.
 * @param buses  the register at 18h as it is now.
 * @param first  the same at the start.
 * @return NULL, or "LINK BUSES MOVED". */
static inline const char *ip_shut_bus_write(uint32_t offset, uint32_t bytes, uint32_t value, uint32_t buses, uint32_t first)
{
    for (uint32_t i = 0; i < bytes; ++i) {
        const uint32_t n = offset + i - IpShutBuses, byte = value >> 8 * i & 0xff;
        if (n >= 3 || byte == (first >> 8 * n & 0xff)) continue;
        if (buses == 0xffffffffu || byte != (buses >> 8 * n & 0xff)) return "LINK BUSES MOVED";
    }
    return 0;
}
/** The same for a write that touches CFCh to CFFh. It may begin below them.
 *
 * On the model of the PPR bits 27:24 of CF8h are more of the register number (p. 42). Another machine
 * may not know them and write the register without them. So they are left out here: a write that would
 * change a bus number on either machine is judged as one.
 * @param address what CF8h holds, with bit 31 set and the place of a visible bridge.
 * @param buses   the register at 18h as it is now. @param first the same at the start.
 * @return NULL, or "LINK BUSES MOVED". */
static inline const char *ip_shut_port_write(uint32_t address, uint32_t port, uint32_t bytes, uint32_t value, uint32_t buses,
                                             uint32_t first)
{
    const char *why = 0;
    for (uint32_t i = 0; i < bytes && !why; ++i) {
        const uint32_t n = port + i - 0xcfc;
        if (n < 4) why = ip_shut_bus_write((address & 0xfc) + n, 1, value >> 8 * i & 0xff, buses, first);
    }
    return why;
}
/** Can this store be carried out in configuration space? Not one that crosses a doubleword, whose
 * result is undefined on the one model that the PPR describes (p. 41); for any other machine that is an
 * assumption. So one of 8 bytes is always a stop: two writes of 4 would be a result that no manual
 * gives, and one of 8 could change a bus number in a way that cannot be judged here.
 * @return NULL, or "PCI STORE FORM". */
static inline const char *ip_shut_store_fits(uint32_t offset, uint32_t bytes)
{
    return (offset & 3) + bytes > 4 ? "PCI STORE FORM" : 0;
}

/* ---- the base of configuration space in memory ---- */
/** The buses of the MCFG entry that ip_pci_mcfg() has taken: segment 0 and this base. Its layout is
 * described there.
 * @return how many from bus 0 on, 0 if there is no such entry or it begins at another bus. */
static inline uint32_t ip_shut_mcfg_buses(const uint8_t *table, uint32_t len, uint64_t memory)
{
    for (uint32_t at = 44; at <= len && len - at >= 16; at += 16)
        if (stock_smp_le64(table + at) == memory && !table[at + 8] && !table[at + 9] && !table[at + 10])
            return table[at + 11] + 1u;
    return 0;
}
/** Judge C001_0058h of one processor. On the model of the PPR each core has its own (p. 210); on others
 * that is not known, so every processor is asked.
 *
 * With Enable the register has to say what MCFG says. Without it nothing is wrong yet: a machine may
 * decode the range elsewhere. Then the caller compares registers read both ways on this processor,
 * and a difference is PCI MCFG DIFFERS.
 * @param fault the first processor could not read it.
 * @param first what the first processor holds. @param value what this one holds.
 * @param memory, buses of MCFG.
 * @return NULL, or "LINK BASE". */
static inline const char *ip_shut_base(int fault, uint64_t first, uint64_t value, uint64_t memory, uint32_t buses)
{
    const IpLinkBase b = ip_link_base(value);
    if (fault || value != first) return "LINK BASE";
    return b.enabled && (b.base != memory || b.buses != buses) ? "LINK BASE" : 0;
}
/** The guest writes it. The old value is not written either: nothing would change.
 * @return NULL, or "LINK BASE MOVED". */
static inline const char *ip_shut_base_write(uint64_t now, uint64_t value) { return value == now ? 0 : "LINK BASE MOVED"; }

/* ---- sleep ---- */
/** Numbers only (ip_image.h). */
typedef struct {
    uint32_t blocks;           /**< PM1a, or PM1a and PM1b */
    uint16_t port[2];          /**< of PM1 control */
    uint32_t tables;           /**< one FACS, or two: ip_shut_sleep_second() */
    uint64_t facs[2];          /**< the 64 bytes of each are in one page */
    volatile int64_t asked[2]; /**< the write with SLP_EN to each block: IP_SHUT_ASKED, bytes at bit
                                *   48, port at bit 32, value */
} IpShutSleep;
#define IP_SHUT_ASKED (INT64_C(1) << 56)
enum { IpShutSlpEn = 0x20 }; /**< SLP_EN, bit 13, in the byte at port + 1 (ACPI p. 153) */

static inline int ip_shut_facs_fits(uint64_t at) { return !(at >> 47) && (at & 0xfff) <= 0x1000 - 64; }
/** Can sleep be watched on this machine?
 * @param why  the answer of ip_link_sleep(). @param from what it has filled.
 * @param s    zeroed.
 * @return NULL, or "LINK SLEEP": PM1 control is not at I/O ports; ACPI is hardware-reduced and sleeps
 *         by another register; there is no FACS to look at; or the firmware offers S4BIOS, which is
 *         asked for by the SMI command port (ACPI p. 902). */
static inline const char *ip_shut_sleep(const char *why, const IpLinkSleep *from, IpShutSleep *s)
{
    if (why || from->reduced || from->facs_stop || from->s4bios || from->bytes < 2) return "LINK SLEEP";
    if (!ip_shut_facs_fits(from->facs)) return "LINK SLEEP";
    for (unsigned i = 0; i < 2; ++i) {
        const IpLinkBlock *b = &from->control[i];
        if (i && b->space == 0xff) break; /* PM1b is optional (ACPI p. 185) */
        if (b->space != 1 || !b->address || b->address > 0xfffe) return "LINK SLEEP";
        s->port[s->blocks++] = (uint16_t)b->address;
    }
    s->facs[s->tables++] = from->facs;
    return 0;
}
/** The FADT has two fields for the FACS, of 32 bits at 36 and of 64 bits at 132. The operating system
 * has to ignore the first if it can use the second (ACPI pp. 183, 188). Nothing there binds the
 * firmware, and the firmware is what looks at the waking vector (p. 198). So if both are set and differ,
 * both are watched.
 * @param at   the field at 36. @param facs the 64 bytes there, NULL if they cannot be read.
 * @param s    as ip_shut_sleep() has filled it.
 * @return NULL, or "LINK SLEEP": it is no FACS, is not in one page, or offers S4BIOS. */
static inline const char *ip_shut_sleep_second(uint32_t at, const uint8_t *facs, IpShutSleep *s)
{
    if (!at || at == s->facs[0]) return 0;
    if (!facs || !ip_link_facs(facs) || stock_smp_le32(facs + 4) < 64 || (facs[20] & 1) || !ip_shut_facs_fits(at))
        return "LINK SLEEP";
    s->facs[s->tables++] = at;
    return 0;
}

/** Do the I/O traps of one processor raise an SMI for an access that exits here? The hypervisor makes
 * that access with GIF = 0, and such an SMI would be lost (APM p. 1023). The registers are described
 * at ip_pci_trapped() (PPR p. 208).
 * @param trap C001_0050h to 54h; 0 for one that it does not have.
 * @return NULL, or "LINK SLEEP". */
static inline const char *ip_shut_sleep_trapped(const uint64_t trap[5], const IpShutSleep *s)
{
    if (!(trap[4] >> 15 & 1)) return 0;
    for (unsigned n = 0; n < 4; ++n) {
        if (!(trap[4] >> (2 * n + 1) & 1) || !(trap[n] >> 62) || (trap[n] >> 61 & 1)) continue;
        const uint32_t compared = 0xff000000u | (uint32_t)(trap[n] >> 32 & 0xffffff);
        for (uint32_t i = 0; i < s->blocks; ++i)
            for (uint32_t k = 0; k < 4; ++k) /* four bytes at port - 2 reach port + 1 */
                if (!(((s->port[i] + 1u - k) ^ (uint32_t)trap[n]) & compared)) return "LINK SLEEP";
    }
    return 0;
}

/** Let the upper byte of PM1 control exit. An access exits if any of its ports is set (APM p. 1001),
 * so a word does; a write of the lower byte alone, which cannot ask for sleep, passes.
 * @param map as ip_iopm_build() left it. */
static inline void ip_shut_sleep_iopm(uint8_t *map, const IpShutSleep *s)
{
    for (uint32_t i = 0; i < s->blocks; ++i) {
        const uint32_t port = s->port[i] + 1u;
        map[port >> 3] |= (uint8_t)(1u << (port & 7));
    }
}
/** The block whose upper byte this access touches, or `blocks`. */
static inline uint32_t ip_shut_sleep_block(const IpShutSleep *s, uint32_t port, uint32_t bytes)
{
    uint32_t i = 0;
    while (i < s->blocks && s->port[i] + 1u - port >= bytes) ++i;
    return i;
}

typedef enum {
    IpShutCarry, /**< no sleep: the access is made as it was asked for */
    IpShutKept,  /**< the first of two blocks: nothing is written yet, the guest goes on */
    IpShutSleeps /**< the machine is to sleep or to be switched off, by all writes in `asked` */
} IpShutPm1;
/** Judge an access that ip_shut_sleep_block() has found. Any processor may make it, and two may write
 * the two blocks at one time: each exchanges its own before it reads the other's, so at least one of
 * them finds both.
 * @param value the guest's EAX. */
static inline IpShutPm1 ip_shut_pm1(IpShutSleep *s, uint32_t block, const StockIoio *io, uint32_t value)
{
    const uint32_t upper = value >> 8 * (s->port[block] + 1u - io->port);
    if (io->in || !(upper & IpShutSlpEn)) return IpShutCarry;
    if (io->bytes < 4) value &= (1u << 8 * io->bytes) - 1;
    (void)_InterlockedExchange64(&s->asked[block], IP_SHUT_ASKED | (int64_t)io->bytes << 48 | (int64_t)io->port << 32 | value);
    for (uint32_t i = 0; i < s->blocks; ++i) if (!s->asked[i]) return IpShutKept;
    return IpShutSleeps;
}

/** Behind ip_others_stop(): a processor that may still run the guest, or carry something out for it.
 * One that the guest never started, or that waits for its real INIT, does neither, and never says
 * that it has stopped.
 * @param me the caller.
 * @return its number, or `count`. */
static inline uint32_t ip_shut_running(const IpSmpCpu *cpu, uint32_t count, uint32_t me)
{
    uint32_t i = 0;
    for (; i < count; ++i)
        if (i != me && (cpu[i].inside || cpu[i].state == IpSmpGuest || cpu[i].state == IpSmpLeaving)) break;
    return i;
}

/** With every other processor out of the guest: does it want to come back? Before S1 to S4 it sets a
 * waking vector (ACPI p. 901), and before it switches the machine off it does not (p. 902). The
 * 64-bit one is at 24 and the 32-bit one at 12 (pp. 198, 199); firmware takes whichever is set.
 * @param facs its 64 bytes.
 * @return NULL: switch the machine off; or "LINK SLEEP ASKED". */
static inline const char *ip_shut_wakes(const uint8_t *facs)
{
    return stock_smp_le64(facs + 24) || stock_smp_le32(facs + 12) ? "LINK SLEEP ASKED" : 0;
}
#endif
