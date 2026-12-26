/** @file The look program, the image `inplace look`: an EFI application that reads what
 * the in-place hypervisor's loader would rely on, prints it, and returns, so that the
 * firmware goes on to the next boot option. It is made for the first run on a real PC.
 *
 * What it changes, all of it: the registers of the serial port it prints to; port CF8h,
 * for each configuration read; where the serial card does not answer I/O, that card's
 * I/O decode until it returns, through EFI_PCI_IO_PROTOCOL.Attributes; for the time of some
 * RDMSRs with interrupts off, IDTR; the firmware's watchdog timer; and until it returns the text
 * mode of the console, for the largest one. It writes no MSR and no control register, leaves boot
 * services on, and writes no variable, disk or file. It opens the boot manager's file on each
 * volume for reading, to see whether it is there, and closes it.
 *
 * Text goes to the firmware's console, and to the serial card that ip_log_pci_find()
 * names; without a card that answers I/O to the UART at 3F8h; where no UART answers,
 * to the console only.
 *
 * Lines: HV:CFG, then HV:LOOK:<group>: LOG, CPUID, MSR, FW, MAP, ACPI, PCI, NET, then IOMMU with
 * SLEEP and SMBIOS, BOOT, CPU, CLOCK, WOULD, LINK, LOG once more, END, and
 * HV:STOCK:STOP:LOOK DONE. The program waits for a key or some 20 seconds behind each group (Stall()
 * waits at least as long as it is asked to, UEFI 2.11 p. 290), also where the card takes the log:
 * nothing here notices a cable that is dead. HASH, NET, IOMMU, BOOT,
 * WOULD and LINK decide something: they stop wherever the screen is full (ip_look_page.h), and behind
 * such a stop the screen, and only it, says HV:LOOK:PART=02 and so on. Of the long dumps the screen
 * keeps the end. HV:LOOK:LOG:SCREEN names the text mode, the one before it (WAS, FF: none) and the
 * STOPS so far.
 *
 * Numbers are 16 hexadecimal digits, on the screen without leading zeros; small ones two. LINES of
 * HV:LOOK:END counts the lines before it, LOST the characters that did not reach the serial port
 * or found no room in a line. Of a volume with a boot manager the label, the sizes and the place
 * are printed (ip_ask.h).
 *
 * ACPI ends with a SHA-256 of every table that the XSDT or the RSDT names, of the DSDT and of the
 * FACS, so that two starts can be compared, and names those that may differ on one machine. The
 * screen gets a short line for each, with the first 16 digits; the serial line has the whole one.
 *
 * NET to BOOT are the facts that decide whether a network port could belong to the hypervisor;
 * LINK says them again together, for a port of vendor 1D6A with each bridge above it. No serial
 * number, UUID, asset tag or MAC address is printed, nor the name of a boot entry:
 * ip_look_smbios.h and ip_look_boot.h do not hand them out.
 *
 * LINK then asks for each such port, and without one for the first network controller (STAND IN),
 * what the loader asks with the word `link`, with its own code: ip_shut_ask.h. HV:LOOK:WOULD:LINK is
 * OK or the first refusal, with the function and the value it was found at. If something shares the
 * bridge, HV:LOOK:WOULD:LINK:SHARED is the answer for a bridge that stays visible, as with the word
 * `shared`, so that the rest is asked as well. Neither changes GO, which is about a loader without
 * these words, and an OK counts only where GO is OK too.
 *
 * An OK is no more than that nothing asked here stands in the way. Right below the answers
 * HV:LOOK:WOULD:LINK:NOT ASKED names what is not asked. Of the loader's refusals these are
 *   WINDOWS      LINK WINDOWS ALONE;
 *   TWO DEVICES  LINK TWO DEVICES: here each port gets its own answer, also if two have one ID;
 *   IN USE       LINK IN USE: whether the driver goes, and whether the port's I/O ports can be switched off.
 *                A port that has some is no refusal here;
 *   NET          NET BRIDGE, and what only an image with the word `packets` asks: NET CARD, NET BAR, NET NOT
 *                UNCACHED, NET L0S, LINK NO RANDOM, LINK NO ADDRESSES and LINK ADDRESSES WRONG.
 * LINK NO HANDLES is about connecting the drivers, which this program does not do. Nobody asks yet: GAP, which
 * is LINK GAP; TABLES, which is LINK NAMED and LINK TABLES; IOMMU, which is LINK IOMMU. There are facts: the
 * IOMMU's registers, HEST, the load options that name a file (FILES, how many of how many), who
 * has opened the port's PCI I/O protocol. Each HV:LOOK:PCI:ROM line has the expansion ROM's register
 * and the others that a later step has to change (ip_look_shut.h).
 *
 * IOMMU (ip_look_iommu.h) says what there is, switched on in the setup or not. FUNCTION is each PCI
 * function of the IOMMU's class, UNIT each capability block with its base and Enable; ON is whether it
 * translates, or why its registers were not read: without Enable they do not answer at the base. Of the
 * first unit there follow BLOCK, REGISTERS, FEATURES, and RANGE: the type of the range in the firmware's
 * memory map, and how many of the DSDT and the SSDTs (AML) hold its address as bytes (NAMING). Of IVRS
 * there are its units, memory ranges and aliases, a bounded number of each, and TABLE counts them all;
 * PARSER is the answer of the hypervisor's own parser, which is stricter. HV:LOOK:PCI:ACS has ACS and ATS
 * of the port and of each bridge above it. HV:LOOK:WOULD:IOMMU is OK or the first reason why the
 * hypervisor could not take the unit as it is, or not hide it (ask_unit() of ip_ask.h, ip_ivrs.h). Only an image with
 * HV_IP_IOMMU asks that, so it changes neither GO nor LINK. Such an image also refuses with CF8 TRAPS, of which GO
 * says nothing on a machine without a serial card.
 *
 * Left out, because it would be a write or no manual at hand describes it for every machine: the size
 * of an expansion ROM by its register; the processor's internal registers behind 60h and 64h; PM1
 * control in memory; the registers of the network chip, known from drivers only. AML is not
 * interpreted, so whether S3 is offered stays open.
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
#include <Guid/SmBios.h>
#include <Pi/PiMultiPhase.h> /* EFI_AP_PROCEDURE, which MpService.h does not include */
#include <Protocol/LoadedImage.h>
#include <Protocol/MpService.h>
#include <intrin.h>
#include "amd_vi_ivrs.h"
#include "hv_config.h"
#include "hv_sha256.h"
#include "ip_admit.h"
#include "ip_clock.h"
#include "ip_firmware.h"
#include "ip_iommu_ask.h"
#include "ip_ivrs.h"
#include "ip_log.h"
#include "ip_log_card.h"
#include "ip_log_pci.h"
#include "ip_look.h"
#include "ip_look_boot.h"
#include "ip_look_iommu.h"
#include "ip_look_link.h"
#include "ip_look_net.h"
#include "ip_look_page.h"
#include "ip_look_shut.h"
#include "ip_look_smbios.h"
#include "ip_map.h"
#include "ip_pci_hide.h"
#include "ip_pci_way.h"
#include "ip_selectors.h"
#include "ip_shut_record.h"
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
/* What ip_shut_ask.h judges, and last judged: `judged` belongs to its refusal. */
static struct { uint32_t at; int visible; } link_port;
static IpLookShut judged;
static const char *link_pick(const IpNetList *l, IpShut *s)
{
    const char *why = ip_shut_way(l, link_port.at, link_port.visible, s);
    if (why) judged = ip_look_shut_way(l, link_port.at);
    return why;
}
#define SHUT_PICK(list, shut) link_pick(list, shut)
#define SHUT_FRESH(record) __stosb((unsigned char *)&(record), 0, sizeof(record))
#define SHUT_AT(place) (judged.at = (place), judged.name = 0)
#define SHUT_NOTE(what, number) (judged.name = (what), judged.value = (number))
#define SHUT_NEXT(why, what, number) do { if (!(why)) SHUT_NOTE(what, number); } while (0)
#include "ip_shut_ask.h"

#if !HV_IP_LOOK
#error ip_look.c is built with HV_IP_LOOK = 1
#endif
#pragma intrinsic(_disable)

static EFI_SYSTEM_TABLE *system_table;
static EFI_BOOT_SERVICES *bs;
static IpLog port; /* the serial port; ports 0, as before it is opened: console only */
static IpLookLine line;
static IpLookLine brief; /* what the screen gets in place of a long line (end_brief()) */
static IpLookPage page;
static const char *port_stop; /* NULL: a serial port is open */
static IpLookPort choice;     /* and which */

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
enum { LookModes = 64 /**< text modes that are asked for */ };
static INT32 mode_before = -1; /* the console's text mode at the start; -1: it was in none (p. 497) */
/** Take the text mode with the most characters; one that cannot be set is passed over, and if none
 * can, the present one stays. SetMode() clears the screen (p. 503). */
