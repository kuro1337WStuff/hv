/**
 * @file
 * @brief Host-only conformance controls for the W04 caller-edge predicate.
 * Synthetic observations check decisions, not guest execution, instruction
 * retirement, or the provenance of a captured return status.
 */
#include <stdio.h>
#include <stdlib.h>
#include "../../firmware/w04_caller_edge.h"

int main(void)
{
    enum { nop = 0x31245, test = 0x31248, jnz = 0x3124b,
           fallthrough = 0x31251, taken = 0x3144c, zf = 1 << 6 };
    const unsigned long long rsp = 0x0000000180001010ULL;
    const unsigned long long upper = 1ULL << 32;
    const struct {
        const char *name;
        unsigned long long status, post_flags;
        unsigned int successor;
    } traces[] = {
        {"zero", 0, 0x146, fallthrough},
        {"warning", 1, 0x102, taken},
        {"high bit", 1ULL << 63, 0x186, taken},
        {"high 32 only", upper, 0x106, taken}
    };

    for (size_t i = 0; i < sizeof(traces) / sizeof(traces[0]); ++i) {
        const unsigned int pcs[] = {nop, test, jnz, traces[i].successor};
        const unsigned long long status = traces[i].status;
        for (unsigned int step = 0; step < 3; ++step) {
            /* Supply deliberately stale ZF until TEST retires. */
            const unsigned long long flags = traces[i].post_flags ^ (step == 0 ? zf : 0);
            const unsigned int before = pcs[step], after = pcs[step + 1];
            const struct {
                const char *name;
                unsigned int before, after;
                unsigned long long rax, flags, rsp;
                int expected;
            } cases[] = {
                {"valid edge", before, after, status, flags, rsp, 1},
                {"wrong predecessor", before + 1, after, status, flags, rsp, 0},
                {"wrong destination", before, after + 1, status, flags, rsp, 0},
                {"RAX differs above bit 31", before, after, status ^ upper, flags, rsp, 0},
                {"RSP differs above bit 31", before, after, status, flags, rsp ^ upper, 0},
                {"other ZF", before, after, status, flags ^ zf, rsp, step == 0}
            };
            for (size_t j = 0; j < sizeof(cases) / sizeof(cases[0]); ++j) {
                if (w04_caller_edge(step, cases[j].before, cases[j].after, status,
                                    cases[j].rax, cases[j].flags, rsp, cases[j].rsp) != cases[j].expected) {
                    fprintf(stderr, "unexpected W04 caller decision: %s step %u: %s\n",
                            traces[i].name, step, cases[j].name);
                    return EXIT_FAILURE;
                }
            }
        }
        const unsigned int other = pcs[3] == taken ? fallthrough : taken;
        const struct {
            const char *name;
            unsigned int step, before, after;
            unsigned long long flags;
        } rejects[] = {
            {"branch before NOP", 0, jnz, pcs[3], traces[i].post_flags},
            {"branch before TEST", 1, jnz, pcs[3], traces[i].post_flags},
            {"TEST skips branch", 1, test, pcs[3], traces[i].post_flags},
            {"opposite successor", 2, jnz, other, traces[i].post_flags},
            {"opposite ZF and matching opposite successor", 2, jnz, other, traces[i].post_flags ^ zf},
            {"step after branch", 3, jnz, pcs[3], traces[i].post_flags},
            {"unsigned invalid step", ~0u, nop, test, traces[i].post_flags}
        };
        for (size_t j = 0; j < sizeof(rejects) / sizeof(rejects[0]); ++j) {
            if (w04_caller_edge(rejects[j].step, rejects[j].before, rejects[j].after,
                                status, status, rejects[j].flags, rsp, rsp)) {
                fprintf(stderr, "unexpected W04 caller acceptance: %s: %s\n",
                        traces[i].name, rejects[j].name);
                return EXIT_FAILURE;
            }
        }
    }
    return EXIT_SUCCESS;
}
