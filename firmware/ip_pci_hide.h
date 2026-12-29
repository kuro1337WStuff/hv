/** @file PCI devices that the in-place hypervisor's guest does not find: the serial card with
 * the log, or in a test image a device chosen by its class.
 *
 * What is hidden is a whole device, all eight functions: without function 0 the others would
 * show that something is missing. But of the device with the hypervisor's own IOMMU (HV_IP_IOMMU)
 * only that function is, for the others are the machine's: ip_pci_hide_unit(). A guest has two ways
 * to a configuration register and finds all ones on both, as where nothing answers:
 *  - by memory, in the range that the MCFG table names. The pages of the hidden functions lead
 *    to one page of ones, read-only, so a read has no exit. A write is a nested page fault,
 *    and ends without effect: ip_pci_store();
 *  - by the ports CF8h and CFCh. Both exit, for every device: ip_pci_port().
 *
 * CF8h is kept by the machine. PPR 57896 gives the register no instance of its own for a
 * thread or a core (p. 42), so on its one model it is one for all of them (p. 43). What another
 * machine or a virtual one does is not known from there. A second copy here would have to
 * imitate the machine. Instead the hypervisor reads the machine's own register at each
 * access to CFCh, on the processor that asks, and carries that access out before anybody can
 * write another address: every access to the pair holds `lock`. That is right as well on a
 * machine where each processor has its own.
 *
 * That access is made with GIF 0, and firmware can have the processor raise an SMI instead of
 * carrying it out: with GIF 0 such an SMI is lost (p. 1023), and the guest's access with it.
 * Where that is set up nothing is hidden: ip_pci_trapped().
 *
 * Not hidden: the memory ranges of the device, which still answer; the bridges above, whose
 * registers show a link that is up; and the place itself, if the guest gives the buses other
 * numbers, for the list holds the numbers of the start, or if it moves the range in memory by a
 * write to C001_0058h (PPR p. 210), which is not intercepted. In images with HV_IP_LINK the ranges
 * and the bridge directly above are closed too, and both kinds of move are a stop: ip_shut.h and
 * ip_shut_moves.h, which say what stays open there. The look program (HV_IP_LOOK) has the record of
 * these, to ask whether that could be done, and closes nothing.
 *
 * "PPR p." is a physical page of 57896 Rev. 3.00, Family 1Ah Model 44h B0. "TI p." is a page of
 * the XIO2001 data sheet, SCPS212J. Other pages are of the APM volumes 1-5 PDF (24593 Rev. 3.46).
 * The PCI specifications are not at hand: what rests on them says so.
 *
 * Pure but for the port accesses and one MSR, which are macros. NULL is success, everything
 * else the name of a stop. Host test: lab/tests/ip_pci_hide_test.c. */
#ifndef HV_IP_PCI_HIDE_H
#define HV_IP_PCI_HIDE_H
#include <stdint.h>
#include <intrin.h>
#include "ip_log_pci.h"      /* IpLogPci, IpPciRead */
#include "ip_mov_store.h"
#include "ip_msr.h"          /* IP_MSR_READ */
#include "stock_exit_ioio.h"
#include "stock_smp_roster.h" /* stock_smp_le32, stock_smp_le64 */
#if HV_IP_LINK || HV_IP_LOOK
#include "ip_shut.h"
#include "ip_shut_moves.h"
#endif

uint32_t ip_mmcfg_read(uint64_t at); /* ip_pci_access.asm; the contract is beside the label */

#ifndef IP_PCI_IN
static inline uint32_t ip_pci_in(uint16_t port, unsigned bytes)
{
    return bytes == 4 ? __indword(port) : bytes == 2 ? __inword(port) : __inbyte(port);
}
static inline void ip_pci_out(uint16_t port, unsigned bytes, uint32_t value)
{
    if (bytes == 4) __outdword(port, value);
    else if (bytes == 2) __outword(port, (uint16_t)value);
    else __outbyte(port, (uint8_t)value);
}
#define IP_PCI_IN(port, bytes) ip_pci_in(port, bytes)
#define IP_PCI_OUT(port, bytes, value) ip_pci_out(port, bytes, value)
#endif

enum {
    IpPciDevices = 2, /**< a card and the bridge on it */
    IpPciAddress = 0xcf8, IpPciData = 0xcfc
};

