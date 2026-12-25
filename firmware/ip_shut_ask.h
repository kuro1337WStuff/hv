/** @file What the loader asks before it closes everything around the hypervisor's device: the rules of
 * ip_shut.h and ip_shut_moves.h, put to this machine. In images with HV_IP_LINK, and in the look
 * program (ip_look.c), which asks the same of a network port and prints the answer.
 *
 * Two steps, around ask_hide() of ip_ask.h, which finds configuration space in memory:
 * shut_choose() takes the device, the bridges and the ranges, shut_ask() the rest. Both only read,
 * and both come before anything is allocated, so a refusal leaves the machine as it was.
 *
 * The ranges and their sizes are the firmware's (EFI_PCI_IO_PROTOCOL.GetBarAttributes(), UEFI 2.11
 * p. 734): from the device itself a size can be had only by writing to it. An answer that is neither a
 * list nor "there is no such BAR" refuses, and the registers of what is closed have to name the same
 * addresses. A visible function that the firmware has no interface for cannot be compared with them. It
 * is counted in UNKNOWN.
 *
 * C001_0058h is described for Family 1Ah Model 44h only (PPR 57896 Rev. 3.00 p. 210), and the APM does
 * not list it. So on no machine is the register alone believed: each processor also reads the device
 * and every bridge on the way by memory and by port.
 *
 * Lines: HV:IP:LINK and HV:IP:LINK:RANGES, once each, and HV:IP:LINK:FACS for each FACS, with the two
 * waking vectors as the firmware left them. A guest that never writes them is stopped at power-off if
 * one of them is not 0 here. The look program has HV:LOOK:WOULD: in the place of HV:IP:.
 *
 * The includer defines, beside what ip_ask.h needs:
 *   SHUT_PICK(list, shut)   choose the device, as ip_shut_class() or ip_shut_way() does
 *   SHUT_FRESH(record)      empty what a call before this one has filled
 *   SHUT_AT(place)          the function that is judged next, bus << 16 | device << 11 | function << 8
 *   SHUT_NOTE(name, value)  what of it: a refusal behind this is about that
 *   SHUT_NEXT(why, name, value)  the same, unless `why` holds a refusal already
 * The last four are nothing in the loader, which asks once and whose refusal is a name only. They stand
 * where they may expand to no text at all: `(void)0` there changes the order in which cl lays out the
 * constants of the image. */
#ifndef HV_IP_SHUT_ASK_H
#define HV_IP_SHUT_ASK_H
#include "ip_ask.h"
#include "ip_shut.h"
#include "ip_shut_moves.h"

static IpNetList shut_list;
static uint32_t shut_unknown;
static void shut_see(void *ctx, const IpLookFunction *f) { ip_net_note(ctx, f); }

/** Put every memory range of one function to a rule.
 * @param closed 1: close them. 0: the function stays visible, and none may touch a closed one.
 * @return NULL, or "LINK RANGE", also for a list that cannot be read. */
static const char *shut_ranges(EFI_BOOT_SERVICES *bs, EFI_PCI_IO_PROTOCOL *io, int closed, uint64_t reach, IpShut *s)
{
    static IpNetRange range[IpNetRanges];
    const char *why = 0;
    for (UINT8 bar = 0; bar < 6 && !why; ++bar) {
        void *list = 0;
        uint32_t count = 0;
        const EFI_STATUS said = io->GetBarAttributes(io, bar, 0, &list);
        if (said == EFI_UNSUPPORTED) continue; /* there is no such BAR (UEFI p. 734) */
        SHUT_NOTE("BAR", bar);
        if (said != EFI_SUCCESS || ip_net_ranges(list, range, &count)) why = "LINK RANGE";
        for (uint32_t i = 0; i < count && !why; ++i) {
            SHUT_NOTE("RANGE", range[i].base);
            why = closed ? ip_shut_range(s, &range[i], reach) : ip_shut_other(s, &range[i]);
        }
        if (list) bs->FreePool(list);
    }
    return why;
}
/** All functions that the firmware has an interface for: first the closed ones, then the others.
 * @return NULL, or "LINK RANGE", also if a closed function has no interface. */
