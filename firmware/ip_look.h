/** @file The parts of the look program (ip_look.c) that need no machine: what it asks
 * CPUID and RDMSR for, its walks over PCI configuration space and the ACPI tables, and
 * its lines. The machine is what the caller hands in. The program prints raw values: no
 * meaning of a leaf or a register is used here, but for the few named below.
 * Host test: lab/tests/ip_look_test.c. */
#ifndef HV_IP_LOOK_H
#define HV_IP_LOOK_H
#include <stdint.h>
#include "ip_acpi.h"    /* ip_acpi_find */
#include "ip_log.h"     /* ip_log_digits */
#include "ip_log_pci.h" /* IpPciRead */
#include "ip_msr.h"     /* ip_msr_rows */

static inline int ip_look_same(const char *a, const char *b)
{
    while (*a && *a == *b) ++a, ++b;
    return *a == *b;
}

/* ---- the serial port ---- */
typedef struct {
    const char *use;
    uint16_t base, divisor;
    uint8_t ports;
    uint8_t on_card; /**< 1: the card that was found */
} IpLookPort;

/** The card that ip_log_pci_find() names, if its ports are reachable; else, whatever
 * stopped the finder, the UART at 3F8h, which ip_log_open() asks whether it is there. */
static inline IpLookPort ip_look_choose(const char *found, const IpLogPci *card)
{
    const IpLookPort other = {"3F8", 0x3f8, 1, IpUartPorts};
    if (found || !card->decode || !card->window) return other;
    const IpLookPort named = {"CARD", card->base, card->divisor, card->ports, 1};
    return named;
}

/** Does the loader go on with that port? A card that is there and cannot be used is a refusal,
 * also where a UART answers at 3F8h: the reader waits at the card, and the guest would find it.
 * @param found as for ip_look_choose(). @param port the answer of ip_log_open().
 * @return NULL; `found`, but for "NO LOG CARD"; "LOG CARD CLOSED"; `port`. */
static inline const char *ip_look_refused(const char *found, const IpLookPort *choice, const char *port)
{
    if (choice->on_card) return port;
    return !found ? "LOG CARD CLOSED" : ip_look_same(found, "NO LOG CARD") ? port : found;
}

/** Room for the loader's block without its nested tables, which the look program cannot know: it
 * has none of those types. Never less than the block: ip_loader.c asserts all but the image. What a
 * processor takes above IpLookEach has to fit into what the stores leave of IpLookTrack. */
enum {
    IpLookImage = 0x30000, IpLookShared = 0x14000, IpLookEach = 0x14000, IpLookTables = 0x40000,
    IpLookTrack = 0x1400000,       /**< the stores of ip_track.h and ip_copy.h, which only images with HV_TRACKS have, */
    IpLookTrackTables = 0x1000000  /**< and the nested tables for them */
};
static inline uint64_t ip_look_block(uint32_t cpus)
{
    return IpLookImage + IpLookShared + IpLookTables + IpLookTrack + IpLookTrackTables + (uint64_t)cpus * IpLookEach;
}

/* ---- lines ---- */
enum { IpLookLineMost = 512 /**< characters of a line without its end */ };

/** The line that is being built, and what became of the lines before. Zeroed at the start. */
typedef struct {
    char text[IpLookLineMost + 3];
    uint32_t used;
    uint32_t lines; /**< lines ended */
    uint32_t cut;   /**< characters that found no room */
} IpLookLine;

static inline void ip_look_char(IpLookLine *l, char c)
{
    if (l->used < IpLookLineMost) l->text[l->used++] = c;
    else ++l->cut;
}
static inline void ip_look_text(IpLookLine *l, const char *text)
{
    for (; *text; ++text) ip_look_char(l, *text);
}
/** A name and a number of 16 hexadecimal digits. */
static inline void ip_look_field(IpLookLine *l, const char *name, uint64_t value)
{
    char digits[17];
    ip_log_digits(value, digits);
    ip_look_text(l, name);
    ip_look_text(l, digits);
}
/** Two hexadecimal digits for each byte, in the order of memory. */
static inline void ip_look_bytes(IpLookLine *l, const uint8_t *at, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i) {
        ip_look_char(l, "0123456789ABCDEF"[at[i] >> 4]);
        ip_look_char(l, "0123456789ABCDEF"[at[i] & 15]);
    }
}
/** Text that the machine holds: a byte that is no printable character becomes a dot. */
static inline void ip_look_ascii(IpLookLine *l, const uint8_t *at, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i) ip_look_char(l, at[i] >= 0x20 && at[i] < 0x7f ? (char)at[i] : '.');
}
/** End the line.
 * @return its text with CR, LF and a zero; good until the next character is added. */
