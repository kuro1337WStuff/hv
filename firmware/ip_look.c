/** @file The look program, the image `inplace look`: an EFI application that reads what
 * the in-place hypervisor's loader would rely on, prints it, and returns, so that the
 * firmware goes on to the next boot option. It is made for the first run on a real PC.
 *
 * What it changes, all of it: the registers of the serial port it prints to; port CF8h,
 * for each configuration read; where the serial card does not answer I/O, that card's
 * I/O decode, through EFI_PCI_IO_PROTOCOL.Attributes; for the time of some RDMSRs
 * with interrupts off, IDTR; and the firmware's watchdog timer. It writes no MSR and no
 * control register, leaves boot services on, and touches no variable, disk or file.
 *
 * Text goes to the firmware's console, and to the serial card that ip_log_pci_find()
 * names; without a card that answers I/O to the UART at 3F8h; where no UART answers,
 * to the console only.
 *
 * Lines: HV:CFG, then HV:LOOK:<group>: LOG, CPUID, MSR, FW, MAP, ACPI, PCI, CPU, CLOCK,
 * WOULD, LOG once more, END, and HV:STOCK:STOP:LOOK DONE. Unless the card takes the log,
 * each group waits for a key, 20 seconds at most. Numbers are 16 hexadecimal digits. LINES of
 * HV:LOOK:END counts the lines before it, LOST the characters that did not reach the
 * serial port or found no room in a line. No serial number, no SMBIOS table and no disk
 * name is read.
 *
 * "p." is a physical page of UEFI 2.11 where it says so. Pure parts: ip_look.h. */
#include <Uefi.h>
#include <Guid/Acpi.h>
#include <Guid/GlobalVariable.h>
#include <Pi/PiMultiPhase.h> /* EFI_AP_PROCEDURE, which MpService.h does not include */
#include <Protocol/MpService.h>
#include <Protocol/PciIo.h>
#include <intrin.h>
#include "hv_config.h"
#include "ip_admit.h"
#include "ip_clock.h"
#include "ip_log.h"
#include "ip_log_pci.h"
#include "ip_look.h"
#include "ip_map.h"
#include "ip_selectors.h"
#include "ip_state.h"
#include "ip_tables.h"
#include "stock_memory_type.h"

#if !HV_IP_LOOK
#error ip_look.c is built with HV_IP_LOOK = 1
#endif
#pragma intrinsic(_disable)

static EFI_SYSTEM_TABLE *system_table;
static EFI_BOOT_SERVICES *bs;
static IpLog port; /* the serial port; ports 0, as before it is opened: console only */
static IpLookLine line;

/* ---- output ---- */
static void screen(const char *text)
{
    static CHAR16 wide[IpLookLineMost + 3];
    unsigned n = 0;
    if (!system_table->ConOut) return;
    for (; text[n]; ++n) wide[n] = (CHAR16)(uint8_t)text[n];
    wide[n] = 0;
    system_table->ConOut->OutputString(system_table->ConOut, wide);
}
static void text(const char *s) { ip_look_text(&line, s); }
static void field(const char *name, uint64_t value) { ip_look_field(&line, name, value); }
static void end(void)
{
    const char *t = ip_look_end(&line);
    screen(t);
    ip_log_text(&port, t);
}
/** A whole line: a head and a name. */
static void said(const char *head, const char *name)
{
    text(head);
    text(name ? name : "OK");
    end();
}
/* ---- MSRs that may fault ---- */
/** A #GP that is none of ip_msr_read(): nothing can go on. The processor halts with
 * interrupts off and the machine stands until it is reset from outside. */
__declspec(noreturn) void ip_msr_gp_other(void) { for (;;) __halt(); }

/** An IDT for a short time, with interrupts off: the firmware's, but for the #GP gate
 * that ip_msr_read() needs. The firmware's own is not written. As the loader does it
 * (ip_loader.c); the selector is that of the firmware's own #GP gate. */
