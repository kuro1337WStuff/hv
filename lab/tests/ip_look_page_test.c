/** @file Host test of firmware/ip_look_page.h on a console that scrolls as UEFI 2.11 p. 500 says:
 * at each stop every line since the last one has to be on the screen, whole.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_look_page_test.c, run without arguments. */
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_look_page.h"

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); ++failures; } } while (0)

/* The console: where the cursor is, and how many rows have scrolled away. */
static uint32_t columns, rows, column, row, gone;
static void down(void) { if (row + 1 == rows) ++gone; else ++row; }
static void put(uint32_t length, int end)
{
    for (; length; --length) if (++column == columns) { column = 0; down(); }
    if (end) { column = 0; down(); }
}
/** Lines of these lengths in one group. Fails if the first row since a stop is gone at the next. */
static uint32_t run(const uint32_t *length, unsigned count, uint32_t width, uint32_t height, uint32_t question)
{
    IpLookPage p = {0, 0, 0, 0, 0, 0};
    columns = width;
    rows = height;
    column = row = gone = 0;
    ip_look_page_size(&p, width, height);
    ip_look_page_group(&p, 1);
    uint32_t top = 0; /* the first row since the last stop, counted from the start */
    unsigned lines = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (ip_look_page_full(&p, length[i])) {
            put(question, 0);
            CHECK(gone <= top || lines == 1);
            put(0, 1);
            ip_look_page_stop(&p);
            top = gone + row;
            lines = 0;
        }
        put(length[i], 1);
        ip_look_page_line(&p, length[i]);
        ++lines;
    }
    put(question, 0);
    CHECK(gone <= top || lines == 1);
    CHECK(p.part == p.stops + 1);
    return p.stops;
}

static int shorter(const char *line, const char *want)
{
    char out[200];
    memset(out, '#', sizeof out);
    return ip_look_page_short(line, (uint32_t)strlen(line), out) == strlen(want) - 2 && !strcmp(out, want);
}

int main(void)
{
    IpLookPage p = {0, 0, 0, 0, 0, 0};
    static const uint32_t modes[] = {2000, 0, 3100, 5120, 5120};
    CHECK(ip_look_page_largest(modes, 5, 0) == 3 && ip_look_page_largest(modes, 5, 4) == 4 && ip_look_page_largest(modes, 3, 0) == 2);
    CHECK(ip_look_page_largest(modes, 5, -1) == 3 && ip_look_page_largest(modes, 0, -1) == -1 && ip_look_page_largest(modes, 1, 0) == 0);
    CHECK(ip_look_page_largest(modes, 5, 9) == 3); /* a mode behind the list has no size */

    CHECK(shorter("A=0000000000030000:B=0000000000000000", "A=30000:B=0\r\n") && shorter("A=FEDCBA9876543210", "A=FEDCBA9876543210\r\n"));
    CHECK(shorter("A=000000000003000:B=00000000000300000", "A=000000000003000:B=00000000000300000\r\n")); /* 15 and 17 digits */
    CHECK(shorter("N=0002:0000000000000001", "N=0002:0000000000000001\r\n") && shorter("", "\r\n") && shorter("A=", "A=\r\n"));
    static uint32_t length[600];
    ip_look_page_size(&p, 128, 40);
    CHECK(p.columns == 128 && p.rows == 40);
    CHECK(ip_look_page_rows(&p, 0) == 1 && ip_look_page_rows(&p, 127) == 1 && ip_look_page_rows(&p, 128) == 2);
    static const uint64_t bad[][2] = {{0, 0}, {79, 25}, {80, 24}, {80, 0}, {UINT64_C(1) << 32, 25}, {80, UINT64_C(1) << 32}};
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        ip_look_page_size(&p, bad[i][0], bad[i][1]);
        CHECK(p.columns == 80 && p.rows == 25);
    }

    for (unsigned i = 0; i < 600; ++i) length[i] = 60;
    CHECK(run(length, 24, 80, 25, 40) == 0 && run(length, 25, 80, 25, 40) == 1);
    CHECK(run(length, 48, 80, 25, 40) == 1 && run(length, 49, 80, 25, 40) == 2);
    for (unsigned i = 0; i < 600; ++i) length[i] = 80; /* two rows each */
    CHECK(run(length, 12, 80, 25, 40) == 0 && run(length, 13, 80, 25, 40) == 1);
    for (unsigned i = 0; i < 600; ++i) length[i] = (i * 211 + i / 7 * 97) % 513;
    static const uint32_t size[][2] = {{80, 25}, {80, 50}, {100, 31}, {128, 40}, {240, 56}};
    for (unsigned i = 0; i < sizeof size / sizeof size[0]; ++i) CHECK(run(length, 600, size[i][0], size[i][1], 60) > 10);
    length[0] = length[1] = length[2] = 80 * 30; /* longer than the screen: a stop between them, and an end */
    CHECK(run(length, 3, 80, 25, 40) == 2);

    ip_look_page_size(&p, 80, 25);
    ip_look_page_group(&p, 1);
    CHECK(!ip_look_page_full(&p, 5000));
    for (unsigned i = 0; i < 24; ++i) ip_look_page_line(&p, 10);
    CHECK(ip_look_page_full(&p, 10));
    ip_look_page_stop(&p);
    CHECK(!p.used && p.part == 2 && p.stops == 1);
    ip_look_page_group(&p, 0); /* a dump: however long, no stop inside */
    for (unsigned i = 0; i < 100; ++i) ip_look_page_line(&p, 10);
    CHECK(p.part == 1 && p.stops == 1 && !ip_look_page_full(&p, 10));

    if (failures) { printf("ip_look_page_test: %d FAILED\n", failures); return 1; }
    printf("ip_look_page_test: ok\n");
    return 0;
}
