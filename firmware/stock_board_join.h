/** @file What a board with several vCPUs shares between its processors, and how
 * the vCPUs get their numbers.
 *
 * One static record per board, in images with HV_STOCK_SMP = 2 only: tables
 * indexed by the vCPU number k for up to STOCK_BOARD_VCPU_MAX vCPUs (about
 * 50 KiB), because the run loop starts where no EFI call can allocate. vCPU
 * numbers have no gaps; processor slots do (a processor that was refused or
 * stayed silent keeps its slot), and only `slot_of` connects the two. vCPU 0
 * is the first processor, slot 0.
 *
 * Order of use, on the first processor before any other leaves bring-up:
 * stock_board_join_number(), then for every k the vCPU's cold call and
 * stock_board_join_vcpu(), then stock_board_cold() with `record` and the
 * count, then stock_vcpu_ready() for every k, then stock_board_share(), which
 * puts this record into StockBoard.smp. It comes after stock_board_cold(),
 * which clears the board. Afterwards the pointers here do not change.
 *
 * Include after stock_vcpu.h's requirements, like stock_vcpu.h. */
#ifndef HV_STOCK_BOARD_JOIN_H
#define HV_STOCK_BOARD_JOIN_H
#include "stock_vcpu.h"
#include "stock_vcpu_start.h"
#include "stock_vcpu_wait.h"
#include "stock_npt_world.h"
#include "stock_ioapic_route.h"
#include "stock_acpi.h" /* STOCK_ACPI_VCPU_MAX */

/** Most vCPUs of one board: the guest's ACPI tables need one 8-bit APIC ID for
 * the I/O APIC that is neither a vCPU's nor the broadcast (stock_acpi.h). */
#define STOCK_BOARD_VCPU_MAX STOCK_ACPI_VCPU_MAX

typedef struct StockBoardSmp {
    uint32_t count;                               /**< vCPUs of the board */
    uint32_t slot_of[STOCK_BOARD_VCPU_MAX];       /**< processor slot of vCPU k */
    StockVcpu *vcpu[STOCK_BOARD_VCPU_MAX];
    StockCpu *cpu[STOCK_BOARD_VCPU_MAX];          /**< the processor that runs vCPU k */
    StockSmpIpiVcpu record[STOCK_BOARD_VCPU_MAX]; /**< the router's records (StockBoard.router) */
    StockVcpuWaitView view[STOCK_BOARD_VCPU_MAX];
    StockNptWorldVcpu world_vcpu[STOCK_BOARD_VCPU_MAX];
    StockKickIpi ipi[STOCK_BOARD_VCPU_MAX];       /**< the NMI message to the processor of vCPU k.
                                                   * One entry per target: every processor's local
                                                   * APIC has the first one's mode and base */
    StockKickOps ops;                             /**< ready and send of that message */
    uint64_t apic_base;                           /**< MSR 1Bh of the first processor, for
                                                   * stock_board_join_apic(). Written before any
                                                   * other processor is released */
    StockVcpuWaitBoard wait;                      /**< written inside the board lock */
    StockNptWorld world;
    volatile uint32_t editor;                     /**< world.editor */
    StockSmpShoot shoot;                          /**< world.shoot */
    uint32_t changed_by;                          /**< the vCPU that last moved world.shoot; written with
                                                   * it. No meaning while the epoch is 0 */
#if HV_DBG_BOOT
    uint8_t drop_lines[StockIpiVerdictCount];     /**< lines printed for dropped messages, by verdict
                                                   * (stock_board_message). Cold: zero, the storage's */
    uint8_t route_lines[StockIoapicVerdictCount]; /**< the same for device interrupts
                                                   * (stock_board_interrupt) */
#endif
#if HV_WITH_EXIT_PROFILE
    StockXprofTimeline *timeline[STOCK_BOARD_VCPU_MAX]; /**< for STOCK_XPROF_BOARD */
#endif
} StockBoardSmp;

/** Number the vCPUs: 0 is slot 0, then one per bindable slot in slot order.
 * Also gives the board's words their cold values.
 * @param slots    processor slots in use, slot 0 included; 0 or 1 gives one
 *                 vCPU.
 * @param bindable whether slot 1 and up may run a vCPU (stock_smp_bindable()).
 * @return NULL with `count` and `slot_of` set; "ACPI VCPU COUNT" when more than
 *         STOCK_BOARD_VCPU_MAX vCPUs would be needed: no processor is left out
 *         silently, and `count` stays 0. */