typedef struct { uint8_t firmware[16]; uint64_t flags; } Probe;
static uint64_t probe_idt[512];
static const char *probe_begin(Probe *p)
{
    uint8_t own[16];
    /* ip_msr_gp_gate drops the fault's frame and leaves with RET: with a shadow stack,
     * CR4.CET (APM vol. 2 p. 510), that RET raises #CP (pp. 728, 1174). */
    if (__readcr4() >> 23 & 1) return "SHADOW STACK";
    p->flags = __readeflags();
    _disable();
    __sidt(p->firmware);
    const uint16_t limit = ip_le16(p->firmware);
    if (limit < 14 * 16 - 1 || limit >= sizeof probe_idt) {
        __writeeflags(p->flags);
        return "FIRMWARE IDT";
    }
    __movsb((uint8_t *)probe_idt, (const uint8_t *)ip_le64(p->firmware + 2), limit + 1u);
    const uint16_t selector = (uint16_t)(probe_idt[2 * 13] >> 16);
    ip_idt_gate(probe_idt, 13, (uint64_t)ip_msr_gp_gate, selector, 0);
    __movsb(own, p->firmware, 2);
    ip_put64(own + 2, (uint64_t)probe_idt);
    __lidt(own);
    return 0;
}
static void probe_end(const Probe *p)
{
    __lidt((void *)p->firmware);
    __writeeflags(p->flags);
}

static uint32_t msr_number[IpLookMsrMost];
static uint64_t msr_value[IpLookMsrMost];
static uint8_t msr_fault[IpLookMsrMost];
static unsigned msr_count;
static const char *msr_stop = "NOT READ";

/** Read every MSR of the list on this processor. */
static void msr_read_all(void)
{
    Probe probe;
    msr_count = ip_look_msrs(msr_number, IpLookMsrMost);
    if (msr_count > IpLookMsrMost) msr_count = IpLookMsrMost;
    msr_stop = probe_begin(&probe);
    if (msr_stop) return;
    for (unsigned i = 0; i < msr_count; ++i) msr_fault[i] = (uint8_t)ip_msr_read(msr_number[i], &msr_value[i]);
    probe_end(&probe);
}
/** @return 1 and the value if the MSR was read without a fault. */
static int msr_known(uint32_t msr, uint64_t *value)
{
    if (msr_stop) return 0;
    for (unsigned i = 0; i < msr_count; ++i)
        if (msr_number[i] == msr && !msr_fault[i]) {
            *value = msr_value[i];
            return 1;
        }
    return 0;
}

/* ---- the log ---- */
/** A configuration dword of segment 0 through CF8h and CFCh, with no interrupt between
 * the two. */
static uint32_t pci_read(void *ctx, uint32_t address)
{
    (void)ctx;
    const uint64_t flags = __readeflags();
    _disable();
    __outdword(0xcf8, 0x80000000u | address);
    const uint32_t value = __indword(0xcfc);
    __writeeflags(flags);
    return value;
}

/** NULL, or why CF8h is left alone: with HWCR bit 20, IoCfgGpFault, an access to CF8h
 * raises #GP (PPR 57896 Rev. 3.00 p. 203). */
static const char *cf8_stop(void)
{
    uint64_t hwcr = 0;
    if (msr_stop) return msr_stop;
    return msr_known(0xc0010015u, &hwcr) && (hwcr >> 20 & 1) ? "CF8 FAULTS" : 0;
}

/** Ask the firmware to switch the card's I/O decode on. */
static EFI_STATUS card_enable(const IpLogPci *card)
{
    static EFI_GUID guid = EFI_PCI_IO_PROTOCOL_GUID;
    EFI_HANDLE *handles = 0;
    UINTN count = 0;
    EFI_STATUS status = bs->LocateHandleBuffer(ByProtocol, &guid, 0, &count, &handles);
    if (status != EFI_SUCCESS) return status;
    status = EFI_NOT_FOUND;
    for (UINTN i = 0; i < count; ++i) {
        EFI_PCI_IO_PROTOCOL *io = 0;
        UINTN segment = 0, bus = 0, device = 0, function = 0;
        if (bs->HandleProtocol(handles[i], &guid, (void **)&io) != EFI_SUCCESS || !io ||
            io->GetLocation(io, &segment, &bus, &device, &function) != EFI_SUCCESS) continue;
        if (segment || bus != card->bus || device != card->device || function != card->function) continue;
        status = io->Attributes(io, EfiPciIoAttributeOperationEnable, EFI_PCI_IO_ATTRIBUTE_IO, 0);
        break;
    }
    bs->FreePool(handles);
    return status;
}

/* What became of the choice of the serial port: said at the start and again at the end,
 * where the screen still shows it. */
static IpLogPci card; /* zeros stay where the finder writes nothing */
static const char *found, *port_stop;
static IpLookPort choice;
static EFI_STATUS card_status;
static int asked;

