/** @file Which volume the operating system's boot manager is started from.
 *
 * The rule: the volume the hypervisor itself was loaded from, if it has the
 * file; else the only volume that has it; else a refusal with a name. Two disks
 * with a boot manager are never a guess: the wrong one would be an operating
 * system that nobody meant to run under the hypervisor.
 *
 * Pure: the caller asks the firmware for the volumes and tries to open the file on
 * each. Host test: lab/tests/ip_volume_test.c. */
#ifndef HV_IP_VOLUME_H
#define HV_IP_VOLUME_H
#include <stdint.h>

/** One volume with a file system. */
typedef struct {
    uint8_t own; /**< its handle is the DeviceHandle of our own loaded image */
    uint8_t has; /**< the file could be opened on it. A volume that cannot be read
                      counts as one without the file; the caller's line says how many
                      there were */
} IpVolume;

/** Choose by the rule above.
 * @param volume `count` volumes in any order; the order never decides.
 * @param pick   index of the chosen one, written on success only.
 * @return NULL; "NO BOOT MANAGER"; "BOOT MANAGER ON TWO VOLUMES": two or more, and
 *         none of them is our own. */
static inline const char *ip_volume_pick(const IpVolume *volume, unsigned count, unsigned *pick)
{
    unsigned found = 0, last = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (!volume[i].has) continue;
        if (volume[i].own) { *pick = i; return 0; }
        last = i;
        ++found;
    }
    if (!found) return "NO BOOT MANAGER";
    if (found > 1) return "BOOT MANAGER ON TWO VOLUMES";
    *pick = last;
    return 0;
}

/** The same question before the firmware has started all its drivers: more volumes may come,
 * and none goes. Our own is among them, for we were loaded from it. So what is certain already
 * is only the refusal of two; a file that is not there yet may still come.
 * @return NULL, or "BOOT MANAGER ON TWO VOLUMES" as ip_volume_pick(). */
static inline const char *ip_volume_before(const IpVolume *volume, unsigned count)
{
    unsigned found = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (!volume[i].has) continue;
        if (volume[i].own) return 0;
        ++found;
    }
    return found > 1 ? "BOOT MANAGER ON TWO VOLUMES" : 0;
}

#if !defined HV_IP_SCREEN || HV_IP_SCREEN /* not in the other images: their bytes stay as they were; the host test has it */
/** The rule of an image whose guest is a test program under the boot manager's name: it is started
 * from our own volume or not at all. The only other file of that name is an operating system that
 * nobody meant to start. Our volume is there from the start, so the answer is the same before and
 * behind the start of the drivers.
 * @param pick as for ip_volume_pick().
 * @return NULL, or "NO TEST GUEST ON OUR VOLUME". */
static inline const char *ip_volume_guest(const IpVolume *volume, unsigned count, unsigned *pick)
{
    for (unsigned i = 0; i < count; ++i)
        if (volume[i].own && volume[i].has) { *pick = i; return 0; }
    return "NO TEST GUEST ON OUR VOLUME";
}
#endif
#endif
