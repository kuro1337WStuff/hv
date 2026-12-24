/** @file The look program, the image `inplace look`: an EFI application that reads what
 * the in-place hypervisor's loader would rely on, prints it, and returns, so that the
 * firmware goes on to the next boot option. It is made for the first run on a real PC.
 *
 * What it changes, all of it: the registers of the serial port it prints to; port CF8h,
 * for each configuration read; where the serial card does not answer I/O, that card's
 * I/O decode, through EFI_PCI_IO_PROTOCOL.Attributes; for the time of some RDMSRs
 * with interrupts off, IDTR; and the firmware's watchdog timer. It writes no MSR and no
 * control register, leaves boot services on, and writes no variable, disk or file. It opens the
 * boot manager's file on each volume for reading, to see whether it is there, and closes it.
 *
 * Text goes to the firmware's console, and to the serial card that ip_log_pci_find()
 * names; without a card that answers I/O to the UART at 3F8h; where no UART answers,
 * to the console only.
 *
 * Lines: HV:CFG, then HV:LOOK:<group>: LOG, CPUID, MSR, FW, MAP, ACPI, PCI, CPU, CLOCK,
 * WOULD, LOG once more, END, and HV:STOCK:STOP:LOOK DONE. Unless the card takes the log,
 * each group waits for a key, 20 seconds at most. Numbers are 16 hexadecimal digits. LINES of
 * HV:LOOK:END counts the lines before it, LOST the characters that did not reach the
 * serial port or found no room in a line. No serial number and no SMBIOS table is read. Of a
 * volume with a boot manager the label, the sizes and the place are printed (ip_ask.h).
 *
 * WOULD asks what the loader asks, with the loader's own code (ip_ask.h, ip_same.h) and in its
 * order. HV:LOOK:WOULD:GO, near the end, is OK or the first name with which the loader would
 * refuse. Not asked, for it takes the allocation: whether the firmware grants the memory, and
 * the loader's check of its finished nested map.
 *
 * "p." is a physical page of UEFI 2.11 where it says so. Pure parts: ip_look.h. */
#include <Uefi.h>
#include <Guid/Acpi.h>
#include <Guid/GlobalVariable.h>
#include <Pi/PiMultiPhase.h> /* EFI_AP_PROCEDURE, which MpService.h does not include */
#include <Protocol/LoadedImage.h>
#include <Protocol/MpService.h>
#include <intrin.h>
#include "hv_config.h"
#include "ip_admit.h"
#include "ip_clock.h"
#include "ip_firmware.h"
#include "ip_log.h"
#include "ip_log_card.h"
#include "ip_log_pci.h"
#include "ip_look.h"
#include "ip_map.h"
#include "ip_pci_hide.h"
#include "ip_pci_way.h"
#include "ip_selectors.h"
#include "ip_state.h"
#include "ip_tables.h"
#include "stock_memory_type.h"

/* What ip_ask.h and ip_same.h print and read with; the bodies are below. */
static void text(const char *s);
static void field(const char *name, uint64_t value);
static void end(void);
static void op_cpuid(void *ctx, uint32_t leaf, uint32_t subleaf, uint32_t out[4]);
static uint64_t op_rdmsr(void *ctx, uint32_t msr);
static void op_wrmsr(void *ctx, uint32_t msr, uint64_t value);
#define ASK_HEAD "HV:LOOK:WOULD:"
#define ASK_TEXT(s) text(s)
#define ASK_FIELD(name, value) field(name, value)
#define ASK_END() end()
#include "ip_ask.h"
#include "ip_same.h"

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
/** NULL, or why CF8h is left alone: with HWCR bit 20, IoCfgGpFault, an access to CF8h
 * raises #GP (PPR 57896 Rev. 3.00 p. 203, for Family 1Ah Model 44h only; that another model
 * means the same by it is assumed). */
