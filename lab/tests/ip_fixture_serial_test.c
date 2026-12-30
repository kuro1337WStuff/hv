/* The parts of firmware/ip_fixture_serial.h without a machine: the program that waits, what the PC hears,
 * and the verdict on the exits.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_fixture_serial_test.c */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#include "../../firmware/ip_fixture_serial.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: failed: %s\n", __LINE__, #x); return 1; } } while (0)
static int is(const char *got, const char *want) { return got && !strcmp(got, want); }

static int check_idle(void)
{
    /* offset 1C0h; JZ at 9 goes from 11 to 15, JMP at 13 from 15 to 0 */
    static const uint8_t want[17] = {0xfa, 0x48, 0x83, 0xbb, 0xc0, 0x01, 0, 0, 0, 0x74, 0x04, 0xfb, 0xf4, 0xeb, 0xf1, 0xcd, 0x61};
    uint8_t got[24];
    memset(got, 0xee, sizeof got);
    sf_idle(got, 0x1c0);
    CHECK(SfIdleBytes == 17 && !memcmp(got, want, 17) && got[17] == 0xee);
    return 0;
}

static SfHeard h;
static IpSerialAnswer a;
/** Send `a` to the PC. @param hurt a byte with a wrong bit, 0 for none. */
static void hear(uint32_t hurt)
{
    memset(&h, 0, sizeof h);
    a.next = 0;
    for (uint32_t i = 0; ip_answer_waits(&a); ++i) {
        const uint8_t byte = ip_answer_next(&a);
        sf_hear(&h, 'H');                         /* a line of the log goes through */
        sf_hear(&h, hurt && hurt == i ? byte ^ 1 : byte);
    }
}
static int check_heard(void)
{
    const IpSerialOrder order = {.kind = 16, .number = 9};
    ip_answer_open(&a, 0x86, 3);
    uint8_t *at = ip_answer_room(&a, IpSerialPage);
    CHECK(at);
    for (unsigned i = 0; i < IpSerialPage; ++i) at[i] = (uint8_t)(i * 5);
    CHECK(sf_body(&h) == -1);
    ip_answer_close(&a);
    hear(0);
    CHECK(sf_body(&h) == IpSerialPage && h.byte[0] == 0x86 && h.byte[1] == 3 && !memcmp(h.byte + 4, at, IpSerialPage));
    for (uint32_t i = 1; i < a.line - 1; i += 97) { hear(i); CHECK(sf_body(&h) == -1); }
    ip_answer_open(&a, 0x81, 1);
    ip_answer_word(&a, UINT64_C(0x1122334455667788));
    ip_answer_word(&a, 7);
    ip_answer_close(&a);
    hear(0);
    CHECK(sf_body(&h) == 16 && sf_word(&h, 0) == UINT64_C(0x1122334455667788) && sf_word(&h, 1) == 7);
    CHECK(!sf_refused(&h, 1, "ORDER ALONE"));
    ip_answer_refuse(&a, &order, "SITE TWICE");
    hear(0);
    CHECK(sf_refused(&h, 16, "SITE TWICE") && !sf_refused(&h, 17, "SITE TWICE"));
    CHECK(!sf_refused(&h, 16, "SITE TWIC") && !sf_refused(&h, 16, "SITE TWICE ") && !sf_refused(&h, 16, "SITE TWICF"));
    /* Acknowledgements count modulo 16. */
    memset(&h, 0, sizeof h);
    sf_hear(&h, 0xe1); CHECK(h.taken == 1);
    sf_hear(&h, 0xef); CHECK(h.taken == 15);
    sf_hear(&h, 0xef); CHECK(h.taken == 15);
    sf_hear(&h, 0xe0); CHECK(h.taken == 16);
    sf_hear(&h, 0xee); CHECK(h.taken == 30 && !h.in && !h.whole);
    return 0;
}

static int check_exits(void)
{
    CHECK(!sf_exits(0, 2 * SfTicks, 2 * SfTicks + 2) && !sf_exits(0, 1, 1));
    CHECK(is(sf_exits(1, 2 * SfTicks, 2 * SfTicks), "ORDERS EXITS"));
    CHECK(is(sf_exits(0, 2 * SfTicks + 3, 1), "ORDERS EXITS") && is(sf_exits(0, 1, 2 * SfTicks + 3), "ORDERS EXITS"));
    CHECK(is(sf_exits(0, 0, 1), "ORDERS NOT LISTENED") && is(sf_exits(0, 1, 0), "ORDERS NOT LISTENED"));
    /* One of the two exits of an interrupt, and all exits of 20 ms and of an answer beside it; every exit. */
    CHECK(!sf_looks(100, 200) && !sf_looks(130, 200) && !sf_looks(500, 50000));
    CHECK(is(sf_looks(200, 200), "ORDERS LOOKS") && is(sf_looks(151, 200), "ORDERS LOOKS") && !sf_looks(150, 200));
    CHECK(is(sf_looks(0, 200), "ORDERS NOT LISTENED") && is(sf_looks(0, 0), "ORDERS NOT LISTENED"));
    return 0;
}

int main(void)
{
    if (check_idle() || check_heard() || check_exits()) return 1;
    puts("ip_fixture_serial: the program, the PC's ear and the verdict are as the header says");
    return 0;
}