static const char *shut_all_ranges(EFI_BOOT_SERVICES *bs, uint64_t reach, IpShut *s)
{
    static EFI_GUID guid = EFI_PCI_IO_PROTOCOL_GUID;
    EFI_HANDLE *handles = 0;
    UINTN count = 0;
    uint32_t seen[2] = {0, 0}, there[2] = {0, 0};
    const char *why = 0;
    if (bs->LocateHandleBuffer(ByProtocol, &guid, 0, &count, &handles) != EFI_SUCCESS) return "LINK RANGE";
    for (int closed = 1; closed >= 0 && !why; --closed)
        for (UINTN i = 0; i < count && !why; ++i) {
            EFI_PCI_IO_PROTOCOL *io = 0;
            UINTN segment = 0, bus = 0, device = 0, function = 0;
            if (bs->HandleProtocol(handles[i], &guid, (void **)&io) != EFI_SUCCESS || !io ||
                io->GetLocation(io, &segment, &bus, &device, &function) != EFI_SUCCESS || segment) continue;
            if (ip_shut_place(s, (uint32_t)(bus << 8 | device << 3 | function)) != closed) continue;
            ++seen[closed];
            SHUT_AT((uint32_t)(bus << 16 | device << 11 | function << 8));
            why = shut_ranges(bs, io, closed, reach, s);
        }
    bs->FreePool(handles);
    for (uint32_t i = 0; i < shut_list.count; ++i) ++there[ip_shut_place(s, shut_list.f[i].at >> 8)];
    shut_unknown = there[0] > seen[0] ? there[0] - seen[0] : 0;
    SHUT_NEXT(why, "WITHOUT PCI IO", there[1] - seen[1]);
    return why ? why : seen[1] < there[1] ? "LINK RANGE" : 0;
}

/** Choose the device, close it with the bridge above it, and take their ranges.
 * @param hwcr  of this processor: with bit 20 a read by CF8h and CFCh would fault.
 * @param reach first physical address behind the nested map.
 * @param h     zeroed. Gets `shut`, and without a log card the device as the hidden one.
 * @param card  1: ask_hide() will put the log card there instead.
 * @return NULL; "CF8 FAULTS"; the names of SHUT_PICK(), ip_shut_range(), ip_shut_rom() and
 *         ip_shut_bars(). */
static const char *shut_choose(EFI_BOOT_SERVICES *bs, uint64_t hwcr, uint64_t reach, int card, IpPciHide *h)
{
    static IpLookFunction one;
    IpShut *s = &h->shut;
    if (hwcr >> 20 & 1) return "CF8 FAULTS";
    SHUT_FRESH(shut_list);
    (void)ip_look_pci(ip_card_read, 0, shut_see, &shut_list, &one);
    const char *why = SHUT_PICK(&shut_list, s);
    for (uint32_t i = 0; i < shut_list.count && !why; ++i) {
        const IpNetFunction *f = &shut_list.f[i];
        if (!ip_shut_place(s, f->at >> 8)) continue;
        const uint32_t rom = ip_card_read(0, f->at | (f->header == 1 ? 0x38 : 0x30));
        SHUT_AT(f->at);
        SHUT_NOTE("ROM", rom);
        why = ip_shut_rom(rom);
    }
    if (!why) why = shut_all_ranges(bs, reach, s);
    for (uint32_t i = 0; i < shut_list.count && !why; ++i) {
        const IpNetFunction *f = &shut_list.f[i];
        const uint32_t bars = f->header == 1 ? 2 : 6;
        uint32_t bar[6];
        if (!ip_shut_place(s, f->at >> 8)) continue;
        for (uint32_t n = 0; n < bars; ++n) bar[n] = ip_card_read(0, f->at | (0x10 + 4 * n));
        SHUT_AT(f->at);
        SHUT_NOTE("BARS NOT IN RANGES", s->ranges);
        why = ip_shut_bars(s, bar, bars);
    }
    if (!why && !card) h->device[h->devices++] = s->place[0].at;
    return why;
}

/** Places at which shut_build() of ip_loader.c may cut a leaf of the nested map, for ip_map_pages(). */
static uint32_t shut_cuts(const IpShut *s)
{
    uint64_t cuts = s->places + s->bridges;
    for (uint32_t i = 0; i < s->ranges; ++i) cuts += (s->range[i].bytes >> 21) + 2;
    return cuts > IpMapPagesMost ? IpMapPagesMost : (uint32_t)cuts; /* too many end in a name of ip_map_pages() */
}

