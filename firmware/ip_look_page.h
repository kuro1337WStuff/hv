/** @file What the look program (ip_look.c) needs to be read from a screen: which text mode shows the
 * most, how many rows its lines take, and so when it has to stop. Where the serial card takes the
 * log, it does not stop.
 *
 * "p." is a physical page of UEFI 2.11. Pure. Host test: lab/tests/ip_look_page_test.c. */
#ifndef HV_IP_LOOK_PAGE_H
#define HV_IP_LOOK_PAGE_H
#include <stdint.h>

/** The text mode with the most characters.
 * @param size    characters of each mode; 0: it cannot be had.
 * @param present the mode in use, -1 for none (p. 497).
 * @return its number; `present` if none has more than that one. */
static inline int32_t ip_look_page_largest(const uint32_t *size, int32_t count, int32_t present)
{
    int32_t best = present;
    for (int32_t i = 0; i < count; ++i)
        if (size[i] > (best >= 0 && best < count ? size[best] : 0)) best = i;
    return best;
}

typedef struct {
    uint32_t columns, rows; /**< of the console's mode */
    uint32_t used;          /**< rows that hold lines since the last stop */
    uint32_t paged;         /**< 1: this group stops wherever the screen is full; 0: only at its end */
    uint32_t part;          /**< of the group, from 1 on */
    uint32_t stops;         /**< all of them, over all groups */
} IpLookPage;

/** Take the size that the console names for its mode. Every console has at least 80 x 25
 * (pp. 497, 502), so less than that is no answer, and 80 x 25 is taken. */
static inline void ip_look_page_size(IpLookPage *p, uint64_t columns, uint64_t rows)
{
    const int good = columns >= 80 && rows >= 25 && columns <= 0xffff && rows <= 0xffff;
    p->columns = good ? (uint32_t)columns : 80;
    p->rows = good ? (uint32_t)rows : 25;
}
/** Rows of a line of `length` characters with its CR and LF. A line that fills the last column
 * has wrapped already, and its LF takes one row more (p. 500). */
static inline uint32_t ip_look_page_rows(const IpLookPage *p, uint32_t length) { return length / p->columns + 1; }

/** Must the program stop before this line? One row is kept for the question at the stop, which
 * has no LF. A line that is longer than a whole screen goes out behind a stop and is not split.
 * @param length of the line without its end. */
static inline int ip_look_page_full(const IpLookPage *p, uint32_t length)
{
    return p->paged && p->used && p->used + ip_look_page_rows(p, length) > p->rows - 1;
}
/** A line went out. */
static inline void ip_look_page_line(IpLookPage *p, uint32_t length) { p->used += ip_look_page_rows(p, length); }
/** The program stopped, inside a group or behind it. */
static inline void ip_look_page_stop(IpLookPage *p)
{
    p->used = 0;
    ++p->part;
    ++p->stops;
}
/** A group starts. */
static inline void ip_look_page_group(IpLookPage *p, uint32_t paged)
{
    p->paged = paged;
    p->part = 1;
}

/** A line as the screen gets it: a number of 16 digits behind '=' without its leading zeros.
 * @param out room for `length` + 3 characters; it ends with CR, LF and a zero.
 * @return its length without these. */
static inline uint32_t ip_look_page_short(const char *line, uint32_t length, char *out)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < length; ++i) {
        out[n++] = line[i];
        if (line[i] != '=') continue;
        uint32_t digits = 0;
        for (uint32_t at = i + 1; at < length; ++at, ++digits)
            if (!((line[at] >= '0' && line[at] <= '9') || (line[at] >= 'A' && line[at] <= 'F'))) break;
        for (uint32_t left = digits == 16 ? 15 : 0; left && line[i + 1] == '0'; --left) ++i;
    }
    out[n] = '\r';
    out[n + 1] = '\n';
    out[n + 2] = 0;
    return n;
}
#endif
