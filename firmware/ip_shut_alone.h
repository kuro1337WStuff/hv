/** @file LINK WINDOWS ALONE: can this machine start an operating system without the hypervisor?
 *
 * With a closed device (ip_shut.h) that must not happen, for such a system would find the device
 * open. So in an image with HV_IP_LINK our loader has to be the only thing that the firmware starts by
 * itself. This file judges what the firmware's variables name and what a partition table holds; the files
 * on the volumes are looked at by ip_shut_start.h, which asks the firmware for all three.
 *
 * What counts:
 *   Boot####        always, also one that BootOrder does not name: a person can choose it in a menu or, while
 *                   it is active, by a key (pp. 156-158), and a program can put its number into BootNext (p. 165)
 *   Driver####, SysPrep####, OsRecovery####
 *                   always: they run before a boot option or in place of one (pp. 154, 159, 167)
 *   PlatformRecovery####
 *                   never: it is the firmware's own and holds the default file (p. 168), which is looked
 *                   at on every volume
 * Such an entry is another way if it names a file on a volume, a File Path node (4, 4; p. 380), and that
 * is not our loader. One that names a disk or a CD only is none, because the files there are looked at, and
 * one that names a program inside the firmware (4, 6; p. 381) is none either.
 * An entry counts also if its file or its device is not there: it may be away for this start only, and the
 * next start without our medium would find it again. The firmware may take an invalid one out of BootOrder
 * (p. 152) and remove one that no list names (p. 153), but need not, and neither page says that one without
 * its device is invalid. One for a network card was there at 23 starts without the card (observed on VMware
 * nested SVM). So a person has to delete it, and the loader shows its number and name.
 * No file on a volume has to be there for these, and so they are another way by themselves:
 *   - a network node: a MAC address, IPv4, IPv6 or URI (3 and 11, 12, 13, 24; pp. 357, 358, 373). The image
 *     comes from the network (pp. 169, 170);
 *   - the old kind (type 5; p. 383), for systems that do not know EFI;
 *   - more than one instance or path (pp. 155, 156): only the first one is judged here.
 * Whether an entry is active is not asked: a setup program can switch it on again. One that cannot be read
 * counts as another way.
 *
 * A volume that is not on our own medium counts, even an empty one. The firmware makes one for each FAT file
 * system that it finds (p. 552), may use it without the type of a system partition (p. 550), and looks for
 * the default file on fixed disks too (p. 154). So who can write a file there can start a system as soon as
 * our medium is away. A firmware that reads other file systems as well has more volumes, perhaps the one
 * with Windows on it, and such a PC is refused.
 *
 * An EFI system partition on a disk that is not our medium counts too, even an empty one: it is where
 * Windows' own tools put its boot files, and the next start would find them there. It is looked for in the
 * partition tables, not among the firmware's handles, for an entry can forbid the firmware to make one
 * (bit 1 of its attributes, p. 204). Both GPT headers count, each by its signature alone: the firmware uses
 * the backup if the primary one is damaged (p. 203), and a check sum that is wrong is no reason to look away.
 * In an MBR the partition that is marked as bootable counts as well (80h, p. 196): UEFI does not use the mark,
 * but a firmware that can still start old systems does.
 *
 * Not seen: an order in which another entry comes first, for our loader does not run then, and neither
 * does this check. Nor a system partition inside an extended MBR partition or on our own medium, nor the
 * one of a CD (p. 549), whose files are looked at like those of every volume.
 *
 * "p." is a physical page of UEFI 2.11. Pure. Host test: lab/tests/ip_shut_alone_test.c. */
#ifndef HV_IP_SHUT_ALONE_H
#define HV_IP_SHUT_ALONE_H
#include "ip_image.h"       /* ip_le32, ip_le64 */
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
    uint32_t medium;  /**< so many of them are the path of the disk it is on; 0: not known */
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

/** Does a path begin with another one?
 * @param count of `with`, without its end. 0: that path is not known, and nothing begins with it. */
static inline int ip_alone_begins(const uint8_t *path, uint32_t bytes, const uint8_t *with, uint32_t count)
{
    if (!count || count > bytes) return 0;
    for (uint32_t i = 0; i < count; ++i) if (path[i] != with[i]) return 0;
    return 1;
}
/** Is this the disk that our own volume is on? Its path is the beginning of ours then.
 * @param bytes of `path`, without its end. */