static const char *cf8_stop(void)
{
    uint64_t hwcr = 0;
    if (msr_stop) return msr_stop;
    return msr_known(0xc0010015u, &hwcr) && (hwcr >> 20 & 1) ? "CF8 FAULTS" : 0;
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
    if (!found) found = ip_log_pci_find(ip_card_read, 0, &card);
    /* A card whose I/O decode is off is switched on by the firmware; a bridge that
     * does not forward its ports is only reported (WINDOW=0). */
    if (!found && !card.decode) {
        card_status = ip_card_enable(bs, &card);
        asked = 1;
        found = ip_log_pci_find(ip_card_read, 0, &card);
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

static FirmwareMap memory_map;
static void look_map(void)
{
    const char *why = map_read(bs, &memory_map);
    if (why) said("HV:LOOK:MAP:STOP=", why);
    for (UINTN i = 0; i + memory_map.stride <= memory_map.bytes; i += memory_map.stride) {
        const EFI_MEMORY_DESCRIPTOR *d = (const EFI_MEMORY_DESCRIPTOR *)(memory_map.at + i);
        field("HV:LOOK:MAP:TYPE=", d->Type); field(":PA=", d->PhysicalStart); field(":PAGES=", d->NumberOfPages);
        field(":ATTRIBUTE=", d->Attribute); end();
    }
}

/* ---- ACPI ---- */
static uint64_t rsdp;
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
    const char *why = ip_look_acpi(rsdp, acpi_at, &memory_map, see_table, 0);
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
    const uint32_t seen = ip_look_pci(ip_card_read, 0, see_function, 0, &function);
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
    const char *why = ip_acpi_find(rsdp, acpi_at, &memory_map, "FACP", &table, &len);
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
static uint32_t writes_asked;
static EFI_HANDLE own_volume; /* the one this program came from */
static const char *go;        /* the first refusal; the calls of would() are in the loader's order */
static void would(const char *head, const char *why)
{
    said(head, why);
    if (!go) go = why;
}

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
    for (UINTN i = 0; i + memory_map.stride <= memory_map.bytes; i += memory_map.stride) {
        const EFI_MEMORY_DESCRIPTOR *d = (const EFI_MEMORY_DESCRIPTOR *)(memory_map.at + i);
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
    if (!go) go = why;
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
    static uint32_t ids[AskCpus];
    static Volumes volumes;
    static IpPciHide hide;
    static IpPciWay way;
    static StockMemoryRefusal bad;
    const StockSmpCpuOps ops = {op_cpuid, op_rdmsr, op_wrmsr, 0};
    static StockSmpCensus census; /* stays zero without a MADT */
    const uint8_t *table = 0;
    uint32_t len = 0, nested = 0, msr, r1[4], r8[4], r1f[4] = {0, 0, 0, 0}, extended[4];
    Probe probe;

    would("HV:LOOK:WOULD:LOG=", ip_look_refused(found, &choice, port_stop));
    op_cpuid(0, 0x80000000u, 0, extended);
    op_cpuid(0, 0x80000008u, 0, r8);
    if (extended[0] >= 0x8000001fu) op_cpuid(0, 0x8000001fu, 0, r1f);
    op_cpuid(0, 0x80000001u, 0, extended);
    op_cpuid(0, 1, 0, r1);
    const char *why = probe_begin(&probe);
    if (why) { would("HV:LOOK:WOULD:MSRS=", why); return; }
    const char *admitted = ip_admit(&ops, &admit);
    ip_msr_cpu_read(&cpu);
    ip_msr_guest_init(&cpu, &guest);
    ip_map_cpu_init(&memory, extended[3], r8[0], r1f[1], op_rdmsr(0, 0x277));
    for (unsigned i = 0; (msr = ip_map_cpu_msr(&memory, i)) != 0; ++i) ip_map_cpu_set(&memory, msr, op_rdmsr(0, msr));
    probe_end(&probe);
    would("HV:LOOK:WOULD:ADMIT=", admitted);
    said("HV:LOOK:WOULD:SMM=", ip_msr_smm_open(&guest)); /* no refusal */
    field("HV:LOOK:WOULD:WRITESASKED=", writes_asked); end();

    why = ip_acpi_find(rsdp, acpi_at, &memory_map, "APIC", &table, &len);
    if (!why) why = ip_acpi_processors(table, len, ids, AskCpus, &census);
    if (!why) why = ip_alike_first(ids, census.count, r1[1] >> 24);
    would("HV:LOOK:WOULD:PROCESSORS=", why);
    if (why) said("HV:LOOK:WOULD:ALIKE=", "NOT ASKED");
    else would("HV:LOOK:WOULD:ALIKE=", ask_processors(bs, &memory, ids, census.count, choice.on_card && !port_stop));

    why = volumes_ask(bs, own_volume, 1, 1, &volumes);
    text("HV:LOOK:WOULD:VOLUMES="); text(why ? why : "OK"); field(":SEEN=", volumes.count);
    field(":WITH=", volumes.with); end();
    if (!go) go = why;
    const char *before_stop = look_at(&look_before, 1);
    if (!go) go = before_stop;
    would("HV:LOOK:WOULD:CLOCK=", clock_stop);

    uint64_t bytes = ip_look_block(census.count ? census.count : 1);
    why = ip_map_cpu_refused(&memory);
    if (!why) why = ip_map_pages(&memory, bytes + 0x1000, 2, 16 + IpMapSetPlaces, &nested);
    bytes += (uint64_t)nested << 12;
    text("HV:LOOK:WOULD:MAP="); text(why ? why : "OK"); field(":NESTED=", nested); field(":BYTES=", bytes); end();
    if (!go) go = why;

    /* The loader asks for the block, what is shown in its place and one page more in one piece. */
    const uint64_t block = free_below(UINT64_C(1) << 32, (2 * bytes + 0x1000) >> 12), low = free_below(0x100000, 1);
    const StockMemoryView view = {table_entry, 0, &memory.mtrr, memory.pat, __readcr3(), __readcr4(),
                                  stock_smp_host_table_limit(memory.mtrr.phys_bits, UINT64_C(1) << 47)};
    const StockMemorySpan span[] = {{"BLOCK", block, (UINT32)(bytes >> 12), 1}, {"LOW PAGE", low, 1, 0}};
    why = !block ? "NO MEMORY BELOW 4 GIB" : !low ? "NO PAGE BELOW 1 MIB" :
          !stock_memory_wb(&view, span, 2, &bad) ? "CONTROL MEMORY TYPE" : 0;
    text("HV:LOOK:WOULD:MEMTYPE="); text(why ? why : "OK");
    field(":BLOCK=", block); field(":LOW=", low);
    if (block && low && why) { field(":PA=", bad.pa); field(":MTRR=", bad.mtrr); field(":PAT=", bad.pat); }
    end();
    if (!go) go = why;

    why = ask_hide(choice.on_card && !port_stop ? &card : 0, admit.svm_edx, memory.pat, guest.hwcr, &view, rsdp,
                   &memory_map, &hide, &way);
    text("HV:LOOK:WOULD:HIDE="); text(why ? why : "OK"); field(":DEVICES=", hide.devices); field(":AT=", hide.device[0]);
    field(":BRIDGE=", hide.device[1]); field(":MEMORY=", hide.memory); field(":WAY=", way.bridges);
    field(":BESIDE=", way.others); end();
    if (!go) go = why;
    would_state();
    bs->Stall(250000); /* the loader measures its clock between the two looks */
    would("HV:LOOK:WOULD:STEADY=", before_stop ? before_stop : look_steady());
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
        wait_for_key(system_table);
    }
}

EFI_STATUS EFIAPI EfiMain(EFI_HANDLE image, EFI_SYSTEM_TABLE *st)
{
    static EFI_GUID loaded_image = EFI_LOADED_IMAGE_PROTOCOL_GUID;
    EFI_LOADED_IMAGE_PROTOCOL *loaded = 0;
    system_table = st;
    bs = st->BootServices;
    if (bs->HandleProtocol(image, &loaded_image, (void **)&loaded) == EFI_SUCCESS && loaded) own_volume = loaded->DeviceHandle;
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
    map_drop(bs, &memory_map);
    watchdog();
    look_log();
    said("HV:LOOK:WOULD:GO=", go);
    const uint64_t lines = line.lines, lost = (uint64_t)port.lost + line.cut;
    field("HV:LOOK:END:LINES=", lines); field(":LOST=", lost); end();
    said("HV:STOCK:STOP:", "LOOK DONE");
    screen("Windows starts next. If it does not, choose Windows in the firmware's boot menu.\r\n");
    ip_log_drain(&port);
    watchdog();
    wait_for_key(system_table);
    /* Not EFI_SUCCESS: when a Boot#### option returns that, a boot manager with a menu
     * stops at its menu; after another status it goes on in BootOrder (UEFI 2.11
     * p. 153). */
    return EFI_ABORTED;
}
