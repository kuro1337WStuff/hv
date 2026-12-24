/** @file Host test of firmware/ip_start_page.h: which pages a STARTUP can name, the
 * refusals, and that the build writes its fields and nothing else. It leaves the page in
 * build/ip_start_page.bin for ip_start_page_emu_test.py, which executes it. */
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_start_page.h"

#define CHECK(e) do { if (!(e)) { printf("line %d: failed: %s\n", __LINE__, #e); return 1; } } while (0)

static int same(const char *a, const char *b) { return a && !strcmp(a, b); }

int main(void)
{
    static uint8_t page[4096], other[4096], blank[4096];
    const uint64_t cr3 = 0xfedcb000, entry = UINT64_C(0x0000123456789abc), argument = UINT64_C(0x00000fedcba98760);
    memset(page, 0xcc, sizeof page);
    memset(other, 0xcc, sizeof other);
    memset(blank, 0xcc, sizeof blank);

    /* MP p. 79: page VV of the first megabyte, A0h to BFh reserved. Page 0 is none. */
    for (unsigned vector = 0; vector < 0x100; ++vector) {
        const unsigned good = vector && !(vector >= 0xa0 && vector <= 0xbf);
        CHECK(ip_start_vector((uint64_t)vector << 12) == (good ? vector : 0));
    }
    CHECK(!ip_start_vector(0x9f800) && !ip_start_vector(0x9f001));
    CHECK(!ip_start_vector(0x100000) && !ip_start_vector(0x19f000) && !ip_start_vector(UINT64_C(0x10009f000)));

    CHECK(same(ip_start_build(page, 0x9f800, cr3, entry, argument), "START PAGE ADDRESS"));
    CHECK(same(ip_start_build(page, 0xa0000, cr3, entry, argument), "START PAGE ADDRESS"));
    CHECK(same(ip_start_build(page, 0x9f000, UINT64_C(0x100000000), entry, argument), "START PAGE CR3"));
    CHECK(!memcmp(page, blank, sizeof page));

    /* Two builds that differ in every byte of every field: what differs are the fields. */
    CHECK(!ip_start_build(page, 0x9f000, cr3, entry, argument));
    CHECK(!ip_start_build(other, 0x1000, ~cr3 & 0xffffffff, ~entry, ~argument));
    CHECK(!memcmp(page + IpStartBytes, blank, sizeof page - IpStartBytes));
    for (unsigned i = 0; i < IpStartBytes; ++i) {
        const int whole = (i >= IpStartCr3 && i < IpStartCr3 + 4) || i >= IpStartArgument;
        /* of an address in the first megabyte only the second and third byte move */
        const int moves = i - IpStartJump32 - 1 < 2 || i - IpStartJump64 - 1 < 2 || i - IpStartGdtBase - 1 < 2;
        if (whole) CHECK((page[i] ^ other[i]) == 0xff);
        else if (!moves) CHECK(page[i] == other[i]);
    }

    /* The accessed bit, bit 8 of the upper doubleword (APM vol. 2 pp. 555, 557), is set in
     * every descriptor but the null one: the page is only read. The emulator does not write
     * it for a far jump, so it would not notice. */
    for (unsigned at = IpStartGdt + 8; at < IpStartGdtr; at += 8) CHECK(page[at + 5] & 1);

    FILE *f = fopen("build/ip_start_page.bin", "wb");
    CHECK(f);
    CHECK(fwrite(page, 1, sizeof page, f) == sizeof page && !fclose(f));
    puts("start page: vectors, refusals and fields: PASS");
    return 0;
}
