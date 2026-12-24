/** @file What a guest's store to the xAPIC page wrote, and how long it was.
 *
 * With more than one processor the page is read-only in the nested map, so each store
 * to it is a nested page fault. The fault gives the address (EXITINFO2, p. 1038), but
 * neither the value nor the next RIP: nRIP is zero for this exit (p. 993). Both come
 * from the instruction bytes that the processor puts into the VMCB (p. 997).
 *
 * Known are the stores that MOV has: 89 /r, C7 /0 and A3 (pp. 1567-1568), in 64-bit,
 * 32-bit and 16-bit code. The address is not computed: a MOV has one memory operand, and
 * where it went is in EXITINFO2. APIC registers take aligned doublewords only (p. 1125).
 * Everything else is a name, and the caller stops with it; nothing is guessed.
 *
 * Page numbers are physical pages of the AMD APM volumes 1-5 PDF (24593 Rev. 3.46,
 * 24594 Rev. 3.39).
 *
 * Pure: reads the VMCB and the bank only. Host test: lab/tests/ip_apic_store_test.c. */
#ifndef HV_IP_APIC_STORE_H
#define HV_IP_APIC_STORE_H
#include "ip_entry.h" /* IpBank */
#include "ip_exit.h"  /* ip_vmcb64 */

typedef struct {
    uint32_t offset; /**< of the register in the page */
    uint32_t value;
    uint64_t next;   /**< RIP behind the store, for ip_exit_done() */
} IpApicStore;

/** A general register by its number in an instruction. RAX and RSP are in the VMCB. */
static inline uint64_t ip_apic_store_register(const uint8_t *vmcb, const IpBank *b, unsigned number)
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

/** Read the store behind a nested page fault (exit 400h) on the xAPIC page. The caller
 * has compared the page of EXITINFO2.
 *
 * Needs the decode assists (Fn8000_000A_EDX[7], p. 1988), and a guest without SEV-ES,
 * for which no bytes are saved (p. 1084).
 * @return NULL, or the name of a stop, with *out unchanged:
 *   "APIC FAULT KIND"   not a data write to a present page at the final address: a read,
 *                       a fetch, a reserved bit, or the guest's page tables lie there
 *                       (p. 1038). Bit 2, user, is not judged: the manual sets it unless
 *                       a feature overrides that, and the bench has shown it both ways;
 *   "APIC STORE BYTES"  the bytes end before the instruction does (p. 997);
 *   "APIC STORE FORM"   not one of the three, or two prefixes of one group, whose
 *                       result is undefined (p. 1335);
 *   "APIC STORE SIZE"   not 32 bits, or not aligned to them. */
static inline const char *ip_apic_store(const uint8_t *vmcb, const IpBank *bank, IpApicStore *out)
{
    const uint64_t info = ip_vmcb64(vmcb, 0x078), where = ip_vmcb64(vmcb, 0x080), rip = ip_vmcb64(vmcb, 0x578);
    /* EFER.LMA with CS.L is 64-bit code; else CS.D says 32 or 16 bits (pp. 556, 562, 988).
     * CS attributes: L is bit 9 and D bit 10 at 412h. */
    const uint32_t cs = ip_vmcb32(vmcb, 0x410);
    const int code64 = (ip_vmcb32(vmcb, 0x4d0) >> 10 & 1) && (cs >> 25 & 1), code32 = cs >> 26 & 1;
    const uint8_t *insn = vmcb + 0x0d1;
    const unsigned count = vmcb[0x0d0] & 15;
    unsigned at = 0, groups = 0, rex = 0, op, reg = 0;

    if ((info & ~UINT64_C(4)) != (UINT64_C(1) << 32 | 3)) return "APIC FAULT KIND";

    /* Prefixes in any order, one of a group (Table 1-1, p. 1336). In 64-bit code the
     * overrides of CS, DS, ES and SS are null prefixes and count for no group (p. 1340).
     * With Upper Address Ignore on they are not ignored (p. 1336, note 4); two of them are
     * taken here all the same, for they change neither the value nor the length.
     * LOCK is #UD with a MOV (p. 1341), and the repeat prefixes are for strings only. */
    enum { Operand = 1, Address = 2, Segment = 4 };
    for (;; ++at) {
        unsigned group;
        if (at == count) return "APIC STORE BYTES";
        switch (insn[at]) {
        case 0x66: group = Operand; break;
        case 0x67: group = Address; break;
        case 0x64: case 0x65: group = Segment; break;
        case 0x26: case 0x2e: case 0x36: case 0x3e: group = code64 ? 0 : Segment; break;
        default: group = ~0u; break;
        }
        if (group == ~0u) break;
        if (groups & group) return "APIC STORE FORM";
        groups |= group;
    }
    /* REX is one byte right before the opcode (p. 1344). */
    if (code64 && (insn[at] & 0xf0) == 0x40) rex = insn[at++];
    if (at == count) return "APIC STORE BYTES";
    op = insn[at++];

    /* Tables 1-2 and 1-3, pp. 1337-1338. REX.W wins over 66h. */
    const unsigned operand = code64 ? (rex & 8 ? 8u : groups & Operand ? 2u : 4u)
                                    : (code32 != !!(groups & Operand) ? 4u : 2u);
    const unsigned address = code64 ? (groups & Address ? 4u : 8u) : (code32 != !!(groups & Address) ? 4u : 2u);

    if (op == 0x88 || op == 0xa2 || op == 0xc6) return "APIC STORE SIZE"; /* the byte forms */
    if (op == 0xa3) {
        at += address; /* EAX to an offset of the address's size (p. 1567) */
    } else if (op == 0x89 || op == 0xc7) {
        if (at == count) return "APIC STORE BYTES";
        const unsigned modrm = insn[at++], mod = modrm >> 6, rm = modrm & 7;
        reg = modrm >> 3 & 7;
        if (mod == 3 || (op == 0xc7 && reg)) return "APIC STORE FORM";
        if (address == 2) { /* Table A-47, pp. 1904-1905 */
            if (mod == 1) at += 1;
            else if (mod == 2 || rm == 6) at += 2;
        } else { /* Tables 1-13 and 1-14, pp. 1349-1350; no REX bit changes the lengths (p. 1354) */
            unsigned base = rm;
            if (rm == 4) {
                if (at == count) return "APIC STORE BYTES";
                base = insn[at++] & 7;
            }
            if (mod == 1) at += 1;
            else if (mod == 2 || base == 5) at += 4;
        }
        reg |= (rex & 4) << 1; /* REX.R (p. 1352); C7 has no register there */
    } else {
        return "APIC STORE FORM";
    }
    if (operand != 4 || (where & 3)) return "APIC STORE SIZE";
    if (op == 0xc7) at += 4; /* the immediate is last (p. 1353) */
    if (at > count) return "APIC STORE BYTES";

    out->offset = (uint32_t)where & 0xfff;
    out->value = op == 0xc7 ? (uint32_t)insn[at - 4] | (uint32_t)insn[at - 3] << 8 | (uint32_t)insn[at - 2] << 16 |
                                  (uint32_t)insn[at - 1] << 24
                            : (uint32_t)ip_apic_store_register(vmcb, bank, reg);
    out->next = rip + at;
    return 0;
}
#endif