/** Choose the serial port and open it. */
static void log_open(void)
{
    found = cf8_stop();
    if (!found) found = ip_log_pci_find(pci_read, 0, &card);
    /* A card whose I/O decode is off is switched on by the firmware; a bridge that
     * does not forward its ports is only reported (WINDOW=0). */
    if (!found && !card.decode) {
        card_status = card_enable(&card);
        asked = 1;
        found = ip_log_pci_find(pci_read, 0, &card);
    }
    choice = ip_look_choose(found, &card);
    port_stop = ip_log_open(&port, choice.base, choice.divisor, choice.ports);
}

/** The finder's whole record and the port that was taken. */
static void look_log(void)
{
    const char *why = port_stop;
    text("HV:LOOK:LOG:USE="); text(why ? "SCREEN" : choice.use); field(":BASE=", choice.base);
    field(":PORTS=", choice.ports); field(":DIVISOR=", choice.divisor); text(":PORT="); text(why ? why : "OK"); end();
    text("HV:LOOK:LOG:FIND="); text(found ? found : "OK");
    if (asked) field(":ENABLE=", card_status);
    end();
    field("HV:LOOK:LOG:CARD:ID=", card.id); field(":CLASS=", card.class_code); field(":BUS=", card.bus);
    field(":DEVICE=", card.device); field(":FUNCTION=", card.function); field(":BAR=", card.bar);
    field(":BASE=", card.base); field(":PORTS=", card.ports); field(":DECODE=", card.decode);
    field(":WINDOW=", card.window); field(":FUNCTIONS=", card.functions); field(":CHOICES=", card.choices);
    field(":BRIDGES=", card.bridges); field(":DIVISOR=", card.divisor); end();
    for (unsigned i = 0; i < card.bridges && i < IpLogPciPath; ++i) {
        field("HV:LOOK:LOG:PATH:N=", i); field(":AT=", card.path[i]); end();
    }
}

/* ---- CPUID and MSRs ---- */
static void op_cpuid(void *ctx, uint32_t leaf, uint32_t subleaf, uint32_t out[4])
{
    (void)ctx;
    __cpuidex((int *)out, (int)leaf, (int)subleaf);
}
static void see_leaf(void *ctx, uint32_t leaf, uint32_t subleaf, const uint32_t r[4])
{
    (void)ctx;
    field("HV:LOOK:CPUID:LEAF=", leaf); field(":SUB=", subleaf);
    field(":EAX=", r[0]); field(":EBX=", r[1]); field(":ECX=", r[2]); field(":EDX=", r[3]); end();
}
static void look_msr(void)
{
    if (msr_stop) { said("HV:LOOK:MSR:STOP=", msr_stop); return; }
    for (unsigned i = 0; i < msr_count; ++i) {
        field("HV:LOOK:MSR:MSR=", msr_number[i]);
        if (msr_fault[i]) text(":FAULT");
        else field(":VALUE=", msr_value[i]);
        end();
    }
}

/* ---- firmware and memory map ---- */
static void look_variable(const char *name, CHAR16 *variable)
{
    static EFI_GUID global = EFI_GLOBAL_VARIABLE;
    uint8_t value = 0;
    UINTN size = sizeof value;
    const EFI_STATUS status = system_table->RuntimeServices->GetVariable(variable, &global, 0, &size, &value);
    text("HV:LOOK:FW:"); text(name); field(":STATUS=", status);
    if (status == EFI_SUCCESS) field(":VALUE=", value);
    end();
}
/** One of the boot manager's variables: UINT16 numbers of Boot#### options (UEFI 2.11
 * pp. 163, 165), each as the four digits of that name. */
