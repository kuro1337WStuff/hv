/** @file The in-place hypervisor's loader, an EFI application: it looks at the machine,
 * reserves memory, builds everything the hypervisor needs, takes the processor into guest
 * mode where it stands, and then starts the boot manager as if nothing had happened.
 *
 * Until IpTakeOver() every refusal leaves the machine as it was: the name on the screen and in
 * the log, the memory back, and the program returns, so that the firmware starts the operating
 * system without a hypervisor (refuse()). With HV_IP_LINK it does not return: an operating system
 * without the hypervisor would find the device that belongs to it (ip_shut_start.h).
 *
 * One thing the firmware may keep: EDK II remembers the most runtime memory that was ever in use,
 * which giving it back does not lower, and can write that to a variable and reset once more before
 * it starts the operating system (Page.c, BmBoot.c and BmMisc.c of edk2-stable202311; what another
 * firmware does is not known). So all that can be asked before is asked before anything is
 * allocated. Behind it are left: whether the memory is granted, its type and caching, and the
 * checks of what was built in it, up to IpPrepare().
 *
 * An image that takes IVRS away also changes the mode of the APICs before that, if it has to, as the last step in front
 * of the allocations (ip_x2_leave.h). A refusal behind it sets the mode back. If one processor does not come back, or the
 * firmware's timer does not tick any more, the loader does not return, for no system has been tried on such a machine:
 * X2APIC MODE NOT BACK.
 *
 * Page numbers are physical pages of UEFI 2.11 where they say so, else of AMD APM vol. 2,
 * 24593 Rev. 3.46.
 *
 * The log goes to the serial card that ip_log_pci_find() names, and that card is hidden from
 * the guest (ip_pci_hide.h); on a machine without one it goes to the UART at 3F8h.
 *
 * Lines, in this order: HV:CFG, HV:IP:START, HV:IP:CPU, HV:IP:CLOCK, HV:IP:MEM,
 * HV:IP:NPT, HV:IP:ENTER, HV:IP:HOST (the hypervisor's), HV:IP:GUEST, HV:IP:SAME,
 * HV:IP:CONNECT, HV:IP:BOOTMGR, HV:IP:EXIT (the hypervisor's, on a call from here). Behind
 * START comes HV:IP:LOG:CARD if the machine has a serial card, or the search was not possible;
 * behind CPU come two lines HV:IP:CPUS, what the other processors answered (ip_ask.h); behind
 * NPT comes HV:IP:HIDE if a device is hidden, and before it HV:IP:TRAPS if the firmware has I/O
 * accesses raise an SMI. A refusal can have a line of its own before its name: HV:IP:CPUS:REFUSED,
 * HV:IP:CPUS:NOANSWER, HV:IP:CPUS:TSC, HV:IP:VOLUME, HV:IP:DIFFERS, HV:IP:PACKETS:ADDRESSES (ip_link_ask.h).
 * With HV_IP_LINK HV:IP:CONNECT comes behind START, and in front of MEM the lines of ip_shut_ask.h and
 * ip_shut_start.h. Behind CFG HV:IP:LINK:FOR then says what device the image was built for: ID= on a real
 * machine, CLASS= on the bench.
 *
 * With HV_IP_IOMMU the hypervisor takes the machine's IOMMU: HV:IP:IOMMU:UNITS comes in front of MEM,
 * HV:IP:IOMMU:TABLES and HV:IP:IOMMU:HIDDEN behind NPT (ip_iommu_take.h), and the hypervisor's own lines behind ENTER
 * (ip_iommu_host.h). HV:IP:IOMMU:LISTS comes behind BOOTMGR (ip_ivrs.h), but not in the negative image ivrs-left.
 * If the firmware has set x2APIC mode, own-iommu and iommu-xapic say HV:IP:CPUS:X2APIC behind UNITS, how many processors
 * are in it, HV:IP:CPUS:X2APIC:CONTROL, then HV:IP:CPUS:X2APIC:LEFT, and the two lines HV:IP:CPUS once more. A refusal
 * then has the line HV:IP:CPUS:X2APIC:BACK in front of it. With X2APIC MODE NOT BACK the first reason is in
 * HV:IP:REFUSED. A call to a processor that does not return leaves "leaving x2APIC mode" or "setting back what was
 * changed" as the last text on the screen.
 *
 * With HV_IP_COST nothing is started: behind HV:IP:SAME come the lines of ip_cost_run.h
 * and the stop COST DONE, with the answer on the screen as well. So it also runs without a port
 * for the log, where the other images refuse with NO LOG PORT, and does not ask for the boot
 * manager's volume. The hypervisor does not leave the machine again, so what follows is the
 * reset of every stop, a minute later.
 *
 * With HV_IP_ASK_CPU nothing is started either: the lines are those of ip_ask_cpu.h, and the stop
 * is ASK DONE. That image is for the VM only.
 *
 * With HV_IP_SCREEN the fixture runs as without it, but the log and the end are drawn on the screen
 * (ip_screen.h), so it also runs without a port for the log. HV:IP:SCREEN, one line for each frame
 * buffer, comes in front of MEM, and HV:IP:CONNECT is missing: a driver that starts now could change
 * the mode. "NO SCREEN": the firmware has no frame buffer that can be drawn on. */
#include <Uefi.h>
#include <Guid/Acpi.h>
#include <Pi/PiMultiPhase.h> /* EFI_AP_PROCEDURE, which MpService.h does not include */
#include <Protocol/DevicePath.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/MpService.h>
#include <Protocol/SimpleFileSystem.h>
#include <intrin.h>
#include "hv_config.h"
#if HV_IP_SCREEN
#include <Protocol/GraphicsOutput.h>
#endif
#include "ip_firmware.h"
#include "ip_host.h"
#include "ip_image.h"
#include "ip_log_card.h"
#include "ip_look.h" /* ip_look_choose, ip_look_same */
#include "ip_start_page.h"
#include "stock_memory_type.h"
#define ASK_HEAD "HV:IP:"
#define ASK_TEXT(text) ip_out(text)
#define ASK_FIELD(name, value) ip_field(name, value)
#define ASK_END() ip_out("\r\n")
#include "ip_ask.h"
#include "ip_same.h"
#if ASK_MODES
#include <Protocol/Timer.h>
#include "ip_x2_leave.h"
#endif
#if HV_IP_PACKETS
#include "ip_link_ask.h"
#endif
#if HV_IP_IOMMU
#include "ip_iommu_take.h"
#include "ip_ivrs.h"
#endif
/** The hypervisor has a device of its own, which the firmware's driver has to leave. */
#define PORT_TAKES (HV_IP_PACKETS == 1 || HV_IP_LINK)
#if PORT_TAKES
#include "ip_port_take.h"
#endif
#if HV_IP_PACKETS == 1
#include "ip_link_card.h"
#endif
#if HV_IP_LINK
#if HV_IP_PORT_ID
#define SHUT_PICK(list, shut) ip_shut_device(list, HV_IP_PORT_ID, shut)
#else
#define SHUT_PICK(list, shut) ip_shut_class(list, HV_IP_HIDE_CLASS, HV_IP_LINK_SHARED, shut)
#endif
#define SHUT_FRESH(record)
#define SHUT_AT(place)
#define SHUT_NOTE(name, value)
#define SHUT_NEXT(why, name, value)
#include "ip_shut_ask.h"
#endif
_Static_assert(IP_HV_BYTES + 0x1000 <= IpLookShared && IpHostPool * 0x1000 <= IpLookTables &&
               IP_TRACK_TABLES * 0x1000 <= IpLookTrackTables, "the look program judges no less memory than is taken here");
/* Both sides grow by the same amount with each processor, so none and the most of them stand for all between. */
_Static_assert(IP_TRACK_BYTES <= IpLookTrack && IP_TRACK_BYTES + AskCpus * (IP_CPU_BYTES + sizeof(IpSmpCpu)) <=
               IpLookTrack + AskCpus * (size_t)IpLookEach, "nor for the stores and the processors together");
