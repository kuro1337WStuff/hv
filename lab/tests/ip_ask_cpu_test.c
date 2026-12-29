/** @file Host test of firmware/ip_ask_cpu.h on a machine made here: the lists of registers, the comparison and the
 * lines. The instructions of ip_ask_cpu.asm are C functions here, so this says nothing about that file;
 * ip_ask_cpu_asm_test.c runs some of it.
 *
 * The questions: no register is read twice, none that changes by itself is compared by value, none is written that is
 * not on the written list, and each write gives back what was read. Every processor is asked in both arms, behind the
 * entry only as a guest. Exactly what differs is named, and the sums agree with the lines. Which registers are not
 * compared by value is written down here a second time, for a wrong one on those lists hides its differences without a line.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /DHV_INPLACE=1 /DHV_FAULT_IP=0 /DHV_IP_ASK_CPU=1 /DHV_BUILD_DEBUG=0 /DHV_CFG_OPT=1
 *    /Ibuild\tools\edk2\MdePkg\Include /Ibuild\tools\edk2\MdePkg\Include\X64 lab\tests\ip_ask_cpu_test.c
 * and with /DHV_IP_ASK_CPU=2, the negative. */
#include <Uefi.h>
#include <Pi/PiMultiPhase.h>
#include <Protocol/MpService.h>
#include <intrin.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../../firmware/hv_config.h"
#include "../../firmware/ip_start_page.h"
void *__stdcall VirtualAlloc(void *at, size_t bytes, unsigned long type, unsigned long protect);

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); ++failures; } } while (0)
static int is(const char *got, const char *name) { return got && !strcmp(got, name); }

/* ---- the machine ---- */
enum { Cpus = 4, First = 1, Low = 0x8000, Block = 0x7654000 };
static unsigned made_now = First, made_cpus = Cpus;
static int made_behind, made_x2, made_svme;         /* the hypervisor runs; x2APIC mode; EFER.SVME before the entry */
static int made_guest[Cpus], made_inited[Cpus];     /* runs beneath it; has had an INIT */
static unsigned made_silent, made_dead, made_alone, made_stranger; /* CPU + 1 that: gives the firmware no answer; does
                                                     * not start; starts outside the hypervisor; meets an exception */
