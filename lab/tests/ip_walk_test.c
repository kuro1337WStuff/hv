/** @file Host test of firmware/ip_walk.h: tables of a guest in a small memory, in every paging mode
 * and with leaves of all sizes, and everything that has to end the walk. Offsets and bits are written
 * from AMD APM vol. 2 (24593 Rev. 3.46), physical pp. 509-513, 593-620, 692-693, 988 and 1247-1249, and
 * not from the header.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_walk_test.c */
#include <stdio.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#include "../../firmware/ip_walk.h"

#define CHECK(e) do { if (!(e)) { printf("line %d: failed: %s\n", __LINE__, #e); return 1; } } while (0)
static __declspec(align(4096)) uint8_t vmcb[4096];
static void put(unsigned at, uint64_t v) { memcpy(vmcb + at, &v, 8); }

/* Five tables, at physical 1000h to 5000h. */
static uint64_t memory[6][512];
static const uint64_t Linear = 0x00007ff6b5a43210;
enum { I4 = 0xff, I3 = 0x1da, I2 = 0x1ad, I1 = 0x43 }; /* its bits 47:39, 38:30, 29:21, 20:12 */

/** 64-bit code at CPL 3 with the PAT of a reset: 0 and 4 are WB, 1 and 5 WT, 2 and 6 UC-, 3 and 7 UC. */
static void fresh(void)
{
    memset(vmcb, 0, sizeof vmcb);
    memset(memory, 0, sizeof memory);
    vmcb[0x4cb] = 3;
    put(0x410, 0x02fbull << 16 | 0x33);
    put(0x420, 0x0cf3ull << 16 | 0x2b);
    put(0x4d0, 1 << 12 | 1 << 11 | 1 << 10 | 1 << 8);
    put(0x548, 0x20);
    put(0x550, 0x1000);
    put(0x558, 0x80010001);
    put(0x668, 0x0007040600070406);
    memory[1][I4] = 0x2007;
    memory[2][I3] = 0x3007;
    memory[3][I2] = 0x4007;
    memory[4][I1] = 0x8000123456789007; /* NX does not matter for a read */
}
static IpWalkStep ended;
/** @return the physical address; 0: the walk has ended as `ended` says. */
static uint64_t walk_on(IpWalkStep step, IpWalk *w)
{
    for (unsigned steps = 0; step == IpWalkOn; ++steps) {
        const uint64_t at = ip_walk_slot(w);
        if (steps == 5) return 2;
        if (at < 0x1000 || at >= 0x6000 || (at & 3)) return 1;
        step = ip_walk_step(vmcb, w, memory[at >> 12][at >> 3 & 511]);
    }
    ended = step;
    return step == IpWalkDone ? w->at : 0;
}
static uint64_t walk(uint64_t linear)
{
    IpWalk w;
    const IpWalkStep step = ip_walk_begin(vmcb, linear, &w);
    return walk_on(step, &w);
}
/** As the hypervisor walks for an order: by the CR3 that it names, whoever runs. */
static uint64_t walk_for(uint64_t cr3, uint64_t linear)
{
    IpWalk w;
    const IpWalkStep step = ip_walk_from(vmcb, cr3, 0, linear, &w);
    return walk_on(step, &w);
}

