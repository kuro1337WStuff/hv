/** @file The in-place hypervisor's loader, an EFI application: it looks at the machine,
 * reserves memory, builds everything the hypervisor needs, takes the processor into guest
 * mode where it stands, and then starts the boot manager as if nothing had happened.
 *
 * Until IpTakeOver() every refusal leaves the machine as it was: a line with the name,
 * and the firmware's boot watchdog, which stays on, resets the machine.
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
 * behind NPT comes HV:IP:HIDE if a device is hidden, and before it HV:IP:TRAPS if the firmware
 * has I/O accesses raise an SMI. */
#include <Uefi.h>
#include <Guid/Acpi.h>
#include <Pi/PiMultiPhase.h> /* EFI_AP_PROCEDURE, which MpService.h does not include */
#include <Protocol/DevicePath.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/MpService.h>
#include <Protocol/SimpleFileSystem.h>
#include <intrin.h>
#include "hv_config.h"
#include "ip_host.h"
#include "ip_image.h"
#include "ip_log_card.h"
#include "ip_look.h" /* ip_look_choose, ip_look_same */
#include "ip_start_page.h"
#include "ip_volume.h"
#include "stock_memory_type.h"

static EFI_BOOT_SERVICES *bs;
static EFI_SYSTEM_TABLE *system_table;

static int same_guid(const EFI_GUID *a, const EFI_GUID *b)
{
    const uint8_t *x = (const uint8_t *)a, *y = (const uint8_t *)b;
    for (unsigned i = 0; i < sizeof *a; ++i) if (x[i] != y[i]) return 0;
    return 1;
}
static void copy_bytes(void *to, const void *from, uint64_t bytes) { __movsb(to, from, (size_t)bytes); }

/* ---- the machine ---- */
static const uint8_t *acpi_at(void *ctx, uint64_t pa, uint32_t len)
{
    (void)ctx;
    return !pa || pa >> 47 || len > (UINT64_C(1) << 47) - pa ? 0 : (const uint8_t *)pa;
}

/** An IDT for a short time, with interrupts off: the firmware's, but for the #GP gate
 * that ip_msr_read() needs. The firmware's own is not written. */
typedef struct { uint8_t firmware[16]; uint64_t flags; } Probe;
static uint64_t probe_idt[512];
static const char *probe_begin(Probe *p)
{
    uint8_t own[16];
    uint16_t selector[8];
    p->flags = __readeflags();
    _disable();
    __sidt(p->firmware);
    const uint16_t limit = ip_le16(p->firmware);
    if (limit < 14 * 16 - 1 || limit >= sizeof probe_idt) {
        __writeeflags(p->flags);
        return "FIRMWARE IDT";
    }
    copy_bytes(probe_idt, (const void *)ip_le64(p->firmware + 2), limit + 1u);
    ip_selectors(selector);
    ip_idt_gate(probe_idt, 13, (uint64_t)ip_msr_gp_gate, selector[1], 0);
    copy_bytes(own, p->firmware, 2);
    ip_put64(own + 2, (uint64_t)probe_idt);
    __lidt(own);
    return 0;
}
static void probe_end(const Probe *p)
{
    __lidt((void *)p->firmware);
    __writeeflags(p->flags);
}

/* ---- the log's port ---- */
static IpLogPci card; /* zeros stay where the finder writes nothing */

/** Take the card or the UART at 3F8h. A card whose I/O decode is off is switched on by the
 * firmware; one whose ports a bridge does not pass on is not taken.
 * @param found the finder's answer, or why it was not asked: "FIRMWARE IDT", or "CF8 FAULTS"
 *              with HWCR bit 20, IoCfgGpFault (PPR 57896 Rev. 3.00 p. 203).
 * @return NULL. Without a port: the finder's stop, if there is a card; "LOG CARD CLOSED": there
 *         is one that was not taken; else "NO LOG PORT". */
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
        (void)ip_card_enable(bs, &card); /* what came of it is DECODE of the second look */
        stop = ip_log_pci_find(ip_card_read, 0, &card);
    }
    const IpLookPort choice = ip_look_choose(stop, &card);
    const char *why = ip_log_open(&ip_log, choice.base, choice.divisor, choice.ports);
    *found = stop;
    if (!why && choice.on_card) ip_log.found = IpLogCard;
    if (!why || choice.on_card) return why;
    return !stop ? "LOG CARD CLOSED" : ip_look_same(stop, "NO LOG CARD") ? why : stop;
}