static inline const char *ip_look_end(IpLookLine *l)
{
    l->text[l->used] = '\r';
    l->text[l->used + 1] = '\n';
    l->text[l->used + 2] = 0;
    l->used = 0;
    ++l->lines;
    return l->text;
}

/* ---- CPUID ---- */
typedef void (*IpLookCpuid)(void *ctx, uint32_t leaf, uint32_t subleaf, uint32_t out[4]);
typedef void (*IpLookLeaf)(void *ctx, uint32_t leaf, uint32_t subleaf, const uint32_t value[4]);
enum { IpLookLeaves = 0xff /**< a range is followed at most this far above its first leaf */ };

/** How many subleaves of a leaf are asked for. One rule for every processor: the leaves
 * that are known to take ECX get 0 to 7, and Fn0000_000D, whose subleaf is the number of
 * a state component, 0 to 63; every other leaf gets 0. */
static inline unsigned ip_look_subleaves(uint32_t leaf)
{
    switch (leaf) {
    case 0x0000000d: return 64;
    case 0x00000004: case 0x00000007: case 0x0000000b: case 0x0000000f: case 0x00000010: case 0x00000012:
    case 0x00000014: case 0x00000017: case 0x00000018: case 0x0000001d: case 0x0000001f:
    case 0x8000001d: case 0x80000020: case 0x80000026: return 8;
    default: return 1;
    }
}

/** Every leaf from 0 and from 8000_0000h to the last one that EAX of the first names.
 * A subleaf of Fn0000_000D that is all zeros is left out. */
static inline void ip_look_cpuid(IpLookCpuid cpuid, IpLookLeaf see, void *ctx)
{
    for (uint32_t first = 0;; first = 0x80000000u) {
        uint32_t r[4];
        cpuid(ctx, first, 0, r);
        uint32_t last = r[0];
        if (last < first) last = first;
        else if (last - first > IpLookLeaves) last = first + IpLookLeaves;
        for (uint32_t leaf = first; leaf <= last; ++leaf)
            for (unsigned sub = 0; sub < ip_look_subleaves(leaf); ++sub) {
                cpuid(ctx, leaf, sub, r);
                if (leaf != 0xd || (r[0] | r[1] | r[2] | r[3])) see(ctx, leaf, sub, r);
            }
        if (first) return;
    }
}

/* ---- MSRs ---- */
/** What is printed beside the rows of ip_msr.h: SPEC_CTRL, patch level, MTRRcap, MCG_CAP,
 * PAT, HWCR, the I/O traps to SMI (ip_pci_trapped()), the base of configuration space in memory,
 * P-state limit, control and status, the P-state definitions that have no row, SMM_BASE.
 * Numbers: PPR 57896 Rev. 3.00 pp. 122-123, 171, 203, 208, 210-213, for Family 1Ah Model 44h
 * only. Another model may lack one, which is a FAULT line, or mean something else by it. */
static const struct { uint32_t first, last; } ip_look_msr_more[] = {
    {0x00000048u, 0x00000048u}, {0x0000008bu, 0x0000008bu}, {0x000000feu, 0x000000feu},
    {0x00000179u, 0x00000179u}, {0x00000277u, 0x00000277u}, {0xc0010015u, 0xc0010015u},
    {0xc0010050u, 0xc0010054u}, {0xc0010058u, 0xc0010058u},
    {0xc0010061u, 0xc0010063u}, {0xc0010065u, 0xc001006bu}, {0xc0010111u, 0xc0010111u}};
enum { IpLookMsrMost = 192 };

/** The MSRs that are read, each once.
 * @return how many there are; the first `most` of them are written. */
