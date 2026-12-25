/** @file Host test of firmware/ip_fixture_aml.h: packages written out by hand from the encoding of
 * ACPI 6.6, physical pp. 1132-1134. Each runs behind other bytes, and cut off after each byte.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_fixture_aml_test.c, run without arguments. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../firmware/ip_fixture_aml.h"

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); ++failures; } } while (0)

/** @param need bytes up to the second value; 0: this is not to be found at any length. */
static void look(int line, const char *text, uint32_t bytes, uint32_t need, int a, int b)
{
    static const uint8_t front[] = {0x10, 0x08, '_', 'S', '4', '_', 0x12, 0x5c, 0x08};
    for (uint32_t before = 0; before <= sizeof front; before += sizeof front)
        for (uint32_t cut = 0; cut <= bytes; ++cut) {
            uint8_t type[2] = {0xee, 0xee};
            uint8_t *aml = malloc(before + cut + 1); /* of just this size, for a checker of memory */
            if (!aml) exit(2);
            memcpy(aml, front, before);
            memcpy(aml + before, text, cut);
            aml[before + cut] = 0x05; /* a value, if it is read */
            const int found = ip_fixture_s5(aml, before + cut, type), want = need && cut >= need;
            if (found != want || (want && (type[0] != a || type[1] != b))) {
                printf("FAIL: line %d: cut at %u: %d, %02X %02X\n", line, cut, found, type[0], type[1]);
                ++failures;
            }
            free(aml);
        }
}
#define LOOK(text, need, a, b) look(__LINE__, text, sizeof text - 1, need, a, b)

int main(void)
{
    LOOK("\x08_S5_\x12\x06\x04\x00\x00\x00\x00", 10, 0, 0);
    LOOK("\x08_S5_\x12\x06\x04\x01\x00\x00\x00", 10, 1, 0);
    LOOK("\x08\\_S5_\x12\x0a\x04\x0a\x05\x0a\x07\x00\x00", 13, 5, 7);
    LOOK("\x08_S5_\x12\x4a\x00\x02\x0a\x06\x01", 12, 6, 1);     /* one more byte of length */
    LOOK("\x08_S5_\x12\x8a\x00\x00\x02\x01\x0a\x03", 13, 1, 3); /* two */
    LOOK("\x08_S5_\x12\x04\x01\x0a\x05\x0a\x05", 0, 0, 0);      /* one element */
    LOOK("\x08_S5_\x12\x08\x04\x0b\x05\x00\x00\x00", 0, 0, 0);  /* a word */
    LOOK("\x08_S5_\x12\x08\x04\x0a\x08\x00\x00", 0, 0, 0);      /* four bits */
    LOOK("\x08_S5_\x12\x08\x04\x00\x0a\x08\x00", 0, 0, 0);
    LOOK("\x08_S3_\x12\x06\x04\x00\x00\x00\x00", 0, 0, 0);
    LOOK("\x08_S5_\x11\x06\x04\x00\x00\x00\x00", 0, 0, 0);      /* a buffer */
    CHECK(!ip_fixture_s5((const uint8_t *)"", 0, (uint8_t[2]){0}));
    if (failures) return 1;
    puts("ip_fixture_aml: PASS");
    return 0;
}