/* ---- the comparison before and after ---- */
typedef enum { LookCpuid, LookMsr, LookFault, LookRegister, LookKinds } LookKind;
static const char *const look_name[LookKinds] = {"CPUID", "MSR", "MSR FAULT", "REGISTER"};
enum { LookMost = 640 };
typedef struct {
    uint64_t value[LookMost];
    uint32_t id[LookMost];
    uint8_t kind[LookMost], part[LookMost];
    uint32_t count, of[LookKinds];
} Look;
static Look look_before, look_after;

static void look_add(Look *l, LookKind kind, uint32_t id, unsigned part, uint64_t value)
{
    ++l->of[kind];
    if (l->count == LookMost) return;
    l->value[l->count] = value;
    l->id[l->count] = id;
    l->kind[l->count] = (uint8_t)kind;
    l->part[l->count++] = (uint8_t)part;
}
static void look_leaves(Look *l, uint32_t first, uint32_t most, unsigned subleaves)
{
    int r[4];
    __cpuid(r, (int)first);
    uint32_t last = (uint32_t)r[0];
    if (last < first || last > first + most) last = last < first ? first : first + most;
    for (uint32_t leaf = first; leaf <= last; ++leaf)
        for (unsigned sub = 0; sub < subleaves; ++sub) {
            __cpuidex(r, (int)leaf, (int)sub);
            look_add(l, LookCpuid, leaf, 2 * sub, (uint64_t)(uint32_t)r[1] << 32 | (uint32_t)r[0]);
            look_add(l, LookCpuid, leaf, 2 * sub + 1, (uint64_t)(uint32_t)r[3] << 32 | (uint32_t)r[2]);
        }
}
/** A sum of bytes that moves with each of them and with their order (FNV-1a). */
static uint64_t look_sum(uint64_t at, uint32_t bytes)
{
    uint64_t sum = UINT64_C(0xcbf29ce484222325);
    for (uint32_t i = 0; i < bytes; ++i) sum = (sum ^ ((const volatile uint8_t *)at)[i]) * UINT64_C(0x100000001b3);
    return sum;
}
/** Record what this processor shows. Between probe_begin() and probe_end().
 * @param idtr   the firmware's: the loaded one is the probe's.
 * @param before the look that the other one is measured by. VM_CR is the one register
 *               that is meant to change: SVM reads as switched off (pp. 1070-1071). */
