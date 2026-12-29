/** @file Host test of firmware/ip_acpi_without.h: the system's copies of the lists do not have the table, the firmware's
 * lists are as they were, and of the table itself nothing is left. The lists are read back by a reader of its own here,
 * by ACPI 6.6 pp. 175, 176, 180 and 181.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_acpi_without_test.c, run without arguments. */
#define HV_NPT_HOST_TYPES /* ip_look.h's chain uses the firmware's integer names */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_acpi_without.h"

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); ++failures; } } while (0)
static int is(const char *got, const char *name) { return got && !strcmp(got, name); }

/* ---- the machine: 64 KiB of memory from 7F000000h on ---- */
#define BASE UINT64_C(0x7f000000)
enum { Bytes = 0x10000, Rsdp = 0x100, Xsdt = 0x1000, Rsdt = 0x2000, Tables = 0x3000, TablesEnd = 0x5000, Closed = 0x9000,
       Copies = 0xa000, Length = 0x40 };
static uint8_t ram[Bytes], before[Bytes];
static uint32_t locked; /* the table here cannot be written; 0: none */
static const uint8_t *at(void *ctx, uint64_t pa, uint32_t len)
{
    CHECK(ctx == ram);
    if (pa < BASE || pa - BASE >= Bytes || len > Bytes - (pa - BASE)) return 0;
    if (pa - BASE < Closed + 0x1000 && pa - BASE + len > Closed) return 0; /* a page that nobody may read */
    return ram + (pa - BASE);
}
static const uint8_t *change(void *ctx, uint64_t pa, uint32_t len)
{
    if (locked && pa - BASE < locked + 0x100 && pa - BASE + len > locked) return 0;
    return at(ctx, pa, len);
}
static const IpAcpiMemory memory = {at, change, ram};

static void put(uint32_t where, uint64_t value, unsigned bytes)
{
    for (unsigned i = 0; i < bytes; ++i) ram[where + i] = (uint8_t)(value >> 8 * i);
}
static uint64_t get(uint32_t where, unsigned bytes)
{
    uint64_t v = 0;
    for (unsigned i = 0; i < bytes; ++i) v |= (uint64_t)ram[where + i] << 8 * i;
    return v;
}
static uint8_t sum(uint32_t where, uint32_t bytes)
{
    uint8_t s = 0;
    for (uint32_t i = 0; i < bytes; ++i) s = (uint8_t)(s + ram[where + i]);
    return s;
}
static void seal(uint32_t where, uint32_t bytes, uint32_t check) { ram[where + check] = 0; ram[where + check] = (uint8_t)(0 - sum(where, bytes)); }

/** A list that names these tables, four letters each: "FACPIVRSAPIC". "????" is in the page that is closed, "...." is an
 * entry of 0. A small letter in front, "iVRS", is a second table of that signature, at a place of its own. */
static void list(uint32_t where, const char *signature, uint32_t entry, const char *names)
{
    const uint32_t n = (uint32_t)strlen(names) / 4, bytes = 36 + n * entry;
    memcpy(ram + where, signature, 4);
    put(where + 4, bytes, 4);
    ram[where + 8] = 1;
    memcpy(ram + where + 10, "BOARDSTHE LISTSabcdefghijkl", 26);
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t table = Closed + 0x40;
        if (!memcmp(names + 4 * i, "....", 4)) { put(where + 36 + i * entry, 0, entry); continue; }
        if (memcmp(names + 4 * i, "????", 4)) {
            for (table = Tables; ram[table + 0x80] && memcmp(ram + table + 0x80, names + 4 * i, 4); table += 0x100) {}
            memcpy(ram + table + 0x80, names + 4 * i, 4); /* the name in the test, behind the table */
            memcpy(ram + table, names + 4 * i, 4);
            ram[table] &= (uint8_t)~0x20;
            put(table + 4, Length, 4);
            ram[table + 8] = 2;
            memset(ram + table + 10, 0x77, Length - 10);
            memcpy(ram + table + 16, "VMW IVRS", 8);
            seal(table, Length, 9);
        }
        put(where + 36 + i * entry, BASE + table, entry);
    }
    seal(where, bytes, 9);
}
/** @param older what the RSDT names, NULL: there is none. @param rsdp_bytes 36 or more. */
static void machine_of(const char *names, const char *older, uint32_t rsdp_bytes)
{
    locked = 0;
    memset(ram, 0, sizeof ram);
    memcpy(ram + Rsdp, "RSD PTR ", 8);
    memcpy(ram + Rsdp + 9, "BOARDS", 6);
    ram[Rsdp + 15] = 2;
    put(Rsdp + 16, older ? BASE + Rsdt : 0, 4);
    put(Rsdp + 20, rsdp_bytes, 4);
    put(Rsdp + 24, BASE + Xsdt, 8);
    for (uint32_t i = 36; i < rsdp_bytes; ++i) ram[Rsdp + i] = (uint8_t)i;
    seal(Rsdp, 20, 8);
    seal(Rsdp, rsdp_bytes, 32);
    list(Xsdt, "XSDT", 8, names);
    if (older) list(Rsdt, "RSDT", 4, older);
    memset(ram + Copies, 0xa5, Bytes - Copies);
    memcpy(before, ram, sizeof ram);
}
static void machine(const char *names, const char *older) { machine_of(names, older, 36); }