static void look_boot(const char *name, CHAR16 *variable)
{
    static EFI_GUID global = EFI_GLOBAL_VARIABLE;
    static uint8_t value[256];
    UINTN size = sizeof value;
    const EFI_STATUS status = system_table->RuntimeServices->GetVariable(variable, &global, 0, &size, value);
    text("HV:LOOK:FW:"); text(name); field(":STATUS=", status);
    if (status == EFI_SUCCESS) {
        field(":SIZE=", size); text(":BOOT=");
        for (UINTN i = 0; i + 1 < size; i += 2) {
            const uint8_t number[2] = {value[i + 1], value[i]};
            if (i) text(",");
            ip_look_bytes(&line, number, 2);
        }
    }
    end();
}
static void look_firmware(void)
{
    static CHAR16 secure_boot[] = L"SecureBoot", setup_mode[] = L"SetupMode";
    field("HV:LOOK:FW:CR0=", __readcr0()); field(":CR3=", __readcr3()); field(":CR4=", __readcr4());
    field(":CR8=", __readcr8()); end();
    const CHAR16 *vendor = system_table->FirmwareVendor;
    text("HV:LOOK:FW:VENDOR=");
    for (unsigned i = 0; vendor && vendor[i] && i < 64; ++i) {
        const uint8_t c = vendor[i] < 0x100 ? (uint8_t)vendor[i] : 0;
        ip_look_ascii(&line, &c, 1);
    }
    field(":REVISION=", system_table->FirmwareRevision); field(":UEFI=", system_table->Hdr.Revision); end();
    look_variable("SECUREBOOT", secure_boot);
    look_variable("SETUPMODE", setup_mode);
    static CHAR16 current[] = L"BootCurrent", order[] = L"BootOrder", next[] = L"BootNext";
    look_boot("BOOTCURRENT", current);
    look_boot("BOOTORDER", order);
    look_boot("BOOTNEXT", next);
}

static uint8_t *memory_map;
static UINTN memory_map_bytes, memory_map_stride;
static void look_map(void)
{
    UINTN size = 0, key = 0;
    UINT32 version = 0;
    (void)bs->GetMemoryMap(&size, 0, &key, &memory_map_stride, &version);
    size += 8 * (memory_map_stride ? memory_map_stride : sizeof(EFI_MEMORY_DESCRIPTOR));
    if (bs->AllocatePool(EfiLoaderData, size, (void **)&memory_map) != EFI_SUCCESS ||
        bs->GetMemoryMap(&size, (EFI_MEMORY_DESCRIPTOR *)memory_map, &key, &memory_map_stride, &version) != EFI_SUCCESS ||
        !memory_map_stride) {
        said("HV:LOOK:MAP:STOP=", "MEMORY MAP");
        return;
    }
    memory_map_bytes = size;
    for (UINTN i = 0; i + memory_map_stride <= size; i += memory_map_stride) {
        const EFI_MEMORY_DESCRIPTOR *d = (const EFI_MEMORY_DESCRIPTOR *)(memory_map + i);
        field("HV:LOOK:MAP:TYPE=", d->Type); field(":PA=", d->PhysicalStart); field(":PAGES=", d->NumberOfPages);
        field(":ATTRIBUTE=", d->Attribute); end();
    }
}

/* ---- ACPI ---- */
static uint64_t rsdp;
static const uint8_t *acpi_at(void *ctx, uint64_t pa, uint32_t len)
{
    (void)ctx;
    return !pa || pa >> 47 || len > (UINT64_C(1) << 47) - pa ? 0 : (const uint8_t *)pa;
}
static void see_table(void *ctx, uint64_t pa, const uint8_t *header, const uint8_t *table, uint32_t length)
{
    (void)ctx;
    field("HV:LOOK:ACPI:TABLE:AT=", pa); text(":SIG="); ip_look_ascii(&line, header, 4);
    field(":LENGTH=", length); text(":OEMTABLE="); ip_look_ascii(&line, header + 16, 8);
    text(":SUM="); text(!table ? "NOT READ" : stock_smp_sum_ok(table, length) ? "OK" : "BAD"); end();
    if (!table || !ip_look_in_full(header)) return;
    for (uint32_t at = 0; at < length; at += 32) {
        text("HV:LOOK:ACPI:DATA:SIG="); ip_look_ascii(&line, header, 4); field(":AT=", at); text(":");
        ip_look_bytes(&line, table + at, length - at < 32 ? length - at : 32);
        end();
    }
}
static void look_tables(void)
{
    static EFI_GUID acpi20 = EFI_ACPI_20_TABLE_GUID;
    for (UINTN i = 0; i < system_table->NumberOfTableEntries; ++i) {
        const uint8_t *a = (const uint8_t *)&system_table->ConfigurationTable[i].VendorGuid, *b = (const uint8_t *)&acpi20;
        unsigned n = 0;
        while (n < sizeof acpi20 && a[n] == b[n]) ++n;
        if (n == sizeof acpi20) rsdp = (uint64_t)system_table->ConfigurationTable[i].VendorTable;
    }
    field("HV:LOOK:ACPI:RSDP=", rsdp); end();
    const char *why = ip_look_acpi(rsdp, acpi_at, 0, see_table, 0);
    if (why) said("HV:LOOK:ACPI:STOP=", why);
}