static void look_at(Look *l, const uint8_t *idtr, int before)
{
    static const struct { uint32_t first, last; } msr[] = {
        {0x1b, 0x1b}, {0x3b, 0x3b}, {0x48, 0x48}, {0x8b, 0x8b}, {0xfe, 0xfe}, {0x174, 0x176}, {0x1d9, 0x1d9}, {0x200, 0x23f},
        {0x250, 0x250}, {0x258, 0x259}, {0x268, 0x26f}, {0x277, 0x277}, {0x2ff, 0x2ff}, {0x830, 0x830}, {0xc0000080u, 0xc0000084u},
        {0xc0000100u, 0xc0000104u}, {0xc0010010u, 0xc0010010u}, {0xc0010015u, 0xc001001au}, {0xc001001du, 0xc001001du},
        {0xc0010064u, 0xc0010064u}, {0xc0010112u, 0xc0010114u}, {0xc0010117u, 0xc0010118u}, {0xc0010130u, 0xc0010130u}};
    uint16_t selector[8];
    uint8_t gdtr[16];
    look_leaves(l, 0, 0x1f, 2);
    look_leaves(l, 0x80000000u, 0x3f, 1);
    for (unsigned r = 0; r < sizeof msr / sizeof msr[0]; ++r)
        for (uint32_t n = msr[r].first; n <= msr[r].last; ++n) {
            uint64_t value = 0;
            const int faulted = ip_msr_read(n, &value);
            if (n == 0xc0010114u && before && !faulted) value = (value & 7) | 0x18;
            look_add(l, faulted ? LookFault : LookMsr, n, 0, faulted ? 0 : value);
        }
    _sgdt(gdtr);
    ip_selectors(selector);
    look_add(l, LookRegister, 0, 0, __readcr0());
    look_add(l, LookRegister, 3, 0, __readcr3());
    look_add(l, LookRegister, 4, 0, __readcr4());
    look_add(l, LookRegister, 8, 0, __readcr8());
    look_add(l, LookRegister, 0xd6, 0, __readdr(6));
    look_add(l, LookRegister, 0xd7, 0, __readdr(7));
    look_add(l, LookRegister, 0x60, 0, ip_le64(gdtr + 2));
    look_add(l, LookRegister, 0x61, 0, ip_le16(gdtr));
    look_add(l, LookRegister, 0x62, 0, ip_le64(idtr + 2));
    look_add(l, LookRegister, 0x63, 0, ip_le16(idtr));
    look_add(l, LookRegister, 0x64, 0, look_sum(ip_le64(gdtr + 2), ip_le16(gdtr) + 1u));
    look_add(l, LookRegister, 0x65, 0, look_sum(ip_le64(idtr + 2), ip_le16(idtr) + 1u));
    for (unsigned i = 0; i < 8; ++i) look_add(l, LookRegister, 0x70 + i, 0, selector[i]);
}
/** @return NULL with the line of what was compared, or "SAME" with the first eight
 *          differences. */
static const char *look_compare(void)
{
    const Look *a = &look_before, *b = &look_after;
    const char *why = a->count != b->count || a->count == LookMost ? "SAME" : 0;
    unsigned shown = 0;
    for (uint32_t i = 0; i < a->count && i < b->count && shown < 8; ++i) {
        if (a->value[i] == b->value[i] && a->id[i] == b->id[i] && a->kind[i] == b->kind[i]) continue;
        ip_out("HV:IP:DIFFERS:WHAT="); ip_out(look_name[a->kind[i]]);
        ip_field(":ID=", a->id[i]); ip_field(":PART=", a->part[i]);
        ip_field(":BEFORE=", a->value[i]); ip_out(":AFTER:WHAT="); ip_out(look_name[b->kind[i]]);
        ip_field(":VALUE=", b->value[i]); ip_out("\r\n");
        why = "SAME";
        ++shown;
    }
    if (why) return why;
    ip_field("HV:IP:SAME:CPUID=", a->of[LookCpuid]); ip_field(":MSR=", a->of[LookMsr]);
    ip_field(":FAULTS=", a->of[LookFault]); ip_field(":REGISTERS=", a->of[LookRegister]); ip_out("\r\n");
    return 0;
}

/* ---- memory ---- */
/** What the firmware's own map says about [at, at + bytes) after the allocation.
 * @return NULL, or "MEMORY TYPE": some of it is not runtime services data, and the
 *         operating system would use it (UEFI p. 237); "MEMORY MAP" when there is none. */
