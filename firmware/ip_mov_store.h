/** @file What a guest's MOV to a page that is read-only in the nested map would have written,
 * and how long the instruction is.
 *
 * Such a store is a nested page fault. The fault gives the address (EXITINFO2, p. 1038), but
 * neither the value nor the next RIP: nRIP is zero for this exit (p. 993). Both come from the
 * instruction bytes that the processor puts into the VMCB (p. 997).
 *
 * Known are the stores that MOV has from a general register or an immediate: 88 /r, 89 /r,
 * A2, A3, C6 /0 and C7 /0 (pp. 1567-1568), with 1, 2, 4 or 8 bytes, in 64-bit, 32-bit and 16-bit
 * code. The address is not computed: a MOV has one memory operand, and where it went is in
 * EXITINFO2. Everything else is a name for the caller; nothing is guessed. What the page
 * takes, by width and alignment, is the caller's rule (ip_apic_store.h, ip_pci_hide.h).
 *
 * Page numbers are physical pages of the AMD APM volumes 1-5 PDF (24593 Rev. 3.46,
 * 24594 Rev. 3.39).
 *
 * Pure: reads the VMCB and the bank only. Host test: lab/tests/ip_mov_store_test.c. */
#ifndef HV_IP_MOV_STORE_H
#define HV_IP_MOV_STORE_H
#include "ip_entry.h" /* IpBank */
#include "ip_exit.h"  /* ip_vmcb64 */

typedef struct {
    uint64_t where; /**< physical address of the first byte */
    uint64_t next;  /**< RIP behind the store, for ip_exit_done() */
    uint64_t value; /**< zero above the width */
    uint32_t bytes; /**< 1, 2, 4 or 8 */
} IpMovStore;

/** The instruction bytes that the processor left at VMCB 0D0h, for the line of a stop. It leaves
 * them at a data page fault only; every other intercept clears their count (p. 997).
 * @param text receives two hexadecimal digits for each byte, in the order of memory, and a zero.
 * @return how many bytes, at most 15. */
static inline unsigned ip_mov_fetched(const uint8_t *vmcb, char text[31])
{
    const unsigned count = vmcb[0x0d0] & 15;
    for (unsigned i = 0; i < 2 * count; ++i) text[i] = "0123456789ABCDEF"[vmcb[0x0d1 + i / 2] >> (i & 1 ? 0 : 4) & 15];
    text[2 * count] = 0;
    return count;
}

typedef enum {
    IpMovTaken,
    IpMovKind,  /**< not a data write to a present page at the final address: a read, a fetch, a
                 *   reserved bit, or the guest's page tables lie there (p. 1038). Bit 2, user, is
                 *   not judged: the manual sets it unless a feature overrides that, and the bench
                 *   has shown it both ways */
    IpMovBytes, /**< the bytes end before the instruction does (p. 997) */
    IpMovForm   /**< not one of the six, or two prefixes of one group, whose result is undefined
                 *   (p. 1335) */
} IpMovAnswer;

/** A general register by its number in an instruction. RAX and RSP are in the VMCB. */
static inline uint64_t ip_mov_register(const uint8_t *vmcb, const IpBank *b, unsigned number)
{
    switch (number) {
    case 0: return ip_vmcb64(vmcb, 0x5f8);
    case 1: return b->rcx;
    case 2: return b->rdx;
    case 3: return b->rbx;
    case 4: return ip_vmcb64(vmcb, 0x5d8);
    case 5: return b->rbp;
    case 6: return b->rsi;
    case 7: return b->rdi;
    default: return (&b->r8)[number - 8];
    }
}
/** Write all 64 bits of one. */
static inline void ip_mov_put(uint8_t *vmcb, IpBank *b, unsigned number, uint64_t value)
{
    switch (number) {
    case 0: ip_vmcb_put64(vmcb, 0x5f8, value); break;
    case 1: b->rcx = value; break;
    case 2: b->rdx = value; break;
    case 3: b->rbx = value; break;
    case 4: ip_vmcb_put64(vmcb, 0x5d8, value); break;
    case 5: b->rbp = value; break;
    case 6: b->rsi = value; break;
    case 7: b->rdi = value; break;
    default: (&b->r8)[number - 8] = value;
    }
}

/** Read the store behind a nested page fault (exit 400h). The caller has compared the page of
 * EXITINFO2, and says afterwards whether this width at this address is one that it takes.
 *
 * Needs the decode assists (Fn8000_000A_EDX[7], p. 1988), and a guest without SEV-ES,
 * for which no bytes are saved (p. 1084).
 * @param out written with IpMovTaken only. */