#if HV_UNIT_PORT
/* The stores and the unit's part together do not fit there: the look program judges up to 3 MiB less than such an image
 * takes. Its numbers have to grow before it is asked about one. The loader asks again with what it really takes. */
_Static_assert(IP_TRACK_BYTES + UNIT_PART(256) <= IpLookTrack + 0x300000, "what the look program leaves out has a bound");
#endif
#if HV_IP_COST
#include "ip_cost_run.h"
#endif
#if HV_IP_ASK_CPU
#include "ip_ask_cpu.h"
#endif

static EFI_BOOT_SERVICES *bs;
static EFI_SYSTEM_TABLE *system_table;

static int same_guid(const EFI_GUID *a, const EFI_GUID *b)
{
    const uint8_t *x = (const uint8_t *)a, *y = (const uint8_t *)b;
    for (unsigned i = 0; i < sizeof *a; ++i) if (x[i] != y[i]) return 0;
    return 1;
}
static void copy_bytes(void *to, const void *from, uint64_t bytes) { __movsb(to, from, (size_t)bytes); }

/** Text on the firmware's console, which may be all there is. Not after boot services. */
static void screen(const char *text)
{
    CHAR16 one[2] = {0, 0};
    if (!system_table->ConOut) return;
    for (; *text; ++text) {
        one[0] = (CHAR16)(uint8_t)*text;
        system_table->ConOut->OutputString(system_table->ConOut, one);
    }
}

#if HV_IP_LINK
#include "ip_shut_start.h"
#endif

static FirmwareMap memory_map;
/* What refuse() gives back; 0 pages: not allocated. */
static struct { EFI_PHYSICAL_ADDRESS at; UINTN pages; } own_block, own_low;
#if HV_IP_IOMMU
static struct { EFI_PHYSICAL_ADDRESS at; UINTN pages; } own_shut; /* the page that no device reaches */
static IvrsMemory ivrs;
#endif

/* ---- the log's port ---- */
static IpLogPci card; /* zeros stay where the finder writes nothing */
static EFI_PCI_IO_PROTOCOL *card_switched; /* the card, if its I/O decode was off before us */

/** Take the card or the UART at 3F8h. A card whose I/O decode is off is switched on by the
 * firmware; one whose ports a bridge does not pass on is not taken.
 * After a refusal of the card (ip_look_refused()) the name still goes to a UART at 3F8h.
 * @param found the finder's answer, or why it was not asked: "FIRMWARE IDT", or "CF8 FAULTS"
 *              with HWCR bit 20, IoCfgGpFault (PPR 57896 Rev. 3.00 p. 203, for Family 1Ah
 *              Model 44h only; that another model means the same by it is assumed).
 * @return as ip_look_refused(). */
static const char *log_open(const char **found)
{
    Probe probe;
    uint64_t hwcr = 0;
    const char *stop = probe_begin(&probe);
    if (!stop) {
        const int faulted = ip_msr_read(0xc0010015u, &hwcr);
        probe_end(&probe);
        if (!faulted && (hwcr >> 20 & 1)) stop = "CF8 FAULTS";
    }
    if (!stop) stop = ip_log_pci_find(ip_card_read, 0, &card);
    if (!stop && !card.decode) {
        (void)ip_card_enable(bs, &card, &card_switched); /* what came of it is DECODE of the second look */
        stop = ip_log_pci_find(ip_card_read, 0, &card);
    }
#if HV_IP_REFUSE == 7
    stop = 0; /* a card, and by the zeros of its record no way to it */
#endif
    const IpLookPort choice = ip_look_choose(stop, &card);
    const char *why = ip_log_open(&ip_log, choice.base, choice.divisor, choice.ports);
    *found = stop;
    if (!why && choice.on_card) ip_log.found = IpLogCard;
    return ip_look_refused(stop, &choice, why);
}

/* ---- memory ---- */
/** What `memory_map`, read after the allocation, says about [at, at + bytes).
 * @return NULL, or "MEMORY TYPE": some of it is not runtime services data, and the
 *         operating system would use it (UEFI p. 237). */
static const char *memory_checked(uint64_t at, uint64_t bytes, uint32_t *type)
{
    for (const uint64_t end = at + bytes; at < end;) {
        uint64_t next = 0;
        for (UINTN i = 0; i + memory_map.stride <= memory_map.bytes; i += memory_map.stride) {
            const EFI_MEMORY_DESCRIPTOR *d = (const EFI_MEMORY_DESCRIPTOR *)(memory_map.at + i);
            if (at < d->PhysicalStart || (at - d->PhysicalStart) >> 12 >= d->NumberOfPages) continue;
            *type = d->Type;
            if (d->Type == EfiRuntimeServicesData) next = d->PhysicalStart + (d->NumberOfPages << 12);
            break;
        }
        if (!next) return "MEMORY TYPE";
        at = next;
    }
    return 0;
}

#if HV_IP_SCREEN
/** Write down every frame buffer of 32 bits per pixel that the firmware shows.
 * @param s   zeroed.
 * @param say a line for each.
 * @return NULL; "NO SCREEN"; "HOST PAT": the pages would not be UC (ip_host_map()). */
static const char *screens_find(uint64_t pat, IpScreen *s, int say)
{
    static EFI_GUID guid = EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
    EFI_HANDLE *handles = 0;
    UINTN count = 0;
    if (pat >> 24 & 7) return "HOST PAT";
    if (bs->LocateHandleBuffer(ByProtocol, &guid, 0, &count, &handles) != EFI_SUCCESS) count = 0;
    for (UINTN i = 0; i < count; ++i) {
        EFI_GRAPHICS_OUTPUT_PROTOCOL *gop = 0;
        IpDisplay display;
        if (bs->HandleProtocol(handles[i], &guid, (void **)&gop) != EFI_SUCCESS || !gop || !gop->Mode || !gop->Mode->Info) continue;
        const EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE *mode = gop->Mode;
        const EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *info = mode->Info;
        if (mode->SizeOfInfo < sizeof *info || info->Version || (info->PixelFormat != PixelBlueGreenRedReserved8BitPerColor &&
            info->PixelFormat != PixelRedGreenBlueReserved8BitPerColor)) continue;
        if (!ip_display_set(&display, mode->FrameBufferBase, mode->FrameBufferSize, info->HorizontalResolution,
                            info->VerticalResolution, info->PixelsPerScanLine) || !ip_screen_add(s, &display) || !say) continue;
        ip_field("HV:IP:SCREEN:AT=", display.at); ip_field(":WIDE=", info->HorizontalResolution);
        ip_field(":HIGH=", info->VerticalResolution); ip_field(":PITCH=", display.pitch); ip_out("\r\n");
    }
    if (count) bs->FreePool(handles);
    return s->count ? 0 : "NO SCREEN";
}
#endif

static uint64_t table_entry(void *ctx, uint64_t table_pa, unsigned index)
{
    (void)ctx;
    return ((const volatile uint64_t *)table_pa)[index];
}

/* ---- what the guest does not find ---- */
/** The pages of the devices in hv->hide lead to the page of ones. After ip_map_check(), which
 * knows none of this, and before host_build(). ask_processors() has judged the I/O traps of
 * every processor by then.
 * @return NULL; a name of ip_map_leaf(). */
