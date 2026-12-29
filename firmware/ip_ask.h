/** @file What has to be asked of the machine through its firmware before the hypervisor takes it:
 * every processor, the devices to hide, the registers, the volumes with a boot manager. The loader
 * (ip_loader.c) refuses by these answers, and the look program (ip_look.c) prints them, so both
 * say the same.
 *
 * Nothing here changes the machine: reads, and calls of the firmware that read. Files are opened
 * for reading, to see whether they are there.
 *
 * The includer defines before this file:
 *   ASK_HEAD             the start of a line, a string literal
 *   ASK_TEXT(text)       print
 *   ASK_FIELD(name, n)   print a name and 16 hexadecimal digits
 *   ASK_END()            end the line
 * and has op_cpuid(), op_rdmsr() and op_wrmsr() for StockSmpCpuOps.
 *
 * "p." is a physical page of UEFI 2.11 where it says so. The MP services are described by the PI
 * specification, which is not at hand: EDK II's MpService.h was read. */
#ifndef HV_IP_ASK_H
#define HV_IP_ASK_H
#include <Uefi.h>
#include <Guid/FileSystemInfo.h>
#include <Pi/PiMultiPhase.h> /* EFI_AP_PROCEDURE, which MpService.h does not include */
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>
#include <Protocol/MpService.h>
#include <Protocol/SimpleFileSystem.h>
#include <intrin.h>
#include "ip_alike.h"
#include "ip_clock.h"
#include "ip_firmware.h"
#include "ip_log_card.h"
#include "ip_map.h"
#include "ip_pci_hide.h"
#include "ip_pci_way.h"
#include "ip_state.h"
#include "ip_volume.h"
#include "stock_memory_type.h"

/* ---- the processors ---- */
enum { AskCpus = 255, AskTypes = 64 };
static IpAlike ask_first, ask_other;
static uint32_t ask_have; /* bit i: the first processor read ip_alike_msr[i] without a fault */
static struct { uint64_t value[AskTypes]; uint32_t msr[AskTypes], count; } ask_types; /* the first one's */
/** Images that take IVRS away and do not start in x2APIC mode: they leave it (ip_x2_leave.h) or refuse. The look program
 * says what it can know of that. */
#define ASK_MODES (HV_IP_IOMMU == 4 || HV_IP_IOMMU > 5 || HV_IP_LOOK)
#if ASK_MODES
static uint32_t ask_x2; /* how many of the processors that were judged are in x2APIC mode */
static int ask_all;     /* every processor of the MADT was judged, and none refused */
/** Of each processor that was judged, the first one in front: its APIC ID, and its register 410h, which it reads itself as
 * MSR 841h (APM vol. 2, 24593 Rev. 3.46, physical p. 1152). */
static struct { uint64_t control; uint32_t id; } ask_apic[AskCpus];
static uint32_t ask_judged;
/** In place of 410h, which has 32 bits: why it was not read. Bit 2 is clear in each. */
enum { AskXapic, AskNoSpace, AskFault, AskUntried };
#define ASK_UNREAD(why) (UINT64_C(1) << 63 | (why))
static const char *const ask_unread[] = {"XAPIC MODE", "NO EXTENDED REGISTERS", "FAULT", "NOT TRIED"};

/** Register 410h of the first processor, under the gate of probe_begin(). It is there with bit 31 of the version (p. 1126).
 * Outside x2APIC mode both MSRs raise #GP (p. 1151), and nobody has asked whether the tables map the APIC's page, so there
 * it is not read. */
