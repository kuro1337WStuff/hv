/** @file Host test of firmware/ip_look_boot.h: Boot#### variables, whole and damaged.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_look_boot_test.c, run without arguments. */
#define HV_NPT_HOST_TYPES /* ip_msr.h's chain uses the firmware's integer names */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../firmware/ip_look_boot.h"

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); ++failures; } } while (0)
static int is(const char *got, const char *name) { return got && !strcmp(got, name); }

static uint8_t v[512];
static uint32_t size, path;
static void start(uint32_t attributes)
{
    memset(v, 0, sizeof v);
    v[0] = (uint8_t)attributes;
    v[1] = (uint8_t)(attributes >> 8);
    v[6] = 'N';
    v[8] = 'V';
    size = path = 12;
}
static void node(uint8_t type, uint8_t sub, uint32_t bytes, uint8_t four, uint8_t five)
{
    v[size] = type;
    v[size + 1] = sub;
    v[size + 2] = (uint8_t)bytes;
    v[size + 3] = (uint8_t)(bytes >> 8);
    if (bytes > 4) v[size + 4] = four;
    if (bytes > 5) v[size + 5] = five;
    size += bytes;
    v[4] = (uint8_t)(size - path);
    v[5] = (uint8_t)((size - path) >> 8);
}
/** Read a copy that ends with the variable, so that a read behind it is outside the block. */
static const char *option(IpBootOption *o)
{
    uint8_t *copy = malloc(size ? size : 1);
    if (!copy) exit(1);
    memcpy(copy, v, size);
    const char *why = ip_boot_option(copy, size, o);
    free(copy);
    return why;
}
static const char *kind(uint8_t type, uint8_t sub, uint32_t bytes, uint8_t four)
{
    static IpBootOption o;
    start(1);
    node(1, 1, 6, 0, 3);
    node(type, sub, bytes, four, 0);
    node(0x7f, 0xff, 4, 0, 0);
    CHECK(!option(&o));
    return o.kind;
}

/** The number in a variable's name, or -1; `kind` as ip_boot_name() leaves it. */
static uint32_t named;
static int number(const char *name)
{
    uint16_t *wide = malloc((strlen(name) + 1) * 2); /* so that a read behind the end is outside the block */
    if (!wide) exit(1);
    for (size_t i = 0; i <= strlen(name); ++i) wide[i] = (uint8_t)name[i];
    named = 99;
    const int n = ip_boot_name(wide, &named);
    free(wide);
    return n;
}
static void check_names(void)
{
    CHECK(number("Boot0000") == 0 && named == 0);
    CHECK(number("Boot00AF") == 0xaf && number("BootFFFF") == 0xffff);
    CHECK(number("Driver0012") == 0x12 && named == 1);
    CHECK(number("SysPrep0001") == 1 && named == 2);
    CHECK(number("OsRecovery0002") == 2 && named == IpBootOsRecovery);
    CHECK(number("PlatformRecovery0000") == 0 && named == 4);
    static const char *const other[] = {"BootOrder", "BootNext", "BootCurrent", "Boot00af", "Boot000", "Boot00000", "boot0000",
                                        "DriverOrder", "Driver", "Key0000", "XBoot0000", "", "B"};
    for (unsigned i = 0; i < sizeof other / sizeof other[0]; ++i) CHECK(number(other[i]) == -1 && named == 99);
}