static const char *memory_checked(uint64_t at, uint64_t bytes, uint32_t *type)
{
    UINTN size = 0, key = 0, stride = 0;
    UINT32 version = 0;
    uint8_t *map = 0;
    const uint64_t end = at + bytes;
    const char *why = "MEMORY MAP";
    (void)bs->GetMemoryMap(&size, 0, &key, &stride, &version);
    size += 8 * (stride ? stride : sizeof(EFI_MEMORY_DESCRIPTOR));
    if (bs->AllocatePool(EfiLoaderData, size, (void **)&map) != EFI_SUCCESS) return why;
    if (bs->GetMemoryMap(&size, (EFI_MEMORY_DESCRIPTOR *)map, &key, &stride, &version) == EFI_SUCCESS && stride) {
        why = 0;
        while (at < end && !why) {
            uint64_t next = 0;
            for (UINTN i = 0; i + stride <= size; i += stride) {
                const EFI_MEMORY_DESCRIPTOR *d = (const EFI_MEMORY_DESCRIPTOR *)(map + i);
                if (at < d->PhysicalStart || (at - d->PhysicalStart) >> 12 >= d->NumberOfPages) continue;
                *type = d->Type;
                if (d->Type == EfiRuntimeServicesData) next = d->PhysicalStart + (d->NumberOfPages << 12);
                break;
            }
            if (!next) why = "MEMORY TYPE";
            at = next;
        }
    }
    bs->FreePool(map);
    return why;
}

static uint64_t table_entry(void *ctx, uint64_t table_pa, unsigned index)
{
    (void)ctx;
    return ((const volatile uint64_t *)table_pa)[index];
}

/* ---- what the guest does not find ---- */
/** @return NULL; "FIRMWARE IDT"; "CF8 TRAPS" (ip_pci_traps()). */
static const char *hide_traps(void)
{
    static const char *const name[] = {"HV:IP:TRAPS:C0010050=", ":C0010051=", ":C0010052=", ":C0010053=", ":C0010054="};
    uint64_t trap[5];
    Probe probe;
    const char *why = probe_begin(&probe);
    if (why) return why;
    why = ip_pci_traps(trap);
    probe_end(&probe);
    if (!(trap[4] >> 15 & 1)) return why;
    for (unsigned n = 0; n < 5; ++n) ip_field(name[n], trap[n]);
    ip_out("\r\n");
    return why;
}
/** Choose the devices, find their pages and lead them to the page of ones. After
 * ip_map_check(), which knows none of this, and before host_build().
 * @param view the firmware's own page tables: it reads configuration space through them.
 * @return NULL; a name of ip_pci_hide.h, ip_pci_way.h or ip_map_leaf(); "FIRMWARE IDT"; "CF8 FAULTS"; "PCI NO MCFG";
 *         "PCI MCFG NOT MAPPED"; "PCI MCFG DIFFERS": a register read by memory is not the one
 *         read by port; "ADMIT NO DECODE ASSISTS": a lost write could not be told from another
 *         (ip_mov_store.h); "HOST PAT". */