static inline unsigned ip_look_msrs(uint32_t *msr, unsigned most)
{
    unsigned n = 0;
    for (unsigned r = 0; r < IpMsrRowCount; ++r)
        for (uint32_t m = ip_msr_rows[r].first; m <= ip_msr_rows[r].last; ++m, ++n)
            if (n < most) msr[n] = m;
    for (unsigned r = 0; r < sizeof ip_look_msr_more / sizeof ip_look_msr_more[0]; ++r)
        for (uint32_t m = ip_look_msr_more[r].first; m <= ip_look_msr_more[r].last; ++m, ++n)
            if (n < most) msr[n] = m;
    return n;
}

/** MTRRcap, the variable and fixed ranges and MTRRdefType. */
static inline int ip_look_mtrr(uint32_t msr)
{
    return msr == 0xfe || msr == 0x2ff || (msr >= 0x200 && msr <= 0x26f && msr != 0x277);
}
/** A sum that moves with each value and with their order (FNV-1a over the bytes). */
static inline uint64_t ip_look_sum(uint64_t sum, uint64_t value)
{
    for (unsigned i = 0; i < 8; ++i) sum = (sum ^ (uint8_t)(value >> (8 * i))) * UINT64_C(0x100000001b3);
    return sum;
}
#define IP_LOOK_SUM_START UINT64_C(0xcbf29ce484222325)

/* ---- the processors side by side ---- */
/** What each processor says, to be held against the first one's. */
enum {
    IpLookVmcr, IpLookPat, IpLookDef, IpLookMtrrs, IpLookSmmAddr, IpLookSmmMask, IpLookApicBase, IpLookPatch, IpLookHwcr,
    IpLookEfer, IpLookSyscfg, IpLookTom, IpLookTom2, IpLookTscAdjust,
    IpLookValues
};
/** The MSR of each value; IpLookMtrrs is a sum over the MTRRs and has none. */
static const uint32_t ip_look_value_msr[IpLookValues] = {
    0xc0010114u, 0x277u, 0x2ffu, 0, 0xc0010112u, 0xc0010113u, 0x1bu, 0x8bu, 0xc0010015u,
    0xc0000080u, 0xc0010010u, 0xc001001au, 0xc001001du, 0x3bu};
static const char *const ip_look_value_name[IpLookValues] = {
    "VMCR", "PAT", "MTRRDEF", "MTRRSUM", "SMMADDR", "SMMMASK", "APICBASE", "PATCH", "HWCR",
    "EFER", "SYSCFG", "TOPMEM", "TOM2", "TSCADJUST"};

/** Bit 8 of APIC_BASE marks the boot processor (p. 1149 of APM vol. 2) and differs by
 * design. */
static inline int ip_look_differs(unsigned value, uint64_t own, uint64_t first)
{
    return ((own ^ first) & (value == IpLookApicBase ? ~UINT64_C(0x100) : ~UINT64_C(0))) != 0;
}

/* ---- PCI ---- */
enum { IpLookCaps = 48 /**< entries of 4 bytes that fit behind the header: a longer list is a circle */ };
/** A function of segment 0: the first 64 bytes of its configuration space. */
typedef struct {
    uint32_t at;       /**< bus << 16 | device << 11 | function << 8 */
    uint32_t reg[16];
    uint8_t caps;      /**< entries of the capability list */
    uint8_t cap_id[IpLookCaps];
} IpLookFunction;
typedef void (*IpLookSee)(void *ctx, const IpLookFunction *f);

/** The capability list: Status bit 4 says that there is one, the header of type 0 or 1
 * points to it at 34h, and each entry holds its ID and the next one's place (XIO2001,
 * SCPS212J, pp. 46, 55, 59). */
static inline void ip_look_caps(IpPciRead read, void *ctx, IpLookFunction *f)
{
    f->caps = 0;
    if ((f->reg[3] >> 16 & 0x7f) > 1 || !(f->reg[1] >> 20 & 1)) return;
    for (uint32_t at = f->reg[13] & 0xfc; at >= 0x40 && f->caps < IpLookCaps;) {
        const uint32_t entry = read(ctx, f->at | at);
        if ((entry & 0xff) == 0xff) return;
        f->cap_id[f->caps++] = (uint8_t)entry;
        at = entry >> 8 & 0xfc;
    }
}

/** Every function of every bus, so that a second root bus needs no table. Functions 1 to
 * 7 are asked for only where function 0 says that the device has several.
 * @param f room for one function.
 * @return how many were seen. */