int main(void)
{
    IpBootOption o;
    check_names();
    start(0x101);
    node(2, 1, 12, 0xd0, 0x41);
    node(1, 1, 6, 1, 2); /* function 1, device 2 */
    node(1, 1, 6, 0, 0);
    node(3, 11, 37, 0xaa, 0xbb);
    node(3, 12, 27, 0, 0);
    node(0x7f, 0xff, 4, 0, 0);
    size += 9; /* data for the program behind the list */
    CHECK(!option(&o) && o.attributes == 0x101 && o.nodes == 5 && o.steps == 2 && o.mac && is(o.kind, "NETWORK"));
    CHECK(o.node[0][0] == 2 && o.node[3][0] == 3 && o.node[3][1] == 11 && o.step[0] == 0x11 && o.step[1] == 0);
    static const uint8_t way[] = {0x11, 0x00}, wrong[] = {0x10, 0x00}, longer[] = {0x11, 0x00, 0x00};
    CHECK(ip_boot_leads_to(&o, way, 2) && !ip_boot_leads_to(&o, wrong, 2) && !ip_boot_leads_to(&o, longer, 3));
    CHECK(!ip_boot_leads_to(&o, way, 0) && !ip_boot_leads_to(&o, way, IpBootSteps + 1));

    CHECK(is(kind(3, 13, 60, 0), "NETWORK") && is(kind(3, 24, 4, 0), "NETWORK") && is(kind(5, 1, 9, 0x80), "NETWORK") &&
          is(kind(5, 1, 9, 6), "NETWORK"));
    CHECK(is(kind(4, 1, 42, 0), "DISK") && is(kind(3, 18, 10, 0), "DISK") && is(kind(3, 23, 16, 0), "DISK") && is(kind(5, 1, 9, 2), "DISK"));
    CHECK(is(kind(4, 2, 24, 0), "CD") && is(kind(5, 1, 9, 3), "CD") && is(kind(4, 6, 20, 0), "FIRMWARE APP"));
    CHECK(is(kind(3, 5, 6, 0), "USB") && is(kind(5, 1, 9, 5), "USB") && is(kind(4, 4, 8, 'a'), "OTHER") && is(kind(5, 1, 9, 1), "OTHER"));
    CHECK(is(kind(5, 1, 4, 2), "OTHER")); /* too short to hold its device type */

    /* What is printed of the nodes: of a MAC address not one byte. */
    static IpLookLine l;
    start(1);
    node(2, 1, 12, 0xd0, 0x41);
    node(3, 11, 37, 0xaa, 0xbb);
    node(3, 12, 27, 0, 0);
    node(0x7f, 0xff, 4, 0, 0);
    CHECK(!option(&o));
    ip_boot_nodes(&l, &o);
    CHECK(is(ip_look_end(&l), "0201,MAC,030C\r\n"));
    static const uint8_t order[] = {3, 0, 0, 1, 7};
    CHECK(is(ip_boot_listed(order, 5, 1, 3), "1") && is(ip_boot_listed(order, 5, 1, 0x100), "1"));
    CHECK(is(ip_boot_listed(order, 5, 1, 1), "0") && is(ip_boot_listed(order, 5, 1, 7), "0") && is(ip_boot_listed(order, 0, 1, 3), "0"));
    CHECK(is(ip_boot_listed(order, 5, 0, 3), "?"));

    /* Damaged: every length of a good one, too. */
    start(1);
    node(1, 1, 6, 0, 3);
    node(4, 1, 42, 0, 0);
    node(0x7f, 0xff, 4, 0, 0);
    const uint32_t whole = size;
    for (size = 0; size < whole; ++size) CHECK(option(&o) != 0);
    size = 5; CHECK(is(option(&o), "TOO SHORT"));
    size = 11; CHECK(is(option(&o), "NAME WITHOUT END"));
    size = whole - 1; CHECK(is(option(&o), "PATH LENGTH"));
    size = whole; CHECK(!option(&o) && is(o.kind, "DISK"));
    v[path + 2] = 0; CHECK(is(option(&o), "NODE LENGTH") && !o.nodes);
    v[path + 2] = 3; CHECK(is(option(&o), "NODE LENGTH"));
    v[path + 3] = 1; CHECK(is(option(&o), "NODE LENGTH"));
    v[path + 2] = 6; v[path + 3] = 0; v[4] -= 4; /* the list ends in front of its end node */
    CHECK(is(option(&o), "PATH WITHOUT END") && o.nodes == 2 && is(o.kind, "DISK"));
    v[4] = v[5] = 0; CHECK(is(option(&o), "PATH WITHOUT END") && !o.nodes);

    /* More nodes than are kept are counted; the end of an instance ends the first path. */
    start(1);
    for (unsigned i = 0; i < IpBootNodes + 3; ++i) node(1, 1, 6, 0, (uint8_t)i);
    node(0x7f, 0x01, 4, 0, 0);
    node(3, 11, 37, 0, 0);
    node(0x7f, 0xff, 4, 0, 0);
    CHECK(!option(&o) && o.nodes == IpBootNodes + 3 && o.steps == IpBootNodes + 3 && !o.mac && is(o.kind, "OTHER"));
    ip_boot_nodes(&l, &o);
    CHECK(strstr(ip_look_end(&l), ",0101:CUT=0000000000000003\r\n"));

    if (failures) { printf("ip_look_boot_test: %d FAILED\n", failures); return 1; }
    printf("ip_look_boot_test: ok\n");
    return 0;
}
