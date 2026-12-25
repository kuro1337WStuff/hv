/** @file The few instructions that the programs of firmware/ip_fixture_track.h have, for its two host tests.
 * Whoever includes it has the memory, the block that RBX points to, and the clock. */
#ifndef IP_FIXTURE_TRACK_CPU_H
#define IP_FIXTURE_TRACK_CPU_H
#include <stdint.h>
#include <string.h>

typedef enum { TrReads, TrWrites, TrFetches } TrAccess;
/** @param rip of the instruction that makes the access.
 * @return where a linear address is; NULL: there is nothing. */
static uint8_t *mem(uint64_t top, uint64_t linear, TrAccess how, uint64_t rip);
static uint64_t *word(uint64_t offset); /**< in the block */
static uint64_t clock_read(void);       /**< RDTSC */
static void turn(uint64_t rip, uint64_t rcx); /**< before each instruction */

static uint64_t get(const uint8_t *p, unsigned bytes)
{
    uint64_t v = 0;
    memcpy(&v, p, bytes);
    return v;
}
/** @return the RIP of INT DlEnd; 0: an instruction that is not known, or a page that is not there. */
static uint64_t tr_run(uint64_t top, uint64_t rip)
{
    uint64_t rax = 0, rcx = 0, rdx = 0, rsi = 0, rdi = 0, stack[8];
    unsigned sp = 8;
    int below = 0, zero = 0;
    for (unsigned n = 0; n < 4000000; ++n) {
        turn(rip, rcx);
        const uint8_t *p = mem(top, rip, TrFetches, rip);
        if (!p) return 0;
        const uint64_t next3 = rip + 7;
        const int32_t disp = (int32_t)get(p + 3, 4);
        if (p[0] == 0xcd) return p[1] == DlEnd ? rip : 0;
        if (!memcmp(p, "\x48\xff\x83", 3)) { ++*word(disp); rip = next3; }
        else if (!memcmp(p, "\x48\xc7\x83", 3)) { *word(disp) = get(p + 7, 4); rip += 11; }
        else if (!memcmp(p, "\x48\x8d\x35", 3)) { rsi = next3 + disp; rip = next3; }
        else if (!memcmp(p, "\x48\x8d\x3d", 3)) { rdi = next3 + disp; rip = next3; }
        else if (p[0] == 0xb9) { rcx = get(p + 1, 4); rip += 5; }
        else if (p[0] == 0xac) { const uint8_t *s = mem(top, rsi++, TrReads, rip); if (!s) return 0; rax = (rax & ~0xffull) | *s; ++rip; }
        else if (p[0] == 0x34) { rax ^= p[1]; rip += 2; }
        else if (p[0] == 0xaa) { uint8_t *d = mem(top, rdi++, TrWrites, rip); if (!d) return 0; *d = (uint8_t)rax; ++rip; }
        else if (p[0] == 0xe2) { rip += 2; if (--rcx) rip += (int8_t)p[1]; }
        else if (p[0] == 0xe9) rip += 5 + (int32_t)get(p + 1, 4);
        else if (p[0] == 0xff && p[1] == 0x05) { uint8_t *d = mem(top, rip + 6 + (int32_t)get(p + 2, 4), TrWrites, rip); if (!d) return 0; ++*(uint32_t *)d; rip += 6; }
        else if (p[0] == 0x0f && p[1] == 0x31) { const uint64_t now = clock_read(); rdx = now >> 32; rax = (uint32_t)now; rip += 2; }
        else if (!memcmp(p, "\x48\xc1\xe2\x20", 4)) { rdx <<= 32; rip += 4; }
        else if (!memcmp(p, "\x48\x09\xd0", 3)) { rax |= rdx; rip += 3; }
        else if (!memcmp(p, "\x48\x3b\x83", 3)) { below = rax < *word(disp); rip = next3; }
        else if (p[0] == 0x72) { rip += 2; if (below) rip += (int8_t)p[1]; }
        else if (!memcmp(p, "\x48\x8b\xbb", 3)) { rdi = *word(disp); rip = next3; }
        else if (!memcmp(p, "\x48\x8b\x8b", 3)) { rcx = *word(disp); rip = next3; }
        else if (!memcmp(p, "\x48\x8b\x93", 3)) { rdx = *word(disp); rip = next3; }
        else if (!memcmp(p, "\x48\x89\x17", 3)) { uint8_t *d = mem(top, rdi, TrWrites, rip); if (!d) return 0; memcpy(d, &rdx, 8); rip += 3; }
        else if (p[0] == 0xff && p[1] == 0xd7) { if (!sp) return 0; stack[--sp] = rip + 2; rip = rdi; }
        else if (p[0] == 0xb8) { /* its operand can be in the next page, which whoever includes this has behind this one */
            if ((rip & 0xfff) > 0xffb && !mem(top, (rip | 0xfff) + 1, TrFetches, rip)) return 0;
            rax = get(p + 1, 4);
            rip += 5;
        }
        else if (p[0] == 0xc3) { if (sp == 8) return 0; rip = stack[sp++]; }
        else if (!memcmp(p, "\x48\x01\x83", 3)) { *word(disp) += rax; rip = next3; }
        else if (!memcmp(p, "\x48\x81\xc2", 3)) { rdx += disp; rip = next3; }
        else if (!memcmp(p, "\x48\x81\xc7", 3)) { rdi += disp; rip = next3; }
        else if (!memcmp(p, "\x48\xff\xc9", 3)) { zero = !--rcx; rip += 3; }
        else if (p[0] == 0x75) { rip += 2; if (!zero) rip += (int8_t)p[1]; }
        else return 0;
    }
    return 0;
}
#endif