static uint64_t ask_control_first(void)
{
    uint64_t value;
    if (ip_msr_read(0x1b, &value) || !(value >> 10 & 1)) return ASK_UNREAD(AskXapic);
    if (ip_msr_read(0x803, &value)) return ASK_UNREAD(AskFault);
    if (!(value >> 31 & 1)) return ASK_UNREAD(AskNoSpace);
    return ip_msr_read(0x841, &value) ? ASK_UNREAD(AskFault) : value;
}
/** The same of the processor this runs on. Another one than the first reads only what the first has read without a fault. */
static uint64_t ask_control(const IpAlike *p)
{
    const uint64_t first = ask_apic[0].control;
    if (!ask_judged) return first;
    if (!(p->msr[IpAlikeApic] >> 10 & 1)) return ASK_UNREAD(AskXapic);
    if (first == ASK_UNREAD(AskFault)) return first;
    if (first == ASK_UNREAD(AskXapic)) return ASK_UNREAD(AskUntried);
    if (!(__readmsr(0x803) >> 31 & 1)) return ASK_UNREAD(AskNoSpace);
    return first == ASK_UNREAD(AskNoSpace) ? ASK_UNREAD(AskUntried) : __readmsr(0x841);
}
#endif

/** Fill the record of the processor this runs on. On another one no IDT of ours is loaded, so it
 * makes only RDMSRs that the first one made without a fault, or that its CPUID promises. */
static void ask_record(IpAlike *p)
{
    const StockSmpCpuOps ops = {op_cpuid, op_rdmsr, op_wrmsr, 0};
    uint32_t r[4];
    __stosb((unsigned char *)p, 0, sizeof *p);
    p->refused = ip_admit(&ops, &p->admit);
    ip_msr_cpu_read(&p->cpu);
    op_cpuid(0, 1, 0, r); p->apic = r[1] >> 24;
    op_cpuid(0, 0x80000001u, 0, r); p->edx1 = r[3];
    op_cpuid(0, 0x80000008u, 0, r); p->eax8 = r[0];
    op_cpuid(0, 0x80000000u, 0, r);
    if (r[0] >= 0x8000001fu) { op_cpuid(0, 0x8000001fu, 0, r); p->ebx1f = r[1]; }
    p->facts = ip_tsc_facts();
    for (unsigned i = 0; i < IpAlikeMsrs; ++i) if (ask_have >> i & 1) p->msr[i] = __readmsr(ip_alike_msr[i]);
    for (uint32_t i = 0; i < ask_types.count && !p->type_msr; ++i) {
        const uint64_t value = __readmsr(ask_types.msr[i]);
        if (value == ask_types.value[i]) continue;
        p->type_msr = ask_types.msr[i];
        p->type_value = value;
    }
#if ASK_MODES
    ask_apic[ask_judged].id = p->apic;
    ask_apic[ask_judged].control = ask_control(p);
#endif
}
static uint64_t ask_tsc(void)
{
    _mm_lfence();
    const uint64_t now = __rdtsc();
    _mm_lfence();
    return now;
}
static VOID EFIAPI ask_record_there(VOID *record) { ask_record(record); }
static VOID EFIAPI ask_tsc_there(VOID *at) { *(volatile uint64_t *)at = ask_tsc(); }

/** @param hides a PCI device is to be hidden: then no access to its ports may raise an SMI. */
static const char *ask_judge(const IpAlike *p, int several, int hides)
{
#if ASK_MODES
    ask_x2 += (uint32_t)(p->msr[IpAlikeApic] >> 10 & 1); /* EXTD (APM vol. 2, 24593 Rev. 3.46, physical p. 1124) */
    ++ask_judged;
#endif
    const char *why = ip_alike_alone(p, several);
    if (!why && hides) why = ip_pci_trapped(&p->msr[IpAlikeTrap]);
    if (!why && p != &ask_first) why = ip_alike_same(p, &ask_first);
    if (!why) return 0;
    ASK_FIELD(ASK_HEAD "CPUS:REFUSED:APIC=", p->apic); ASK_FIELD(":TYPES=", p->type_msr); ASK_FIELD(":VALUE=", p->type_value);
    for (unsigned i = 0; i < IpAlikeMsrs; ++i) { ASK_FIELD(":MSR=", ip_alike_msr[i]); ASK_FIELD("=", p->msr[i]); }
    ASK_END();
    return why;
}

