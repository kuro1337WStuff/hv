/** @file EXITINFO1 decoder for the IOIO intercept (EXITCODE 7Bh).
 * AMD APM vol. 2 (24593 r3.46) §15.10.2 Figure 15-2 and §15.10.3:
 *   31:16 PORT · 15:13 reserved · 12:10 SEG · 9 A64 · 8 A32 · 7 A16 ·
 *   6 SZ32 · 5 SZ16 · 4 SZ8 · 3 REP · 2 STR · 1 reserved · 0 TYPE (1 = IN).
 * EXITINFO2 holds the rIP after the instruction. Pure: <stdint.h> only. */
#ifndef HV_STOCK_EXIT_IOIO_H
#define HV_STOCK_EXIT_IOIO_H
#include <stdint.h>

/** Decoded IOIO access. `bytes` is the operand size (1, 2 or 4).
 * `address_bytes` (2, 4 or 8) and `segment` (effective segment number:
 * 0 ES, 1 CS, 2 SS, 3 DS, 4 FS, 5 GS; INS always reports ES) describe the
 * memory operand of a string access. A non-string IN/OUT has no memory
 * operand: both are reported as 0 and the A16/A32/A64 and SEG bits are
 * neither used nor validated (the base accepted any value there). */
typedef struct {
    uint16_t port;
    uint8_t bytes, in, string, rep, address_bytes, segment;
} StockIoio;

/** Decode EXITINFO1 of an IOIO exit. Returns NULL and fills `io` when the
 * encoding is well formed; otherwise returns a static name for the refusal
 * and leaves `io` unspecified. Refused: a set reserved bit (1, 15:13,
 * 63:32); an operand size that is not exactly one of SZ8/SZ16/SZ32; REP
 * without STR; and, for a string access, an address size that is not
 * exactly one of A16/A32/A64, a segment number above 5, or INS with a
 * segment other than ES. The caller stops on a refusal: it never guesses a
 * size or a segment. No side effects. */
static inline const char *stock_ioio_decode(uint64_t info1, StockIoio *io)
{
    if (info1&~UINT64_C(0xffff1ffd)) return "IOIO RESERVED BITS";
    unsigned size=(unsigned)(info1>>4)&7, address=(unsigned)(info1>>7)&7, seg=(unsigned)(info1>>10)&7;
    if (size!=1 && size!=2 && size!=4) return "IOIO OPERAND SIZE";
    io->port=(uint16_t)(info1>>16);
    io->bytes=(uint8_t)size;
    io->in=(uint8_t)(info1&1);
    io->string=(uint8_t)((info1>>2)&1);
    io->rep=(uint8_t)((info1>>3)&1);
    io->address_bytes=0;
    io->segment=0;
    if (io->string) {
        if (address!=1 && address!=2 && address!=4) return "IOIO ADDRESS SIZE";
        if (seg>5 || (io->in && seg)) return "IOIO SEGMENT";
        io->address_bytes=(uint8_t)(address*2);
        io->segment=(uint8_t)seg;
    } else if (io->rep) return "IOIO REP WITHOUT STRING";
    return 0;
}
#endif