static const char *hide_build(IpHv *hv)
{
    static const char *const name[] = {"HV:IP:TRAPS:C0010050=", ":C0010051=", ":C0010052=", ":C0010053=", ":C0010054="};
    const IpPciHide *h = &hv->hide;
    const uint64_t *trap = &ask_first.msr[IpAlikeTrap];
    if (!h->devices) return 0;
    if (trap[4] >> 15 & 1) {
        for (unsigned n = 0; n < 5; ++n) ip_field(name[n], trap[n]);
        ip_out("\r\n");
    }
    ip_field("HV:IP:HIDE:DEVICES=", h->devices); ip_field(":AT=", h->device[0]); ip_field(":BRIDGE=", h->device[1]);
    ip_field(":MEMORY=", h->memory); ip_field(":PORT=", h->port); ip_field(":PORTS=", h->ports); ip_out("\r\n");
#if HV_IP_HIDE_OPEN != 1
    __stosb(hv->ones, 0xff, sizeof hv->ones);
    __wbinvd(); /* the guest reads the page as UC: nothing of it may wait in a cache (p. 695) */
    for (uint32_t i = 0; i < 8 * h->devices; ++i) {
        UINT64 *slot;
        BOOLEAN flush = FALSE; /* nobody has used the map yet */
        const char *why = ip_map_leaf(&hv->map, ip_pci_page(h, h->device[i >> 3] | (i & 7)), &slot, &flush);
        if (why) return why;
        *slot = (uint64_t)hv->ones | 0x25 | STOCK_NPT_NX; /* P, U/S, A: read-only, no code */
    }
#endif
    return 0;
}

#if HV_IP_LINK
/** Behind hide_build(), whose page of ones is used here too: close the places and the ranges of
 * ip_shut.h, and make the pages of the bridges that stay visible read-only.
 * @return NULL; a name of ip_map_leaf() or ip_map_rights(). */
static const char *shut_build(IpHv *hv)
{
    const IpPciHide *h = &hv->hide;
    const IpShut *s = &h->shut;
    const uint64_t ones = (uint64_t)hv->ones | 0x25 | STOCK_NPT_NX; /* as in hide_build() */
    const char *why = 0;
    BOOLEAN flush = FALSE;
    UINT64 *slot;
    for (uint32_t i = 0; i < 8 * s->places && !why; ++i) {
        if (!(s->place[i >> 3].functions >> (i & 7) & 1)) continue;
        why = ip_map_leaf(&hv->map, ip_pci_page(h, s->place[i >> 3].at | (i & 7)), &slot, &flush);
        if (!why) *slot = ones;
    }
    for (uint32_t i = 0; i < s->ranges; ++i)
        for (uint64_t at = 0; at < s->range[i].bytes && !why; at += 0x1000) {
            why = ip_map_leaf(&hv->map, s->range[i].base + at, &slot, &flush);
            if (!why) *slot = ones;
        }
    for (uint32_t i = 0; i < s->bridges && !why; ++i)
        why = ip_map_rights(&hv->map, ip_pci_page(h, s->bridge[i]), IpMapR, &flush);
    return why;
}
/** What ip_shut_host.h needs of the hypervisor's own tables: exits for C001_0058h and PM1 control, and
 * the pages of the visible bridges and of each FACS. A bridge that is also on the way to the log card is
 * mapped already, and two FACS may be in one page. */
static const char *shut_host(IpHv *hv, uint64_t root)
{
    static const IpMsrRow base[] = {{0xc0010058u, 0xc0010058u, IpMsrW, 0}};
    const IpShut *s = &hv->hide.shut;
    const uint64_t *facs = hv->sleep.facs;
    const char *why = 0;
    for (uint32_t i = 0; i < hv->sleep.tables && !why; ++i)
        if (!i || (facs[i] ^ facs[0]) >> 12) why = ip_host_map(&hv->pool, root, facs[i] & ~UINT64_C(0xfff), 0x1000, IpMapRead);
    if (HV_IP_LINK != 6) ip_msrpm_add(hv->msrpm, base, 1);
    ip_shut_sleep_iopm(hv->iopm, &hv->sleep);
    for (uint32_t i = 0; i < s->bridges && !why; ++i) {
        uint32_t n = 0, at;
        while ((at = ip_way_place(&hv->way, n)) != ~0u && at != s->bridge[i]) ++n;
        if (at == ~0u) why = ip_host_map(&hv->pool, root, ip_pci_page(&hv->hide, s->bridge[i]), 0x1000, IpMapWrite | IpMapUncached);
    }
    return why;
}
#endif

/* ---- the hypervisor's memory, filled ---- */
/** The operand of LGDT and LIDT. */
static void table_register(uint8_t out[16], uint16_t limit, uint64_t base)
{
    out[0] = (uint8_t)limit;
    out[1] = (uint8_t)(limit >> 8);
    ip_put64(out + 2, base);
}
/** What one processor has of its own: its tables, and what its entry reads. */
static const char *cpu_build(IpHv *hv, uint32_t index, uint32_t id, uint64_t root, uint64_t delta)
{
    IpCpu *c = ip_cpu_at(hv, index);
    IpStart *s = &c->start;
    uint64_t top[IpIstCount];
    for (unsigned i = 0; i < IpIstCount; ++i) top[i] = (uint64_t)c->ist[i] + IpIstStack;
    ip_tss_build(c->tss, top);
    ip_gdt_build(c->gdt, (uint64_t)c->tss);
    c->index = index;
    hv->smp[index].id = id;
    s->vmcb = (uint64_t)c->vmcb;
    s->host = (uint64_t)c->host;
    s->bank = &c->bank;
    s->cr3 = root;
    s->stack = (uint64_t)c->stack + IpHostStack;
    s->arrive = (uint64_t)IpArrive + delta;
    s->id = id;
    s->beat = &hv->smp[index].beat;
    table_register(s->gdtr, IpGdtBytes - 1, (uint64_t)c->gdt);
    table_register(s->idtr, IpIdtBytes - 1, (uint64_t)hv->idt);
    const char *why = ip_host_map(&hv->pool, root, (uint64_t)c, offsetof(IpCpu, guard), IpMapWrite);
    return why ? why : ip_host_map(&hv->pool, root, (uint64_t)c->stack, IP_CPU_BYTES - offsetof(IpCpu, stack), IpMapWrite);
}
/** Everything that does not change until the entry. The image is copied last, by the
 * caller: whatever is static has its value then.
 * @param ids   APIC IDs of hv->cpus processors, this one's first.
 * @param delta from the running image to its copy. */
