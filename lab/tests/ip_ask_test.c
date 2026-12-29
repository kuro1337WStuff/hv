/** @file Host test of ask_processors(), ask_modes() and ask_leave() in firmware/ip_ask.h, and of firmware/ip_x2_leave.h, on
 * a machine made here, whose firmware runs its processors one after the other.
 *
 * The questions: a processor in x2APIC mode is found wherever it is, an answer that is not complete is no "yes", and
 * nothing is written. The way out: all processors leave the mode or none, with their registers as they were, and every
 * failure on the way ends with the machine as the firmware left it, or in the name that says that it is not.
 *
 * The APIC made here takes only the changes of mode of APM vol. 2, 24593 Rev. 3.46, physical p. 1150. What its registers
 * hold behind the disabled state the manual does not say, so everything runs with both: they are kept, and reset.
 * A tick of the firmware's timer can be lost meanwhile, and then no other one comes, as with HpetTimer.c of EDK II.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /DHV_INPLACE=1 /DHV_FAULT_IP=0 /DHV_WIRE=0 /DHV_IP_IOMMU=4 /DHV_BUILD_DEBUG=0
 *    /DHV_CFG_OPT=1 /Ibuild\tools\edk2\MdePkg\Include /Ibuild\tools\edk2\MdePkg\Include\X64 lab\tests\ip_ask_test.c
 * and with /DHV_IP_IOMMU=7, without /DHV_WIRE=0: the negative that leaves one processor in x2APIC mode. */
#include <Uefi.h>
#include <Pi/PiMultiPhase.h>
#include <Protocol/MpService.h>
#include <Protocol/Timer.h>
#include <intrin.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#pragma warning(disable : 4505) /* the questions about devices, registers and volumes are not called here */

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); ++failures; } } while (0)
static int is(const char *got, const char *name) { return got && !strcmp(got, name); }

/* ---- the processors ---- */
enum { Cpus = 4, First = 1 }; /* First: the number that the firmware gives to the processor this runs on */
#define Extd UINT64_C(0x400)
#define Ae UINT64_C(0x800)
#define MadeRoot UINT64_C(0x1000)
#define ApicPage UINT64_C(0xfee00000)
#define PAT UINT64_C(0x0007040600070406)
typedef struct {
    uint32_t id, id_xapic;  /* the second one is what the page shows */
    uint64_t base, cr3, pat;
    uint32_t reg[0x100];    /* by MSR - 800h */
    unsigned modes;         /* writes of MSR 1Bh, also those that raised a fault */
    /* what is wrong with it */
    int no_leave;           /* leaving x2APIC mode raises #GP */
    int no_enable;          /* so often the change from disabled to xAPIC mode does, */
    int enable_lost;        /* or so often it does nothing */
    int no_x2;              /* setting x2APIC mode does, */
    int x2_lost;            /* or does nothing */
    int no_control;         /* its register 410h is not there although the version promises it */
    uint32_t deaf;          /* this register takes no write through the page, */
    uint32_t deaf_msr;      /* and this one none by its MSR */
    int waits;              /* an interrupt is requested, and is taken behind so many calls of Stall() */
    unsigned starts;        /* of its timer */
} Made;
static Made made_cpu[Cpus], made_before[Cpus];
static unsigned made_now = First, made_silent = Cpus; /* the one that runs; the one that gives no answer */
static unsigned made_late = Cpus; /* does what it is told, but the firmware has given it up by then */
/* The firmware's timer: its ticks come; one more comes, or none, until its period is set; or never again. */
typedef enum { Ticks, Once, Lost, Dead } Timer;
static Timer made_timer, made_loses; /* now; and when the first processor's APIC has been off */
static int made_resets, made_off, made_quiet = 1; /* a disabled APIC forgets; interrupts are off; nothing may be written */
static unsigned made_mixed; /* calls between processors in two modes, disabled being one */
static unsigned made_astray; /* processors that a call of xAPIC mode reached although it was for another one */
static uint64_t made_ticks;
#define __rdtsc() (made_ticks += 100)

static const uint32_t ExtControl = 0x841;
static int lvt(uint32_t msr) { return (msr >= 0x832 && msr <= 0x837) || (msr >= 0x850 && msr < 0x858); }
/** The registers that a test may find changed. */
static int watched(uint32_t msr) { return msr == 0x80f || msr == 0x808 || msr == 0x838 || msr == 0x83e || msr == ExtControl || lvt(msr) || (msr >= 0x848 && msr < 0x850); }
static void reset(Made *m)
{
    for (uint32_t msr = 0x800; msr < 0x900; ++msr) {
        if (!watched(msr)) continue;
        m->reg[msr - 0x800] = lvt(msr) ? 0x10000u : msr == 0x80f ? 0xffu : msr >= 0x848 && msr < 0x850 ? ~0u : 0;
    }
}
static int msr_get(uint32_t msr, uint64_t *value)
{
    const Made *m = &made_cpu[made_now];
    *value = 0;
    if (msr >= 0x800 && msr < 0x900) {
        if (!(m->base & Extd)) return 1;
        if (msr >= 0x840 && !(m->reg[3] >> 31)) return 1; /* no extended registers */
        if (msr == ExtControl && m->no_control) return 1;
        *value = m->reg[msr - 0x800];
        return 0;
    }
    switch (msr) {
    case 0x1b: *value = m->base; break;
    case 0xfe: *value = 0x508; break;
    case 0x277: *value = m->pat; break;
    case 0xc0000080u: *value = 0x500; break;
    case 0xc0010015u: *value = 1; break;
    default: break;
    }
    return 0;
}
static uint64_t msr_of(uint32_t msr) { uint64_t value; CHECK(!msr_get(msr, &value)); return value; }
#define __readmsr(msr) msr_of(msr)
#define __readcr3() (made_cpu[made_now].cr3)
int ip_msr_read(uint32_t msr, uint64_t *value) { return msr_get(msr, value); }