/** Numbers only (ip_image.h). A place is bus << 8 | device << 3 | function. */
typedef struct {
    volatile long lock;            /**< for CF8h and CFCh. Held for one access, with GIF 0 */
    uint32_t devices;              /**< entries of `device` */
    uint16_t device[IpPciDevices]; /**< places with function 0; the one that was chosen first */
    uint16_t port, ports;          /**< the card's I/O ports; ports 0: none */
    uint64_t memory;               /**< address of the page of place 0; whole MiB */
#if HV_IP_LINK || HV_IP_LOOK
    IpShut shut;                   /**< what else is closed, and the bridges that are watched */
#endif
#if HV_IP_IOMMU || HV_IP_LOOK
    uint32_t unit;                 /**< 10000h | place of the one function of the IOMMU; 0: none */
#endif
} IpPciHide;

/* ---- what is hidden ---- */
/** @param at a place. */
static inline uint32_t ip_pci_register(IpPciRead read, void *ctx, uint32_t at, unsigned offset)
{
    return read(ctx, at << 8 | offset);
}
/** The functions that exist in the device at `at`: bit n for function n. One without function 0
 * does not exist, and without header bit 23 at 0Ch it has no others, as in ip_log_pci_find(). */
static inline uint32_t ip_pci_functions(IpPciRead read, void *ctx, uint32_t at)
{
    uint32_t functions = 1;
    if ((ip_pci_register(read, ctx, at, 0) & 0xffff) == 0xffff) return 0;
    if (!(ip_pci_register(read, ctx, at, 0x0c) >> 23 & 1)) return 1;
    for (unsigned n = 1; n < 8; ++n)
        if ((ip_pci_register(read, ctx, at | n, 0) & 0xffff) != 0xffff) functions |= 1u << n;
    return functions;
}

/** Where the capability `id` of a function starts, 0 for none. The list starts at 34h (TI
 * p. 55) if bit 20 of 04h says there is one (TI p. 46). */
static inline uint8_t ip_pci_capability(IpPciRead read, void *ctx, uint32_t at, unsigned id)
{
    if (!(ip_pci_register(read, ctx, at, 0x04) >> 20 & 1)) return 0;
    unsigned next = ip_pci_register(read, ctx, at, 0x34) & 0xfc;
    for (unsigned n = 0; n < 48 && next >= 0x40; ++n) { /* 48: no more fit behind the header */
        const uint32_t item = ip_pci_register(read, ctx, at, next);
        if ((item & 0xff) == id) return (uint8_t)next;
        next = item >> 8 & 0xfc;
    }
    return 0;
}
/** Does this function call itself a PCI-Express-to-PCI bridge? Device/port type 0111b, bits
 * 23:20 of the dword of capability 10h (TI p. 65). */
static inline int ip_pci_express_to_pci(IpPciRead read, void *ctx, uint32_t at)
{
    const uint8_t express = ip_pci_capability(read, ctx, at, 0x10);
    return express && (ip_pci_register(read, ctx, at, express) >> 20 & 15) == 7;
}

/** Hide the card with the log. With it goes the bridge directly above, if that is one from PCI
 * Express to PCI (then it is what sits in the slot) and nothing else of the machine is behind
 * it or in the same device. A bridge of another kind, a root port or a switch, belongs to the
 * board and stays, and so does one with other devices behind it.
 * @param card as ip_log_pci_find() has filled it, with ports.
 * @param h    zeroed. */
static inline void ip_pci_hide_card(IpPciRead read, void *ctx, const IpLogPci *card, IpPciHide *h)
{
    const uint32_t bus = (uint32_t)card->bus << 8, own = bus | (uint32_t)card->device << 3;
    h->device[h->devices++] = (uint16_t)own;
    h->port = card->base;
    h->ports = card->ports;
    if (!card->bridges || (card->path[0] & 7) || !ip_pci_express_to_pci(read, ctx, card->path[0])) return;
    if (ip_pci_functions(read, ctx, card->path[0]) != 1) return;
    for (uint32_t at = bus; at < bus + 0x100; at += 8)
        if (at != own && ip_pci_functions(read, ctx, at)) return;
    h->device[h->devices++] = card->path[0];
}

/** Hide the first device whose only function has this class, for a test on a machine without
 * the card.
 * @param class_code class << 8 | subclass.
 * @param h          zeroed.
 * @return NULL; "HIDE CLASS NOT FOUND": there is none, or each is a function among others. */
static inline const char *ip_pci_hide_class(IpPciRead read, void *ctx, uint32_t class_code, IpPciHide *h)
{
    for (uint32_t at = 0; at < 0x10000; at += 8) {
        if (ip_pci_functions(read, ctx, at) != 1 || ip_pci_register(read, ctx, at, 0x08) >> 16 != class_code) continue;
        if (ip_pci_register(read, ctx, at, 0x0c) >> 16 & 0x7f) continue; /* what is behind a bridge would stay */
        h->device[h->devices++] = (uint16_t)at;
        return 0;
    }
    return "HIDE CLASS NOT FOUND";
}