static inline uint32_t ip_look_pci(IpPciRead read, void *ctx, IpLookSee see, void *see_ctx, IpLookFunction *f)
{
    uint32_t seen = 0;
    for (uint32_t bus = 0; bus < 256; ++bus) for (uint32_t device = 0; device < 32; ++device)
        for (uint32_t function = 0, count = 1; function < count; ++function) {
            const uint32_t at = bus << 16 | device << 11 | function << 8;
            if ((read(ctx, at) & 0xffff) == 0xffff) continue;
            f->at = at;
            for (unsigned i = 0; i < 16; ++i) f->reg[i] = read(ctx, at | 4 * i);
            if (!function && (f->reg[3] >> 16 & 0x80)) count = 8;
            ip_look_caps(read, ctx, f);
            see(see_ctx, f);
            ++seen;
        }
    return seen;
}

/* ---- ACPI ---- */
/** A table that the XSDT names, or the DSDT, which the FADT names.
 * @param table NULL where its length is not 36 to STOCK_SMP_ACPI_TABLE_MAX or it cannot
 *              be mapped; else `length` bytes. */
typedef void (*IpLookTable)(void *ctx, uint64_t pa, const uint8_t *header, const uint8_t *table, uint32_t length);

/** @return 1 for a table that is printed in full: MADT, FADT, IVRS, MCFG, WSMT. */
static inline int ip_look_in_full(const uint8_t *header)
{
    static const char name[5][4] = {{'A', 'P', 'I', 'C'}, {'F', 'A', 'C', 'P'}, {'I', 'V', 'R', 'S'},
                                    {'M', 'C', 'F', 'G'}, {'W', 'S', 'M', 'T'}};
    for (unsigned n = 0; n < 5; ++n)
        if (header[0] == (uint8_t)name[n][0] && header[1] == (uint8_t)name[n][1] &&
            header[2] == (uint8_t)name[n][2] && header[3] == (uint8_t)name[n][3]) return 1;
    return 0;
}

static inline void ip_look_table(uint64_t pa, StockSmpAcpiMap map, void *map_ctx, IpLookTable see, void *ctx)
{
    const uint8_t *header = map(map_ctx, pa, 36);
    if (!header) return;
    const uint32_t size = stock_smp_le32(header + 4);
    const uint8_t *table = size >= 36 && size <= STOCK_SMP_ACPI_TABLE_MAX ? map(map_ctx, pa, size) : 0;
    see(ctx, pa, header, table, size);
    /* The FADT: DSDT at 40, X_DSDT at 140, the second one where it is not zero (ACPI
     * 6.6 pp. 183, 188). The DSDT's own header holds no such name, so it ends here. */
    if (table && size >= 44 && header[0] == 'F' && header[1] == 'A' && header[2] == 'C' && header[3] == 'P') {
        uint64_t dsdt = size >= 148 ? stock_smp_le64(table + 140) : 0;
        if (!dsdt) dsdt = stock_smp_le32(table + 40);
        header = map(map_ctx, dsdt, 36);
        if (header && header[0] == 'D') ip_look_table(dsdt, map, map_ctx, see, ctx);
    }
}

/** Every table of the XSDT, in its order, the DSDT behind the FADT.
 * @return NULL, or why the RSDP or the XSDT is not one, as ip_acpi_find() says it. */
static inline const char *ip_look_acpi(uint64_t rsdp_pa, StockSmpAcpiMap map, void *map_ctx, IpLookTable see, void *ctx)
{
    /* ip_acpi_find() checks the RSDP and the XSDT. No table has four zeros as its name. */
    const uint8_t *found = 0;
    uint32_t bytes = 0;
    const char *why = ip_acpi_find(rsdp_pa, map, map_ctx, "\0\0\0\0", &found, &bytes);
    if (why && !ip_look_same(why, "NO ACPI TABLE")) return why; /* with it, both are good */
    const uint64_t xsdt_pa = stock_smp_le64(map(map_ctx, rsdp_pa, 36) + 24);
    const uint32_t length = stock_smp_le32(map(map_ctx, xsdt_pa, 36) + 4);
    const uint8_t *xsdt = map(map_ctx, xsdt_pa, length);
    for (uint32_t off = 36; off + 8 <= length; off += 8)
        ip_look_table(stock_smp_le64(xsdt + off), map, map_ctx, see, ctx);
    return 0;
}
#endif