static void apic_put(uint32_t msr, uint32_t value)
{
    uint32_t *r = made_cpu[made_now].reg;
    CHECK(watched(msr));
    if (lvt(msr)) {
        value = (value & ~0x5000u) | (r[msr - 0x800] & 0x5000u); /* delivery status, remote IRR */
        if (!(r[0xf] & 0x100)) value |= 0x10000;                 /* the mask cannot be cleared (p. 1135) */
    }
    if (msr >= 0x848 && msr < 0x850 && !(r[ExtControl - 0x800] & 1)) return; /* p. 1128 */
    r[msr - 0x800] = value;
    if (msr != 0x838) return;
    made_cpu[made_now].starts += value != 0;
    /* The timer starts: with the entry and the divisor of the firmware. */
    CHECK(((r[0x32] ^ made_before[made_now].reg[0x32]) & ~0x5000u) == 0 && r[0x3e] == made_before[made_now].reg[0x3e]);
}
int ip_msr_write(uint32_t msr, uint64_t value)
{
    Made *m = &made_cpu[made_now];
    CHECK(!made_quiet && made_off);
    if (msr >= 0x800 && msr < 0x900) {
        if (!(m->base & Extd)) return 1;
        if (msr != m->deaf_msr) apic_put(msr, (uint32_t)value);
        return 0;
    }
    CHECK(msr == 0x1b && !((value ^ m->base) & ~(uint64_t)(Ae | Extd)));
    ++m->modes;
    const unsigned from = m->base >> 10 & 3, to = value >> 10 & 3; /* 0 disabled, 2 xAPIC, 3 x2APIC mode (p. 1149) */
    if (to == 1 || (from == 3 && to == 2) || (from == 0 && to == 3)) return 1;
    if (from == 3 && to == 0 && m->no_leave) return 1;
    if (from == 0 && to == 2 && m->no_enable) { --m->no_enable; return 1; }
    if (from == 0 && to == 2 && m->enable_lost) { --m->enable_lost; return 0; }
    if (from == 2 && to == 3 && m->no_x2) return 1;
    if (from == 2 && to == 3 && m->x2_lost) return 0;
    m->base = value;
    if (to == 0 && made_resets) reset(m);
    if (to == 0 && made_now == First && made_loses > made_timer) made_timer = made_loses;
    return 0;
}
/** The APIC's page. */
static uint32_t page_load(uint64_t at)
{
    const Made *m = &made_cpu[made_now];
    CHECK((m->base >> 10 & 3) == 2 && at >> 12 == ApicPage >> 12 && !(at & 15));
    const uint32_t i = (uint32_t)(at & 0xfff) >> 4;
    return i == 2 ? m->id_xapic << 24 : m->reg[i];
}
static void page_store(uint64_t at, uint32_t value)
{
    const Made *m = &made_cpu[made_now];
    CHECK(!made_quiet && made_off && (m->base >> 10 & 3) == 2 && at >> 12 == ApicPage >> 12 && !(at & 15));
    const uint32_t msr = 0x800 + ((uint32_t)(at & 0xfff) >> 4);
    if (msr != m->deaf) apic_put(msr, value);
}
#define X2_LOAD(at) page_load(at)
#define X2_STORE(at, value) page_store(at, value)

void ip_msr_gp_gate(void) {}
void ip_selectors(uint16_t s[8]) { (void)s; }
static void cpuid_of(uint32_t leaf, uint32_t r[4])
{
    r[0] = r[1] = r[2] = r[3] = 0;
    switch (leaf) {
    case 0: r[0] = 0x10; r[1] = 0x68747541; r[2] = 0x444d4163; r[3] = 0x69746e65; break;
    case 1: r[1] = made_cpu[made_now].id << 24; break;
    case 0x80000000u: r[0] = 0x80000021u; break;
    case 0x80000001u: r[2] = 1u << 2; r[3] = 1u << 12 | 1u << 20 | 1u << 29; break; /* SVM; MTRR, NX, long mode */
    case 0x80000008u: r[0] = 0x3030; break;
    case 0x8000000au: r[0] = 1; r[1] = 0x8000; r[3] = 1u << 0 | 1u << 3 | 1u << 7; break; /* nested paging, next RIP, decode assists */
    default: break;
    }
}
#define IP_MSR_CPUID(regs, leaf) cpuid_of((uint32_t)(leaf), (uint32_t *)(regs))
#define IP_CLOCK_CPUID(regs, leaf) cpuid_of((uint32_t)(leaf), (uint32_t *)(regs))
static void op_cpuid(void *ctx, uint32_t leaf, uint32_t subleaf, uint32_t out[4]) { (void)ctx; (void)subleaf; cpuid_of(leaf, out); }
static uint64_t op_rdmsr(void *ctx, uint32_t msr) { (void)ctx; return msr_of(msr); }
static void op_wrmsr(void *ctx, uint32_t msr, uint64_t value) { (void)ctx; (void)ip_msr_write(msr, value); }

/* ---- what the loader has in front of ip_ask.h ---- */
static char said[4096];
static void made_say(const char *text) { strcat_s(said, sizeof said, text); }
static void made_field(const char *name, uint64_t value)
{
    char digits[24];
    sprintf_s(digits, sizeof digits, "%llX", (unsigned long long)value);
    made_say(name); made_say(digits);
}
#define ASK_HEAD "HV:IP:"
#define ASK_TEXT(text) made_say(text)
#define ASK_FIELD(name, value) made_field(name, value)
#define ASK_END() made_say("\n")
#include "../../firmware/hv_config.h"
#include "../../firmware/ip_acpi.h"
#include "../../firmware/ip_msr.h"
#include "../../firmware/ip_selectors.h"
#include "../../firmware/ip_tables.h"
/* in place of ip_firmware.h: no IDT is loaded here */
#define HV_IP_FIRMWARE_H
typedef struct { uint64_t flags; } Probe;
typedef struct { uint8_t *at; UINTN bytes, stride; } FirmwareMap;
static const char *probe_begin(Probe *p) { p->flags = 0; CHECK(!made_off); made_off = 1; return 0; }
static void probe_end(const Probe *p) { (void)p; made_off = 0; }
static uint8_t acpi[0x400];
static const uint8_t *acpi_at(void *ctx, uint64_t pa, uint32_t len) { (void)ctx; return pa && pa + len <= sizeof acpi ? acpi + pa : 0; }
#include "../../firmware/ip_ask.h"
#include "../../firmware/ip_x2_leave.h"

