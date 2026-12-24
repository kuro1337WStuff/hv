/* The parts of firmware/ip_fixture_breakpoint.h without a machine: the bytes of the program, and the
 * verdict on what a processor has seen.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_fixture_breakpoint_test.c */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#include "../../firmware/ip_fixture_breakpoint.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: failed: %s\n", __LINE__, #x); return 1; } } while (0)
static int is(const char *got, const char *want) { return got && !strcmp(got, want); }

static int check_program(void)
{
    /* offsets 1A8h and 1B0h; the jump at 18 goes from 20 back to 0 */
    static const uint8_t want[22] = {0x48, 0xff, 0x83, 0xa8, 0x01, 0, 0, 0x90, 0x90, 0x90, 0x90,
                                     0x48, 0xff, 0x8b, 0xb0, 0x01, 0, 0, 0x75, 0xec, 0xcd, 0x61};
    uint8_t got[32];
    memset(got, 0xee, sizeof got);
    bp_program(got, 0x1a8, 0x1b0, 0);
    CHECK(!memcmp(got, want, 22) && got[22] == 0xee);
    bp_program(got, 0x1a8, 0x1b0, 1);
    CHECK(got[7] == 0xcc && got[8] == 0x90 && !memcmp(got, want, 7) && !memcmp(got + 8, want + 8, 14));
    return 0;
}