/** Ask every processor, one after the other, and hold the ones that ran against the MADT.
 * @param m     what ip_map_read() or its like has recorded of this processor: names the MSRs
 *              that decide memory types.
 * @param ids   of the MADT, `count` of them, at most AskCpus.
 * @param hides as for ask_judge().
 * @return NULL; a name of probe_begin() or ip_alike.h; "CF8 TRAPS"; "MAP WITHOUT MTRR"; "NO MP
 *         SERVICES": several processors, and nobody to run them; "PROCESSOR NO ANSWER": one did
 *         not come back within a second, and the firmware has ended it. */
static const char *ask_processors(EFI_BOOT_SERVICES *bs, const IpMapCpu *m, const uint32_t *ids, uint32_t count, int hides)
{
    static EFI_GUID guid = EFI_MP_SERVICES_PROTOCOL_GUID;
    static uint32_t answered[AskCpus];
    EFI_MP_SERVICES_PROTOCOL *mp = 0;
    UINTN total = 0, enabled = 0, self = 0;
    uint64_t longest = 0, value;
    uint32_t ran = 1, open, msr;
    Probe probe;
    const char *why = probe_begin(&probe);
    if (why) return why;
    ask_have = 0;
    ask_types.count = 0;
#if ASK_MODES
    ask_x2 = 0;
    ask_all = 0;
    ask_judged = 0;
#endif
    for (unsigned i = 0; i < IpAlikeMsrs; ++i) if (!ip_msr_read(ip_alike_msr[i], &value)) ask_have |= 1u << i;
    for (unsigned i = 0; (msr = ip_map_cpu_msr(m, i)) != 0 && ask_types.count < AskTypes; ++i) {
        if (ip_msr_read(msr, &value)) continue;
        ask_types.msr[ask_types.count] = msr;
        ask_types.value[ask_types.count++] = value;
    }
#if ASK_MODES
    ask_apic[0].control = ask_control_first();
#endif
    ask_record(&ask_first);
#if HV_IP_REFUSE == 1
    ask_first.msr[IpAlikeSyscfg] |= 1u << 23;
#endif
    probe_end(&probe);
    if (!ask_types.count || ask_types.msr[0] != 0xfe) return "MAP WITHOUT MTRR"; /* the others read it too */
    why = ask_judge(&ask_first, count > 1, hides);
    if (why) return why;
    answered[0] = ask_first.apic;
    open = (uint32_t)ip_alike_smm_open(&ask_first);

    if (bs->LocateProtocol(&guid, 0, (void **)&mp) != EFI_SUCCESS || !mp ||
        mp->GetNumberOfProcessors(mp, &total, &enabled) != EFI_SUCCESS || mp->WhoAmI(mp, &self) != EFI_SUCCESS) {
        if (count > 1) return "NO MP SERVICES";
        total = 0;
    }
    for (UINTN i = 0; i < total; ++i) {
        static EFI_PROCESSOR_INFORMATION info;
        static uint64_t there;
        if (i == self || mp->GetProcessorInfo(mp, i, &info) != EFI_SUCCESS || !(info.StatusFlag & PROCESSOR_ENABLED_BIT)) continue;
        if (ran == AskCpus) return "PROCESSORS NOT ALL HERE";
        EFI_STATUS status = mp->StartupThisAP(mp, ask_record_there, i, 0, 1000000, &ask_other, 0);
        const uint64_t before = ask_tsc();
        if (status == EFI_SUCCESS) status = mp->StartupThisAP(mp, ask_tsc_there, i, 0, 1000000, &there, 0);
        const uint64_t after = ask_tsc();
        if (status != EFI_SUCCESS) {
            ASK_FIELD(ASK_HEAD "CPUS:NOANSWER:APIC=", info.ProcessorId); ASK_FIELD(":STATUS=", status); ASK_END();
            return "PROCESSOR NO ANSWER";
        }
#if HV_IP_REFUSE == 2
        ask_other.type_msr = 0x2ff;
#elif HV_IP_REFUSE == 3
        there += UINT64_C(1) << 40;
#endif
        why = ask_judge(&ask_other, count > 1, hides);
        if (why) return why;
        why = ip_alike_tsc(before, there, after);
        if (why) {
            ASK_FIELD(ASK_HEAD "CPUS:TSC:APIC=", ask_other.apic); ASK_FIELD(":BEFORE=", before);
            ASK_FIELD(":THERE=", there); ASK_FIELD(":AFTER=", after); ASK_END();
            return why;
        }
        if (after - before > longest) longest = after - before;
        open += (uint32_t)ip_alike_smm_open(&ask_other);
        answered[ran++] = ask_other.apic;
    }
#if HV_IP_REFUSE == 5
    --ran;
#endif
    ASK_FIELD(ASK_HEAD "CPUS:MADT=", count); ASK_FIELD(":RAN=", ran); ASK_FIELD(":TYPES=", ask_types.count);
    ASK_FIELD(":TSCWITHIN=", longest); ASK_END();
    ASK_FIELD(ASK_HEAD "CPUS:SMMOPEN=", open); ASK_END(); /* how many of them; no refusal */
#if ASK_MODES
    why = ip_alike_roster(ids, count, answered, ran);
    ask_all = !why;
    return why;
#else
    return ip_alike_roster(ids, count, answered, ran);
#endif
}