/* ---- the firmware ---- */
static EFI_STATUS EFIAPI how_many(EFI_MP_SERVICES_PROTOCOL *mp, UINTN *all, UINTN *enabled)
{
    (void)mp;
    *all = *enabled = Cpus;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI about(EFI_MP_SERVICES_PROTOCOL *mp, UINTN n, EFI_PROCESSOR_INFORMATION *info)
{
    (void)mp;
    CHECK(n < Cpus);
    info->ProcessorId = made_cpu[n].id;
    info->StatusFlag = PROCESSOR_ENABLED_BIT;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI who(EFI_MP_SERVICES_PROTOCOL *mp, UINTN *n) { (void)mp; *n = made_now; return EFI_SUCCESS; }
static EFI_STATUS EFIAPI run_one(EFI_MP_SERVICES_PROTOCOL *mp, EFI_AP_PROCEDURE what, UINTN n, EFI_EVENT event, UINTN limit,
                                 VOID *with, BOOLEAN *finished)
{
    (void)mp; (void)event; (void)limit; (void)finished;
    CHECK(made_now == First && n != First && n < Cpus && !made_off);
    if (n == made_silent) return EFI_TIMEOUT;
    made_mixed += ((made_cpu[n].base ^ made_cpu[First].base) & (Ae | Extd)) != 0;
    /* With bit 2 of 410h clear four bits are compared, and 1111b is a broadcast (PPR 57896 Rev. 3.00, physical p. 64). */
    const uint32_t to = made_cpu[n].id & 15;
    for (unsigned i = 0; i < Cpus && !(made_cpu[First].base & Extd); ++i)
        made_astray += i != n && !(made_cpu[i].reg[ExtControl - 0x800] & 4) && (to == 15 || to == (made_cpu[i].id & 15));
    made_now = (unsigned)n;
    what(with);
    made_now = First;
    return n == made_late ? EFI_TIMEOUT : EFI_SUCCESS;
}
static EFI_MP_SERVICES_PROTOCOL mp_services;
static EFI_TIMER_ARCH_PROTOCOL timer_services;
static int no_timer, no_event;
static EFI_STATUS EFIAPI locate(EFI_GUID *guid, VOID *registration, VOID **at)
{
    static const EFI_GUID timer = EFI_TIMER_ARCH_PROTOCOL_GUID;
    (void)registration;
    const int wanted = !memcmp(guid, &timer, sizeof timer);
    *at = wanted ? (void *)&timer_services : (void *)&mp_services;
    return wanted && no_timer ? EFI_NOT_FOUND : EFI_SUCCESS;
}
enum { Period = 100000 };
static unsigned periods; /* how often it was set */
static UINT64 made_period; /* 0: the firmware says that its timer is off */
static EFI_STATUS EFIAPI period_get(EFI_TIMER_ARCH_PROTOCOL *t, UINT64 *period) { (void)t; *period = made_period; return EFI_SUCCESS; }
static EFI_STATUS EFIAPI period_set(EFI_TIMER_ARCH_PROTOCOL *t, UINT64 period)
{
    (void)t;
    CHECK(period == Period && !made_off);
    ++periods;
    if (made_timer != Dead) made_timer = Ticks;
    return EFI_SUCCESS;
}
static int events, event_set, event_now; /* there is one; it waits for a tick; it is signaled */
static EFI_STATUS EFIAPI event_make(UINT32 type, EFI_TPL tpl, EFI_EVENT_NOTIFY notify, VOID *with, EFI_EVENT *event)
{
    (void)tpl; (void)with;
    CHECK(type == EVT_TIMER && !notify);
    if (no_event) return EFI_OUT_OF_RESOURCES;
    ++events;
    event_set = event_now = 0;
    *event = &events;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI event_when(EFI_EVENT event, EFI_TIMER_DELAY type, UINT64 at)
{
    CHECK(event == &events && type == TimerRelative);
    event_set = at != 0;
    event_now = !at; /* without a tick, as CoreSetTimer() of EDK II does it */
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI event_ask(EFI_EVENT event)
{
    CHECK(event == &events);
    const int now = event_now;
    event_now = 0;
    return now ? EFI_SUCCESS : EFI_NOT_READY;
}
static EFI_STATUS EFIAPI event_close(EFI_EVENT event) { CHECK(event == &events); --events; return EFI_SUCCESS; }
static int pools, no_pool;
static EFI_STATUS EFIAPI pool_take(EFI_MEMORY_TYPE type, UINTN bytes, VOID **at)
{
    (void)type;
    if (no_pool) return EFI_OUT_OF_RESOURCES;
    *at = malloc(bytes);
    if (!*at) return EFI_OUT_OF_RESOURCES;
    memset(*at, 0xa5, bytes);
    ++pools;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI pool_back(VOID *at) { free(at); --pools; return EFI_SUCCESS; }
static unsigned stalls;
static EFI_STATUS EFIAPI stall(UINTN us)
{
    CHECK(!made_off && us); /* an interrupt is taken only with interrupts on */
    if (events) {           /* somebody waits for a tick; it comes behind 10 ms */
        static UINTN passed;
        passed += us;
        if (passed < 10000) return EFI_SUCCESS;
        passed = 0;
        if (made_timer <= Once && event_set) {
            event_set = 0;
            event_now = 1;
            if (made_timer == Once) made_timer = Lost;
        }
        return EFI_SUCCESS;
    }
    ++stalls;
    for (unsigned i = 0; i < Cpus; ++i)
        if (made_cpu[i].waits && !--made_cpu[i].waits) memset(made_cpu[i].reg + 0x20, 0, 8 * sizeof(uint32_t));
    return EFI_SUCCESS;
}
static EFI_BOOT_SERVICES services;

/* ---- the machine ---- */
static uint32_t ids[Cpus];
static IpMapCpu memory;
/** @param x2 processor i is in x2APIC mode where bit i is set. */
static void machine(unsigned x2)
{
    memset(made_cpu, 0, sizeof made_cpu);
    for (unsigned i = 0; i < Cpus; ++i) {
        Made *m = &made_cpu[i];
        m->id = m->id_xapic = ids[i] = 2 * i;
        m->base = ApicPage | Ae | (i == First ? 0x100u : 0) | (x2 >> i & 1 ? Extd : 0); /* BSC */
        m->cr3 = MadeRoot;
        m->pat = PAT;
        reset(m);
        m->reg[2] = m->id;
        m->reg[3] = 0x80050010;            /* six entries, and the extended registers */
        m->reg[0x40] = 0x00040007;         /* four entries more, the interrupt enable registers, a wide APIC ID */
        m->reg[0xf] = 0x10f;               /* no other value here is the one behind a reset, */
        m->reg[8] = 0x10 + i;
        for (unsigned k = 0; k < 6; ++k) m->reg[0x32 + k] = 0x40 + 0x10 * k + i; /* and no entry is masked */
        m->reg[0x32] |= 0x20000;           /* periodic */
        m->reg[0x35] |= 0x5000;            /* bits that the APIC writes itself */
        m->reg[0x38] = 1000 + i;
        m->reg[0x39] = 500 + i;
        m->reg[0x3e] = 0xb;
        m->reg[0x41] = 4;                  /* the wide APIC ID; the interrupt enable registers are locked */
        for (unsigned k = 0; k < 8; ++k) m->reg[0x48 + k] = 0xfffffff0u + i + k;
        for (unsigned k = 0; k < 4; ++k) m->reg[0x50 + k] = 0x400 + i + k;
    }
    memcpy(made_before, made_cpu, sizeof made_before);
    made_silent = made_late = Cpus;
    made_mixed = made_astray = stalls = periods = 0;
    made_timer = made_loses = Ticks;
    made_period = Period;
    no_pool = no_timer = no_event = 0;
    said[0] = 0;
    ip_map_cpu_init(&memory, 1u << 12, 0x3030, 0, PAT);
}
static void number(unsigned n, uint32_t id) { made_cpu[n].id = made_cpu[n].id_xapic = made_cpu[n].reg[2] = ids[n] = id; }
static const char *ask_machine(uint32_t named) { made_quiet = 1; return ask_processors(&services, &memory, ids, named, 1); }
/** Ask a machine. @param named how many of its processors the MADT names. */
static const char *ask(unsigned x2, uint32_t named) { machine(x2); return ask_machine(named); }

/** The way out, behind the question of ask_processors(). */
static const char *leave(void)
{
    CHECK(!ask_machine(Cpus));
    said[0] = 0;
    made_mixed = 0;
    made_quiet = 0;
    return x2_leave(&services, &memory, ids, Cpus);
}
static const char *back(void)
{
    said[0] = 0;
    const char *why = x2_back(&services);
    CHECK(!pools && !made_off && !events);
    return why;
}
/** Has the timer of processor i run out? Then its initial count does not matter, and writing it would start the timer. */
static int ran_out(unsigned i) { return !(made_before[i].reg[0x32] >> 17 & 1) && !made_before[i].reg[0x39]; }
/** Is processor i as the firmware left it, in this mode? But what is wrong with it. */
static int as_found(unsigned i, uint64_t mode)
{
    const uint64_t base = (made_before[i].base & ~(uint64_t)(Ae | Extd)) | mode;
    int ok = made_cpu[i].base == base;
    for (uint32_t r = 0; r < 0x100; ++r) {
        if (!watched(0x800 + r) || (r == 0x38 && ran_out(i))) continue;
        ok &= !((made_cpu[i].reg[r] ^ made_before[i].reg[r]) & (lvt(0x800 + r) ? ~0x5000u : ~0u));
    }
    return ok;
}
static int all_as_found(void)
{
    int ok = 1;
    for (unsigned i = 0; i < Cpus; ++i) ok &= as_found(i, made_before[i].base & (Ae | Extd));
    return ok;
}
static int none_written(void)
{
    unsigned n = 0;
    for (unsigned i = 0; i < Cpus; ++i) n += made_cpu[i].modes;
    return !n;
}
static int has(const char *text) { return strstr(said, text) != 0; }
#define STAYS "HV:IP:CPUS:X2APIC:STAYS="
#define REFUSAL "X2APIC MODE WITHOUT IVRS"
enum { All = (1 << Cpus) - 1 };

/* ---- the question whether the mode could be left ---- */
static uint64_t leaf;     /* the entry for the APIC's page */
static uint64_t table_flags;
static uint64_t made_table(void *ctx, uint64_t table_pa, unsigned index)
{
    (void)ctx; (void)index;
    return table_pa == MadeRoot + 0x3000 ? leaf : (table_pa + 0x1000) | table_flags;
}
static void sealed(uint32_t at, const char *signature, uint32_t bytes)
{
    uint8_t sum = 0;
    memcpy(acpi + at, signature, 4);
    memcpy(acpi + at + 4, &bytes, 4);
    acpi[at + 9] = 0;
    for (uint32_t i = 0; i < bytes; ++i) sum = (uint8_t)(sum + acpi[at + i]);
    acpi[at + 9] = (uint8_t)(0 - sum);
}
/** Tables whose MADT names the processors, the last one with an entry of type 9 if that is wanted. */
static void tables(int type9, uint8_t flags)
{
    uint8_t sum = 0;
    const uint64_t xsdt = 0x80, madt = 0x100;
    uint8_t *p = acpi + 0x40;
    memset(acpi, 0, sizeof acpi);
    memcpy(acpi + 0x100 - 0x80 + 36, &madt, 8);
    sealed(0x80, "XSDT", 44);
    uint32_t at = 0x100 + 44;
    for (uint8_t i = 0; i < Cpus - 1; ++i, at += 8) { acpi[at + 1] = 8; acpi[at + 2] = i; acpi[at + 3] = (uint8_t)(2 * i); acpi[at + 4] = 1; }
    if (type9) { acpi[at] = 9; acpi[at + 1] = 16; acpi[at + 4] = 2 * (Cpus - 1); acpi[at + 8] = flags; at += 16; }
    else { acpi[at + 1] = 8; acpi[at + 3] = 2 * (Cpus - 1); acpi[at + 4] = 1; at += 8; }
    sealed(0x100, "APIC", at - 0x100);
    memcpy(p, "RSD PTR ", 8);
    p[15] = 2;
    p[20] = 36;
    memcpy(p + 24, &xsdt, 8);
    for (unsigned i = 0; i < 20; ++i) sum = (uint8_t)(sum + p[i]);
    p[8] = (uint8_t)(0 - sum);
    sum = 0;
    for (unsigned i = 0; i < 36; ++i) sum = (uint8_t)(sum + p[i]);
    p[32] = (uint8_t)(0 - sum);
}
static StockMtrr mtrr;
static const char *could(void)
{
    const StockMemoryView view = {made_table, 0, &mtrr, PAT, MadeRoot, 0, UINT64_C(1) << 40};
    FirmwareMap map = {0, 0, 0};
    said[0] = 0;
    return ask_leave(&view, 0x40, &map);
}
static int no_for(const char *reason)
{
    char line[96];
    sprintf_s(line, sizeof line, STAYS "%s\n", reason);
    const char *why = could();
    return is(why, REFUSAL) && has(line);
}
/** The IDs of xAPIC mode have to be told apart by what each processor compares.
 * @param n, id  this one has another ID than machine() gives it.
 * @param clear  processor i has bit 2 of 410h clear where bit i is set.
 * @param how    0: so; 1: it has no extended registers; 2: it is in xAPIC mode, where nobody reads them. Then not all of
 *               them; 3: the first one has no such register although its version says so. */
static void widths(unsigned n, uint32_t id, unsigned clear, unsigned how)
{
    char wanted[512], line[96];
    uint32_t highest = 0;
    machine(how == 2 ? All & ~clear : All);
    number(n, id);
    made_cpu[First].no_control = how == 3;
    for (unsigned i = 0; i < Cpus; ++i) {
        if (clear >> i & 1 && !how) made_cpu[i].reg[ExtControl - 0x800] = 0;
        if (clear >> i & 1 && how == 1) made_cpu[i].reg[3] &= ~0x80000000u;
        if (ids[i] > highest) highest = ids[i];
    }
    CHECK(!ask_machine(Cpus));
    unsigned count = 0;
    for (unsigned i = 0; i < Cpus; ++i) count += how != 2 || !(clear >> i & 1);
    static const char *const cleared[] = {"0:BIT2=CLEAR", "NOT READ:NO EXTENDED REGISTERS", "NOT READ:XAPIC MODE"};
    const int first_off = how == 3 || clear >> First & 1;
    sprintf_s(wanted, sizeof wanted, "HV:IP:CPUS:X2APIC=%X\n", count);
    for (unsigned k = 0; k < Cpus; ++k) { /* the first one, then the others as the firmware counts them */
        const unsigned i = !k ? First : k <= First ? k - 1 : k;
        const int off = how == 3 || clear >> i & 1;
        if (k && off == first_off) continue;
        /* what the first one cannot read nobody else tries */
        const char *is_there = !off ? how && first_off ? "NOT READ:NOT TRIED" : "4:BIT2=SET" :
                               how == 3 ? "NOT READ:FAULT" : cleared[how];
        sprintf_s(line, sizeof line, "HV:IP:CPUS:X2APIC:CONTROL=%s:APIC=%X\n", is_there, ids[i]);
        strcat_s(wanted, sizeof wanted, line);
    }
    const int inside = how == 2 && first_off, refused = inside || ((clear || how == 3) && highest > 14);
    if (refused) strcat_s(wanted, sizeof wanted, inside ? STAYS "FIRST PROCESSOR\n" : STAYS "APIC ID WIDTH\n");
    const char *why = could();
    CHECK((refused ? is(why, REFUSAL) : why == ask_try) && !strcmp(said, wanted) && none_written());
    if (refused) return;
    /* What is allowed reaches nobody else, on the way out and back. */
    (void)leave();
    CHECK(!back() && !made_astray);
}
static void questions(void)
{
    const uint64_t good = 0x13; /* present, writable, PCD: PA2, which is UC- */
    CHECK(is(could(), "NOT ASKED"));

    mtrr.enabled = TRUE;
    mtrr.default_type = StockMtrrUc;
    mtrr.phys_bits = 48;
    table_flags = 3;
    leaf = ApicPage | good;
    tables(0, 0);
    CHECK(!ask(0, Cpus) && !could() && !has("X2APIC"));                     /* nothing to leave */
    CHECK(!ask(All, Cpus) && could() == ask_try && has("CPUS:X2APIC=4\n") && !has("STAYS"));
    CHECK(!ask(1 << First, Cpus) && could() == ask_try);
    CHECK(!ask(All & ~(1 << First), Cpus) && no_for("FIRST PROCESSOR"));

    CHECK(!ask(All, Cpus));
    tables(1, 1); CHECK(no_for("MADT TYPE 9"));
    tables(1, 2); CHECK(could() == ask_try);                                /* a processor that is off */
    ++acpi[0x100 + 40]; CHECK(no_for("ACPI TABLE"));
    tables(0, 0);
    leaf = 0; CHECK(no_for("APIC PAGE"));                                   /* not mapped, */
    leaf = (ApicPage + 0x1000) | good; CHECK(no_for("APIC PAGE"));          /* to another place, */
    leaf = ApicPage | (good & ~2); CHECK(no_for("APIC PAGE"));              /* without the right to write */
    leaf = ApicPage | good; table_flags = 1; CHECK(no_for("APIC PAGE"));
    table_flags = 3;
    mtrr.default_type = StockMtrrWb; CHECK(no_for("APIC PAGE TYPE"));
    mtrr.default_type = StockMtrrUc;
    leaf = ApicPage | 3; CHECK(could() == ask_try);                         /* WB in the PAT: UC all the same */
    leaf = ApicPage | 0x83 | 8;                                             /* PA5, */
    CHECK(could() == ask_try);
    {
        const StockMemoryView view = {made_table, 0, &mtrr, PAT & ~UINT64_C(0xff0000000000) | UINT64_C(1) << 40, MadeRoot, 0, UINT64_C(1) << 40};
        FirmwareMap map = {0, 0, 0};
        said[0] = 0;
        CHECK(is(ask_leave(&view, 0x40, &map), REFUSAL) && has(STAYS "APIC PAGE TYPE\n")); /* and that is WC */
    }
    leaf = ApicPage | good;
    made_cpu[First].reg[3] = 0x80040010; CHECK(no_for("LVT ENTRIES"));
    made_cpu[First].reg[3] = 0x80050010; CHECK(could() == ask_try);

    static const uint32_t high[] = {8, 14, 15, 16, 0x1f, 0xfe};
    for (unsigned h = 0; h < sizeof high / sizeof high[0]; ++h)
        for (unsigned n = 0; n < Cpus; ++n)
            for (unsigned clear = 0; clear <= All; ++clear)
                for (unsigned how = 0; how < 4; ++how)
                    if (how != 2 || clear != All) widths(n, high[h], clear, how);
}

/* ---- the way out and back ---- */
static void ways(void)
{
    char line[160];
    /* Each mixture with the first processor in x2APIC mode: those that were in it leave, the others are not touched. */
    for (unsigned x2 = 0; x2 <= All; ++x2) {
        unsigned count = 0;
        if (!(x2 >> First & 1)) continue;
        for (unsigned i = 0; i < Cpus; ++i) count += x2 >> i & 1;
        machine(x2);
        const char *why = leave();
#if HV_IP_IOMMU == 7
        if (x2 >> (Cpus - 1) & 1) {     /* the last one was forgotten: it is noticed, and the others go back */
            sprintf_s(line, sizeof line, "HV:IP:CPUS:X2APIC:LEFT=%X:BASE=FEE00900\n", count - 1);
            CHECK(is(why, REFUSAL) && has(line) && has("HV:IP:CPUS:X2APIC=1\n"));
            CHECK(made_cpu[Cpus - 1].modes == 0);
            sprintf_s(line, sizeof line, "HV:IP:CPUS:X2APIC:BACK=%X:OF=%X\n", count - 1, count - 1);
            CHECK(!back() && !strcmp(said, line) && all_as_found());
            continue;
        }
#endif
        CHECK(!why && !has("STAYS") && !has("TIMER") && pools == 1 && !events);
        sprintf_s(line, sizeof line, "HV:IP:CPUS:X2APIC:LEFT=%X:BASE=FEE00900\n", count);
        CHECK(has(line) && has("HV:IP:CPUS:MADT=4:RAN=4"));
        for (unsigned i = 0; i < Cpus; ++i) {
            CHECK(as_found(i, Ae));
            /* Out by way of the disabled state; the first one went out, back by one write, and out. */
            CHECK(made_cpu[i].modes == (i == First ? 5u : x2 >> i & 1 ? 2u : 0u));
        }
        CHECK(x2 != All || !made_mixed);
        /* A refusal behind it. */
        sprintf_s(line, sizeof line, "HV:IP:CPUS:X2APIC:BACK=%X:OF=%X\n", count, count);
        CHECK(!back() && !strcmp(said, line) && all_as_found() && (x2 != All || !made_mixed));
        for (unsigned i = 0; i < Cpus; ++i) CHECK(made_cpu[i].modes == (i == First ? 6u : x2 >> i & 1 ? 3u : 0u));
        CHECK(!back() && !said[0]);     /* and nothing twice */
        CHECK(!periods);
    }
#if HV_IP_IOMMU != 7
    /* This processor does not allow it: the first one shows that, and nothing at all has changed. */
    machine(All);
    for (unsigned i = 0; i < Cpus; ++i) made_cpu[i].no_leave = 1;
    CHECK(is(leave(), REFUSAL) && !strcmp(said, STAYS "FAULT:APIC=2:MSR=0:WAS=0:IS=0\n") && all_as_found());
    for (unsigned i = 0; i < Cpus; ++i) CHECK(made_cpu[i].modes == (i == First ? 1u : 0u));
    CHECK(!back() && !said[0]);

    /* The first one does not find the way back from its try: nobody else is touched, and no system starts. */
    for (unsigned lost = 0; lost < 2; ++lost) {
        machine(All);
        if (lost) made_cpu[First].x2_lost = 1; else made_cpu[First].no_x2 = 1;
        CHECK(is(leave(), REFUSAL) && has(STAYS "NO WAY BACK:APIC=2"));
        for (unsigned i = 0; i < Cpus; ++i) CHECK(i == First || !made_cpu[i].modes);
        CHECK(is(back(), "X2APIC MODE NOT BACK"));
        CHECK(!strcmp(said, "HV:IP:CPUS:X2APIC:NOTBACK=2:BASE=FEE00D00:NOW=FEE00900\nHV:IP:CPUS:X2APIC:BACK=0:OF=1\n"));
    }

    /* One of the others stops the way, each of them, by each reason. */
    for (unsigned n = 0; n < Cpus; ++n) {
        unsigned before = 0;           /* so many have left when its turn comes */
        if (n == First) continue;
        for (unsigned i = 0; i < n; ++i) before += i != First;
        for (unsigned reason = 0; reason < 8; ++reason) {
            machine(All);
            Made *m = &made_cpu[n];
            const char *name = "";
            unsigned modes = 0;        /* its writes of MSR 1Bh */
            switch (reason) {
            case 0: m->no_leave = 1; name = "FAULT"; modes = 1; break;
            case 1: m->no_enable = 1; name = "FAULT"; modes = 4; break; /* off; no; on, and x2APIC mode */
            case 2: m->deaf = 0x834; name = "REGISTERS"; modes = 3; m->reg[0x34] = made_before[n].reg[0x34] ^= 0x700; break;
            case 3: m->id_xapic = 0x55; name = "APIC ID"; modes = 3; break;
            case 4: m->cr3 = 0x5000; name = "OTHER MAP"; break;
            case 5: m->pat ^= UINT64_C(1) << 40; name = "OTHER MAP"; break;
            case 6: m->reg[0x23] = 0x10; m->waits = 1000; name = "INTERRUPT WAITS"; break;
            case 7: m->enable_lost = 1; name = "MODE"; modes = 4; break; /* and nothing is written to the page */
            }
            if (reason == 2 && !made_resets) continue; /* it had nothing to write back */
            CHECK(is(leave(), REFUSAL));
            sprintf_s(line, sizeof line, STAYS "%s:APIC=%X", name, m->id);
            CHECK(has(line) && !has("LEFT") && m->modes == modes);
            if (reason == 2) { sprintf_s(line, sizeof line, ":MSR=834:WAS=%X:IS=10000\n", made_before[n].reg[0x34]); CHECK(has(line)); }
            if (reason == 3) { sprintf_s(line, sizeof line, ":MSR=802:WAS=%X:IS=55\n", m->id); CHECK(has(line)); }
            CHECK(reason != 4 || has(":MSR=0:WAS=1000:IS=5000\n"));
            CHECK(reason != 5 || has(":MSR=277:WAS=7040600070406:IS=7050600070406\n"));
            CHECK(reason != 7 || has(":MSR=1B:WAS=FEE00800:IS=FEE00000\n"));
            CHECK(as_found(n, Ae | Extd));
            for (unsigned i = 0; i < Cpus; ++i) CHECK(i == n || made_cpu[i].modes == (i == First ? 3u : i < n ? 2u : 0u));
            /* The first one goes out once more, so that it calls the others in their mode. */
            sprintf_s(line, sizeof line, "HV:IP:CPUS:X2APIC:BACK=%X:OF=%X\n", before + 1, before + 1);
            CHECK(!back() && !strcmp(said, before ? line : "") && all_as_found() && !made_mixed);
            CHECK(made_cpu[First].modes == (before ? 6u : 3u));
        }
        /* The first one cannot go out for that: nobody is called in another mode, and no system starts. */
        machine(All);
        made_cpu[n].no_leave = 1;
        CHECK(is(leave(), REFUSAL));
        made_cpu[First].no_leave = 1;
        const char *stuck = back();
        CHECK(before ? is(stuck, "X2APIC MODE NOT BACK") && has(STAYS "FAULT:APIC=2:") && has("NOTBACK=0:BASE=FEE00C00:NOW=0\n") : !stuck && !said[0]);
        sprintf_s(line, sizeof line, "HV:IP:CPUS:X2APIC:BACK=0:OF=%X\n", before);
        CHECK((!before || has(line)) && !made_mixed);
        for (unsigned i = 0; i < Cpus; ++i) CHECK(as_found(i, i < n && i != First ? Ae : Ae | Extd));

        /* It stops on the way and does not come back by itself: with a register that is lost both ways, or disabled. It is
         * not in xAPIC mode, so nobody calls it; the others come back, and no system starts. */
        for (unsigned off = 0; off < 2; ++off) {
            const unsigned good = before ? before + 1 : 0; /* with the first one, that goes out once more to call them */
            if (!off && !made_resets) continue;            /* nothing is lost */
            machine(All);
            if (off) made_cpu[n].no_enable = 2; else made_cpu[n].deaf = made_cpu[n].deaf_msr = 0x834;
            CHECK(is(leave(), REFUSAL) && has(off ? STAYS "FAULT:APIC=" : STAYS "REGISTERS:APIC="));
            CHECK(is(back(), "X2APIC MODE NOT BACK") && !made_mixed);
            sprintf_s(line, sizeof line, "NOTBACK=%X:BASE=FEE00C00:NOW=%s\n", made_cpu[n].id, off ? "FEE00000" : "FEE00C00");
            CHECK(has(line));
            sprintf_s(line, sizeof line, "HV:IP:CPUS:X2APIC:BACK=%X:OF=%X\n", good, good + 1);
            CHECK(has(line));
            for (unsigned i = 0; i < Cpus; ++i) CHECK(i == n || as_found(i, Ae | Extd));
        }
        /* It stops on the way and stays in xAPIC mode, for the write that sets x2APIC mode raises #GP. That is the mode of
         * the first one once it is out, so it is called: the second time the write works, or it never does. */
        for (unsigned never = 0; never < 2; ++never) {
            machine(All);
            made_cpu[n].id_xapic = 0x55;
            made_cpu[n].no_x2 = 1;
            CHECK(is(leave(), REFUSAL) && has(STAYS "APIC ID:APIC=") && as_found(n, Ae));
            made_cpu[n].no_x2 = (int)never;
            const char *half = back();
            CHECK((never ? is(half, "X2APIC MODE NOT BACK") : !half) && !made_mixed);
            sprintf_s(line, sizeof line, "NOTBACK=%X:BASE=FEE00C00:NOW=FEE00800\n", made_cpu[n].id);
            CHECK(has(line) == (int)never);
            sprintf_s(line, sizeof line, "HV:IP:CPUS:X2APIC:BACK=%X:OF=%X\n", before + 2 - never, before + 2);
            CHECK(has(line));
            for (unsigned i = 0; i < Cpus; ++i) CHECK(as_found(i, never && i == n ? Ae : Ae | Extd));
        }

        /* It leaves the mode, but the firmware has given it up by then: it is taken back like the others. */
        machine(All);
        CHECK(!ask_machine(Cpus));
        made_late = n;
        made_quiet = 0;
        said[0] = 0;
        sprintf_s(line, sizeof line, STAYS "NO ANSWER:APIC=%X:", made_cpu[n].id);
        CHECK(is(x2_leave(&services, &memory, ids, Cpus), REFUSAL) && has(line) && as_found(n, Ae));
        made_late = Cpus;
        sprintf_s(line, sizeof line, "HV:IP:CPUS:X2APIC:BACK=%X:OF=%X\n", before + 2, before + 2);
        CHECK(!back() && !strcmp(said, line) && all_as_found());
        /* It gives no answer: nobody knows its state but the record, and that says that it had not begun. */
        machine(All);
        CHECK(!ask_machine(Cpus));
        made_silent = n;
        made_quiet = 0;
        said[0] = 0;
        sprintf_s(line, sizeof line, STAYS "NO ANSWER:APIC=%X:", made_cpu[n].id);
        CHECK(is(x2_leave(&services, &memory, ids, Cpus), REFUSAL) && has(line));
        made_silent = Cpus;
        CHECK(!back() && all_as_found());

        /* It leaves and does not come back: that is said with its ID, the others are back, and no system starts. */
        for (unsigned how = 0; how < 3; ++how) {
            machine(All);
            CHECK(!leave());
            if (how == 0) made_cpu[n].no_x2 = 1;
            if (how == 1) made_cpu[n].x2_lost = 1;
            if (how == 2) made_silent = n;
            CHECK(is(back(), "X2APIC MODE NOT BACK"));
            sprintf_s(line, sizeof line, "HV:IP:CPUS:X2APIC:NOTBACK=%X:BASE=FEE00C00:NOW=%s\nHV:IP:CPUS:X2APIC:BACK=3:OF=4\n",
                      made_cpu[n].id, how == 2 ? "0" : "FEE00800");
            CHECK(!strcmp(said, line));
            for (unsigned i = 0; i < Cpus; ++i) CHECK(as_found(i, i == n ? Ae : Ae | Extd));
        }

        /* It is in x2APIC mode again, but a register is not as it was: that is not back either. */
        machine(All);
        CHECK(!leave());
        made_cpu[n].reg[8] ^= 0x20;
        made_cpu[n].deaf_msr = 0x808;
        CHECK(is(back(), "X2APIC MODE NOT BACK") && has("BASE=FEE00C00:NOW=FEE00C00\n") && has("BACK=3:OF=4\n"));
    }

    /* An interrupt waits on the first one: it is taken, and then the way is free. */
    machine(All);
    made_cpu[First].reg[0x21] = 1;
    made_cpu[First].waits = 3;
    CHECK(!leave() && stalls == 3 && !back());
    made_cpu[First].reg[0x11] = 1; /* in service */
    made_before[First].reg[0x11] = 1;
    CHECK(is(leave(), REFUSAL) && has(STAYS "INTERRUPT WAITS:APIC=2") && all_as_found() && !back());

    /* The firmware's timer. A tick is lost while the first one's APIC is off, and the period starts the timer again, */
    for (Timer loses = Once; loses < Dead; ++loses) { /* also if one more comes, whose handler does not end */
        machine(All);
        made_loses = loses;
        CHECK(!leave() && has(":BASE=FEE00900\nHV:IP:CPUS:X2APIC:TIMER=SET ANEW\n") && !has("STAYS") && periods == 1);
        made_loses = Ticks;
        CHECK(!back() && !strcmp(said, "HV:IP:CPUS:X2APIC:BACK=4:OF=4\n") && periods == 1 && all_as_found());
    }
    /* also if only its try has been, */
    machine(All);
    made_loses = Lost;
    made_cpu[0].no_leave = 1;
    CHECK(is(leave(), REFUSAL) && has(STAYS "FAULT:APIC=0:") && !periods);
    CHECK(!back() && !strcmp(said, "HV:IP:CPUS:X2APIC:TIMER=SET ANEW\n") && made_timer == Ticks && all_as_found());
    /* or it does not: no hypervisor and no system starts; */
    for (unsigned none = 0; none < 3; ++none) { /* for ever; no protocol for it; it says that it is off */
        machine(All);
        made_loses = none ? Lost : Dead;
        no_timer = none == 1;
        if (none == 2) made_period = 0;
        CHECK(is(leave(), REFUSAL) && has("LEFT=4:") && has(STAYS "NO TICK\n") && !has("MADT") && periods == (none ? 0u : 1u));
        CHECK(is(back(), "X2APIC MODE NOT BACK") && has("BACK=4:OF=4\n") && has("HV:IP:CPUS:X2APIC:NOTBACK=TIMER\n") && all_as_found());
    }
    /* and one without ticks from the start is left alone. */
    for (unsigned none = 0; none < 2; ++none) {
        machine(All);
        if (none) no_event = 1; else made_timer = Lost;
        CHECK(is(leave(), REFUSAL) && !strcmp(said, STAYS "NO TICK\n") && none_written() && !periods);
        CHECK(!back() && !said[0]);
    }

    /* The first one stops on the last way out and stays disabled: from there it calls nobody, but it comes back itself. */
    machine(All);
    CHECK(!leave());
    x2_cpu->state = X2Begun;
    made_cpu[First].base &= ~Ae;
    CHECK(is(back(), "X2APIC MODE NOT BACK") && has("BACK=1:OF=4\n") && !made_mixed);
    for (unsigned i = 0; i < Cpus; ++i) CHECK(as_found(i, i == First ? Ae | Extd : Ae));

    /* A one-shot timer of a processor that has run out stays out; one that runs starts again. */
    for (unsigned runs = 0; runs < 2; ++runs) {
        machine(All);
        for (unsigned i = 0; i < Cpus; ++i) {
            made_cpu[i].reg[0x32] = made_before[i].reg[0x32] &= ~0x20000u;
            made_cpu[i].reg[0x39] = made_before[i].reg[0x39] = runs ? 7 : 0;
        }
        CHECK(!leave());
        for (unsigned i = 0; i < Cpus; ++i) CHECK(as_found(i, Ae) && !made_cpu[i].starts == !runs);
        CHECK(!back() && all_as_found());
        for (unsigned i = 0; i < Cpus; ++i) CHECK(!made_cpu[i].starts == !runs);
    }

    /* A machine without the extended registers, and one without the interrupt enable registers. */
    for (unsigned less = 0; less < 2; ++less) {
        machine(All);
        for (unsigned i = 0; i < Cpus; ++i) {
            if (less) made_cpu[i].reg[0x40] = 0x00040006; else made_cpu[i].reg[3] = 0x00050010;
            for (uint32_t r = 0x40; r < 0x58; ++r) if (!less && r != 0x48) made_cpu[i].reg[r] = made_before[i].reg[r] = 0;
            for (uint32_t r = 0x48; r < 0x50; ++r) made_cpu[i].reg[r] = made_before[i].reg[r] = made_resets ? ~0u : 0;
            for (uint32_t r = 0x50; r < 0x58; ++r) if (!less) made_cpu[i].reg[r] = made_before[i].reg[r] = 0x10000;
        }
        CHECK(!leave());
        for (unsigned i = 0; i < Cpus; ++i) CHECK(as_found(i, Ae));
        CHECK(!back() && all_as_found());
    }

    machine(All);
    CHECK(!ask_machine(Cpus));
    no_pool = 1;
    made_quiet = 0;
    said[0] = 0;
    CHECK(is(x2_leave(&services, &memory, ids, Cpus), REFUSAL) && !strcmp(said, STAYS "NO MEMORY\n") && none_written());
    CHECK(!back() && !said[0]);
#endif
}

int main(void)
{
    mp_services.GetNumberOfProcessors = how_many;
    mp_services.GetProcessorInfo = about;
    mp_services.StartupThisAP = run_one;
    mp_services.WhoAmI = who;
    services.LocateProtocol = locate;
    services.AllocatePool = pool_take;
    services.FreePool = pool_back;
    services.Stall = stall;
    services.CreateEvent = event_make;
    services.SetTimer = event_when;
    services.CheckEvent = event_ask;
    services.CloseEvent = event_close;
    timer_services.GetTimerPeriod = period_get;
    timer_services.SetTimerPeriod = period_set;

    CHECK(is(ask_modes(), "NOT ASKED")); /* in front of the question */
    questions();
    for (unsigned x2 = 0; x2 < 1u << Cpus; ++x2) { /* each mixture: no single processor stands for the others */
        char line[64];
        unsigned count = 0;
        for (unsigned i = 0; i < Cpus; ++i) count += x2 >> i & 1;
        CHECK(!ask(x2, Cpus)); /* a mixture alone is no reason for ask_processors() */
        CHECK(!strstr(said, "X2APIC"));
        const char *why = ask_modes();
        sprintf_s(line, sizeof line, "HV:IP:CPUS:X2APIC=%X\n", count);
        CHECK(count ? is(why, "X2APIC MODE WITHOUT IVRS") && strstr(said, line) : !why && !strstr(said, "X2APIC"));
    }

    /* The questions end early: the modes behind that place are not known, also if those before it are good. */
    machine(1u << (Cpus - 1));
    made_silent = Cpus - 1;
    CHECK(is(ask_machine(Cpus), "PROCESSOR NO ANSWER") && is(ask_modes(), "NOT ASKED"));
    CHECK(is(ask(0, Cpus - 1), "PROCESSORS NOT ALL HERE") && is(ask_modes(), "NOT ASKED"));
    CHECK(!ask(0, Cpus) && !ask_modes());

    for (made_resets = 0; made_resets < 2; ++made_resets) ways();

    if (failures) { printf("ip_ask_test: %d FAILED\n", failures); return 1; }
    printf("ip_ask_test: ok\n");
    return 0;
}