static const char *hide_build(IpHv *hv, const IpMapCpu *memory, const StockMemoryView *view, uint64_t rsdp, uint64_t hwcr)
{
    IpPciHide *h = &hv->hide;
    const uint8_t *table = 0;
    uint32_t len = 0;
    const char *why = 0;
    if (ip_log.found == IpLogCard) ip_pci_hide_card(ip_card_read, 0, &card, h);
#if HV_IP_HIDE_CLASS
    else why = hwcr >> 20 & 1 ? "CF8 FAULTS" : ip_pci_hide_class(ip_card_read, 0, HV_IP_HIDE_CLASS, h);
#else
    (void)hwcr;
#endif
    if (why || !h->devices) return why;
    if (!(hv->admit.svm_edx >> 7 & 1)) return "ADMIT NO DECODE ASSISTS";
    if (!ip_pat_uncached(memory->pat)) return "HOST PAT";
    why = hide_traps();
    if (why) return why;
    if (ip_acpi_find(rsdp, acpi_at, 0, "MCFG", &table, &len)) return "PCI NO MCFG";
    why = ip_pci_mcfg(table, len, h);
    if (why) return why;
    for (uint32_t i = 0; i < h->devices; ++i) {
        const uint64_t page = ip_pci_page(h, h->device[i]);
        if (stock_memory_pat_index(view, page) < 0) return "PCI MCFG NOT MAPPED";
        if (ip_mmcfg_read(page) != ip_card_read(0, (uint32_t)h->device[i] << 8)) return "PCI MCFG DIFFERS";
    }
    ip_field("HV:IP:HIDE:DEVICES=", h->devices); ip_field(":AT=", h->device[0]); ip_field(":BRIDGE=", h->device[1]);
    ip_field(":MEMORY=", h->memory); ip_field(":PORT=", h->port); ip_field(":PORTS=", h->ports); ip_out("\r\n");
#if HV_IP_HIDE_OPEN != 1
    __stosb(hv->ones, 0xff, sizeof hv->ones);
    __wbinvd(); /* the guest reads the page as UC: nothing of it may wait in a cache (p. 695) */
    for (uint32_t i = 0; i < 8 * h->devices; ++i) {
        UINT64 *slot;
        BOOLEAN flush = FALSE; /* nobody has used the map yet */
        why = ip_map_leaf(&hv->map, ip_pci_page(h, h->device[i >> 3] | (i & 7)), &slot, &flush);
        if (why) return why;
        *slot = (uint64_t)hv->ones | 0x25 | STOCK_NPT_NX; /* P, U/S, A: read-only, no code */
    }
#endif
    if (ip_log.found != IpLogCard) return 0;
    why = ip_way_record(ip_card_read, 0, &card, h, &hv->way);
    for (uint32_t i = 0, at; !why && (at = ip_way_place(&hv->way, i)) != ~0u; ++i) {
        const uint64_t page = ip_pci_page(h, at);
        if (stock_memory_pat_index(view, page) < 0) return "PCI MCFG NOT MAPPED";
        if (ip_mmcfg_read(page) != ip_card_read(0, at << 8)) return "PCI MCFG DIFFERS";
    }
    return why;
}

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

    hv->pool.virt = (UINT64 *)pool_at;
    hv->pool.phys = pool_at;
    hv->pool.pages = IpHostPool;
    hv->pool.used = 0;
    if (!stock_npt_pool_take(&hv->pool, &root)) return "HOST MAP POOL";
    for (uint32_t rva = 0; rva < im->bytes && !why; rva += 0x1000)
        why = ip_host_map(&hv->pool, root, hv->block + rva, 0x1000, ip_image_rights(image, im, rva));
    if (!why) why = ip_host_map(&hv->pool, root, (uint64_t)hv, IP_HV_BYTES, IpMapWrite);
    if (!why) why = ip_host_map(&hv->pool, root, (uint64_t)hv->smp, IP_SMP_BYTES(hv->cpus), IpMapWrite);
    if (!why) why = ip_host_map(&hv->pool, root, pool_at, IpHostPool * 0x1000, IpMapWrite);
    if (!why) why = ip_host_map(&hv->pool, root, nested_at, nested_bytes, IpMapWrite);
    hv->bridge = (uint64_t)IpTakeOver & ~UINT64_C(0xfff);
    hv->bridge_bytes = (((uint64_t)IpArrive - 1) & ~UINT64_C(0xfff)) + 0x1000 - hv->bridge;
    if (!why) why = ip_host_map(&hv->pool, root, hv->bridge, hv->bridge_bytes, IpMapExec);
    for (uint32_t i = 0; i < hv->cpus && !why; ++i) why = cpu_build(hv, i, ids[i], root, delta);
    for (uint32_t i = 0, at; !why && (at = ip_way_place(&hv->way, i)) != ~0u; ++i)
        why = ip_host_map(&hv->pool, root, ip_pci_page(&hv->hide, at), 0x1000, IpMapWrite | IpMapUncached);
    if (why || !several) return why;
    why = ip_host_map(&hv->pool, root, hv->apic, 0x1000, IpMapWrite | IpMapUncached);
    if (!why) why = ip_host_map(&hv->pool, root, hv->low, 0x1000, IpMapExec);
    if (why) return why;
    hv->others.first = &ip_cpu_at(hv, 1)->start;
    hv->others.stride = IP_CPU_BYTES;
    hv->others.count = hv->cpus - 1;
    return ip_start_build((uint8_t *)hv->low, hv->low, root, (uint64_t)IpJoin + delta, (uint64_t)&hv->others);
}

