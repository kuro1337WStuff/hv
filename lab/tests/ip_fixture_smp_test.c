/** @file Host test of firmware/ip_fixture_smp.h: the message forms against the ICR of AMD
 * APM vol. 2, 24593 Rev. 3.46, physical pp. 1136-1138, and against the hypervisor's own
 * reading of them (ip_smp.h); the numbering of the processors; the verdicts; the memory; the
 * MTRR pair; a line. What the guest does with them only a machine shows.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_fixture_smp_test.c */
#include <stdio.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#include "../../firmware/ip_smp.h"
#include "../../firmware/ip_fixture_smp.h"

#define CHECK(e) do { if (!(e)) { printf("line %d: failed: %s\n", __LINE__, #e); return 1; } } while (0)

static int is(const char *got, const char *want) { return got && !strcmp(got, want); }

static int check_forms(void)
{
    IpSmpMessage m;
    CHECK(sg_icr(SgFixed, 0, 0x41) == 0x4041 && sg_icr(SgFixed, 1, 0x41) == 0xc4041);
    CHECK(sg_icr(SgNmi, 0, 0) == 0x4400 && sg_icr(SgNmi, 1, 0) == 0xc4400);
    CHECK(sg_icr(SgInit, 0, 0) == 0x4500 && sg_icr(SgInit, 1, 0) == 0xc4500);
    CHECK(sg_icr(SgStartup, 0, 0x9f) == 0x469f && sg_icr(SgStartup, 1, 0x9f) == 0xc469f);
    CHECK(sg_icr(SgFixed, 0, 0x141) == 0x4041);
    /* The hypervisor takes each for what it is, sent from 3 to 5 and to all but 3. */
    for (int x2 = 0; x2 < 2; ++x2)
        for (int all = 0; all < 2; ++all) {
            CHECK(!ip_smp_parse(sg_icr(SgNmi, all, 0), 5, x2, 3, &m) && m.kind == IpSmpNmi);
            CHECK(ip_smp_addressed(&m, 5, 3) == IpSmpYes && ip_smp_addressed(&m, 3, 3) == IpSmpNo);
            CHECK(ip_smp_addressed(&m, 6, 3) == (all ? IpSmpYes : IpSmpNo));
            CHECK(!ip_smp_parse(sg_icr(SgInit, all, 0), 5, x2, 3, &m) && m.kind == IpSmpInit);
            CHECK(!ip_smp_parse(sg_icr(SgStartup, all, 0x9f), 5, x2, 3, &m) && m.kind == IpSmpStartup && (m.low & 0xff) == 0x9f);
            CHECK(!ip_smp_parse(sg_icr(SgFixed, all, 0x41), 5, x2, 3, &m) && m.kind == IpSmpOther);
        }
    return 0;
}

/** In one window no two senders share a vector, and none meets the timer's, an exception's
 * or the spurious one. */
static int check_vectors(void)
{
    CHECK(sg_windows(1) == 1 && sg_windows(SgWindow) == 1 && sg_windows(SgWindow + 1) == 2 && sg_windows(255) == 2);
    for (uint32_t cpus = 1; cpus < 256; ++cpus) {
        unsigned sends = 0;
        for (uint32_t w = 0; w < sg_windows(cpus); ++w) {
            uint8_t used[256] = {0};
            for (uint32_t i = 0; i < cpus; ++i) {
                if (!sg_sends(i, w)) continue;
                const uint32_t vector = SgFirst + sg_slot(i);
                CHECK(vector >= 32 && vector < 256 && vector != SgTimer && vector != SgSpurious && !used[vector]);
                used[vector] = 1;
                ++sends;
            }
        }
        CHECK(sends == cpus);
    }
    /* Both ends of the first, the third and the last register, from the tables of pp. 1142-1143. */
    static const struct { uint32_t vector, irr, isr; } at[] = {
        {16, 0x200, 0x100}, {31, 0x200, 0x100}, {64, 0x220, 0x120}, {95, 0x220, 0x120}, {224, 0x270, 0x170}, {255, 0x270, 0x170}};
    for (unsigned i = 0; i < sizeof at / sizeof *at; ++i)
        CHECK(sg_irr_at(at[i].vector) == at[i].irr && sg_isr_at(at[i].vector) == at[i].isr);
    return 0;
}

static int check_verdicts(void)
{
    CHECK(!sg_fixed_verdict(0, 0) && !sg_fixed_verdict(7, 7));
    CHECK(is(sg_fixed_verdict(6, 7), "SMP MESSAGE LOST") && is(sg_fixed_verdict(8, 7), "SMP MESSAGE TWICE"));
    CHECK(!sg_nmi_verdict(0, 0) && !sg_nmi_verdict(1, 1) && !sg_nmi_verdict(1, 7) && !sg_nmi_verdict(7, 7));
    CHECK(is(sg_nmi_verdict(0, 1), "SMP NMI LOST") && is(sg_nmi_verdict(8, 7), "SMP NMI TWICE"));
    CHECK(is(sg_nmi_verdict(1, 0), "SMP NMI TWICE"));
    return 0;
}