#if ASK_MODES
/** May the table IVRS go, with the APICs as the firmware has left them? Behind ask_processors().
 *
 * The Windows 10 of the bench ends itself with stop 5Ch before its second processor starts if it finds x2APIC mode and
 * no IVRS, also without a hypervisor; in xAPIC mode it starts (observed on VMware). What another system does is not
 * known, so the mode alone refuses.
 *
 * Every processor counts, because ip_alike_same() compares the address in MSR 1Bh and not the mode. A line CPUS:X2APIC=
 * in front of the refusal says how many are in it. EXTD is bit 10 (APM vol. 2, 24593 Rev. 3.46, physical pp. 1124, 1149).
 * @return NULL; "X2APIC MODE WITHOUT IVRS"; "NOT ASKED": ask_processors() has refused, so not every mode is known. */
static const char *ask_modes(void)
{
    if (!ask_all) return "NOT ASKED";
    if (!ask_x2) return 0;
    ASK_FIELD(ASK_HEAD "CPUS:X2APIC=", ask_x2); ASK_END();
    return "X2APIC MODE WITHOUT IVRS";
}
static const char ask_try[] = "X2APIC MODE CAN BE TRIED";
/** Could a message of xAPIC mode reach a processor that it is not for? With bit 2 of its register 410h clear a processor
 * compares only bits 3:0 of a physical destination with its ID, and takes each one that ends in Fh for a broadcast (PPR
 * 57896 Rev. 3.00, physical p. 64; p. 184 says the same of MSR 841h). It is the one that receives which compares, so one
 * with the bit clear is enough, and then no ID may be above 14. One whose register was not read counts as clear.
 *
 * A set bit answers for the loader's own calls only. An INIT puts 410h back to 0 (APM p. 1125; PPR 57896, physical p. 55),
 * and the hypervisor sends one to each processor that the system starts (ip_serve()). Nobody sets the bit again.
 *
 * Lines CPUS:X2APIC:CONTROL=, with the APIC ID: of the first processor, and of each one with another answer. The register
 * and in words its bit 2, or NOT READ and why:
 *   NO EXTENDED REGISTERS  bit 31 of its version is clear
 *   FAULT                  the first processor's read raised #GP, so no other one has tried
 *   XAPIC MODE             it is in that mode
 *   NOT TRIED              it may have the register, but the first one is in xAPIC mode or has none
 * A physical Family 1Ah Model 44h processor in x2APIC mode should give a number: by PPR 57896 Rev. 3.00 bit 31 of its
 * version is set (physical p. 175), and MSR 841h can be read and is 0 after a reset (p. 184). The processor of a VMware VM
 * says the same family and model, and there the register could not be read (trial 619). */