/** The names that a system finds in a list, or "BAD". */
static const char *names_in(uint64_t list_pa, const char *signature, uint32_t entry)
{
    static char text[4][256];
    static unsigned turn;
    char *t = text[turn = (turn + 1) & 3];
    const uint32_t where = (uint32_t)(list_pa - BASE), bytes = (uint32_t)get(where + 4, 4);
    t[0] = 0;
    if (memcmp(ram + where, signature, 4) || bytes < 36 || (bytes - 36) % entry || sum(where, bytes)) return "BAD";
    if (memcmp(ram + where + 10, "BOARDSTHE LISTSabcdefghijkl", 26) || ram[where + 8] != 1) return "BAD";
    for (uint32_t i = 36; i < bytes; i += entry) {
        const uint64_t pa = get(where + i, entry);
        if (!pa) { strncat_s(t, 256, "....", 4); continue; }
        const uint8_t *table = at(ram, pa, 36);
        if (table && sum((uint32_t)(pa - BASE), (uint32_t)get((uint32_t)(pa - BASE) + 4, 4))) return "BAD";
        strncat_s(t, 256, table ? (const char *)table : "????", 4);
    }
    return t;
}
static IpAcpiLists lists;
static const char *ask(void) { return ip_acpi_lists(BASE + Rsdp, &memory, "IVRS", &lists); }

/** @param own what the firmware's lists lead to afterwards. */
static void goes(int line, const char *names, const char *older, uint32_t rsdp_bytes, const char *left, const char *older_left,
                 const char *own, const char *own_older, uint32_t named)
{
    machine_of(names, older, rsdp_bytes);
    int ok = !ask() && lists.named == named && !memcmp(ram, before, sizeof ram); /* only asked */
    ok = ok && lists.bytes <= Bytes - Copies;
    if (ok) ip_acpi_without(&lists, &memory, "IVRS", ram + Copies, BASE + Copies);
    /* The copies. */
    ok = ok && !memcmp(ram + Copies, "RSD PTR ", 8) && !memcmp(ram + Copies + 9, "BOARDS", 6) && ram[Copies + 15] == 2 &&
         get(Copies + 20, 4) == rsdp_bytes && !sum(Copies, 20) && !sum(Copies, rsdp_bytes);
    for (uint32_t i = 36; i < rsdp_bytes; ++i) ok = ok && ram[Copies + i] == (uint8_t)i;
    const uint64_t x = get(Copies + 24, 8), r = get(Copies + 16, 4);
    ok = ok && x >= BASE + Copies + rsdp_bytes && x < BASE + Bytes && !strcmp(names_in(x, "XSDT", 8), left);
    if (older) ok = ok && r >= x + get((uint32_t)(x - BASE) + 4, 4) && r < BASE + Bytes && !strcmp(names_in(r, "RSDT", 4), older_left);
    else ok = ok && !r;
    for (uint32_t i = Copies + lists.bytes; i < Bytes; ++i) ok = ok && ram[i] == 0xa5; /* no more was written than was asked for */
    /* The firmware's own lists, byte for byte, and where they lead now. */
    ok = ok && !memcmp(ram, before, Tables) && !strcmp(names_in(BASE + Xsdt, "XSDT", 8), own);
    if (older) ok = ok && !strcmp(names_in(BASE + Rsdt, "RSDT", 4), own_older);
    for (uint32_t t = Tables; t < TablesEnd; t += 0x100) {
        if (memcmp(before + t, "IVRS", 4)) { ok = ok && !memcmp(ram + t, before + t, 0x100); continue; }
        ok = ok && !memcmp(ram + t + Length, before + t + Length, 0x100 - Length); /* nothing behind it */
        ok = ok && get(t + 4, 4) == Length && ram[t + 8] == 1 && !memcmp(ram + t + 10, "BOARDSTHE LISTSabcdefghijkl", 26);
        for (uint32_t i = 36; i < Length; ++i) ok = ok && !ram[t + i];
    }
    /* Asked again, from either RSDP, there is nothing. */
    ok = ok && !ask() && !lists.named && !ip_acpi_lists(BASE + Copies, &memory, "IVRS", &lists) && !lists.named;
    if (!ok) { printf("FAIL: line %d: %s without IVRS\n", line, names); ++failures; }
}
#define GOES(names, older, left, older_left, own, own_older, named) \
    goes(__LINE__, names, older, 36, left, older_left, own, own_older, named)