#if HV_IP_IOMMU || HV_IP_LOOK
/** Hide the function of the hypervisor's own IOMMU and leave the others of its device as they are. A function with an
 * IOMMU has no other purpose and no BARs (48882 Rev. 3.11, physical p. 205), so nothing else goes with it.
 * @param at its place.
 * @return NULL; "IOMMU FUNCTION 0": it is the first of several. Without it a system would not look for the
 *         others, or would find them without a first one. */
static inline const char *ip_pci_hide_unit(IpPciRead read, void *ctx, uint32_t at, IpPciHide *h)
{
    if (!(at & 7) && ip_pci_functions(read, ctx, at) != 1) return "IOMMU FUNCTION 0";
    h->unit = 0x10000u | at;
    return 0;
}
#endif

/** Take the memory range of the configuration space from the ACPI table MCFG.
 *
 * Behind a header of 36 and 8 reserved bytes it has entries of 16: base address, segment group
 * (2 bytes), first and last bus (1 each), 4 reserved. From memory of the PCI Firmware
 * Specification, as EDK II has it in MemoryMappedConfigurationSpaceAccessTable.h: the base is
 * that of bus 0, whichever bus is the first. The caller compares a register read both ways.
 * Function n of a place is 4 KiB: bus from bit 20, device 15, function 12 (PPR p. 40).
 * @param h with all that is to be hidden.
 * @return NULL; "PCI MCFG": not such a table, or a base that is not whole MiB below 2^47;
 *         "PCI MCFG BUS": no entry of segment 0 holds all of it. */
static inline const char *ip_pci_mcfg(const uint8_t *table, uint32_t len, IpPciHide *h)
{
    if (len < 44 + 16 || (len - 44) % 16) return "PCI MCFG";
    for (uint32_t at = 44; at < len; at += 16) {
        const uint8_t *entry = table + at;
        const uint64_t base = stock_smp_le64(entry);
        int holds = !entry[8] && !entry[9];
        for (uint32_t i = 0; i < h->devices; ++i)
            if (h->device[i] >> 8 < entry[10] || h->device[i] >> 8 > entry[11]) holds = 0;
#if HV_IP_IOMMU || HV_IP_LOOK
        if (h->unit && ((h->unit >> 8 & 0xff) < entry[10] || (h->unit >> 8 & 0xff) > entry[11])) holds = 0;
#endif
        if (!holds) continue;
        if ((base & 0xfffff) || base >> 47) return "PCI MCFG";
        h->memory = base;
        return 0;
    }
    return "PCI MCFG BUS";
}

/* ---- the guest's accesses ---- */
/** Address of the page of a place. */
static inline uint64_t ip_pci_page(const IpPciHide *h, uint32_t at) { return h->memory + ((uint64_t)at << 12); }

/** Is anything hidden? If not, no access of the guest is looked at. */
#if HV_IP_IOMMU || HV_IP_LOOK
static inline int ip_pci_hides(const IpPciHide *h) { return h->unit || h->devices; }
#else
#define ip_pci_hides(h) ((h)->devices) /* a function here changes the bytes of the other images */
#endif
/** Is the function at this place hidden? */
static inline int ip_pci_hidden(const IpPciHide *h, uint32_t at)
{
#if HV_IP_IOMMU || HV_IP_LOOK
    if (h->unit == (0x10000u | at)) return 1;
#endif
    for (uint32_t i = 0; i < h->devices; ++i) if ((at & 0xfff8) == h->device[i]) return 1;
#if HV_IP_LINK || HV_IP_LOOK
    return ip_shut_place(&h->shut, at);
#else
    return 0;
#endif
}
/** Is this physical address in a page of a hidden function? */
static inline int ip_pci_by_memory(const IpPciHide *h, uint64_t where)
{
    const uint64_t place = (where - h->memory) >> 12;
    return ip_pci_hides(h) && place < 0x10000 && ip_pci_hidden(h, (uint32_t)place);
}