static int ask_astray(void)
{
    int high = 0, narrow = 0;
    for (uint32_t i = 0; i < ask_judged; ++i) {
        const uint64_t control = ask_apic[i].control;
        high |= ask_apic[i].id > 14;
        narrow |= !(control >> 2 & 1);
        if (i && control == ask_apic[0].control) continue;
        if (control >> 63) { ASK_TEXT(ASK_HEAD "CPUS:X2APIC:CONTROL=NOT READ:"); ASK_TEXT(ask_unread[control & 3]); }
        else { ASK_FIELD(ASK_HEAD "CPUS:X2APIC:CONTROL=", control); ASK_TEXT(control >> 2 & 1 ? ":BIT2=SET" : ":BIT2=CLEAR"); }
        ASK_FIELD(":APIC=", ask_apic[i].id); ASK_END();
    }
    return high && narrow;
}
/** ask_modes(), and if the mode stands in the way: could it be left? All that can be known without trying. Whether the
 * processor allows the change is not among it (ip_x2_leave.h). A line CPUS:X2APIC:STAYS= in front of the refusal says
 * why not:
 *   FIRST PROCESSOR  it is in xAPIC mode itself, and the try is made on it
 *   MADT TYPE 9      an enabled processor has the entry that is made for the x2APIC interrupt model (ACPI 6.6, physical
 *                    pp. 213, 214). A system that finds xAPIC mode may not take it: that is not known
 *   APIC PAGE        the firmware's tables do not map the APIC's page to itself, writable
 *   APIC PAGE TYPE   it would not be uncached: UC in the MTRRs gives UC unless the PAT has WC (APM p. 694, Table 7-11)
 *   LVT ENTRIES      fewer than the six that are kept; bits 23:16 of the version have the number less one (APM p. 1126)
 *   APIC ID WIDTH    ask_astray(): in xAPIC mode a call to one processor could reach another one, also the one that calls.
 *                    Other sources let the processor compare eight bits whatever the bit says (ip_x2_leave.h), so a
 *                    machine may be refused here that would do it right
 * @param view of this processor. That the others have the same tables is asked there.
 * @return as ask_modes(), or ask_try, which is neither a yes nor a refusal. */
static const char *ask_leave(const StockMemoryView *view, uint64_t rsdp, FirmwareMap *map)
{
    const char *why = ask_modes(), *stays = 0;
    if (!why || !ask_all) return why;
    const int astray = ask_astray();
    const uint64_t base = ask_first.msr[IpAlikeApic], page = base & UINT64_C(0x000ffffffffff000);
    const uint8_t *madt = 0;
    uint32_t len = 0;
    if (!(base >> 10 & 1)) stays = "FIRST PROCESSOR";
    if (!stays) stays = ip_acpi_find(rsdp, acpi_at, map, "APIC", &madt, &len);
    for (uint32_t off = 44; !stays && off < len; off += madt[off + 1]) /* ip_acpi_processors() has checked the lengths */
        if (madt[off] == 9 && madt[off + 8] & 1) stays = "MADT TYPE 9";
    if (!stays && !stock_memory_writable(view, page)) stays = "APIC PAGE";
    if (!stays && (stock_mtrr_type(view->mtrr, page) & 7 || (view->pat >> 8 * stock_memory_pat_index(view, page) & 7) == StockMtrrWc))
        stays = "APIC PAGE TYPE";
    if (!stays && (__readmsr(0x803) >> 16 & 0xff) < 5) stays = "LVT ENTRIES";
    if (!stays && astray) stays = "APIC ID WIDTH";
    if (!stays) return ask_try;
    ASK_TEXT(ASK_HEAD "CPUS:X2APIC:STAYS="); ASK_TEXT(stays); ASK_END();
    return why;
}
#endif

/* ---- what the guest does not find ---- */
/** Do both ways to configuration space lead to the function at this place?
 * @param view the firmware's own page tables: it reads configuration space through them. */