/* ---- PCI ---- */
static void see_function(void *ctx, const IpLookFunction *f)
{
    (void)ctx;
    const uint32_t type = f->reg[3] >> 16 & 0x7f;
    field("HV:LOOK:PCI:AT=", f->at); field(":ID=", f->reg[0]); field(":CLASS=", f->reg[2]);
    field(":COMMAND=", f->reg[1] & 0xffff); field(":HEADER=", f->reg[3] >> 16 & 0xff); end();
    field("HV:LOOK:PCI:BAR:AT=", f->at);
    for (unsigned i = 0; i < (type == 0 ? 6u : type == 1 ? 2u : 0u); ++i) field(":BAR=", f->reg[4 + i]);
    end();
    if (type == 1) { /* 18h bus numbers, 1Ch-33h the windows */
        field("HV:LOOK:PCI:BRIDGE:AT=", f->at); field(":BUSES=", f->reg[6]); field(":IO=", f->reg[7]);
        field(":MEMORY=", f->reg[8]); field(":PREFETCH=", f->reg[9]); field(":PREFETCHBASE=", f->reg[10]);
        field(":PREFETCHLIMIT=", f->reg[11]); field(":IOUPPER=", f->reg[12]); end();
    }
    if (f->caps) {
        field("HV:LOOK:PCI:CAPS:AT=", f->at); text(":IDS=");
        ip_look_bytes(&line, f->cap_id, f->caps);
        end();
    }
}
static void look_pci(void)
{
    static IpLookFunction function;
    const char *why = cf8_stop();
    if (why) { said("HV:LOOK:PCI:STOP=", why); return; }
    const uint32_t seen = ip_look_pci(pci_read, 0, see_function, 0, &function);
    field("HV:LOOK:PCI:FUNCTIONS=", seen); end();
}

/* ---- the processors ---- */
enum { IpLookCpus = 512 };
typedef struct {
    uint64_t value[IpLookValues];
    uint32_t apic;
    volatile uint8_t done;
} Processor;
static Processor others[IpLookCpus], first;
static volatile long arrived;
static uint32_t mtrr_list[IpLookMsrMost];
static unsigned mtrr_count;
static uint32_t have; /* bit i: the first processor read the MSR of value i */

static uint32_t apic_id(void)
{
    int r[4];
    __cpuid(r, 0);
    if ((uint32_t)r[0] >= 0xb) {
        __cpuidex(r, 0xb, 0);
        return (uint32_t)r[3];
    }
    __cpuid(r, 1);
    return (uint32_t)r[1] >> 24;
}
/** Only RDMSRs that the first processor made without a fault: no IDT of ours is loaded
 * on another processor. */
static void processor_read(Processor *p)
{
    uint64_t sum = IP_LOOK_SUM_START;
    for (unsigned i = 0; i < mtrr_count; ++i) sum = ip_look_sum(sum, __readmsr(mtrr_list[i]));
    for (unsigned i = 0; i < IpLookValues; ++i)
        p->value[i] = i == IpLookMtrrs ? sum : have >> i & 1 ? __readmsr(ip_look_value_msr[i]) : 0;
    p->apic = apic_id();
    p->done = 1;
}
static VOID EFIAPI processor_entry(VOID *context)
{
    (void)context;
    const long slot = _InterlockedIncrement(&arrived) - 1;
    if (slot < IpLookCpus) processor_read(&others[slot]);
}

