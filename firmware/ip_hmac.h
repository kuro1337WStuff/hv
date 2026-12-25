/** @file HMAC-SHA-256 for the packets of the link (ip_link.h), without a trace of the key.
 *
 * Format: RFC 2104 section 2, H(K XOR opad, H(K XOR ipad, text)), with SHA-256 for H; padding of the
 * hash: RFC 6234 section 4.1. The key has 32 bytes, the length of the hash, which section 3 asks for at
 * least. A shorter one is filled up with zeros, as step (1) of section 2 says; a longer one is not taken.
 * The output is not cut (section 5).
 *
 * The key. From the state behind the first block, which is the key XOR 36h, and from the working
 * variables of that block the key can be computed back. So:
 *  - state and block are in IpHmacWork, which the caller gives and which nobody else may read. They are
 *    zero again when ip_hmac() returns, except for the result;
 *  - what the compiler put on the stack in between is overwritten before ip_hmac() returns.
 * Not covered: registers that a call need not keep, and an interrupt in the middle. The processor itself
 * pushes only SS, RSP, RFLAGS, CS, RIP and an error code, but the handler may store the registers. So the
 * caller runs on a stack of its own, with GIF = 0: that holds INTR, NMI and an external SMI back, and a
 * machine check if possible, else the processor shuts down. RFLAGS.IF = 0 alone holds back neither an NMI
 * nor an SMI, and an SMI stores all general registers in SMRAM, which belongs to the firmware. CLGI needs
 * EFER.SVME = 1, else it is #UD: before the takeover the caller sets that first, and behind the check of
 * ip_admit.h, for with VM_CR.SVMDIS = 1 that bit must stay zero. (AMD64 Architecture Programmer's Manual,
 * physical pages of the file with volumes 1 to 5: volume 2, 24593 Rev. 3.46, p. 708, 747, 748, 791 to 794,
 * 798, 984, 985, 1015, 1023, 1071; volume 3, 24594 Rev. 3.39, p. 1708.)
 *
 * Bounded: one block of 64 bytes at a time, (bytes + 9 + 63) / 64 + 3 of them for a text of `bytes`.
 * Pure. Host test: lab/tests/ip_hmac_test.c, with the vectors of RFC 4231. */
#ifndef HV_IP_HMAC_H
#define HV_IP_HMAC_H
#include <stdint.h>
#pragma warning(push)
#pragma warning(disable : 4505) /* hv_sha256() keeps its state on the stack and is not used here */
#include "hv_sha256.h"
#pragma warning(pop)

enum {
    IpHmacKey = 32,    /**< bytes of a key */
    IpHmacBytes = 32,  /**< of the result */
    IpHmacSweep = 1024 /**< of the stack that are overwritten: more than ip_hmac_run() takes */
};

/** Working memory. It has the key in other forms while ip_hmac() runs: it belongs into memory that only
 * the owner of the key can read. */
typedef struct {
    uint32_t state[8];
    uint32_t block[16];
    uint32_t inner[8];         /**< the inner hash, until it is hashed itself */
    uint8_t mac[IpHmacBytes];  /**< the result. Behind a comparison that failed it is the right HMAC of a
                                *   forged packet: it must not get into the log or into an answer */
} IpHmacWork;

static inline void ip_hmac_first(uint32_t state[8])
{
    /* RFC 6234 section 6.1, H(0) of SHA-256 */
    volatile uint32_t *h = state; /* volatile: no memcpy call without a C runtime */
    h[0] = 0x6a09e667u; h[1] = 0xbb67ae85u; h[2] = 0x3c6ef372u; h[3] = 0xa54ff53au;
    h[4] = 0x510e527fu; h[5] = 0x9b05688cu; h[6] = 0x1f83d9abu; h[7] = 0x5be0cd19u;
}
/** The block key XOR pad. */
static inline void ip_hmac_pad(IpHmacWork *w, const uint8_t key[IpHmacKey], uint32_t pad)
{
    ip_hmac_first(w->state);
    for (unsigned i = 0; i < 16; ++i) w->block[i] = (i < IpHmacKey / 4 ? hv_sha256_be32(key + 4 * i) : 0) ^ pad;
    hv_sha256_compress(w->state, w->block);
}
/** The whole computation. A function of its own, so that all it leaves is below one place of the stack,
 * and in the 32 bytes above its return address that the calling convention gives it. */
