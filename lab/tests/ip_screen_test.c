/* Host test of firmware/ip_screen.h: a frame buffer made here, read back character by character.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_screen_test.c */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../firmware/ip_screen.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: failed: %s\n", __LINE__, #x); return 1; } } while (0)
enum { Wide = 1024, High = 768, Pitch = 1040, Ring = 16384, Guard = 0x5a5a5a5a };

static uint32_t *pixels;       /* one row more than the screen has */
static char ring[Ring];
static uint32_t written;

static void fill(void) { for (uint32_t i = 0; i < Pitch * (High + 1); ++i) pixels[i] = Guard; }

/* The character in a cell: '?' if it is none, '~' if nobody has drawn there. */
static char seen(const IpDisplay *d, uint32_t row, uint32_t col)
{
    static const char all[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789:=./-,";
    const uint32_t s = d->scale;
    const uint32_t *at = pixels + row * IpCellHigh * s * Pitch + col * IpCellWide * s;
    if (*at == Guard) return '~';
    for (const char *c = all; *c; ++c) {
        const uint8_t *g = ip_glyph(*c);
        int same = 1;
        for (uint32_t y = 0; y < IpCellHigh * s && same; ++y)
            for (uint32_t x = 0; x < IpCellWide * s && same; ++x) {
                const uint32_t cx = x / s, cy = y / s;
                const int on = g && cx < 5 && cy < 7 && (g[cx] >> cy & 1);
                same = at[y * Pitch + x] == (on ? 0x00ffffffu : 0u);
            }
        if (same) return *c;
    }
    return '?';
}
/* A row as text, without the blanks at its end. */
static const char *row_of(const IpDisplay *d, uint32_t row)
{
    static char text[2][256];
    static unsigned turn;
    char *t = text[turn++ & 1];
    uint32_t n = 0;
    for (; n < d->cols; ++n) t[n] = seen(d, row, n);
    while (n && t[n - 1] == ' ') --n;
    t[n] = 0;
    return t;
}
static int outside_untouched(const IpDisplay *d)
{
    for (uint32_t y = 0; y <= High; ++y)
        for (uint32_t x = 0; x < Pitch; ++x)
            if ((y >= (uint32_t)d->rows * IpCellHigh * d->scale || x >= (uint32_t)d->cols * IpCellWide * d->scale) &&
                pixels[y * Pitch + x] != Guard) return 0;
    return 1;
}
static void line(IpScreen *s, const char *text)
{
    ip_screen_text(s, text);
    ip_screen_text(s, "\r\n");
    while (ip_screen_pad(s)) {}
}
static void put(const char *text) { for (; *text; ++text) ring[written++ & (Ring - 1)] = *text; }
static int on_page(const IpDisplay *d, const char *text)
{
    for (uint32_t r = 0; r < d->rows; ++r) if (!strcmp(row_of(d, r), text)) return (int)r;
    return -1;
}

static int geometry(void)
{
    IpDisplay d;
    CHECK(ip_display_set(&d, 0x1000, 1920 * 1080 * 4, 1920, 1080, 1920) && d.scale == 2 && d.cols == 160 && d.rows == 60);
    CHECK(ip_display_set(&d, 0x1000, 3840ull * 2160 * 4, 3840, 2160, 3840) && d.scale == 4 && d.cols == 160 && d.rows == 60);
    CHECK(ip_display_set(&d, 0x1000, 1024 * 768 * 4, 1024, 768, 1024) && d.scale == 2 && d.cols == 85 && d.rows == 42);
    CHECK(ip_display_set(&d, 0x1000, 800 * 600 * 4, 800, 600, 800) && d.scale == 1);
    CHECK(ip_display_bytes(&d) <= 800 * 600 * 4);
    CHECK(!ip_display_set(&d, 0, 1920 * 1080 * 4, 1920, 1080, 1920));        /* no address: Blt only */
    CHECK(!ip_display_set(&d, 0x1002, 1920 * 1080 * 4, 1920, 1080, 1920));
    CHECK(!ip_display_set(&d, 0x1000, 1920 * 1080 * 4 - 4, 1920, 1080, 1920)); /* less memory than pixels */
    CHECK(!ip_display_set(&d, 0x1000, 1920 * 1080 * 4, 1920, 1080, 1919));
    CHECK(!ip_display_set(&d, 0x1000, 1920 * 1080 * 4, 320, 200, 320));
    CHECK(!ip_display_set(&d, 0x1000, ~0ull, 0xffffffffu, 0xffffffffu, 0xffffffffu));
    return 0;
}
static int list(void)
{
    IpScreen s = {0};
    IpDisplay d;
    const uint64_t big = 3840ull * 2160 * 4;
    CHECK(ip_display_set(&d, 0x80000000, big, 3840, 2160, 3840) && ip_screen_add(&s, &d));
    CHECK(!ip_screen_add(&s, &d) && s.count == 1);                           /* the same one by another handle */
    CHECK(ip_display_set(&d, 0x80001000, big, 3840, 2160, 3840) && !ip_screen_add(&s, &d));
    CHECK(ip_display_set(&d, 0x90000000, big, 3840, 2160, 3840) && ip_screen_add(&s, &d));
    CHECK(ip_display_set(&d, 0xa0000000, big, 3840, 2160, 3840) && !ip_screen_add(&s, &d) && s.count == 2); /* too much */
    memset(&s, 0, sizeof s);
    for (uint64_t i = 0; i < IpScreens; ++i)
        CHECK(ip_display_set(&d, 0x80000000 + (i << 24), 800 * 600 * 4, 800, 600, 800) && ip_screen_add(&s, &d));
    CHECK(ip_display_set(&d, 0xf0000000, 800 * 600 * 4, 800, 600, 800) && !ip_screen_add(&s, &d));
    uint64_t from;
    CHECK(ip_display_set(&d, 0x80000ffc, 800 * 600 * 4, 800, 600, 800));
    const uint64_t bytes = ip_display_pages(&d, &from);
    CHECK(from == 0x80000000 && !(bytes & 0xfff) && from + bytes >= d.at + ip_display_bytes(&d));
    return 0;
}
/* The mode is asked for a second time before the entry. */
static int alike(void)
{
    IpScreen a = {0}, b = {0};
    IpDisplay d;
    CHECK(ip_screen_alike(&a, &b));
    CHECK(ip_display_set(&d, 0x80000000, 1920 * 1080 * 4, 1920, 1080, 1920) && ip_screen_add(&a, &d));
    CHECK(!ip_screen_alike(&a, &b) && !ip_screen_alike(&b, &a));             /* one went away, one came */
    CHECK(ip_screen_add(&b, &d) && ip_screen_alike(&a, &b));
    a.display[0].row = 5;
    a.display[0].col = 7;
    CHECK(ip_screen_alike(&a, &b));                                          /* text was drawn in between */
    static const struct { uint64_t at; uint32_t wide, high, pitch; } other[] = {
        {0x90000000, 1920, 1080, 1920}, {0x80000000, 1024, 1080, 1920}, {0x80000000, 1920, 1000, 1920}, {0x80000000, 1920, 1080, 2048}};
    for (unsigned i = 0; i < 4; ++i) {
        CHECK(ip_display_set(&b.display[0], other[i].at, 2048 * 1080 * 4, other[i].wide, other[i].high, other[i].pitch));
        CHECK(!ip_screen_alike(&a, &b));
    }
    return 0;
}
static int log_lines(void)
{
    IpScreen s = {0};
    IpDisplay *d = &s.display[0];
    char text[64];
    CHECK(ip_display_set(d, (uint64_t)pixels, Pitch * High * 4, Wide, High, Pitch));
    s.count = 1;
    fill();
    line(&s, "HV:IP:STOP=FIXTURE DONE");
    CHECK(!strcmp(row_of(d, 0), "HV:IP:STOP=FIXTURE DONE") && !strcmp(row_of(d, 1), ""));
    line(&s, "A=0000000000000A0E:B=0000000000000000:C=00F0");
    CHECK(!strcmp(row_of(d, 1), "A=A0E:B=0:C=F0"));
    line(&s, "A=0000000000000000");                                          /* a zero that ends the line */
    CHECK(!strcmp(row_of(d, 2), "A=0"));
    /* The bytes of an instruction are no number, whatever stands around them. */
    char out[2];
    static const char from[] = "BBYTES=0F0B:N=00F0:YTES=000B:BYTES=00\r\nC=07", want[] = "BBYTES=0F0B:N=F0:YTES=B:BYTES=00\r\nC=7";
    uint8_t zeros = 0;
    unsigned used = 0;
    for (const char *t = from; *t; ++t)
        for (unsigned n = ip_screen_short(&zeros, *t, out), k = 0; k < n; ++k) text[used++] = out[k];
    text[used] = 0;
    CHECK(!strcmp(text, want));
    for (unsigned i = 3; i < d->rows + 2u; ++i) { snprintf(text, sizeof text, "LINE %u", i); line(&s, text); }
    snprintf(text, sizeof text, "LINE %u", d->rows + 1u);
    CHECK(!strcmp(row_of(d, 1), text));                                      /* from the top again */
    CHECK(!strcmp(row_of(d, 2), "") && !strcmp(row_of(d, 3), "LINE 3"));     /* the gap behind the newest */
    char exact[128];
    memset(exact, 'X', d->cols);
    exact[d->cols] = 0;
    line(&s, exact);
    CHECK(!strcmp(row_of(d, 2), exact) && !strcmp(row_of(d, 3), "") && d->row == 3 && d->col == 0);
    /* A processor in haste leaves the emptying to whoever has the next line. */
    ip_screen_text(&s, "LEFT\r\n");
    CHECK(ip_screen_pad(&s) && d->pad);
    while (ip_screen_pad(&s)) {}
    line(&s, "NEXT");
    CHECK(!strcmp(row_of(d, 3), "LEFT") && !strcmp(row_of(d, 4), "NEXT") && !strcmp(row_of(d, 5), ""));
    CHECK(outside_untouched(d));
    return 0;
}
static int page(void)
{
    IpScreen s = {0};
    IpDisplay *d = &s.display[0];
    CHECK(ip_display_set(d, (uint64_t)pixels, Pitch * High * 4, Wide, High, Pitch));
    s.count = 1;
    fill();
    written = 0;
    memset(ring, 0, sizeof ring);
    put("HV:CFG:FIX=0000000000000081\r\nHV:IP:JOIN:CPU=0000000000000001\r\nIP:DELIVERY:STEP=0000000000000001\r\n"
        "IP:DELIVERY:CPU=0000000000000000:CHAINS=0000000000000A0E\r\nIP:DELIVERY:ALL:CPUS=0000000000000020\r\n"
        "HV:IP:STOP=FIXTURE DONE\r\nHV:IP:AT:EXITS=0000000000000001\r\nHV:IP:REGS:RAX=0000000000000001\r\n"
        "HV:STOCK:STOP:FIXTURE DONE\r\n");
    ip_screen_page(&s, ring, Ring, written, "FIXTURE DONE", "FIXTURE DONE");
    CHECK(!strcmp(row_of(d, 1), "GOOD END: FIXTURE DONE"));
    CHECK(!strcmp(row_of(d, 3), "HV:CFG:FIX=81") && !strcmp(row_of(d, 4), "IP:DELIVERY:ALL:CPUS=20") && !strcmp(row_of(d, 5), ""));
    CHECK(!strcmp(row_of(d, d->rows - 1u), "TAKE A PICTURE. THEN REMOVE THE STICK OR DRIVE. THE PC RESETS IN A MINUTE."));
    CHECK(strlen(row_of(d, d->rows - 1u)) <= 480 / IpCellWide);              /* the narrowest screen that is taken */
    /* A bad end keeps the line that says where, also behind more text than the ring holds. */
    for (unsigned i = 0; i < 1000; ++i) put("HV:IP:MSRGP:MSR=00000000C0000080\r\n");
    put("IP:DELIVERY:FAIL:CPU=0000000000000003:KIND=INT1\r\nHV:IP:STOP=DELIVERY LOST\r\nHV:IP:AT:EXITS=0000000000000009\r\n");
    ip_screen_page(&s, ring, Ring, written, "DELIVERY LOST", "FIXTURE DONE");
    CHECK(!strcmp(row_of(d, 1), "BAD END:  DELIVERY LOST"));
    const int fail = on_page(d, "IP:DELIVERY:FAIL:CPU=3:KIND=INT1");
    CHECK(fail > 3 && on_page(d, "HV:IP:AT:EXITS=9") == fail + 1);
    CHECK(on_page(d, "HV:IP:STOP=DELIVERY LOST") < 0);
    CHECK(!strcmp(row_of(d, 3), "HV:IP:MSRGP:MSR=C0000080"));                /* no half line on top */
    /* A name that only begins like the good one is a bad end, and so is an empty log. */
    ip_screen_page(&s, ring, Ring, written, "FIXTURE DONE LATE", "FIXTURE DONE");
    CHECK(!strncmp(row_of(d, 1), "BAD END:", 8));
    ip_screen_page(&s, ring, Ring, 0, "HOST FAULT", "FIXTURE DONE");
    CHECK(!strcmp(row_of(d, 1), "BAD END:  HOST FAULT") && !strcmp(row_of(d, 3), ""));
    /* Only lines that are left out: the rest of the one that the ring has cut is no line either. */
    for (unsigned i = 0; i < 1000; ++i) put("IP:DELIVERY:STEP=0000000000000001\r\n");
    put("HV:IP:STOP=FIXTURE DONE\r\n");
    ip_screen_page(&s, ring, Ring, written, "FIXTURE DONE", "FIXTURE DONE");
    CHECK(!strcmp(row_of(d, 3), ""));
    CHECK(outside_untouched(d));
    return 0;
}

int main(void)
{
    pixels = malloc(sizeof *pixels * Pitch * (High + 1));
    if (!pixels) return 2;
    if (geometry() || list() || alike() || log_lines() || page()) return 1;
    puts("PASS");
    return 0;
}
