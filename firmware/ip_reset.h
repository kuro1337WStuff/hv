/** @file The reset of the machine by the in-place hypervisor.
 *
 * The register that the FADT names may be the command port of the firmware's SMM: on an
 * ASRock X870E Taichi (BIOS 3.50) it is B2h, the same port as SMI_CMD. The write then raises
 * an SMI, and the handler makes the reset. With GIF = 0 an external SMI is held pending and an
 * internal one, by I/O trapping, is lost (AMD APM vol. 2, 24593 Rev. 3.46, physical pp. 1015
 * and 1023), so the reset would never come. To open GIF behind the write is no way out: with an
 * SMI of an I/O instruction pending "the effect of executing STGI in the hypervisor is
 * undefined" (p. 1023). So GIF is 1 before the register is written and for the whole wait
 * behind it. The other processors have to be able to take the SMI too: in the guest they are,
 * and ip_halt() lets them.
 *
 * If the machine is still there, port CF9h gets 06h, unless it was the FADT's own port. The
 * source is the manual of another model: PPR 57883 Rev. 0.51 vol. 6, Family 1Ah Model 11h B0,
 * physical p. 43, where that is a warm reset and 02h, which some write before it, a reserved
 * value; the chipset may have the port switched off (p. 310). For AM5: not checked.
 *
 * Pure but for the macros. Host test: lab/tests/ip_reset_test.c. */
#ifndef HV_IP_RESET_H
#define HV_IP_RESET_H
#include "ip_clock.h"

#ifndef IP_RESET_OUT
#define IP_RESET_OUT(port, value) __outbyte(port, value)
/** EFER.SVME has to be 1 (p. 984). */
#define IP_RESET_GIF(open) ((open) ? __svm_stgi() : __svm_clgi())
#endif

/** For the reset to come after a write. Not measured: a handler in SMM may first wait for
 * processors that do not answer it. */
#define IP_RESET_WAIT (5 * IP_CLOCK_UNITS_PER_SECOND)
enum { IpResetPort = 0xcf9, IpResetValue = 0x06 };

/** Wait with GIF = 1, so that SMIs are taken, and set it to 0 again. IF is 0, and the gates
 * of vector 2, 18 and 30 have to be ones that a processor in this place can take.
 * @param port written first, inside the window; 0 for none. */
static inline void ip_reset_wait(const IpClock *clock, uint64_t units, uint16_t port, uint8_t value)
{
    const uint64_t end = ip_clock_deadline(clock, units);
    IP_RESET_GIF(1);
    if (port) IP_RESET_OUT(port, value);
    while (!ip_clock_due(end)) _mm_pause();
    IP_RESET_GIF(0);
}

/** Says which way comes next. It puts its line out completely, for nothing may follow it. It may
 * change GIF. */
typedef void (*IpResetSay)(const char *way, uint16_t port, uint8_t value);

/** Reset the machine by its ports, one after the other.
 * @param port  of ip_acpi_reset_port(), 0 for none.
 * @param say   called before each write; NULL where the output itself is what fails.
 * @return only if the machine is still there. GIF is 0 then. */
static inline void ip_reset_ports(const IpClock *clock, uint16_t port, uint8_t value, IpResetSay say)
{
    if (port) {
        if (say) say("FADT", port, value);
        ip_reset_wait(clock, IP_RESET_WAIT, port, value);
    }
    if (port == IpResetPort) return;
    if (say) say("CF9", IpResetPort, IpResetValue);
    ip_reset_wait(clock, IP_RESET_WAIT, IpResetPort, IpResetValue);
}
#endif
