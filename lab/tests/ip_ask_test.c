/** @file Host test of ask_processors() and ask_modes() in firmware/ip_ask.h on a machine made here, whose firmware runs
 * its processors one after the other: a processor in x2APIC mode is found wherever it is, an answer that is not
 * complete is no "yes", and nothing is written.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /DHV_INPLACE=1 /DHV_FAULT_IP=0 /DHV_WIRE=0 /DHV_IP_IOMMU=4 /DHV_BUILD_DEBUG=0
 *    /DHV_CFG_OPT=1 /Ibuild\tools\edk2\MdePkg\Include /Ibuild\tools\edk2\MdePkg\Include\X64 lab\tests\ip_ask_test.c */
#include <Uefi.h>
#include <Pi/PiMultiPhase.h>
#include <Protocol/MpService.h>
#include <intrin.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#pragma warning(disable : 4505) /* the questions about devices, registers and volumes are not called here */

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); ++failures; } } while (0)
static int is(const char *got, const char *name) { return got && !strcmp(got, name); }

/* ---- the processors ---- */
enum { Cpus = 4, First = 1 }; /* First: the number that the firmware gives to the processor this runs on */
static struct { uint32_t id; uint64_t base; } made_cpu[Cpus];
static unsigned made_now = First, made_silent = Cpus; /* the one that runs; the one that gives no answer */
static uint64_t made_ticks;
#define __rdtsc() (made_ticks += 100)
static uint64_t msr_of(uint32_t msr)
{
    switch (msr) {
    case 0x1b: return made_cpu[made_now].base;
    case 0xfe: return 0x508;
    case 0x277: return 0x0007040600070406;
    case 0xc0000080u: return 0x500;
    case 0xc0010015u: return 1;
    default: return 0;
    }
}
#define __readmsr(msr) msr_of(msr)
int ip_msr_read(uint32_t msr, uint64_t *value) { *value = msr_of(msr); return 0; }
int ip_msr_write(uint32_t msr, uint64_t value) { (void)msr; (void)value; CHECK(!"an MSR is written"); return 1; }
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
static const char *probe_begin(Probe *p) { p->flags = 0; return 0; }
static void probe_end(const Probe *p) { (void)p; }
static const uint8_t *acpi_at(void *ctx, uint64_t pa, uint32_t len) { (void)ctx; (void)pa; (void)len; return 0; }
#include "../../firmware/ip_ask.h"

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
    CHECK(made_now == First && n != First && n < Cpus);
    if (n == made_silent) return EFI_TIMEOUT;
    made_now = (unsigned)n;
    what(with);
    made_now = First;
    return EFI_SUCCESS;
}
static EFI_MP_SERVICES_PROTOCOL mp_services;
static EFI_STATUS EFIAPI locate(EFI_GUID *guid, VOID *registration, VOID **at)
{
    (void)guid; (void)registration;
    *at = &mp_services;
    return EFI_SUCCESS;
}
static EFI_BOOT_SERVICES services;

/** Ask a machine whose processor i is in x2APIC mode where bit i of `x2` is set.
 * @param named how many of its processors the MADT names. */
static const char *ask(unsigned x2, uint32_t named)
{
    static IpMapCpu memory;
    uint32_t ids[Cpus];
    for (unsigned i = 0; i < Cpus; ++i) {
        made_cpu[i].id = ids[i] = 2 * i;
        made_cpu[i].base = 0xfee00800u | (i == First ? 0x100u : 0) | (x2 >> i & 1 ? 0x400u : 0); /* AE; BSC; EXTD */
    }
    said[0] = 0;
    ip_map_cpu_init(&memory, 1u << 12, 0x3030, 0, msr_of(0x277));
    return ask_processors(&services, &memory, ids, named, 1);
}

int main(void)
{
    mp_services.GetNumberOfProcessors = how_many;
    mp_services.GetProcessorInfo = about;
    mp_services.StartupThisAP = run_one;
    mp_services.WhoAmI = who;
    services.LocateProtocol = locate;

    CHECK(is(ask_modes(), "NOT ASKED")); /* in front of the question */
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
    made_silent = Cpus - 1;
    CHECK(is(ask(1u << made_silent, Cpus), "PROCESSOR NO ANSWER") && is(ask_modes(), "NOT ASKED"));
    made_silent = Cpus;
    CHECK(is(ask(0, Cpus - 1), "PROCESSORS NOT ALL HERE") && is(ask_modes(), "NOT ASKED"));
    CHECK(!ask(0, Cpus) && !ask_modes());

    if (failures) { printf("ip_ask_test: %d FAILED\n", failures); return 1; }
    printf("ip_ask_test: ok\n");
    return 0;
}
