/** @file The VMCB of a processor that is taken into guest mode where it stands: its
 * state from the live registers, and the intercepts of the in-place hypervisor.
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46: state that
 * VMRUN loads (pp. 986-987), form of a segment (p. 988), layout (Tables B-1 and B-2,
 * pp. 1241-1250). FS, GS, TR, LDTR, KernelGsBase and the SYSCALL and SYSENTER MSRs
 * are not written here: the caller executes VMSAVE on the same VMCB (p. 990).
 *
 * Pure. Every refusal is a returned name; NULL is success. Host test:
 * lab/tests/ip_state_test.c. */
#ifndef HV_IP_STATE_H
#define HV_IP_STATE_H
#include <stdint.h>

/** The registers as they were before the hypervisor changed any of them. */
typedef struct {
    uint64_t cr0, cr2, cr3, cr4, efer, dr6, dr7, rflags, pat;
    uint64_t rip, rsp;            /**< where the guest goes on */
    uint64_t gdt_base, idt_base;
    uint16_t gdt_limit, idt_limit;
    uint16_t es, cs, ss, ds;
} IpLive;

static inline void ip_vmcb_put16(uint8_t *vmcb, unsigned at, uint16_t v) { *(volatile uint16_t *)(vmcb + at) = v; }
static inline void ip_vmcb_put32(uint8_t *vmcb, unsigned at, uint32_t v) { *(volatile uint32_t *)(vmcb + at) = v; }
static inline void ip_vmcb_put64(uint8_t *vmcb, unsigned at, uint64_t v) { *(volatile uint64_t *)(vmcb + at) = v; }

/** Write one segment: attributes are descriptor bits 55:52 and 47:40 side by side,
 * base and limit are expanded, a null selector has attributes 0 (p. 988).
 * @param gdt the live GDT, `limit` + 1 bytes readable.
 * @return 0 when the selector names an LDT, privilege other than 0, or a place
 *         outside the GDT. */
static inline int ip_state_segment(uint8_t *vmcb, unsigned at, uint16_t selector, const uint8_t *gdt, uint16_t limit)
{
    uint64_t d = 0;
    if (selector & 7) return 0;
    if (selector) {
        if ((uint32_t)selector + 7 > limit) return 0;
        for (unsigned i = 0; i < 8; ++i) d |= (uint64_t)gdt[selector + i] << (8 * i);
    }
    uint32_t bytes = (uint32_t)(d & 0xffff) | (uint32_t)(d >> 32 & 0xf0000);
    if (d >> 55 & 1) bytes = bytes << 12 | 0xfff;
    ip_vmcb_put16(vmcb, at, selector);
    ip_vmcb_put16(vmcb, at + 2, (uint16_t)((d >> 40 & 0xff) | (d >> 44 & 0xf00)));
    ip_vmcb_put32(vmcb, at + 4, bytes);
    ip_vmcb_put64(vmcb, at + 8, (d >> 16 & 0xffffff) | (d >> 32 & 0xff000000));
    return 1;
}

/** Fill the state save area from the live registers.
 * EFER gets SVME, which VMRUN demands (p. 989) and the MSR table hides.
 * @param vmcb zeroed, 4 KiB. After a refusal it must not be entered.
 * @param gdt  the live GDT as this code can read it.
 * @return NULL; "STATE SEGMENT": a selector that ip_state_segment() refuses, or CS
 *         is not a present 64-bit code segment; "STATE LA57": five-level paging,
 *         which the hypervisor's own four-level tables cannot replace while long mode
 *         is active; "STATE SHADOW STACK": CR4.CET is set, and SSP and S_CET are not
 *         taken over here; "STATE LONG MODE": EFER.LMA, CR0.PG or CR0.PE is clear. */
