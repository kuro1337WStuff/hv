/** @file Host test of firmware/ip_look_smbios.h: entry points and tables, whole and damaged, and
 * that nothing of another structure is handed out.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_look_smbios_test.c, run without arguments. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../firmware/ip_look_smbios.h"

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); ++failures; } } while (0)
static int is(const char *got, const char *name) { return got && !strcmp(got, name); }

/* ---- entry points ---- */
static uint8_t entry[0x1f];
static uint32_t entry_bytes;
static const uint8_t *map(void *ctx, uint64_t pa, uint32_t length)
{
    (void)ctx;
    return pa == 0x5000 && length <= entry_bytes ? entry : 0;
}
static void sum(uint32_t length, unsigned where)
{
    uint8_t s = 0;
    entry[where] = 0;
    for (uint32_t i = 0; i < length; ++i) s = (uint8_t)(s + entry[i]);
    entry[where] = (uint8_t)(0 - s);
}
static void check_entry(void)
{
    IpSmbiosTable t = {0, 0, 0, 0};
    entry_bytes = sizeof entry;
    memcpy(entry, "_SM_", 4);
    entry[5] = 0x1f; entry[6] = 2; entry[7] = 8;
    entry[0x16] = 0x34; entry[0x17] = 0x12; entry[0x1a] = 0x0f;
    sum(0x1f, 4);
    CHECK(!ip_smbios_entry(0x5000, 0, map, 0, &t) && t.at == 0xf0000 && t.bytes == 0x1234 && t.major == 2 && t.minor == 8);
    CHECK(is(ip_smbios_entry(0x5000, 1, map, 0, &t), "NO ENTRY POINT") && is(ip_smbios_entry(0x6000, 0, map, 0, &t), "NO ENTRY POINT"));
    entry[0x18] ^= 1;
    CHECK(is(ip_smbios_entry(0x5000, 0, map, 0, &t), "ENTRY POINT SUM"));
    entry[5] = 0x1e; sum(0x1e, 4);
    CHECK(!ip_smbios_entry(0x5000, 0, map, 0, &t));
    entry[5] = 0x1d; sum(0x1d, 4);
    CHECK(is(ip_smbios_entry(0x5000, 0, map, 0, &t), "NO ENTRY POINT"));
    entry[5] = 0xff; /* longer than what can be read */
    CHECK(is(ip_smbios_entry(0x5000, 0, map, 0, &t), "NO ENTRY POINT"));

    memset(entry, 0, sizeof entry);
    entry_bytes = 0x18;
    memcpy(entry, "_SM3_", 5);
    entry[6] = 0x18; entry[7] = 3; entry[8] = 5;
    entry[0x0d] = 0x20; entry[0x14] = 1;
    sum(0x18, 5);
    CHECK(!ip_smbios_entry(0x5000, 1, map, 0, &t) && t.at == UINT64_C(0x100000000) && t.bytes == 0x2000 && t.major == 3 && t.minor == 5);
}

