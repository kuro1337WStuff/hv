/** @file Two judgements about the machine around a closed device (ip_shut.h) that rest on something
 * outside it: a recording of the same machine with the device switched off in the firmware's setup,
 * and what the firmware's boot entries would start.
 *
 * The loader judges the entries by ip_shut_alone.h, which asks ip_shut_names_file() (LINK WINDOWS ALONE).
 * It does not compare the bridges yet: for LINK GAP it still has to read the recording from its medium,
 * whose form is in ip_shut_start.h. The look program (ip_look.c) counts the entries that name a file.
 *
 * "TI p." is a page of the XIO2001 data sheet, SCPS212J, one bridge of many: that others have the
 * registers at the same places is from memory. "UEFI p." is a physical page of UEFI 2.11.
 *
 * Pure. Host test: lab/tests/ip_shut_record_test.c. */
#ifndef HV_IP_SHUT_RECORD_H
#define HV_IP_SHUT_RECORD_H
#include "ip_look_boot.h" /* IpBootOption */

/** The registers 18h to 33h of a bridge that the guest sees: bus numbers and windows. */
typedef struct {
    uint32_t at; /**< bus << 16 | device << 11 | function << 8 */
    uint8_t reg[0x34 - 0x18];
} IpShutBridge;

/** Do two bridges have the same bus numbers and windows? Not compared are 1Bh, a latency timer, and
 * 1Eh and 1Fh, a status with error bits that can change from start to start (TI pp. 49-54). */
static inline int ip_shut_same_bridge(const IpShutBridge *a, const IpShutBridge *b)
{
    for (unsigned at = 0x18; at < 0x34; ++at)
        if (at != 0x1b && at != 0x1e && at != 0x1f && a->reg[at - 0x18] != b->reg[at - 0x18]) return 0;
    return 1;
}
/** Is each bridge of `a` in `b` too, and the same?
 * @param at receives the place of the first one that is not. */
static inline int ip_shut_all_in(const IpShutBridge *a, uint32_t of_a, const IpShutBridge *b, uint32_t of_b, uint32_t *at)
{
    for (uint32_t i = 0; i < of_a; ++i) {
        uint32_t k = 0;
        while (k < of_b && b[k].at != a[i].at) ++k;
        if (k == of_b || !ip_shut_same_bridge(&a[i], &b[k])) { *at = a[i].at; return 0; }
    }
    return 1;
}
/** Compare the bridges that stay visible with those of the recording, in both directions: one that
 * is missing now shows that something is hidden, as one that is new does.
 * @param at receives the place of a bridge that is only in one of them or differs.
 * @return NULL, or "LINK GAP". */
static inline const char *ip_shut_gap(const IpShutBridge *recorded, uint32_t of_recorded, const IpShutBridge *now,
                                      uint32_t of_now, uint32_t *at)
{
    return ip_shut_all_in(now, of_now, recorded, of_recorded, at) &&
           ip_shut_all_in(recorded, of_recorded, now, of_now, at) ? 0 : "LINK GAP";
}

/** Does this boot entry name a file on a volume? That is a File Path node, type 4, sub-type 4 (UEFI
 * p. 380). An entry that names only a device does not, for the files there are looked at by
 * themselves, and neither does one inside the firmware, 4 and 6 (UEFI p. 381), such as a shell.
 * @param o as ip_boot_option() filled it without a refusal.
 * @return 1 also if it has more nodes than are kept: then nobody knows. */
static inline int ip_shut_names_file(const IpBootOption *o)
{
    if (o->nodes > IpBootNodes) return 1;
    for (uint32_t i = 0; i < o->nodes; ++i) if (o->node[i][0] == 4 && o->node[i][1] == 4) return 1;
    return 0;
}
#endif