static int check_walk(void)
{
    uint64_t *const entry[4] = {&memory[1][I4], &memory[2][I3], &memory[3][I2], &memory[4][I1]};
    fresh();
    CHECK(walk(Linear) == 0x123456789210);
    CHECK(!walk(Linear + 0x1000) && !walk(0x0000800000000000) && !walk(0xffff7fffffffffff));
    memory[1][0x100] = 0x2007;
    CHECK(walk(0xffff800000000000 | (Linear & 0x7fffffffff)) == 0x123456789210);
    /* The same entries by an address that is not canonical. */
    CHECK(!walk(0x0000800000000000 | (Linear & 0x7fffffffff)) && !walk(0xffff7f8000000000 | (Linear & 0x7fffffffff)));
    for (unsigned i = 0; i < 4; ++i) {
        fresh(); *entry[i] &= ~1ull; CHECK(!walk(Linear) && ended == IpWalkAbsent);
        *entry[i] = 0xfffffffffffffffe; CHECK(!walk(Linear) && ended == IpWalkAbsent); /* the rest means nothing */
        fresh(); *entry[i] &= ~4ull; CHECK(!walk(Linear) && ended == IpWalkNo); /* the supervisor's */
        CHECK(walk_for(0x1000, Linear) == 0x123456789210);
        vmcb[0x4cb] = 0; CHECK(walk(Linear) == 0x123456789210);
        fresh(); *entry[i] |= 0x7ff0000000000e60; CHECK(walk(Linear) == 0x123456789210); /* A, D, and the software's */
        fresh(); *entry[i] |= 0x100;                                                     /* must be 0 in the first only */
        CHECK(i ? walk(Linear) == 0x123456789210 : !walk(Linear) && ended == IpWalkNo);
        fresh(); memory[4][I1] &= ~(1ull << 63); put(0x4d0, 1 << 12 | 1 << 10 | 1 << 8); /* without EFER.NXE */
        CHECK(walk(Linear) == 0x123456789210);
        *entry[i] |= 1ull << 63; CHECK(!walk(Linear) && ended == IpWalkNo);
        put(0x4d0, 1 << 12 | 1 << 11 | 1 << 10 | 1 << 8); CHECK(walk(Linear) == 0x123456789210);
        for (unsigned bits = 1; bits < 4; ++bits) { fresh(); *entry[i] |= bits << 3; CHECK(!walk(Linear)); }
    }
    /* The PAT bit of a 4 KiB leaf is bit 7; index 4 is WB after a reset. */
    fresh(); memory[4][I1] |= 0x80; CHECK(walk(Linear) == 0x123456789210);
    put(0x668, 0x0007040100070406); CHECK(!walk(Linear));
    memory[4][I1] &= ~0x80ull; CHECK(walk(Linear) == 0x123456789210);  /* bit 12 is of the address there */
    fresh(); memory[1][I4] = 0x87; CHECK(!walk(Linear));               /* no leaf there, whatever its address */
    /* 2 MiB and 1 GiB: the PAT bit is bit 12, and what lies above it must be 0. */
    fresh(); memory[3][I2] = 0x123456600087; CHECK(walk(Linear) == 0x123456643210);
    memory[3][I2] |= 0x1000; CHECK(walk(Linear) == 0x123456643210);
    put(0x668, 0x0007040100070406); CHECK(!walk(Linear));
    memory[3][I2] &= ~0x1000ull; CHECK(walk(Linear) == 0x123456643210); /* bit 7 is PS there, not PAT */
    for (unsigned bit = 13; bit < 21; ++bit) { fresh(); memory[3][I2] = 0x123456600087 | 1ull << bit; CHECK(!walk(Linear)); }
    fresh(); memory[2][I3] = 0x123440000087; CHECK(walk(Linear) == 0x123475a43210);
    for (unsigned bit = 13; bit < 30; ++bit) { fresh(); memory[2][I3] = 0x123440000087 | 1ull << bit; CHECK(!walk(Linear)); }
    /* CR3: a cache type, or a PCID in the same bits. */
    fresh(); put(0x550, 0x1008); CHECK(!walk(Linear));
    put(0x550, 0x1010); CHECK(!walk(Linear));
    put(0x548, 0x20020); put(0x550, 0x1fff); CHECK(walk(Linear) == 0x123456789210);
    put(0x668, 0x0007040600070400); CHECK(!walk(Linear));
    /* Another process than the one that runs, and nothing of a PCID in the address of its table. */
    fresh(); put(0x550, 0x5000); CHECK(walk_for(0x1000, Linear) == 0x123456789210);
    CHECK(!walk(Linear) && ended == IpWalkAbsent);
    put(0x548, 0x20020); CHECK(walk_for(0x1fff, Linear) == 0x123456789210);
    return 0;
}