/* ---- the table ---- */
static uint8_t table[2048];
static uint32_t used;
static void add(const uint8_t *body, uint32_t length, const char *strings, uint32_t strings_bytes)
{
    memcpy(table + used, body, length);
    used += length;
    memcpy(table + used, strings, strings_bytes);
    used += strings_bytes;
}
#define ADD(strings, ...) do { const uint8_t b[] = {__VA_ARGS__}; add(b, sizeof b, strings, sizeof strings); } while (0)
static IpSmbiosEntry seen[16];
static unsigned count;
static void see(void *ctx, const IpSmbiosEntry *e)
{
    (void)ctx;
    if (count < 16) seen[count] = *e;
    ++count;
}
/** Walk a copy that ends with the table, so that a read behind it is outside the block. */
static const char *walk(uint32_t *structures)
{
    uint8_t *copy = malloc(used ? used : 1);
    if (!copy) exit(1);
    memcpy(copy, table, used);
    count = 0;
    memset(seen, 0, sizeof seen);
    const char *why = ip_smbios_walk(copy, used, see, 0, structures);
    free(copy);
    return why;
}
static void check_walk(void)
{
    uint32_t n;
    used = 0;
    /* System information: a serial number and a UUID. */
    ADD("MAKER\0SERIAL-1\0", 1, 0x1b, 0, 1, 1, 0, 0, 2, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 6, 0, 0);
    ADD("J1\0LAN\0", 8, 9, 0, 2, 1, 0, 2, 0x0b, 0x1f);
    ADD("USB1\0", 8, 9, 0, 3, 1, 0, 0, 0x12, 0x10);
    ADD("PCIEX16\0", 9, 0x11, 0, 4, 1, 0xa5, 0x0d, 4, 3, 1, 0, 0x0c, 1, 0, 0, 1, 0x08);
    ADD("M2\0", 9, 0x11, 0, 5, 1, 0xa5, 0x0d, 3, 3, 1, 0, 0x0c, 1, 0, 0, 0xff, 0xff);
    ADD("VGA\0Onboard Ethernet\0", 10, 8, 0, 6, 0x83, 1, 0x85, 2);
    ADD("Onboard LAN\0", 41, 0x0b, 0, 7, 1, 0x85, 1, 0, 0, 3, 0x01);
    ADD("Board Sound\0", 41, 0x0b, 0, 8, 1, 0x87, 1, 0xff, 0xff, 0xff, 0xff);
    ADD("LAN 00:11:22:aa:bb:cc\0", 41, 0x0b, 0, 9, 1, 0x05, 2, 0xff, 0xff, 0xff, 0xff);
    const uint32_t end = used;
    ADD("\0", 127, 4, 0, 10);
    ADD("BEHIND\0", 41, 0x0b, 0, 7, 1, 0x85, 1, 0, 0, 3, 0x01);
    CHECK(!walk(&n) && n == 10 && count == 5);
    CHECK(seen[0].type == 8 && is(seen[0].label, "LAN") && seen[0].place == IpSmbiosNoPlace);
    CHECK(seen[1].type == 9 && seen[1].what == 4 && seen[1].place == 0x010800 && is(seen[1].label, "PCIEX16"));
    CHECK(seen[2].type == 10 && seen[2].what == 0x85 && is(seen[2].label, "Onboard Ethernet"));
    CHECK(seen[3].type == 41 && seen[3].what == 0x85 && seen[3].instance == 1 && seen[3].place == 0x030100);
    CHECK(seen[4].what == 0x05 && seen[4].instance == 2 && is(seen[4].label, "HIDDEN") && seen[4].place == IpSmbiosNoPlace);
    for (unsigned i = 0; i < count; ++i) CHECK(!strstr(seen[i].label, "SERIAL"));
    used = end; /* no end-of-table structure: the old kind of entry point gives the exact length */
    CHECK(!walk(&n) && n == 9 && count == 5);
    /* Every shorter table ends without a read behind it. */
    for (used = end; used-- > 0;) { (void)walk(&n); CHECK(count <= 5 && n <= 9); }

    used = 0;
    ADD("\0", 8, 3, 0, 1);
    CHECK(is(walk(&n), "STRUCTURE LENGTH") && !n && !count);
    used = 0;
    ADD("\0", 41, 0xff, 0, 1);
    CHECK(is(walk(&n), "STRUCTURE LENGTH") && !count);
    used = 0;
    ADD("LAN", 41, 0x0b, 0, 7, 1, 0x85, 1, 0, 0, 3, 1);
    --used; /* neither zero */
    CHECK(is(walk(&n), "STRINGS WITHOUT END") && !count);
    ++used; /* one of two */
    CHECK(is(walk(&n), "STRINGS WITHOUT END") && !count);
    used = 0; /* a string number that leads behind the strings, and a structure without its last fields */
    ADD("LAN\0", 41, 0x0b, 0, 7, 9, 0x85, 1, 0, 0, 3, 1);
    ADD("LAN\0", 41, 0x0a, 0, 7, 1, 0x85, 1, 0, 0, 3);
    CHECK(!walk(&n) && n == 2 && count == 1 && !seen[0].label[0]);
    used = 0; /* unprintable, too long, and eight hexadecimal digits, in a row or as a MAC with blanks */
    ADD("L\x01N\x80 and a name that is too long\0", 41, 0x0b, 0, 7, 1, 0x85, 1, 0, 0, 3, 1);
    ADD("LAN S/N 0123abcd\0", 41, 0x0b, 0, 7, 1, 0x85, 1, 0, 0, 3, 1);
    ADD("LAN 02 1a 2B 3c 4D 5e\0", 41, 0x0b, 0, 7, 1, 0x85, 1, 0, 0, 3, 1);
    CHECK(!walk(&n) && count == 3 && strlen(seen[0].label) == IpSmbiosLabel && !strncmp(seen[0].label, "L.N. and", 8) &&
          is(seen[1].label, "HIDDEN") && is(seen[2].label, "HIDDEN"));
    used = 0; /* segment 1 is no place that the port configuration reads reach */
    ADD("LAN\0", 41, 0x0b, 0, 7, 1, 0x85, 1, 1, 0, 3, 1);
    CHECK(!walk(&n) && count == 1 && seen[0].place == IpSmbiosNoPlace);
}

int main(void)
{
    check_entry();
    check_walk();
    if (failures) { printf("ip_look_smbios_test: %d FAILED\n", failures); return 1; }
    printf("ip_look_smbios_test: ok\n");
    return 0;
}