static void refused(int line, const char *name, uint32_t named)
{
    memcpy(before, ram, sizeof ram);
    const char *why = ask();
    if (!is(why, name) || lists.named != named || memcmp(ram, before, sizeof ram)) {
        printf("FAIL: line %d: %s expected, got %s with %u\n", line, name, why ? why : "nothing", lists.named);
        ++failures;
    }
    machine("FACPIVRSAPIC", "FACPIVRSAPIC");
}
#define REFUSED(name, named) refused(__LINE__, name, named)

int main(void)
{
    GOES("FACPIVRSAPIC", "FACPIVRSAPIC", "FACPAPIC", "FACPAPIC", "FACPOEM0APIC", "FACPOEM0APIC", 2);
    GOES("IVRSFACPAPIC", "FACPAPICIVRS", "FACPAPIC", "FACPAPIC", "OEM0FACPAPIC", "FACPAPICOEM0", 2); /* the first, the last */
    GOES("FACPIVRSAPICIVRSMCFG", "IVRS", "FACPAPICMCFG", "", "FACPOEM0APICOEM0MCFG", "OEM0", 3); /* twice; a list ends up empty */
    GOES("FACPIVRS", "FACPiVRS", "FACP", "FACP", "FACPOEM0", "FACPOEM0", 2); /* another copy for older systems */
    GOES("FACPIVRS", 0, "FACP", 0, "FACPOEM0", 0, 1); /* no RSDT */
    GOES("FACPIVRS", "FACPAPIC", "FACP", "FACPAPIC", "FACPOEM0", "FACPAPIC", 1);
    GOES("FACPAPIC", "FACPIVRS", "FACPAPIC", "FACP", "FACPAPIC", "FACPOEM0", 1); /* only the older one names it */
    GOES("FACPAPIC", "FACPAPIC", "FACPAPIC", "FACPAPIC", "FACPAPIC", "FACPAPIC", 0);
    GOES("....IVRSFACP", "IVRSFACP....", "....FACP", "FACP....", "....OEM0FACP", "OEM0FACP....", 2); /* an entry of 0 stays */
    GOES("FACPIVRTIVR XVRSIXRSIVXS", 0, "FACPIVRTIVR XVRSIXRSIVXS", 0, "FACPIVRTIVR XVRSIXRSIVXS", 0, 0); /* all four letters */
    goes(__LINE__, "FACPIVRS", "IVRSFACP", 100, "FACP", "FACP", "FACPOEM0", "OEM0FACP", 2); /* a longer RSDP */

    machine("FACPIVRSAPIC", "FACPIVRSAPIC");
    ram[Rsdp] = 'X'; REFUSED("NO RSDP", 0);
    ++ram[Xsdt + 40]; REFUSED("NO XSDT", 0);
    ++ram[Rsdt + 40]; REFUSED("ACPI RSDT", 0);
    ram[Rsdt] = 'X'; seal(Rsdt, 48, 9); REFUSED("ACPI RSDT", 0);
    put(Rsdt + 4, 47, 4); seal(Rsdt, 47, 9); REFUSED("ACPI RSDT", 0);
    put(Rsdt + 4, 32, 4); seal(Rsdt, 32, 9); REFUSED("ACPI RSDT", 0);
    put(Rsdt + 4, 0x10004, 4); REFUSED("ACPI RSDT", 0);
    put(Rsdp + 16, BASE + Closed, 4); seal(Rsdp, 20, 8); seal(Rsdp, 36, 32); REFUSED("ACPI RSDT", 0);
    /* A table that nobody can read could be another IVRS: in either list, in front of the one that is known or behind it,
     * and also where no list has one. */
    machine("????IVRS", "FACPIVRS"); REFUSED("ACPI TABLE NOT READ", 0);
    machine("FACPIVRS????", "FACPIVRS"); REFUSED("ACPI TABLE NOT READ", 1);
    machine("FACPIVRS", "IVRS????"); REFUSED("ACPI TABLE NOT READ", 2);
    machine("FACPAPIC????", 0); REFUSED("ACPI TABLE NOT READ", 0);
    put(Tables + 0x104, 35, 4); REFUSED("ACPI TABLE", 1);
    put(Tables + 0x104, 0x10001, 4); REFUSED("ACPI TABLE", 1);
    put(Tables + 0x104, Closed - Tables, 4); REFUSED("ACPI TABLE", 1); /* it runs into the closed page */
    locked = Tables + 0x100; REFUSED("ACPI TABLE NOT WRITABLE", 1);
    machine("FACPIVRS", "FACPiVRS"); locked = Tables + 0x200; REFUSED("ACPI TABLE NOT WRITABLE", 2); /* the older one's */
    machine("FACPAPIC", "FACPAPIC"); locked = Tables; CHECK(!ask() && !lists.named); /* others are not written to */

    /* A damaged IVRS goes as well: ip_iommu_ask() judges it, not this. */
    machine("FACPIVRSAPIC", "FACPIVRSAPIC");
    ++ram[Tables + 0x100 + 20];
    CHECK(!ask() && lists.named == 2);

    if (failures) { printf("ip_acpi_without_test: %d FAILED\n", failures); return 1; }
    printf("ip_acpi_without_test: ok\n");
    return 0;
}
