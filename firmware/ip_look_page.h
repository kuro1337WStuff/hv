/** @file When the look program (ip_look.c) has to stop so that each line can be read from the
 * screen: it counts the rows that its lines take. Only used where no serial card takes the log.
 *
 * "p." is a physical page of UEFI 2.11. Pure. Host test: lab/tests/ip_look_page_test.c. */
#ifndef HV_IP_LOOK_PAGE_H
#define HV_IP_LOOK_PAGE_H
#include <stdint.h>

typedef struct {
    uint32_t columns, rows; /**< of the console's mode */
    uint32_t used;          /**< rows that hold lines since the last stop */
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
    return p->used && p->used + ip_look_page_rows(p, length) > p->rows - 1;
}
/** A line went out. */
static inline void ip_look_page_line(IpLookPage *p, uint32_t length) { p->used += ip_look_page_rows(p, length); }
/** The program stopped inside a group. */
static inline void ip_look_page_stop(IpLookPage *p)
{
    p->used = 0;
    ++p->part;
    ++p->stops;
}
/** The program stopped at the end of a group, or the first group starts. */
static inline void ip_look_page_group(IpLookPage *p, int stopped)
{
    p->used = 0;
    p->part = 1;
    p->stops += stopped != 0;
}
#endif