static const char *ask_both_ways(const StockMemoryView *view, const IpPciHide *h, uint32_t at)
{
    const uint64_t page = ip_pci_page(h, at);
    if (stock_memory_pat_index(view, page) < 0) return "PCI MCFG NOT MAPPED";
    return ip_mmcfg_read(page) != ip_card_read(0, at << 8) ? "PCI MCFG DIFFERS" : 0;
}
/** Choose the devices and find their pages. The I/O traps are ask_processors()'s.
 * @param on   the card, if the log goes to it; else NULL.
 * @param pat  of this processor. @param hwcr as well; bit 20 is IoCfgGpFault.
 * @param h, w zeroed. Without `devices` nothing is to be hidden.
 * @return NULL; a name of ip_pci_hide.h or ip_pci_way.h; "CF8 FAULTS"; "PCI NO MCFG"; "PCI MCFG
 *         NOT MAPPED"; "PCI MCFG DIFFERS": a register read by memory is not the one read by
 *         port; "ADMIT NO DECODE ASSISTS": a lost write could not be told from another
 *         (ip_mov_store.h); "HOST PAT": the pages would not be UC. */
static const char *ask_hide(const IpLogPci *on, uint32_t svm_edx, uint64_t pat, uint64_t hwcr, const StockMemoryView *view,
                            uint64_t rsdp, FirmwareMap *map, IpPciHide *h, IpPciWay *w)
{
    const uint8_t *table = 0;
    uint32_t len = 0;
    const char *why = 0;
    if (on) ip_pci_hide_card(ip_card_read, 0, on, h);
#if HV_IP_HIDE_CLASS && !HV_IP_LINK /* with it shut_choose() has chosen the device (ip_shut_ask.h) */
    else why = hwcr >> 20 & 1 ? "CF8 FAULTS" : ip_pci_hide_class(ip_card_read, 0, HV_IP_HIDE_CLASS, h);
#else
    (void)hwcr;
#endif
    if (why || !h->devices) return why;
    if (!(svm_edx >> 7 & 1)) return "ADMIT NO DECODE ASSISTS";
    if (pat >> 24 & 7) return "HOST PAT";
    if (ip_acpi_find(rsdp, acpi_at, map, "MCFG", &table, &len)) return "PCI NO MCFG";
    why = ip_pci_mcfg(table, len, h);
    for (uint32_t i = 0; i < h->devices && !why; ++i) why = ask_both_ways(view, h, h->device[i]);
    if (why || !on) return why;
    why = ip_way_record(ip_card_read, 0, on, h, w);
    for (uint32_t i = 0, at; !why && (at = ip_way_place(w, i)) != ~0u; ++i) why = ask_both_ways(view, h, at);
    return why;
}

#if HV_IP_IOMMU || HV_IP_LOOK
/** Hide the function of the hypervisor's own IOMMU too, and find its page. Behind ask_hide(), for one entry of the MCFG
 * has to hold all that is hidden, and behind the questions of unit_ask() (ip_iommu_take.h) about CF8h, the decode
 * assists and the PAT, which are those of ask_hide() where that hides a device.
 * @param at the place of the function.
 * @return NULL; "IOMMU FUNCTION 0"; "PCI NO MCFG"; a name of ip_pci_mcfg(); "PCI MCFG NOT MAPPED"; "PCI MCFG DIFFERS". */
static const char *ask_unit(const StockMemoryView *view, uint64_t rsdp, FirmwareMap *map, uint32_t at, IpPciHide *h)
{
    const uint8_t *table = 0;
    uint32_t len = 0;
    const char *why = ip_pci_hide_unit(ip_card_read, 0, at, h);
    if (why) return why;
    if (ip_acpi_find(rsdp, acpi_at, map, "MCFG", &table, &len)) return "PCI NO MCFG";
    why = ip_pci_mcfg(table, len, h);
    return why ? why : ask_both_ways(view, h, at);
}
#endif

/* ---- the registers ---- */
/** What ip_state_fill() will say to the registers of this processor. The VMCB it fills is this
 * program's own memory, and nobody enters it.
 * @param live zeroed; gets the ones that the verdict depends on.
 * @return as ip_state_fill(). */
static const char *ask_state(IpLive *live)
{
    static uint8_t vmcb[4096];
    uint8_t gdtr[10];
    uint16_t selector[8];
    _sgdt(gdtr);
    ip_selectors(selector);
    live->es = selector[0];
    live->cs = selector[1];
    live->ss = selector[2];
    live->ds = selector[3];
    live->gdt_limit = ip_le16(gdtr);
    live->gdt_base = ip_le64(gdtr + 2);
    live->cr0 = __readcr0();
    live->cr4 = __readcr4();
    live->efer = __readmsr(0xc0000080u); /* EFER (APM vol. 2 p. 518); long mode is on here */
    return ip_state_fill(vmcb, live, (const uint8_t *)live->gdt_base);
}