static inline IpMovAnswer ip_mov_store(const uint8_t *vmcb, const IpBank *bank, IpMovStore *out)
{
    /* EFER.LMA with CS.L is 64-bit code; else CS.D says 32 or 16 bits (pp. 556, 562, 988).
     * CS attributes: L is bit 9 and D bit 10 at 412h. */
    const uint32_t cs = ip_vmcb32(vmcb, 0x410);
    const int code64 = (ip_vmcb32(vmcb, 0x4d0) >> 10 & 1) && (cs >> 25 & 1), code32 = cs >> 26 & 1;
    const uint8_t *insn = vmcb + 0x0d1;
    const unsigned count = vmcb[0x0d0] & 15;
    unsigned at = 0, groups = 0, rex = 0, op, reg = 0;

    if ((ip_vmcb64(vmcb, 0x078) & ~UINT64_C(4)) != (UINT64_C(1) << 32 | 3)) return IpMovKind;

    /* Prefixes in any order, one of a group (Table 1-1, p. 1336). In 64-bit code the
     * overrides of CS, DS, ES and SS are null prefixes and count for no group (p. 1340).
     * With Upper Address Ignore on they are not ignored (p. 1336, note 4); two of them are
     * taken here all the same, for they change neither the value nor the length.
     * LOCK is #UD with a MOV (p. 1341), and the repeat prefixes are for strings only. */
    enum { Operand = 1, Address = 2, Segment = 4 };
    for (;; ++at) {
        unsigned group;
        if (at == count) return IpMovBytes;
        switch (insn[at]) {
        case 0x66: group = Operand; break;
        case 0x67: group = Address; break;
        case 0x64: case 0x65: group = Segment; break;
        case 0x26: case 0x2e: case 0x36: case 0x3e: group = code64 ? 0 : Segment; break;
        default: group = ~0u; break;
        }
        if (group == ~0u) break;
        if (groups & group) return IpMovForm;
        groups |= group;
    }
    /* REX is one byte right before the opcode (p. 1344). */
    if (code64 && (insn[at] & 0xf0) == 0x40) rex = insn[at++];
    if (at == count) return IpMovBytes;
    op = insn[at++];

    const int immediate = op == 0xc6 || op == 0xc7, offset = op == 0xa2 || op == 0xa3;
    if (!immediate && !offset && op != 0x88 && op != 0x89) return IpMovForm;

    /* Tables 1-2 and 1-3, pp. 1337-1338. REX.W wins over 66h. The even opcodes are the byte
     * forms (pp. 1567-1568), which neither prefix changes (pp. 1337, 1352). */
    const unsigned operand = !(op & 1) ? 1u
                             : code64  ? (rex & 8 ? 8u : groups & Operand ? 2u : 4u)
                                       : (code32 != !!(groups & Operand) ? 4u : 2u);
    const unsigned address = code64 ? (groups & Address ? 4u : 8u) : (code32 != !!(groups & Address) ? 4u : 2u);

    if (offset) {
        at += address; /* AL, AX, EAX or RAX to an offset of the address's size (p. 1567) */
    } else {
        if (at == count) return IpMovBytes;
        const unsigned modrm = insn[at++], mod = modrm >> 6, rm = modrm & 7;
        reg = modrm >> 3 & 7;
        if (mod == 3 || (immediate && reg)) return IpMovForm;
        if (address == 2) { /* Table A-47, pp. 1904-1905 */
            if (mod == 1) at += 1;
            else if (mod == 2 || rm == 6) at += 2;
        } else { /* Tables 1-13 and 1-14, pp. 1349-1350; no REX bit changes the lengths (p. 1354) */
            unsigned base = rm;
            if (rm == 4) {
                if (at == count) return IpMovBytes;
                base = insn[at++] & 7;
            }
            if (mod == 1) at += 1;
            else if (mod == 2 || base == 5) at += 4;
        }
        reg |= (rex & 4) << 1; /* REX.R (p. 1352); C6 and C7 have no register there */
    }
    /* As wide as the operand, but for 8 bytes a signed value of 4 (p. 1568), and last (p. 1353). */
    const unsigned given = !immediate ? 0 : operand == 8 ? 4 : operand;
    at += given;
    if (at > count) return IpMovBytes;

    uint64_t value = 0;
    if (immediate) {
        for (unsigned i = 0; i < given; ++i) value |= (uint64_t)insn[at - given + i] << 8 * i;
        if (operand == 8) value = (uint64_t)(int64_t)(int32_t)value;
    } else if (operand == 1 && !rex && reg >= 4) {
        /* AH, CH, DH and BH; with any REX prefix the numbers are SPL, BPL, SIL and DIL
         * (Figure 2-3, p. 1371; Table 2-2, p. 1389). */
        value = ip_mov_register(vmcb, bank, reg - 4) >> 8;
    } else {
        value = ip_mov_register(vmcb, bank, reg);
    }
    out->where = ip_vmcb64(vmcb, 0x080);
    out->next = ip_vmcb64(vmcb, 0x578) + at;
    out->value = operand == 8 ? value : value & ((UINT64_C(1) << 8 * operand) - 1);
    out->bytes = operand;
    return IpMovTaken;
}
#endif
