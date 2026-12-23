/** @file Host control for the Q35 board's stock OVMF CMOS and private DRAM view
 * (firmware/q35_low_ram.h): the memory size the CMOS registers report, the
 * guest-physical ranges q35_low_ram_span() admits, and a refused bind that
 * leaves nothing of the earlier one usable. No VM or firmware input.
 *
 * cl /nologo /std:c11 /W4 /WX /TC lab\tests\q35_low_ram_test.c /Fobuild\q35_low_ram_test.obj /Febuild\q35_low_ram_test.exe */
#include <stdint.h>
#include <stdio.h>
#include "../../firmware/q35_low_ram.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

/* One CMOS register through the two ports. */
static int cmos(Q35LowRam *ram, uint8_t reg, uint8_t *value)
{
    return q35_cmos_out8(ram, 0x70, reg) && q35_cmos_in8(ram, 0x71, value);
}

int main(void)
{
    const uint64_t base = UINT64_C(0x163200000), top = UINT64_C(0x80000000);
    const uint64_t poison = UINT64_C(0xbeefcafe);
    const uint64_t refused[][2] = {
        {0,0}, {0x9ffff,2}, {0xa0000,1}, {0xfffff,2}, {0,0x100001},
        {0x7fffffff,2}, {0x80000000,1}, {0xfee00000,1}, {0xffc00000,1},
        {UINT64_MAX,2}, {0x100000,UINT64_MAX}
    };
    Q35LowRam ram = {0};
    uint8_t lo = 0x5a, hi = 0xa5, b = 0x81;
    uint64_t pa = poison;
    CHECK(!cmos(&ram, 0x35, &b) && b == 0x81);
    CHECK(!q35_low_ram_span(&ram, 0, 1, &pa) && pa == poison);
    CHECK(q35_low_ram_bind(&ram, base, top));
    CHECK(cmos(&ram, 0x34, &lo) && cmos(&ram, 0x35, &hi));
    CHECK(((uint64_t)(lo | (hi << 8)) << 16) + UINT64_C(0x1000000) == top);
    for (unsigned r = 0x5b; r <= 0x5d; ++r) {
        b = 0x81;
        CHECK(cmos(&ram, (uint8_t)r, &b) && b == 0);
    }
    /* All five are memory to the guest; the next bind has the size again. */
    static const uint8_t size[] = {0x34, 0x35, 0x5b, 0x5c, 0x5d};
    for (unsigned i = 0; i < sizeof(size); ++i)
        CHECK(cmos(&ram, size[i], &b) && q35_cmos_out8(&ram, 0x71, (uint8_t)(0xc0 + i)));
    for (unsigned i = 0; i < sizeof(size); ++i)
        CHECK(cmos(&ram, size[i], &b) && b == 0xc0 + i);
    CHECK(q35_low_ram_bind(&ram, base, top));
    CHECK(cmos(&ram, 0x34, &b) && b == lo && cmos(&ram, 0x35, &b) && b == hi && cmos(&ram, 0x5b, &b) && b == 0);
    CHECK(q35_low_ram_span(&ram, 0, 0xa0000, &pa) && pa == base);
    CHECK(q35_low_ram_span(&ram, 0x100000, top - 0x100000, &pa) && pa == base + 0x100000);
    CHECK(q35_low_ram_span(&ram, top - 1, 1, &pa) && pa == base + top - 1);
    for (unsigned i = 0; i < sizeof(refused)/sizeof(refused[0]); ++i) {
        pa = poison;
        CHECK(!q35_low_ram_span(&ram, refused[i][0], refused[i][1], &pa) && pa == poison);
    }
    /* A rejected replacement must not leave the old admitted aperture live. */
    const uint64_t bad[][2] = {{base, 128u << 20}, {base, top + 4096}, {0, top},
                              {base + 1, top}, {UINT64_MAX - 4095, top}};
    for (unsigned i = 0; i < sizeof(bad)/sizeof(bad[0]); ++i) {
        CHECK(q35_low_ram_bind(&ram, base, top));
        CHECK(!q35_low_ram_bind(&ram, bad[i][0], bad[i][1]));
        b = 0x81;
        CHECK(!cmos(&ram, 0x35, &b) && b == 0x81);
        CHECK(!q35_low_ram_span(&ram, 0x100000, 1, &pa) && pa == poison);
    }
    puts("PASS: stock CMOS sizes 2 GiB only after binding; ordinary DRAM excludes legacy and high apertures.");
    return 0;
}