/** Put the ID of this processor first: it becomes processor 0. The order of the MADT is a
 * guideline only (ip_acpi.h).
 * @return NULL, or "PROCESSOR NOT IN MADT". */
static const char *own_first(uint32_t *ids, uint32_t count, uint32_t own)
{
    for (uint32_t i = 0; i < count; ++i)
        if (ids[i] == own) {
            ids[i] = ids[0];
            ids[0] = own;
            return 0;
        }
    return "PROCESSOR NOT IN MADT";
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

/** From the first look at the machine to the first instruction as a guest. */
static const char *take_over(EFI_LOADED_IMAGE_PROTOCOL *loaded)
{
    static IpMapCpu memory;
    static IpAdmit admit;
    static IpMsrCpu cpu;
    static IpMsrGuest guest;
    static IpClock clock;
    static uint32_t ids[255]; /* 0 to 254, each one once: ip_acpi_processors() refuses others */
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
    why = ip_acpi_find(rsdp, acpi_at, 0, "APIC", &table, &len);
    if (why) return why;
    why = ip_acpi_processors(table, len, ids, sizeof ids / sizeof ids[0], &census);
    const uint8_t *madt = table;
    const uint32_t madt_len = len, cpus = census.count;
    const uint64_t apic_base = __readmsr(0x1b);

    op_cpuid(0, 1, 0, r1);
    if (!why && cpus > 1) why = ip_admit_several(&admit, apic_base);
    if (!why && cpus > 1) why = own_first(ids, cpus, r1[1] >> 24);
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
    if (!why && cpus > 1 && !ip_pat_uncached(memory.pat)) why = "HOST PAT";
    if (why) return why;

    why = ip_acpi_find(rsdp, acpi_at, 0, "FACP", &table, &len);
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

    /* [block: image, IpHv, IpCpu of each processor, IpSmpCpu of each, own tables, nested
     * tables][shown for it][shown for the low page] */
    const uint64_t fixed = im.bytes + IP_HV_BYTES + cpus * IP_CPU_BYTES + IP_SMP_BYTES(cpus) + IpHostPool * 0x1000;
    why = ip_map_pages(&memory, fixed + 0x1000, 2, 16 + IpMapSetPlaces, &nested);
    if (why) return why;
    const uint64_t bytes = fixed + ((uint64_t)nested << 12);
    EFI_PHYSICAL_ADDRESS block = 0xffffffffu, low = 0xfffff;
    const EFI_MEMORY_TYPE want = HV_FAULT_IP == 1 ? EfiLoaderData : EfiRuntimeServicesData;
    if (bs->AllocatePages(AllocateMaxAddress, want, (UINTN)((2 * bytes + 0x1000) >> 12), &block) != EFI_SUCCESS)
        return "NO MEMORY BELOW 4 GIB";
    if (bs->AllocatePages(AllocateMaxAddress, EfiRuntimeServicesData, 1, &low) != EFI_SUCCESS || !low)
        return "NO PAGE BELOW 1 MIB";
    why = memory_checked(low, 0x1000, &type);
    if (!why) why = memory_checked(block, 2 * bytes + 0x1000, &type);
    ip_field("HV:IP:MEM:BLOCK=", block); ip_field(":BYTES=", bytes); ip_field(":SHOWN=", block + bytes);
    ip_field(":LOW=", low); ip_field(":TYPE=", type); ip_field(":IMAGE=", im.bytes);
    ip_field(":NESTED=", nested); ip_out("\r\n");
    if (why) return why;
    const StockMemoryView view = {table_entry, 0, &memory.mtrr, memory.pat, __readcr3(), __readcr4(),
                                  stock_smp_host_table_limit(memory.mtrr.phys_bits, UINT64_C(1) << 47)};
    const StockMemorySpan span[] = {{"BLOCK", block, (UINT32)(bytes >> 12), 1}, {"LOW PAGE", low, 1, 0}};
    StockMemoryRefusal bad;
    if (!stock_memory_wb(&view, span, 2, &bad)) {
        ip_field("HV:IP:MEMTYPE:PA=", bad.pa); ip_field(":MTRR=", bad.mtrr); ip_field(":PAT=", bad.pat); ip_out("\r\n");
        return "CONTROL MEMORY TYPE";
    }
    __stosb((unsigned char *)block, 0, (size_t)(2 * bytes + 0x1000));
    __stosb((unsigned char *)low, 0, 0x1000);

    IpHv *hv = (IpHv *)(block + im.bytes);
    hv->first = (uint64_t)hv + IP_HV_BYTES;
    hv->smp = (IpSmpCpu *)(hv->first + cpus * IP_CPU_BYTES);
    const uint64_t pool_at = (uint64_t)hv->smp + IP_SMP_BYTES(cpus), nested_at = pool_at + IpHostPool * 0x1000;
    hv->block = block;
    hv->bytes = bytes;
    hv->low = low;
    hv->fn80000001_edx = extended[3];
    hv->fn80000008_eax = r8[0];
    hv->fn8000001f_ebx = r1f[1];
    hv->admit = admit;
    hv->cpu = cpu;
    hv->clock = clock;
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
    why = hide_build(hv, &memory, &view, rsdp, guest.hwcr);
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

    why = probe_begin(&probe);
    if (why) return why;
    look_at(&look_before, probe.firmware, 1);
    probe_end(&probe);
    ip_field("HV:IP:ENTER:RIP=", (uint64_t)IpTakeOver); ip_field(":ARRIVE=", c->start.arrive); ip_out("\r\n");
    ip_hv = hv;
    why = ip_image_copy((uint8_t *)block, image, &im, (uint64_t)image, block);
    if (!why) why = IpTakeOver(&c->start);
    if (why) { ip_hv = 0; return why; }

    ip_inside = 1;
    ip_field("HV:IP:GUEST:EXITS=", ip_call(IpCallAsk, IpAskExits, 0, 0, 0)); ip_out("\r\n");
    why = probe_begin(&probe);
    if (why) return why;
    look_at(&look_after, probe.firmware, 0);
    probe_end(&probe);
    return look_compare();
}

/* ---- the boot manager ---- */
static CHAR16 boot_path[] = L"\\EFI\\Microsoft\\Boot\\bootmgfw.efi";

static int volume_has(EFI_HANDLE handle, EFI_GUID *file_system)
{
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = 0;
    EFI_FILE_PROTOCOL *root = 0, *file = 0;
    if (bs->HandleProtocol(handle, file_system, (void **)&fs) != EFI_SUCCESS || !fs ||
        fs->OpenVolume(fs, &root) != EFI_SUCCESS || !root) return 0;
    const int has = root->Open(root, &file, boot_path, EFI_FILE_MODE_READ, 0) == EFI_SUCCESS && file;
    if (has) file->Close(file);
    root->Close(root);
    return has;
}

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
    ip_call(IpCallLeft, 0, 0, 0, 0);
}