/** Five levels (pp. 513, 605): bits 56:48 choose in the first table, and an address may use them. */
static int check_five(void)
{
    const uint64_t far_one = 0x0003000000000000 | Linear;
    fresh();
    put(0x548, 0x1020); put(0x550, 0x5000);
    memory[5][0] = 0x1007;
    CHECK(walk(Linear) == 0x123456789210 && !walk(far_one) && ended == IpWalkAbsent);
    memory[5][3] = 0x1007;
    CHECK(walk(far_one) == 0x123456789210);
    memory[5][0x1ff] = 0x1007;
    CHECK(walk(0xffff000000000000 | Linear) == 0x123456789210);
    CHECK(!walk(0x0100000000000000 | Linear) && ended == IpWalkNo);    /* bit 56, and not those above */
    memory[5][0] |= 0x80; CHECK(!walk(Linear) && ended == IpWalkNo);   /* no leaf there, nor below */
    memory[5][0] = 0x1107; CHECK(!walk(Linear) && ended == IpWalkNo);
    memory[5][0] = 0x1007; memory[1][I4] |= 0x80; CHECK(!walk(Linear) && ended == IpWalkNo);
    return 0;
}

/** 32-bit entries: directory index 0x2d6 and table index 0x243 of B5A43210h (pp. 596-599). */
static int check_short(void)
{
    uint32_t *const directory = (uint32_t *)memory[1], *const table = (uint32_t *)memory[2];
    static const uint64_t L = 0xb5a43210;
    enum { Dir = 0x2d6, Tab = 0x243 };
    fresh();
    memset(memory, 0, sizeof memory);
    put(0x4d0, 0x1000); put(0x548, 0);
    directory[Dir] = 0x2007; table[Tab] = 0x87654007;
    CHECK(walk(L) == 0x87654210 && walk(0xffffffff00000000 | L) == 0x87654210);
    directory[Dir] ^= 1; CHECK(!walk(L) && ended == IpWalkAbsent);
    directory[Dir] = 0x2003; CHECK(!walk(L) && ended == IpWalkNo);
    CHECK(walk_for(0x1000, L) == 0x87654210);
    directory[Dir] = 0x2087; CHECK(walk(L) == 0x87654210);             /* bit 7 means nothing without PSE */
    put(0x548, 0x10);
    directory[Dir] = 0x87400087; CHECK(walk(L) == 0x87643210);         /* 4 MiB */
    directory[Dir] = 0x87400087 | 0x5a << 13; CHECK(walk(L) == 0x5a87643210);
    directory[Dir] |= 1 << 21; CHECK(!walk(L) && ended == IpWalkNo);
    directory[Dir] = 0x2007; CHECK(walk(L) == 0x87654210);
    table[Tab] |= 0x80; put(0x668, 0x0007040100070406); CHECK(!walk(L)); /* its PAT bit */
    put(0x548, 0x1010); put(0x668, 0x0007040600070406); CHECK(walk(L) == 0x87654210); /* LA57 means nothing */
    /* An entry in the lower half of its eight bytes. */
    fresh(); memset(memory, 0, sizeof memory); put(0x4d0, 0x1000); put(0x548, 0);
    directory[Dir + 1] = 0x2007; table[Tab - 1] = 0x11111007;
    CHECK(walk(L + 0x400000 - 0x1000) == 0x11111210);
    return 0;
}

/** PAE: B5A43210h has 2, 0x1ad and 0x43 (pp. 600-603). The first table is at a multiple of 32. */
static int check_pae(void)
{
    static const uint64_t L = 0xb5a43210;
    uint64_t *const entry[3] = {&memory[1][4 + 2], &memory[2][0x1ad], &memory[3][0x43]};
    for (unsigned round = 0; round < 3; ++round) {
        fresh();
        memset(memory, 0, sizeof memory);
        put(0x4d0, 0x1800); put(0x550, 0x1020);
        *entry[0] = 0x2001; *entry[1] = 0x3007; *entry[2] = 0x8000123456789007;
        CHECK(walk(L) == 0x123456789210);
        *entry[round] ^= 1; CHECK(!walk(L) && ended == IpWalkAbsent);
        *entry[round] ^= 1;
        for (unsigned bit = 52; bit < 63; ++bit) {
            *entry[round] |= 1ull << bit; CHECK(!walk(L) && ended == IpWalkNo);
            *entry[round] ^= 1ull << bit;
        }
        if (!round) continue;
        *entry[round] &= ~4ull; CHECK(!walk(L) && ended == IpWalkNo);
        CHECK(walk_for(0x1020, L) == 0x123456789210);
    }
    fresh(); memset(memory, 0, sizeof memory); put(0x4d0, 0x1000); put(0x550, 0x1020);
    *entry[1] = 0x3007; *entry[2] = 0x5007;
    static const uint8_t zero[] = {1, 2, 5, 6, 7, 8, 63};              /* must be 0 in the first table */
    for (unsigned i = 0; i < sizeof zero; ++i) { *entry[0] = 0x2001 | 1ull << zero[i]; CHECK(!walk(L) && ended == IpWalkNo); }
    *entry[0] = 0x2001; CHECK(walk(L) == 0x5210);
    *entry[1] = 0x123456600087; CHECK(walk(L) == 0x123456643210);      /* 2 MiB, whatever CR4.PSE says */
    *entry[1] |= 1 << 13; CHECK(!walk(L) && ended == IpWalkNo);
    return 0;
}