/** The guest wrote to such a page: the write is lost, as where no function answers. The PPR says
 * "Writes are dropped" of the functions that the processor itself could have, on its one model
 * (section 2.1.6.3, p. 41); that an empty place on any other bus or machine does the same is an
 * assumption. The write has not reached the page of ones, which is read-only in the map. A store
 * that runs out of the page is lost as a whole; one that crosses a doubleword has no defined
 * result on that model (p. 41). Its width is not judged, for nothing of it arrives: a field of
 * AML in SystemMemory may have accesses of 8 bytes (QWordAcc, ACPI 6.6 p. 1051).
 * @param next RIP behind the instruction, for ip_exit_done().
 * @return NULL; "PCI FAULT KIND", "PCI STORE BYTES", "PCI STORE FORM" for the answers of
 *         ip_mov_store(). */
static inline const char *ip_pci_store(const uint8_t *vmcb, const IpBank *bank, uint64_t *next)
{
    IpMovStore store;
    switch (ip_mov_store(vmcb, bank, &store)) {
    case IpMovTaken: *next = store.next; return 0;
    case IpMovKind: return "PCI FAULT KIND";
    case IpMovBytes: return "PCI STORE BYTES";
    default: return "PCI STORE FORM";
    }
}

#if HV_IP_LINK
/** The guest wrote to the page of a bridge that stays visible: may the caller make this write?
 * @param buses the bridge's register at 18h as it is now. @param first the same at the start.
 * @param store what to write, and `next`.
 * @return NULL; a name of ip_pci_store(), "PCI STORE FORM" also for one that crosses a doubleword;
 *         "LINK BUSES MOVED". */
static inline const char *ip_pci_bridge_store(const uint8_t *vmcb, const IpBank *bank, uint32_t buses, uint32_t first,
                                              IpMovStore *store)
{
    static const char *const name[] = {0, "PCI FAULT KIND", "PCI STORE BYTES", "PCI STORE FORM"};
    _Static_assert(IpMovKind == 1 && IpMovBytes == 2 && IpMovForm == 3, "the order of the names");
    const char *why = name[ip_mov_store(vmcb, bank, store)];
    if (why) return why; /* and `store` was not written */
    const uint32_t offset = (uint32_t)store->where & 0xfff;
    why = ip_shut_store_fits(offset, store->bytes);
    return why ? why : ip_shut_bus_write(offset, store->bytes, (uint32_t)store->value, buses, first);
}
#endif

/** Do these I/O traps raise an SMI for an access to CF8h to CFFh? C001_0050h to 53h name an
 * address each, C001_0054h has bit 15 for all and bits 1, 3, 5 and 7 for one of them (PPR
 * p. 208, which speaks for Family 1Ah Model 44h only; that others have the same registers is
 * an assumption). They exist for each thread, so each one's have to be judged.
 * @param trap the five of one processor; 0 for one that it does not have.
 * @return NULL; "CF8 TRAPS": one that is on is for configuration accesses (bit 61), or its
 *         address, without the bits that are masked, is that of an access that touches these
 *         ports. */
static inline const char *ip_pci_trapped(const uint64_t trap[5])
{
    if (!(trap[4] >> 15 & 1)) return 0;
    for (unsigned n = 0; n < 4; ++n) {
        if (!(trap[4] >> (2 * n + 1) & 1) || !(trap[n] >> 62)) continue; /* neither reads nor writes */
        if (trap[n] >> 61 & 1) return "CF8 TRAPS";
        const uint32_t compared = 0xff000000u | (uint32_t)(trap[n] >> 32 & 0xffffff);
        for (uint32_t port = IpPciAddress - 3; port < IpPciData + 4; ++port) /* four bytes at CF5h reach CF8h */
            if (!((port ^ (uint32_t)trap[n]) & compared)) return "CF8 TRAPS";
    }
    return 0;
}

/** Let CF8h and CFCh to CFFh exit. The ports of the card are the log's: ip_iopm_build() has
 * them. An access exits if any of its ports is set (p. 1001), so CF9h, where many machines have
 * their reset register, stays the guest's.
 * @param map as ip_iopm_build() left it. */
static inline void ip_pci_iopm(uint8_t *map, const IpPciHide *h)
{
    if (!ip_pci_hides(h)) return;
    map[IpPciAddress >> 3] |= (uint8_t)(1u << (IpPciAddress & 7));
    map[IpPciData >> 3] |= (uint8_t)(0xfu << (IpPciData & 7));
}

/** Is this IOIO exit one for ip_pci_port(), and not the log's own (ip_port.h)? */
static inline int ip_pci_port_mine(const IpPciHide *h, uint64_t info1)
{
    const uint32_t port = (uint32_t)(info1 >> 16) & 0xffff, end = port + ((uint32_t)(info1 >> 4) & 7);
    if (!ip_pci_hides(h)) return 0;
    return (port < IpPciData + 4 && end > IpPciAddress) || (port < (uint32_t)h->port + h->ports && end > h->port);
}

