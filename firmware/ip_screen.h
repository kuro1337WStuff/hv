/** @file The hypervisor's text on the screen, for a machine without a serial line (HV_IP_SCREEN).
 *
 * Every line of the log is drawn as it goes out, from the top row to the last one and then from the
 * top again, with an empty row behind the newest: a machine that hangs still shows what came last. At
 * a stop one page takes its place: the name of the end, and as many of the last lines as fit.
 *
 * The loader asks the firmware's graphics output for the frame buffers before the entry, maps them
 * for the hypervisor and writes them down here. From then on no driver is asked: what is drawn is
 * memory. Nobody may change the mode afterwards. Each frame buffer gets the same text, because the
 * firmware does not say which of them somebody looks at.
 *
 * Values lose their leading zeros here, or no picture could hold the text: "=0000000000000A0E" is
 * "=A0E". The log keeps them. So does ":BYTES=", which can be the bytes of an instruction.
 *
 * Numbers only, as ip_log.h: the record is copied with the image. Black and white, which are the
 * same in both orders of the colours. Pure. Host test: lab/tests/ip_screen_test.c. */
#ifndef HV_IP_SCREEN_H
#define HV_IP_SCREEN_H
#include <stdint.h>

enum {
    IpScreens = 4,
    IpCellWide = 6, IpCellHigh = 9, /**< of a character, before the scale: 5 by 7 and the gaps */
    IpScreenPiece = 8, /**< cells that ip_screen_pad() empties in one go, as IpLinePiece of ip_host.h */
    IpScreenLines = 64 /**< lines of the log that a page chooses from */
};

/** One frame buffer. */
typedef struct {
    uint64_t at;         /**< of the first pixel */
    uint32_t pitch;      /**< pixels from one row of them to the next */
    uint16_t cols, rows; /**< of characters */
    uint16_t col, row;   /**< where the next one goes */
    uint16_t pad;        /**< cells that are still to be emptied behind the last line */
    uint8_t scale;
    uint8_t zeros;       /**< ip_screen_short() */
} IpDisplay;
typedef struct {
    uint32_t count;
    IpDisplay display[IpScreens];
} IpScreen;

/** Describe a frame buffer of 32 bits per pixel. 80 characters or more in a row, at twice the size
 * where they fit and at four times from 2560 pixels on: 1920 by 1080 has 160 by 60, 1024 by 768 has
 * 85 by 42. A larger scale would cost its square in writes, and each of them goes to the device.
 * @return 1; 0: too small for a page, or its numbers cannot be right. */
static inline int ip_display_set(IpDisplay *d, uint64_t at, uint64_t bytes, uint32_t wide, uint32_t high, uint32_t pitch)
{
    if (!at || at & 3 || wide < 480 || high < 252 || wide > 16384 || high > 16384 || pitch < wide || pitch > 32768 ||
        (uint64_t)pitch * high > bytes / 4) return 0;
    const uint32_t by_width = wide / 480, by_height = high / 252, scale = by_width < by_height ? by_width : by_height;
    const uint32_t most = wide >= 2560 ? 4 : 2;
    d->at = at;
    d->pitch = pitch;
    d->scale = (uint8_t)(scale > most ? most : scale);
    d->cols = (uint16_t)(wide / (IpCellWide * d->scale));
    d->rows = (uint16_t)(high / (IpCellHigh * d->scale));
    d->col = d->row = d->pad = 0;
    d->zeros = 0;
    return 1;
}
/** How much of it is ever written, from `at` on. */
static inline uint64_t ip_display_bytes(const IpDisplay *d)
{
    return (uint64_t)d->rows * IpCellHigh * d->scale * d->pitch * 4;
}

/** The whole pages that ip_display_bytes() touches. @return their size; `from` gets the first one. */
static inline uint64_t ip_display_pages(const IpDisplay *d, uint64_t *from)
{
    *from = d->at & ~UINT64_C(0xfff);
    return ((d->at + ip_display_bytes(d) + 0xfff) & ~UINT64_C(0xfff)) - *from;
}
/** Take a frame buffer into the list. Two handles of the firmware can name the same one, and a page
 * can be mapped only once. All together at most 64 MiB, two screens of 3840 by 2160: the
 * hypervisor's tables have to hold them (IpHostPool).
 * @return 1; 0: left out. */
static inline int ip_screen_add(IpScreen *s, const IpDisplay *d)
{
    uint64_t from, all = ip_display_pages(d, &from);
    const uint64_t end = from + all;
    if (s->count == IpScreens) return 0;
    for (uint32_t i = 0; i < s->count; ++i) {
        uint64_t other;
        const uint64_t bytes = ip_display_pages(&s->display[i], &other);
        if (from < other + bytes && other < end) return 0;
        all += bytes;
    }
    if (all > UINT64_C(64) << 20) return 0;
    s->display[s->count++] = *d;
    return 1;
}

/** Five columns, bit 0 on top: the alphabet of l1_handoff.c, and the signs of the log.
 * @return NULL for a blank. */