static void look_cpus(void)
{
    static EFI_GUID guid = EFI_MP_SERVICES_PROTOCOL_GUID;
    EFI_MP_SERVICES_PROTOCOL *mp = 0;
    UINTN total = 0, enabled = 0, self = 0;
    uint64_t ignored;
    for (unsigned i = 0; i < msr_count && !msr_stop; ++i)
        if (ip_look_mtrr(msr_number[i]) && !msr_fault[i]) mtrr_list[mtrr_count++] = msr_number[i];
    for (unsigned i = 0; i < IpLookValues; ++i)
        if (ip_look_value_msr[i] && msr_known(ip_look_value_msr[i], &ignored)) have |= 1u << i;
    processor_read(&first);
    field("HV:LOOK:CPU:FIRST:APIC=", first.apic); field(":HAVE=", have); field(":MTRRS=", mtrr_count);
    for (unsigned i = 0; i < IpLookValues; ++i) {
        text(":"); text(ip_look_value_name[i]); field("=", first.value[i]);
    }
    end();
    if (bs->LocateProtocol(&guid, 0, (void **)&mp) != EFI_SUCCESS || !mp ||
        mp->GetNumberOfProcessors(mp, &total, &enabled) != EFI_SUCCESS || mp->WhoAmI(mp, &self) != EFI_SUCCESS) {
        said("HV:LOOK:CPU:STOP=", "NO MP SERVICES");
        return;
    }
    field("HV:LOOK:CPU:COUNT=", total); field(":ENABLED=", enabled); field(":SELF=", self); end();
    for (UINTN i = 0; i < total; ++i) {
        static EFI_PROCESSOR_INFORMATION info;
        const EFI_STATUS status = mp->GetProcessorInfo(mp, i, &info);
        field("HV:LOOK:CPU:N=", i);
        if (status != EFI_SUCCESS) field(":STATUS=", status);
        else {
            field(":APIC=", info.ProcessorId); field(":STATE=", info.StatusFlag); field(":PACKAGE=", info.Location.Package);
            field(":CORE=", info.Location.Core); field(":THREAD=", info.Location.Thread);
        }
        end();
    }
    const EFI_STATUS status = mp->StartupAllAPs(mp, processor_entry, FALSE, 0, 1000000, 0, 0);
    unsigned answered = 0, same = 0;
    for (long n = 0; n < arrived && n < IpLookCpus; ++n) {
        const Processor *p = &others[n];
        if (!p->done) continue;
        ++answered;
        unsigned differs = 0;
        for (unsigned i = 0; i < IpLookValues; ++i) {
            if (!ip_look_differs(i, p->value[i], first.value[i])) continue;
            field("HV:LOOK:CPU:DIFFERS:APIC=", p->apic); text(":WHAT="); text(ip_look_value_name[i]);
            field(":VALUE=", p->value[i]); field(":FIRST=", first.value[i]); end();
            ++differs;
        }
        same += !differs;
    }
    field("HV:LOOK:CPU:RUN:STATUS=", status); field(":ARRIVED=", (uint64_t)arrived); field(":ANSWERED=", answered);
    field(":SAME=", same); end();
}

/* ---- the clock ---- */
static const char *clock_stop;
static void look_clock(void)
{
    static IpPmTimer timer;
    static IpClock clock;
    const uint8_t *table = 0;
    uint32_t len = 0;
    uint8_t reset_value = 0;
    uint16_t reset_port = 0;
    const char *why = ip_acpi_find(rsdp, acpi_at, 0, "FACP", &table, &len);
    if (!why) {
        reset_port = ip_acpi_reset_port(table, len, &reset_value);
        why = ip_pm_timer_from_fadt(table, len, &timer);
    }
    if (!why) why = ip_clock_measure(&timer, &clock);
    clock_stop = why;
    if (why) { said("HV:LOOK:CLOCK:STOP=", why); return; }
    field("HV:LOOK:CLOCK:HZ=", clock.hz); field(":ERRORPPB=", clock.error_ppb); field(":FACTS=", clock.facts);
    field(":PM=", timer.address); field(":MEMORY=", timer.memory); field(":BITS=", timer.bits);
    field(":RESET=", reset_port); end();
}

/* ---- the loader's checks, without acting ---- */
/** A stand-in for the block that the loader would allocate: nothing is allocated, its
 * pages are only judged. */
enum { IpLookBlockBytes = 0x200000 };
static uint32_t writes_asked;

static uint64_t op_rdmsr(void *ctx, uint32_t msr)
{
    uint64_t value = 0;
    (void)ctx;
    return ip_msr_read(msr, &value) ? 0 : value;
}
static void op_wrmsr(void *ctx, uint32_t msr, uint64_t value) { (void)ctx; (void)msr; (void)value; ++writes_asked; }
static uint64_t table_entry(void *ctx, uint64_t table_pa, unsigned index)
{
    (void)ctx;
    return ((const volatile uint64_t *)table_pa)[index];
}

/** The highest free memory below `limit` that holds `pages`, as a place where an
 * allocation could land. @return 0 for none. */
