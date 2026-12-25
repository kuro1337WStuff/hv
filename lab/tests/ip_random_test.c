/* Host test of firmware/ip_random.h with a processor made here: one without RDSEED never executes it, a try without
 * a value is never taken for one, and the tries have an end.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_random_test.c */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int largest, features;   /* EAX of function 0, EBX of function 7 */
static unsigned dry;            /* tries without a value before each value */
static unsigned steps, waited, given;

static void cpuid(int r[4], int leaf)
{
    memset(r, 0, 4 * sizeof r[0]);
    if (!leaf) r[0] = largest;
    if (leaf == 7) r[1] = features;
}
static int step(unsigned __int64 *value)
{
    ++steps;
    if (waited++ < dry) {
        *value = 0; /* what the instruction gives with CF = 0 */
        return 0;
    }
    waited = 0;
    *value = 0x0101010101010101ull * ++given;
    return 1;
}
#define IP_RANDOM_CPUID(regs, leaf) cpuid((regs), (leaf))
#define IP_RANDOM_STEP(value) step(value)
#include "../../firmware/ip_random.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: failed: %s\n", __LINE__, #x); return 1; } } while (0)

static const char *fill(uint8_t *to, int most, int bits, unsigned without)
{
    largest = most;
    features = bits;
    dry = without;
    steps = waited = given = 0;
    memset(to, 0xee, 40);
    return ip_random_fill(to, 4);
}

int main(void)
{
    uint8_t key[40];
    const int bit = 1 << 18;

    /* #UD would be the end of the machine here */
    const char *why = fill(key, 6, bit, 0);
    CHECK(why && !strcmp(why, "LINK NO RANDOM") && !steps);
    why = fill(key, 7, ~bit, 0);
    CHECK(why && !strcmp(why, "LINK NO RANDOM") && !steps);

    /* four different values, whole, and nothing behind them */
    CHECK(!fill(key, 7, bit, 0) && steps == 4);
    for (int i = 0; i < 32; ++i) CHECK(key[i] == 1 + i / 8);
    for (int i = 32; i < 40; ++i) CHECK(key[i] == 0xee);

    /* the last try of each value counts, and no zero of a try before it gets into the key */
    CHECK(!fill(key, 7, bit, IpRandomTries - 1) && steps == 4 * IpRandomTries);
    for (int i = 0; i < 32; ++i) CHECK(key[i] == 1 + i / 8);

    /* a source that has dried up */
    why = fill(key, 7, bit, IpRandomTries);
    CHECK(why && !strcmp(why, "LINK NO RANDOM") && steps == IpRandomTries && !given);

    puts("ip_random: a key has only values of the processor, or there is none");
    return 0;
}