static inline const uint8_t *ip_glyph(char c)
{
    static const uint8_t letters[26][5] = {
        {126,17,17,17,126},{127,73,73,73,54},{62,65,65,65,34},{127,65,65,34,28},
        {127,73,73,73,65},{127,9,9,9,1},{62,65,73,73,122},{127,8,8,8,127},
        {0,65,127,65,0},{32,64,65,63,1},{127,8,20,34,65},{127,64,64,64,64},
        {127,2,12,2,127},{127,4,8,16,127},{62,65,65,65,62},{127,9,9,9,6},
        {62,65,81,33,94},{127,9,25,41,70},{70,73,73,73,49},{1,1,127,1,1},
        {63,64,64,64,63},{31,32,64,32,31},{63,64,56,64,63},{99,20,8,20,99},
        {7,8,112,8,7},{97,81,73,69,67}};
    static const uint8_t digits[10][5] = {
        {62,81,73,69,62},{0,66,127,64,0},{66,97,81,73,70},{33,65,69,75,49},
        {24,20,18,127,16},{39,69,69,69,57},{60,74,73,73,48},{1,113,9,5,3},
        {54,73,73,73,54},{6,73,73,41,30}};
    static const uint8_t signs[6][5] = {
        {0,0,36,0,0},{20,20,20,20,20},{0,96,96,0,0},{32,16,8,4,2},{8,8,8,8,8},{0,80,48,0,0}};
    if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
    if (c >= 'A' && c <= 'Z') return letters[c - 'A'];
    if (c >= '0' && c <= '9') return digits[c - '0'];
    switch (c) {
    case ':': return signs[0];
    case '=': return signs[1];
    case '.': return signs[2];
    case '/': return signs[3];
    case '-': return signs[4];
    case ',': return signs[5];
    default: return 0;
    }
}

/** Are these the same frame buffers with the same geometry? Where the next character goes does not count. */
static inline int ip_screen_alike(const IpScreen *a, const IpScreen *b)
{
    if (a->count != b->count) return 0;
    for (uint32_t i = 0; i < a->count; ++i) {
        const IpDisplay *x = &a->display[i], *y = &b->display[i];
        if (x->at != y->at || x->pitch != y->pitch || x->cols != y->cols || x->rows != y->rows || x->scale != y->scale) return 0;
    }
    return 1;
}

/** One character with its gaps, black where it is not white: what stood there is gone. */
static inline void ip_screen_cell(const IpDisplay *d, uint32_t row, uint32_t col, char c)
{
    const uint8_t *glyph = ip_glyph(c);
    const uint32_t wide = IpCellWide * d->scale, high = IpCellHigh * d->scale;
    volatile uint32_t *line = (volatile uint32_t *)d->at + (uint64_t)row * high * d->pitch + col * wide;
    for (uint32_t y = 0; y < high; ++y, line += d->pitch)
        for (uint32_t x = 0; x < wide; ++x) {
            const uint32_t across = x / d->scale, down = y / d->scale;
            line[x] = glyph && across < 5 && down < 7 && (glyph[across] >> down & 1) ? 0x00ffffff : 0;
        }
}

/** Leave the zeros in front of a value out: those behind '=', but for the last digit, and not behind "BYTES=".
 * @param zeros 0 at the start of a text: 1 behind '=', 2 behind zeros that were left out, 2 + n behind the
 *              first n letters of "BYTES".
 * @param out   what goes on the screen for `c`.
 * @return how many characters that are. */
static inline unsigned ip_screen_short(uint8_t *zeros, char c, char out[2])
{
    static const char keep[] = "BYTES";
    const unsigned letters = *zeros > 2 ? *zeros - 2u : 0;
    unsigned n = 0;
    if ((*zeros == 1 || *zeros == 2) && c == '0') { *zeros = 2; return 0; }
    if (*zeros == 2 && !((c >= '1' && c <= '9') || (c >= 'A' && c <= 'F'))) out[n++] = '0';
    if (c == '=') *zeros = letters != sizeof keep - 1;
    else if (letters < sizeof keep - 1 && c == keep[letters]) *zeros = (uint8_t)(letters + 3);
    else *zeros = c == keep[0] ? 3 : 0;
    out[n++] = c;
    return n;
}

static inline void ip_display_char(IpDisplay *d, char c)
{
    if (c == '\r') return;
    if (c == '\n') {
        d->pad = (uint16_t)(d->cols - d->col + d->cols);
        return;
    }
    if (d->col >= d->cols) {
        d->col = 0;
        d->row = (uint16_t)((d->row + 1) % d->rows);
    }
    ip_screen_cell(d, d->row, d->col++, c);
}
/** A piece of a line. Behind the one that ends it ip_screen_pad() has to follow until it is done, at the latest
 * in front of the next line, or that begins in the middle of a row. */
static inline void ip_screen_text(IpScreen *s, const char *text)
{
    char out[2];
    for (uint32_t i = 0; i < s->count; ++i)
        for (const char *t = text; *t; ++t)
            for (unsigned n = ip_screen_short(&s->display[i].zeros, *t, out), k = 0; k < n; ++k)
                ip_display_char(&s->display[i], out[k]);
}
/** Behind the end of a line: empty the rest of its row and the whole next one, a piece at a time, so
 * that the caller can have a window between two. The next line begins in the empty row.
 * @return 1 while something is left. */
