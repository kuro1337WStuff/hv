/** @file Host test of firmware/ip_event.h: every type and vector that EXITINTINFO can hold, and
 * the two causes that share vector 1. After each call the whole VMCB is compared with one changed
 * by hand. Offsets and bits are written here from AMD APM vol. 2 (24593 Rev. 3.46), physical
 * pp. 857, 994 and 1017.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_event_test.c */
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_event.h"

#define CHECK(e) do { if (!(e)) { printf("line %d: failed: %s\n", __LINE__, #e); return 1; } } while (0)
static const uint32_t Clean = 0xffff0ff0u; /* DR6 without a cause: BLD, bit 11, is 1 */
static __declspec(align(4096)) uint8_t vmcb[4096], want[4096];

/** Interrupt the delivery of `event`, and compare: EVENTINJ is `back`, and nothing else moved. */
static int gives(uint64_t event, uint64_t dr6, int bus_lock, IpEventWay way, uint64_t back)
{
    for (unsigned i = 0; i < sizeof want; ++i) want[i] = (uint8_t)(i * 7 + 3);
    memset(want + 0x0a8, 0, 8); /* as ip_exit_begin() leaves it */
    memcpy(want + 0x088, &event, 8);
    memcpy(want + 0x568, &dr6, 8);
    memcpy(vmcb, want, sizeof vmcb);
    memcpy(want + 0x0a8, &back, 8);
    const IpEventWay got = ip_event_back(vmcb, bus_lock);
    if (got == way && !memcmp(vmcb, want, sizeof vmcb)) return 1;
    printf("event %llX, DR6 %llX, bus lock %d: way %d, back %llX\n", event, dr6, bus_lock, (int)got, ip_vmcb64(vmcb, 0x0a8));
    return 0;
}

/** All types, all vectors, with and without an error code, V and reserved bits. */
static int check_all(void)
{
    for (unsigned type = 0; type < 8; ++type)
        for (unsigned vector = 0; vector < 256; ++vector)
            for (unsigned ev = 0; ev < 2; ++ev) {
                const uint64_t event = UINT64_C(0xabcd1234) << 32 | 0x80000000u | ev << 11 | type << 8 | vector;
                const int again = type == 4 || (type == 3 && (vector == 1 || vector == 3 || vector == 4));
                const int real = type == 0 || type == 2 || type == 3;
                const IpEventWay way = again ? IpEventRerun : real ? IpEventInject : IpEventReserved;
                CHECK(gives(event, Clean, 0, way, way == IpEventInject ? event : 0));
                CHECK(gives(event | 0x7ffff000, Clean, 0, way, way == IpEventInject ? event : 0));
                CHECK(gives(event & ~UINT64_C(0x80000000), Clean, 0, IpEventNone, 0));
            }
    return 0;
}

/** Vector 1 as an exception: a cause in DR6 makes it a #DB. */
static int check_debug(void)
{
    static const struct { int line; uint32_t dr6; int bus_lock, cause; } row[] = {
        {__LINE__, 0xffff0ff0, 0, 0}, {__LINE__, 0xffff0ff0, 1, 0},
        {__LINE__, 0xffff0ff1, 0, 1}, {__LINE__, 0xffff0ff2, 0, 1}, /* B0, B1 */
        {__LINE__, 0xffff0ff4, 0, 1}, {__LINE__, 0xffff0ff8, 0, 1}, /* B2, B3 */
        {__LINE__, 0xffff2ff0, 0, 1}, {__LINE__, 0xffff4ff0, 0, 1}, /* BD, BS */
        {__LINE__, 0xffff8ff0, 0, 1},                               /* BT */
        {__LINE__, 0xffff07f0, 1, 1}, {__LINE__, 0xffff07f0, 0, 0}, /* BLD = 0, with the trap and without */
        {__LINE__, 0x00000000, 0, 0}, {__LINE__, 0x00000000, 1, 1}, /* an operating system has written 0 */
    };
    for (unsigned i = 0; i < sizeof row / sizeof row[0]; ++i) {
        const IpEventWay way = row[i].cause ? IpEventInject : IpEventRerun;
        /* The error code is undefined without EV and does not go back. */
        if (!gives(UINT64_C(0x7780000301), row[i].dr6, row[i].bus_lock, way, row[i].cause ? 0x80000301 : 0)) {
            printf("line %d: failed\n", row[i].line);
            return 1;
        }
    }
    /* As an interrupt or an NMI it is no #DB, whatever DR6 has. */
    CHECK(gives(0x80000001, 0xffff4ff0, 1, IpEventInject, 0x80000001));
    CHECK(gives(0x80000201, 0xffff4ff0, 1, IpEventInject, 0x80000201));
    CHECK(gives(0x80000401, 0xffff4ff0, 1, IpEventRerun, 0)); /* INT 1 with two bytes */
    return 0;
}

/** The #DB that ip_exit_done() injects behind an instruction with TF is known by its own DR6. */
static int check_own(void)
{
    const uint64_t rip = 0x1000, flags = 0x102, dr6 = Clean;
    memset(vmcb, 0, sizeof vmcb);
    memcpy(vmcb + 0x578, &rip, 8);
    memcpy(vmcb + 0x570, &flags, 8);
    memcpy(vmcb + 0x568, &dr6, 8);
    CHECK(!ip_exit_done(vmcb, rip + 2, 0) && ip_vmcb64(vmcb, 0x0a8) == 0x80000301);
    const uint64_t event = ip_vmcb64(vmcb, 0x0a8);
    ip_exit_begin(vmcb);
    memcpy(vmcb + 0x088, &event, 8);
    CHECK(ip_event_back(vmcb, 0) == IpEventInject && ip_vmcb64(vmcb, 0x0a8) == 0x80000301);
    return 0;
}

int main(void)
{
    if (check_all() || check_debug() || check_own()) return 1;
    puts("ip_event: all types and vectors, #DB and INT1");
    return 0;
}