/* ---- the volumes ---- */
#if HV_IP_LINK /* on our own medium only, under a name that no firmware and no Windows entry starts; pack_iso.py */
static CHAR16 boot_path[] = L"\\EFI\\Microsoft\\Boot\\hvbootmg.efi";
#else
static CHAR16 boot_path[] = L"\\EFI\\Microsoft\\Boot\\bootmgfw.efi";
#endif
enum { AskVolumes = 64 };
/** What volumes_ask() found. */
typedef struct { EFI_HANDLE pick; UINTN count, with; unsigned index; uint8_t own; } Volumes;

/** Size of the disk under a volume, 0 if the firmware does not say: the device path without its
 * Hard Drive node leads to it. */
static uint64_t volume_disk(EFI_BOOT_SERVICES *bs, const uint8_t *path, uint32_t used)
{
    static EFI_GUID block = EFI_BLOCK_IO_PROTOCOL_GUID;
    static uint8_t disk[512];
    static const uint8_t last[4] = {0x7f, 0xff, 4, 0};
    EFI_DEVICE_PATH_PROTOCOL *rest = (EFI_DEVICE_PATH_PROTOCOL *)disk;
    EFI_BLOCK_IO_PROTOCOL *io = 0;
    EFI_HANDLE handle = 0;
    if (used + 4 > sizeof disk) return 0;
    __movsb(disk, path, used);
    __movsb(disk + used, last, 4);
    if (bs->LocateDevicePath(&block, &rest, &handle) != EFI_SUCCESS || rest->Type != 0x7f ||
        bs->HandleProtocol(handle, &block, (void **)&io) != EFI_SUCCESS || !io || !io->Media) return 0;
    return (io->Media->LastBlock + 1) * io->Media->BlockSize;
}
/** Say which disk a volume is on, so that a person can find it: the PCI devices on the way, NVMe,
 * SATA or USB, the sizes and the label. Not the numbers that name one device among all, which
 * the same nodes hold: EUI-64 and partition signature.
 * Nodes: PCI p. 346 (1, 1), USB p. 354 (3, 5), SATA p. 355 (3, 18), NVMe p. 372 (3, 23), Hard
 * Drive p. 379 (4, 1); label and size p. 571, all of UEFI 2.11. */