/** Function number n that is compared both ways: the closed ones, then the visible bridges; ~0 behind
 * the last. */
static uint32_t shut_nth(const IpShut *s, uint32_t n)
{
    if (n >= s->places) return n - s->places < s->bridges ? s->bridge[n - s->places] : ~0u;
    uint32_t function = 0;
    while (!(s->place[n].functions >> function & 1)) ++function;
    return s->place[n].at | function;
}

/** What one processor says. */
typedef struct {
    const IpPciHide *h;
    int has;          /**< the first processor has read C001_0058h without a fault */
    int faults;       /**< an access to CF8h would fault here (HWCR bit 20), so nothing was compared */
    uint64_t base;    /**< C001_0058h */
    uint64_t trap[5]; /**< C001_0050h to 54h, 0 for one that the first does not have */
    uint32_t differs; /**< functions that are not the same by memory and by port */
} ShutThere;
/** Fill it on the processor this runs on. On another one no IDT of ours is loaded. The register at 18h
 * is read too: the functions of one device can have the same ID. */
static VOID EFIAPI shut_there(VOID *of)
{
    ShutThere *t = of;
    if (t->has) t->base = __readmsr(0xc0010058u);
    for (unsigned n = 0; n < 5; ++n) if (ask_have >> (IpAlikeTrap + n) & 1) t->trap[n] = __readmsr(ip_alike_msr[IpAlikeTrap + n]);
    t->faults = ask_have >> IpAlikeHwcr & 1 && __readmsr(ip_alike_msr[IpAlikeHwcr]) >> 20 & 1;
    if (t->faults) return;
    for (uint32_t n = 0, at; (at = shut_nth(&t->h->shut, n)) != ~0u; ++n)
        for (uint32_t offset = 0; offset <= IpShutBuses; offset += IpShutBuses)
            if (ip_mmcfg_read(ip_pci_page(t->h, at) + offset) != ip_card_read(0, at << 8 | offset)) ++t->differs;
}

/** What one processor said, judged. */
static const char *shut_judge(const ShutThere *t, uint64_t first, uint32_t buses, const IpShutSleep *sleep)
{
    SHUT_NOTE("C0010058", t->base);
    const char *why = ip_shut_base(!t->has, first, t->base, t->h->memory, buses);
    SHUT_NEXT(why, "DIFFERS", t->differs);
    if (!why && t->faults) why = "CF8 FAULTS";
    if (!why && t->differs) why = "PCI MCFG DIFFERS";
    SHUT_NEXT(why, "TRAPS", t->trap[4]);
    return why ? why : ip_shut_sleep_trapped(t->trap, sleep);
}

/** Everything that needs the place of configuration space in memory: call it behind ask_hide().
 * @param fadt  `length` bytes whose sum was checked.
 * @param h     with `memory`.
 * @param base  receives C001_0058h.
 * @param sleep zeroed.
 * @return NULL; "PCI MCFG BUS": the entry does not hold a closed function or a bridge on the way;
 *         "PCI MCFG NOT MAPPED"; "PCI MCFG DIFFERS"; "CF8 FAULTS"; "LINK BASE"; "LINK SLEEP"; "NO MP
 *         SERVICES" and "PROCESSOR NO ANSWER" as in ask_processors(), with the same bound of a second
 *         for each. */