static void console_open(void)
{
    static uint32_t size[LookModes];
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *out = system_table->ConOut;
    UINTN columns = 0, rows = 0;
    ip_look_page_size(&page, 0, 0);
    if (!out) return;
    mode_before = out->Mode->Mode;
    const INT32 count = out->Mode->MaxMode < LookModes ? out->Mode->MaxMode : LookModes;
    for (INT32 i = 0; i < count; ++i)
        if (out->QueryMode(out, (UINTN)i, &columns, &rows) == EFI_SUCCESS && columns <= 0xffff && rows <= 0xffff)
            size[i] = (uint32_t)(columns * rows);
    INT32 best;
    while ((best = ip_look_page_largest(size, count, mode_before)) != mode_before) {
        if (out->SetMode(out, (UINTN)best) == EFI_SUCCESS) break;
        size[best] = 0;
    }
    if (out->Mode->Mode >= 0 && out->QueryMode(out, (UINTN)out->Mode->Mode, &columns, &rows) == EFI_SUCCESS)
        ip_look_page_size(&page, columns, rows);
}
/** Set the old text mode again, where there was one. */
static void console_back(void)
{
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *out = system_table->ConOut;
    if (out && mode_before >= 0 && out->Mode->Mode != mode_before) (void)out->SetMode(out, (UINTN)mode_before);
}
/** The watchdog that the boot manager armed for 5 minutes (UEFI 2.11 p. 289), armed
 * again from here; the codes up to FFFFh are the firmware's own. */
static void watchdog(void) { (void)bs->SetWatchdogTimer(300, 0x10000, 0, 0); }
/** Stop until the screen has been read, whatever takes the log: a port sends with nobody on its
 * wire. The question has no LF, which would take one row more. */
