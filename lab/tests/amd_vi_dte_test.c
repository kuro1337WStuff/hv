/* Host only. From the repository root (VS x64 developer prompt):
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\amd_vi_dte_test.c /Fobuild\amd_vi_dte_test.obj /Febuild\amd_vi_dte_test.exe && build\amd_vi_dte_test.exe
 *
 * Expected entries are written as literal bit positions from Figure 7 of
 * AMD IOMMU specification 48882 rev 3.11, and judged by a small model of
 * Tables 8-10 kept in this file, not by the header's own constants.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../firmware/amd_vi_dte.h"

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #expr); exit(EXIT_FAILURE); \
} } while (0)

#define BIT(n) (UINT64_C(1) << (n))

/* Table 8: what the IOMMU does with an untranslated DMA access. */
enum { DMA_PASSTHROUGH, DMA_ABORT, DMA_BY_PERMISSION, DMA_TRANSLATED };
static int dma_model(const AmdViDte *d)
{
    const unsigned mode = (unsigned)(d->q[0] >> 9) & 7;
    if (!(d->q[0] & BIT(0))) return DMA_PASSTHROUGH;  /* V=0 */
    if (!(d->q[0] & BIT(1))) return DMA_ABORT;        /* TV=0, Table 44 */
    return mode == 0 ? DMA_BY_PERMISSION : DMA_TRANSLATED;
}

/* Tables 9/10: are any device interrupts forwarded? Entry bits 128..191
 * are q[2] bits 0..63. */
static int interrupts_forwarded(const AmdViDte *d)
{
    const uint64_t pass = BIT(56) | BIT(57) | BIT(58) | BIT(62) | BIT(63);
    if (!(d->q[2] & BIT(0))) return 1;                /* IV=0: all forwarded */
    if (((d->q[2] >> 60) & 3) != 0) return 1;         /* IntCtl != 00b */
    return (d->q[2] & pass) != 0;
}

static int is_deny(const AmdViDte *d)
{
    return d->q[0] == 1 && d->q[1] == 0 && d->q[2] == 1 && d->q[3] == 0;
}

static AmdViDteRequest good(void)
{
    AmdViDteRequest r;
    memset(&r, 0, sizeof(r));
    r.root_spa = UINT64_C(0x12345000);
    r.domain_id = 7;
    r.mode = 4;
    r.max_mode = 4;
    r.spa_bits = 48;
    r.allow_read = 1;
    r.allow_write = 1;
    r.interrupts = AMD_VI_INTR_BLOCK;
    return r;
}

static void deny_entry(void)
{
    const AmdViDte zero = { { 0, 0, 0, 0 } };
    const AmdViDte deny = amd_vi_dte_deny();
    _Static_assert(sizeof(AmdViDte) == 32, "256-bit entry");
    CHECK(is_deny(&deny));
    CHECK(dma_model(&deny) == DMA_ABORT && !interrupts_forwarded(&deny));
    /* The reason deny is not all-zero: a zero entry passes everything. */
    CHECK(dma_model(&zero) == DMA_PASSTHROUGH && interrupts_forwarded(&zero));
}

