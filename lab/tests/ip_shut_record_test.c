/** @file Host test of firmware/ip_shut_record.h: every byte of a bridge's registers changed once, a
 * bridge too many and one too few, and boot entries that name a file, a device and a program inside
 * the firmware.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_shut_record_test.c, run without arguments. */
#define HV_NPT_HOST_TYPES /* ip_msr.h's chain uses the firmware's integer names */
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_shut_record.h"

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); ++failures; } } while (0)
static int is(const char *got, const char *name) { return got && !strcmp(got, name); }

static void check_gap(void)
{
    IpShutBridge recorded[3], now[3];
    uint32_t at = 0;
    for (unsigned i = 0; i < 3; ++i) {
        recorded[i].at = (0x10 + i) << 11;
        for (unsigned n = 0; n < sizeof recorded[i].reg; ++n) recorded[i].reg[n] = (uint8_t)(16 * i + n);
    }
    now[0] = recorded[2]; now[1] = recorded[0]; now[2] = recorded[1]; /* the order says nothing */
    CHECK(!ip_shut_gap(recorded, 3, now, 3, &at));
    CHECK(!ip_shut_gap(recorded, 0, now, 0, &at));
    for (unsigned reg = 0x18; reg < 0x34; ++reg) {
        const int ignored = reg == 0x1b || reg == 0x1e || reg == 0x1f;
        at = 0;
        now[1].reg[reg - 0x18] ^= 0x10;
        const char *why = ip_shut_gap(recorded, 3, now, 3, &at);
        CHECK(ignored ? !why : is(why, "LINK GAP") && at == now[1].at);
        now[1].reg[reg - 0x18] ^= 0x10;
    }
    CHECK(is(ip_shut_gap(recorded, 2, now, 3, &at), "LINK GAP") && at == recorded[2].at); /* new */
    CHECK(is(ip_shut_gap(recorded, 3, now, 2, &at), "LINK GAP") && at == recorded[1].at); /* missing */
    now[0].at += 1 << 8;
    CHECK(is(ip_shut_gap(recorded, 3, now, 3, &at), "LINK GAP"));
}

/** An option whose path is one node of each pair in `types`. */
static IpBootOption entry(const uint8_t *types, unsigned nodes)
{
    static uint8_t v[1024];
    IpBootOption o;
    uint32_t at = 0;
    memset(v, 0, sizeof v);
    v[0] = 1;
    at = 10; /* attributes, length, a name of one character */
    v[6] = 'x';
    for (unsigned i = 0; i < nodes; ++i, at += 6) {
        v[at] = types[2 * i];
        v[at + 1] = types[2 * i + 1];
        v[at + 2] = 6;
    }
    v[at] = 0x7f; v[at + 1] = 0xff; v[at + 2] = 4;
    at += 4;
    v[4] = (uint8_t)(at - 10);
    CHECK(!ip_boot_option(v, at, &o));
    return o;
}
static void check_files(void)
{
    static const uint8_t disk[] = {2, 1, 1, 1, 3, 18, 4, 1, 4, 4}, shell[] = {4, 7, 4, 6}, usb[] = {2, 1, 3, 5, 5, 4};
    uint8_t many[2 * (IpBootNodes + 1)];
    IpBootOption o = entry(disk, 5);
    CHECK(ip_shut_names_file(&o));
    o = entry(disk, 4);
    CHECK(!ip_shut_names_file(&o)); /* the partition alone */
    o = entry(shell, 2);
    CHECK(!ip_shut_names_file(&o));
    o = entry(usb, 3); /* 4 as a sub-type of something else */
    CHECK(!ip_shut_names_file(&o));
    for (unsigned i = 0; i < sizeof many; ++i) many[i] = 1;
    o = entry(many, IpBootNodes);
    CHECK(!ip_shut_names_file(&o));
    o = entry(many, IpBootNodes + 1);
    CHECK(ip_shut_names_file(&o)); /* the last one was not kept */
}

int main(void)
{
    check_gap();
    check_files();
    if (failures) return 1;
    puts("ip_shut_record: all checks passed");
    return 0;
}