static const char *host_build(IpHv *hv, const uint8_t *image, const IpImage *im, uint64_t delta, uint64_t pool_at,
                              uint64_t nested_at, uint64_t nested_bytes, const uint32_t *ids)
{
    const int several = hv->cpus > 1;
    uint64_t root;
    const char *why = 0;
    ip_idt_build(hv->idt, (uint64_t)IpGates + delta, IP_GATE_BYTES);
    ip_idt_gate(hv->idt, 13, (uint64_t)ip_msr_gp_gate + delta, IpSelCode, 0);
    if (several) { /* without an interrupt stack: ip_entry.asm says why */
        ip_idt_gate(hv->idt, 2, (uint64_t)ip_nmi_gate + delta, IpSelCode, 0);
        ip_idt_gate(hv->idt, 30, (uint64_t)ip_sx_gate + delta, IpSelCode, 0);
    }
    ip_iopm_build(hv->iopm, ip_log.base, ip_log.ports);
#if HV_IP_HIDE_OPEN != 2
    ip_pci_iopm(hv->iopm, &hv->hide);
#endif
    ip_msrpm_build(hv->msrpm, ip_msr_rows, IpMsrRowCount);
#if HV_SITES
    ip_msrpm_build(hv->msrpm_debug, ip_msr_rows, IpMsrRowCount);
    ip_msrpm_add(hv->msrpm_debug, ip_msr_debug_rows, IpMsrDebugRowCount);
#endif

    hv->pool.virt = (UINT64 *)pool_at;
    hv->pool.phys = pool_at;
    hv->pool.pages = IpHostPool;
    hv->pool.used = 0;
    if (!stock_npt_pool_take(&hv->pool, &root)) return "HOST MAP POOL";
    for (uint32_t rva = 0; rva < im->bytes && !why; rva += 0x1000)
        why = ip_host_map(&hv->pool, root, hv->block + rva, 0x1000, ip_image_rights(image, im, rva));
    if (!why) why = ip_host_map(&hv->pool, root, (uint64_t)hv, IP_HV_BYTES, IpMapWrite);
    if (!why) why = ip_host_map(&hv->pool, root, (uint64_t)hv->smp, IP_SMP_BYTES(hv->cpus), IpMapWrite);
#if HV_TRACKS
    if (!why) why = ip_host_map(&hv->pool, root, (uint64_t)hv->track, IP_TRACK_BYTES, IpMapWrite);
#endif
    if (!why) why = ip_host_map(&hv->pool, root, pool_at, IpHostPool * 0x1000, IpMapWrite);
    if (!why) why = ip_host_map(&hv->pool, root, nested_at, nested_bytes, IpMapWrite);
#if HV_IP_SCREEN
    for (uint32_t i = 0; i < hv->screen.count && !why; ++i) {
        uint64_t from;
        const uint64_t bytes = ip_display_pages(&hv->screen.display[i], &from);
        why = ip_host_map(&hv->pool, root, from, bytes, IpMapWrite | IpMapUncached);
    }
#endif
    hv->bridge = (uint64_t)IpTakeOver & ~UINT64_C(0xfff);
    hv->bridge_bytes = (((uint64_t)IpArrive - 1) & ~UINT64_C(0xfff)) + 0x1000 - hv->bridge;
    if (!why) why = ip_host_map(&hv->pool, root, hv->bridge, hv->bridge_bytes, IpMapExec);
    for (uint32_t i = 0; i < hv->cpus && !why; ++i) why = cpu_build(hv, i, ids[i], root, delta);
    for (uint32_t i = 0, at; !why && (at = ip_way_place(&hv->way, i)) != ~0u; ++i)
        why = ip_host_map(&hv->pool, root, ip_pci_page(&hv->hide, at), 0x1000, IpMapWrite | IpMapUncached);
#if HV_IP_LINK
    if (!why) why = shut_host(hv, root);
#endif
#if HV_IP_IOMMU
    const IpIommuDemand *unit_is = &hv->unit.demand;
    if (!why) why = ip_host_map(&hv->pool, root, hv->unit.at, hv->unit.bytes, IpMapWrite);
    if (!why) why = ip_host_map(&hv->pool, root, unit_is->registers, ip_iommu_bytes(unit_is->features),
                                IpMapWrite | IpMapUncached);
#endif
#if HV_IP_PACKETS == 1
    if (!why) why = ip_host_map(&hv->pool, root, hv->chip.config, 0x1000, IpMapWrite | IpMapUncached);
    if (!why) why = ip_host_map(&hv->pool, root, hv->chip.registers, IpNetRegisters, IpMapWrite | IpMapUncached);
#endif
    if (why || !several) return why;
    why = ip_host_map(&hv->pool, root, hv->apic, 0x1000, IpMapWrite | IpMapUncached);
    if (!why) why = ip_host_map(&hv->pool, root, hv->low, 0x1000, IpMapExec);
    if (why) return why;
    hv->others.first = &ip_cpu_at(hv, 1)->start;
    hv->others.stride = IP_CPU_BYTES;
    hv->others.count = hv->cpus - 1;
    return ip_start_build((uint8_t *)hv->low, hv->low, root, (uint64_t)IpJoin + delta, (uint64_t)&hv->others);
}

/** Processors that the firmware counts, enabled or not; 0 if it does not say. */
static uint32_t processors_present(void)
{
    static EFI_GUID guid = EFI_MP_SERVICES_PROTOCOL_GUID;
    EFI_MP_SERVICES_PROTOCOL *mp = 0;
    UINTN total = 0, enabled = 0;
    if (bs->LocateProtocol(&guid, 0, (void **)&mp) != EFI_SUCCESS || !mp ||
        mp->GetNumberOfProcessors(mp, &total, &enabled) != EFI_SUCCESS) return 0;
    return (uint32_t)total;
}

#if HV_IP_COST
/** The watchdog that the boot manager armed for 5 minutes (UEFI p. 289), armed again from here;
 * the codes up to FFFFh are the firmware's own. In front of each run of the table, which takes
 * seconds, and not switched off: a run that hangs may still end in a reset. Whether it does while
 * interrupts are off depends on the firmware. */
static void cost_turn(void) { (void)bs->SetWatchdogTimer(300, 0x10000, 0, 0); }
#endif

#if HV_IP_LINK
static EFI_STATUS connect_all(void);
/** connect_all() in front of every question, for LINK WINDOWS ALONE has to see all disks, and behind
 * port_take() a second one would give the device back to its driver through the bus above it (UEFI
 * p. 268). A driver for serial ports meets the real log port here. What it leaves there is what the
 * guest finds, if it is not our own setting, and the port is set up again. An image with HV_IP_PACKETS may have
 * no such port at all, and then none is touched.
 * @return NULL; "LINK NO HANDLES": the firmware did not list them, so that no disk was connected; or "NO LOG
 *         PORT": behind the drivers no UART answers there any more. */
static const char *connect_before(void)
{
    static IpUart ours, now;
#if HV_IP_PACKETS /* EfiMain() goes on without a serial port: there is no setting to keep */
    if (!ip_log.ports) return connect_all() == EFI_SUCCESS ? 0 : "LINK NO HANDLES";
#endif
    ip_log_drain(&ip_log);
    ip_log_take(&ours, ip_log.base);
    if (connect_all() != EFI_SUCCESS) return "LINK NO HANDLES";
    ip_log_drain(&ip_log);
    if (!ip_log_uart(ip_log.base)) return "NO LOG PORT";
    ip_log_take(&now, ip_log.base);
    const uint8_t *a = (const uint8_t *)&ours, *b = (const uint8_t *)&now;
    unsigned same = 0;
    while (same < sizeof now && a[same] == b[same]) ++same;
    if (same < sizeof now) copy_bytes(&ip_log.guest, &now, sizeof now);
    ip_log_setup(ip_log.base, ip_log.divisor);
    return 0;
}
#endif

