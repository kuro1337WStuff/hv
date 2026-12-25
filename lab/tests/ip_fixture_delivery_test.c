/** @file Host test of firmware/ip_fixture_delivery.h: the chains are walked by the frames that
 * their handler expects, the blocks do not touch, the descriptors say DPL 3 and the right mode,
 * and the verdict finds one event too many and one too few. What the instructions do only a
 * machine shows. Bits are from AMD APM vol. 2, 24593 Rev. 3.46, physical pp. 515 and 561-566.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC [/DHV_IP_SCREEN=1] lab\tests\ip_fixture_delivery_test.c */
#include <stdio.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#include "../../firmware/ip_fixture_delivery.h"

#define CHECK(e) do { if (!(e)) { printf("line %d: failed: %s\n", __LINE__, #e); return 1; } } while (0)
static int is(const char *got, const char *want) { return got && want && !strcmp(got, want); }

/** Follow each chain from its start: the instruction is there DlChain times, and INT DlEnd is
 * where the last frame returns to. */
static int check_chains(void)
{
    static uint8_t page[DlCpuBytes];
    CHECK((size_t)DlKinds * DlChainAt <= sizeof page);
    dl_chains(page);
    for (unsigned k = 0; k < DlKinds; ++k) {
        const DlKind *kind = &dl_kind[k];
        const uint64_t start = (uint64_t)k * DlChainAt;
        uint64_t rip = start;
        CHECK(DlChain * kind->len + 2 <= DlChainAt && kind->len && kind->len <= sizeof kind->bytes);
        for (uint32_t n = 1; n <= DlChain; ++n) {
            CHECK(!memcmp(page + rip, kind->bytes, kind->len));
            CHECK(dl_rip(kind, start, n) == (kind->behind ? rip + kind->len : rip));
            rip += kind->len;
        }
        CHECK(page[rip] == 0xcd && page[rip + 1] == DlEnd);
    }
    return 0;
}

static const DlKind *kind_of(const char *name)
{
    const DlKind *found = 0;
    for (unsigned k = 0; k < DlKinds; ++k)
        if (!strcmp(dl_kind[k].name, name)) { if (found) return 0; found = &dl_kind[k]; }
    return found;
}

/** INTO only where it exists, INT n with the vector of its gate, STI only at CPL 0. */
static int check_kinds(void)
{
    static const char *const all[] = {"INTN", "INT3", "INT1", "INTO", "UD", "STEP", "SHADOW", "INTN:TF", "INT3:TF", "INTN:RF"};
    CHECK(DlKinds == sizeof all / sizeof all[0]);
    for (unsigned k = 0; k < DlKinds; ++k) CHECK(kind_of(all[k]));
    CHECK(kind_of("INTN") == dl_kind); /* where the negative images stop */
#if HV_IP_SCREEN
    CHECK(kind_of("INT1") == &dl_kind[DlKinds - 1]);
#else
    CHECK(kind_of("INT1") == &dl_kind[2]);
#endif
    for (unsigned k = 0; k < DlKinds; ++k) {
        const DlKind *kind = &dl_kind[k];
        CHECK(kind->places && !(kind->places >> DlPlaces));
        if (kind->bytes[0] == 0xcd) CHECK(kind->bytes[1] == kind->vector);
        if (kind->bytes[0] == 0xce) CHECK(kind->places == 1 << DlCompat && kind->flags & 0x800);
        if (kind->bytes[0] == 0xfa || kind->bytes[0] == 0xfb) CHECK(kind->places == 1 << DlKernel);
        /* The way of ip_event.h: a fault and a #DB go back, the instructions run again. */
        CHECK(kind->inject == (kind->bytes[0] == 0x0f || kind->bytes[0] == 0x90));
        CHECK(!(kind->flags & 0x200)); /* nothing else arrives while a chain runs */
        /* What a name promises is set. STEP is the NOP: there TF is the event itself. */
        CHECK(!!strstr(kind->name, ":TF") == (kind->flags == 0x100 && kind->bytes[0] != 0x90));
        CHECK(!!strstr(kind->name, ":RF") == (kind->flags == 0x10000));
    }
    return 0;
}

static int check_frames(void)
{
    const DlKind *step = kind_of("STEP");
    uint64_t f[5];
    CHECK(step);
    dl_enter_frame(f, step, DlKernel, 0x1000, 0x9000);
    CHECK(f[0] == 0x1000 && f[1] == 0x18 && f[2] == 0x102 && f[3] == 0x9000 && f[4] == 0x10);
    dl_enter_frame(f, step, DlCompat, 0x1000, 0x9000);
    CHECK((f[1] & 3) == 3 && (f[4] & 3) == 3 && f[1] != DlSelCode);
    dl_enter_frame(f, step, DlUser, 0x1000, 0x9000);
    CHECK((f[1] & 3) == 3 && (f[4] & 3) == 3);
    CHECK(dl_frame_same(step, f[1], 0x102, 0x9000, f[4], f));
    CHECK(dl_frame_same(step, f[1], 0x10302, 0x9000, f[4], f)); /* RF and IF are not judged */
    CHECK(!dl_frame_same(step, f[1], 0x002, 0x9000, f[4], f));  /* TF is */
    CHECK(!dl_frame_same(step, 0x18, 0x102, 0x9000, f[4], f));
    CHECK(!dl_frame_same(step, f[1], 0x102, 0x8ff8, f[4], f));
    CHECK(!dl_frame_same(step, f[1], 0x102, 0x9000, 0x10, f));
    return 0;
}

