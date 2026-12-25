/** @file The addresses of the hypervisor's network port, from a text file on the medium that the loader came from:
 * whoever sets the cable up writes them there, and needs no compiler. One name and one value on a line, in any
 * order, each name once:
 *
 *   # the cable between the test PC and the analyst's PC
 *   hypervisor 192.168.77.1
 *   port       51000
 *   pc         192.168.77.2
 *   pc-port    50000
 *   pc-mac     02:00:00:00:00:02
 *
 * Numbers of an address with points are decimal. An empty line and one that begins with # say nothing. The
 * hypervisor's own hardware address is the chip's. That of the PC has to be here, as the packet with the key goes
 * out before anything has come from there (ip_link.h).
 *
 * There are no defaults: a wrong address would look like a PC that does not answer.
 * Host test: lab/tests/ip_link_file_test.c. */
#ifndef HV_IP_LINK_FILE_H
#define HV_IP_LINK_FILE_H
#include "ip_udp.h"

enum { IpLinkFileMost = 2048 }; /**< bytes; a longer file is none of ours */

/** What is left of a line. */
typedef struct { const uint8_t *at, *end; } IpLinkText;

static inline void ip_link_blank(IpLinkText *t) { while (t->at < t->end && (*t->at == ' ' || *t->at == '\t')) ++t->at; }
/** @return 0: no digit, or more than `most`. */
static inline int ip_link_number(IpLinkText *t, uint32_t base, uint32_t digits, uint32_t most, uint32_t *value)
{
    uint32_t n = 0, sum = 0;
    for (; t->at < t->end && n < digits; ++n, ++t->at) {
        const uint32_t c = *t->at, small = c | 0x20;
        const uint32_t digit = c >= '0' && c <= '9' ? c - '0' : small >= 'a' && small <= 'f' ? small - 'a' + 10 : base;
        if (digit >= base) break;
        sum = sum * base + digit;
    }
    *value = sum;
    return n && sum <= most;
}
/** The bytes of an address. @param mark between two of them: '.' or ':', then they are hexadecimal. */
static inline int ip_link_bytes(IpLinkText *t, uint8_t *to, uint32_t count, uint8_t mark)
{
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t value;
        if (i && (t->at == t->end || *t->at++ != mark)) return 0;
        if (!ip_link_number(t, mark == ':' ? 16 : 10, mark == ':' ? 2 : 3, 255, &value)) return 0;
        to[i] = (uint8_t)value;
    }
    return 1;
}

/** Read the file.
 * @param text  as it stands on the medium, `bytes` long; lines end in LF or CR LF.
 * @param cable,peer written, but for cable->mac. Not to be used if the answer is not 0.
 * @return 0; otherwise the number of the line that is wrong: an unknown name, one that came before, a value of
 *         another form or that nobody can have. One behind the last line: a name is missing. */
static inline uint32_t ip_link_file(const uint8_t *text, uint32_t bytes, IpUdpCable *cable, IpUdpPeer *peer)
{
    enum { Ours, Pc, PcMac, Port, PcPort, Names };
    static const char names[Names][11] = {"hypervisor", "pc", "pc-mac", "port", "pc-port"};
    const uint8_t *const end = text + bytes;
    uint32_t line = 0, seen = 0;
    for (const uint8_t *at = text; at < end;) {
        IpLinkText t = {at, at};
        uint32_t which = 0, value = 0;
        ++line;
        while (t.end < end && *t.end != '\n') ++t.end;
        at = t.end < end ? t.end + 1 : end;
        if (t.end > t.at && t.end[-1] == '\r') --t.end;
        ip_link_blank(&t);
        if (t.at == t.end || *t.at == '#') continue;
        for (; which < Names; ++which) {
            uint32_t n = 0;
            while (names[which][n] && t.at + n < t.end && t.at[n] == (uint8_t)names[which][n]) ++n;
            if (names[which][n] || t.at + n == t.end || (t.at[n] != ' ' && t.at[n] != '\t')) continue;
            t.at += n;
            break;
        }
        if (which == Names || seen >> which & 1) return line;
        seen |= 1u << which;
        ip_link_blank(&t);
        if (which == Ours || which == Pc) {
            uint8_t *to = which == Ours ? cable->ip : cable->pc;
            /* 0, 127 and from 224 on are no address of one machine on a cable (RFC 1122, 3.2.1.3). */
            if (!ip_link_bytes(&t, to, 4, '.') || !to[0] || to[0] == 127 || to[0] >= 224) return line;
            if ((seen & 3) == 3 && ip_udp_get(cable->ip) == ip_udp_get(cable->pc) && ip_udp_get(cable->ip + 2) == ip_udp_get(cable->pc + 2))
                return line;
        } else if (which == PcMac) {
            /* Bit 0 of the first byte: a group, and no machine. */
            uint32_t any = 0;
            if (!ip_link_bytes(&t, peer->mac, 6, ':') || peer->mac[0] & 1) return line;
            for (uint32_t i = 0; i < 6; ++i) any |= peer->mac[i];
            if (!any) return line;
        } else {
            if (!ip_link_number(&t, 10, 5, 65535, &value) || !value) return line;
            if (which == Port) cable->port = (uint16_t)value;
            else peer->port = (uint16_t)value;
        }
        ip_link_blank(&t);
        if (t.at != t.end) return line;
    }
    return seen == (1u << Names) - 1 ? 0 : line + 1;
}
#endif
