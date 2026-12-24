/** @file Can the hypervisor take every processor of this machine? Asked while the firmware
 * still runs them, so that a "no" costs nothing: behind the entry the same finding in ip_join()
 * is a stop of the whole machine. The firmware's part is ip_ask.h.
 *
 * Only the hypervisor's needs refuse, as in ip_admit.h. A record is filled by the processor it
 * speaks of and judged by the first one.
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46.
 * Pure: values come from the caller. Host test: lab/tests/ip_alike_test.c. */
#ifndef HV_IP_ALIKE_H
#define HV_IP_ALIKE_H
#include <stdint.h>
#include "ip_admit.h"
#include "ip_msr.h"

/** The MSRs of a record. The last five are the I/O traps of ip_pci_trapped(). */
enum { IpAlikeEfer, IpAlikeSyscfg, IpAlikePat, IpAlikeApic, IpAlikeHwcr, IpAlikeTrap, IpAlikeMsrs = IpAlikeTrap + 5 };
static const uint32_t ip_alike_msr[IpAlikeMsrs] = {
    0xc0000080u, 0xc0010010u, 0x277u, 0x1bu, 0xc0010015u,
    0xc0010050u, 0xc0010051u, 0xc0010052u, 0xc0010053u, 0xc0010054u};

/** What one processor says of itself. */
typedef struct {
    uint64_t msr[IpAlikeMsrs]; /**< 0 for one that the first processor could not read */
    uint64_t type_value;       /**< what it holds in `type_msr` */
    uint32_t type_msr;         /**< the first MSR of memory types that is not as in the first
                                *   processor, 0 for none */
    uint32_t apic;             /**< its APIC ID, Fn0000_0001 EBX[31:24] */
    IpAdmit admit;
    IpMsrCpu cpu;
    const char *refused;       /**< the answer of ip_admit() */
    uint32_t edx1, eax8, ebx1f, facts; /**< Fn8000_0001 EDX, _0008 EAX, _001F EBX, ip_tsc_facts() */
} IpAlike;

/** Is this processor in a state in which it can be taken at all?
 * EFER.SVME is bit 12: somebody else uses SVM already. SYSCFG (pp. 524-525): bit 23 MEME and
 * bit 26 HMKE encrypt memory by a bit of the address that the hypervisor's tables do not know,
 * and with bit 24 SNPE certain MSRs can no longer be written; none can be cleared again.
 * @param several the machine has more than one processor.
 * @return NULL; a name of ip_admit() or ip_admit_several(); "SVM IN USE"; "MEMORY ENCRYPTION
 *         ON"; "SNP ON"; "HOST PAT": PA0 is not WB (6), or PA3 not UC (0) with several (p. 693). */
static inline const char *ip_alike_alone(const IpAlike *p, int several)
{
    const uint64_t syscfg = p->msr[IpAlikeSyscfg], pat = p->msr[IpAlikePat];
    if (p->refused) return p->refused;
    if (p->msr[IpAlikeEfer] >> 12 & 1) return "SVM IN USE";
    if (syscfg >> 24 & 1) return "SNP ON";
    if (syscfg & (UINT64_C(1) << 23 | UINT64_C(1) << 26)) return "MEMORY ENCRYPTION ON";
    if ((pat & 7) != 6 || (several && pat >> 24 & 7)) return "HOST PAT";
    return several ? ip_admit_several(&p->admit, p->msr[IpAlikeApic]) : 0;
}

/** Is SMM open on this processor? HWCR[0] SmmLock is clear (pp. 534 and 1074), or HWCR could not
 * be read. Said and no refusal, as ip_msr_smm_open(): a hole that the firmware has left, and no
 * hang. Asked of every processor, because the register can be each thread's own. It is on Family
 * 19h Model 61h B1 (PPR 56713 Rev. 3.05, physical pp. 201 and 202) and Family 1Ah Model 44h B0
 * (PPR 57896 Rev. 3.00, physical pp. 203 and 204); that says nothing of another model. */
