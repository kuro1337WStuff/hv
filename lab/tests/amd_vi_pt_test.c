/* Host only. From the repository root (VS x64 developer prompt):
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\amd_vi_pt_test.c /Fobuild\amd_vi_pt_test.obj /Febuild\amd_vi_pt_test.exe && build\amd_vi_pt_test.exe
 *
 * The trees are judged by walk() below, a reading of AMD IOMMU
 * specification 48882 rev 3.11 section 2.2.3 (Table 15, Figures 8-10) that
 * shares no code with the builder: literal bit positions, its own index
 * arithmetic, and a simulated physical pool indexed by page number (a
 * physical address is never cast to a pointer).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../firmware/amd_vi_pt.h"

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #expr); exit(EXIT_FAILURE); \
} } while (0)

#define BIT(n) (UINT64_C(1) << (n))
enum { POOL_PAGES = 64, R = 1, W = 2 };
static const uint64_t POOL_SPA = UINT64_C(0x40000000);
static const uint64_t FRAME = UINT64_C(0x000ffffffffff000);
static uint64_t pool[POOL_PAGES * 512], pool_before[POOL_PAGES * 512];

typedef struct { int mapped; uint64_t spa; unsigned perms; } Walk;

/* Section 2.2.3 walk. Asserts the structural rules a real IOMMU would
 * fault on, so a malformed tree fails the test rather than "not mapped". */
static Walk walk(const AmdViPt *pt, uint64_t dva)
{
    Walk w = { 0, 0, R | W };
    unsigned level = pt->root_level;
    uint64_t table = pt->pool_spa;
    if (level < 6 && (dva >> (12 + 9 * level))) return w;   /* bits above the root level */
    for (;;) {
        const uint64_t page = (table - pt->pool_spa) / 4096;
        uint64_t e;
        unsigned next;
        CHECK(table >= pt->pool_spa && page < pt->pages_used);
        e = pt->pages[page * 512 + ((dva >> (12 + 9 * (level - 1))) & 511)];
        if (!(e & 1)) return w;                              /* PR=0, Table 16 */
        CHECK((e & UINT64_C(0x1ff0000000000000)) == 0);      /* bits 60:52 reserved/unused here */
        CHECK((e & UINT64_C(0x1fe)) == 0);                   /* bits 8:1 never set by the builder */
        if (!(e & BIT(61))) w.perms &= ~(unsigned)R;
        if (!(e & BIT(62))) w.perms &= ~(unsigned)W;
        next = (unsigned)(e >> 9) & 7;
        if (next == 0) {
            CHECK(level == 1);                               /* 4K leaves only */
            w.mapped = 1;
            w.spa = (e & FRAME) | (dva & 0xfff);
            return w;
        }
        CHECK(next == level - 1);                            /* PDE: lower level, no skipping */
        level = next;
        table = e & FRAME;
    }
}

static void expect(const AmdViPt *pt, uint64_t dva, uint64_t spa, unsigned perms)
{
    const Walk w = walk(pt, dva);
    uint64_t got_spa = 0;
    unsigned got_perms = 0;
    CHECK(w.mapped && w.spa == spa && w.perms == perms);
    CHECK(amd_vi_pt_lookup(pt, dva, &got_spa, &got_perms) == 1 && got_spa == spa && got_perms == perms);
}

static void expect_hole(const AmdViPt *pt, uint64_t dva)
{
    uint64_t spa = 0x5a5a;
    unsigned perms = 0x5a;
    CHECK(!walk(pt, dva).mapped);
    CHECK(amd_vi_pt_lookup(pt, dva, &spa, &perms) == 0 && spa == 0x5a5a && perms == 0x5a);
}

/* Present leaf entries in the used part of the pool: nothing is mapped
 * that the test did not ask for. */
static unsigned leaves(const AmdViPt *pt)
{
    unsigned n = 0;
    for (size_t i = 0; i < (size_t)pt->pages_used * 512; ++i)
        if ((pt->pages[i] & 1) && ((pt->pages[i] >> 9) & 7) == 0) ++n;
    return n;
}

static void snapshot(void) { memcpy(pool_before, pool, sizeof(pool)); }

/* The tree state, its copy of the rules included, byte for byte. */
static AmdViPt pt_before;