static int check_numbers(void)
{
    static uint32_t all[256];
    const uint32_t ids[4] = {8, 0, 254, 2}, twice[3] = {1, 4, 1}, high[2] = {0, 255}, wide[2] = {0, 256};
    uint8_t index[256], id[256];
    CHECK(sg_number(ids, 4, 254, index, id));
    CHECK(index[254] == 0 && index[8] == 1 && index[0] == 2 && index[2] == 3);
    CHECK(id[0] == 254 && id[1] == 8 && id[2] == 0 && id[3] == 2);
    for (unsigned i = 0; i < 256; ++i) if (i != 0 && i != 2 && i != 8 && i != 254) CHECK(index[i] == 0xff);
    CHECK(sg_number(ids, 1, 8, index, id) && index[8] == 0 && index[0] == 0xff);
    CHECK(!sg_number(ids, 4, 1, index, id)); /* the caller is not there */
    CHECK(!sg_number(twice, 3, 4, index, id) && !sg_number(twice, 3, 1, index, id));
    CHECK(!sg_number(high, 2, 0, index, id) && !sg_number(wide, 2, 0, index, id));
    CHECK(!sg_number(ids, 0, 8, index, id));
    for (unsigned i = 0; i < 256; ++i) all[i] = i;
    CHECK(sg_number(all, 255, 100, index, id) && index[100] == 0 && index[0] == 1 && index[254] == 254);
    CHECK(!sg_number(all, 256, 100, index, id));
    return 0;
}

static int check_memory(void)
{
    CHECK(sg_cpu_at(0x100000, 0) == 0x101000 && sg_cpu_at(0x100000, 1) == 0x101000 + SgCpuBytes);
    for (uint32_t cpus = 1; cpus < 256; ++cpus) {
        CHECK(sg_memory_bytes(cpus) >= sg_cpu_at(0, cpus - 1) + SgCpuBytes + SgSharedPages * 0x1000);
        CHECK(!(sg_memory_bytes(cpus) & 0xfff));
        /* The regions are aligned, behind the shared pages and inside, wherever it begins. */
        for (uint64_t at = 0x40000000; at < 0x40400000; at += 0x1000) {
            const uint64_t first = sg_region_at(at, cpus, 0), last = sg_region_at(at, cpus, SgRegions - 1);
            CHECK(!(first % SgRegionBytes) && first >= sg_cpu_at(at, cpus) + SgSharedPages * 0x1000);
            CHECK(last == first + (uint64_t)(SgRegions - 1) * SgRegionBytes);
            CHECK(last + SgRegionBytes <= at + sg_memory_bytes(cpus));
        }
    }
    return 0;
}

/** Pairs 0 and 2 are in use, 1 and 3 free: one page of the region becomes WT and nothing else
 * changes. */
static int check_mtrr(void)
{
    enum { Region = 0x40000000 };
    StockMtrr m;
    uint32_t pair = 9;
    uint64_t base = 0, mask = 0;
    memset(&m, 0, sizeof m);
    m.enabled = 1; m.default_type = StockMtrrWb; m.phys_bits = 45; m.count = 4;
    m.base[0] = 0x80000000; m.mask[0] = UINT64_C(0x1fff80000800); /* UC from 2 GiB */
    m.base[2] = 0xc0000000; m.mask[2] = UINT64_C(0x1fffc0000800);
    CHECK(!sg_mtrr_choose(&m, Region, 0, &pair, &base, &mask) && pair == 1);
    CHECK(base == Region + 0x101004 && mask == UINT64_C(0x1ffffffff800));
    StockMtrr with = m;
    with.base[pair] = base; with.mask[pair] = mask;
    CHECK(!stock_mtrr_uniform(&with, Region, SgRegionBytes));
    for (uint64_t at = 0; at < SgRegionBytes; at += 0x1000)
        CHECK(stock_mtrr_type(&with, Region + at) == (at == SgBorder ? StockMtrrWt : StockMtrrWb));
    CHECK(!sg_mtrr_choose(&m, Region, 1, &pair, &base, &mask) && pair == 3);
    CHECK(is(sg_mtrr_choose(&m, Region, 2, &pair, &base, &mask), "SMP NO FREE MTRR"));
    CHECK(is(sg_mtrr_choose(&m, 0x80000000, 0, &pair, &base, &mask), "SMP MTRR TYPE"));
    CHECK(is(sg_mtrr_choose(&with, Region, 0, &pair, &base, &mask), "SMP MTRR TYPE")); /* cut already */
    m.enabled = 0;
    CHECK(is(sg_mtrr_choose(&m, Region, 0, &pair, &base, &mask), "SMP MTRR TYPE"));
    m.count = 0;
    CHECK(is(sg_mtrr_choose(&m, Region, 0, &pair, &base, &mask), "SMP NO FREE MTRR"));
    return 0;
}

static int check_line(void)
{
    SgLine l;
    char many[400];
    l.used = 0;
    sg_text(&l, "A");
    sg_field(&l, ":B=", UINT64_C(0x0123456789abcdef));
    CHECK(!strcmp(sg_end(&l), "A:B=0123456789ABCDEF\r\n"));
    memset(many, 'x', sizeof many - 1);
    many[sizeof many - 1] = 0;
    l.used = 0;
    sg_text(&l, many);
    sg_text(&l, many);
    const char *text = sg_end(&l);
    CHECK(strlen(text) == sizeof l.text - 1 && !strcmp(text + strlen(text) - 2, "\r\n"));
    return 0;
}

int main(void)
{
    if (check_forms() || check_vectors() || check_verdicts() || check_numbers() || check_memory() || check_mtrr() || check_line()) return 1;
    puts("guest for all processors: forms, vectors, verdicts, numbers, memory, MTRR, line: PASS");
    return 0;
}