static void build_valid(void)
{
    AmdViDteRequest r = good();
    AmdViDte d;

    CHECK(amd_vi_dte_build(&r, &d) == AMD_VI_DTE_OK);
    CHECK(d.q[0] == (BIT(0) | BIT(1) | (UINT64_C(4) << 9) | UINT64_C(0x12345000) | BIT(61) | BIT(62)));
    CHECK(d.q[1] == 7 && d.q[2] == BIT(0) && d.q[3] == 0);
    CHECK(dma_model(&d) == DMA_TRANSLATED && !interrupts_forwarded(&d));

    /* Read-only and write-only devices; 5 and 6 levels where HATS allows;
     * the highest root the address width admits. */
    r.allow_write = 0;
    CHECK(amd_vi_dte_build(&r, &d) == AMD_VI_DTE_OK && (d.q[0] & BIT(61)) && !(d.q[0] & BIT(62)));
    r.allow_write = 1; r.allow_read = 0;
    CHECK(amd_vi_dte_build(&r, &d) == AMD_VI_DTE_OK && !(d.q[0] & BIT(61)) && (d.q[0] & BIT(62)));
    r = good(); r.max_mode = 6; r.mode = 6; r.domain_id = 0xffff; r.root_spa = BIT(48) - 4096;
    CHECK(amd_vi_dte_build(&r, &d) == AMD_VI_DTE_OK);
    CHECK(d.q[0] == (BIT(0) | BIT(1) | (UINT64_C(6) << 9) | UINT64_C(0x0000fffffffff000) | BIT(61) | BIT(62)));
    CHECK(d.q[1] == 0xffff);
    r = good(); r.mode = 1;
    CHECK(amd_vi_dte_build(&r, &d) == AMD_VI_DTE_OK && ((d.q[0] >> 9) & 7) == 1);
    r = good(); r.spa_bits = 52; r.root_spa = BIT(52) - 4096;
    CHECK(amd_vi_dte_build(&r, &d) == AMD_VI_DTE_OK && (d.q[0] & UINT64_C(0x000ffffffffff000)) == r.root_spa);

    /* Forwarding is opt-in and maps Table 106 bits to entry bits 184-191. */
    r = good(); r.interrupts = AMD_VI_INTR_FORWARD_UNMAPPED;
    CHECK(amd_vi_dte_build(&r, &d) == AMD_VI_DTE_OK && d.q[2] == (BIT(0) | BIT(60)));
    CHECK(interrupts_forwarded(&d));
    r.pass_setting = 0xc7;
    CHECK(amd_vi_dte_build(&r, &d) == AMD_VI_DTE_OK);
    CHECK(d.q[2] == (BIT(0) | BIT(60) | BIT(56) | BIT(57) | BIT(58) | BIT(62) | BIT(63)));
    r.pass_setting = 0x01; CHECK(amd_vi_dte_build(&r, &d) == AMD_VI_DTE_OK && d.q[2] == (BIT(0) | BIT(60) | BIT(56)));
    r.pass_setting = 0x02; CHECK(amd_vi_dte_build(&r, &d) == AMD_VI_DTE_OK && d.q[2] == (BIT(0) | BIT(60) | BIT(57)));
    r.pass_setting = 0x04; CHECK(amd_vi_dte_build(&r, &d) == AMD_VI_DTE_OK && d.q[2] == (BIT(0) | BIT(60) | BIT(58)));
    r.pass_setting = 0x40; CHECK(amd_vi_dte_build(&r, &d) == AMD_VI_DTE_OK && d.q[2] == (BIT(0) | BIT(60) | BIT(62)));
    r.pass_setting = 0x80; CHECK(amd_vi_dte_build(&r, &d) == AMD_VI_DTE_OK && d.q[2] == (BIT(0) | BIT(60) | BIT(63)));
    CHECK(d.q[0] == (BIT(0) | BIT(1) | (UINT64_C(4) << 9) | UINT64_C(0x12345000) | BIT(61) | BIT(62)) && d.q[1] == 7);
}

/* A refused request yields the deny entry and the named reason. */
static void refuse(const AmdViDteRequest *r, AmdViDteStatus why, const char *name)
{
    AmdViDte d = { { ~UINT64_C(0), ~UINT64_C(0), ~UINT64_C(0), ~UINT64_C(0) } };
    CHECK(amd_vi_dte_build(r, &d) == why);
    CHECK(is_deny(&d));
    CHECK(strcmp(amd_vi_dte_status_name(why), name) == 0);
}
#define REFUSE(r, why) refuse(&(r), AMD_VI_DTE_##why, #why)