static uint32_t made_astray;                        /* this register answers otherwise behind the entry, */
static uint64_t made_astray_by;                     /* in these bits */
static uint64_t made_ticks, made_xcr0, made_cr4, made_dr[8];
static unsigned made_writes, made_outside;          /* WRMSRs; those that are not on the list or change a value */
static __declspec(align(4096)) uint32_t made_apic[0x400];
static char made_text[1 << 20];
static size_t text_at;
static void ip_out(const char *s)
{
    const size_t n = strlen(s);
    CHECK(text_at + n < sizeof made_text);
    memcpy(made_text + text_at, s, n + 1);
    text_at += n;
}
static void ip_field(const char *name, uint64_t value)
{
    char digits[17];
    snprintf(digits, sizeof digits, "%016llX", (unsigned long long)value);
    ip_out(name);
    ip_out(digits);
}
static int in(uint32_t x, uint32_t a, uint32_t b) { return x >= a && x <= b; }
/** Those that change by themselves; here they count. All of ip_q_moves once more, by a rule where a bank or a pair has one. */
static int counts(uint32_t msr)
{
    if (in(msr, 0x400, 0x47f)) return msr % 4 != 0;                             /* a bank: all but MCi_CTL */
    if (in(msr, 0xc0002000, 0xc00021ff)) return 0xff4e >> msr % 16 & 1;         /* a bank: all but CTL, CONFIG, IPID and 7 */
    if (in(msr, 0xc0010200, 0xc001020b) || in(msr, 0xc0010230, 0xc0010237) || in(msr, 0xc0010240, 0xc001025f))
        return msr & 1;                                                         /* a control, then its counter */
    if (in(msr, 0xc0011030, 0xc001103c)) return msr != 0xc001103a;              /* IBS: all but IBS_CTL */
    return msr == 0x10 || in(msr, 0xe7, 0xe8) || msr == 0x17a || in(msr, 0x1db, 0x1de) || in(msr, 0x809, 0x80a) ||
           in(msr, 0x810, 0x828) || msr == 0x839 || msr == 0xc8e || msr == 0x40000010 || msr == 0x40000020 ||
           in(msr, 0xc00000e7, 0xc00000e9) || msr == 0xc0000300 || in(msr, 0xc0000408, 0xc000040a) ||
           in(msr, 0xc0000420, 0xc0000423) || in(msr, 0xc0010004, 0xc0010007) || msr == 0xc0010061 || msr == 0xc0010063 ||
           msr == 0xc001011a || msr == 0xc00102b4 || in(msr, 0xc0010300, 0xc001031f) || msr == 0xc0010380 ||
           in(msr, 0xc0010382, 0xc0010386) || msr == 0xc0010392;
}
/** Those that an INIT sets anew: the local APIC's, EFER, FS.base, GS.base, IbsBufferEn. */
static int inited(uint32_t msr)
{
    return in(msr, 0x800, 0x8ff) || msr == 0xc0000080 || in(msr, 0xc0000100, 0xc0000101) || msr == 0xc0010390;
}
static int made_missing(uint32_t msr) { return in(msr, 0x800, 0x8ff) ? !made_x2 : msr % 7 == 5 && msr != 0xc0000080; }
static uint32_t made_rdmsr(uint32_t msr, uint64_t *value)
{
    const int after = made_inited[made_now];
    if (made_missing(msr)) return 13;
    *value = msr * UINT64_C(0x100000001) + made_now;
    if (msr == 0x1b) *value = (made_x2 ? 0xc00 : 0x800) | (uint64_t)made_apic;
    if (msr == 0xc0000080) *value = 0xd00 | (uint64_t)(made_svme && !made_behind) << 12;
    if (msr == 0xc0010114) *value = made_behind ? 0x18 : 8;
    if (after && (in(msr, 0x800, 0x8ff) || in(msr, 0xc0000100, 0xc0000101))) *value = 0;
    if (counts(msr)) *value = made_ticks += 3;
    if (made_behind && msr == made_astray) *value ^= made_astray_by;
    return 0;
}
static uint64_t made_readmsr(uint32_t msr) { uint64_t v = 0; CHECK(!made_rdmsr(msr, &v)); return v; }
static void made_message(uint32_t apic, uint32_t low);
static void made_writemsr(uint32_t msr, uint64_t v)
{
    CHECK(msr == 0x830 && made_x2);
    made_message((uint32_t)(v >> 32), (uint32_t)v);
}
static void made_cpuid(int r[4], uint32_t leaf)
{
    r[0] = r[1] = r[2] = r[3] = 0;
    if (leaf == 1) { r[1] = (int)made_now << 24; r[2] = 1 << 26; r[3] = 1 << 7; }
    if (leaf == 0x80000001u) r[2] = 1 << 12 | 1 << 2;
    if (leaf == 0x8000000au) r[3] = 1 << 2;
}
static uint64_t made_readdr(unsigned n) { return made_dr[n]; }
static void made_writedr(unsigned n, uint64_t v) { made_dr[n] = v; }
static const char *made_build(uint8_t *page, uint64_t base, uint64_t cr3, uint64_t entry, uint64_t argument);
#define IP_Q_CPUID(r, leaf) made_cpuid(r, leaf)
#define __readmsr made_readmsr
#define __writemsr made_writemsr
#define __readdr made_readdr
#define __writedr made_writedr
#define __readcr0() UINT64_C(0x80010033)
#define __readcr4() made_cr4
#define __writecr4(v) (void)(made_cr4 = (v))
#define _disable() (void)0
#define __writeeflags(v) (void)(v)
#define ip_start_build made_build
#include "../../firmware/ip_ask_cpu.h"