static uint64_t free_below(uint64_t limit, uint64_t pages)
{
    uint64_t best = 0;
    for (UINTN i = 0; i + memory_map_stride <= memory_map_bytes && memory_map_stride; i += memory_map_stride) {
        const EFI_MEMORY_DESCRIPTOR *d = (const EFI_MEMORY_DESCRIPTOR *)(memory_map + i);
        if (d->Type != EfiConventionalMemory || d->PhysicalStart >= limit) continue;
        uint64_t top = d->PhysicalStart + (d->NumberOfPages << 12);
        if (top > limit) top = limit;
        if ((top - d->PhysicalStart) >> 12 < pages) continue;
        const uint64_t at = top - (pages << 12);
        if (at > best) best = at;
    }
    return best;
}

/** What ip_state_fill() would say to these registers. Set are the ones its verdict
 * depends on; the VMCB it fills is this program's own memory and nobody enters it. */
static void would_state(void)
{
    static uint8_t vmcb[4096], gdtr[10];
    static IpLive live;
    uint16_t selector[8];
    _sgdt(gdtr);
    ip_selectors(selector);
    live.es = selector[0];
    live.cs = selector[1];
    live.ss = selector[2];
    live.ds = selector[3];
    live.gdt_limit = ip_le16(gdtr);
    live.gdt_base = ip_le64(gdtr + 2);
    live.cr0 = __readcr0();
    live.cr4 = __readcr4();
    live.efer = __readmsr(0xc0000080u); /* EFER (APM vol. 2 p. 518); long mode is on here */
    const char *why = ip_state_fill(vmcb, &live, (const uint8_t *)live.gdt_base);
    text("HV:LOOK:WOULD:STATE="); text(why ? why : "OK"); field(":EFER=", live.efer);
    field(":ES=", live.es); field(":CS=", live.cs); field(":SS=", live.ss); field(":DS=", live.ds);
    field(":GDT=", live.gdt_base); field(":LIMIT=", live.gdt_limit); end();
}

static void look_would(void)
{
    static IpAdmit admit;
    static IpMsrCpu cpu;
    static IpMsrGuest guest;
    static IpMapCpu memory;
    const StockSmpCpuOps ops = {op_cpuid, op_rdmsr, op_wrmsr, 0};
    static StockSmpCensus census; /* stays zero without a MADT */
    const uint8_t *table = 0;
    uint32_t len = 0, nested = 0, r1[4], r8[4], r1f[4] = {0, 0, 0, 0}, extended[4];
    Probe probe;

    const char *why = ip_acpi_find(rsdp, acpi_at, 0, "APIC", &table, &len);
    if (!why) why = ip_acpi_processors(table, len, 0, 0, &census);
    said("HV:LOOK:WOULD:PROCESSORS=", why);
    said("HV:LOOK:WOULD:CLOCK=", clock_stop);
    would_state();

    op_cpuid(0, 0x80000000u, 0, extended);
    op_cpuid(0, 0x80000008u, 0, r8);
    if (extended[0] >= 0x8000001fu) op_cpuid(0, 0x8000001fu, 0, r1f);
    op_cpuid(0, 0x80000001u, 0, r1);

    why = probe_begin(&probe);
    if (why) { said("HV:LOOK:WOULD:MSRS=", why); return; }
    const char *admitted = ip_admit(&ops, &admit);
    if (!admitted && census.count > 1) admitted = ip_admit_several(&admit, op_rdmsr(0, 0x1b));
    ip_msr_cpu_read(&cpu);
    ip_msr_guest_init(&cpu, &guest);
    ip_map_cpu_init(&memory, r1[3], r8[0], r1f[1], op_rdmsr(0, 0x277));
    uint32_t msr;
    for (unsigned i = 0; (msr = ip_map_cpu_msr(&memory, i)) != 0; ++i) ip_map_cpu_set(&memory, msr, op_rdmsr(0, msr));
    probe_end(&probe);

    said("HV:LOOK:WOULD:ADMIT=", admitted);
    said("HV:LOOK:WOULD:SMM=", ip_msr_smm_open(&guest));
    field("HV:LOOK:WOULD:WRITESASKED=", writes_asked); end();

    why = ip_map_cpu_refused(&memory);
    if (!why) why = ip_map_pages(&memory, IpLookBlockBytes, 2, 16 + IpMapSetPlaces, &nested);
    text("HV:LOOK:WOULD:MAP="); text(why ? why : "OK"); field(":NESTED=", nested); end();

    const uint64_t block = free_below(UINT64_C(1) << 32, IpLookBlockBytes >> 12), low = free_below(0x100000, 1);
    if (!block || !low) { said("HV:LOOK:WOULD:MEMTYPE=", "NO MEMORY"); return; }
    const StockMemoryView view = {table_entry, 0, &memory.mtrr, memory.pat, __readcr3(), __readcr4(),
                                  stock_smp_host_table_limit(memory.mtrr.phys_bits, UINT64_C(1) << 47)};
    const StockMemorySpan span[] = {{"BLOCK", block, IpLookBlockBytes >> 12, 1}, {"LOW PAGE", low, 1, 0}};
    static StockMemoryRefusal bad;
    const int wb = stock_memory_wb(&view, span, 2, &bad);
    text("HV:LOOK:WOULD:MEMTYPE="); text(wb ? "OK" : "CONTROL MEMORY TYPE");
    field(":BLOCK=", block); field(":LOW=", low);
    if (!wb) { field(":PA=", bad.pa); field(":MTRR=", bad.mtrr); field(":PAT=", bad.pat); }
    end();
}

