/** @file What the in-place fixture needs of AML: the values that switch the machine off. For a test
 * only. The hypervisor does not interpret AML (ip_shut_moves.h).
 *
 * This is a search for one encoding and no parser. "ACPI p." is a physical page of ACPI 6.6.
 *
 * Pure. Host test: lab/tests/ip_fixture_aml_test.c. */
#ifndef HV_IP_FIXTURE_AML_H
#define HV_IP_FIXTURE_AML_H
#include <stdint.h>

/** SLP_TYP of PM1a and PM1b control for S5, from Name(_S5, Package {a, b, ...}) (ACPI p. 579).
 * NameOp is 08h, a root character 5Ch may stand before the name, PackageOp is 12h; behind it come the
 * length, whose first byte says in bits 7:6 how many more it has, and the number of elements. An
 * element is ZeroOp 00h, OneOp 01h or BytePrefix 0Ah with a byte (ACPI pp. 1132-1134, 1141).
 * @param aml the table behind its header.
 * @return 1; 0: there is no such name, or its package begins with something else. */
static inline int ip_fixture_s5(const uint8_t *aml, uint32_t bytes, uint8_t type[2])
{
    for (uint32_t at = 0; at < bytes; ++at) {
        uint32_t n = at;
        if (aml[n++] != 0x08) continue;
        if (n < bytes && aml[n] == 0x5c) ++n;
        if (bytes - n < 6 || aml[n] != '_' || aml[n + 1] != 'S' || aml[n + 2] != '5' || aml[n + 3] != '_' || aml[n + 4] != 0x12)
            continue;
        n += 5;
        n += 1 + (aml[n] >> 6);
        if (n >= bytes || aml[n++] < 2) return 0;
        for (unsigned i = 0; i < 2; ++i) {
            if (n >= bytes) return 0;
            const uint8_t prefix = aml[n++];
            if (prefix > 1 && (prefix != 0x0a || n >= bytes)) return 0;
            type[i] = prefix > 1 ? aml[n++] : prefix;
        }
        return type[0] < 8 && type[1] < 8; /* three bits (ACPI p. 153) */
    }
    return 0;
}
#endif