/* ---- in place of ip_ask_cpu.asm and ip_call.asm ---- */
volatile uint32_t ip_q_vector, ip_q_error, ip_q_db_count, ip_q_ints;
volatile uint64_t ip_q_cr2, ip_q_rip, ip_q_db_dr6, ip_q_db_rip;
const uint8_t ip_q_gates[512] = {0}, ip_q_int_ss[4] = {0}, ip_q_int_plain[4] = {0};
void ip_q_db_gate(void) { CHECK(0); }
void ip_q_int_gate(void) { CHECK(!"called"); }
void ip_q_nmi_gate(void) { CHECK(!"called, too"); }
void ip_q_enter(void) { CHECK(!"called by nobody"); }
static uint32_t fault(uint32_t vector, uint32_t error) { ip_q_vector = vector; ip_q_error = error; return vector; }
uint32_t ip_q_run(IpQWorld *w)
{
    if (made_stranger == made_now + 1) {
        ip_q_rip = 0x1234;
        (void)fault(18, 0);
        return 1;
    }
    made_cr4 = w->cr4;
    ip_q_questions(w);
    CHECK(made_cr4 == w->cr4);
    return 0;
}
uint32_t ip_q_rdmsr(uint32_t msr, uint64_t *value) { return made_rdmsr(msr, value) ? fault(13, 0) : 0; }
uint32_t ip_q_wrmsr(uint32_t msr, uint64_t value)
{
    uint64_t now = 0;
    ++made_writes;
    made_outside += !(in(msr, 0x174, 0x176) || in(msr, 0xc0000081, 0xc0000084) || in(msr, 0xc0000102, 0xc0000103)) ||
                    made_rdmsr(msr, &now) || now != value;
    return 0;
}
uint32_t ip_q_vmmcall(uint64_t rax, uint64_t rcx, uint64_t rdx, uint64_t *answer)
{
    if (rax == IP_CALL_KEY && made_guest[made_now]) {
        CHECK(rcx == IpCallAsk && rdx == IpAskBlock);
        *answer = Block;
        return 0;
    }
    return made_behind ? fault(6, 0) : 0; /* the hypervisor around us takes it */
}
static uint32_t svm(uint64_t page) { CHECK(page && !(page & 0xfff) && !(made_svme && !made_behind)); return fault(6, 0); }
uint32_t ip_q_vmrun(uint64_t page) { return svm(page); }
uint32_t ip_q_vmload(uint64_t page) { return svm(page); }
uint32_t ip_q_vmsave(uint64_t page) { return svm(page); }
uint32_t ip_q_clgi(uint64_t page) { return svm(page); }
uint32_t ip_q_invlpga(uint64_t page) { return svm(page); }
uint32_t ip_q_xgetbv(uint32_t index, uint64_t *value) { if (index) return fault(13, 0); *value = made_xcr0; return 0; }
uint32_t ip_q_xsetbv(uint32_t index, uint64_t value)
{
    if (index || !(value & 1) || value >> 63) return fault(13, 0);
    CHECK(value == made_xcr0);
    return 0;
}
uint32_t ip_q_dr4(uint64_t *value) { if (made_cr4 & 8) return fault(6, 0); *value = made_dr[6]; return 0; }
uint32_t ip_q_dr5(uint64_t *value) { if (made_cr4 & 8) return fault(6, 0); *value = made_dr[7]; return 0; }
uint32_t ip_q_to_dr6(uint64_t value) { if (value >> 32) return fault(13, 0); made_dr[6] = value | 0xffff07f0; return 0; }
uint32_t ip_q_to_dr7(uint64_t value)
{
    if (value >> 32) return fault(13, 0);
    CHECK(!(value & 0x20ff)); /* no breakpoint and not GD */
    made_dr[7] = value | 0x400;
    return 0;
}
uint32_t ip_q_nx(const uint64_t *page, uint64_t efer, uint64_t *value)
{
    (void)value;
    CHECK(efer >> 11 & 1);
    ip_q_cr2 = (uint64_t)page;
    return fault(14, 9);
}
void ip_q_break(const uint16_t *selector, uint32_t plain)
{
    CHECK(*selector == IpSelData && !((uint64_t)selector & 1));
    ip_q_db_count = ip_q_ints = 1;
    ip_q_db_dr6 = 0xffff0ff1;
    ip_q_db_rip = plain ? (uint64_t)ip_q_int_plain : (uint64_t)ip_q_int_gate;
}
static void store(uint64_t out[4], uint64_t full)
{
    out[0] = out[3] = UINT64_C(0xa5a5a5a5a5a50000) | (full & 0xffff);
    out[1] = (uint32_t)full;
    out[2] = full;
}
void ip_q_store(uint64_t out[12])
{
    store(out, __readcr0());
    store(out + 4, made_inited[made_now] ? 0 : 0x40);
    store(out + 8, 0);
}
void ip_q_tsc(uint64_t out[3]) { out[0] = made_ticks; out[1] = out[0] + 0x20; out[2] = out[1] + (made_behind ? 0x900 : 0x30); made_ticks = out[2]; }
uint64_t ip_call(uint64_t op, uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
    (void)b; (void)c; (void)d;
    CHECK(made_behind && op == IpCallAsk && a == IpAskBlock);
    return Block;
}