static void refused_map(AmdViPt *pt, uint64_t dva, uint64_t spa, uint64_t length, unsigned perms, AmdViPtStatus why,
                        const char *name)
{
    memcpy(&pt_before, pt, sizeof(pt_before));
    snapshot();
    CHECK(amd_vi_pt_map(pt, dva, spa, length, perms) == why);
    CHECK(memcmp(pool_before, pool, sizeof(pool)) == 0 && memcmp(&pt_before, pt, sizeof(pt_before)) == 0);
    CHECK(strcmp(amd_vi_pt_status_name(why), name) == 0);
}
#define REFUSED_MAP(pt, dva, spa, len, perms, why) \
    refused_map((pt), (dva), (spa), (len), (perms), AMD_VI_PT_##why, #why)

static void refused_unmap(AmdViPt *pt, uint64_t dva, uint64_t length, AmdViPtStatus why)
{
    memcpy(&pt_before, pt, sizeof(pt_before));
    snapshot();
    CHECK(amd_vi_pt_unmap(pt, dva, length) == why);
    CHECK(memcmp(pool_before, pool, sizeof(pool)) == 0 && memcmp(&pt_before, pt, sizeof(pt_before)) == 0);
}

/* A new tree with the rules @p policy holds now; the tree is zeroed first
 * so whole-object comparisons do not depend on stack contents. */
static void fresh(AmdViPt *pt, AmdViPtPolicy *policy, uint32_t pages, unsigned level, unsigned max)
{
    memset(pool, 0xa5, sizeof(pool));   /* allocation must clear what it uses */
    memset(pt, 0, sizeof(*pt));
    CHECK(amd_vi_pt_init(pt, policy, pool, POOL_SPA, pages, level, max) == AMD_VI_PT_OK);
    CHECK(pt->pages_used == 1 && pt->root_level == level && leaves(pt) == 0);
    CHECK(policy->sealed == 1 && pt->rules.count == policy->count && pt->rules.spa_bits == policy->spa_bits);
    for (uint32_t i = 0; i < policy->count; ++i)
        CHECK(pt->rules.spans[i].first == policy->spans[i].first && pt->rules.spans[i].last == policy->spans[i].last &&
              pt->rules.spans[i].kind == policy->spans[i].kind && pt->rules.spans[i].perms == policy->spans[i].perms);
}

/* A policy with two hypervisor-private ranges: [1 MB, 2 MB) and one that
 * needs rounding out, 7F00_0800h + 1000h -> pages 7F00_0000h and 7F00_1000h. */
static void base_policy(AmdViPtPolicy *policy)
{
    CHECK(amd_vi_pt_policy_init(policy, 48) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_policy_add_private(policy, 0x100000, 0x100000) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_policy_add_private(policy, 0x7f000800, 0x1000) == AMD_VI_PT_OK);
    CHECK(policy->count == 2 && policy->spans[1].first == 0x7f000000 && policy->spans[1].last == 0x7f001fff);
}

static void map_and_unmap(void)
{
    AmdViPt pt;
    AmdViPtPolicy policy;
    base_policy(&policy);
    fresh(&pt, &policy, POOL_PAGES, 4, 4);

    /* Three pages, read-write: root + one table per lower level. */
    CHECK(amd_vi_pt_map(&pt, 0x10000, UINT64_C(0x80000000), 0x3000, R | W) == AMD_VI_PT_OK);
    CHECK(pt.pages_used == 4 && leaves(&pt) == 3);
    expect(&pt, 0x10000, UINT64_C(0x80000000), R | W);
    expect(&pt, 0x11abc, UINT64_C(0x80001abc), R | W);
    expect(&pt, 0x12fff, UINT64_C(0x80002fff), R | W);
    expect_hole(&pt, 0xf000);
    expect_hole(&pt, 0x13000);
    /* Raw entries against Figures 9/10: PDE Next Level = level below, IR
     * and IW set; PTE Next Level 0. Tables were allocated in walk order. */
    CHECK(pool[0] == ((POOL_SPA + 0x1000) | (UINT64_C(3) << 9) | BIT(61) | BIT(62) | 1));
    CHECK(pool[512] == ((POOL_SPA + 0x2000) | (UINT64_C(2) << 9) | BIT(61) | BIT(62) | 1));
    CHECK(pool[1024] == ((POOL_SPA + 0x3000) | (UINT64_C(1) << 9) | BIT(61) | BIT(62) | 1));
    CHECK(pool[1536 + 0x10] == (UINT64_C(0x80000000) | BIT(61) | BIT(62) | 1));
    for (unsigned i = 1; i < 512; ++i) CHECK(pool[i] == 0 && pool[512 + i] == 0 && pool[1024 + i] == 0);

    /* Read-only and write-only leaves under the same directories. */
    CHECK(amd_vi_pt_map(&pt, 0x20000, UINT64_C(0x80010000), 0x1000, R) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_map(&pt, 0x21000, UINT64_C(0x80011000), 0x1000, W) == AMD_VI_PT_OK);
    expect(&pt, 0x20000, UINT64_C(0x80010000), R);
    expect(&pt, 0x21000, UINT64_C(0x80011000), W);
    CHECK(pt.pages_used == 4 && leaves(&pt) == 5);

    /* Across a 2 MB and a 1 GB boundary at once: one new level 2 table and
     * two new level 1 tables. */
    CHECK(amd_vi_pt_map(&pt, UINT64_C(0x3ffff000), UINT64_C(0x90000000), 0x2000, R | W) == AMD_VI_PT_OK);
    CHECK(pt.pages_used == 7 && leaves(&pt) == 7);
    expect(&pt, UINT64_C(0x3ffff000), UINT64_C(0x90000000), R | W);
    expect(&pt, UINT64_C(0x40000000), UINT64_C(0x90001000), R | W);
    expect_hole(&pt, UINT64_C(0x3fffe000));
    expect_hole(&pt, UINT64_C(0x40001000));

    /* The top of a 4-level space, and one page beyond it. */
    CHECK(amd_vi_pt_map(&pt, UINT64_C(0xfffffffff000), UINT64_C(0x90002000), 0x1000, R) == AMD_VI_PT_OK);
    expect(&pt, UINT64_C(0xfffffffff000), UINT64_C(0x90002000), R);
    REFUSED_MAP(&pt, UINT64_C(0x1000000000000), UINT64_C(0x90003000), 0x1000, R, DVA_RANGE);
    REFUSED_MAP(&pt, UINT64_C(0xfffffffff000), UINT64_C(0x90003000), 0x2000, R, DVA_RANGE);
    expect_hole(&pt, UINT64_C(0x1000000000000));
    /* A DVA above the root's span is not an alias of the low DVA whose
     * index bits it shares. */
    expect_hole(&pt, BIT(48) + 0x10000);
    expect_hole(&pt, BIT(63) + 0x10000);

    /* A DVA range that is partly taken is refused whole. */
    REFUSED_MAP(&pt, 0xe000, UINT64_C(0xa0000000), 0x3000, R | W, ALREADY_MAPPED);
    REFUSED_MAP(&pt, 0x12000, UINT64_C(0xa0000000), 0x1000, R | W, ALREADY_MAPPED);
    REFUSED_MAP(&pt, UINT64_C(0x3fffe000), UINT64_C(0xa0000000), 0x2000, R | W, ALREADY_MAPPED);
    expect_hole(&pt, 0xe000);

    /* Unmap the middle page; neighbours stay; remap it elsewhere. */
    refused_unmap(&pt, 0x11000, 0x3000, AMD_VI_PT_NOT_MAPPED);     /* 0x13000 is a hole */
    refused_unmap(&pt, 0xf000, 0x2000, AMD_VI_PT_NOT_MAPPED);
    refused_unmap(&pt, UINT64_C(0x8000000000), 0x1000, AMD_VI_PT_NOT_MAPPED); /* no directory at all */
    CHECK(amd_vi_pt_unmap(&pt, 0x11000, 0x1000) == AMD_VI_PT_OK);
    expect_hole(&pt, 0x11000);
    expect(&pt, 0x10000, UINT64_C(0x80000000), R | W);
    expect(&pt, 0x12000, UINT64_C(0x80002000), R | W);
    CHECK(pool[1536 + 0x11] == 0 && leaves(&pt) == 7);
    refused_unmap(&pt, 0x11000, 0x1000, AMD_VI_PT_NOT_MAPPED);
    CHECK(amd_vi_pt_map(&pt, 0x11000, UINT64_C(0xa0000000), 0x1000, R) == AMD_VI_PT_OK);
    expect(&pt, 0x11000, UINT64_C(0xa0000000), R);
    CHECK(amd_vi_pt_unmap(&pt, 0x10000, 0x3000) == AMD_VI_PT_OK && leaves(&pt) == 5);
    CHECK(amd_vi_pt_unmap(&pt, UINT64_C(0x3ffff000), 0x2000) == AMD_VI_PT_OK && leaves(&pt) == 3);
    CHECK(pt.pages_used == 10);  /* tables are kept */

    /* Argument refusals. */
    REFUSED_MAP(&pt, 0x30000, UINT64_C(0xa0000000), 0, R, EMPTY);
    REFUSED_MAP(&pt, 0x30800, UINT64_C(0xa0000000), 0x1000, R, ALIGNMENT);
    REFUSED_MAP(&pt, 0x30000, UINT64_C(0xa0000800), 0x1000, R, ALIGNMENT);
    REFUSED_MAP(&pt, 0x30000, UINT64_C(0xa0000000), 0x1800, R, ALIGNMENT);
    REFUSED_MAP(&pt, 0x30000, UINT64_C(0xa0000000), 0x1000, 0, PERMISSION);
    REFUSED_MAP(&pt, 0x30000, UINT64_C(0xa0000000), 0x1000, 4, PERMISSION);
    REFUSED_MAP(&pt, 0x30000, UINT64_C(0xa0000000), 0x1000, 7, PERMISSION);
    REFUSED_MAP(&pt, 0x30000, BIT(48), 0x1000, R, SPA_RANGE);
    REFUSED_MAP(&pt, 0x30000, BIT(48) - 0x1000, 0x2000, R, SPA_RANGE);
    REFUSED_MAP(&pt, 0x30000, UINT64_C(0xfffffffffffff000), 0x2000, R, OVERFLOW);
    CHECK(amd_vi_pt_map(&pt, 0x30000, BIT(48) - 0x1000, 0x1000, R) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_map(NULL, 0x40000, UINT64_C(0xa0000000), 0x1000, R) == AMD_VI_PT_NULL_ARGUMENT);
    refused_unmap(&pt, 0x30000, 0, AMD_VI_PT_EMPTY);
    refused_unmap(&pt, 0x30800, 0x1000, AMD_VI_PT_ALIGNMENT);
    refused_unmap(&pt, 0x30000, 0x800, AMD_VI_PT_ALIGNMENT);
    refused_unmap(&pt, UINT64_C(0x1000000000000), 0x1000, AMD_VI_PT_DVA_RANGE);
    CHECK(amd_vi_pt_unmap(NULL, 0x30000, 0x1000) == AMD_VI_PT_NULL_ARGUMENT);
}

/* The negative case of the assignment: a request that covers a
 * hypervisor-private frame is refused, wherever in the request it lies. */
static void private_frames(void)
{
    AmdViPt pt;
    AmdViPtPolicy policy;
    base_policy(&policy);
    fresh(&pt, &policy, POOL_PAGES, 4, 4);

    REFUSED_MAP(&pt, 0x100000, 0x100000, 0x1000, R | W, PRIVATE_FRAME);        /* first frame */
    REFUSED_MAP(&pt, 0x100000, 0x1ff000, 0x1000, R, PRIVATE_FRAME);            /* last frame */
    REFUSED_MAP(&pt, 0x500000, 0xff000, 0x2000, R | W, PRIVATE_FRAME);         /* runs into it */
    REFUSED_MAP(&pt, 0x500000, 0x1ff000, 0x2000, R | W, PRIVATE_FRAME);        /* runs out of it */
    REFUSED_MAP(&pt, 0x500000, 0x80000, 0x200000, R | W, PRIVATE_FRAME);       /* swallows it */
    REFUSED_MAP(&pt, 0x500000, UINT64_C(0x7f000000), 0x1000, W, PRIVATE_FRAME);/* rounded-out start */
    REFUSED_MAP(&pt, 0x500000, UINT64_C(0x7f001000), 0x1000, W, PRIVATE_FRAME);/* rounded-out end */
    /* The tree's own frames, used or not, are private without being listed. */
    REFUSED_MAP(&pt, 0x500000, POOL_SPA, 0x1000, R, TABLE_FRAME);
    REFUSED_MAP(&pt, 0x500000, POOL_SPA + (POOL_PAGES - 1) * UINT64_C(0x1000), 0x1000, W, TABLE_FRAME);
    REFUSED_MAP(&pt, 0x500000, POOL_SPA - 0x1000, 0x2000, W, TABLE_FRAME);
    CHECK(leaves(&pt) == 0 && pt.pages_used == 1);

    /* The frames on either side of each are ordinary memory. */
    CHECK(amd_vi_pt_map(&pt, 0x500000, 0xff000, 0x1000, R | W) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_map(&pt, 0x501000, 0x200000, 0x1000, R | W) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_map(&pt, 0x502000, UINT64_C(0x7efff000), 0x1000, R | W) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_map(&pt, 0x503000, UINT64_C(0x7f002000), 0x1000, R | W) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_map(&pt, 0x504000, POOL_SPA - 0x1000, 0x1000, R | W) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_map(&pt, 0x505000, POOL_SPA + POOL_PAGES * UINT64_C(0x1000), 0x1000, R | W) == AMD_VI_PT_OK);
    /* A private frame's address is still usable as a DVA (it is only a
     * number on the device's side) as long as the target is not private. */
    CHECK(amd_vi_pt_map(&pt, 0x100000, UINT64_C(0xa0000000), 0x1000, R | W) == AMD_VI_PT_OK);
    expect(&pt, 0x100000, UINT64_C(0xa0000000), R | W);
    CHECK(leaves(&pt) == 7);
    /* No leaf anywhere in the tree points at a private or table frame. */
    for (size_t i = 0; i < (size_t)pt.pages_used * 512; ++i) {
        const uint64_t e = pool[i], target = e & FRAME;
        if (!(e & 1) || ((e >> 9) & 7) != 0) continue;
        CHECK(!(target >= 0x100000 && target < 0x200000));
        CHECK(!(target >= 0x7f000000 && target < 0x7f002000));
        CHECK(!(target >= POOL_SPA && target < POOL_SPA + POOL_PAGES * UINT64_C(0x1000)));
    }
}

/* MSI window and HyperTransport range, as DVA and as SPA, with the last
 * address outside each on both sides. */
static void holes(void)
{
    AmdViPt pt;
    AmdViPtPolicy policy;
    const uint64_t ram = UINT64_C(0xa0000000);
    base_policy(&policy);
    fresh(&pt, &policy, POOL_PAGES, 4, 4);

    REFUSED_MAP(&pt, UINT64_C(0xfee00000), ram, 0x1000, R | W, MSI_HOLE);
    REFUSED_MAP(&pt, UINT64_C(0xfeeff000), ram, 0x1000, R | W, MSI_HOLE);
    REFUSED_MAP(&pt, UINT64_C(0xfedff000), ram, 0x2000, R | W, MSI_HOLE);
    REFUSED_MAP(&pt, UINT64_C(0xfe000000), ram, 0x2000000, R | W, MSI_HOLE);
    REFUSED_MAP(&pt, 0x600000, UINT64_C(0xfee00000), 0x1000, R | W, MSI_HOLE);
    REFUSED_MAP(&pt, 0x600000, UINT64_C(0xfeeff000), 0x1000, R, MSI_HOLE);
    REFUSED_MAP(&pt, 0x600000, UINT64_C(0xfedff000), 0x2000, R, MSI_HOLE);
    CHECK(amd_vi_pt_map(&pt, UINT64_C(0xfedff000), ram, 0x1000, R | W) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_map(&pt, UINT64_C(0xfef00000), ram + 0x1000, 0x1000, R | W) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_map(&pt, 0x600000, UINT64_C(0xfedff000), 0x1000, R) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_map(&pt, 0x601000, UINT64_C(0xfef00000), 0x1000, R) == AMD_VI_PT_OK);

    REFUSED_MAP(&pt, UINT64_C(0xfd00000000), ram, 0x1000, R | W, HT_HOLE);
    REFUSED_MAP(&pt, UINT64_C(0xfffffff000), ram, 0x1000, R | W, HT_HOLE);
    REFUSED_MAP(&pt, UINT64_C(0xfcfffff000), ram, 0x2000, R | W, HT_HOLE);
    REFUSED_MAP(&pt, UINT64_C(0xfdf8000000), ram, 0x1000, R | W, HT_HOLE);   /* interrupt/EOI, Table 3 */
    REFUSED_MAP(&pt, UINT64_C(0xfd12345000), ram, 0x1000, R | W, HT_HOLE);   /* erratum 1155 range */
    REFUSED_MAP(&pt, UINT64_C(0xfdfffff000), ram, 0x1000, R | W, HT_HOLE);   /* erratum 1155 last page */
    REFUSED_MAP(&pt, 0x700000, UINT64_C(0xfd00000000), 0x1000, R, HT_HOLE);
    REFUSED_MAP(&pt, 0x700000, UINT64_C(0xfffffff000), 0x1000, R, HT_HOLE);
    REFUSED_MAP(&pt, 0x700000, UINT64_C(0xfcfffff000), 0x2000, R, HT_HOLE);
    CHECK(amd_vi_pt_map(&pt, UINT64_C(0xfcfffff000), ram + 0x2000, 0x1000, R | W) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_map(&pt, UINT64_C(0x10000000000), ram + 0x3000, 0x1000, R | W) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_map(&pt, 0x700000, UINT64_C(0xfcfffff000), 0x1000, R) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_map(&pt, 0x701000, UINT64_C(0x10000000000), 0x1000, R) == AMD_VI_PT_OK);
    expect(&pt, UINT64_C(0x10000000000), ram + 0x3000, R | W);
    expect_hole(&pt, UINT64_C(0xfee00000));
    expect_hole(&pt, UINT64_C(0xfd00000000));
    CHECK(leaves(&pt) == 8);
}

/* A hand-filled description: this test is about the policy, not the parser. */
static void add_block(AmdViIvrs *d, unsigned type, unsigned flags, unsigned first, unsigned last, unsigned segment,
                      uint64_t start, uint64_t length)
{
    AmdViUnityRange *u = &d->unity[d->unity_count++];
    u->type = (uint8_t)type; u->flags = (uint8_t)flags;
    u->first = (uint16_t)first; u->last = (uint16_t)last; u->pci_segment = (uint16_t)segment;
    u->start = start; u->length = length;
}

static void ivmd_ranges(void)
{
    static AmdViIvrs d;
    AmdViPt pt;
    AmdViPtPolicy policy, before;
    memset(&d, 0, sizeof(d));
    d.status = AMD_VI_IVRS_OK;
    add_block(&d, 0x21, 0x07, 0x0400, 0x0400, 0, UINT64_C(0x7a000123), 0x2000);   /* unity RW, 3 pages rounded */
    add_block(&d, 0x22, 0x08, 0x0400, 0x04ff, 0, UINT64_C(0x7b000000), 0x1000);   /* exclusion -> unity RW */
    add_block(&d, 0x21, 0x03, 0x0400, 0x0400, 0, UINT64_C(0x7d000000), 0x1000);   /* unity, read only */
    add_block(&d, 0x20, 0x00, 0, 0xffff, 0, UINT64_C(0xfed80000), 0x80000);       /* never map */
    add_block(&d, 0x21, 0x07, 0x0500, 0x0500, 0, UINT64_C(0x7c000000), 0x1000);   /* another device */
    add_block(&d, 0x21, 0x07, 0x0400, 0x0400, 1, UINT64_C(0x7c100000), 0x1000);   /* another segment */
    add_block(&d, 0x22, 0x07, 0x0401, 0x04ff, 0, UINT64_C(0x7c200000), 0x1000);   /* range starts above */
    add_block(&d, 0x20, 0x06, 0, 0xffff, 0, UINT64_C(0x7c300000), 0x1000);        /* RW, any address: no rule */

    base_policy(&policy);
    CHECK(amd_vi_pt_policy_add_ivmd(&policy, &d, 0, 0x0400) == AMD_VI_PT_OK);
    CHECK(policy.count == 6);
    CHECK(policy.spans[2].kind == AMD_VI_SPAN_UNITY && policy.spans[2].first == 0x7a000000 &&
          policy.spans[2].last == 0x7a002fff && policy.spans[2].perms == (R | W));
    CHECK(policy.spans[3].kind == AMD_VI_SPAN_UNITY && policy.spans[3].first == 0x7b000000 &&
          policy.spans[3].last == 0x7b000fff && policy.spans[3].perms == (R | W));
    CHECK(policy.spans[4].kind == AMD_VI_SPAN_UNITY && policy.spans[4].perms == R);
    CHECK(policy.spans[5].kind == AMD_VI_SPAN_FORBIDDEN && policy.spans[5].first == 0xfed80000 &&
          policy.spans[5].last == 0xfedfffff);
    /* Adding the same device again stores nothing twice. */
    CHECK(amd_vi_pt_policy_add_ivmd(&policy, &d, 0, 0x0400) == AMD_VI_PT_OK && policy.count == 6);

    fresh(&pt, &policy, POOL_PAGES, 4, 4);
    /* Before the unity ranges are mapped, only the required identity fits. */
    REFUSED_MAP(&pt, UINT64_C(0x7a000000), UINT64_C(0xa0000000), 0x1000, R | W, UNITY_CONFLICT);
    REFUSED_MAP(&pt, UINT64_C(0x7a002000), UINT64_C(0xa0000000), 0x1000, R | W, UNITY_CONFLICT);
    REFUSED_MAP(&pt, UINT64_C(0x79fff000), UINT64_C(0xa0000000), 0x2000, R | W, UNITY_CONFLICT);
    REFUSED_MAP(&pt, UINT64_C(0x7a000000), UINT64_C(0x7a000000), 0x1000, R, UNITY_CONFLICT);
    REFUSED_MAP(&pt, UINT64_C(0x7d000000), UINT64_C(0x7d000000), 0x1000, R | W, UNITY_CONFLICT);
    CHECK(amd_vi_pt_map_unity(&pt) == AMD_VI_PT_OK);
    CHECK(leaves(&pt) == 5);
    expect(&pt, UINT64_C(0x7a000000), UINT64_C(0x7a000000), R | W);
    expect(&pt, UINT64_C(0x7a002fff), UINT64_C(0x7a002fff), R | W);
    expect(&pt, UINT64_C(0x7b000000), UINT64_C(0x7b000000), R | W);
    expect(&pt, UINT64_C(0x7d000000), UINT64_C(0x7d000000), R);
    expect_hole(&pt, UINT64_C(0x7a003000));
    expect_hole(&pt, UINT64_C(0x79fff000));
    expect_hole(&pt, UINT64_C(0x7c000000));

    /* A unity range cannot be removed, replaced or mapped twice. */
    refused_unmap(&pt, UINT64_C(0x7a001000), 0x1000, AMD_VI_PT_UNITY_REQUIRED);
    refused_unmap(&pt, UINT64_C(0x7a002000), 0x2000, AMD_VI_PT_UNITY_REQUIRED);
    REFUSED_MAP(&pt, UINT64_C(0x7a000000), UINT64_C(0x7a000000), 0x3000, R | W, ALREADY_MAPPED);
    /* Nor reached from another DVA (Table 113: virtual addresses must be
     * the same value as physical addresses), with its permissions or less;
     * the read-only range does not become writable through a second DVA. */
    REFUSED_MAP(&pt, 0x900000, UINT64_C(0x7a001000), 0x1000, R | W, UNITY_CONFLICT);
    REFUSED_MAP(&pt, 0x900000, UINT64_C(0x7a002000), 0x2000, R, UNITY_CONFLICT);   /* runs out of it */
    REFUSED_MAP(&pt, 0x900000, UINT64_C(0x7b000000), 0x1000, R | W, UNITY_CONFLICT); /* exclusion block */
    REFUSED_MAP(&pt, 0x900000, UINT64_C(0x7d000000), 0x1000, R | W, UNITY_CONFLICT);
    REFUSED_MAP(&pt, 0x900000, UINT64_C(0x7d000000), 0x1000, R, UNITY_CONFLICT);
    CHECK(amd_vi_pt_map(&pt, 0x900000, UINT64_C(0x7a003000), 0x1000, R | W) == AMD_VI_PT_OK); /* next frame */
    CHECK(amd_vi_pt_unmap(&pt, 0x900000, 0x1000) == AMD_VI_PT_OK);
    {
        const AmdViPt was = pt;
        snapshot();
        CHECK(amd_vi_pt_map_unity(&pt) == AMD_VI_PT_ALREADY_MAPPED);
        CHECK(memcmp(pool_before, pool, sizeof(pool)) == 0 && memcmp(&was, &pt, sizeof(was)) == 0);
    }
    /* The IR=IW=0 block is out of reach at any DVA; its neighbours are not. */
    REFUSED_MAP(&pt, 0x800000, UINT64_C(0xfed80000), 0x1000, R, IVMD_FORBIDDEN);
    REFUSED_MAP(&pt, 0x800000, UINT64_C(0xfedff000), 0x1000, R | W, IVMD_FORBIDDEN);
    REFUSED_MAP(&pt, 0x800000, UINT64_C(0xfed7f000), 0x2000, R | W, IVMD_FORBIDDEN);
    CHECK(amd_vi_pt_map(&pt, 0x800000, UINT64_C(0xfed7f000), 0x1000, R | W) == AMD_VI_PT_OK);
    /* Blocks for other devices or with no placement rule add nothing. */
    CHECK(amd_vi_pt_map(&pt, UINT64_C(0x7c000000), UINT64_C(0xa0000000), 0x1000, R | W) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_map(&pt, UINT64_C(0x7c100000), UINT64_C(0xa0001000), 0x1000, R | W) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_map(&pt, UINT64_C(0x7c200000), UINT64_C(0xa0002000), 0x1000, R | W) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_map(&pt, UINT64_C(0x7c300000), UINT64_C(0xa0003000), 0x1000, R | W) == AMD_VI_PT_OK);

    /* Device 0401h gets the range blocks but not the select blocks. */
    base_policy(&policy);
    CHECK(amd_vi_pt_policy_add_ivmd(&policy, &d, 0, 0x0401) == AMD_VI_PT_OK && policy.count == 5);
    CHECK(policy.spans[2].first == 0x7b000000 && policy.spans[3].first == 0xfed80000 &&
          policy.spans[4].first == 0x7c200000);
    base_policy(&policy);
    CHECK(amd_vi_pt_policy_add_ivmd(&policy, &d, 1, 0x0400) == AMD_VI_PT_OK && policy.count == 4);
    CHECK(policy.spans[2].kind == AMD_VI_SPAN_FORBIDDEN && policy.spans[3].first == 0x7c100000);

    /* Firmware asking for device access to private memory, to a hole, or
     * beyond the address width is reported, and the policy keeps none of
     * the call's blocks (the first block of each call is acceptable). */
#define CONFLICT(start, length, why) do { \
        memset(&d, 0, sizeof(d)); d.status = AMD_VI_IVRS_OK; \
        add_block(&d, 0x20, 0x07, 0, 0xffff, 0, UINT64_C(0x7a000000), 0x1000); \
        add_block(&d, 0x20, 0x07, 0, 0xffff, 0, (start), (length)); \
        base_policy(&policy); before = policy; \
        CHECK(amd_vi_pt_policy_add_ivmd(&policy, &d, 0, 0x0400) == AMD_VI_PT_##why); \
        CHECK(policy.count == before.count && memcmp(&before.spans[0], &policy.spans[0], 2 * sizeof(AmdViSpan)) == 0); \
    } while (0)
    CONFLICT(UINT64_C(0x1ff000), 0x1000, SPAN_CONFLICT);            /* hypervisor private */
    CONFLICT(UINT64_C(0xff800), 0x1000, SPAN_CONFLICT);             /* rounds out into private */
    CONFLICT(UINT64_C(0x7a000800), 0x1000, SPAN_CONFLICT);          /* another, different unity range */
    CONFLICT(UINT64_C(0xfee00000), 0x1000, MSI_HOLE);
    CONFLICT(UINT64_C(0xfd00000000), 0x1000, HT_HOLE);
    CONFLICT(BIT(48), 0x1000, SPA_RANGE);
    CONFLICT(UINT64_C(0xfffffffffffff800), 0x800, SPA_RANGE);       /* rounds out to the last page of the space */
#undef CONFLICT
    /* And the other way round: private memory declared over a unity range. */
    memset(&d, 0, sizeof(d)); d.status = AMD_VI_IVRS_OK;
    add_block(&d, 0x20, 0x07, 0, 0xffff, 0, UINT64_C(0x7a000000), 0x1000);
    add_block(&d, 0x20, 0x00, 0, 0xffff, 0, UINT64_C(0x7a000000), 0x1000);  /* same memory: never map */
    base_policy(&policy);
    CHECK(amd_vi_pt_policy_add_ivmd(&policy, &d, 0, 0x0400) == AMD_VI_PT_SPAN_CONFLICT && policy.count == 2);
    d.unity_count = 1;
    CHECK(amd_vi_pt_policy_add_ivmd(&policy, &d, 0, 0x0400) == AMD_VI_PT_OK && policy.count == 3);
    CHECK(amd_vi_pt_policy_add_private(&policy, UINT64_C(0x7a000800), 1) == AMD_VI_PT_SPAN_CONFLICT && policy.count == 3);
    CHECK(amd_vi_pt_policy_add_private(&policy, UINT64_C(0x7a001000), 1) == AMD_VI_PT_OK && policy.count == 4);
    /* A unity range that names a frame of the tree itself. */
    memset(&d, 0, sizeof(d)); d.status = AMD_VI_IVRS_OK;
    add_block(&d, 0x20, 0x07, 0, 0xffff, 0, UINT64_C(0x7a000000), 0x1000);
    add_block(&d, 0x20, 0x07, 0, 0xffff, 0, POOL_SPA + 0x3000, 0x1000);
    base_policy(&policy);
    CHECK(amd_vi_pt_policy_add_ivmd(&policy, &d, 0, 0x0400) == AMD_VI_PT_OK);
    fresh(&pt, &policy, POOL_PAGES, 4, 4);
    {
        const AmdViPt was = pt;
        snapshot();
        CHECK(amd_vi_pt_map_unity(&pt) == AMD_VI_PT_TABLE_FRAME);
        CHECK(memcmp(pool_before, pool, sizeof(pool)) == 0 && memcmp(&was, &pt, sizeof(was)) == 0);
    }

    /* Two unity ranges that each fit the free pool but not together:
     * level 3 + level 2 + level 1 each, five pages free. */
    memset(&d, 0, sizeof(d)); d.status = AMD_VI_IVRS_OK;
    add_block(&d, 0x20, 0x07, 0, 0xffff, 0, UINT64_C(0x7a000000), 0x1000);
    add_block(&d, 0x20, 0x07, 0, 0xffff, 0, UINT64_C(0x8000000000), 0x1000);
    base_policy(&policy);
    CHECK(amd_vi_pt_policy_add_ivmd(&policy, &d, 0, 0x0400) == AMD_VI_PT_OK);
    fresh(&pt, &policy, 6, 4, 4);
    {
        const AmdViPt was = pt;
        snapshot();
        CHECK(amd_vi_pt_map_unity(&pt) == AMD_VI_PT_POOL_EXHAUSTED);
        CHECK(memcmp(pool_before, pool, sizeof(pool)) == 0 && memcmp(&was, &pt, sizeof(was)) == 0);
    }
    fresh(&pt, &policy, 7, 4, 4);
    CHECK(amd_vi_pt_map_unity(&pt) == AMD_VI_PT_OK && pt.pages_used == 7);
    expect(&pt, UINT64_C(0x7a000000), UINT64_C(0x7a000000), R | W);
    expect(&pt, UINT64_C(0x8000000000), UINT64_C(0x8000000000), R | W);
    CHECK(amd_vi_pt_map_unity(NULL) == AMD_VI_PT_NULL_ARGUMENT);

    /* Policy bounds and arguments. */
    CHECK(amd_vi_pt_policy_init(&policy, 48) == AMD_VI_PT_OK);
    for (unsigned i = 0; i < AMD_VI_PT_POLICY_MAX_SPANS; ++i)
        CHECK(amd_vi_pt_policy_add_private(&policy, 0x100000 + i * UINT64_C(0x2000), 0x1000) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_policy_add_private(&policy, 0x900000, 0x1000) == AMD_VI_PT_POLICY_FULL);
    CHECK(amd_vi_pt_policy_add_private(&policy, 0x100000, 0x1000) == AMD_VI_PT_OK);   /* already present */
    CHECK(policy.count == AMD_VI_PT_POLICY_MAX_SPANS);
    /* A full policy still starts a tree, and its last span is enforced. */
    fresh(&pt, &policy, POOL_PAGES, 4, 4);
    REFUSED_MAP(&pt, 0x10000, 0x100000 + (AMD_VI_PT_POLICY_MAX_SPANS - 1) * UINT64_C(0x2000), 0x1000, R, PRIVATE_FRAME);
    CHECK(amd_vi_pt_map(&pt, 0x10000, 0x101000, 0x1000, R) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_policy_init(&policy, 48) == AMD_VI_PT_OK && policy.count == 0);
    CHECK(amd_vi_pt_policy_add_private(&policy, 0x100000, 0) == AMD_VI_PT_EMPTY);
    CHECK(amd_vi_pt_policy_add_private(&policy, UINT64_C(0xfffffffffffff000), 0x1001) == AMD_VI_PT_OVERFLOW);
    CHECK(amd_vi_pt_policy_add_private(NULL, 0x100000, 0x1000) == AMD_VI_PT_NULL_ARGUMENT && policy.count == 0);
    CHECK(amd_vi_pt_policy_add_ivmd(NULL, &d, 0, 0x0400) == AMD_VI_PT_NULL_ARGUMENT);
    CHECK(amd_vi_pt_policy_add_ivmd(&policy, NULL, 0, 0x0400) == AMD_VI_PT_NULL_ARGUMENT);
    d.status = AMD_VI_IVRS_BAD_CHECKSUM;
    CHECK(amd_vi_pt_policy_add_ivmd(&policy, &d, 0, 0x0400) == AMD_VI_PT_NULL_ARGUMENT && policy.count == 0);
    CHECK(amd_vi_pt_policy_init(&policy, 12) == AMD_VI_PT_ADDRESS_WIDTH);
    CHECK(amd_vi_pt_policy_init(&policy, 53) == AMD_VI_PT_ADDRESS_WIDTH);
    CHECK(amd_vi_pt_policy_add_private(&policy, 0x100000, 0x1000) == AMD_VI_PT_ADDRESS_WIDTH);
    /* A policy without a valid width starts no tree. */
    CHECK(amd_vi_pt_init(&pt, &policy, pool, POOL_SPA, POOL_PAGES, 4, 4) == AMD_VI_PT_ADDRESS_WIDTH);
    CHECK(pt.root_level == 0 && pt.pages == NULL && policy.sealed == 0);
    CHECK(amd_vi_pt_map(&pt, 0x10000, UINT64_C(0xa0000000), 0x1000, R) == AMD_VI_PT_NULL_ARGUMENT);
    CHECK(amd_vi_pt_map_unity(&pt) == AMD_VI_PT_NULL_ARGUMENT);
    CHECK(strcmp(amd_vi_pt_status_name(AMD_VI_PT_ADDRESS_WIDTH), "ADDRESS_WIDTH") == 0);
    CHECK(amd_vi_pt_policy_init(NULL, 48) == AMD_VI_PT_NULL_ARGUMENT);
    CHECK(amd_vi_pt_policy_init(&policy, 36) == AMD_VI_PT_OK);
    /* The tables themselves must lie within the address width: the last
     * pool page just beyond 2^36 is refused, just inside is accepted. */
    memset(pool, 0xa5, sizeof(pool));
    snapshot();
    CHECK(amd_vi_pt_init(&pt, &policy, pool, BIT(40), 4, 4, 4) == AMD_VI_PT_POOL);
    CHECK(amd_vi_pt_init(&pt, &policy, pool, BIT(36) - 0x3000, 4, 4, 4) == AMD_VI_PT_POOL);
    CHECK(pt.root_level == 0 && policy.sealed == 0 && memcmp(pool_before, pool, sizeof(pool)) == 0);
    CHECK(amd_vi_pt_init(&pt, &policy, pool, BIT(36) - 0x4000, 4, 4, 4) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_policy_init(&policy, 36) == AMD_VI_PT_OK);
    /* An object whose span count no policy function could have produced
     * is not copied: the copy would run past the tree's own array. */
    {
        struct { AmdViPt pt; uint64_t canary[8]; } guarded;
        memset(&guarded, 0x5a, sizeof(guarded));
        policy.count = AMD_VI_PT_POLICY_MAX_SPANS + 1;
        CHECK(amd_vi_pt_init(&guarded.pt, &policy, pool, POOL_SPA, POOL_PAGES, 4, 4) == AMD_VI_PT_POLICY_FULL);
        CHECK(guarded.pt.root_level == 0 && guarded.pt.pages == NULL && policy.sealed == 0);
        for (unsigned i = 0; i < 8; ++i) CHECK(guarded.canary[i] == UINT64_C(0x5a5a5a5a5a5a5a5a));
        CHECK(guarded.pt.rules.count == UINT32_C(0x5a5a5a5a));
        CHECK(amd_vi_pt_policy_init(&policy, 36) == AMD_VI_PT_OK);
    }
    fresh(&pt, &policy, POOL_PAGES, 4, 4);
    REFUSED_MAP(&pt, 0x10000, BIT(36), 0x1000, R, SPA_RANGE);
    CHECK(amd_vi_pt_map(&pt, 0x10000, BIT(36) - 0x1000, 0x1000, R) == AMD_VI_PT_OK);
}

/* No present leaf in the tree targets [first, last] with a permission
 * outside @p allowed. */
static void expect_ceiling(const AmdViPt *pt, uint64_t first, uint64_t last, unsigned allowed)
{
    for (size_t i = 0; i < (size_t)pt->pages_used * 512; ++i) {
        const uint64_t e = pool[i], target = e & FRAME;
        if (!(e & 1) || ((e >> 9) & 7) != 0 || target < first || target > last) continue;
        CHECK(!((e & BIT(61)) && !(allowed & R)));
        CHECK(!((e & BIT(62)) && !(allowed & W)));
    }
}

/* Table 113 with Unity=0: "any virtual address translation may be used",
 * yet IR and IW still say what the device may do with the memory block. A
 * block that is readable but not writeable must not become writable
 * because the caller picked another DVA for it. */
static void ivmd_permissions(void)
{
    static AmdViIvrs d;
    AmdViPt pt;
    AmdViPtPolicy policy;
    memset(&d, 0, sizeof(d));
    d.status = AMD_VI_IVRS_OK;
    add_block(&d, 0x21, 0x02, 0x0400, 0x0400, 0, 0x300000, 0x1000);            /* IR alone: read only, any DVA */
    add_block(&d, 0x21, 0x04, 0x0400, 0x0400, 0, UINT64_C(0x310800), 0x1000);  /* IW alone, rounds out to two pages */
    add_block(&d, 0x21, 0x06, 0x0400, 0x0400, 0, 0x320000, 0x1000);            /* IR and IW: nothing withheld */

    /* The review's counterexample: an otherwise empty policy. */
    CHECK(amd_vi_pt_policy_init(&policy, 48) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_policy_add_ivmd(&policy, &d, 0, 0x0400) == AMD_VI_PT_OK && policy.count == 2);
    CHECK(policy.spans[0].kind == AMD_VI_SPAN_LIMITED && policy.spans[0].first == 0x300000 &&
          policy.spans[0].last == 0x300fff && policy.spans[0].perms == R);
    CHECK(policy.spans[1].kind == AMD_VI_SPAN_LIMITED && policy.spans[1].first == 0x310000 &&
          policy.spans[1].last == 0x311fff && policy.spans[1].perms == W);
    fresh(&pt, &policy, POOL_PAGES, 4, 4);
    REFUSED_MAP(&pt, 0x200000, 0x300000, 0x1000, R | W, IVMD_PERMISSION);   /* the counterexample */
    REFUSED_MAP(&pt, 0x200000, 0x300000, 0x1000, W, IVMD_PERMISSION);
    REFUSED_MAP(&pt, 0x300000, 0x300000, 0x1000, R | W, IVMD_PERMISSION);   /* the identity is no exception */
    REFUSED_MAP(&pt, 0x200000, 0x2ff000, 0x2000, R | W, IVMD_PERMISSION);   /* runs into it */
    REFUSED_MAP(&pt, 0x200000, 0x300000, 0x2000, R | W, IVMD_PERMISSION);   /* runs out of it */
    CHECK(leaves(&pt) == 0 && pt.pages_used == 1);
    /* Read only, it may be mapped, at any DVA and more than once. */
    CHECK(amd_vi_pt_map(&pt, 0x200000, 0x300000, 0x1000, R) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_map(&pt, 0x300000, 0x300000, 0x1000, R) == AMD_VI_PT_OK);
    expect(&pt, 0x200000, 0x300000, R);
    expect(&pt, 0x300000, 0x300000, R);
    /* The write-only block, both of its rounded-out pages. */
    REFUSED_MAP(&pt, 0x400000, 0x310000, 0x1000, R, IVMD_PERMISSION);
    REFUSED_MAP(&pt, 0x400000, 0x311000, 0x1000, R | W, IVMD_PERMISSION);
    CHECK(amd_vi_pt_map(&pt, 0x400000, 0x310000, 0x2000, W) == AMD_VI_PT_OK);
    expect(&pt, 0x401000, 0x311000, W);
    /* Neighbouring frames and the IR=IW=1 block carry no limit. */
    CHECK(amd_vi_pt_map(&pt, 0x500000, 0x2ff000, 0x1000, R | W) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_map(&pt, 0x501000, 0x301000, 0x1000, R | W) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_map(&pt, 0x502000, 0x312000, 0x1000, R | W) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_map(&pt, 0x503000, 0x320000, 0x1000, R | W) == AMD_VI_PT_OK);
    CHECK(leaves(&pt) == 8);
    expect_ceiling(&pt, 0x300000, 0x300fff, R);
    expect_ceiling(&pt, 0x310000, 0x311fff, W);
    /* The blocks name device 0400h only. */
    CHECK(amd_vi_pt_policy_init(&policy, 48) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_policy_add_ivmd(&policy, &d, 0, 0x0401) == AMD_VI_PT_OK && policy.count == 0);

    /* Blocks that overlap: each limit applies. Read only for every device
     * and write only for this one leaves no permission at all. */
    memset(&d, 0, sizeof(d)); d.status = AMD_VI_IVRS_OK;
    add_block(&d, 0x20, 0x02, 0, 0xffff, 0, 0x300000, 0x2000);
    add_block(&d, 0x21, 0x04, 0x0400, 0x0400, 0, 0x301000, 0x1000);
    add_block(&d, 0x20, 0x00, 0, 0xffff, 0, 0x300000, 0x1000);   /* and never map the first page */
    CHECK(amd_vi_pt_policy_init(&policy, 48) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_policy_add_private(&policy, 0x301000, 0x1000) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_policy_add_ivmd(&policy, &d, 0, 0x0400) == AMD_VI_PT_OK && policy.count == 4);
    fresh(&pt, &policy, POOL_PAGES, 4, 4);
    REFUSED_MAP(&pt, 0x200000, 0x300000, 0x1000, R, IVMD_FORBIDDEN);
    REFUSED_MAP(&pt, 0x200000, 0x301000, 0x1000, R, PRIVATE_FRAME);
    CHECK(amd_vi_pt_policy_init(&policy, 48) == AMD_VI_PT_OK);
    d.unity_count = 2;
    CHECK(amd_vi_pt_policy_add_ivmd(&policy, &d, 0, 0x0400) == AMD_VI_PT_OK && policy.count == 2);
    fresh(&pt, &policy, POOL_PAGES, 4, 4);
    REFUSED_MAP(&pt, 0x200000, 0x301000, 0x1000, R, IVMD_PERMISSION);
    REFUSED_MAP(&pt, 0x200000, 0x301000, 0x1000, W, IVMD_PERMISSION);
    REFUSED_MAP(&pt, 0x200000, 0x301000, 0x1000, R | W, IVMD_PERMISSION);
    CHECK(amd_vi_pt_map(&pt, 0x200000, 0x300000, 0x1000, R) == AMD_VI_PT_OK);

    /* A unity block and a non-unity block on the same memory agree only
     * when the limit grants what the identity must carry; either order. */
#define UNITY_VS_LIMIT(unity_flags, limit_flags, unity_first, want, spans) do { \
        memset(&d, 0, sizeof(d)); d.status = AMD_VI_IVRS_OK; \
        add_block(&d, 0x21, (unity_first) ? (unity_flags) : (limit_flags), 0x0400, 0x0400, 0, 0x300000, 0x2000); \
        add_block(&d, 0x20, (unity_first) ? (limit_flags) : (unity_flags), 0, 0xffff, 0, 0x301000, 0x2000); \
        CHECK(amd_vi_pt_policy_init(&policy, 48) == AMD_VI_PT_OK); \
        CHECK(amd_vi_pt_policy_add_ivmd(&policy, &d, 0, 0x0400) == AMD_VI_PT_##want && policy.count == (spans)); \
    } while (0)
    UNITY_VS_LIMIT(0x03, 0x02, 1, OK, 2);              /* unity read only, limit read only */
    UNITY_VS_LIMIT(0x03, 0x02, 0, OK, 2);
    UNITY_VS_LIMIT(0x07, 0x02, 1, SPAN_CONFLICT, 0);   /* unity must be writable, limit says not writeable */
    UNITY_VS_LIMIT(0x07, 0x02, 0, SPAN_CONFLICT, 0);
    UNITY_VS_LIMIT(0x05, 0x02, 1, SPAN_CONFLICT, 0);   /* write-only identity under a read-only limit */
    UNITY_VS_LIMIT(0x05, 0x02, 0, SPAN_CONFLICT, 0);
    UNITY_VS_LIMIT(0x08, 0x04, 1, SPAN_CONFLICT, 0);   /* exclusion range is read-write */
#undef UNITY_VS_LIMIT
    CHECK(strcmp(amd_vi_pt_status_name(AMD_VI_PT_SPAN_CONFLICT), "SPAN_CONFLICT") == 0);
}

/* The pool is never overrun and a request that fits is never refused. */
static void pool_accounting(void)
{
    AmdViPt pt;
    AmdViPtPolicy policy;
    const uint64_t ram = UINT64_C(0xa0000000);
    base_policy(&policy);

    /* Three 2 MB chunks under one level 2 table: level 3 + level 2 + three
     * level 1 tables = 5 new pages. Five free pages suffice; four do not. */
    fresh(&pt, &policy, 5, 4, 4);
    REFUSED_MAP(&pt, 0x1ff000, ram, 0x202000, R | W, POOL_EXHAUSTED);
    fresh(&pt, &policy, 6, 4, 4);
    CHECK(amd_vi_pt_map(&pt, 0x1ff000, ram, 0x202000, R | W) == AMD_VI_PT_OK);
    CHECK(pt.pages_used == 6 && leaves(&pt) == 0x202);
    expect(&pt, 0x1ff000, ram, R | W);
    expect(&pt, 0x200000, ram + 0x1000, R | W);
    expect(&pt, 0x3ff000, ram + 0x200000, R | W);
    expect(&pt, 0x400000, ram + 0x201000, R | W);
    expect_hole(&pt, 0x401000);
    /* Full pool: a page under existing tables still fits, a new table not. */
    CHECK(amd_vi_pt_map(&pt, 0x401000, ram + 0x300000, 0x1000, R) == AMD_VI_PT_OK && pt.pages_used == 6);
    REFUSED_MAP(&pt, 0x600000, ram + 0x400000, 0x1000, R, POOL_EXHAUSTED);
    REFUSED_MAP(&pt, 0x5ff000, ram + 0x400000, 0x2000, R, POOL_EXHAUSTED);
    expect_hole(&pt, 0x5ff000);

    /* Across a 1 GB boundary on a fresh tree: level 3, two level 2, two
     * level 1 = 5; and across a 512 GB boundary: two of each = 6. */
    fresh(&pt, &policy, 5, 4, 4);
    REFUSED_MAP(&pt, UINT64_C(0x3ffff000), ram, 0x2000, R, POOL_EXHAUSTED);
    fresh(&pt, &policy, 6, 4, 4);
    CHECK(amd_vi_pt_map(&pt, UINT64_C(0x3ffff000), ram, 0x2000, R) == AMD_VI_PT_OK && pt.pages_used == 6);
    fresh(&pt, &policy, 6, 4, 4);
    REFUSED_MAP(&pt, UINT64_C(0x7ffffff000), ram, 0x2000, R, POOL_EXHAUSTED);
    fresh(&pt, &policy, 7, 4, 4);
    CHECK(amd_vi_pt_map(&pt, UINT64_C(0x7ffffff000), ram, 0x2000, R) == AMD_VI_PT_OK && pt.pages_used == 7);
    expect(&pt, UINT64_C(0x7ffffff000), ram, R);
    expect(&pt, UINT64_C(0x8000000000), ram + 0x1000, R);
    /* The untouched part of the pool still holds the 0xa5 fill. */
    fresh(&pt, &policy, 4, 4, 4);
    CHECK(amd_vi_pt_map(&pt, 0x10000, ram, 0x1000, R) == AMD_VI_PT_OK && pt.pages_used == 4);
    CHECK(pool[4 * 512] == UINT64_C(0xa5a5a5a5a5a5a5a5) && pool[POOL_PAGES * 512 - 1] == UINT64_C(0xa5a5a5a5a5a5a5a5));
}

static void levels(void)
{
    AmdViPt pt;
    AmdViPtPolicy policy;
    const uint64_t ram = UINT64_C(0xa0000000);
    base_policy(&policy);

    /* Six levels: the whole 64-bit DVA space, root indexed by bits 63:57. */
    fresh(&pt, &policy, POOL_PAGES, 6, 6);
    CHECK(amd_vi_pt_map(&pt, UINT64_C(0xffff800000000000), ram, 0x1000, R | W) == AMD_VI_PT_OK);
    CHECK(pt.pages_used == 6);
    CHECK(pool[127] == ((POOL_SPA + 0x1000) | (UINT64_C(5) << 9) | BIT(61) | BIT(62) | 1));
    expect(&pt, UINT64_C(0xffff800000000000), ram, R | W);
    CHECK(amd_vi_pt_map(&pt, UINT64_C(0xfffffffffffff000), ram + 0x1000, 0x1000, R) == AMD_VI_PT_OK);
    expect(&pt, UINT64_C(0xfffffffffffff000), ram + 0x1000, R);
    REFUSED_MAP(&pt, UINT64_C(0xffffffffffffe000), ram + 0x2000, 0x3000, R, OVERFLOW);
    CHECK(amd_vi_pt_unmap(&pt, UINT64_C(0xfffffffffffff000), 0x1000) == AMD_VI_PT_OK);
    expect_hole(&pt, UINT64_C(0xfffffffffffff000));
    refused_unmap(&pt, UINT64_C(0xfffffffffffff000), 0x2000, AMD_VI_PT_OVERFLOW);
    CHECK(amd_vi_pt_map(&pt, UINT64_C(0x1000000000000), ram + 0x3000, 0x1000, R) == AMD_VI_PT_OK);
    expect(&pt, UINT64_C(0x1000000000000), ram + 0x3000, R);

    /* Five and three levels: the span is 2^(12+9L). */
    fresh(&pt, &policy, POOL_PAGES, 5, 5);
    CHECK(amd_vi_pt_map(&pt, BIT(57) - 0x1000, ram, 0x1000, R) == AMD_VI_PT_OK && pt.pages_used == 5);
    expect(&pt, BIT(57) - 0x1000, ram, R);
    REFUSED_MAP(&pt, BIT(57), ram, 0x1000, R, DVA_RANGE);
    fresh(&pt, &policy, POOL_PAGES, 3, 4);
    CHECK(amd_vi_pt_map(&pt, BIT(39) - 0x1000, ram, 0x1000, R) == AMD_VI_PT_OK && pt.pages_used == 3);
    expect(&pt, BIT(39) - 0x1000, ram, R);
    REFUSED_MAP(&pt, BIT(39), ram, 0x1000, R, DVA_RANGE);
    expect_hole(&pt, BIT(39));
    /* One level: the root is the leaf table, 2 MB of DVA, no allocation. */
    fresh(&pt, &policy, 1, 1, 4);
    CHECK(amd_vi_pt_map(&pt, 0x1ff000, ram, 0x1000, W) == AMD_VI_PT_OK && pt.pages_used == 1);
    CHECK(pool[511] == (ram | BIT(62) | 1));
    expect(&pt, 0x1ff000, ram, W);
    REFUSED_MAP(&pt, 0x200000, ram, 0x1000, W, DVA_RANGE);

    /* Init refusals leave an unusable tree and an unsealed policy. */
    base_policy(&policy);
    memset(pool, 0xa5, sizeof(pool));
    snapshot();
    CHECK(amd_vi_pt_init(&pt, &policy, pool, POOL_SPA, 8, 0, 4) == AMD_VI_PT_LEVEL);
    CHECK(amd_vi_pt_init(&pt, &policy, pool, POOL_SPA, 8, 5, 4) == AMD_VI_PT_LEVEL);
    CHECK(amd_vi_pt_init(&pt, &policy, pool, POOL_SPA, 8, 3, 3) == AMD_VI_PT_LEVEL);
    CHECK(amd_vi_pt_init(&pt, &policy, pool, POOL_SPA, 8, 7, 7) == AMD_VI_PT_LEVEL);
    CHECK(amd_vi_pt_init(&pt, &policy, pool, POOL_SPA, 0, 4, 4) == AMD_VI_PT_POOL);
    CHECK(amd_vi_pt_init(&pt, &policy, pool, POOL_SPA + 0x800, 8, 4, 4) == AMD_VI_PT_POOL);
    CHECK(amd_vi_pt_init(&pt, &policy, pool, 0, 8, 4, 4) == AMD_VI_PT_POOL);
    CHECK(amd_vi_pt_init(&pt, &policy, pool, BIT(52) - 0x1000, 2, 4, 4) == AMD_VI_PT_POOL);
    CHECK(amd_vi_pt_init(&pt, &policy, NULL, POOL_SPA, 8, 4, 4) == AMD_VI_PT_NULL_ARGUMENT);
    CHECK(amd_vi_pt_init(&pt, NULL, pool, POOL_SPA, 8, 4, 4) == AMD_VI_PT_NULL_ARGUMENT);
    CHECK(amd_vi_pt_init(NULL, &policy, pool, POOL_SPA, 8, 4, 4) == AMD_VI_PT_NULL_ARGUMENT);
    CHECK(memcmp(pool_before, pool, sizeof(pool)) == 0);
    CHECK(pt.root_level == 0 && pt.pages == NULL && policy.sealed == 0 && policy.count == 2);
    CHECK(amd_vi_pt_map(&pt, 0x10000, ram, 0x1000, R) == AMD_VI_PT_NULL_ARGUMENT);
    CHECK(amd_vi_pt_unmap(&pt, 0x10000, 0x1000) == AMD_VI_PT_NULL_ARGUMENT);
    CHECK(amd_vi_pt_map_unity(&pt) == AMD_VI_PT_NULL_ARGUMENT);
    CHECK(memcmp(pool_before, pool, sizeof(pool)) == 0);
}

/* The rules a tree was created with are the rules of every later request.
 * The review's sequence was: map a frame, then declare it private; the
 * policy accepted the change and the translation stayed. */
static void rules_are_fixed(void)
{
    static AmdViIvrs d;
    AmdViPt pt;
    AmdViPtPolicy policy, sealed;
    const uint64_t frame = UINT64_C(0x80000000);
    memset(&d, 0, sizeof(d));
    d.status = AMD_VI_IVRS_OK;
    add_block(&d, 0x21, 0x07, 0x0400, 0x0400, 0, UINT64_C(0x7a000000), 0x1000);   /* unity, read-write */
    add_block(&d, 0x21, 0x00, 0x0400, 0x0400, 0, frame, 0x1000);                  /* never map, device 0400h */

    base_policy(&policy);
    CHECK(amd_vi_pt_policy_add_ivmd(&policy, &d, 0, 0x0500) == AMD_VI_PT_OK && policy.count == 2 && !policy.sealed);
    fresh(&pt, &policy, POOL_PAGES, 4, 4);
    CHECK(amd_vi_pt_map(&pt, 0x10000, frame, 0x1000, R | W) == AMD_VI_PT_OK);

    /* Every way of adding a rule is refused by name and stores nothing. */
    memcpy(&sealed, &policy, sizeof(sealed));
    CHECK(amd_vi_pt_policy_add_private(&policy, frame, 0x1000) == AMD_VI_PT_POLICY_SEALED);
    CHECK(amd_vi_pt_policy_add_ivmd(&policy, &d, 0, 0x0400) == AMD_VI_PT_POLICY_SEALED);
    CHECK(amd_vi_pt_policy_add_ivmd(&policy, &d, 0, 0x0500) == AMD_VI_PT_POLICY_SEALED);   /* no block applies */
    CHECK(amd_vi_pt_policy_add_private(&policy, 0x100000, 0x100000) == AMD_VI_PT_POLICY_SEALED); /* already held */
    CHECK(memcmp(&sealed, &policy, sizeof(sealed)) == 0);
    CHECK(strcmp(amd_vi_pt_status_name(AMD_VI_PT_POLICY_SEALED), "POLICY_SEALED") == 0);
    /* The translation the refused rule was aimed at is one the tree's
     * rules allow, and is still there. */
    expect(&pt, 0x10000, frame, R | W);

    /* Starting over in the caller's object does not reach the tree: it
     * keeps refusing what its rules refuse and allowing what they allow. */
    CHECK(amd_vi_pt_policy_init(&policy, 48) == AMD_VI_PT_OK && policy.count == 0 && !policy.sealed);
    CHECK(amd_vi_pt_policy_add_private(&policy, frame, 0x1000) == AMD_VI_PT_OK);
    REFUSED_MAP(&pt, 0x500000, 0x100000, 0x1000, R | W, PRIVATE_FRAME);
    CHECK(amd_vi_pt_map(&pt, 0x11000, frame + 0x1000, 0x1000, R) == AMD_VI_PT_OK);
    CHECK(pt.rules.count == 2 && pt.rules.spans[0].first == 0x100000 && pt.rules.spans[1].first == 0x7f000000);

    /* The late rule takes effect in a new tree made from a new policy. */
    fresh(&pt, &policy, POOL_PAGES, 4, 4);
    REFUSED_MAP(&pt, 0x10000, frame, 0x1000, R | W, PRIVATE_FRAME);
    CHECK(amd_vi_pt_map(&pt, 0x500000, 0x100000, 0x1000, R | W) == AMD_VI_PT_OK);

    /* A unity range stays required whatever happens to the caller's
     * policy afterwards: unmap has no policy argument to be handed an
     * empty one. */
    base_policy(&policy);
    CHECK(amd_vi_pt_policy_add_ivmd(&policy, &d, 0, 0x0400) == AMD_VI_PT_OK && policy.count == 4);
    fresh(&pt, &policy, POOL_PAGES, 4, 4);
    CHECK(amd_vi_pt_map_unity(&pt) == AMD_VI_PT_OK);
    CHECK(amd_vi_pt_policy_init(&policy, 48) == AMD_VI_PT_OK);
    refused_unmap(&pt, UINT64_C(0x7a000000), 0x1000, AMD_VI_PT_UNITY_REQUIRED);
    REFUSED_MAP(&pt, 0x10000, frame, 0x1000, R, IVMD_FORBIDDEN);
    expect(&pt, UINT64_C(0x7a000000), UINT64_C(0x7a000000), R | W);

    /* One sealed policy may start a second tree with the same rules. */
    base_policy(&policy);
    fresh(&pt, &policy, POOL_PAGES, 4, 4);
    fresh(&pt, &policy, 8, 3, 4);
    REFUSED_MAP(&pt, 0x10000, 0x100000, 0x1000, R, PRIVATE_FRAME);
}

int main(void)
{
    map_and_unmap();
    private_frames();
    holes();
    ivmd_ranges();
    ivmd_permissions();
    pool_accounting();
    levels();
    rules_are_fixed();
    puts("PASS: I/O page tables walk per section 2.2.3; private, table, forbidden and hole frames are never mapped; refusals change nothing.");
    return 0;
}