/** Let the firmware start its drivers on every controller. It may have connected only what
 * it needed to load this program (UEFI p. 142), and then the disk with the operating system
 * has no volume yet, while the rule of ip_volume.h has to see all of them. A handle that is
 * no controller is refused by the firmware, which does no harm. Called behind the entry, so
 * that a driver for serial ports meets the model of ip_uart.h and does not set up the real
 * log port anew. The line comes first: a driver that hangs is then seen as such. */
static void connect_all(void)
{
    EFI_HANDLE *handles = 0;
    UINTN count = 0;
    if (bs->LocateHandleBuffer(AllHandles, 0, 0, &count, &handles) != EFI_SUCCESS) count = 0;
    ip_field("HV:IP:CONNECT:HANDLES=", count); ip_out("\r\n");
    for (UINTN i = 0; i < count; ++i) (void)bs->ConnectController(handles[i], 0, 0, TRUE);
    if (count) bs->FreePool(handles);
}

/** Start the operating system's boot manager by the rule of ip_volume.h. */
static const char *boot(EFI_HANDLE image, EFI_LOADED_IMAGE_PROTOCOL *loaded)
{
    static EFI_GUID file_system = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
    static IpVolume volume[64];
    EFI_HANDLE *handles = 0, child = 0;
    EFI_EVENT event = 0;
    UINTN count = 0, with = 0;
    unsigned pick = 0;
    connect_all();
    if (bs->LocateHandleBuffer(ByProtocol, &file_system, 0, &count, &handles) != EFI_SUCCESS) return "NO VOLUMES";
    if (count > sizeof volume / sizeof volume[0]) return "TOO MANY VOLUMES";
    for (UINTN i = 0; i < count; ++i) {
        volume[i].own = handles[i] == loaded->DeviceHandle;
        volume[i].has = (uint8_t)volume_has(handles[i], &file_system);
        with += volume[i].has;
    }
    const char *why = ip_volume_pick(volume, (unsigned)count, &pick);
    ip_field("HV:IP:BOOTMGR:VOLUMES=", count); ip_field(":WITH=", with);
    if (!why) { ip_field(":PICK=", pick); ip_field(":OWN=", volume[pick].own); }
    ip_out("\r\n");
    if (why) return why;
    EFI_DEVICE_PATH_PROTOCOL *path = file_on(handles[pick]);
    if (!path) return "BOOT MANAGER PATH";
    EFI_STATUS status = bs->LoadImage(FALSE, image, path, 0, 0, &child);
    if (status != EFI_SUCCESS) {
        ip_field("HV:IP:BOOTMGR:LOAD=", status); ip_out("\r\n");
        return "BOOT MANAGER LOAD";
    }
    if (bs->CreateEvent(EVT_SIGNAL_EXIT_BOOT_SERVICES, TPL_NOTIFY, boot_services_end, 0, &event) != EFI_SUCCESS)
        return "NO EVENT";
    status = bs->StartImage(child, 0, 0);
    ip_field("HV:IP:BOOTMGR:RETURNED=", status); ip_out("\r\n");
    return "BOOT MANAGER RETURNED";
}