/** From the first look at the machine to the first instruction as a guest. */
static const char *take_over(EFI_LOADED_IMAGE_PROTOCOL *loaded)
{
    static IpMapCpu memory;
    static IpAdmit admit;
    static IpMsrCpu cpu;
    static IpMsrGuest guest;
    static IpClock clock;
    static uint32_t ids[AskCpus]; /* 0 to 254, each one once: ip_acpi_processors() refuses others */
    static Volumes volumes;
    static IpPciHide hide;
    static IpPciWay way;
    static IpLive live;
    static EFI_GUID acpi20 = EFI_ACPI_20_TABLE_GUID;
    const StockSmpCpuOps ops = {op_cpuid, op_rdmsr, op_wrmsr, 0};
    const uint8_t *image = loaded->ImageBase, *table = 0;
    uint32_t len = 0, r1[4], r8[4], r1f[4] = {0, 0, 0, 0}, extended[4], nested = 0, type = 0;
    uint64_t rsdp = 0;
    uint16_t reset_port;
    uint8_t reset_value = 0;
    StockSmpCensus census;
    IpPmTimer timer;
    IpImage im;
    Probe probe;

    const char *why = ip_image_parse(image, loaded->ImageSize, &im);
    if (!why) why = ip_admit(&ops, &admit);
    if (why) return why;
    for (UINTN i = 0; i < system_table->NumberOfTableEntries; ++i)
        if (same_guid(&system_table->ConfigurationTable[i].VendorGuid, &acpi20))
            rsdp = (uint64_t)system_table->ConfigurationTable[i].VendorTable;
#if HV_IP_LINK
    why = connect_before();
    if (why) return why;
#endif
    why = map_read(bs, &memory_map);
    if (!why) why = ip_acpi_find(rsdp, acpi_at, &memory_map, "APIC", &table, &len);
    if (why) return why;
    why = ip_acpi_processors(table, len, ids, sizeof ids / sizeof ids[0], &census);
    const uint8_t *madt = table;
    const uint32_t madt_len = len, cpus = census.count;
    uint64_t apic_base = __readmsr(0x1b);

    op_cpuid(0, 1, 0, r1);
    if (!why) why = ip_alike_first(ids, cpus, r1[1] >> 24);
    op_cpuid(0, 0x80000000u, 0, extended);
    op_cpuid(0, 0x80000008u, 0, r8);
    if (extended[0] >= 0x8000001fu) op_cpuid(0, 0x8000001fu, 0, r1f);
    const char *own = probe_begin(&probe);
    if (own) return own;
    ip_msr_cpu_read(&cpu);
    ip_msr_guest_init(&cpu, &guest);
    op_cpuid(0, 0x80000001u, 0, extended);
    ip_map_read(&memory, extended[3], r8[0], r1f[1]);
    probe_end(&probe);
    ip_field("HV:IP:CPU:FMS=", r1[0]); ip_field(":ECX1=", r1[2]); ip_field(":SIZES=", r8[0]);
    ip_field(":SVM=", admit.svm_edx); ip_field(":SVMC=", admit.svm_ecx); ip_field(":UNLOCKED=", admit.unlocked);
    ip_field(":INVLPGB=", admit.invlpgb); ip_field(":RAP=", admit.larger_rap); ip_field(":SPEC=", admit.guest_spec_ctrl);
    ip_field(":VMCR=", __readmsr(0xc0010114u)); ip_field(":APICBASE=", apic_base);
    ip_field(":HWCR=", guest.hwcr); ip_field(":SMMOPEN=", ip_msr_smm_open(&guest) != 0);
    ip_field(":CPUS=", (uint64_t)census.count + census.unaddressable); ip_field(":OFF=", census.disabled); ip_out("\r\n");
    if (!why) why = ask_processors(bs, &memory, ids, cpus, HV_IP_HIDE_CLASS || HV_IP_LINK || HV_IP_IOMMU || ip_log.found == IpLogCard);
#if HV_IP_COST || HV_IP_ASK_CPU
    (void)volumes; /* nothing is started: two boot managers that nobody chooses between do not matter */
#else
    if (!why) why = volumes_ask(bs, loaded->DeviceHandle, 1, 0, &volumes);
#endif
#if HV_IP_PACKETS
    IpUdpCable cable;
    IpUdpPeer peer;
    if (!why) why = link_addresses(bs, loaded->DeviceHandle, &cable, &peer);
    if (!why && !ip_random_there()) why = "LINK NO RANDOM"; /* asked here as well: nothing has been taken yet */
#endif
    if (!why) why = look_at(&look_before, 1); /* look_steady() is behind the clock, 1/4 s later or more */
    if (why) return why;

    why = ip_acpi_find(rsdp, acpi_at, &memory_map, "FACP", &table, &len);
    if (!why) why = ip_pm_timer_from_fadt(table, len, &timer);
    if (!why) why = ip_clock_measure(&timer, &clock);
    if (why) return why;
    reset_port = ip_acpi_reset_port(table, len, &reset_value);
    const char *later = cpus > 1 ? ip_acpi_later(madt, madt_len, table, len, cpus, processors_present()) : 0;
    if (later) { ip_out("HV:IP:APICPAGE:SHUT="); ip_out(later); ip_out("\r\n"); }
#if HV_FAULT_IP == 4
    clock.hz += clock.hz / 8;
#endif
    ip_field("HV:IP:CLOCK:HZ=", clock.hz); ip_field(":ERRORPPB=", clock.error_ppb); ip_field(":FACTS=", clock.facts);
    ip_field(":PM=", timer.address); ip_field(":MEMORY=", timer.memory); ip_field(":BITS=", timer.bits);
    ip_field(":RESET=", reset_port); ip_out("\r\n");

    /* [block: image, IpHv, IpCpu of each processor, IpSmpCpu of each, IpTrack, own tables, with HV_IP_IOMMU
     * the part of ip_iommu_take.h, nested tables][shown for it][shown for the low page] */
    const uint64_t fixed = im.bytes + IP_HV_BYTES + cpus * IP_CPU_BYTES + IP_SMP_BYTES(cpus) + IP_TRACK_BYTES + IpHostPool * 0x1000;
    /* The tables of the tracking are hidden as well, and are no part of an answer: they come on top of the last one. */
    const uint64_t hidden_bytes = fixed + 0x1000 + IP_TRACK_TABLES * UINT64_C(0x1000);
    why = ip_map_pages(&memory, hidden_bytes, 2, IpMapLaterPlaces, &nested);
#if HV_IP_LINK /* the ranges of the closed device cut leaves as well */
    static IpShutSleep sleep;
    uint64_t link_base = 0;
    if (!why) why = shut_choose(bs, guest.hwcr, UINT64_C(1) << ip_map_reach_bits(&memory), ip_log.found == IpLogCard, &hide);
    if (!why) why = ip_map_pages(&memory, hidden_bytes, 2, IpMapLaterPlaces + shut_cuts(&hide.shut), &nested);
#endif
    nested += IP_TRACK_TABLES;
    const StockMemoryView view = {table_entry, 0, &memory.mtrr, memory.pat, __readcr3(), __readcr4(),
                                  stock_smp_host_table_limit(memory.mtrr.phys_bits, UINT64_C(1) << 47)};
    if (!why) why = ask_hide(ip_log.found == IpLogCard ? &card : 0, admit.svm_edx, memory.pat, guest.hwcr, &view, rsdp,
                             &memory_map, &hide, &way);
#if HV_IP_LINK
    if (!why) why = shut_ask(bs, &view, rsdp, &memory_map, table, len, cpus, &hide, &link_base, &sleep);
    /* LINK GAP and LINK TABLES belong here: ip_shut_start.h says from what file. */
    if (!why) why = alone_ask(system_table, loaded);
#endif
#if HV_IP_IOMMU
    static IpIommuDemand unit_wants;
    uint32_t unit_tables = 0;
#if HV_UNIT_PORT /* its place on the bus of this start; ip_shut_way() has refused a device of several functions */
    if (!why) why = unit_ask(guest.hwcr, admit.svm_edx, &view, rsdp, &memory_map, IP_NET_MAPPED(hide.shut.place[0].at), &unit_wants);
#else
    if (!why) why = unit_ask(guest.hwcr, admit.svm_edx, &view, rsdp, &memory_map, &unit_wants);
#endif
    if (!why) why = ask_unit(&view, rsdp, &memory_map, unit_found.at >> 8, &hide);
    ivrs.map = &memory_map;
    ivrs.view = view;
    IpAcpiLists lists;
    if (!why) why = ivrs_ask(&ivrs, rsdp, &lists);
#if ASK_MODES
    int tries = 0; /* to leave x2APIC mode */
    if (!why) {
        why = ask_leave(&view, rsdp, &memory_map);
        tries = why == ask_try;
        if (tries) why = 0;
    }
#endif
#if HV_UNIT_PORT
    if (!why) why = unit_room(&memory, fixed, &unit_wants, &hide.shut, shut_cuts(&hide.shut), IP_NET_REACH_BYTES,
                              IP_TRACK_TABLES, &unit_tables, &nested);
#else
    if (!why) why = unit_room(&memory, fixed, &unit_wants, &unit_tables, &nested);
#endif
    const uint64_t unit_bytes = UNIT_PART(unit_tables); /* between the own tables and the nested ones */
#else
    enum { unit_bytes = 0 }; /* no variable: the images without the unit stay what they were, byte for byte */
#endif
#if PORT_TAKES
#if HV_IP_LINK
    const uint32_t port = hide.shut.place[0].at;
#else /* with a serial card for the log that card is the hidden one, and link_card_ask() refuses: NET CARD */
    const uint32_t port = hide.device[0];
#endif
#if HV_IP_PACKETS == 1
    const uint64_t chip_config = ip_pci_page(&hide, port);
    uint64_t chip_registers = 0;
    if (!why) why = link_card_ask(&memory.mtrr, chip_config, &chip_registers);
#endif
    /* The first change, behind every question about the device. Where a refusal returns, refuse() gives it back. */
    if (!why) why = port_take(bs, port, HV_IP_PACKETS == 1);
#endif
    if (!why) why = ask_state(&live);
    if (!why) why = look_steady();
#if ASK_MODES
    /* The first change of the machine, behind every question. What was read of the mode is read again. */
    if (!why && tries) {
        screen("HV:IP: leaving x2APIC mode, one processor after the other ..."); /* the firmware can wait there for ever */
        why = x2_leave(bs, &memory, ids, cpus);
        if (!why) screen(" done\r\n");
        if (!why) why = look_at(&look_before, 1);
        if (!why) why = probe_begin(&probe);
        if (!why) {
            ip_msr_guest_init(&cpu, &guest);
            probe_end(&probe);
            apic_base = __readmsr(0x1b);
        }
    }
#endif
#if HV_IP_SCREEN
    /* The program's first text through the firmware. Nothing says that it leaves the mode of the screen
     * alone (UEFI p. 500), so it comes before the first look and not between the two. */
    screen("HV:IP: looking for the screen\r\n");
    static IpScreen screens;
    if (!why) why = screens_find(memory.pat, &screens, 1);
#endif
    if (why) return why;

    /* Nothing was allocated so far but pool, and from here on a refusal may cost a reset more. */
    const uint64_t bytes = fixed + unit_bytes + ((uint64_t)nested << 12);
    EFI_PHYSICAL_ADDRESS block = 0xffffffffu, low = 0xfffff;
    const EFI_MEMORY_TYPE want = HV_FAULT_IP == 1 ? EfiLoaderData : EfiRuntimeServicesData;
    const UINTN pages = (UINTN)((2 * bytes + 0x1000) >> 12);
    if (bs->AllocatePages(AllocateMaxAddress, want, pages, &block) != EFI_SUCCESS) return "NO MEMORY BELOW 4 GIB";
    own_block.at = block;
    own_block.pages = pages;
    if (bs->AllocatePages(AllocateMaxAddress, EfiRuntimeServicesData, 1, &low) != EFI_SUCCESS) return "NO PAGE BELOW 1 MIB";
    own_low.at = low;
    own_low.pages = 1;
    if (!low) return "NO PAGE BELOW 1 MIB"; /* page 0: an address of 0 means none here */
#if HV_IP_IOMMU /* below 4 GiB, so that every disk controller can be given its address */
    EFI_PHYSICAL_ADDRESS shut = 0xffffffffu;
    if (bs->AllocatePages(AllocateMaxAddress, EfiRuntimeServicesData, 1, &shut) != EFI_SUCCESS)
        return "NO MEMORY BELOW 4 GIB";
    own_shut.at = shut;
    own_shut.pages = 1;
#endif
    why = map_read(bs, &memory_map);
    if (!why) why = memory_checked(low, 0x1000, &type);
#if HV_IP_IOMMU
    if (!why) why = memory_checked(shut, 0x1000, &type);
#endif
    if (!why) why = memory_checked(block, 2 * bytes + 0x1000, &type);
    ip_field("HV:IP:MEM:BLOCK=", block); ip_field(":BYTES=", bytes); ip_field(":SHOWN=", block + bytes);
    ip_field(":LOW=", low); ip_field(":TYPE=", type); ip_field(":IMAGE=", im.bytes);
    ip_field(":NESTED=", nested); ip_out("\r\n");
    if (why) return why;
    const StockMemorySpan span[] = {{"BLOCK", block, (UINT32)(bytes >> 12), 1}, {"LOW PAGE", low, 1, 0}};
    static StockMemoryRefusal bad;
    if (!stock_memory_wb(&view, span, 2, &bad) || HV_IP_REFUSE == 8) {
        ip_field("HV:IP:MEMTYPE:PA=", bad.pa); ip_field(":MTRR=", bad.mtrr); ip_field(":PAT=", bad.pat); ip_out("\r\n");
        return "CONTROL MEMORY TYPE";
    }
    __stosb((unsigned char *)block, 0, (size_t)(2 * bytes + 0x1000));
    __stosb((unsigned char *)low, 0, 0x1000);

    IpHv *hv = (IpHv *)(block + im.bytes);
    hv->first = (uint64_t)hv + IP_HV_BYTES;
    hv->smp = (IpSmpCpu *)(hv->first + cpus * IP_CPU_BYTES);
    const uint64_t track_at = (uint64_t)hv->smp + IP_SMP_BYTES(cpus), pool_at = track_at + IP_TRACK_BYTES;
    const uint64_t nested_at = pool_at + IpHostPool * 0x1000 + unit_bytes;
#if HV_TRACKS
    hv->track = (IpTrack *)track_at;
#endif
    hv->block = block;
    hv->bytes = bytes;
    hv->low = low;
    hv->fn80000001_edx = extended[3];
    hv->fn80000008_eax = r8[0];
    hv->fn8000001f_ebx = r1f[1];
    hv->admit = admit;
    hv->cpu = cpu;
    hv->clock = clock;
#if HV_IP_LINK == 3 /* the negatives: one rule each forgets what it was told. 6 is in shut_host() */
    hide.shut.ranges = 0;
#elif HV_IP_LINK == 4
    hide.shut.places = 1;
#elif HV_IP_LINK == 5
    hide.shut.bridges = 0;
#elif HV_IP_LINK == 7
    sleep.blocks = 0;
#endif
#if HV_IP_LINK
    copy_bytes(&hv->sleep, &sleep, sizeof sleep);
    hv->link_base = link_base;
#endif
#if HV_IP_PACKETS
    copy_bytes(&hv->packets.cable, &cable, sizeof cable);
    copy_bytes(&hv->packets.link.peer, &peer, sizeof peer);
#if HV_IP_PACKETS == 1
    hv->chip.config = chip_config;
    hv->chip.registers = chip_registers;
#endif
#if HV_IP_PACKETS == 5
    static uint8_t key[IpHmacKey];
    why = ip_random_fill(key, IpHmacKey / 8);
    if (why) return why;
    copy_bytes(hv->packets.link.key, key, sizeof key);
#endif
#endif
    copy_bytes(&hv->hide, &hide, sizeof hide);
    copy_bytes(&hv->way, &way, sizeof way);
#if HV_IP_SCREEN
    copy_bytes(&hv->screen, &screens, sizeof screens);
#endif
    hv->reset_port = reset_port;
    hv->reset_value = reset_value;
    hv->cpus = cpus;
    hv->page_shut = later != 0;
    hv->apic = cpus > 1 ? apic_base & UINT64_C(0x000ffffffffff000) : 0;
    hv->smp[0].state = IpSmpGuest;
    IpCpu *c = ip_cpu_at(hv, 0);
    c->guest = guest;
    c->x2 = (uint8_t)(apic_base >> 10 & 1);
    const IpMapHidden hidden[2] = {{block, bytes, block + bytes}, {low, 0x1000, block + 2 * bytes}};
    const StockNptPool pool = {(UINT64 *)nested_at, nested_at, nested, 0};
    IpMapSeen seen;
    BOOLEAN taken = FALSE; /* nobody has used the map yet, so nobody has to flush */
    why = ip_map_build(&hv->map, &memory, hidden, 2, pool);
    if (!why && cpus > 1) why = ip_map_rights(&hv->map, hv->apic, IpMapR, &taken); /* ip_exit_store() */
    if (!why) why = ip_map_check(&hv->map, &memory, &seen);
    if (why) return why;
    ip_field("HV:IP:NPT:BITS=", ip_map_reach_bits(&memory)); ip_field(":ROOT=", hv->map.root);
    ip_field(":4K=", seen.leaves[0]); ip_field(":2M=", seen.leaves[1]); ip_field(":1G=", seen.leaves[2]);
    ip_field(":TABLES=", seen.tables); ip_field(":ROOM=", ip_map_room(&hv->map)); ip_out("\r\n");
    why = hide_build(hv);
#if HV_IP_LINK
    if (!why) why = shut_build(hv);
#endif
#if HV_IP_IOMMU
#if HV_UNIT_PORT
    if (!why) why = unit_build(&hv->unit, &unit_wants, hidden, nested_at - unit_bytes, unit_tables, shut, &hv->hide,
                               IP_NET_REACH(hv), IP_NET_REACH_BYTES);
#else
    if (!why) why = unit_build(&hv->unit, &unit_wants, hidden, nested_at - unit_bytes, unit_tables, shut);
#endif
    if (!why) why = unit_close(&hv->map, hv->ones, &hv->unit.demand, &hv->hide);
#endif
    if (why) return why;
#if HV_FAULT_IP == 2
    {   /* the block's first page leads to itself again */
        UINT64 *slot;
        BOOLEAN flush = FALSE;
        why = ip_map_leaf(&hv->map, block, &slot, &flush);
        if (why) return why;
        *slot = (*slot & ~STOCK_NPT_FRAME) | block;
    }
#endif
    why = host_build(hv, image, &im, block - (uint64_t)image, pool_at, nested_at, (uint64_t)nested << 12, ids);
    if (why) return why;
#if HV_IP_COST
    screen("HV:IP: timing instructions without the hypervisor\r\n");
    why = ip_cost_before(timer.memory ? 0 : (uint16_t)timer.address, cost_turn);
    if (why) return why;
#endif
#if HV_IP_ASK_CPU
    screen("HV:IP: asking the processors without the hypervisor\r\n");
    why = ip_q_before(bs, (uint64_t)image, loaded->ImageSize, cpus);
    if (why) return why;
#endif
    screen("HV:IP: taking over the machine\r\n");
#if HV_IP_PACKETS == 1
    screen(link_wait_text);
#endif
#if HV_IP_SCREEN /* that was the firmware's last text: no other one can change the mode behind this */
    static IpScreen now;
    why = screens_find(memory.pat, &now, 0);
    if (!why && !ip_screen_alike(&screens, &now)) why = "SCREEN CHANGED";
    if (why) return why;
#endif
    ip_field("HV:IP:ENTER:RIP=", (uint64_t)IpTakeOver); ip_field(":ARRIVE=", c->start.arrive); ip_out("\r\n");
    ip_hv = hv;
    why = ip_image_copy((uint8_t *)block, image, &im, (uint64_t)image, block);
    if (!why) why = IpTakeOver(&c->start);
    if (why) { ip_hv = 0; return why; }

    ip_inside = 1;
    ip_field("HV:IP:GUEST:EXITS=", ip_call(IpCallAsk, IpAskExits, 0, 0, 0)); ip_out("\r\n");
    why = look_at(&look_after, 0);
    if (!why) why = look_compare("SAME");
    if (why) return why;
    ip_field("HV:IP:SAME:CPUID=", look_before.of[LookCpuid]); ip_field(":MSR=", look_before.of[LookMsr]);
    ip_field(":FAULTS=", look_before.of[LookFault]); ip_field(":REGISTERS=", look_before.of[LookRegister]); ip_out("\r\n");
    return 0;
}