static void build_refusals(void)
{
    AmdViDteRequest r;
    r = good(); CHECK(amd_vi_dte_build(&r, NULL) == AMD_VI_DTE_NULL_ARGUMENT);
    refuse(NULL, AMD_VI_DTE_NULL_ARGUMENT, "NULL_ARGUMENT");
    r = good(); r.domain_id = 0; REFUSE(r, DOMAIN_RESERVED);
    r = good(); r.mode = 0; REFUSE(r, MODE);
    r = good(); r.mode = 5; REFUSE(r, MODE);
    r = good(); r.mode = 7; r.max_mode = 6; REFUSE(r, MODE);
    r = good(); r.max_mode = 3; r.mode = 3; REFUSE(r, MODE);
    r = good(); r.max_mode = 7; REFUSE(r, MODE);
    r = good(); r.max_mode = 0; REFUSE(r, MODE);
    r = good(); r.root_spa |= 0x800; REFUSE(r, ROOT_ALIGNMENT);
    r = good(); r.root_spa |= 1; REFUSE(r, ROOT_ALIGNMENT);
    r = good(); r.root_spa = 0; REFUSE(r, ROOT_RANGE);
    r = good(); r.root_spa = BIT(48); REFUSE(r, ROOT_RANGE);
    r = good(); r.root_spa = BIT(52); r.spa_bits = 52; REFUSE(r, ROOT_RANGE);
    r = good(); r.spa_bits = 53; REFUSE(r, ROOT_RANGE);
    r = good(); r.spa_bits = 12; REFUSE(r, ROOT_RANGE);
    r = good(); r.spa_bits = 0; REFUSE(r, ROOT_RANGE);
    r = good(); r.interrupts = 2; REFUSE(r, INTERRUPT_POLICY);
    r = good(); r.pass_setting = 0x01; REFUSE(r, PASS_BITS);
    r = good(); r.interrupts = AMD_VI_INTR_FORWARD_UNMAPPED; r.pass_setting = 0x08; REFUSE(r, PASS_BITS);
    r.pass_setting = 0x10; REFUSE(r, PASS_BITS);
    r.pass_setting = 0x20; REFUSE(r, PASS_BITS);
}

