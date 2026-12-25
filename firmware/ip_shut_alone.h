/** @file LINK WINDOWS ALONE: can this machine start an operating system without the hypervisor?
 *
 * With a closed device (ip_shut.h) that must not happen, for such a system would find the device
 * open. So in an image with HV_IP_LINK our loader has to be the only thing that the firmware starts by
 * itself. This file judges what the firmware's variables name; the files on the volumes are looked at by
 * ip_loader.c, which asks the firmware for both.
 *
 * What counts:
 *   Boot####        if BootOrder (p. 153) or BootNext (p. 154) names it
 *   Driver####, SysPrep####, OsRecovery####
 *                   always: they run before a boot option or in place of one (pp. 154, 159, 167)
 *   PlatformRecovery####
 *                   never: it is the firmware's own and holds the default file (p. 168), which is looked
 *                   at on every volume
 * Such an entry is another way if it names a file on a volume, a File Path node (4, 4; p. 380), and that
 * is not our loader. One that names a device only is none, because the files there are looked at, and one
 * that names a program inside the firmware (4, 6; p. 381) is none either. Whether an entry is active is not
 * asked: a setup program can switch it on again. One that cannot be read counts as another way.
 *
 * Not seen: a Boot#### outside BootOrder, which a person can choose in the firmware's menu or by a key
 * (p. 157), and an order in which another entry comes first: our loader does not run then, and neither
 * does this check.
 *
 * "p." is a physical page of UEFI 2.11. Pure. Host test: lab/tests/ip_shut_alone_test.c. */
#ifndef HV_IP_SHUT_ALONE_H
#define HV_IP_SHUT_ALONE_H
#include "ip_shut_record.h" /* ip_shut_names_file */

enum { IpAloneName = 260 /**< characters of a file name with its directories; a longer one is not ours */ };

/** A device path taken apart. */
typedef struct {
    uint32_t device; /**< bytes in front of the file; without a file those in front of the end */
    uint32_t length; /**< of the name, 0: the path names no file */
    uint16_t name[IpAloneName]; /**< the File Path nodes joined, in upper case, one separator at each place */
} IpAlonePath;

/** Length of the node at `at`, 0 if it does not fit into the path. @param at at most `bytes`. */
static inline uint32_t ip_alone_node(const uint8_t *path, uint32_t bytes, uint32_t at)
{
    if (bytes - at < 4) return 0;
    const uint32_t node = path[at + 2] | (uint32_t)path[at + 3] << 8;
    return node < 4 || node > bytes - at ? 0 : node;
}
/** Take the first instance of a path apart. A file name can be spread over several nodes, and a
 * separator may stand at the end of one, at the start of the next, at both or at neither (p. 381). Case
 * is made equal for A to Z only: another letter in another case makes a name that is not ours.
 * @param p written in any case.
 * @return 0: a node does not fit, there is no end, the name is too long, or something stands behind it. */
static inline int ip_alone_path(const uint8_t *path, uint32_t bytes, IpAlonePath *p)
{
    uint32_t node;
    p->device = p->length = 0;
    for (uint32_t at = 0; (node = ip_alone_node(path, bytes, at)) != 0; at += node) {
        const int end = path[at] == 0x7f;
        if (!p->length) p->device = at;
        if (end) return 1;
        if (path[at] != 4 || path[at + 1] != 4) {
            if (p->length) return 0;
            continue;
        }
        uint16_t next = '\\';
        for (uint32_t i = at + 4;; i += 2) {
            if (next != '\\' || !p->length || p->name[p->length - 1] != '\\') {
                if (p->length == IpAloneName) return 0;
                p->name[p->length++] = next >= 'a' && next <= 'z' ? (uint16_t)(next - 'a' + 'A') : next;
            }
            if (i + 2 > at + node) break;
            next = (uint16_t)(path[i] | path[i + 1] << 8);
            if (!next) break;
        }
    }
    return 0;
}

/** Where our own loader is: the path of its volume, and its file there. */
typedef struct {
    const uint8_t *volume;
    uint32_t bytes;   /**< of `volume`, without its end */
    IpAlonePath file; /**< `length` 0: not known, and then nothing is ours */
} IpAloneOwn;

/** Does this path lead to our own file? In front of the name it has the whole path of our volume, or
 * from its Hard Drive node on, the short form that holds the partition's signature (pp. 154, 379). The other
 * short forms fit more than one volume and are not ours. */
static inline int ip_alone_own(const IpAloneOwn *own, const uint8_t *path, const IpAlonePath *p)
{
    if (!own->file.length || p->length != own->file.length || !p->device || p->device > own->bytes) return 0;
    for (uint32_t i = 0; i < p->length; ++i) if (p->name[i] != own->file.name[i]) return 0;
    const uint32_t from = own->bytes - p->device;
    if (from && (path[0] != 4 || path[1] != 1)) return 0;
    for (uint32_t at = 0, node; at != from; at += node) /* it begins where a node of ours begins */
        if (at > from || (node = ip_alone_node(own->volume, own->bytes, at)) == 0) return 0;
    for (uint32_t i = 0; i < p->device; ++i) if (path[i] != own->volume[from + i]) return 0;
    return 1;
}

/** Does a variable of this kind count?
 * @param kind   its number in ip_boot_kind.
 * @param listed 1: BootOrder or BootNext names it, or one of them cannot be read. */
static inline int ip_alone_counts(uint32_t kind, int listed)
{
    return kind == 0 ? listed : kind < IpBootKinds - 1;
}
/** Is this load option another way to start something?
 * @param v the variable, `size` bytes of it. */
static inline int ip_alone_other(const uint8_t *v, uint32_t size, const IpAloneOwn *own)
{
    IpBootOption o;
    IpAlonePath p;
    if (ip_boot_option(v, size, &o)) return 1;
    if (!ip_shut_names_file(&o)) return 0;
    uint32_t at = 6; /* ip_boot_option() has found the end of the name and room for the path (p. 155) */
    while (v[at] || v[at + 1]) at += 2;
    at += 2;
    return !ip_alone_path(v + at, v[4] | (uint32_t)v[5] << 8, &p) || !ip_alone_own(own, v + at, &p);
}
#endif