/** A stop before the entry: also on the firmware's console, which may be all there is. */
__declspec(noreturn) static void refuse(const char *name)
{
    CHAR16 one[2] = {0, 0};
    static const char head[] = "\r\nHV:IP:STOP=";
    if (system_table->ConOut) {
        for (const char *t = head; *t; ++t) { one[0] = (CHAR16)*t; system_table->ConOut->OutputString(system_table->ConOut, one); }
        for (const char *t = name; *t; ++t) { one[0] = (CHAR16)*t; system_table->ConOut->OutputString(system_table->ConOut, one); }
    }
    ip_stop_lines(name);
    for (;;) bs->Stall(1000000); /* the firmware's watchdog ends this (UEFI p. 289) */
}

EFI_STATUS EFIAPI EfiMain(EFI_HANDLE image, EFI_SYSTEM_TABLE *st)
{
    static EFI_GUID loaded_image = EFI_LOADED_IMAGE_PROTOCOL_GUID;
    EFI_LOADED_IMAGE_PROTOCOL *loaded = 0;
    system_table = st;
    bs = st->BootServices;
    const char *found = 0;
    const char *why = log_open(&found);
    ip_field("HV:CFG:V=", HV_CFG_LINE_VERSION); ip_field(":DEBUG=", HV_BUILD_DEBUG); ip_field(":MASK=", HV_CFG_MASK);
    ip_field(":DEF=", HV_CFG_DEFAULT_MASK); ip_field(":OPT=", HV_CFG_OPT); ip_field(":FIX=", HV_CFG_FIXTURE);
    ip_field(":SMP=", 0); ip_out("\r\n");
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
        if (!why) why = boot(image, loaded);
    }
    if (ip_inside) ip_stop(why);
    refuse(why);
}