static const BpPhase *named(const char *name)
{
    for (unsigned i = 0; i < BpPhases; ++i) if (!strcmp(bp_phase[i].name, name)) return &bp_phase[i];
    return 0;
}
static int check_verdict(void)
{
    static const struct { const char *phase; BpSeen seen; const char *want; } row[] = {
        /*            passes  hits  interrupted foreign own waits */
        {"BEFORE",  {2000, 0, 0, 0, 0}, 0},
        {"BEFORE",  {2000, 1, 0, 0, 0}, "BREAKPOINT TWICE"},
        {"BEFORE",  {1999, 0, 0, 0, 0}, "BREAKPOINT PASSES"},
        {"KERNEL",  {2000, 2000, 0, 0, 0}, 0},
        {"KERNEL",  {2001, 2000, 0, 0, 0}, "BREAKPOINT PASSES"},
        {"KERNEL",  {2000, 1999, 0, 0, 0}, "BREAKPOINT MISSED"},
        {"KERNEL",  {2000, 2001, 0, 0, 0}, "BREAKPOINT TWICE"},
        {"KERNEL",  {2000, 2000, 0, 1, 0}, "BREAKPOINT FOREIGN"},
        {"KERNEL",  {2000, 2000, 0, 0, 1}, "BREAKPOINT OWN"},
        {"TIMER",   {2000, 2150, 150, 0, 0}, 0},
        {"TIMER",   {2000, 2150, 149, 0, 0}, "BREAKPOINT TWICE"},
        {"TIMER",   {2000, 2150, 151, 0, 0}, "BREAKPOINT MISSED"},
        {"TIMER",   {2000, 1, 2, 0, 0}, "BREAKPOINT MISSED"},
        {"LEVEL",   {2000, 0, 0, 2000, 0}, 0},
        {"LEVEL",   {2000, 2000, 0, 0, 0}, "BREAKPOINT TWICE"},
        {"PROCESS", {2000, 0, 0, 1999, 0}, "BREAKPOINT FOREIGN"},
        {"OWN",     {2000, 2000, 0, 0, 6000}, 0},
        {"OWN",     {2000, 2000, 0, 0, 5999}, "BREAKPOINT OWN"},
        {"OWN",     {2000, 2000, 0, 0, 6000, 1}, "BREAKPOINT WAITS"},
        {"FOUR",    {4000, 2000, 0, 0, 8000, 1}, 0},
        {"FOUR",    {4000, 2000, 0, 0, 8000, 0}, "BREAKPOINT WAITS"},
        {"FOUR",    {4000, 2000, 0, 0, 8000, 2}, "BREAKPOINT WAITS"},
        {"FOUR",    {4000, 4000, 0, 0, 8000, 1}, "BREAKPOINT TWICE"},
        {"FOUR",    {4000, 0, 0, 0, 8000, 1}, "BREAKPOINT MISSED"},
        {"SAME",    {2000, 2000, 0, 0, 2000}, 0},
        {"INT3",    {2000, 2000, 0, 0, 2000}, 0},
        {"INT3",    {2000, 2000, 0, 0, 0}, "BREAKPOINT OWN"},
        {"AFTER",   {2000, 0, 0, 0, 0}, 0}};
    /* Only the guest that uses all four registers has a second round, in which it gives them up. */
    for (unsigned i = 0; i < BpPhases; ++i) CHECK(bp_rounds(&bp_phase[i]) == (is(bp_phase[i].name, "FOUR") ? 2u : 1u));
    for (unsigned i = 0; i < sizeof row / sizeof row[0]; ++i) {
        const BpPhase *p = named(row[i].phase);
        if (!p) { printf("no phase %s\n", row[i].phase); return 1; }
        const char *got = bp_verdict(p, 1, &row[i].seen);
        if (row[i].want ? !is(got, row[i].want) : got != 0) {
            printf("line %d: failed: row %u of %s: %s\n", __LINE__, i, row[i].phase, got ? got : "no name");
            return 1;
        }
    }
    /* Every count belongs to all repeats together. */
    const BpPhase *int3 = named("INT3"), *level = named("LEVEL");
    CHECK(int3 && level);
    CHECK(!bp_verdict(int3, 3, &(BpSeen){6000, 6000, 0, 0, 6000}) && !bp_verdict(level, 3, &(BpSeen){6000, 0, 0, 6000, 0}));
    CHECK(is(bp_verdict(int3, 3, &(BpSeen){4000, 6000, 0, 0, 6000}), "BREAKPOINT PASSES"));
    CHECK(is(bp_verdict(int3, 3, &(BpSeen){6000, 5999, 0, 0, 6000}), "BREAKPOINT MISSED"));
    CHECK(is(bp_verdict(int3, 3, &(BpSeen){6000, 6001, 0, 0, 6000}), "BREAKPOINT TWICE"));
    CHECK(is(bp_verdict(int3, 3, &(BpSeen){6000, 6000, 0, 0, 2000}), "BREAKPOINT OWN"));
    CHECK(is(bp_verdict(level, 3, &(BpSeen){6000, 0, 0, 2000, 0}), "BREAKPOINT FOREIGN"));
    /* The exits before the first site are compared with those behind the last one. */
    CHECK(!bp_phase[0].armed && !bp_phase[BpPhases - 1].armed);
    return 0;
}

/** INT3 is repeated until each of the others has met enough kicks; nothing else asks for any. */
static int check_kicks(void)
{
    CHECK(bp_kicks(2000, 2000) == 0 && bp_kicks(2000, 2003) == 3 && bp_kicks(2000, 1999) == 0);
    for (unsigned i = 0; i < BpPhases; ++i) {
        const BpPhase *p = &bp_phase[i];
        const int needs = is(p->name, "INT3");
        CHECK(bp_kicked(p, 1, 0, 0) && bp_kicked(p, 2, BpKicks, 1) && bp_kicked(p, 4, BpKicks, 1));
        CHECK(bp_kicked(p, 2, 0, 1) == !needs && bp_kicked(p, 4, BpKicks - 1, 1) == !needs);
        CHECK(bp_kicked(p, 2, BpKicks, 0) == !needs); /* none of them between a hit and its instruction */
    }
    return 0;
}

int main(void)
{
    if (check_program() || check_verdict() || check_kicks()) return 1;
    puts("ip_fixture_breakpoint: the program and the verdicts are as the header says");
    return 0;
}