static void pause(const char *question)
{
    screen(question);
    watchdog();
    wait_for_key(system_table);
    screen("\r\n");
}
/** Every line comes to the screen through here. @param length without CR and LF. */
static void show(const char *t, uint32_t length)
{
    static char shorter[IpLookLineMost + 3];
    length = ip_look_page_short(t, length, shorter);
    if (ip_look_page_full(&page, length)) {
        static IpLookLine head;
        pause("Screen full. A key, or 20 seconds, for more of this group.");
        ip_look_page_stop(&page);
        const uint8_t part = page.part > 0xff ? 0xff : (uint8_t)page.part;
        ip_look_text(&head, "HV:LOOK:PART=");
        ip_look_bytes(&head, &part, 1);
        ip_look_page_line(&page, head.used);
        screen(ip_look_end(&head));
    }
    ip_look_page_line(&page, length);
    screen(shorter);
}
static void text(const char *s) { ip_look_text(&line, s); }
static void field(const char *name, uint64_t value) { ip_look_field(&line, name, value); }
/** A name and a small number, two hexadecimal digits. */
static void small(const char *name, uint32_t value)
{
    const uint8_t byte = value > 0xff ? 0xff : (uint8_t)value;
    text(name);
    ip_look_bytes(&line, &byte, 1);
}
static void end(void)
{
    const uint32_t length = line.used;
    const char *t = ip_look_end(&line);
    show(t, length);
    ip_log_text(&port, t);
}
/** End the line, which goes to the serial port only; the screen gets `brief`. */
static void end_brief(void)
{
    const uint32_t length = brief.used;
    show(ip_look_end(&brief), length);
    ip_log_text(&port, ip_look_end(&line));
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
static const char *found;
static EFI_STATUS card_status;
static EFI_PCI_IO_PROTOCOL *card_switched;
static int asked;

/** Choose the serial port and open it. */
static void log_open(void)
{
    found = cf8_stop();
    if (!found) found = ip_log_pci_find(ip_card_read, 0, &card);
    /* A card whose I/O decode is off is switched on by the firmware; a bridge that
     * does not forward its ports is only reported (WINDOW=0). */
    if (!found && !card.decode) {
        card_status = ip_card_enable(bs, &card, &card_switched);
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
    const EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *out = system_table->ConOut;
    small("HV:LOOK:LOG:SCREEN:MODE=", out ? (uint32_t)out->Mode->Mode : 0xff); small(":WAS=", (uint32_t)mode_before);
    small(":MODES=", out ? (uint32_t)out->Mode->MaxMode : 0); field(":COLUMNS=", page.columns); field(":ROWS=", page.rows);
    small(":STOPS=", page.stops); end();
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
/** The configuration table that the firmware publishes under a GUID, 0 for none. */
static uint64_t published(const EFI_GUID *guid)
{
    const uint8_t *b = (const uint8_t *)guid;
    for (UINTN i = 0; i < system_table->NumberOfTableEntries; ++i) {
        const uint8_t *a = (const uint8_t *)&system_table->ConfigurationTable[i].VendorGuid;
        unsigned n = 0;
        while (n < sizeof *guid && a[n] == b[n]) ++n;
        if (n == sizeof *guid) return (uint64_t)system_table->ConfigurationTable[i].VendorTable;
    }
    return 0;
}
static IpLinkTableList acpi_list; /* from look_hashes() on */
/** One line for each table, to hold two starts of this machine against each other: another
 * setting may add, take away or change one. WRITTEN says which may differ without that
 * (ip_link_written()). AML is hashed like the rest and not interpreted. */
static void look_hashes(void)
{
    const IpLinkTableList *list = &acpi_list;
    ip_link_tables(rsdp, acpi_at, &memory_map, &acpi_list);
    for (uint32_t i = 0; i < list->count; ++i) {
        uint8_t hash[32];
        const uint64_t pa = list->t[i].pa;
        const uint8_t *header = acpi_at(&memory_map, pa, 36);
        field("HV:LOOK:ACPI:HASH:AT=", pa); text(":FROM="); text(list->t[i].from);
        if (!header) { text(":STOP=NOT READ"); end(); continue; }
        const uint32_t length = stock_smp_le32(header + 4);
        const uint8_t *whole = length >= 36 && length <= IpLinkHashMost ? acpi_at(&memory_map, pa, length) : 0;
        text(":SIG="); ip_look_ascii(&line, header, 4);
        if (!ip_link_facs(header)) { text(":OEMTABLE="); ip_look_ascii(&line, header + 16, 8); } /* ACPI 6.6 p. 176 */
        field(":LENGTH=", length); small(":REVISION=", ip_link_revision(header));
        text(":WRITTEN="); text(ip_link_written(header)); text(":SHA256=");
        if (whole) {
            hv_sha256(whole, length, hash);
            ip_look_bytes(&line, hash, sizeof hash);
        } else text("NOT READ");
        ip_link_hash_brief(&brief, pa, header, whole ? hash : 0);
        end_brief();
    }
    field("HV:LOOK:ACPI:TABLES=", list->count); text(":XSDT="); text(list->xsdt_stop ? list->xsdt_stop : "OK");
    text(":RSDT="); text(list->rsdt_stop ? list->rsdt_stop : "OK");
    if (list->lost) field(":CUT=", list->lost);
    end();
}
/** What see_table() has printed, and what it left out: an XSDT has room for thousands of names,
 * and all of them may lead to one long table. */
enum { LookDataLines = 2048 /**< of 32 bytes: one table of the greatest length */ };
typedef struct { uint32_t tables, data, lost; } TableLines;
static void see_table(void *ctx, uint64_t pa, const uint8_t *header, const uint8_t *table, uint32_t length)
{
    TableLines *n = ctx;
    if (n->tables == IpLinkTables) { ++n->lost; return; }
    ++n->tables;
    field("HV:LOOK:ACPI:TABLE:AT=", pa); text(":SIG="); ip_look_ascii(&line, header, 4);
    field(":LENGTH=", length); text(":OEMTABLE="); ip_look_ascii(&line, header + 16, 8);
    text(":SUM="); text(!table ? "NOT READ" : stock_smp_sum_ok(table, length) ? "OK" : "BAD"); small(":REVISION=", header[8]); end();
    if (!table || !ip_look_in_full(header)) return;
    for (uint32_t at = 0; at < length; at += 32) {
        if (n->data == LookDataLines) { ++n->lost; return; }
        ++n->data;
        text("HV:LOOK:ACPI:DATA:SIG="); ip_look_ascii(&line, header, 4); field(":AT=", at); text(":");
        ip_look_bytes(&line, table + at, length - at < 32 ? length - at : 32);
        end();
    }
}
static void look_tables(void)
{
    static const EFI_GUID acpi20 = EFI_ACPI_20_TABLE_GUID;
    rsdp = published(&acpi20);
    field("HV:LOOK:ACPI:RSDP=", rsdp); end();
    TableLines printed = {0};
    const char *why = ip_look_acpi(rsdp, acpi_at, &memory_map, see_table, &printed);
    if (why) said("HV:LOOK:ACPI:STOP=", why);
    if (printed.lost) { field("HV:LOOK:ACPI:CUT=", printed.lost); end(); }
}

/* ---- PCI ---- */
enum { LookPorts = 8, LookUnits = 8, LookNamed = 32, LookBoots = 64 /**< of each at most so many are printed */ };
static IpNetList functions;
static struct { uint32_t at; IpLinkIommu block; IpIommuBlock more; IpIommuRegisters registers; } unit[LookUnits];
static uint32_t units;
static void see_function(void *ctx, const IpLookFunction *f)
{
    (void)ctx;
    const uint32_t type = f->reg[3] >> 16 & 0x7f;
    ip_net_note(&functions, f);
    if (!type) {
        IpLinkIommu block[LookUnits];
        const uint32_t blocks = ip_link_iommus(ip_card_read, 0, f->at, block, LookUnits);
        for (uint32_t i = 0; i < blocks; ++i, ++units) {
            if (units >= LookUnits) continue; /* counted all the same */
            unit[units].at = f->at;
            unit[units].block = block[i];
        }
    }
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

/* ---- network controllers ---- */
typedef struct {
    const IpNetFunction *f;
    uint32_t way[IpNetWay], bridges; /**< numbers in `functions`, the nearest first */
    const char *stop;                /**< why the way is not known to its end */
    int alone;                       /**< nothing else is behind any bridge above it, up to the root bus */
    int nearest;                     /**< nothing else is behind the nearest bridge */
    uint32_t shared;                 /**< the first of `way` with something else behind it, as ip_net_shared() */
    uint32_t with[IpNetNames], withs; /**< what that is, numbers in `functions`; more than fit are counted */
    uint32_t named, boots;           /**< SMBIOS entries and boot entries with its place */
} NetPort;
static NetPort net[LookPorts];
static uint32_t nets, nets_1d6a; /* nets counts those without room as well */

static EFI_GUID pci_io_guid = EFI_PCI_IO_PROTOCOL_GUID;
/** The firmware's interface to a function, NULL for none. @param on receives its handle, may be NULL. */
static EFI_PCI_IO_PROTOCOL *io_at(uint32_t at, EFI_HANDLE *on)
{
    EFI_PCI_IO_PROTOCOL *found_io = 0;
    EFI_HANDLE *handles = 0;
    UINTN count = 0;
    if (bs->LocateHandleBuffer(ByProtocol, &pci_io_guid, 0, &count, &handles) != EFI_SUCCESS) return 0;
    for (UINTN i = 0; i < count && !found_io; ++i) {
        EFI_PCI_IO_PROTOCOL *io = 0;
        UINTN segment = 0, bus = 0, device = 0, function = 0;
        if (bs->HandleProtocol(handles[i], &pci_io_guid, (void **)&io) != EFI_SUCCESS || !io ||
            io->GetLocation(io, &segment, &bus, &device, &function) != EFI_SUCCESS) continue;
        if (segment || (bus << 16 | device << 11 | function << 8) != at) continue;
        found_io = io;
        if (on) *on = handles[i];
    }
    bs->FreePool(handles);
    return found_io;
}
/** The ranges with their sizes, as the firmware knows them: the size of a BAR can be had from the
 * device itself only by writing to it. */
static void look_ranges(const char *head, uint32_t at)
{
    static IpNetRange range[IpNetRanges];
    EFI_PCI_IO_PROTOCOL *io = io_at(at, 0);
    if (!io) { text(head); field("RANGE:AT=", at); text(":STOP=NO PCI IO"); end(); return; }
    for (UINT8 bar = 0; bar < 6; ++bar) {
        void *list = 0;
        uint32_t count = 0;
        if (io->GetBarAttributes(io, bar, 0, &list) != EFI_SUCCESS) continue; /* there is no such BAR (p. 734) */
        const char *why = ip_net_ranges(list, range, &count);
        for (uint32_t i = 0; i < count; ++i) {
            text(head); field("RANGE:AT=", at); small(":BAR=", bar);
            text(range[i].kind == 0 ? ":MEMORY=" : range[i].kind == 1 ? ":IO=" : ":BUS="); field("", range[i].base);
            field(":BYTES=", range[i].bytes); end();
        }
        if (why) { text(head); field("RANGE:AT=", at); small(":BAR=", bar); text(":STOP="); text(why); end(); }
        if (list) bs->FreePool(list);
    }
}
/** The PCI Express end of a function; nothing if it has no such capability. */
static void look_express(uint32_t at)
{
    const IpNetExpress e = ip_net_express(ip_card_read, 0, at, ip_pci_capability(ip_card_read, 0, at >> 8, 0x10));
    if (!e.there) { text(":EXPRESS=NONE"); return; }
    small(":TYPE=", e.type); small(":SPEED=", e.speed); small(":WIDTH=", e.width); small(":ACTIVE=", e.active);
}
/** A controller, its link, its ranges and the bridges above it from the nearest on. NET says it of
 * each, LINK again of a port of vendor 1D6A. BESIDE of a WAY line counts what else is behind that
 * bridge. ALONE is about all of them; BRIDGE is the first with something else, WITH names that. */
static void look_port(const char *head, const NetPort *p)
{
    static uint32_t beside[IpNetNames];
    const uint32_t at = p->f->at;
    /* 2Ch, subsystem ID << 16 | subsystem vendor ID, is from memory: the PCI specifications
     * are not at hand. */
    text(head); field("AT=", at); field(":ID=", p->f->id); field(":SUBSYSTEM=", ip_card_read(0, at | 0x2c));
    field(":CLASS=", p->f->class_code >> 8); small(":REVISION=", p->f->class_code & 0xff); look_express(at); end();
    look_ranges(head, at);
    for (uint32_t i = 0; i < p->bridges; ++i) {
        const IpNetFunction *b = &functions.f[p->way[i]];
        text(head); field("WAY:AT=", b->at); field(":FOR=", at); field(":ID=", b->id); field(":BUSES=", b->buses);
        look_express(b->at); small(":FUNCTIONS=", ip_net_siblings(&functions, b->at));
        field(":BESIDE=", ip_net_beside(&functions, p->way[i], at, p->way, p->bridges, beside)); end();
    }
    text(head); text(p->alone ? "ALONE=1" : "ALONE=0"); text(p->nearest ? ":NEAREST=1" : ":NEAREST=0"); field(":AT=", at);
    if (p->stop) { text(":STOP="); text(p->stop); }
    else if (!p->bridges) text(":STOP=NO BRIDGE");
    if (p->withs) field(":BRIDGE=", functions.f[p->way[p->shared]].at);
    for (uint32_t i = 0; i < p->withs && i < IpNetNames; ++i) {
        field(":WITH=", functions.f[p->with[i]].at); field(":ID=", functions.f[p->with[i]].id);
    }
    if (p->withs > IpNetNames) field(":CUT=", p->withs - IpNetNames);
    end();
}
static void look_windows(const NetPort *p)
{
    for (uint32_t i = 0; i < p->bridges; ++i) {
        const IpNetFunction *b = &functions.f[p->way[i]];
        field("HV:LOOK:NET:WINDOW:AT=", b->at); field(":IO=", ip_card_read(0, b->at | 0x1c));
        field(":MEMORY=", ip_card_read(0, b->at | 0x20)); field(":PREFETCH=", ip_card_read(0, b->at | 0x24));
        field(":PREFETCHBASE=", ip_card_read(0, b->at | 0x28)); field(":PREFETCHLIMIT=", ip_card_read(0, b->at | 0x2c));
        field(":IOUPPER=", ip_card_read(0, b->at | 0x30)); end();
    }
}
static void look_net(void)
{
    const char *why = cf8_stop();
    if (why) { said("HV:LOOK:NET:STOP=", why); return; } /* no function was read: that is not "none" */
    for (uint32_t i = 0; i < functions.count; ++i) {
        const IpNetFunction *f = &functions.f[i];
        if (!ip_net_is(f)) continue;
        nets_1d6a += (f->id & 0xffff) == 0x1d6a;
        if (nets++ >= LookPorts) continue;
        NetPort *p = &net[nets - 1];
        p->f = f;
        p->stop = ip_net_way(&functions, f->at, p->way, &p->bridges);
        p->shared = ip_net_shared(&functions, f->at, p->way, p->bridges, p->with, &p->withs);
        /* A way that is not known to its end, or has no bridge, says nothing about being alone. */
        p->alone = !p->stop && p->bridges && p->shared == p->bridges;
        p->nearest = !p->stop && p->bridges && p->shared;
        look_port("HV:LOOK:NET:", p);
        look_windows(p);
    }
    field("HV:LOOK:NET:COUNT=", nets); field(":LOST=", functions.lost);
    if (nets > LookPorts) field(":CUT=", nets - LookPorts);
    end();
}
/** The controller that a place names: a function of its device, or the bridge right above it. */
static NetPort *net_named(uint32_t place)
{
    if (place == IpSmbiosNoPlace) return 0;
    for (uint32_t i = 0; i < nets && i < LookPorts; ++i)
        if (!((net[i].f->at ^ place) >> 11) || (net[i].bridges && functions.f[net[i].way[0]].at == place)) return &net[i];
    return 0;
}

/* ---- IOMMU ---- */
static uint64_t table_entry(void *ctx, uint64_t table_pa, unsigned index);
/** The firmware's own page tables, to ask how an address is mapped. */
static StockMemoryView view_of(const IpMapCpu *m)
{
    const StockMemoryView view = {table_entry, 0, &m->mtrr, m->pat, __readcr3(), __readcr4(),
                                  stock_smp_host_table_limit(m->mtrr.phys_bits, UINT64_C(1) << 47)};
    return view;
}
/** May the page of this address, which belongs to a device, be read? Only where the firmware has mapped
 * it to itself and the MTRRs have it uncached.
 * @return NULL; "MTRR NOT KNOWN"; "NOT MAPPED"; "NOT UNCACHED". */
static const char *device_closed(uint64_t at)
{
    static IpMapCpu memory;
    uint32_t r1[4], r8[4], msr;
    uint64_t value;
    op_cpuid(0, 0x80000001u, 0, r1);
    op_cpuid(0, 0x80000008u, 0, r8);
    ip_map_cpu_init(&memory, r1[3], r8[0], 0, msr_known(0x277, &value) ? value : 0);
    for (unsigned i = 0; (msr = ip_map_cpu_msr(&memory, i)) != 0; ++i) {
        if (!msr_known(msr, &value)) return "MTRR NOT KNOWN";
        ip_map_cpu_set(&memory, msr, value);
    }
    const StockMemoryView view = view_of(&memory);
    if (!at || stock_memory_pat_index(&view, at) < 0) return "NOT MAPPED";
    return stock_mtrr_type(&memory.mtrr, at) & 7 ? "NOT UNCACHED" : 0;
}
static const char *ivrs_stop;
static const uint8_t *ivrs;           /* where ivrs_stop is NULL: the table, */
static uint32_t ivrs_bytes;           /* and its length */
static uint32_t units_on, units_read; /* those that are switched on; those that were read */
/** IpIommuRead of one unit: one aligned read of 64 bits (48882 Rev. 3.11 p. 214), and only where the
 * block says that the registers answer at the base (p. 207). Each page is asked for by itself: the status
 * register lies two behind the others. @param ctx the IpLinkIommu. */
static const char *unit_read(void *ctx, uint32_t offset, uint64_t *value)
{
    const IpLinkIommu *u = ctx;
    if (!u->enabled) return "NOT ENABLED";
    if (!u->base) return "NOT MAPPED";
    const uint64_t at = u->base + offset;
    const char *why = device_closed(at);
    if (why) return why;
    *value = *(const volatile uint64_t *)at;
    return 0;
}
/** How many tables of AML there are, and how many hold the address of the range. */
static void look_naming(uint64_t base)
{
    uint32_t tables = 0, naming = 0;
    for (uint32_t i = 0; i < acpi_list.count; ++i) {
        const uint8_t *t = acpi_at(&memory_map, acpi_list.t[i].pa, 36);
        if (!t || (t[0] != 'D' && t[0] != 'S') || t[1] != 'S' || t[2] != 'D' || t[3] != 'T') continue;
        const uint32_t length = stock_smp_le32(t + 4);
        if (length < 36 || length > IpLinkHashMost || !(t = acpi_at(&memory_map, acpi_list.t[i].pa, length))) continue;
        ++tables;
        naming += ip_iommu_named(t, length, base) != 0;
    }
    small(":AML=", tables); small(":NAMING=", naming);
}
/** The first unit in full. A machine with more of them is refused by that already. */
static void look_unit(void)
{
    const IpIommuBlock *b = &unit[0].more;
    const IpIommuRegisters *r = &unit[0].registers;
    const uint64_t base = unit[0].block.base;
    field("HV:LOOK:IOMMU:BLOCK:HEAD=", b->head); field(":RANGE=", b->range); field(":MISC=", b->misc);
    small(":EFRSUP=", b->head >> 27 & 1); small(":IOTLB=", b->head >> 24 & 1); small(":PABITS=", b->misc >> 8 & 0x7f);
    small(":VABITS=", b->misc >> 15 & 0x7f); end();
    if (r->stop) said("HV:LOOK:IOMMU:REGISTERS=", r->stop);
    else {
        field("HV:LOOK:IOMMU:REGISTERS:TABLE=", r->table); field(":EXCLUSION=", r->exclusion); field(":LIMIT=", r->limit);
        if (r->status_stop) { text(":STATUS="); text(r->status_stop); }
        else field(":STATUS=", r->status);
        end();
        if (b->head >> 27 & 1) {
            field("HV:LOOK:IOMMU:FEATURES=", r->features); field(":AND=", r->features2);
            small(":LEVELS=", ip_iommu_levels(r->features)); small(":HASUP=", r->features >> 49 & 1);
            small(":HDSUP=", r->features >> 52 & 1); small(":IASUP=", r->features >> 6 & 1);
            small(":PCSUP=", r->features >> 9 & 1); small(":HTIGNORE=", r->features2 >> 11 & 1); end();
        }
    }
    if (!base) { said("HV:LOOK:IOMMU:RANGE=", "NO BASE"); return; }
    const uint32_t type = ip_iommu_map_type(memory_map.at, memory_map.bytes, memory_map.stride, base);
    field("HV:LOOK:IOMMU:RANGE:PA=", base);
    if (!r->stop) field(":BYTES=", ip_iommu_bytes(r->features));
    if (type == ~0u) text(":MAP=NOT LISTED");
    else field(":MAP=", type);
    look_naming(base);
    end();
}
enum { LookIvrs = 4, LookIvrsMemory = 8 /**< lines: of units and of aliases, of memory ranges */ };
static struct { uint32_t units, memory, aliases; } ivrs_holds;
static void see_ivrs(void *ctx, const IpIvrsItem *i)
{
    (void)ctx;
    if (i->kind == IpIvrsUnit) {
        if (ivrs_holds.units++ >= LookIvrs) return;
        small("HV:LOOK:IOMMU:IVRS:UNIT:TYPE=", i->type); field(":AT=", (uint64_t)i->first << 8); field(":BASE=", i->base);
        small(":FLAGS=", i->flags); field(":SEGMENT=", i->segment); field(":ATTRIBUTES=", i->attributes);
        field(":FEATURES=", i->features); field(":AND=", i->features2); end();
    } else if (i->kind == IpIvrsMemory) {
        if (ivrs_holds.memory++ >= LookIvrsMemory) return;
        small("HV:LOOK:IOMMU:IVRS:MEMORY:TYPE=", i->type); field(":PA=", i->base); field(":BYTES=", i->bytes);
        small(":FLAGS=", i->flags); field(":FIRST=", (uint64_t)i->first << 8); field(":LAST=", (uint64_t)i->last << 8); end();
    } else if (i->kind == IpIvrsAlias) {
        if (ivrs_holds.aliases++ >= LookIvrs) return;
        small("HV:LOOK:IOMMU:IVRS:ALIAS:TYPE=", i->type); field(":FIRST=", (uint64_t)i->first << 8);
        field(":LAST=", (uint64_t)i->last << 8); field(":SOURCE=", (uint64_t)i->source << 8); end();
    }
}
/** Places are printed like those of PCI: bus << 16 | device << 11 | function << 8. */
static void look_ivrs(void)
{
    static AmdViIvrs parsed;
    uint32_t where = 0;
    if (ivrs_stop) return;
    const char *why = ip_ivrs_walk(ivrs, ivrs_bytes, see_ivrs, 0, &where);
    const uint32_t info = ivrs_bytes < 40 ? 0 : stock_smp_le32(ivrs + 36); /* IVinfo (48882 Rev. 3.11 p. 292) */
    const AmdViIvrsStatus status = amd_vi_ivrs_parse(ivrs, ivrs_bytes, &parsed);
    small("HV:LOOK:IOMMU:TABLE:REVISION=", ivrs[8]); field(":IVINFO=", info); small(":PREBOOT=", info >> 1 & 1);
    small(":UNITS=", ivrs_holds.units); small(":MEMORY=", ivrs_holds.memory); small(":ALIASES=", ivrs_holds.aliases);
    text(":WALK="); text(why ? why : "OK");
    if (why) field(":OFFSET=", where);
    text(":PARSER="); text(amd_vi_ivrs_status_name(status));
    if (status != AMD_VI_IVRS_OK) field(":OFFSET=", parsed.error_offset);
    end();
}
static void look_iommu(void)
{
    uint32_t of_class = 0;
    for (uint32_t i = 0; i < functions.count; ++i) of_class += functions.f[i].class_code >> 16 == 0x0806; /* p. 205 */
    ivrs_stop = ip_acpi_find(rsdp, acpi_at, &memory_map, "IVRS", &ivrs, &ivrs_bytes);
    text("HV:LOOK:IOMMU:IVRS="); text(ivrs_stop ? ivrs_stop : "OK"); field(":LENGTH=", ivrs_bytes);
    if (cf8_stop()) text(":UNITS=NOT READ");
    else { field(":UNITS=", units); small(":FUNCTIONS=", of_class); }
    end();
    for (uint32_t i = 0, said_of = 0; i < functions.count && said_of < LookUnits; ++i) {
        const IpNetFunction *f = &functions.f[i];
        if (f->class_code >> 16 != 0x0806) continue;
        ++said_of;
        field("HV:LOOK:IOMMU:FUNCTION:AT=", f->at); field(":ID=", f->id); end();
    }
    for (uint32_t i = 0; i < units && i < LookUnits; ++i) {
        IpIommuRegisters *r = &unit[i].registers;
        unit[i].more = ip_iommu_block(ip_card_read, 0, unit[i].at, unit[i].block.capability);
        ip_iommu_registers(unit_read, &unit[i].block, unit[i].more.head, r);
        units_on += !r->stop && (r->control & 1);
        units_read += !r->stop;
        field("HV:LOOK:IOMMU:UNIT:AT=", unit[i].at); small(":CAPABILITY=", unit[i].block.capability);
        small(":ENABLE=", unit[i].block.enabled); field(":BASE=", unit[i].block.base);
        text(":ON="); text(r->stop ? r->stop : r->control & 1 ? "1" : "0");
        if (!r->stop) field(":CONTROL=", r->control);
        end();
    }
    if (units > LookUnits) { field("HV:LOOK:IOMMU:CUT=", units - LookUnits); end(); }
    if (units) look_unit();
    look_ivrs();
}
static uint64_t own_at, own_bytes; /* the memory that the loader would ask for, from look_would(); 0: none */
/** Could the hypervisor take the unit as it is? First with the whole piece of memory that the loader would ask for,
 * then what the loader asks besides (ip_iommu_ask.h), and whether the unit could be hidden. Its ranges are not known
 * here: that IVRS names no memory in them is answered by the first question. @param p its own port, NULL for none. */
static void would_iommu(const NetPort *p, const StockMemoryView *view)
{
    static IpIommuDemand demand; /* no ranges; what is written there nobody reads */
    static IpPciHide hide;       /* the unit alone: what else is hidden changes no answer but PCI MCFG BUS */
    IvrsMemory tables = {&memory_map, *view};
    IpAcpiLists lists;
    IpIommuAsked q;
    const char *unread = cf8_stop();
    if (unread) { said("HV:LOOK:WOULD:IOMMU=", unread); return; }
    q.units = units;
    q.id = unit[0].at >> 8;
    q.block = unit[0].block;
    q.head = unit[0].more.head;
    q.registers = &unit[0].registers;
    q.port = p ? p->f->at >> 8 : IP_IOMMU_NO_PORT;
    q.ivrs = ivrs_stop;
    q.table = ivrs;
    q.len = ivrs_bytes;
    q.own = own_at;
    q.own_bytes = own_bytes;
    IpIommuAnswer a = ip_iommu_would(&q);
    if (!a.why) a = ip_iommu_ask(&q, &unit[0].more, &demand);
    if (!a.why) a.why = ask_unit(view, rsdp, &memory_map, unit[0].at >> 8, &hide);
    if (!a.why) a.why = ivrs_ask(&tables, rsdp, &lists);
    text("HV:LOOK:WOULD:IOMMU="); text(a.why ? a.why : "OK");
    if (p) field(":PORT=", p->f->at);
    if (a.name) { text(":"); text(a.name); field("=", a.value); }
    end();
}

/* ---- sleep ---- */
static IpLinkSleep asleep;
static const char *sleep_stop;
/** The waking vectors of one FACS, 32 bits at 12 and 64 bits at 24 (ACPI 6.6 pp. 198, 199). */
static void look_wake(uint64_t at)
{
    const uint8_t *facs = at ? acpi_at(&memory_map, at, 64) : 0;
    if (!facs || !ip_link_facs(facs)) return;
    field("HV:LOOK:SLEEP:WAKE:AT=", at); field(":WAKE32=", stock_smp_le32(facs + 12));
    field(":WAKE64=", stock_smp_le64(facs + 24)); end();
}
static void look_block(const char *name, const IpLinkBlock *b)
{
    text(name);
    if (b->space == 0xff) text("NONE");
    else small("", b->space);
    field(":AT=", b->address);
}
static void look_sleep(void)
{
    const uint8_t *table = 0;
    uint32_t len = 0;
    sleep_stop = ip_acpi_find(rsdp, acpi_at, &memory_map, "FACP", &table, &len);
    if (!sleep_stop) sleep_stop = ip_link_sleep(table, len, acpi_at, &memory_map, &asleep);
    if (sleep_stop) { said("HV:LOOK:SLEEP:STOP=", sleep_stop); return; }
    look_block("HV:LOOK:SLEEP:PM1A:SPACE=", &asleep.control[0]); look_block(":PM1B:SPACE=", &asleep.control[1]);
    small(":BYTES=", asleep.bytes); end();
    field("HV:LOOK:SLEEP:FLAGS=", asleep.flags); small(":REDUCED=", asleep.reduced); small(":S0IDLE=", asleep.idle); end();
    field("HV:LOOK:SLEEP:FACS=", asleep.facs);
    if (asleep.facs_stop) { text(":STOP="); text(asleep.facs_stop); }
    else small(":S4BIOS=", asleep.s4bios);
    end();
    look_wake(asleep.facs);
    if (stock_smp_le32(table + 36) != asleep.facs) look_wake(stock_smp_le32(table + 36)); /* a second one */
    said("HV:LOOK:SLEEP:S3=", "NOT KNOWN: ONLY AML SAYS IT, AND THAT IS NOT INTERPRETED");
}

/* ---- SMBIOS ---- */
static uint32_t named;
static void see_named(void *ctx, const IpSmbiosEntry *e)
{
    (void)ctx;
    const uint8_t what = e->what & 0x7f;
    NetPort *p = net_named(e->place);
    if (!p && (e->type == 9 || (e->type == 41 && what != 5 && what != 11))) return; /* another device */
    if (p) ++p->named;
    if (named++ >= LookNamed) return;
    field("HV:LOOK:SMBIOS:TYPE=", e->type); small(":WHAT=", e->what); small(":INSTANCE=", e->instance);
    if (e->place == IpSmbiosNoPlace) text(":AT=NONE");
    else field(":AT=", e->place);
    text(":PORT="); text(p ? "1" : "0"); text(":LABEL="); text(e->label); end();
}
/** Only entries that name a network device or the place of a controller. */
static void look_names(void)
{
    static const EFI_GUID three = SMBIOS3_TABLE_GUID, two = SMBIOS_TABLE_GUID;
    IpSmbiosTable t = {0, 0, 0, 0};
    uint32_t count = 0;
    const char *why = ip_smbios_entry(published(&three), 1, acpi_at, &memory_map, &t);
    if (why) why = ip_smbios_entry(published(&two), 0, acpi_at, &memory_map, &t);
    if (why) { said("HV:LOOK:SMBIOS:STOP=", why); return; }
    const uint32_t bytes = t.bytes < IpSmbiosMost ? t.bytes : IpSmbiosMost;
    const uint8_t *table = acpi_at(&memory_map, t.at, bytes);
    why = table ? ip_smbios_walk(table, bytes, see_named, 0, &count) : "TABLE NOT READ";
    small("HV:LOOK:SMBIOS:VERSION=", t.major); small(".", t.minor); field(":BYTES=", t.bytes);
    field(":STRUCTURES=", count); field(":NAMED=", named); text(":END="); text(why ? why : "OK");
    if (named > LookNamed) field(":CUT=", named - LookNamed);
    end();
}
static void look_other(void)
{
    look_iommu();
    look_sleep();
    look_names();
}

/* ---- the boot list ---- */
static EFI_GUID global_variable = EFI_GLOBAL_VARIABLE;
static uint8_t boot_order[256];
static UINTN boot_order_bytes;
static int boot_order_known; /* 0: it is there, and was not read */
/** Of each kind in ip_boot_kind: how many there are, and how many name a file or could not be read. */
static struct { uint32_t seen, files; } options[IpBootKinds];
static int options_cut; /* 1: the firmware's list of variables was not read to its end */
static uint32_t network_boots;
static uint16_t network_boot[LookPorts];

/** One load option. FILE=1: it names a file on a volume, which would start without anybody having
 * looked at it (ip_shut_names_file()). Nothing but Boot#### is in BootOrder. */
static void see_option(uint32_t kind, uint16_t number, CHAR16 *name, EFI_GUID *guid)
{
    static uint8_t value[4096];
    static IpBootOption o;
    const uint8_t digits[2] = {(uint8_t)(number >> 8), (uint8_t)number};
    UINTN size = sizeof value;
    if (options[kind].seen++ >= LookBoots) { ++options[kind].files; return; }
    const EFI_STATUS status = system_table->RuntimeServices->GetVariable(name, guid, 0, &size, value);
    text("HV:LOOK:BOOT:");
    if (kind) { text("OPTION="); text(ip_boot_kind[kind]); text(":"); }
    text("N="); ip_look_bytes(&line, digits, 2);
    if (!kind) { text(":LISTED="); text(ip_boot_listed(boot_order, boot_order_bytes, boot_order_known, number)); }
    if (status != EFI_SUCCESS) { ++options[kind].files; field(":STATUS=", status); end(); return; }
    const char *why = ip_boot_option(value, (uint32_t)size, &o);
    const int file = why || ip_shut_names_file(&o);
    options[kind].files += (uint32_t)file;
    text(o.attributes & 1 ? ":ACTIVE=1" : ":ACTIVE=0"); text(why ? ":FILE=?" : file ? ":FILE=1" : ":FILE=0");
    small(":CATEGORY=", o.attributes >> 8 & 0x1f);
    text(":KIND="); text(o.kind); text(":NODES="); ip_boot_nodes(&line, &o);
    if (kind) { if (why) { text(":STOP="); text(why); } end(); return; }
    if (o.kind[0] == 'N') {
        if (network_boots < LookPorts) network_boot[network_boots] = number;
        ++network_boots;
    }
    for (uint32_t i = 0; i < nets && i < LookPorts; ++i) {
        uint8_t step[IpNetWay + 1];
        uint32_t steps = 0;
        if (net[i].stop) continue;
        for (uint32_t w = net[i].bridges; w-- > 0;) step[steps++] = (uint8_t)(functions.f[net[i].way[w]].at >> 8);
        step[steps++] = (uint8_t)(net[i].f->at >> 8);
        if (!ip_boot_leads_to(&o, step, steps)) continue;
        ++net[i].boots;
        field(":PORT=", net[i].f->at);
    }
    if (why) { text(":STOP="); text(why); }
    end();
}
static void see_boot(uint16_t number)
{
    static CHAR16 name[] = L"Boot0000";
    for (unsigned i = 0; i < 4; ++i) name[4 + i] = (CHAR16)"0123456789ABCDEF"[number >> (12 - 4 * i) & 15];
    see_option(0, number, name, &global_variable);
}
/** The entries of BootOrder in its order, then those that exist and are not in it, and the load options
 * of the other kinds. */
static void look_boots(void)
{
    static CHAR16 order[] = L"BootOrder", name[512];
    EFI_GUID guid = {0, 0, 0, {0}};
    boot_order_bytes = sizeof boot_order;
    EFI_STATUS status = system_table->RuntimeServices->GetVariable(order, &global_variable, 0, &boot_order_bytes, boot_order);
    if (status != EFI_SUCCESS) boot_order_bytes = 0;
    boot_order_known = status == EFI_SUCCESS || status == EFI_NOT_FOUND;
    field("HV:LOOK:BOOT:ORDER:STATUS=", status); field(":ENTRIES=", boot_order_bytes / 2); end();
    for (UINTN i = 0; i + 1 < boot_order_bytes; i += 2) see_boot((uint16_t)(boot_order[i] | boot_order[i + 1] << 8));
    status = EFI_SUCCESS;
    unsigned variables = 0;
    for (; variables < 4096; ++variables) { /* a list that goes round ends as well */
        UINTN size = sizeof name;
        status = system_table->RuntimeServices->GetNextVariableName(&size, name, &guid);
        if (status != EFI_SUCCESS) break;
        const uint8_t *a = (const uint8_t *)&guid, *b = (const uint8_t *)&global_variable;
        unsigned same = 0;
        while (same < sizeof guid && a[same] == b[same]) ++same;
        uint32_t kind = 0;
        const int number = ip_boot_name(name, &kind);
        if (number < 0 || (same != sizeof guid && kind != IpBootOsRecovery)) continue;
        if (kind || ip_boot_listed(boot_order, boot_order_bytes, boot_order_known, (uint32_t)number)[0] != '1')
            see_option(kind, (uint16_t)number, name, &guid);
    }
    options_cut = status != EFI_NOT_FOUND;
    field("HV:LOOK:BOOT:SEEN=", options[0].seen); field(":NETWORK=", network_boots); field(":VARIABLES=", variables);
    text(":END="); text(status == EFI_NOT_FOUND ? "OK" : "LIST CUT"); /* EFI_NOT_FOUND: there is no next one */
    if (options[0].seen > LookBoots) field(":CUT=", options[0].seen - LookBoots);
    end();
}

/* ---- the processors ---- */
enum { IpLookCpus = 512 };
typedef struct {
    uint64_t value[IpLookValues];
    uint64_t cfg_base; /**< C001_0058h; not in ip_look.h's list, which the loader compiles too */
    uint32_t apic;
    volatile uint8_t done;
} Processor;
static Processor others[IpLookCpus], first;
static volatile long arrived;
static uint32_t mtrr_list[IpLookMsrMost];
static unsigned mtrr_count;
static uint32_t have; /* bit i: the first processor read the MSR of value i */
static int have_cfg_base; /* the same for C001_0058h */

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
    p->cfg_base = have_cfg_base ? __readmsr(0xc0010058u) : 0;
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
    have_cfg_base = msr_known(0xc0010058u, &ignored);
    processor_read(&first);
    field("HV:LOOK:CPU:FIRST:APIC=", first.apic); field(":HAVE=", have); field(":MTRRS=", mtrr_count);
    for (unsigned i = 0; i < IpLookValues; ++i) {
        text(":"); text(ip_look_value_name[i]); field("=", first.value[i]);
    }
    if (have_cfg_base) field(":CFGBASE=", first.cfg_base);
    else text(":CFGBASE=NOT READ");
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
        if (p->cfg_base != first.cfg_base) {
            field("HV:LOOK:CPU:DIFFERS:APIC=", p->apic); text(":WHAT=CFGBASE"); field(":VALUE=", p->cfg_base);
            field(":FIRST=", first.cfg_base); end();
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

/** What ip_state_fill() would say to these registers (ask_state()). */
static void would_state(void)
{
    static IpLive live;
    const char *why = ask_state(&live);
    if (!go) go = why;
    text("HV:LOOK:WOULD:STATE="); text(why ? why : "OK"); field(":EFER=", live.efer);
    field(":ES=", live.es); field(":CS=", live.cs); field(":SS=", live.ss); field(":DS=", live.ds);
    field(":GDT=", live.gdt_base); field(":LIMIT=", live.gdt_limit); end();
}

/* What the loader has when it asks about the port, from look_would() for ask_link(). */
static IpAdmit admit;
static IpMsrGuest guest;
static IpMapCpu memory;
static uint32_t madt_cpus;
static const char *link_processors; /* what ask_processors() says where a device is hidden */

static void look_would(void)
{
    static IpMsrCpu cpu;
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
    madt_cpus = census.count;
    if (why) said("HV:LOOK:WOULD:ALIKE=", "NOT ASKED");
    else {
        /* With `link` the loader always hides something, so it asks for the I/O traps too. Without a
         * card the plain loader does not, and is asked for again where only they refuse. */
        why = link_processors = ask_processors(bs, &memory, ids, census.count, 1);
        if (why && ip_look_same(why, "CF8 TRAPS") && !(choice.on_card && !port_stop))
            why = ask_processors(bs, &memory, ids, census.count, 0);
        would("HV:LOOK:WOULD:ALIKE=", why);
    }

    why = volumes_ask(bs, own_volume, 1, 1, &volumes);
    text("HV:LOOK:WOULD:VOLUMES="); text(why ? why : "OK"); field(":SEEN=", volumes.count);
    field(":WITH=", volumes.with); end();
    if (!go) go = why;
    const char *before_stop = look_at(&look_before, 1);
    if (!go) go = before_stop;
    would("HV:LOOK:WOULD:CLOCK=", clock_stop);

    uint64_t bytes = ip_look_block(census.count ? census.count : 1);
    why = ip_map_cpu_refused(&memory);
    if (!why) why = ip_map_pages(&memory, bytes + 0x1000, 2, IpMapLaterPlaces, &nested);
    bytes += (uint64_t)nested << 12;
    text("HV:LOOK:WOULD:MAP="); text(why ? why : "OK"); field(":NESTED=", nested); field(":BYTES=", bytes); end();
    if (!go) go = why;

    const StockMemoryView view = view_of(&memory);
    why = ask_hide(choice.on_card && !port_stop ? &card : 0, admit.svm_edx, memory.pat, guest.hwcr, &view, rsdp,
                   &memory_map, &hide, &way);
    text("HV:LOOK:WOULD:HIDE="); text(why ? why : "OK"); field(":DEVICES=", hide.devices); field(":AT=", hide.device[0]);
    field(":BRIDGE=", hide.device[1]); field(":MEMORY=", hide.memory); field(":WAY=", way.bridges);
    field(":BESIDE=", way.others); end();
    if (!go) go = why;
    would_state();
    bs->Stall(250000); /* the loader measures its clock between the two looks */
    would("HV:LOOK:WOULD:STEADY=", before_stop ? before_stop : look_steady());

    /* The loader asks for the block, what is shown in its place and one page more in one piece. */
    const uint64_t block = free_below(UINT64_C(1) << 32, (2 * bytes + 0x1000) >> 12), low = free_below(0x100000, 1);
    own_at = block;
    own_bytes = block ? 2 * bytes + 0x1000 : 0;
    const StockMemorySpan span[] = {{"BLOCK", block, (UINT32)(bytes >> 12), 1}, {"LOW PAGE", low, 1, 0}};
    why = !block ? "NO MEMORY BELOW 4 GIB" : !low ? "NO PAGE BELOW 1 MIB" :
          !stock_memory_wb(&view, span, 2, &bad) ? "CONTROL MEMORY TYPE" : 0;
    text("HV:LOOK:WOULD:MEMTYPE="); text(why ? why : "OK");
    field(":BLOCK=", block); field(":LOW=", low);
    if (block && low && why) { field(":PA=", bad.pa); field(":MTRR=", bad.mtrr); field(":PAT=", bad.pat); }
    end();
    if (!go) go = why;
}

static void look_cpuid(void) { ip_look_cpuid(op_cpuid, see_leaf, 0); }

/* ---- the loader's checks with the word `link` ---- */
/** Ask them of one port, in the loader's order (preflight() of ip_loader.c). `judged` then says what a
 * refusal is about. What the loader refuses without the word `link` too is in GO and is no answer here,
 * so that it does not hide one about the port.
 * @param visible 1: as with the word `shared`, the bridge above the port stays visible.
 * @return NULL, a name of ip_shut_ask.h, ip_map.h or ask_hide(), or "NOT ASKED": the other processors
 *         may read only what ask_processors() has read on this one, and it did not get so far. */
static const char *ask_link(uint32_t at, int visible)
{
    static IpPciHide hide;
    static IpPciWay way;
    static IpShutSleep sleep;
    const uint8_t *table = 0;
    uint32_t len = 0, nested = 0;
    uint64_t base = 0;
    link_port.at = at;
    link_port.visible = visible;
    SHUT_AT(at);
    if (!ask_have) return "NOT ASKED";
    if (link_processors && ip_look_same(link_processors, "CF8 TRAPS")) return link_processors;
    SHUT_FRESH(hide);
    SHUT_FRESH(way);
    SHUT_FRESH(sleep);
    const IpLogPci *on = choice.on_card && !port_stop ? &card : 0;
    const StockMemoryView view = view_of(&memory);
    const char *why = ip_acpi_find(rsdp, acpi_at, &memory_map, "FACP", &table, &len);
    if (!why) why = ip_map_cpu_refused(&memory);
    if (!why) why = shut_choose(bs, guest.hwcr, UINT64_C(1) << ip_map_reach_bits(&memory), on != 0, &hide);
    if (why) return why;
    SHUT_AT(at);
    why = ip_map_pages(&memory, ip_look_block(madt_cpus ? madt_cpus : 1) + 0x1000, 2,
                       IpMapLaterPlaces + shut_cuts(&hide.shut), &nested);
    if (!why) why = ask_hide(on, admit.svm_edx, memory.pat, guest.hwcr, &view, rsdp, &memory_map, &hide, &way);
    return why ? why : shut_ask(bs, &view, rsdp, &memory_map, table, len, madt_cpus, &hide, &base, &sleep);
}
/** The answer, and behind a refusal the function and the value it was found at. */
static void link_said(const char *head, uint32_t at, int stand_in, const char *why)
{
    text(head); text(why ? why : "OK"); field(":PORT=", at);
    if (stand_in) text(":STAND IN");
    if (why) {
        field(":AT=", judged.at);
        if (judged.name) { text(":"); text(judged.name); field("=", judged.value); }
    }
    end();
}
/** Registers of one function that a later step has to change. */
static void look_state(const IpNetFunction *f)
{
    const uint32_t pm = ip_pci_capability(ip_card_read, 0, f->at >> 8, 0x01);
    const uint32_t express = ip_pci_capability(ip_card_read, 0, f->at >> 8, 0x10);
    const IpLookState s = ip_look_state(ip_card_read, 0, f->at, f->header == 1, pm, express);
    field("HV:LOOK:PCI:ROM:AT=", f->at); field(":ROM=", s.rom); field(":COMMAND=", s.command);
    if (s.power == IpLookNoPower) text(":POWER=NONE");
    else small(":POWER=", s.power);
    field(":CONTROL=", s.control);
    if (f->header == 1) { field(":SLOT=", s.slot); field(":ROOT=", s.root); }
    end();
}
/** Who has opened the port's PCI I/O protocol (UEFI 2.11 pp. 261, 266, 267). COUNT is every entry, those
 * by HandleProtocol() too, and this program makes such calls. DRIVER counts those with BY_DRIVER: one is
 * a driver of the firmware that a later step has to disconnect. ROMBYTES is the size of the ROM image
 * that the firmware has, from the device or from elsewhere (p. 710). */
static void look_open(uint32_t at)
{
    EFI_HANDLE on = 0;
    EFI_OPEN_PROTOCOL_INFORMATION_ENTRY *entry = 0;
    UINTN count = 0;
    uint32_t drivers = 0, children = 0;
    const EFI_PCI_IO_PROTOCOL *io = io_at(at, &on);
    field("HV:LOOK:LINK:OPEN:AT=", at);
    if (!io) { text(":STOP=NO PCI IO"); end(); return; }
    const EFI_STATUS status = bs->OpenProtocolInformation(on, &pci_io_guid, &entry, &count);
    if (status != EFI_SUCCESS) field(":STATUS=", status);
    else {
        for (UINTN i = 0; i < count; ++i) {
            drivers += entry[i].Attributes & EFI_OPEN_PROTOCOL_BY_DRIVER ? 1 : 0;
            children += entry[i].Attributes & EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER ? 1 : 0;
        }
        small(":COUNT=", (uint32_t)count); small(":DRIVER=", drivers); small(":CHILDREN=", children);
        if (entry) bs->FreePool(entry);
    }
    field(":ROMBYTES=", io->RomSize); end();
}
/** Does the firmware's table of error sources name the port or a bridge above it? */
static void look_hest(const NetPort *p)
{
    const uint8_t *table = 0;
    uint32_t len = 0, place[IpNetWay + 1], places = 0;
    IpLookHest h = {0, 0, 0, 0};
    place[places++] = p->f->at;
    for (uint32_t i = 0; i < p->bridges; ++i) place[places++] = functions.f[p->way[i]].at;
    const char *why = ip_acpi_find(rsdp, acpi_at, &memory_map, "HEST", &table, &len);
    if (!why) why = ip_look_hest(table, len, place, places, &h);
    text("HV:LOOK:LINK:HEST="); text(why ? why : "OK"); small(":ENTRIES=", h.entries); small(":NAMED=", h.named);
    small(":GLOBAL=", h.global); small(":FIRMWAREFIRST=", h.first); end();
}
/** IpPciRead of one function's page. @param ctx its address. */
static uint32_t page_read(void *ctx, uint32_t offset) { return ip_mmcfg_read(*(const uint64_t *)ctx + offset); }
/** ACS and ATS of one function, capability and control of each (ip_look_iommu.h). They lie behind the
 * first 256 bytes, which only the range of MCFG reaches, and only a PCI Express function has them. The
 * range is used where its page may be read and shows the same first register as the ports do. */
static void look_extended(uint32_t at)
{
    static IpPciHide one; /* for ip_pci_mcfg(), which then asks whether the range has this bus */
    static IpIommuExtended x;
    const uint8_t *table = 0;
    uint32_t len = 0;
    uint64_t page_at = 0;
    const char *why = ip_pci_capability(ip_card_read, 0, at >> 8, 0x10) ? 0 : "NO EXPRESS";
    SHUT_FRESH(one);
    one.devices = 1;
    one.device[0] = (uint16_t)(at >> 8 & 0xfff8);
    if (!why) why = ip_acpi_find(rsdp, acpi_at, &memory_map, "MCFG", &table, &len);
    if (!why) why = ip_pci_mcfg(table, len, &one);
    if (!why) {
        page_at = ip_pci_page(&one, at >> 8);
        why = device_closed(page_at);
    }
    if (!why && ip_mmcfg_read(page_at) != ip_card_read(0, at)) why = "PCI MCFG DIFFERS";
    field("HV:LOOK:PCI:ACS:AT=", at);
    if (why) { text(":STOP="); text(why); end(); return; }
    ip_iommu_extended(page_read, &page_at, &x);
    small(":ENTRIES=", x.count);
    if (!x.acs_at) text(":ACS=NONE");
    else { field(":ACS=", x.acs & 0xffff); field(":CONTROL=", x.acs >> 16); }
    if (!x.ats_at) text(":ATS=NONE");
    else { field(":ATS=", x.ats & 0xffff); field(":CONTROL=", x.ats >> 16); }
    if (x.cut) text(":LIST CUT");
    end();
}
/** Everything about one port that ends in the loader's answer. */
static void look_admit(const NetPort *p, int stand_in)
{
    const uint32_t at = p->f->at;
    look_state(p->f);
    for (uint32_t i = 0; i < p->bridges; ++i) look_state(&functions.f[p->way[i]]);
    look_extended(at);
    for (uint32_t i = 0; i < p->bridges; ++i) look_extended(functions.f[p->way[i]].at);
    look_open(at);
    look_hest(p);
    const char *why = ask_link(at, 0);
    link_said("HV:LOOK:WOULD:LINK=", at, stand_in, why);
    if (why && ip_look_same(why, "LINK NOT ALONE")) {
        why = ask_link(at, 1);
        link_said("HV:LOOK:WOULD:LINK:SHARED=", at, stand_in, why);
    }
    said("HV:LOOK:WOULD:LINK:NOT ASKED=", "GAP,TABLES,WINDOWS,TWO DEVICES,IN USE,NET,IOMMU");
}

/** What decides about a network port, together. */
static void look_link(void)
{
    const uint8_t *table = 0;
    uint32_t len = 0, answered = 0, same = 0;
    static IpPciHide config; /* only for ip_pci_mcfg(): no device, so the first entry of segment 0 */
    uint64_t value = 0;
    const char *unread = cf8_stop();
    const StockMemoryView view = view_of(&memory);
    if (unread) said("HV:LOOK:LINK:PORTS=NOT READ:", unread);
    else {
        small("HV:LOOK:LINK:PORTS=", nets); small(":1D6A=", nets_1d6a);
        if (functions.lost) text(":LIST CUT");
        else if (!nets_1d6a) text(":NO PORT OF VENDOR 1D6A");
        end();
    }
    for (uint32_t i = 0; i < nets && i < LookPorts; ++i) {
        const NetPort *p = &net[i];
        field("HV:LOOK:LINK:AT=", p->f->at); field(":ID=", p->f->id); text(":ALONE="); text(p->alone ? "1" : "0");
        small(":SMB=", p->named); small(":BOOT=", p->boots); end();
        const int wanted = (p->f->id & 0xffff) == 0x1d6a;
        if (wanted) look_port("HV:LOOK:LINK:1D6A:", p);
        if (!wanted && (nets_1d6a || i)) continue;
        look_admit(p, !wanted);
        would_iommu(p, &view);
    }
    if (!nets) {
        said("HV:LOOK:WOULD:LINK=", unread ? unread : "NO NETWORK CONTROLLER");
        would_iommu(0, &view);
    }
    text("HV:LOOK:LINK:IOMMU:IVRS="); text(ivrs_stop ? ivrs_stop : "OK");
    if (unread) text(":UNITS=NOT READ");
    else {
        small(":UNITS=", units);
        if (units_read == units) small(":ON=", units_on);
        else text(":ON=NOT READ");
    }
    end();
    const char *why = ip_acpi_find(rsdp, acpi_at, &memory_map, "MCFG", &table, &len);
    if (!why) why = ip_pci_mcfg(table, len, &config);
    field("HV:LOOK:LINK:MCFG=", config.memory); text(":"); text(why ? why : "OK"); end();
    if (msr_known(0xc0010058u, &value)) {
        const IpLinkBase base = ip_link_base(value);
        for (long n = 0; n < arrived && n < IpLookCpus; ++n) {
            if (!others[n].done) continue;
            ++answered;
            same += others[n].cfg_base == value;
        }
        field("HV:LOOK:LINK:C0010058=", base.base); small(":ENABLE=", base.enabled);
        if (base.enabled) field(":BUSES=", base.buses);
        end();
        field("HV:LOOK:LINK:C0010058:OTHERS=", answered); field(":SAME=", same); end();
    } else said("HV:LOOK:LINK:C0010058=", "NOT READ");
    small("HV:LOOK:LINK:NETWORKBOOT=", network_boots); text(":N=");
    for (uint32_t i = 0; i < network_boots && i < LookPorts; ++i) {
        const uint8_t digits[2] = {(uint8_t)(network_boot[i] >> 8), (uint8_t)network_boot[i]};
        if (i) text(",");
        ip_look_bytes(&line, digits, 2);
    }
    end();
    text("HV:LOOK:LINK:FILES");
    for (uint32_t k = 0; k < IpBootKinds; ++k) {
        text(":"); text(ip_boot_kind[k]); small("=", options[k].files); small("/", options[k].seen);
    }
    if (options_cut) text(":LIST CUT");
    end();
    /* RDSEED is bit 18 of EBX of leaf 7 (APM volumes 1-5 PDF, 24594 Rev. 3.39, pp. 1960, 1961). */
    uint32_t r[4];
    op_cpuid(0, 0, 0, r);
    if (r[0] >= 7) op_cpuid(0, 7, 0, r);
    else r[1] = 0;
    small("HV:LOOK:LINK:SMBIOS=", named); small(":RDSEED=", r[1] >> 18 & 1); end();
    if (sleep_stop) said("HV:LOOK:LINK:SLEEP=", sleep_stop);
    else {
        look_block("HV:LOOK:LINK:PM1A=", &asleep.control[0]); small(":REDUCED=", asleep.reduced); small(":S0IDLE=", asleep.idle);
        if (asleep.facs_stop) { text(":"); text(asleep.facs_stop); }
        else small(":S4BIOS=", asleep.s4bios);
        end();
    }
}

/** One group of lines, and a stop behind it. @param paged 1: also one wherever the screen is full. */
static void group(void (*look)(void), uint32_t paged)
{
    ip_look_page_group(&page, paged);
    watchdog();
    look();
    pause("A key, or 20 seconds, for the next group.");
    ip_look_page_stop(&page);
}

EFI_STATUS EFIAPI EfiMain(EFI_HANDLE image, EFI_SYSTEM_TABLE *st)
{
    static const char start[] = "HV:LOOK:START\r\n";
    static const char next[] = "Windows starts next. If it does not, choose Windows in the firmware's boot menu.\r\n";
    static EFI_GUID loaded_image = EFI_LOADED_IMAGE_PROTOCOL_GUID;
    EFI_LOADED_IMAGE_PROTOCOL *loaded = 0;
    system_table = st;
    bs = st->BootServices;
    if (bs->HandleProtocol(image, &loaded_image, (void **)&loaded) == EFI_SUCCESS && loaded) own_volume = loaded->DeviceHandle;
    /* On the screen only and not counted: a machine that stands in the calls or the reads below
     * has shown that the program started. Again behind the new mode, which clears the screen. */
    screen(start);
    console_open();
    show(start, sizeof start - 3);
    watchdog();
    msr_read_all(); /* before the log: the walk over PCI asks HWCR */
    log_open(); /* before the first line, so that it reaches the port */
    field("HV:CFG:V=", HV_CFG_LINE_VERSION); field(":DEBUG=", HV_BUILD_DEBUG); field(":MASK=", HV_CFG_MASK);
    field(":DEF=", HV_CFG_DEFAULT_MASK); field(":OPT=", HV_CFG_OPT); field(":FIX=", HV_CFG_FIXTURE);
    field(":SMP=", 0); end();
    group(look_log, 0);
    group(look_cpuid, 0);
    group(look_msr, 0);
    group(look_firmware, 0);
    group(look_map, 0);
    group(look_tables, 0);
    group(look_hashes, 1);
    group(look_pci, 0);
    group(look_net, 1);
    group(look_other, 1);
    group(look_boots, 1);
    group(look_cpus, 0);
    group(look_clock, 0);
    group(look_would, 1);
    group(look_link, 1);
    ip_look_page_group(&page, 0);
    map_drop(bs, &memory_map);
    watchdog();
    look_log();
    said("HV:LOOK:WOULD:GO=", go);
    const uint64_t lines = line.lines, lost = (uint64_t)port.lost + line.cut;
    field("HV:LOOK:END:LINES=", lines); field(":LOST=", lost); end();
    said("HV:STOCK:STOP:", "LOOK DONE");
    show(next, sizeof next - 3);
    ip_log_drain(&port);
    ip_card_back(card_switched);
    watchdog();
    wait_for_key(system_table);
    console_back(); /* clears the screen, so behind the wait */
    /* Not EFI_SUCCESS: when a Boot#### option returns that, a boot manager with a menu
     * stops at its menu; after another status it goes on in BootOrder (UEFI 2.11
     * p. 153). */
    return EFI_ABORTED;
}