static inline const char *stock_board_join_number(StockBoardSmp *smp, uint32_t slots,
                                                  int (*bindable)(void *ctx, uint32_t slot), void *ctx)
{
    uint32_t n=1;
    smp->count=0;
    smp->slot_of[0]=0;
    for (uint32_t s=1;s<slots;++s) {
        if (!bindable(ctx,s)) continue;
        if (n==STOCK_BOARD_VCPU_MAX) return "ACPI VCPU COUNT";
        smp->slot_of[n++]=s;
    }
    smp->count=n;
    smp->ops.ready=stock_kick_ipi_ready;
    smp->ops.send=stock_kick_send_nmi;
    smp->editor=0;
    smp->shoot.epoch=0;
    smp->wait.vcpu=smp->view;
    smp->wait.count=n;
    smp->wait.timekeeper=STOCK_VCPU_WAIT_NOBODY;
    smp->world.vcpu=smp->world_vcpu;
    smp->world.count=n;
    smp->world.editor=&smp->editor;
    smp->world.shoot=&smp->shoot;
    return NULL;
}

/** The control area of the VMCB of a vCPU other than vCPU 0: a copy of vCPU
 * 0's finished one (intercepts, permission map addresses, ASID, nested root,
 * V_INTR_MASKING), with the TLB flush of the first entry requested here. The
 * state-save area is stock_vcpu_cold_waiting()'s, which is called afterwards.
 * Who guarantees what: this call guarantees the first entry's flush, also
 * when vCPU 0's own request has been cleared; the permission maps the copied
 * addresses name are the board's one pair, filled for vCPU 0 by
 * stock_cpu_controls() and not written again.
 * @param vmcb  the VMCB page of the other vCPU; nothing of its control area
 *              survives.
 * @param first vCPU 0's VMCB page, after every change made to it before its
 *              first entry. */
static inline void stock_board_join_vmcb(UINT8 *vmcb, const UINT8 *first)
{
    for (unsigned i=0;i<Es;++i) ((volatile UINT8 *)vmcb)[i]=first[i];
    FIELD(UINT8,TlbControl)=StockTlbAll; /* the processor may hold translations of its probe under this ASID */
}

/** The bits of MSR 1Bh that say how a processor's local APIC is reached: AE
 * (bit 11), EXTD (bit 10, x2APIC mode) and the base address (bits 51:12). Not
 * BSC (bit 8), which only the boot core has set. AMD APM vol. 2 (24593 Rev.
 * 3.46) §16.3.1 Figure 16-2, physical p. 1124. */
#define STOCK_BOARD_APIC_ROW UINT64_C(0x000ffffffffffc00)

/** Whether the calling processor's local APIC is reached as the first one's.
 * The tables hold one NMI message per target (StockBoardSmp.ipi), written for
 * the first processor's mode and register page, and every processor sends with
 * it. In x2APIC mode the register page is disabled, and outside it the MSR form
 * is #GP (APM vol. 2 §16.11, physical p. 1151). A processor can differ: it
 * arrives as the firmware left it, since INIT changes neither the base address
 * (physical p. 1124) nor AE and EXTD (§16.10, physical p. 1151).
 * @param first MSR 1Bh of the first processor.
 * @param own   MSR 1Bh of the calling processor.
 * @return NULL, or the board stop "APIC MODE ROW". Pure. */
static inline const char *stock_board_join_apic(uint64_t first, uint64_t own)
{
    return (first^own)&STOCK_BOARD_APIC_ROW ? "APIC MODE ROW" : NULL;
}

/** Enter vCPU k into the tables.
 * @param v       cold from stock_vcpu_cold_first() (k = 0) or
 *                stock_vcpu_cold_waiting(); its flush record becomes "never",
 *                so that its first entry flushes.
 * @param cpu     the processor that runs it, pages already bound; its kick
 *                accounting becomes cold.
 * @param apic_id that processor's APIC ID.
 * @param mmio    the first processor's local APIC register page, NULL in
 *                x2APIC mode.
 * @param clock   reference counter in 100 ns units, for the wait on a busy
 *                ICR. */
static inline void stock_board_join_vcpu(StockBoardSmp *smp, uint32_t k, StockVcpu *v, StockCpu *cpu,
                                         uint32_t apic_id, volatile uint32_t *mmio, uint64_t (*clock)(void *ctx))
{
    smp->vcpu[k]=v;
    smp->cpu[k]=cpu;
    cpu->slot=smp->slot_of[k];
    cpu->kick.pending=0; cpu->kick.sent=0; cpu->kick.taken=0; cpu->kick.taken_seen=0;
    cpu->kick_blocked=0;
    v->flush_seen=STOCK_SMP_SHOOT_NEVER;
    StockVcpuWaitView *view=&smp->view[k];
    view->words=&v->words; view->ipi=&smp->record[k]; view->events=&v->events; view->vmcb=v->vmcb;
    view->halted=&v->halted; view->deadline_ns=&v->deadline_ns;
    smp->ipi[k].mmio=mmio; smp->ipi[k].apic_id=apic_id; smp->ipi[k].clock=clock; smp->ipi[k].clock_ctx=0;
    smp->world_vcpu[k].words=&v->words; smp->world_vcpu[k].kick=&cpu->kick; smp->world_vcpu[k].ipi=&smp->ipi[k];
#if HV_WITH_EXIT_PROFILE
    smp->timeline[k]=&v->xprof;
#endif
}
#endif