static inline int ip_screen_pad(IpScreen *s)
{
    int left = 0;
    for (uint32_t i = 0; i < s->count; ++i) {
        IpDisplay *d = &s->display[i];
        for (unsigned n = 0; n < IpScreenPiece && d->pad; ++n) {
            const uint32_t at = 2u * d->cols - d->pad--; /* from the start of the row */
            ip_screen_cell(d, (d->row + at / d->cols) % d->rows, at % d->cols, ' ');
            if (d->pad) continue;
            d->col = 0;
            d->row = (uint16_t)((d->row + 1) % d->rows);
        }
        left |= d->pad != 0;
    }
    return left;
}

/* ---- the page of a stop ---- */
static inline int ip_screen_same(const char *a, const char *b)
{
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}
/** Is the line at `from` one for the page? Not those that a picture has no room for: one for each
 * processor, the steps, the registers, and the name that is on top anyway. */
static inline int ip_screen_wants(const char *ring, uint32_t size, uint32_t from, int good)
{
    static const char leave[8][20] = {"IP:DELIVERY:CPU=", "IP:DELIVERY:STEP=", "HV:IP:JOIN:", "HV:IP:REGS:",
                                      "HV:IP:STOP=", "HV:STOCK:STOP:", "\r", "HV:IP:AT:"};
    for (unsigned i = 0; i < 8u - !good; ++i) {
        unsigned n = 0;
        while (leave[i][n] && ring[(from + n) & (size - 1)] == leave[i][n]) ++n;
        if (!leave[i][n]) return 0;
    }
    return 1;
}
/** One line of the ring, short, from `row` on. @param draw 0: only count. @return rows. */
static inline uint32_t ip_screen_line(const IpDisplay *d, const char *ring, uint32_t size, uint32_t from, uint32_t end,
                                      uint32_t row, int draw)
{
    uint32_t cells = 0;
    uint8_t zeros = 0;
    char out[2];
    for (; from != end; ++from) {
        const char c = ring[from & (size - 1)];
        const unsigned n = ip_screen_short(&zeros, c, out);
        for (unsigned k = 0; k < n; ++k) {
            if (out[k] == '\r' || out[k] == '\n') continue;
            if (draw) ip_screen_cell(d, row + cells / d->cols, cells % d->cols, out[k]);
            ++cells;
        }
        if (c == '\n') break;
    }
    return cells ? (cells + d->cols - 1) / d->cols : 1;
}
static inline void ip_screen_words(const IpDisplay *d, uint32_t row, uint32_t col, const char *text)
{
    for (; *text && col < d->cols; ++text) ip_screen_cell(d, row, col++, *text);
}
/** Empty every screen and draw the page: what ran, the name, the last lines of the log in their
 * order, and what to do now.
 * @param ring    `size` characters, a power of two, of which the last `written` ones count (ip_log.h).
 * @param name    of the stop.
 * @param success the one name that is the good end. */
static inline void ip_screen_page(const IpScreen *s, const char *ring, uint32_t size, uint32_t written, const char *name,
                                  const char *success)
{
    enum { Above = 3, Below = 2 };
    const int good = ip_screen_same(name, success);
    uint32_t line[IpScreenLines], lines = 0, from = written > size ? written - size : 0;
    if (from) while (from != written && ring[from++ & (size - 1)] != '\n') {} /* the first one is cut */
    while (from != written) {
        if (ip_screen_wants(ring, size, from, good)) line[lines++ % IpScreenLines] = from;
        while (from != written && ring[from++ & (size - 1)] != '\n') {}
    }
    for (uint32_t i = 0; i < s->count; ++i) {
        const IpDisplay *d = &s->display[i];
        const uint32_t room = d->rows - Above - Below, oldest = lines > IpScreenLines ? lines - IpScreenLines : 0;
        uint32_t first = lines, used = 0, row = Above;
        while (first > oldest) {
            const uint32_t more = ip_screen_line(d, ring, size, line[(first - 1) % IpScreenLines], written, 0, 0);
            if (more > room - used) break;
            used += more;
            --first;
        }
        for (uint32_t cell = 0; cell < (uint32_t)d->rows * d->cols; ++cell) ip_screen_cell(d, cell / d->cols, cell % d->cols, ' ');
        ip_screen_words(d, 0, 0, "HV: DOES AN INTERRUPTED EVENT ARRIVE ONCE");
        ip_screen_words(d, 1, 0, good ? "GOOD END:" : "BAD END:");
        ip_screen_words(d, 1, 10, name);
        for (; first < lines; ++first)
            row += ip_screen_line(d, ring, size, line[first % IpScreenLines], written, row, 1);
        ip_screen_words(d, d->rows - 1u, 0, "TAKE A PICTURE. THEN REMOVE THE STICK OR DRIVE. THE PC RESETS IN A MINUTE.");
    }
}
#endif