/** Twenty seconds, or a key. A key that was pressed before does not count. */
static void wait_for_key(void)
{
    EFI_SIMPLE_TEXT_INPUT_PROTOCOL *in = system_table->ConIn;
    EFI_INPUT_KEY key;
    for (unsigned i = 0; in && i < 64 && in->ReadKeyStroke(in, &key) == EFI_SUCCESS; ++i) {}
    for (unsigned i = 0; i < 200; ++i) {
        if (in && in->ReadKeyStroke(in, &key) == EFI_SUCCESS) return;
        bs->Stall(100000);
    }
}

static void look_cpuid(void) { ip_look_cpuid(op_cpuid, see_leaf, 0); }

/** The watchdog that the boot manager armed for 5 minutes (UEFI 2.11 p. 289), armed
 * again from here; the codes up to FFFFh are the firmware's own. */
static void watchdog(void) { (void)bs->SetWatchdogTimer(300, 0x10000, 0, 0); }

/** One group of lines. Unless the card takes the log, it waits to be read from the screen. */
static void group(void (*look)(void))
{
    watchdog();
    look();
    if (port_stop || !choice.on_card) { /* 3F8h may answer with nobody on its wire */
        screen("A key, or 20 seconds, for the next group.\r\n");
        watchdog();
        wait_for_key();
    }
}

EFI_STATUS EFIAPI EfiMain(EFI_HANDLE image, EFI_SYSTEM_TABLE *st)
{
    (void)image;
    system_table = st;
    bs = st->BootServices;
    /* On the screen only and not counted: a machine that stands in the reads below has
     * shown that the program started. */
    screen("HV:LOOK:START\r\n");
    watchdog();
    msr_read_all(); /* before the log: the walk over PCI asks HWCR */
    log_open(); /* before the first line, so that it reaches the port */
    field("HV:CFG:V=", HV_CFG_LINE_VERSION); field(":DEBUG=", HV_BUILD_DEBUG); field(":MASK=", HV_CFG_MASK);
    field(":DEF=", HV_CFG_DEFAULT_MASK); field(":OPT=", HV_CFG_OPT); field(":FIX=", HV_CFG_FIXTURE);
    field(":SMP=", 0); end();
    group(look_log);
    group(look_cpuid);
    group(look_msr);
    group(look_firmware);
    group(look_map);
    group(look_tables);
    group(look_pci);
    group(look_cpus);
    group(look_clock);
    group(look_would);
    if (memory_map) bs->FreePool(memory_map);
    watchdog();
    look_log();
    const uint64_t lines = line.lines, lost = (uint64_t)port.lost + line.cut;
    field("HV:LOOK:END:LINES=", lines); field(":LOST=", lost); end();
    said("HV:STOCK:STOP:", "LOOK DONE");
    screen("Windows starts next. If it does not, choose Windows in the firmware's boot menu.\r\n");
    ip_log_drain(&port);
    watchdog();
    wait_for_key();
    /* Not EFI_SUCCESS: when a Boot#### option returns that, a boot manager with a menu
     * stops at its menu; after another status it goes on in BootOrder (UEFI 2.11
     * p. 153). */
    return EFI_ABORTED;
}