static __declspec(noinline) void ip_hmac_run(IpHmacWork *w, const uint8_t key[IpHmacKey], const uint8_t *text, uint32_t bytes)
{
    const uint64_t bits = ((uint64_t)bytes + 64) << 3;
    ip_hmac_pad(w, key, 0x36363636u);
    for (; bytes >= 64; bytes -= 64, text += 64) {
        for (unsigned i = 0; i < 16; ++i) w->block[i] = hv_sha256_be32(text + 4 * i);
        hv_sha256_compress(w->state, w->block);
    }
    const unsigned blocks = bytes < 56 ? 1u : 2u;
    for (unsigned at = 0; at < 64 * blocks; at += 4) {
        uint32_t word = 0;
        for (unsigned i = at; i < at + 4; ++i) word = word << 8 | (i < bytes ? text[i] : i == bytes ? 0x80u : 0u);
        if (at == 64 * blocks - 8) word = (uint32_t)(bits >> 32);
        if (at == 64 * blocks - 4) word = (uint32_t)bits;
        w->block[at / 4 & 15] = word;
        if ((at & 63) == 60) hv_sha256_compress(w->state, w->block);
    }
    volatile uint32_t *inner = w->inner;
    for (unsigned i = 0; i < 8; ++i) inner[i] = w->state[i];
    ip_hmac_pad(w, key, 0x5c5c5c5cu);
    for (unsigned i = 0; i < 16; ++i) w->block[i] = i < 8 ? w->inner[i] : i == 8 ? 0x80000000u : i == 15 ? 8 * (64 + 32) : 0;
    hv_sha256_compress(w->state, w->block);
    for (unsigned i = 0; i < IpHmacBytes; ++i) w->mac[i] = (uint8_t)(w->state[i / 4] >> (24 - 8 * (i & 3)));
    volatile uint32_t *old = w->state;
    for (unsigned i = 0; i < sizeof w->state / 4; ++i) old[i] = 0;
    old = w->block;
    for (unsigned i = 0; i < sizeof w->block / 4; ++i) old[i] = 0;
    old = w->inner;
    for (unsigned i = 0; i < sizeof w->inner / 4; ++i) old[i] = 0;
}
/** Overwrites what a function called from the same place, with at most four parameters, has left on the
 * stack: its frame, and the four places of its parameters above the return address. */
static __declspec(noinline) void ip_hmac_sweep(uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
    volatile uint64_t old[IpHmacSweep / 8];
    for (unsigned i = 0; i < IpHmacSweep / 8; ++i) old[i] = 0;
    *(volatile uint64_t *)&a = *(volatile uint64_t *)&b = *(volatile uint64_t *)&c = *(volatile uint64_t *)&d = 0;
}

/** HMAC-SHA-256 of `text` into w->mac.
 * @param w    the caller's; what it held before does not matter, and nothing of the key is in it behind.
 * @param text readable for `bytes`; it may not lie in `w`. */
static inline void ip_hmac(IpHmacWork *w, const uint8_t key[IpHmacKey], const uint8_t *text, uint32_t bytes)
{
    ip_hmac_run(w, key, text, bytes);
    ip_hmac_sweep(0, 0, 0, 0);
}

/** Are the two equal? It reads all of both, whatever it finds, and has no branch that depends on it: the
 * time does not say how many bytes of a guess were right. */
static inline int ip_hmac_same(const uint8_t a[IpHmacBytes], const uint8_t b[IpHmacBytes])
{
    const volatile uint8_t *x = a, *y = b; /* volatile: the compiler may not stop early either */
    uint32_t differ = 0;
    for (unsigned i = 0; i < IpHmacBytes; ++i) differ |= (uint32_t)(x[i] ^ y[i]);
    return (int)((differ - 1) >> 31);
}
#endif