static void volume_say(EFI_BOOT_SERVICES *bs, EFI_HANDLE volume, EFI_FILE_PROTOCOL *root, UINTN index, int own)
{
    static EFI_GUID guid = EFI_DEVICE_PATH_PROTOCOL_GUID, about = EFI_FILE_SYSTEM_INFO_ID;
    static union { EFI_FILE_SYSTEM_INFO info; uint8_t bytes[512]; } u;
    const uint8_t *path = 0;
    UINTN size = sizeof u;
    uint32_t used = 0;
    ASK_FIELD(ASK_HEAD "VOLUME:N=", index); ASK_FIELD(":OWN=", (uint64_t)own);
    if (bs->HandleProtocol(volume, &guid, (void **)&path) == EFI_SUCCESS && path)
        for (const uint8_t *n = path; n[0] != 0x7f && ip_le16(n + 2) >= 4 && used < 4096; n = path + used) {
            const unsigned kind = n[0] << 8 | n[1];
            if (kind == 0x101) ASK_FIELD(":PCI=", (uint64_t)n[5] << 8 | n[4]);
            else if (kind == 0x305) ASK_FIELD(":USB=", n[4]);
            else if (kind == 0x312) ASK_FIELD(":SATA=", ip_le16(n + 4));
            else if (kind == 0x317) ASK_FIELD(":NVME=", ip_le32(n + 4));
            else if (kind == 0x401) {
                ASK_FIELD(":DISKBYTES=", volume_disk(bs, path, used));
                ASK_FIELD(":PARTITION=", ip_le32(n + 4));
            }
            used += ip_le16(n + 2);
        }
    if (root->GetInfo(root, &about, &size, &u) == EFI_SUCCESS) {
        ASK_FIELD(":BYTES=", u.info.VolumeSize);
        ASK_TEXT(":LABEL=");
        for (const CHAR16 *c = u.info.VolumeLabel; (const uint8_t *)(c + 1) <= u.bytes + size && *c; ++c) {
            const char one[2] = {*c > 0x20 && *c < 0x7f ? (char)*c : '.', 0};
            ASK_TEXT(one);
        }
    }
    ASK_END();
}
/** Is the boot manager on this volume? Prints a line about it if so and `say`. */
static int volume_has(EFI_BOOT_SERVICES *bs, EFI_HANDLE volume, UINTN index, int own, int say)
{
    static EFI_GUID file_system = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = 0;
    EFI_FILE_PROTOCOL *root = 0, *file = 0;
    if (bs->HandleProtocol(volume, &file_system, (void **)&fs) != EFI_SUCCESS || !fs ||
        fs->OpenVolume(fs, &root) != EFI_SUCCESS || !root) return 0;
    const int has = root->Open(root, &file, boot_path, EFI_FILE_MODE_READ, 0) == EFI_SUCCESS && file;
    if (has) file->Close(file);
    if (has && say) volume_say(bs, volume, root, index, own);
    root->Close(root);
    return has;
}
/** Look for the boot manager on the volumes that the firmware has now.
 * @param own    the volume this program came from.
 * @param before no driver was started yet that the firmware had left out: more volumes can come,
 *               so only what more of them cannot change is a refusal (ip_volume_before()).
 * @param say    a line for each volume with the file; at two that nobody chooses between there
 *               are lines in any case, and at a refusal with HV_IP_SCREEN for each that has it.
 * @return NULL; "TOO MANY VOLUMES"; a name of ip_volume.h; without `before` also "NO VOLUMES". With
 *         HV_IP_SCREEN the rule is ip_volume_guest(), with the same names before and behind the entry. */
static const char *volumes_ask(EFI_BOOT_SERVICES *bs, EFI_HANDLE own, int before, int say, Volumes *v)
{
    static EFI_GUID file_system = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
    static IpVolume volume[AskVolumes];
    EFI_HANDLE *handles = 0;
    const char *why = 0;
    v->count = v->with = 0;
#if HV_IP_SCREEN
    before = 0; /* no driver is started later, so no volume comes: the first answer is the whole one */
#endif
    if (bs->LocateHandleBuffer(ByProtocol, &file_system, 0, &v->count, &handles) != EFI_SUCCESS) {
        v->count = 0;
        return before ? 0 : "NO VOLUMES";
    }
    if (v->count > AskVolumes) why = "TOO MANY VOLUMES";
    for (UINTN i = 0; i < v->count && !why; ++i) {
        volume[i].own = handles[i] == own;
        volume[i].has = (uint8_t)volume_has(bs, handles[i], i, volume[i].own, say);
        v->with += volume[i].has;
    }
#if HV_IP_REFUSE == 6
    if (before) { /* two that nobody chooses between, however many the firmware has connected */
        volume[0].own = volume[1].own = 0;
        volume[0].has = volume[1].has = 1;
        why = ip_volume_before(volume, 2);
    }
#endif
#if HV_IP_SCREEN /* the guest is a test program of our own medium, never the PC's Windows */
    if (!why) why = ip_volume_guest(volume, (unsigned)v->count, &v->index);
#else
    if (!why) why = before ? ip_volume_before(volume, (unsigned)v->count) : ip_volume_pick(volume, (unsigned)v->count, &v->index);
#endif
    if (!why && !before) { v->pick = handles[v->index]; v->own = volume[v->index].own; }
    if (why && v->with > (HV_IP_SCREEN ? 0 : 1) && !say)
        for (UINTN i = 0; i < v->count; ++i) if (volume[i].has) (void)volume_has(bs, handles[i], i, volume[i].own, 1);
    bs->FreePool(handles);
    return why;
}
#endif