/* ---- the firmware ---- */
static const char *made_build(uint8_t *page, uint64_t base, uint64_t cr3, uint64_t entry, uint64_t argument)
{
    CHECK(page == (uint8_t *)Low && base == Low && cr3 == ip_q.world->cr3 && !(cr3 >> 32));
    CHECK(entry == (uint64_t)ip_q_enter && argument == (uint64_t)ip_q.world);
    return 0;
}
static unsigned made_inits, made_startups;
static void made_message(uint32_t apic, uint32_t low)
{
    CHECK(made_now == First && apic != First && apic < made_cpus && made_behind);
    if (low == 0x4500) { made_inited[apic] = 1; ++made_inits; return; }
    CHECK(low == (0x4600u | Low >> 12) && made_inited[apic]);
    ++made_startups;
    if (made_dead == apic + 1) return;
    CHECK(!ip_q.world->came); /* a second one only to one that did not come */
    made_now = apic;
    made_guest[apic] = made_alone != apic + 1;
    ip_q.world->came = 1;
    ip_q.world->status = ip_q_run(ip_q.world);
    ip_q.world->done = 1;
    made_now = First;
}
static EFI_STATUS EFIAPI stall(UINTN us)
{
    (void)us;
    const uint32_t low = made_apic[0x300 / 4];
    if (low) {
        CHECK(!made_x2);
        made_apic[0x300 / 4] = 0;
        made_message(made_apic[0x310 / 4] >> 24, low);
    }
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI pages(EFI_ALLOCATE_TYPE type, EFI_MEMORY_TYPE memory, UINTN many, EFI_PHYSICAL_ADDRESS *at)
{
    CHECK(type == AllocateMaxAddress && memory == EfiLoaderData);
    if (*at == 0xfffff) { CHECK(many == 1); *at = Low; return EFI_SUCCESS; }
    CHECK(*at == 0xffffffffu);
    for (uint64_t to = 0x10000000; to < 0xf0000000u; to += 0x1000000) {
        void *got = VirtualAlloc((void *)to, many << 12, 0x3000, 4);
        if (got) { memset(got, 0xa5, many << 12); *at = (uint64_t)got; return EFI_SUCCESS; }
    }
    return EFI_OUT_OF_RESOURCES;
}
static EFI_STATUS EFIAPI how_many(EFI_MP_SERVICES_PROTOCOL *mp, UINTN *all, UINTN *enabled)
{
    (void)mp;
    *all = *enabled = made_cpus;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI about(EFI_MP_SERVICES_PROTOCOL *mp, UINTN n, EFI_PROCESSOR_INFORMATION *info)
{
    (void)mp;
    info->ProcessorId = n;
    info->StatusFlag = PROCESSOR_ENABLED_BIT;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI who(EFI_MP_SERVICES_PROTOCOL *mp, UINTN *n) { (void)mp; *n = made_now; return EFI_SUCCESS; }
static EFI_STATUS EFIAPI run_one(EFI_MP_SERVICES_PROTOCOL *mp, EFI_AP_PROCEDURE what, UINTN n, EFI_EVENT event, UINTN limit,
                                 VOID *with, BOOLEAN *finished)
{
    (void)mp; (void)event; (void)limit; (void)finished;
    CHECK(made_now == First && n != First && n < made_cpus && !made_behind);
    if (made_silent == n + 1) return EFI_TIMEOUT;
    made_now = (unsigned)n;
    what(with);
    made_now = First;
    return EFI_SUCCESS;
}
static EFI_MP_SERVICES_PROTOCOL mp_services = {how_many, about, 0, run_one, 0, 0, who};
static EFI_STATUS EFIAPI locate(EFI_GUID *guid, VOID *registration, VOID **at)
{
    (void)guid; (void)registration;
    *at = &mp_services;
    return EFI_SUCCESS;
}
static EFI_BOOT_SERVICES services;

/* ---- the tests ---- */
/** How often `what` was printed. */
static unsigned lines(const char *what)
{
    unsigned n = 0;
    for (const char *at = made_text; (at = strstr(at, what)) != 0; at += strlen(what)) ++n;
    return n;
}
static void fresh(unsigned cpus, int x2)
{
    memset(&ip_q, 0, sizeof ip_q);
    memset(&ip_q_sum, 0, sizeof ip_q_sum);
    memset(made_guest, 0, sizeof made_guest);
    memset(made_inited, 0, sizeof made_inited);
    memset(made_apic, 0, sizeof made_apic);
    made_text[text_at = 0] = 0;
    made_cpus = cpus;
    made_x2 = x2;
    made_xcr0 = 7;
    made_now = First;
    made_behind = made_svme = 0;
    made_silent = made_dead = made_alone = made_stranger = 0;
    made_astray = 0;
    made_astray_by = 0x40;
    made_writes = made_outside = made_inits = made_startups = 0;
}
static const char *before(void) { return ip_q_before(&services, (uint64_t)made_text & ~UINT64_C(0xfff), 0x230000, made_cpus); }
static const char *behind(void) { made_behind = made_guest[First] = 1; return ip_q_behind(&services); }

static void lists(void)
{
    const uint32_t reads = ip_q_reads(), writes = ip_q_writes();
    unsigned seen40 = 0, seen4b = 0, kinds[4] = {0}, named[4] = {0};
    for (uint32_t i = 0; i < reads; ++i) {
        const uint32_t msr = ip_q_msr(ip_q_read, i);
        for (uint32_t k = i + 1; k < reads; ++k)
            if (ip_q_msr(ip_q_read, k) == msr) { printf("FAIL: read twice: %X\n", msr); ++failures; }
        seen40 += in(msr, 0x40000000, 0x400000ff);
        seen4b += in(msr, 0x4b564d00, 0x4b564d0f);
        const IpQHow how = ip_q_how(IpQNamed + i), want = counts(msr) ? IpQFault : inited(msr) ? IpQFirst : IpQValue;
        ++kinds[how];
        CHECK(msr != 0x400000f0);
        if (how != want) { printf("FAIL: MSR %X is of kind %d, not %d\n", msr, how, want); ++failures; }
    }
    CHECK(seen40 == 255 && seen4b == 16);
    /* the numbers that the reservations and the records name */
    if (kinds[IpQValue] != 679 || kinds[IpQFault] != 615 || kinds[IpQFirst] != 232 || kinds[IpQTold]) {
        printf("FAIL: kinds: value %u, fault %u, first %u, told %u\n", kinds[IpQValue], kinds[IpQFault], kinds[IpQFirst], kinds[IpQTold]);
        ++failures;
    }
    for (uint32_t n = 0; n < IpQNamed; ++n) ++named[ip_q_named[n].how];
    CHECK(named[IpQValue] == IpQNamed - 4 && !named[IpQFault] && named[IpQFirst] == 2 && named[IpQTold] == 2);
    CHECK(ip_q_how(IpQStr) == IpQFirst && ip_q_how(IpQSldt) == IpQFirst);
    CHECK(ip_q_how(IpQTscToMsr) == IpQTold && ip_q_how(IpQTscFromMsr) == IpQTold);
    /* each entry of the other lists is about a register that is read, or it is a slip of the pen */
    for (uint32_t i = 0; i < ip_q_count(ip_q_inits, IP_Q_MANY(ip_q_inits)); ++i) {
        const uint32_t msr = ip_q_msr(ip_q_inits, i);
        if (!ip_q_listed(ip_q_read, IP_Q_MANY(ip_q_read), msr)) { printf("FAIL: not read: %X\n", msr); ++failures; }
    }
    for (uint32_t i = 0; i < ip_q_count(ip_q_moves, IP_Q_MANY(ip_q_moves)); ++i) {
        const uint32_t msr = ip_q_msr(ip_q_moves, i);
        if (!ip_q_listed(ip_q_read, IP_Q_MANY(ip_q_read), msr)) { printf("FAIL: not read: %X\n", msr); ++failures; }
    }
    for (uint32_t i = 0; i < writes; ++i) {
        const uint32_t msr = ip_q_msr(ip_q_written, i);
        CHECK(ip_q_listed(ip_q_read, IP_Q_MANY(ip_q_read), msr) && !ip_q_listed(ip_q_moves, IP_Q_MANY(ip_q_moves), msr));
        CHECK(ip_q_register(IpQNamed + reads + i) == msr);
    }
    CHECK(writes == 9 && ip_q_all() == IpQNamed + reads + 9);
    CHECK(ip_q_register(IpQNamed) == 0x10 && ip_q_register(IpQNamed + reads - 1) == 0xc001109a);
    for (uint32_t n = 0; n < IpQNamed; ++n) {
        CHECK(ip_q_named[n].name && ip_q_named[n].name[0]);
        for (uint32_t k = 0; k < n; ++k) CHECK(strcmp(ip_q_named[k].name, ip_q_named[n].name));
    }
}
static void comparison(void)
{
    const IpQAnswer a = {5, 0, 0}, value = {6, 0, 0}, vector = {5, 0, 13}, error = {5, 1, 0};
    CHECK(ip_q_same(IpQValue, 1, &a, &a) && ip_q_same(IpQValue, 0, &a, &a));
    CHECK(!ip_q_same(IpQValue, 1, &a, &value) && !ip_q_same(IpQValue, 0, &a, &value));
    CHECK(ip_q_same(IpQFault, 1, &a, &value) && !ip_q_same(IpQFault, 1, &a, &vector) && !ip_q_same(IpQFault, 1, &a, &error));
    CHECK(!ip_q_same(IpQFirst, 1, &a, &value) && ip_q_same(IpQFirst, 0, &a, &value) && !ip_q_same(IpQFirst, 0, &a, &vector));
}
/** How many values arrive on processor `cpu` and are not compared: of the registers that the machine has, and STR and SLDT. */
static unsigned unseen(unsigned cpu)
{
    unsigned n = cpu ? 2 : 0;
    for (uint32_t i = 0; i < ip_q_reads(); ++i) {
        const IpQHow how = ip_q_how(IpQNamed + i);
        n += !made_missing(ip_q_msr(ip_q_read, i)) && (how == IpQFault || (cpu && how == IpQFirst));
    }
    return n;
}
/** The tables map what is used to itself, with one NX bit. */
static void tables(void)
{
    const uint64_t *root = (const uint64_t *)ip_q.world->cr3;
    unsigned leaves = 0, nx = 0;
    for (unsigned a = 0; a < 512; ++a) for (unsigned b = 0; b < 512 && root[a]; ++b) {
        const uint64_t *two = (const uint64_t *)(root[a] & ~UINT64_C(0xfff));
        for (unsigned c = 0; c < 512 && two[b]; ++c) {
            const uint64_t *three = (const uint64_t *)(two[b] & ~UINT64_C(0xfff));
            for (unsigned d = 0; d < 512 && three[c]; ++d) {
                const uint64_t leaf = ((const uint64_t *)(three[c] & ~UINT64_C(0xfff)))[d];
                const uint64_t at = (uint64_t)a << 39 | (uint64_t)b << 30 | (uint64_t)c << 21 | (uint64_t)d << 12;
                if (!leaf) continue;
                ++leaves;
                CHECK((leaf & ~(UINT64_C(1) << 63)) == (at | 3));
                if (leaf >> 63) { ++nx; CHECK(at == (uint64_t)ip_q.world->nx); }
            }
        }
    }
    CHECK(nx == 1 && leaves > 0x230 + 2 + 8);
}
/** A whole run: only VM_CR and VMMCALL differ, and with the negative DR0 of the first processor. */
static void whole(unsigned cpus, int x2)
{
    char want[320];
    unsigned uncompared = 0;
    const unsigned extra = HV_IP_ASK_CPU == 2;
    const uint64_t all = ip_q_all();
    fresh(cpus, x2);
    CHECK(!before());
    tables();
    CHECK(lines("HV:IP:ASK:LIST:NAMED=") == 1 && lines("HV:IP:ASK:NOT:INVD\r\n") == 1 && lines("HV:IP:ASK:NOT:SKINIT\r\n") == 1);
    CHECK(is(behind(), "ASK DONE"));
    CHECK(made_inits == cpus - 1 && made_startups == cpus - 1);
    CHECK(made_writes && !made_outside);
    CHECK(lines("HV:IP:ASK:DIFFERS:") == 2 * cpus + extra);
    CHECK(lines(":DR0:BEFORE:VECTOR=0000000000000000:ERROR=0000000000000000:VALUE=0000123456789ABC:AFTER:VECTOR=0000000000000000:"
                "ERROR=0000000000000000:VALUE=0000123456789ABD\r\n") == extra);
    for (unsigned i = 0; i < cpus; ++i) {
        snprintf(want, sizeof want, "HV:IP:ASK:DIFFERS:CPU=%016X:MSR=00000000C0010114:BEFORE:VECTOR=%016X:ERROR=%016X:VALUE=%016X"
                 ":AFTER:VECTOR=%016X:ERROR=%016X:VALUE=%016X\r\n", i, 0, 0, 8, 0, 0, 0x18);
        CHECK(lines(want) == 1);
        snprintf(want, sizeof want, "HV:IP:ASK:DIFFERS:CPU=%016X:VMMCALL:BEFORE:VECTOR=%016X:ERROR=%016X:VALUE=%016X"
                 ":AFTER:VECTOR=%016X:", i, 0, 0, 0, 6);
        CHECK(lines(want) == 1);
        const unsigned differ = 2 + (i ? 0 : extra), not = unseen(i);
        CHECK(not > (i ? 300u : 200u));
        uncompared += not;
        snprintf(want, sizeof want, "HV:IP:ASK:CPU=%016X:APIC=%016X:QUESTIONS=%016llX:EQUAL=%016llX:UNCOMPARED=%016X:DIFFERENT=%016X"
                 ":ABSENT=%016X:TOLD=%016X\r\n", i, !i ? First : i <= First ? i - 1 : i, all, all - differ - 2 - not, not, differ, 0, 2);
        if (!(x2 && !i)) CHECK(lines(want) == 1); /* there the number is MSR 802h, which is made up */
    }
    snprintf(want, sizeof want, "HV:IP:ASK:END:CPUS=%016X:QUESTIONS=%016llX:EQUAL=%016llX:UNCOMPARED=%016X:DIFFERENT=%016X"
             ":ABSENT=%016X:TOLD=%016X\r\n", cpus, cpus * all, cpus * (all - 4) - extra - uncompared, uncompared, 2 * cpus + extra, 0, 2 * cpus);
    CHECK(lines(want) == 1);
    CHECK(lines("HV:IP:ASK:SAW:CPU=0000000000000000:NX:READ:VECTOR=000000000000000E:ERROR=0000000000000009:VALUE=0000000000000000\r\n") == 1);
    CHECK(lines("HV:IP:ASK:SAW:CPU=0000000000000000:DB:MOVSS:WHERE:VECTOR=0000000000000000:ERROR=0000000000000000:VALUE=0000000000000001\r\n") == 1);
    CHECK(lines("HV:IP:ASK:SAW:CPU=0000000000000000:SMSW:FORMS:VECTOR=0000000000000000:ERROR=0000000000000000:VALUE=000000000000000F\r\n") == 1);
    CHECK(lines("HV:IP:ASK:TOLD:") == 2 * cpus);
    CHECK(lines("HV:IP:ASK:TOLD:CPU=0000000000000000:TSC:FROM:MSR:BEFORE=0000000000000030:AFTER=0000000000000900\r\n") == 1);
}
static void others(void)
{
    const unsigned extra = HV_IP_ASK_CPU == 2;
    /* another register that answers otherwise is named; one that counts is not */
    fresh(1, 0);
    made_astray = 0xc0000081;
    CHECK(!before() && is(behind(), "ASK DONE"));
    CHECK(lines("HV:IP:ASK:DIFFERS:") == 4 + extra && lines(":MSR=00000000C0000081:BEFORE") == 2 && lines(":WRITE:MSR=00000000C0000081:BEFORE") == 1);
    /* in the upper half, on every processor */
    fresh(4, 0);
    made_astray = 0xc0000082;
    made_astray_by = UINT64_C(1) << 63;
    CHECK(!before() && is(behind(), "ASK DONE"));
    CHECK(lines("HV:IP:ASK:DIFFERS:") == 4 * 4 + extra && lines(":MSR=00000000C0000082:BEFORE") == 2 * 4);
    /* with SVME set the instructions are not executed: the vector says so, and it differs from an answer */
    fresh(1, 0);
    made_svme = 1;
    CHECK(!before() && is(behind(), "ASK DONE"));
    CHECK(lines(":CLGI:BEFORE:VECTOR=00000000000000FF:") == 1 && lines(":VMRUN:BEFORE:VECTOR=00000000000000FF:") == 1);
    fresh(4, 0);
    made_silent = 3;
    CHECK(is(before(), "PROCESSOR NO ANSWER"));
    fresh(4, 0);
    made_stranger = 3;
    CHECK(is(before(), "ASK EXCEPTION"));
    CHECK(lines(":BEHIND=0000000000000000:AT=0000000000000000:VECTOR=0000000000000012:ERROR=0000000000000000:RIP=0000000000001234\r\n") == 1);
    fresh(4, 0);
    CHECK(!before());
    made_dead = 3;
    CHECK(is(behind(), "ASK NO START") && made_startups == 3 && !lines("HV:IP:ASK:END:"));
    fresh(4, 0);
    CHECK(!before());
    made_alone = 3;
    CHECK(is(behind(), "ASK NOT A GUEST") && !lines("HV:IP:ASK:END:"));
    /* the MADT and the firmware do not agree about the processors */
    fresh(4, 0);
    CHECK(is(ip_q_before(&services, 0x100000, 0x1000, 3), "ASK PROCESSORS"));
}

int main(void)
{
    services.AllocatePages = pages;
    services.LocateProtocol = locate;
    services.Stall = stall;
    lists();
    comparison();
    whole(1, 0);
    whole(4, 0);
    whole(4, 1);
    others();
    if (failures) printf("%d failure(s)\n", failures);
    else printf("OK: ip_ask_cpu, %u questions\n", ip_q_all());
    return failures != 0;
}
