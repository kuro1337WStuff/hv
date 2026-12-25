/** @file What the look program (ip_look.c) takes from the SMBIOS table: the entries of types 8, 9,
 * 10 and 41 that name a network device or a place. Of every other structure only the type and the
 * length are looked at, to get past it: serial numbers, UUIDs and asset tags are in those.
 *
 * "p." is a page of DSP0134 3.10.0. Entry points pp. 23-25, structures pp. 25-27, type 8 pp. 71-74,
 * type 9 pp. 74-81, type 10 pp. 82-83, type 41 pp. 139-140, end of the table p. 152.
 *
 * Pure. Host test: lab/tests/ip_look_smbios_test.c. */
#ifndef HV_IP_LOOK_SMBIOS_H
#define HV_IP_LOOK_SMBIOS_H
#include <stdint.h>
#include "stock_smp_madt.h" /* byte helpers, StockSmpAcpiMap */

enum {
    IpSmbiosMost = 0x40000,  /**< bytes of a table that are looked at; a limit of ours */
    IpSmbiosLabel = 24       /**< characters of a designation that are handed out */
};
#define IpSmbiosNoPlace UINT32_C(0xffffffff)
typedef struct { uint64_t at; uint32_t bytes; uint8_t major, minor; } IpSmbiosTable;

static inline int ip_smbios_anchor(const uint8_t *p, const char *anchor)
{
    for (; *anchor; ++anchor, ++p) if (*p != (uint8_t)*anchor) return 0;
    return 1;
}
/** Find the table by its entry point, of either kind.
 * @param entry   address of the entry point. @param three 1 for the 64-bit kind.
 * @return NULL; "NO ENTRY POINT": it cannot be read, or is not one; "ENTRY POINT SUM". */
static inline const char *ip_smbios_entry(uint64_t entry, int three, StockSmpAcpiMap map, void *ctx, IpSmbiosTable *t)
{
    const uint32_t least = three ? 0x18 : 0x1f;
    const uint8_t *p = map(ctx, entry, least);
    if (!p || !ip_smbios_anchor(p, three ? "_SM3_" : "_SM_")) return "NO ENTRY POINT";
    const uint32_t bytes = p[three ? 6 : 5];
    /* 1Eh is the wrong length that old versions of the 32-bit kind may have (p. 23). */
    if (bytes < least - !three || !(p = map(ctx, entry, bytes < least ? least : bytes))) return "NO ENTRY POINT";
    if (!stock_smp_sum_ok(p, bytes)) return "ENTRY POINT SUM";
    t->at = three ? stock_smp_le64(p + 0x10) : stock_smp_le32(p + 0x18);
    t->bytes = three ? stock_smp_le32(p + 0x0c) : p[0x16] | (uint32_t)p[0x17] << 8;
    t->major = p[three ? 7 : 6];
    t->minor = p[three ? 8 : 7];
    return 0;
}

/** An entry that is worth a line. */
typedef struct {
    uint8_t type;
    uint8_t what;                  /**< type 8: port type; 9: current usage; 10 and 41: device type with bit 7, enabled */
    uint8_t instance;              /**< type 41, else 0 */
    uint32_t place;                /**< bus << 16 | device << 11 | function << 8, or IpSmbiosNoPlace */
    char label[IpSmbiosLabel + 1]; /**< the designation; empty if there is none, "HIDDEN" if it looks like a number */
} IpSmbiosEntry;
typedef void (*IpSmbiosSee)(void *ctx, const IpSmbiosEntry *e);

/** String `number` of a structure, whose strings lie from `at` to `end`. One that holds eight or
 * more hexadecimal digits, with nothing but '-', ':', '.' and blanks between them, may be a MAC
 * address or a serial number and is not handed out. */
static inline void ip_smbios_label(const uint8_t *at, const uint8_t *end, unsigned number, char label[IpSmbiosLabel + 1])
{
    static const char hidden[] = "HIDDEN";
    unsigned n = 0, digits = 0;
    label[0] = 0;
    if (!number) return;
    for (; number > 1 && at < end; ++at) if (!*at) --number;
    for (; at < end && *at; ++at) {
        const uint8_t c = *at;
        if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f')) ++digits;
        else if (c != ':' && c != '-' && c != '.' && c != ' ') digits = 0;
        if (digits == 8) {
            for (n = 0; n < sizeof hidden; ++n) label[n] = hidden[n];
            return;
        }
        if (n < IpSmbiosLabel) label[n++] = c >= 0x20 && c < 0x7f ? (char)c : '.';
    }
    label[n] = 0;
}
/** Segment, bus and device/function as they stand in types 9 and 41; FFh for none (pp. 81, 140). */
static inline uint32_t ip_smbios_place(const uint8_t *p)
{
    if (p[0] || p[1] || (p[2] == 0xff && p[3] == 0xff)) return IpSmbiosNoPlace;
    return (uint32_t)p[2] << 16 | (uint32_t)p[3] << 8;
}

/** Walk the table.
 * @param table `bytes` bytes. @param count structures that were whole.
 * @param see   gets a network port of type 8, each slot of type 9 that says its place, each
 *              Ethernet device of type 10, each device of type 41 that is Ethernet or Wireless LAN
 *              or says its place. The caller picks those that name a controller.
 * @return NULL: the end-of-table structure was met, or the table ends behind a structure;
 *         "STRUCTURE LENGTH": below 4 or behind the end; "STRINGS WITHOUT END". */
static inline const char *ip_smbios_walk(const uint8_t *table, uint32_t bytes, IpSmbiosSee see, void *ctx, uint32_t *count)
{
    *count = 0;
    for (uint32_t at = 0; bytes - at >= 4;) {
        const uint8_t *s = table + at;
        const uint32_t length = s[1];
        if (length < 4 || length > bytes - at) return "STRUCTURE LENGTH";
        uint32_t end = at + length;
        while (bytes - end >= 2 && (table[end] || table[end + 1])) ++end;
        if (bytes - end < 2) return s[0] == 127 ? 0 : "STRINGS WITHOUT END";
        const uint8_t *strings = s + length, *last = table + end + 1;
        IpSmbiosEntry e = {s[0], 0, 0, IpSmbiosNoPlace, {0}};
        ++*count;
        if (s[0] == 127) return 0;
        if (s[0] == 8 && length >= 9 && s[8] == 0x1f) {
            e.what = s[8];
            ip_smbios_label(strings, last, s[6] ? s[6] : s[4], e.label);
            see(ctx, &e);
        }
        if (s[0] == 9 && length >= 0x11 && ip_smbios_place(s + 0x0d) != IpSmbiosNoPlace) {
            e.what = s[7];
            e.place = ip_smbios_place(s + 0x0d);
            ip_smbios_label(strings, last, s[4], e.label);
            see(ctx, &e);
        }
        if (s[0] == 10)
            for (uint32_t i = 4; i + 2 <= length; i += 2) {
                if ((s[i] & 0x7f) != 5) continue;
                e.what = s[i];
                ip_smbios_label(strings, last, s[i + 1], e.label);
                see(ctx, &e);
            }
        if (s[0] == 41 && length >= 0x0b) {
            const uint8_t type = s[5] & 0x7f;
            e.what = s[5];
            e.instance = s[6];
            e.place = ip_smbios_place(s + 7);
            if (type == 5 || type == 11 || e.place != IpSmbiosNoPlace) {
                ip_smbios_label(strings, last, s[4], e.label);
                see(ctx, &e);
            }
        }
        at = end + 2;
    }
    return 0;
}
#endif