/** Without paging an address is its own, in 32 bits. */
static int check_none(void)
{
    fresh();
    put(0x4d0, 0x1000); put(0x548, 0); put(0x558, 1);
    CHECK(walk(0x87654321) == 0x87654321 && walk(0x1087654321) == 0x87654321);
    return 0;
}

static int check_stack(void)
{
    fresh();
    put(0x5d8, 0xffffa00012345678); put(0x428, 0x1000);
    CHECK(ip_walk_stack(vmcb) == 0xffffa00012345678);
    put(0x410, 0x0cfbull << 16 | 0x23);                                /* 32-bit code under long mode */
    CHECK(ip_walk_stack(vmcb) == 0x12346678);
    put(0x428, 0xfffff000);
    CHECK(ip_walk_stack(vmcb) == 0x12344678);
    put(0x420, 0x08f3ull << 16 | 0x2b);                                /* SP only: B is clear, G is not */
    CHECK(ip_walk_stack(vmcb) == 0x4678);
    put(0x410, 0x02fbull << 16 | 0x33); put(0x4d0, 0x1000);            /* CS.L means nothing without long mode */
    CHECK(ip_walk_stack(vmcb) == 0x4678);
    return 0;
}

static int check_plain(void)
{
    static IpMap map;
    static IpMapCpu cpu;
    ip_map_cpu_init(&cpu, 1u << 12, 48, 0, 0x0007040600070406);
    ip_map_cpu_set(&cpu, 0xfe, 0x502);
    ip_map_cpu_set(&cpu, 0x2ff, 0x806);                                /* E, WB elsewhere */
    ip_map_cpu_set(&cpu, 0x200, 0xc0000000);                           /* 1 GiB of UC */
    ip_map_cpu_set(&cpu, 0x201, 0xffffc0000800);
    map.reach = 1ull << 40;
    map.hiddens = 1;
    map.hidden[0].start = 0x7000000; map.hidden[0].bytes = 0x100000; map.hidden[0].shown = 0x9000000;
    CHECK(ip_walk_plain(&map, &cpu, 0x6fff000) && ip_walk_plain(&map, &cpu, 0x7100000));
    CHECK(!ip_walk_plain(&map, &cpu, 0x7000000) && !ip_walk_plain(&map, &cpu, 0x70ff000));
    CHECK(ip_walk_plain(&map, &cpu, 0xbffff000) && !ip_walk_plain(&map, &cpu, 0xc0000000));
    CHECK(ip_walk_plain(&map, &cpu, (1ull << 40) - 0x1000) && !ip_walk_plain(&map, &cpu, 1ull << 40));
    ip_map_cpu_set(&cpu, 0xc0010010, 1 << 20);                         /* memory by TOP_MEM: no difference */
    ip_map_cpu_set(&cpu, 0xc001001a, 0x80000000);
    CHECK(ip_walk_plain(&map, &cpu, 0x6fff000) && ip_walk_plain(&map, &cpu, 0x90000000));
    ip_map_cpu_set(&cpu, 0xc0010112, 0x6000000);                       /* TSeg, 128 KiB */
    ip_map_cpu_set(&cpu, 0xc0010113, 0xfffffffe0002);
    CHECK(!ip_walk_plain(&map, &cpu, 0x6000000) && !ip_walk_plain(&map, &cpu, 0x601f000));
    CHECK(ip_walk_plain(&map, &cpu, 0x6020000));
    return 0;
}

int main(void)
{
    if (check_walk() || check_five() || check_short() || check_pae() || check_none() || check_stack() || check_plain()) return 1;
    puts("ip_walk: every paging mode, leaves of each size, the stack in each mode, and every end of the walk");
    return 0;
}
