/** @file A small operating system for all processors of the machine: it starts them as an
 * operating system does and lets them work with each other. It is there to be run twice,
 * without a hypervisor (ip_guest_alone.c) and beneath the in-place one, and has to pass both
 * times. Every check is one of the machine, so it knows nothing of a hypervisor.
 *
 * This header has the call and the parts without a machine: the forms of the messages, who
 * sends with which vector, the layout of the memory, the verdicts.
 * Host test: lab/tests/ip_fixture_smp_test.c.
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46. */
#ifndef HV_IP_FIXTURE_SMP_H
#define HV_IP_FIXTURE_SMP_H
#include <stdint.h>
#include "ip_clock.h"       /* IpPmTimer */
#include "stock_npt_plan.h" /* StockMtrr; needs Uefi.h or HV_NPT_HOST_TYPES before it */

/** What the caller hands over. All memory, the tables in CR3 too, is mapped one to one,
 * writable and executable, by those tables, as are the APIC's registers in xAPIC mode. The
 * tables have four levels and a free entry in the first one, which is used meanwhile; CR3 is
 * below 4 GiB, because 32-bit code of the start page loads it. */
typedef struct {
    uint64_t start_page;  /**< a page below 1 MiB, its number is the vector of the STARTUP */
    uint64_t memory;      /**< whole pages of WB memory from 1 MiB to 4 GiB: neither the fixed
                           *   MTRRs nor TOP_MEM2, which count elsewhere, are looked at */
    uint64_t memory_bytes;/**< at least sg_memory_bytes(cpus) */
    const uint32_t *ids;  /**< the APIC IDs of the MADT, the caller's among them, each 0 to 254 */
    uint32_t cpus;
    IpPmTimer timer;      /**< read by the calling processor only */
    void (*say)(const char *line);  /**< one whole line with its end; the calling processor only */
    void (*stop)(const char *name); /**< at most 32 characters; does not return */
} IpFixtureSmp;

/** Run all checks. Called once, on the processor that the firmware started, behind
 * ExitBootServices, in 64-bit mode at CPL 0 with interrupts off, the 8259s masked, and a GDT
 * with the selectors of ip_gdt_build(). Returns when everything has passed: the other
 * processors have been sent an INIT then, GDTR, IDTR and the GS base are the caller's again,
 * and TR names a TSS in `memory`. A failure is one line and then `stop` with its name:
 *
 * "SMP PARAMETERS", "SMP APIC OFF", "SMP TRAP" (an exception), "SMP ICR BUSY", "SMP BARRIER"
 * (a processor did not come), "SMP COMPUTE" (a wrong result between interrupts);
 * start: "SMP NOT STARTED", "SMP STARTED TWICE", "SMP STRANGER" (an ID the MADT lacks). A line
 * SMP:STARTUP:AGAIN is no failure: a processor was not there 10 ms behind its second STARTUP and got more;
 * messages: "SMP MESSAGE LOST", "SMP MESSAGE LATE" (it came when nobody sent any more), "SMP
 * MESSAGE TWICE", "SMP MESSAGE NOT HELD", "SMP NMI LOST", "SMP NMI TWICE"; a line of the first
 * two that is about one target has its IRR= and ISR=, the 32 bits with the message's vector;
 * shared memory: "SMP COUNTER", "SMP PAGE WRONG" (neither the old nor the new page), "SMP OLD
 * PAGE" (the old one, after everybody has invalidated the entry);
 * MTRRs: "SMP NO FREE MTRR" (two are needed), "SMP MTRR TYPE" (the memory is not WB), "SMP MTRR
 * VALUE" (OTHER is the MSR), "SMP MTRR MEMORY" (a wrong value beside or in the range, OTHER is
 * its page), "SMP MTRR STUCK" (a processor did not go on);
 * end: "SMP NOT RUNNING", "SMP NOT SILENT" (a processor runs on after its INIT). */
void ip_fixture_smp(const IpFixtureSmp *with);

/* ---- messages ---- */
/** Vectors. The senders of one moment have one each: the IRR holds one bit for a vector,
 * and a third request of the same one can be rejected (p. 1142). */
enum { SgTimer = 0x30, SgInvalidate = 0x31, SgFirst = 0x40, SgWindow = 0x80, SgSpurious = 0xff };

/** The low half of the ICR (p. 1136): message type in 10:8, L in 14, shorthand in 19:18.
 * Edge triggered, physical destination. Table 16-4 (p. 1138) lists each of them with a
 * destination and with all excluding self. L is set, although edge does not care: an INIT
 * without it is the de-assert of older processors. */
typedef enum { SgFixed = 0x4000, SgNmi = 0x4400, SgInit = 0x4500, SgStartup = 0x4600 } SgType;
enum { SgAllButSelf = 0xc0000 };
/** @param vector of the interrupt or the start page; 0 for NMI and for INIT, which has to
 *                have it (p. 1137). */
static inline uint32_t sg_icr(SgType type, int all, uint32_t vector)
{
    return (uint32_t)type | (all ? SgAllButSelf : 0u) | (vector & 0xff);
}
static inline uint32_t sg_windows(uint32_t cpus) { return (cpus + SgWindow - 1) / SgWindow; }
/** Does this processor send in this window? */
static inline int sg_sends(uint32_t index, uint32_t window) { return index / SgWindow == window; }
static inline uint32_t sg_slot(uint32_t index) { return index % SgWindow; }
/** The offsets of the 32 bits with this vector, bit vector % 32: of the requests that the
 * processor has not taken yet, and of those that it has not ended (pp. 1142-1143). */