/** Answer such an exit. An access of 2 or 4 bytes is one of each of the consecutive ports
 * (vol. 1, p. 136). Where none of them is hidden it is carried out as it was asked, with its
 * width. Where one is, that one reads as ones and drops what is written, and the others are
 * carried out one by one. Hidden are the ports of the card, and CFCh to CFFh while the address
 * in CF8h has bit 31 set and names a hidden function: bus, device and function are bits 23:8,
 * and bits 27:24 only more of the register number (PPR p. 42).
 *
 * @param rax   the guest's RAX; changed as IN changes it (vol. 1, p. 69).
 * @param fault 1: nothing was done, and the guest gets #GP(0), because HWCR[20], IoCfgGpFault, is
 *              set. On the model of the PPR a single IN or OUT that touches CF8h to CFFh faults
 *              then, a string or REP one does not (p. 203); those never get here. That the bit
 *              means the same on another machine is an assumption. The guest may set it, and the
 *              hypervisor's own access would fault then.
 * @param bridge only with HV_IP_LINK: 0, or for a write that was made to a visible bridge what CF8h
 *              held, plus the distance of the first port from CFCh. Read with the lock held: behind it
 *              CF8h may be another one.
 * @return NULL: go on at EXITINFO2; a name of stock_ioio_decode(); "PORT STRING": INS or OUTS. */
static inline const char *ip_pci_port(IpPciHide *h, uint64_t info1, uint64_t *rax, int *fault
#if HV_IP_LINK
                                      , uint32_t *bridge
#endif
                                      )
{
    StockIoio io;
    const char *stop = stock_ioio_decode(info1, &io);
    *fault = 0;
#if HV_IP_LINK
    *bridge = 0;
#endif
    if (stop) return stop;
    if (io.string) return "PORT STRING";
    const uint32_t port = io.port, end = port + io.bytes;
    const int pair = port < IpPciData + 4 && end > IpPciAddress;
    uint32_t hidden = 0, value = (uint32_t)*rax;
    int function = 0;
    if (pair) {
        uint64_t hwcr = 0;
        if (!IP_MSR_READ(0xc0010015u, &hwcr) && (hwcr >> 20 & 1)) { *fault = 1; return 0; }
        /* No bound: the owner does two port accesses and nothing can take it away. */
        while (_InterlockedCompareExchange(&h->lock, 1, 0)) _mm_pause();
        if (end > IpPciData) {
            const uint32_t address = IP_PCI_IN(IpPciAddress, 4);
            function = address >> 31 && ip_pci_hidden(h, address >> 8 & 0xffff);
#if HV_IP_LINK /* "LINK BUSES MOVED". With the lock held, so that CF8h still says what was judged */
            const uint32_t *first = address >> 31 && !io.in ? ip_shut_bridge(&h->shut, address >> 8 & 0xffff) : 0;
            if (first)
                stop = ip_shut_port_write(address, port, io.bytes, value,
                                          ip_mmcfg_read(ip_pci_page(h, address >> 8 & 0xffff) + IpShutBuses), *first);
            if (stop) {
                _InterlockedExchange(&h->lock, 0);
                return stop;
            }
            if (first) *bridge = (address & ~3u) + port - IpPciData;
#endif
        }
    }
    for (unsigned i = 0; i < io.bytes; ++i)
        if ((function && port + i - IpPciData < 4) || port + i - h->port < h->ports) hidden |= 1u << i;
    if (!hidden) {
        if (io.in) value = IP_PCI_IN(io.port, io.bytes);
        else IP_PCI_OUT(io.port, io.bytes, value);
    } else for (unsigned i = 0; i < io.bytes; ++i) {
        const uint32_t at = port + i;
        const int nobody = hidden >> i & 1 || at > 0xffff; /* there is no port behind the last */
        if (!io.in) { if (!nobody) IP_PCI_OUT((uint16_t)at, 1, value >> 8 * i & 0xff); continue; }
        const uint32_t byte = nobody ? 0xff : IP_PCI_IN((uint16_t)at, 1) & 0xff;
        value = (value & ~(0xffu << 8 * i)) | byte << 8 * i;
    }
    if (pair) _InterlockedExchange(&h->lock, 0);
    if (!io.in) return 0;
    const uint64_t kept = io.bytes == 4 ? 0 : ~UINT64_C(0) << 8 * io.bytes;
    *rax = (*rax & kept) | (value & ~(uint32_t)kept);
    return 0;
}
#endif