static int check_verdict(void)
{
    CHECK(!dl_verdict(DlChain, 0));
    CHECK(is(dl_verdict(DlChain - 1, 0), "DELIVERY LOST") && is(dl_verdict(DlChain - 1, 5), "DELIVERY LOST"));
    CHECK(is(dl_verdict(DlChain + 1, 0), "DELIVERY TWICE") && is(dl_verdict(DlChain + 1, 5), "DELIVERY TWICE"));
    CHECK(is(dl_verdict(DlChain, 1), "DELIVERY FRAME"));
    return 0;
}

#if HV_IP_SCREEN
/** The two sentences behind a failed INT1. The first one clears the other kinds, so it must not come while
 * one of them can still fail; the second one is for an INT1 that is missing, not for any other failure of it. */
static int check_says(void)
{
    const uint32_t last = DlKinds - 1;
    const char *cleared = dl_fail_says(last, 1, DlChain - 1, 1, 0), *known = dl_fail_says(last, 1, DlChain - 1, 1, 1);
    CHECK(DlKinds - 1 == 9 && cleared && strstr(cleared, "THE OTHER 9 KINDS") && strstr(cleared, "ONLY INT1 FAILED"));
    CHECK(known && strstr(known, "A LOST INT1") && !dl_fail_says(last, 1, DlChain - 1, 1, 2));
    CHECK(dl_fail_says(last, 1, 0, 1, 1) == known); /* none of the chain arrived */
    for (unsigned line = 0; line < 3; ++line) {
        for (uint32_t kind = 0; kind < last; ++kind) CHECK(!dl_fail_says(kind, 1, DlChain - 1, dl_kind[kind].vector, line));
        CHECK(!dl_fail_says(last, 0, DlChain - 1, 1, line)); /* a processor is not through with the others */
    }
    /* A wrong frame, one too many, and another event in its place: INT1 failed, but it was not lost. */
    static const struct { uint32_t count; uint64_t vector; } other[] = {{DlChain, 1}, {DlChain + 1, 1}, {DlChain - 1, 13}};
    for (unsigned i = 0; i < sizeof other / sizeof other[0]; ++i) {
        CHECK(dl_fail_says(last, 1, other[i].count, other[i].vector, 0) == cleared);
        CHECK(!dl_fail_says(last, 1, other[i].count, other[i].vector, 1));
    }
    return 0;
}
#endif

/** Any stack address of a block leads to its start, and block 1 begins behind the chains. */
static int check_memory(void)
{
    for (uint64_t memory = 0x100000; memory < 0x110000; memory += 0x1000)
        for (uint32_t cpus = 2; cpus <= 255; cpus += 253) {
            CHECK(dl_block(memory, 0) >= memory && !(dl_block(memory, 0) & (DlCpuBytes - 1)));
            CHECK(dl_block(memory, cpus + 1) <= memory + sg_memory_bytes(cpus));
            for (uint32_t i = 1; i <= cpus; ++i) CHECK(dl_block(memory, i) == dl_block(memory, i - 1) + DlCpuBytes);
        }
    CHECK(!((DlIdtAt | DlStackAt | DlOtherAt | DlMainAt) & 0xfff));
    CHECK(DlIdtAt + IpIdtBytes <= DlStackAt && DlStackAt + 0x1000 <= DlOtherAt && DlOtherAt + 0x1000 <= DlMainAt);
    return 0;
}

static int check_descriptors(void)
{
    static uint64_t gdt[DlGdtBytes / 8], own[IpGdtBytes / 8], idt[IpIdtBytes / 8];
    dl_gdt_build(gdt, UINT64_C(0x12345678));
    ip_gdt_build(own, UINT64_C(0x12345678));
    CHECK(!memcmp(gdt, own, sizeof own) && (DlSelData & ~7) >= IpGdtBytes);
    static const struct { unsigned selector, code, l, d; } row[] = {
        {DlSelData, 0, 0, 1}, {DlSelCode, 1, 1, 0}, {DlSelCompat, 1, 0, 1}};
    for (unsigned i = 0; i < 3; ++i) {
        const uint64_t d = gdt[row[i].selector >> 3];
        CHECK((row[i].selector | 7) < DlGdtBytes);
        CHECK((d >> 47 & 1) && (d >> 45 & 3) == 3 && (d >> 44 & 1)); /* P, DPL, no system segment */
        CHECK((d >> 43 & 1) == row[i].code && (d >> 41 & 1));        /* writable, or readable */
        CHECK((d >> 53 & 1) == row[i].l && (d >> 54 & 1) == row[i].d);
        CHECK((d & 0xffff) == 0xffff && (d >> 48 & 0xf) == 0xf && (d >> 55 & 1));
    }
    dl_idt_gate(idt, DlVector, UINT64_C(0x1122334455667788), 1);
    CHECK(idt[2 * DlVector] == UINT64_C(0x5566ee0100187788) && idt[2 * DlVector + 1] == 0x11223344);
    return 0;
}

int main(void)
{
    if (check_chains() || check_kinds() || check_frames() || check_verdict() || check_memory() || check_descriptors()) return 1;
#if HV_IP_SCREEN
    if (check_says()) return 1;
#endif
    puts("ip_fixture_delivery: chains, frames, blocks, descriptors, verdict");
    return 0;
}