static void table_default_deny(void)
{
    static AmdViDte table[AMD_VI_DEVTAB_MAX_ENTRIES];
    static AmdViDte small[256], before[256];
    AmdViDteRequest r = good();
    uint32_t size = 0xdead;
    unsigned denied = 0;

    /* Whole DeviceID space, starting from zeroed memory. */
    CHECK(amd_vi_devtab_init(table, AMD_VI_DEVTAB_MAX_ENTRIES) == AMD_VI_DTE_OK);
    for (unsigned i = 0; i < AMD_VI_DEVTAB_MAX_ENTRIES; ++i) CHECK(is_deny(&table[i]));
    CHECK(amd_vi_devtab_size_field(AMD_VI_DEVTAB_MAX_ENTRIES, &size) == AMD_VI_DTE_OK && size == 0x1ff);
    CHECK(amd_vi_devtab_size_field(128, &size) == AMD_VI_DTE_OK && size == 0);
    CHECK(amd_vi_devtab_size_field(256, &size) == AMD_VI_DTE_OK && size == 1);
    size = 0xdead;
    CHECK(amd_vi_devtab_size_field(0, &size) == AMD_VI_DTE_TABLE_SIZE && size == 0xdead);
    CHECK(amd_vi_devtab_size_field(129, &size) == AMD_VI_DTE_TABLE_SIZE);
    CHECK(amd_vi_devtab_size_field(65536 + 128, &size) == AMD_VI_DTE_TABLE_SIZE && size == 0xdead);
    CHECK(amd_vi_devtab_size_field(128, NULL) == AMD_VI_DTE_NULL_ARGUMENT);

    /* Assign 04:00.0 (0400h) and the last DeviceID; every other DeviceID
     * is still denied, bit for bit. */
    CHECK(amd_vi_devtab_assign(table, AMD_VI_DEVTAB_MAX_ENTRIES, 0x0400, &r) == AMD_VI_DTE_OK);
    r.domain_id = 8; r.root_spa = UINT64_C(0x23456000); r.allow_write = 0;
    CHECK(amd_vi_devtab_assign(table, AMD_VI_DEVTAB_MAX_ENTRIES, 0xffff, &r) == AMD_VI_DTE_OK);
    for (unsigned i = 0; i < AMD_VI_DEVTAB_MAX_ENTRIES; ++i) {
        if (is_deny(&table[i])) { ++denied; continue; }
        CHECK(i == 0x0400 || i == 0xffff);
    }
    CHECK(denied == AMD_VI_DEVTAB_MAX_ENTRIES - 2);
    CHECK(table[0x0400].q[0] == (BIT(0) | BIT(1) | (UINT64_C(4) << 9) | UINT64_C(0x12345000) | BIT(61) | BIT(62)));
    CHECK(table[0x0400].q[1] == 7 && table[0x0400].q[2] == 1 && table[0x0400].q[3] == 0);
    CHECK(table[0xffff].q[0] == (BIT(0) | BIT(1) | (UINT64_C(4) << 9) | UINT64_C(0x23456000) | BIT(61)));
    CHECK(table[0xffff].q[1] == 8);
    CHECK(dma_model(&table[0x0400]) == DMA_TRANSLATED && dma_model(&table[0x0401]) == DMA_ABORT);
    CHECK(dma_model(&table[0x03ff]) == DMA_ABORT && dma_model(&table[0]) == DMA_ABORT);

    /* Revoke returns the entry to deny and touches nothing else. */
    CHECK(amd_vi_devtab_revoke(table, AMD_VI_DEVTAB_MAX_ENTRIES, 0x0400) == AMD_VI_DTE_OK);
    CHECK(is_deny(&table[0x0400]) && !is_deny(&table[0xffff]));
    CHECK(amd_vi_devtab_revoke(table, AMD_VI_DEVTAB_MAX_ENTRIES, 0x0400) == AMD_VI_DTE_OK && is_deny(&table[0x0400]));

    /* Refusals leave a table untouched: bad sizes, DeviceIDs past a short
     * table, and every refused request. */
    memset(small, 0x5a, sizeof(small));
    memcpy(before, small, sizeof(small));
    CHECK(amd_vi_devtab_init(small, 0) == AMD_VI_DTE_TABLE_SIZE);
    CHECK(amd_vi_devtab_init(small, 127) == AMD_VI_DTE_TABLE_SIZE);
    CHECK(amd_vi_devtab_init(small, 200) == AMD_VI_DTE_TABLE_SIZE);
    CHECK(amd_vi_devtab_init(small, 65536 + 128) == AMD_VI_DTE_TABLE_SIZE);
    CHECK(amd_vi_devtab_init(NULL, 256) == AMD_VI_DTE_NULL_ARGUMENT);
    CHECK(memcmp(before, small, sizeof(small)) == 0);
    CHECK(amd_vi_devtab_init(small, 256) == AMD_VI_DTE_OK);
    memcpy(before, small, sizeof(small));
    r = good();
    CHECK(amd_vi_devtab_assign(small, 256, 256, &r) == AMD_VI_DTE_DEVICE_RANGE);
    CHECK(amd_vi_devtab_assign(small, 256, 0xffff, &r) == AMD_VI_DTE_DEVICE_RANGE);
    CHECK(amd_vi_devtab_assign(small, 200, 8, &r) == AMD_VI_DTE_TABLE_SIZE);
    CHECK(amd_vi_devtab_assign(NULL, 256, 8, &r) == AMD_VI_DTE_NULL_ARGUMENT);
    CHECK(amd_vi_devtab_assign(small, 256, 8, NULL) == AMD_VI_DTE_NULL_ARGUMENT);
    r.domain_id = 0; CHECK(amd_vi_devtab_assign(small, 256, 8, &r) == AMD_VI_DTE_DOMAIN_RESERVED);
    r = good(); r.mode = 5; CHECK(amd_vi_devtab_assign(small, 256, 8, &r) == AMD_VI_DTE_MODE);
    r = good(); r.root_spa = 0x1234; CHECK(amd_vi_devtab_assign(small, 256, 8, &r) == AMD_VI_DTE_ROOT_ALIGNMENT);
    r = good(); r.interrupts = 9; CHECK(amd_vi_devtab_assign(small, 256, 8, &r) == AMD_VI_DTE_INTERRUPT_POLICY);
    CHECK(amd_vi_devtab_revoke(small, 256, 256) == AMD_VI_DTE_DEVICE_RANGE);
    CHECK(amd_vi_devtab_revoke(small, 200, 8) == AMD_VI_DTE_TABLE_SIZE);
    CHECK(amd_vi_devtab_revoke(NULL, 256, 8) == AMD_VI_DTE_NULL_ARGUMENT);
    CHECK(memcmp(before, small, sizeof(small)) == 0);
    r = good();
    CHECK(amd_vi_devtab_assign(small, 256, 255, &r) == AMD_VI_DTE_OK && !is_deny(&small[255]) && is_deny(&small[254]));
}

int main(void)
{
    deny_entry();
    build_valid();
    build_refusals();
    table_default_deny();
    puts("PASS: device table entries match Figure 7; unassigned DeviceIDs stay deny; refusals change nothing.");
    return 0;
}