static inline int ip_alone_medium(const IpAloneOwn *own, const uint8_t *path, uint32_t bytes)
{
    return ip_alone_begins(own->volume, own->bytes, path, bytes);
}

/** Is a volume with this path on our own medium?
 * @param bytes of `path`, without its end. */
static inline int ip_alone_on(const IpAloneOwn *own, const uint8_t *path, uint32_t bytes)
{
    return ip_alone_begins(path, bytes, own->volume, own->medium);
}

/* ---- partition tables ---- */
enum { IpAloneEntries = 4096 /**< entries of a GPT that are looked through; one with more is not */ };
/** Where a GPT has its entries. */
typedef struct { uint64_t lba; uint32_t entries, size; } IpAloneGpt;

/** Look for a system partition, type EFh, or a bootable one, 80h, among the four records of an MBR
 * (pp. 196, 197).
 * @param block the first 512 bytes of the disk.
 * @return its number, counted from 1, or 0. */
static inline uint32_t ip_alone_mbr(const uint8_t *block)
{
    if (block[510] != 0x55 || block[511] != 0xaa) return 0;
    for (uint32_t i = 0; i < 4; ++i) {
        const uint8_t *record = block + 446 + 16 * i;
        if ((record[4] == 0xef || record[0] == 0x80) && ip_le32(record + 12)) return i + 1;
    }
    return 0;
}
/** Read a GPT header (pp. 201, 202).
 * @param block the first 512 bytes of its block.
 * @return 0: there is none. -1: its entries have a form that is not looked through. */
static inline int ip_alone_gpt(const uint8_t *block, IpAloneGpt *g)
{
    if (ip_le64(block) != UINT64_C(0x5452415020494645)) return 0; /* "EFI PART" */
    g->lba = ip_le64(block + 72);
    g->entries = ip_le32(block + 80);
    g->size = ip_le32(block + 84);
    return g->entries > IpAloneEntries || g->size < 128 || g->size > 4096 || g->size & (g->size - 1) ? -1 : 1;
}
/** Is this GPT entry an EFI system partition, C12A7328-F81F-11D2-BA4B-00A0C93EC93B (p. 204)? */
static inline int ip_alone_system(const uint8_t *entry)
{
    static const uint8_t type[16] = {0x28, 0x73, 0x2a, 0xc1, 0x1f, 0xf8, 0xd2, 0x11, 0xba, 0x4b, 0, 0xa0, 0xc9, 0x3e, 0xc9, 0x3b};
    for (uint32_t i = 0; i < 16; ++i) if (entry[i] != type[i]) return 0;
    return 1;
}

/** Does a variable of this kind count? All but the last one, PlatformRecovery####.
 * @param kind its number in ip_boot_kind. */
static inline int ip_alone_counts(uint32_t kind) { return kind < IpBootKinds - 1; }
/** Is this load option another way to start something?
 * @param v the variable, `size` bytes of it. */
static inline int ip_alone_other(const uint8_t *v, uint32_t size, const IpAloneOwn *own)
{
    IpBootOption o;
    IpAlonePath p;
    if (ip_boot_option(v, size, &o)) return 1;
    uint32_t at = 6, end = 0; /* ip_boot_option() has found the end of the name and that of the path (p. 155) */
    while (v[at] || v[at + 1]) at += 2;
    const uint8_t *path = v + at + 2;
    const uint32_t bytes = v[4] | (uint32_t)v[5] << 8;
    while (path[end] != 0x7f) end += ip_alone_node(path, bytes, end);
    if (path[end + 1] != 0xff || end + ip_alone_node(path, bytes, end) != bytes) return 1; /* another one behind it */
    for (uint32_t i = 0; i < o.nodes && i < IpBootNodes; ++i) {
        const uint8_t type = o.node[i][0], sub = o.node[i][1];
        if (type == 5 || (type == 3 && (sub == 11 || sub == 12 || sub == 13 || sub == 24))) return 1;
    }
    if (!ip_shut_names_file(&o)) return 0;
    return !ip_alone_path(path, bytes, &p) || !ip_alone_own(own, path, &p);
}
#endif
