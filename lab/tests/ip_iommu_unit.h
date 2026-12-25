/** @file What an IOMMU does with one access of a device, for ip_iommu_map_test.c and ip_iommu_start_test.c.
 *
 * Made from 48882 Rev. 3.11 ("p." is a physical page of it) and from none of the headers under test. Unlike
 * ip_iommu_check() it says nothing about what is wanted: it follows the tables as the unit would, also where
 * they are made in a way that the hypervisor never uses, such as V = 0 or a skipped level. It is kinder than
 * a real unit in one thing: it caches nothing here. */
#ifndef HV_IP_IOMMU_UNIT_H
#define HV_IP_IOMMU_UNIT_H
#include <stdint.h>

/** A page of memory at a physical address, NULL where the test has none. */
static const uint64_t *unit_page(uint64_t at);

enum { UnitPasses = 1, UnitFaults, UnitEntryIllegal }; /* and the event that the last two leave: codes 2 and 1 */
typedef struct {
    uint32_t how;
    uint64_t to; /**< of UnitPasses */
} UnitGo;

/** The addresses from FD_0000_0000h to FF_FFFF_FFFFh while they are special (p. 51 Table 3).
 * @param e the device table entry.
 * @return 1: the access reaches no memory, whatever the tables say; 0: the tables alone decide. */
static int unit_special(const uint64_t *e, uint64_t at)
{
    if (at < UINT64_C(0xfd00000000) || at > UINT64_C(0xffffffffff)) return 0;
    if (at < UINT64_C(0xfdf9000000)) return 1; /* an interrupt, or a request that is not allowed (p. 161 Table 64) */
    if (at >= UINT64_C(0xfdf9100000) && at < UINT64_C(0xfdf9200000)) return (e[1] >> 40 & 3) != 3; /* SysMgt (p. 68) */
    if (at >= UINT64_C(0xfdfc000000) && at < UINT64_C(0xfdfe000000)) return (e[1] >> 35 & 3) != 2; /* IoCtl (p. 69) */
    return 0; /* FD_FB00_0000h to FD_FBFF_FFFFh too: that is so with HtAtsResv = 0, and it is the worse case */
}
/** An access without a PASID that is not called translated.
 * @param base     register 0000h: base 51:12, size 8:0 (p. 214).
 * @param levels   the most that the unit has (HATS, p. 227).
 * @param ordinary HTRangeIgnore: the addresses from FD_0000_0000h to FF_FFFF_FFFFh are memory (pp. 51, 250). */
static UnitGo unit_go(uint64_t base, uint32_t levels, int ordinary, uint32_t device, uint64_t at, int write)
{
    static const UnitGo fault = {UnitFaults, 0}, illegal = {UnitEntryIllegal, 0};
    UnitGo go = {UnitPasses, at};
    const uint64_t place = UINT64_C(0x000ffffffffff000);
    if (device * 32 >= ((base & 0x1ff) + 1) * 4096) return fault; /* denied (p. 61) */
    const uint64_t *t = unit_page((base & place) + device * 32 / 4096 * 4096);
    if (!t) return illegal;
    const uint64_t *e = t + device * 32 % 4096 / 8;
    if (!(e[0] & 1)) return go; /* V = 0 (p. 74) */
    if (e[0] & 0xc || e[0] >> 63 || (e[1] >> 35 & 3) == 3) return illegal; /* some of p. 144 */
    if (!ordinary && unit_special(e, at)) return fault;
    if (!(e[0] & 2)) return fault; /* TV = 0 (p. 74) */
    uint64_t rights = e[0], table = e[0] & place;
    uint32_t level = e[0] >> 9 & 7;
    if (!level) return rights >> (write ? 62 : 61) & 1 ? go : fault; /* no table: the address as it is (p. 73) */
    if (level == 7 || level > levels) return fault;
    if (level < 6 && at >> (12 + 9 * level)) return fault; /* bits above the root's (p. 81) */
    for (;;) {
        const uint32_t shift = 12 + 9 * (level - 1);
        t = unit_page(table);
        if (!t) return fault;
        const uint64_t d = t[at >> shift & 511];
        const uint32_t next = d >> 9 & 7;
        if (!(d & 1)) return fault;                                        /* PR (p. 82) */
        if (d >> 52 & (next && next != 7 ? 0x1ff : 0x7f)) return fault;    /* reserved (pp. 83, 85) */
        rights &= d;
        table = d & place;
        if (next == 7) return fault; /* pages of another size: the tests make none */
        if (!next) {
            const uint64_t low = (UINT64_C(1) << shift) - 1;
            if (table & low) return fault; /* not on its size (p. 81) */
            go.to = table | (at & low);
            return rights >> (write ? 62 : 61) & 1 ? go : fault; /* IW 62, IR 61 of all on the way (p. 81) */
        }
        if (next >= level) return fault; /* (p. 81) */
        for (uint32_t skipped = next + 1; skipped < level; ++skipped)
            if (at >> (12 + 9 * (skipped - 1)) & 511) return fault; /* (p. 81) */
        level = next;
    }
}
#endif