/* ---- the boot manager ---- */
/** The device path of the volume with the file behind it: a File Path node (UEFI p. 380),
 * then the end of the path. */
static EFI_DEVICE_PATH_PROTOCOL *file_on(EFI_HANDLE handle)
{
    static EFI_GUID guid = EFI_DEVICE_PATH_PROTOCOL_GUID;
    EFI_DEVICE_PATH_PROTOCOL *of = 0;
    uint8_t *path = 0;
    uint32_t used = 0;
    if (bs->HandleProtocol(handle, &guid, (void **)&of) != EFI_SUCCESS || !of) return 0;
    for (const uint8_t *node = (const uint8_t *)of; node[0] != 0x7f; node = (const uint8_t *)of + used) {
        if (ip_le16(node + 2) < 4 || used > 4096) return 0;
        used += ip_le16(node + 2);
    }
    const uint32_t file = 4 + sizeof boot_path;
    if (bs->AllocatePool(EfiLoaderData, used + file + 4, (void **)&path) != EFI_SUCCESS) return 0;
    copy_bytes(path, of, used);
    uint8_t *node = path + used;
    node[0] = 4; node[1] = 4; node[2] = (uint8_t)file; node[3] = (uint8_t)(file >> 8);
    copy_bytes(node + 4, boot_path, sizeof boot_path);
    node += file;
    node[0] = 0x7f; node[1] = 0xff; node[2] = 4; node[3] = 0;
    return (EFI_DEVICE_PATH_PROTOCOL *)path;
}