static inline const char *ip_state_fill(uint8_t *vmcb, const IpLive *live, const uint8_t *gdt)
{
    if (!(live->efer & 1u << 10) || (live->cr0 & 0x80000001u) != 0x80000001u) return "STATE LONG MODE";
    if (live->cr4 & 1u << 12) return "STATE LA57";
    if (live->cr4 & 1u << 23) return "STATE SHADOW STACK";
    if (!live->cs || !ip_state_segment(vmcb, 0x400, live->es, gdt, live->gdt_limit) ||
        !ip_state_segment(vmcb, 0x410, live->cs, gdt, live->gdt_limit) ||
        !ip_state_segment(vmcb, 0x420, live->ss, gdt, live->gdt_limit) ||
        !ip_state_segment(vmcb, 0x430, live->ds, gdt, live->gdt_limit)) return "STATE SEGMENT";
    /* P, S and code of the type; L set and D clear (pp. 561-562). */
    if ((*(const volatile uint16_t *)(vmcb + 0x412) & 0x698) != 0x298) return "STATE SEGMENT";
    ip_vmcb_put32(vmcb, 0x464, live->gdt_limit);
    ip_vmcb_put64(vmcb, 0x468, live->gdt_base);
    ip_vmcb_put32(vmcb, 0x484, live->idt_limit);
    ip_vmcb_put64(vmcb, 0x488, live->idt_base);
    /* CPL at 4CBh stays 0: no selector above has another privilege. */
    ip_vmcb_put64(vmcb, 0x4d0, live->efer | 1u << 12);
    ip_vmcb_put64(vmcb, 0x548, live->cr4);
    ip_vmcb_put64(vmcb, 0x550, live->cr3);
    ip_vmcb_put64(vmcb, 0x558, live->cr0);
    ip_vmcb_put64(vmcb, 0x560, live->dr7);
    ip_vmcb_put64(vmcb, 0x568, live->dr6);
    ip_vmcb_put64(vmcb, 0x570, live->rflags);
    ip_vmcb_put64(vmcb, 0x578, live->rip);
    ip_vmcb_put64(vmcb, 0x5d8, live->rsp);
    ip_vmcb_put64(vmcb, 0x640, live->cr2);
    ip_vmcb_put64(vmcb, 0x668, live->pat);
    return 0;
}

/** Fill the control area. Everything that is not named here belongs to the guest:
 * no intercept for CPUID, RDTSC, HLT, WBINVD, MONITOR, XSETBV, CR and DR accesses,
 * INTR, SMI, INIT or #MC. Interrupt control (060h) stays 0, so V_INTR_MASKING is 0.
 * An NMI is the guest's own on a single processor. With several it exits, for it may be
 * the kick of another one, and so does #SX, an INIT that was redirected (ip_smp.h). At
 * CPL 3 the SVM instructions are #GP here and #UD on a machine without SVM (p. 999): the
 * hypervisor does not hide that yet.
 * @param vmcb   zeroed.
 * @param iopm, msrpm, ncr3 physical addresses, 4 KiB aligned.
 * @param wire   1: VMMCALL exits. 0: it is #UD, as on a machine without SVM (p. 999).
 * @param several the machine has more than one processor. */
static inline void ip_state_controls(uint8_t *vmcb, uint64_t iopm, uint64_t msrpm, uint64_t ncr3, int wire, int several)
{
    ip_vmcb_put32(vmcb, 0x008, several ? 1u << 30 : 0); /* #SX (p. 1241) */
    /* NMI; INVD, INVLPGA, ports by the map, MSRs by the map, shutdown (pp. 1241-1242) */
    ip_vmcb_put32(vmcb, 0x00c, (several ? 1u << 1 : 0) | 1u << 22 | 1u << 26 | 1u << 27 | 1u << 28 | 1u << 31);
    /* VMRUN, VMLOAD, VMSAVE, STGI, CLGI, SKINIT, and VMMCALL with the wire (p. 1243) */
    ip_vmcb_put32(vmcb, 0x010, 0x7d | (wire ? 2u : 0u));
    ip_vmcb_put64(vmcb, 0x040, iopm);
    ip_vmcb_put64(vmcb, 0x048, msrpm);
    ip_vmcb_put32(vmcb, 0x058, 1); /* ASID */
    ip_vmcb_put32(vmcb, 0x05c, 1); /* flush everything at the first entry (p. 1014) */
    ip_vmcb_put64(vmcb, 0x090, 1); /* nested paging */
    ip_vmcb_put64(vmcb, 0x0b0, ncr3);
}
#endif