static const char *shut_ask(EFI_BOOT_SERVICES *bs, const StockMemoryView *view, uint64_t rsdp, FirmwareMap *map,
                            const uint8_t *fadt, uint32_t length, uint32_t cpus, const IpPciHide *h, uint64_t *base,
                            IpShutSleep *sleep)
{
    static EFI_GUID guid = EFI_MP_SERVICES_PROTOCOL_GUID;
    static ShutThere first, other;
    const IpShut *s = &h->shut;
    const uint8_t *mcfg = 0;
    uint32_t len = 0;
    IpLinkSleep from;
    Probe probe;
    if (ip_acpi_find(rsdp, acpi_at, map, "MCFG", &mcfg, &len)) return "PCI NO MCFG";
    const uint32_t buses = ip_shut_mcfg_buses(mcfg, len, h->memory);
    for (uint32_t n = 0, at; (at = shut_nth(s, n)) != ~0u; ++n) {
        SHUT_AT(at << 8);
        SHUT_NOTE("BUSES", buses);
        if (at >> 8 >= buses) return "PCI MCFG BUS";
        if (stock_memory_pat_index(view, ip_pci_page(h, at)) < 0) return "PCI MCFG NOT MAPPED";
    }
    SHUT_AT((uint32_t)s->place[0].at << 8);
    const char *why = ip_shut_sleep(ip_link_sleep(fadt, length, acpi_at, map, &from), &from, sleep);
    SHUT_NOTE("PM1", from.control[0].address);
    if (!why) { /* and so the FADT is long enough */
        const uint32_t second = stock_smp_le32(fadt + 36);
        SHUT_NOTE("FACS", second);
        why = ip_shut_sleep_second(second, second ? acpi_at(map, second, 64) : 0, sleep);
    }
    if (why) return why;

    SHUT_FRESH(first);
    first.h = h;
    why = probe_begin(&probe);
    if (why) return why;
    first.has = !ip_msr_read(0xc0010058u, &first.base);
    probe_end(&probe);
    shut_there(&first);
    *base = first.base;
    ASK_FIELD(ASK_HEAD "LINK:AT=", s->place[0].at); ASK_FIELD(":ABOVE=", s->places > 1 ? s->place[1].at : 0);
    ASK_FIELD(":FUNCTIONS=", s->places > 1 ? s->place[1].functions : 0); ASK_FIELD(":BRIDGES=", s->bridges);
    ASK_FIELD(":C0010058=", first.base); ASK_FIELD(":READ=", (uint64_t)first.has); ASK_FIELD(":BUSES=", buses);
    ASK_FIELD(":PM1=", sleep->port[0]); ASK_FIELD(":PM1B=", sleep->port[1]);
    ASK_FIELD(":UNKNOWN=", shut_unknown); ASK_END();
    for (uint32_t i = 0; i < sleep->tables; ++i) {
        const uint8_t *facs = (const uint8_t *)sleep->facs[i];
        ASK_FIELD(ASK_HEAD "LINK:FACS=", sleep->facs[i]); ASK_FIELD(":WAKE32=", stock_smp_le32(facs + 12));
        ASK_FIELD(":WAKE64=", stock_smp_le64(facs + 24)); ASK_END();
    }
    ASK_FIELD(ASK_HEAD "LINK:RANGES=", s->ranges);
    for (uint32_t i = 0; i < s->ranges; ++i) { ASK_FIELD(":AT=", s->range[i].base); ASK_FIELD(":BYTES=", s->range[i].bytes); }
    ASK_END();
    why = shut_judge(&first, first.base, buses, sleep);
    if (why || cpus < 2) return why;

    EFI_MP_SERVICES_PROTOCOL *mp = 0;
    UINTN total = 0, enabled = 0, self = 0;
    if (bs->LocateProtocol(&guid, 0, (void **)&mp) != EFI_SUCCESS || !mp ||
        mp->GetNumberOfProcessors(mp, &total, &enabled) != EFI_SUCCESS || mp->WhoAmI(mp, &self) != EFI_SUCCESS)
        return "NO MP SERVICES";
    for (UINTN i = 0; i < total && !why; ++i) {
        static EFI_PROCESSOR_INFORMATION info;
        if (i == self || mp->GetProcessorInfo(mp, i, &info) != EFI_SUCCESS || !(info.StatusFlag & PROCESSOR_ENABLED_BIT)) continue;
        __stosb((unsigned char *)&other, 0, sizeof other);
        other.h = h;
        other.has = 1;
        SHUT_NOTE("APIC", info.ProcessorId);
        if (mp->StartupThisAP(mp, shut_there, i, 0, 1000000, &other, 0) != EFI_SUCCESS) return "PROCESSOR NO ANSWER";
        why = shut_judge(&other, first.base, buses, sleep);
        if (why) { ASK_FIELD(ASK_HEAD "LINK:REFUSED:APIC=", info.ProcessorId); ASK_FIELD(":C0010058=", other.base); ASK_END(); }
    }
    return why;
}
#endif