static VOID EFIAPI boot_services_end(EFI_EVENT event, VOID *context)
{
    (void)event; (void)context;
#if IVRS_GOES
    const char *why = ivrs_back(&ivrs, system_table);
    if (why) ip_stop(why);
#endif
    ip_call(IpCallLeft, 0, 0, 0, 0);
}

/** Let the firmware start its drivers on every controller. It may have connected only what
 * it needed to load this program (UEFI p. 142), and then the disk with the operating system
 * has no volume yet, while the rule of ip_volume.h has to see all of them. A handle that is
 * no controller is refused by the firmware, which does no harm. Called behind the entry, so
 * that a driver for serial ports meets the model of ip_uart.h and does not set up the real
 * log port anew; with HV_IP_LINK in front of it (connect_before()). The line comes first: a driver that
 * hangs is then seen as such. With HV_IP_LINK a second one, HV:IP:CONNECT:ODD, says how many answers were
 * neither success nor EFI_NOT_FOUND, and STATUS is the first of them. 0 does not say that every driver has
 * started: EFI_NOT_FOUND comes as well if there was one and it did not start, and one that did hides another that did
 * not behind EFI_SUCCESS (UEFI p. 269). The disk of such a driver is missing. alone_disks() refuses if no other
 * disk is there, and HV:IP:ALONE:NODISK names the controllers that nothing was seen behind (ip_shut_start.h).
 * @return the firmware's answer to the question for all handles. */
static EFI_STATUS connect_all(void)
{
    EFI_HANDLE *handles = 0;
    UINTN count = 0;
    const EFI_STATUS listed = bs->LocateHandleBuffer(AllHandles, 0, 0, &count, &handles);
    if (listed != EFI_SUCCESS) count = 0;
    ip_field("HV:IP:CONNECT:HANDLES=", count); ip_out("\r\n");
#if HV_IP_LINK
    EFI_STATUS first = listed;
    uint64_t odd = 0;
    for (UINTN i = 0; i < count; ++i) {
        const EFI_STATUS status = bs->ConnectController(handles[i], 0, 0, TRUE);
        if (status != EFI_SUCCESS && status != EFI_NOT_FOUND && !odd++) first = status;
    }
    ip_field("HV:IP:CONNECT:ODD=", odd); ip_field(":STATUS=", first); ip_out("\r\n");
#else
    for (UINTN i = 0; i < count; ++i) (void)bs->ConnectController(handles[i], 0, 0, TRUE);
#endif
    if (count) bs->FreePool(handles);
    return listed;
}