static inline int ip_alike_smm_open(const IpAlike *p) { return !(p->msr[IpAlikeHwcr] & 1); }

/** Is it like the first one in all that ip_join() compares, and in the registers that decide
 * memory types? There the manual wants all processors alike (p. 691), and there is one nested
 * map for all.
 * @return NULL; "PROCESSOR DIFFERS"; "APIC BASE MOVED"; "PROCESSOR MEMORY TYPES". */
static inline const char *ip_alike_same(const IpAlike *p, const IpAlike *first)
{
    const IpAdmit *a = &p->admit, *b = &first->admit;
    const IpMsrCpu *c = &p->cpu, *d = &first->cpu;
    if (a->svm_ecx != b->svm_ecx || a->svm_edx != b->svm_edx || a->guest_spec_ctrl != b->guest_spec_ctrl ||
        a->invlpgb != b->invlpgb || a->larger_rap != b->larger_rap || a->unlocked != b->unlocked ||
        c->efer != d->efer || c->phys_limit != d->phys_limit || c->svm_lock != d->svm_lock ||
        c->tsc_ratio != d->tsc_ratio || c->tsc_adjust != d->tsc_adjust || c->mtrr_pairs != d->mtrr_pairs ||
        c->mtrr_fixed != d->mtrr_fixed || p->edx1 != first->edx1 || p->eax8 != first->eax8 ||
        p->ebx1f != first->ebx1f || p->facts != first->facts) return "PROCESSOR DIFFERS";
    if ((p->msr[IpAlikeApic] ^ first->msr[IpAlikeApic]) & UINT64_C(0x000ffffffffff000)) return "APIC BASE MOVED";
    return p->type_msr ? "PROCESSOR MEMORY TYPES" : 0;
}

/** Does another processor's TSC agree with the first one's? The firmware runs the other one to
 * its end inside a call of the first, so its value has to lie between the first one's two.
 *
 * The limit is therefore the length of that call and no fixed number; the caller prints the
 * longest. The firmware refuses to run two processors side by side once it has announced the
 * boot (EDK II, MpService.h: EFI_UNSUPPORTED for the non-blocking mode after READY_TO_BOOT), so
 * the 1 us of ip_skew_check() cannot be asked here: a smaller difference is not found.
 * @return NULL, or "PROCESSOR TSC". */
static inline const char *ip_alike_tsc(uint64_t before, uint64_t other, uint64_t after)
{
    return other - before > after - before ? "PROCESSOR TSC" : 0;
}

/** Are the processors that the firmware runs those of the MADT? One that only the MADT names
 * would never arrive, and one that it does not name would run beside the hypervisor.
 * @param ids      the MADT's, each one once (ip_acpi_processors()).
 * @param answered the APIC IDs of the processors that ran, the first one's among them.
 * @return NULL, or "PROCESSORS NOT ALL HERE". */
static inline const char *ip_alike_roster(const uint32_t *ids, uint32_t count, const uint32_t *answered, uint32_t ran)
{
    if (count != ran) return "PROCESSORS NOT ALL HERE";
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t k = 0;
        while (k < ran && answered[k] != ids[i]) ++k;
        if (k == ran) return "PROCESSORS NOT ALL HERE";
    }
    return 0;
}

/** Put the ID of this processor first: it becomes processor 0. The order of the MADT is a
 * guideline only (ip_acpi.h).
 * @return NULL, or "PROCESSOR NOT IN MADT". */
static inline const char *ip_alike_first(uint32_t *ids, uint32_t count, uint32_t own)
{
    for (uint32_t i = 0; i < count; ++i)
        if (ids[i] == own) {
            ids[i] = ids[0];
            ids[0] = own;
            return 0;
        }
    return "PROCESSOR NOT IN MADT";
}
#endif