static inline uint32_t sg_irr_at(uint32_t vector) { return 0x200 + (vector >> 5 << 4); }
static inline uint32_t sg_isr_at(uint32_t vector) { return 0x100 + (vector >> 5 << 4); }

/* ---- verdicts ---- */
/** An interrupt arrives exactly once. */
static inline const char *sg_fixed_verdict(uint32_t got, uint32_t want)
{
    return got == want ? 0 : got < want ? "SMP MESSAGE LOST" : "SMP MESSAGE TWICE";
}
/** Of NMIs that are under way together one at least arrives, and never more than were sent:
 * the processor holds one back while another one is handled (p. 708), not a number. */
static inline const char *sg_nmi_verdict(uint32_t got, uint32_t sent)
{
    return !got && sent ? "SMP NMI LOST" : got > sent ? "SMP NMI TWICE" : 0;
}

/* ---- memory ---- */
/** The block of a processor: its record in the first page, one page for each interrupt
 * stack, and its stack, which begins at the end. */
enum { SgCpuBytes = 0x8000, SgIstBytes = 0x1000 };
/** The IDT, the blocks, the shared pages, and then the regions: aligned pieces of 2 MiB, so
 * that each can be one leaf of a nested map until an MTRR cuts it. */
static inline uint64_t sg_cpu_at(uint64_t memory, uint32_t index) { return memory + 0x1000 + (uint64_t)index * SgCpuBytes; }
/** Three tables that lead to the window, and the two pages that it shows in turn. */
enum { SgSharedPages = 5 };
/** Region 0 is for the split with one writer. Of the others the first SgFresh rounds with two
 * writers take a new pair each, because a leaf can be split only once. */
enum { SgRegionBytes = 0x200000, SgFresh = 4, SgRegions = 1 + 2 * SgFresh };
static inline uint64_t sg_region_at(uint64_t memory, uint32_t cpus, uint32_t region)
{
    const uint64_t behind = sg_cpu_at(memory, cpus) + SgSharedPages * 0x1000;
    return ((behind + SgRegionBytes - 1) & ~(uint64_t)(SgRegionBytes - 1)) + (uint64_t)region * SgRegionBytes;
}
/** Enough at any address. */
static inline uint64_t sg_memory_bytes(uint32_t cpus)
{
    return sg_cpu_at(0, cpus) + SgSharedPages * 0x1000 + (uint64_t)(SgRegions + 1) * SgRegionBytes;
}

/* ---- MTRRs ---- */
/** The page of a region that gets another type; the pages before and behind it keep theirs. */
enum { SgBorder = 0x101000 };
/** The values of a variable pair that make this page WT inside WB memory. WT, because both
 * types are cached, and the other processors go on using the page as WB, against p. 691:
 * with UC they could disagree about it. A range is a power of two, at least 4 KiB and
 * aligned to its size (p. 687).
 * @param which 0 the first free pair, 1 the second one.
 * @return NULL or the name of a stop. */
static inline const char *sg_mtrr_choose(const StockMtrr *m, uint64_t region, uint32_t which, uint32_t *pair,
                                         uint64_t *base, uint64_t *mask)
{
    uint32_t i = 0;
    for (; i < m->count; ++i) if (!(m->mask[i] & 0x800) && !which--) break;
    if (i >= m->count) return "SMP NO FREE MTRR";
    if (stock_mtrr_type(m, region) != StockMtrrWb || !stock_mtrr_uniform(m, region, SgRegionBytes)) return "SMP MTRR TYPE";
    *pair = i;
    *base = (region + SgBorder) | StockMtrrWt;
    *mask = stock_mtrr_field(m) | 0x800;
    return 0;
}

/** The index of each processor by its APIC ID, 0 for the caller and then in the order of
 * the MADT; FFh for an ID that is not there.
 * @return 0 if `own` is missing, an ID is there twice or is above 254. */
static inline int sg_number(const uint32_t *ids, uint32_t cpus, uint32_t own, uint8_t index[256], uint8_t id[256])
{
    uint32_t next = 1;
    int found = 0;
    for (volatile uint32_t i = 0; i < 256; ++i) index[i] = 0xff;
    if (!cpus || cpus > 255) return 0;
    for (uint32_t i = 0; i < cpus; ++i) {
        if (ids[i] > 254 || index[ids[i]] != 0xff) return 0;
        const uint32_t n = ids[i] == own ? 0 : next++;
        if (n == cpus) return 0;
        found |= !n;
        index[ids[i]] = (uint8_t)n;
        id[n] = (uint8_t)ids[i];
    }
    return found;
}

/* ---- text ---- */
typedef struct { uint32_t used; char text[252]; } SgLine;
/** What does not fit is left out; the end of the line always fits. */
static inline void sg_text(SgLine *l, const char *text)
{
    while (*text && l->used < sizeof l->text - 3) l->text[l->used++] = *text++;
    l->text[l->used] = 0;
}
static inline void sg_field(SgLine *l, const char *name, uint64_t value)
{
    char digits[17];
    for (unsigned i = 0; i < 16; ++i) digits[i] = "0123456789ABCDEF"[value >> (60 - 4 * i) & 15];
    digits[16] = 0;
    sg_text(l, name);
    sg_text(l, digits);
}
static inline const char *sg_end(SgLine *l)
{
    l->text[l->used++] = '\r';
    l->text[l->used++] = '\n';
    l->text[l->used] = 0;
    return l->text;
}
#endif