/** Start the operating system's boot manager by the rule of ip_volume.h. */
static const char *boot(EFI_HANDLE image, EFI_LOADED_IMAGE_PROTOCOL *loaded)
{
    static Volumes volumes;
    EFI_HANDLE child = 0;
    EFI_EVENT event = 0;
#if HV_IP_SCREEN
    (void)connect_all; /* a driver that starts now could change the mode of the screen */
#elif !HV_IP_LINK
    (void)connect_all();
#endif
#if PORT_TAKES
    const char *held = port_still(bs);
    if (held) return held;
#endif
    const char *why = volumes_ask(bs, loaded->DeviceHandle, 0, 0, &volumes);
    ip_field("HV:IP:BOOTMGR:VOLUMES=", volumes.count); ip_field(":WITH=", volumes.with);
    if (!why) { ip_field(":PICK=", volumes.index); ip_field(":OWN=", volumes.own); }
    ip_out("\r\n");
    if (why) return why;
    EFI_DEVICE_PATH_PROTOCOL *path = file_on(volumes.pick);
    if (!path) return "BOOT MANAGER PATH";
    EFI_STATUS status = bs->LoadImage(FALSE, image, path, 0, 0, &child);
    if (status != EFI_SUCCESS) {
        ip_field("HV:IP:BOOTMGR:LOAD=", status); ip_out("\r\n");
        return "BOOT MANAGER LOAD";
    }
    if (bs->CreateEvent(EVT_SIGNAL_EXIT_BOOT_SERVICES, TPL_NOTIFY, boot_services_end, 0, &event) != EFI_SUCCESS)
        return "NO EVENT";
#if IVRS_GOES
    why = ivrs_out(&ivrs, bs, system_table);
    if (why) return why;
#endif
    status = bs->StartImage(child, 0, 0);
    ip_field("HV:IP:BOOTMGR:RETURNED=", status); ip_out("\r\n");
    return "BOOT MANAGER RETURNED";
}

#if HV_IP_COST
/** Time the rows as a guest and show the answer, alone on the screen. @return the name of the stop. */
static const char *cost(void)
{
    static char text[IpCostScreen];
    screen("HV:IP: timing them again as its guest\r\n");
    const char *why = ip_cost_behind(text, cost_turn);
    if (!text[0]) return why;
    if (system_table->ConOut) system_table->ConOut->ClearScreen(system_table->ConOut);
    screen(text);
    if (!ip_log.ports) screen("No serial line: a picture of this list is the only result.\r\n");
    screen("Take a picture and disconnect the drive. The PC resets itself in a minute.\r\n");
    return why;
}
#endif

static void screen_stop(const char *name) { screen("\r\nHV:IP:STOP="); screen(name); screen("\r\n"); }

/** A stop before the entry: the hypervisor does not start, and the machine goes on without it, unless x2_back() fails.
 * The card's I/O decode goes off again if it was off, behind the last text for the log.
 * With HV_IP_LINK it stays here, with the card on for the log (link_stays()); only the negative
 * refuse-returns goes back, HV_IP_LINK_START 1.
 * @return for EfiMain(). Not EFI_SUCCESS: after another status the boot manager goes on in
 *         BootOrder, and with EFI_SUCCESS it may stop at its menu (UEFI p. 153). */
static EFI_STATUS refuse(const char *name)
{
#if ASK_MODES
    if (x2_cpu) screen("\r\nHV:IP: setting back what was changed on the processors ...");
    const char *worse = x2_back(bs);
    if (worse) {
        ip_out("HV:IP:REFUSED="); ip_out(name); ip_out("\r\n");
        name = worse;
    }
#endif
    screen_stop(name);
    ip_stop_lines(name);
    ip_log_drain(&ip_log);
    if (own_low.pages) bs->FreePages(own_low.at, own_low.pages);
    if (own_block.pages) bs->FreePages(own_block.at, own_block.pages);
#if HV_IP_IOMMU
    if (own_shut.pages) bs->FreePages(own_shut.at, own_shut.pages);
#endif
#if ASK_MODES
    if (worse) {
        screen("A processor's interrupt controller or the firmware's timer could not be set back. Windows does not start.\r\n"
               "Switch the PC off and disconnect the drive.\r\n");
        (void)bs->SetWatchdogTimer(0, 0x10000, 0, 0); /* off, as in link_stays(), or its reset takes the text away */
        for (;;) bs->Stall(1000000);
    }
#endif
#if HV_IP_LINK && HV_IP_LINK_START != 1
    map_drop(bs, &memory_map);
    (void)wait_for_key; (void)ip_card_back; (void)port_back; /* for a loader that returns */
    link_stays(system_table, name);
}
#else
    map_drop(bs, &memory_map);
    ip_card_back(card_switched);
#if PORT_TAKES
    port_back(bs);
#endif
    screen("The hypervisor did not start. Windows starts next: a key, or 20 seconds.\r\n");
    wait_for_key(system_table);
    return EFI_ABORTED;
}
#endif

EFI_STATUS EFIAPI EfiMain(EFI_HANDLE image, EFI_SYSTEM_TABLE *st)
{
    static EFI_GUID loaded_image = EFI_LOADED_IMAGE_PROTOCOL_GUID;
    EFI_LOADED_IMAGE_PROTOCOL *loaded = 0;
    system_table = st;
    bs = st->BootServices;
    const char *found = 0;
    const char *why = log_open(&found);
#if HV_IP_COST || HV_IP_SCREEN || HV_IP_PACKETS
    /* The text goes to the ring only (ip_log.h), no port is hidden, and the screen has the answer; with
     * HV_IP_PACKETS the PC gets it from the ring. */
    if (why && ip_look_same(why, "NO LOG PORT")) why = 0;
#endif
    ip_field("HV:CFG:V=", HV_CFG_LINE_VERSION); ip_field(":DEBUG=", HV_BUILD_DEBUG); ip_field(":MASK=", HV_CFG_MASK);
    ip_field(":DEF=", HV_CFG_DEFAULT_MASK); ip_field(":OPT=", HV_CFG_OPT); ip_field(":FIX=", HV_CFG_FIXTURE);
    ip_field(":SMP=", 0); ip_out("\r\n");
#if HV_IP_PORT_ID
    ip_field("HV:IP:LINK:FOR:ID=", HV_IP_PORT_ID); ip_out("\r\n");
#elif HV_IP_LINK
    ip_field("HV:IP:LINK:FOR:CLASS=", HV_IP_HIDE_CLASS); ip_out("\r\n");
#endif
    if (!why && (bs->HandleProtocol(image, &loaded_image, (void **)&loaded) != EFI_SUCCESS || !loaded)) why = "NO LOADED IMAGE";
    if (!why) {
        ip_field("HV:IP:START:IMAGE=", (uint64_t)loaded->ImageBase); ip_field(":BYTES=", loaded->ImageSize);
        ip_field(":PORT=", ip_log.base); ip_field(":PORTS=", ip_log.ports); ip_field(":FOUND=", ip_log.found); ip_out("\r\n");
        if (!found || !ip_look_same(found, "NO LOG CARD")) {
            ip_out("HV:IP:LOG:CARD="); ip_out(found ? found : "OK"); ip_field(":ID=", card.id);
            ip_field(":AT=", (uint64_t)card.bus << 8 | card.device << 3 | card.function); ip_field(":BASE=", card.base);
            ip_field(":DECODE=", card.decode); ip_field(":WINDOW=", card.window); ip_field(":BRIDGES=", card.bridges);
            ip_out("\r\n");
        }
        why = take_over(loaded);
#if HV_IP_COST
        (void)boot;
        if (!why) why = cost();
#elif HV_IP_ASK_CPU
        (void)boot;
        if (!why) why = ip_q_behind(bs);
#else
        if (!why) {
#if !HV_IP_SCREEN /* the firmware writes no text over that of the hypervisor, and Windows does not start */
            screen("HV:IP: the hypervisor runs, Windows starts next\r\n");
#endif
            why = boot(image, loaded);
        }
#endif
    }
    if (!ip_inside) return refuse(why);
#if !HV_IP_SCREEN
    screen_stop(why);
#endif
    ip_stop(why);
}
