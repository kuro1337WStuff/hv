/** @file Random bytes for the key of the link (ip_link.h), out of RDSEED.
 *
 * Page numbers are physical pages of the AMD64 Architecture Programmer's Manual, volumes 1 to 5 in one
 * file; here vol. 3, 24594 Rev. 3.39.
 *
 * The instruction is there if CPUID Fn0000_0007_EBX_x0 bit 18 is 1 (section E.3.6, p. 1960, 1961), and #UD if not
 * (p. 1637). Whether there is a function 7 at all says Fn0000_0000_EAX (section E.3.1, p. 1954). With CF = 1
 * the value is valid. With CF = 0 there is none, and the instruction has to be executed again, with a limit
 * (p. 1637). The manual has no number for that limit.
 *
 * Only the 64-bit form is used: on Zen 5 the 16-bit and the 32-bit form can return 0 with CF = 1, and the
 * 64-bit form is not affected (AMD-SB-7055, CVE-2025-62626).
 *
 * Pure but for the macros. Host test: lab/tests/ip_random_test.c. */
#ifndef HV_IP_RANDOM_H
#define HV_IP_RANDOM_H
#include <stdint.h>
#include <intrin.h>
#include <immintrin.h>

#ifndef IP_RANDOM_CPUID
#define IP_RANDOM_CPUID(regs, leaf) __cpuidex((regs), (leaf), 0)
/** @return CF. */
#define IP_RANDOM_STEP(value) _rdseed64_step(value)
#endif

/** Tries for each eight bytes, a PAUSE between them. Chosen, not measured. */
enum { IpRandomTries = 10000 };

/** Does this processor have RDSEED? */
static inline int ip_random_there(void)
{
    int r[4];
    IP_RANDOM_CPUID(r, 0);
    if ((uint32_t)r[0] < 7) return 0;
    IP_RANDOM_CPUID(r, 7);
    return r[1] >> 18 & 1;
}

/** Fill `to` with random bytes.
 * @param to    in the hidden block, for a key: never a static of the loader, and not on its stack.
 * @param words of eight bytes each.
 * @return NULL; "LINK NO RANDOM": there is no RDSEED, or it had no value in IpRandomTries tries. `to` is
 *         not to be used then. */
static inline const char *ip_random_fill(uint8_t *to, uint32_t words)
{
    if (!ip_random_there()) return "LINK NO RANDOM";
    for (uint32_t i = 0; i < words; ++i) {
        unsigned __int64 value = 0;
        uint32_t left = IpRandomTries;
        while (!IP_RANDOM_STEP(&value)) {
            if (!--left) return "LINK NO RANDOM";
            _mm_pause();
        }
        for (unsigned k = 0; k < 8; ++k) to[8 * i + k] = (uint8_t)(value >> 8 * k);
    }
    return 0;
}
#endif
