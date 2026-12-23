/** @file Ordinary diskless stock OVMF on one nested AMD BSP (#363).
 * Guest code runs through SVM, not the reset tracer. A stop describes the
 * last hardware exit or a named L1 refusal; neither is a boot verdict. */
#ifndef HV_STOCK_UEFI_H
#define HV_STOCK_UEFI_H
#include "hv_config.h"
#include "w01_flash.h"
#include "w01_cold.h"
#include "stock_flash_xip.h"
#include "stock_shadow_seal.h"
#include "stock_port_exit.h"
#include "stock_mmio_exit.h"
#include "stock_switch.h"
 #include "stock_cpu_exit.h"
#include "stock_event_int1.h"
 #include "stock_hypercall.h"
 #include "stock_pei_pins.h"
#include "stock_pei_fetch.h"
#include "stock_dxe_admit.h"
#include "stock_pei_admit.h"
#include "stock_pe_store.h"
#include "stock_flash_noop.h"
#if defined(HV_EVENT_FIXTURE) || HV_TSC_PROBE || HV_FEXIT_EVENTS
#include "event_fixture.h" /* opt-in guest for this board; see run_standalone_l2 */
#endif
#if HV_FAULT_CLOCK
#include "stock_clock_fault.h" /* clock-fault image only; see stock_handle_rdtsc */
#endif
#include "stock_vcpu.h"

static void stock_observe(const char *label, UINT64 value);
#if defined(HV_STOCK_UEFI)
static void stock_uart(const char *s);
static void stock_uart_hex(UINT64 v);
#if defined(HV_STANDALONE_L2)
static void stock_ramfb_bind(StockPeiPorts *board);
static void stock_scanout(uint64_t now_ns);
#endif
#endif

/* Microsoft Hypervisor TLFS: Hv#1 partition reference counter, ticks of
 * 100 ns. Check AccessPartitionReferenceCounter BEFORE accessing its MSR.
 * Take one sample per exit, shared by all board devices for that stop. */
static BOOLEAN stock_ref_clock_available(void)
{
    int r[4]; __cpuid(r,0x40000000);
    if ((UINT32)r[0]<0x40000003) return FALSE;
    __cpuid(r,0x40000001); if ((UINT32)r[0]!=0x31237648u) return FALSE;
    __cpuid(r,0x40000003); return (r[0]&2)!=0;
}
static uint64_t stock_elapsed_ns(void *context)
{
    const StockBoard *board=context;
    return (board->last_clock-board->start_clock)*100;
}
#if HV_TSC_PROBE
#include "stock_tsc_probe.h" /* tsc-probe image only */
/* tsc_probe_guest.asm: the blob and its IDT gate table, data for event_fixture_cold. */
extern const UINT8 TscStart[], TscEnd[];
extern const EventFixtureGate TscGates[], TscGatesEnd[];
#endif
#if HV_FEXIT_EVENTS
#include "fexit_fixture.h" /* fexit-events images only */
/* fexit_guest.asm: the blob and its IDT gate table, data for event_fixture_cold. */
extern const UINT8 FxStart[], FxEnd[];
extern const EventFixtureGate FxGates[], FxGatesEnd[];
#endif
#include "stock_smp.h" /* HOOK: per-processor bring-up; empty unless HV_STOCK_SMP */

#if HV_FORCED_EXIT
/* The run loop's STI and CLI: without this the debug image's /O1 calls them as
 * library functions that do not exist here. */
#pragma intrinsic(_disable,_enable)
/* stock_forced_exit.asm: the gate targets, and the window in which L1 takes
 * what its local APIC holds pending. */
extern const UINT64 StockDlGateTargets[];
extern void StockDlWindow(StockFexitCounts *counts);

static void stock_fexit_kv(const char *key, UINT64 value) { stock_uart(key); stock_uart_hex(value); }

/** Called by a gate of stock_forced_exit.asm whose interrupted RIP is not in
 * the window, at most once in the life of the image. One line, behind a line
 * break of its own because the event may have cut another line:
 *   HV:FEXIT:GATE:VECTOR=<vector>:RIP=<interrupted RIP in L1>:W0=<address of
 *   StockDlW0 in the running image>
 * W0 turns RIP into a place: RIP - W0 + the link map's address of StockDlW0
 * is the address of the interrupted code in that map.
 * The gate halts the processor when this returns. Runs on the interrupted
 * stack with IF = 0, possibly with the guest's FS and GS loaded: nothing here
 * uses them. */
void StockFexitGateReport(UINT64 vector, UINT64 rip, UINT64 window)
{
    stock_uart("\r\n");
    stock_fexit_kv("HV:FEXIT:GATE:VECTOR=",vector); stock_fexit_kv(":RIP=",rip); stock_fexit_kv(":W0=",window); stock_uart("\r\n");
}

/** The line that goes with the stop HOST VECTOR, if a gate counted a vector
 * of class F that is neither the timer's nor the spurious one:
 *   HV:FEXIT:STRAY:VECTOR=<the last such vector> */
static void stock_fexit_stray(const StockFexit *s)
{
    if (!s->counts.stray) return;
    stock_fexit_kv("HV:FEXIT:STRAY:VECTOR=",(UINT64)s->counts.vector); stock_uart("\r\n");
}

/** stock_fexit_setup, which prints HV:FEXIT:SETUP:APIC, :VMCR and :TEST
 * before three of its steps, then either the one line
 *   HV:FEXIT:ON:X2=<x2APIC mode>:VECTOR=<timer vector>:RLO=<rate>:RHI=<rate>
 *   :PASSES=<window passes of the self-test>:TIME=<ns from arming its
 *   one-shot of STOCK_FEXIT_TEST_NS until it was taken>
 * (rates in counts per 100 ns, 32.32 fixed point) or, on a refusal, the
 * teardown and the stop name. If the self-test had begun, one line tells how
 * far it came:
 *   HV:FEXIT:TEST:PASSES=<window passes>:TIME=<ns from arming to giving up>
 *   :COUNT=<last current count read>
 * HOST TIMER with COUNT not 0 and PASSES 0: the count did not run down. With
 * COUNT 0 and PASSES above 0: it did, and the interrupt did not come.
 * @param s   cold state of the calling processor. The other parameters are
 *            those of stock_fexit_setup; `x2` is only printed. */
static const char *stock_fexit_start(StockFexit *s, const StockFexitOps *ops, UINT8 *idt, const UINT64 *targets, int x2)
{
    const char *stop=stock_fexit_setup(s,ops,idt,targets);
    if (stop) {
        if (s->tested) {
            stock_fexit_kv("HV:FEXIT:TEST:PASSES=",s->passes); stock_fexit_kv(":TIME=",s->test_units*100u);
            stock_fexit_kv(":COUNT=",s->test_count); stock_uart("\r\n");
        }
        stock_fexit_stray(s); stock_fexit_teardown(s); return stop;
    }
    stock_fexit_kv("HV:FEXIT:ON:X2=",(UINT64)x2); stock_fexit_kv(":VECTOR=",StockFexitTimerVector);
    stock_fexit_kv(":RLO=",s->rate.lo); stock_fexit_kv(":RHI=",s->rate.hi);
    stock_fexit_kv(":PASSES=",s->passes); stock_fexit_kv(":TIME=",s->test_units*100u); stock_uart("\r\n");
    return NULL;
}

/** The lines of a run so far. First the INTR exits it kept, at most
 * StockFexitRecords, one line each:
 *   HV:FEXIT:N=<exit>:RIP=<guest RIP>:D=<armed deadline, board ns>
 *   :LATE=<ns past it>:EARLY=<ns before it>
 * (D, LATE and EARLY are 0 when nothing was armed or the vector taken was
 * not the timer's). Then as many of the exits stock_fexit_same_rip() counted,
 * which are no errors by themselves:
 *   HV:FEXIT:SAMERIP=<number>:EVENT=<EVENTINJ>:RIP=<guest RIP>
 * Then
 *   HV:FEXIT:TOTAL:EXITS=<INTR exits>:ARMS=<initial counts written>
 *   :EARLY=<interrupts before their deadline>:STALE=<with nothing armed>
 *   :MAXLATE=<largest lateness at the clock sample of any exit, ns>
 *   :SAMERIP=<how many stock_fexit_same_rip() counted>
 *   :LOST=<timer interrupts that never came>:WAITS=<how often the board
 *   waited to find out, stock_fexit_lost()>:TIME=<board time, ns>
 * They can come more than once in a run (stock_fexit_snapshot): the last
 * HV:FEXIT:TOTAL is the one that counts, and two of them give a rate.
 * @param now_ns the board's time, 0 if its clock was never started. */
static void stock_fexit_lines(const StockFexit *s, UINT64 now_ns)
{
    for (UINT64 i=0;i<s->exits && i<StockFexitRecords;++i) {
        const StockFexitRecord *r=&s->first[i];
        stock_fexit_kv("HV:FEXIT:N=",i+1); stock_fexit_kv(":RIP=",r->rip); stock_fexit_kv(":D=",r->hit.deadline);
        stock_fexit_kv(":LATE=",r->hit.late); stock_fexit_kv(":EARLY=",r->hit.early); stock_uart("\r\n");
    }
    for (UINT64 i=0;i<s->samerip && i<StockFexitRecords;++i) {
        stock_fexit_kv("HV:FEXIT:SAMERIP=",i+1); stock_fexit_kv(":EVENT=",s->same[i].event);
        stock_fexit_kv(":RIP=",s->same[i].rip); stock_uart("\r\n");
    }
    stock_fexit_kv("HV:FEXIT:TOTAL:EXITS=",s->exits); stock_fexit_kv(":ARMS=",s->arms);
    stock_fexit_kv(":EARLY=",s->early); stock_fexit_kv(":STALE=",s->stale);
    stock_fexit_kv(":MAXLATE=",s->maxlate); stock_fexit_kv(":SAMERIP=",s->samerip);
    stock_fexit_kv(":LOST=",s->lost); stock_fexit_kv(":WAITS=",s->waits); stock_fexit_kv(":TIME=",now_ns); stock_uart("\r\n");
}

/** The lines of a run that goes on, because its end may never print them: a
 * machine that is reset or powered off from outside returns from nothing.
 * At most StockFexitSnapshots times in a run. The guest waits for the serial
 * port meanwhile; that time is kept out of its lateness.
 * @param epoch the reference counter's value at board time 0. */
static void stock_fexit_snapshot(StockFexit *s, UINT64 epoch)
{
    if (!s->installed || s->snapshots>=StockFexitSnapshots) return;
    ++s->snapshots;
    const UINT64 from=s->ops->clock(s->ops->context);
    stock_fexit_lines(s,(from-epoch)*100u);
    stock_fexit_printed(s,(from-epoch)*100u,(s->ops->clock(s->ops->context)-epoch)*100u);
}

/** An exit that stock_fexit_unreturned() names, printed at once, because a
 * guest that lost the event may hang and never bring the lines of the run:
 *   HV:FEXIT:SAMERIP:NOW=<1 or 2>:EVENT=<EVENTINJ>:RIP=<guest RIP>
 * At most StockFexitNows times in a run. It ends nothing and injects nothing.
 * Call it before the exit's clock sample: the time of the print is kept out
 * of the lateness, as in stock_fexit_snapshot(). */
static void stock_fexit_now(StockFexit *s, UINT64 event, UINT64 rip, UINT64 epoch)
{
    if (s->nows>=StockFexitNows) return;
    const UINT64 from=s->ops->clock(s->ops->context);
    stock_fexit_kv("HV:FEXIT:SAMERIP:NOW=",++s->nows); stock_fexit_kv(":EVENT=",event);
    stock_fexit_kv(":RIP=",rip); stock_uart("\r\n");
    stock_fexit_printed(s,(from-epoch)*100u,(s->ops->clock(s->ops->context)-epoch)*100u);
}

/** An exit at which stock_fexit_lost() has just counted a timer interrupt that
 * never came, printed at once, because the run may end without its lines:
 *   HV:FEXIT:LOST:NOW=<1 or 2>:D=<armed deadline, board ns>:T=<board time of
 *   the exit, ns>:EXIT=<EXITCODE>:RIP=<guest RIP>
 * At most StockFexitNows times in a run. It ends nothing. The time of the
 * print is kept out of the lateness, as in stock_fexit_snapshot(). */
static void stock_fexit_lost_now(StockFexit *s, UINT64 deadline, UINT64 now_ns, UINT64 exitcode, UINT64 rip, UINT64 epoch)
{
    if (s->lost>StockFexitNows) return;
    const UINT64 from=s->ops->clock(s->ops->context);
    stock_fexit_kv("HV:FEXIT:LOST:NOW=",s->lost); stock_fexit_kv(":D=",deadline); stock_fexit_kv(":T=",now_ns);
    stock_fexit_kv(":EXIT=",exitcode); stock_fexit_kv(":RIP=",rip); stock_uart("\r\n");
    stock_fexit_printed(s,(from-epoch)*100u,(s->ops->clock(s->ops->context)-epoch)*100u);
}

/** The end of a run that stock_fexit_start() accepted: its lines and the
 * teardown. Nothing for a run that was not started. GIF = 0, RFLAGS.IF = 0.
 * Every stop that stock_run_vcpu() returns gets here. These ends do not, and
 * leave only the snapshots printed before them: fail() inside a run
 * (OBSERVATION LIMIT), a fault or a gate that halts L1, a guest that never
 * exits again, and a machine that is reset or powered off from outside. */
static void stock_fexit_end(StockFexit *s, UINT64 epoch) /* epoch 0: the board refused before its clock started */
{
    if (!s->installed) return;
    stock_fexit_lines(s,epoch ? (s->ops->clock(s->ops->context)-epoch)*100u : 0);
    stock_fexit_teardown(s);
}

/** The processor's own local APIC: the xAPIC register page, or null in
 * x2APIC mode, where the registers are MSRs 800h + offset/16 (APM vol. 2
 * §16.11.1, physical p. 1151). Registers are accessed as naturally aligned
 * doublewords (p. 1125). */
typedef struct { volatile UINT32 *mmio; } StockFexitApic;
static StockFexitApic stock_fexit_apic;
static uint32_t stock_fexit_read(void *context, unsigned offset)
{
    const StockFexitApic *a=context;
    return a->mmio ? a->mmio[offset/4] : (UINT32)__readmsr(0x800u+(offset>>4));
}
static void stock_fexit_write(void *context, unsigned offset, uint32_t value)
{
    const StockFexitApic *a=context;
    if (a->mmio) a->mmio[offset/4]=value;
    else __writemsr(0x800u+(offset>>4),value);
}
static uint64_t stock_fexit_clock(void *context) { (void)context; return __readmsr(0x40000020); }
static uint8_t stock_fexit_in8(void *context, uint16_t port) { (void)context; return __inbyte(port); }
static void stock_fexit_out8(void *context, uint16_t port, uint8_t value) { (void)context; __outbyte(port,value); }
static uint64_t stock_fexit_vm_cr_read(void *context) { (void)context; return __readmsr(MSR_VM_CR); }
static void stock_fexit_vm_cr_write(void *context, uint64_t value) { (void)context; __writemsr(MSR_VM_CR,value); }
static void stock_fexit_window(void *context, StockFexitCounts *counts) { (void)context; StockDlWindow(counts); }
static void stock_fexit_mark(void *context, const char *line) { (void)context; stock_uart(line); }
static const StockFexitOps stock_fexit_host_ops={
    &stock_fexit_apic, stock_fexit_read, stock_fexit_write, stock_fexit_clock, stock_fexit_in8, stock_fexit_out8,
    stock_fexit_vm_cr_read, stock_fexit_vm_cr_write, stock_fexit_window, stock_fexit_mark
};

/** Table reader of stock_fexit_apic_mode: L1 reads a paging-structure page
 * through its own identity mapping, as stock_smp.h does. */
static uint64_t stock_fexit_table_read(void *context, uint64_t table_pa, unsigned index)
{
    (void)context;
    return ((const volatile UINT64 *)(UINTN)table_pa)[index];
}

/** Start the forced exit on the calling processor: find its APIC mode and
 * L1's IDT (SIDT), then stock_fexit_start. Preconditions: L1 on its private
 * IDT and page tables, GIF = 0, RFLAGS.IF = 0, the reference counter
 * present. Takes tens of milliseconds (the rate measurement).
 * @return NULL, or the stop name. */
static const char *stock_fexit_host_start(StockFexit *s)
{
    int r[4]; __cpuid(r,(int)0x80000008u); /* EAX 7:0: physical address bits */
    int x2=0; uint64_t base=0;
    const char *stop=stock_fexit_apic_mode(__readmsr(STOCK_SMP_APIC_BASE_MSR),stock_fexit_table_read,NULL,
        __readcr3(),__readcr4(),__readmsr(MSR_EFER),
        stock_smp_host_table_limit((UINT32)r[0]&0xffu,STOCK_IDENTITY_LIMIT),&x2,&base);
    if (stop) return stop;
    stock_fexit_apic.mmio=x2 ? NULL : (volatile UINT32 *)(UINTN)base;
    UINT8 idtr[10]; UINT64 idt=0;
    __sidt(idtr);
    __movsb((UINT8 *)&idt,idtr+2,sizeof(idt)); /* the base behind the 16-bit limit */
    return stock_fexit_start(s,&stock_fexit_host_ops,(UINT8 *)(UINTN)idt,StockDlGateTargets,x2);
}
#endif

#ifdef HV_OUTER_NVME
/** The board's block callback (stock_ahci.h: StockDiskRw) over onvme_buf_rw:
 * a failure with the lost state set is StockDiskLost, any other one
 * StockDiskError. */
static StockDiskResult stock_disk_rw(BOOLEAN write, uint64_t lba, uint32_t sectors, uint8_t *buf)
{
    if (onvme_buf_rw(write,lba,sectors,buf)) return StockDiskOk;
    return onvme_lost ? StockDiskLost : StockDiskError;
}
/** One serial line for a record of outer_nvme.h; @p head ends in "W=". */
static void stock_disk_line(const char *head, const OnvmeIoRecord *r)
{
    stock_uart(head); stock_uart(r->write?"1":"0");
    stock_uart(":LBA="); stock_uart_hex(r->lba);
    stock_uart(":N="); stock_uart_hex(r->sectors);
    stock_uart(":MS="); stock_uart_hex(r->ms);
    stock_uart("\r\n");
}
/** Print what the disk backend recorded; neither line is ever switched off.
 *   HV:NVME:SLOW:W=<0|1>:LBA=<hex>:N=<hex>:MS=<hex>  a command that
 *   completed after 1 s or longer, the first four of a run;
 *   HV:NVME:LOST:W=<0|1>:LBA=<hex>:N=<hex>:MS=<hex>  a command whose
 *   completion was not seen.
 * W=1 is a write; LBA, N (sectors) and MS (milliseconds) are 16 hexadecimal
 * digits each.
 * @return "DISK TIMEOUT" when a command was lost: the run ends and the guest
 *         does not execute again, so it never sees that command finish or
 *         fail. NULL otherwise. */
static const char *stock_disk_report(void)
{
    static UINT32 printed;
    while (printed<onvme_slow_count) stock_disk_line("HV:NVME:SLOW:W=",&onvme_slow_io[printed++]);
    if (!onvme_lost) return NULL;
    stock_disk_line("HV:NVME:LOST:W=",&onvme_lost_io);
    return "DISK TIMEOUT";
}
#endif

/* Never interpret a guest-supplied address as a host pointer, or a generic
 * NPF as a code fault. A final fetch can report a page-granular GPA. Resolve
 * the current guest RIP separately before consulting the pinned page set. */
static const char *stock_page_exit(UINT8 *vmcb, StockVcpu *v, StockBoard *board, UINT64 *frame)
{
    StockArena *const arena=board->arena;
    { BOOLEAN done; const char *stop=stock_npf_gate(vmcb,arena,&v->npf_retry,&done); if (done) return stop; } /* stock_npt_ownership.h */
    if (stock_mmio_mov_exit(vmcb,arena,&board->ports,&v->apic,frame,board->features,&v->mmio,&v->events)) {
#ifdef HV_OUTER_NVME
        return stock_disk_report(); /* guest disk commands run inside this exit */
#else
        return NULL;
#endif
    }
    if (stock_shadow_write_stop(vmcb,arena)) return "SEALED SHADOW WRITE";
    UINT64 info=FIELD(UINT64,Info1)&~4ull, fault=FIELD(UINT64,Info2);
    if (info==((1ull<<32)|0x3) && stock_dxe_data_copy_write(vmcb,arena,&v->lazy)) return NULL;
    if (info==((1ull<<32)|0x3) && stock_lazy_write_page(vmcb,arena,&v->lazy)) return NULL;
    if (info==((1ull<<32)|0x3) && stock_flash_noop_write(vmcb,arena,frame,board->features,&v->events)) return NULL;
    if (info==((1ull<<32)|0x3) && stock_pe_store_exit(vmcb,arena,frame,&v->events)) return NULL;
    if (fault>=Q35_PC_HOLE_START && fault<Q35_PC_HOLE_END) {
        /* Late OS runtime may probe the legacy VGA/ROM hole. Back the page
         * with its private RAM frame (zero-filled by the board owner). */
        UINT64 page=fault&~0xfffull;
        UINT64 *hpt=w01_table(arena,W01PtRam);
        if (hpt && !(hpt[(page>>12)&511]&1)) {
            hpt[(page>>12)&511]=(stock_ram.backing_pa+page)|W01_NX|7ull;
            FIELD(UINT8,TlbControl)=1;
            return NULL;
        }
    }
    if (fault>=W01PeiFvGpa && fault<W01PeiFvGpa+W01PeiFvBytes && FIELD(UINT64,Rip)<0x100000000ull) {
        const char *stop=stock_peifv_fault(vmcb,arena,stock_pei_exec_pins,sizeof(stock_pei_exec_pins)/sizeof(stock_pei_exec_pins[0]));
        if (!stop && !board->pei_fault) {
            board->pei_fault=fault;
            stock_observe("FV FAULT GPA",fault); stock_observe("FV FETCH RIP",FIELD(UINT64,Rip));
        }
        return stop;
    }
    if (info==((1ull<<32)|0x11) && stock_seal_shadow(vmcb,arena)) {
        const UINT64 *seal=w01_table(arena,StockShadowInfo);
        stock_observe("SHADOW BASE ",seal[0]); stock_observe("HOB GPA ",seal[1]); stock_observe("HOB BYTES ",seal[2]);
        stock_observe("MEM TOP ",seal[3]); stock_observe("FREE TOP ",seal[4]);
        return NULL;
    }
    if (info==((1ull<<32)|0x11)) {
        BOOLEAN restored_fault=FALSE;
        if (!stock_dxe_restore_deferred(vmcb,arena,fault,&restored_fault)) return "DEFERRED RESTORE FAIL";
        if (restored_fault) return NULL;
    }
    if (info==((1ull<<32)|0x11)) {
        UINT64 ep=fault&~0xfffull;
        int handler=0;
        if (stock_activate_pei(vmcb,arena)) handler=1;
        else if (stock_dxe_window_ok(ep&~0x1fffffull) && stock_activate_dxe(vmcb,arena)) handler=2;
        else {
            BOOLEAN ex=stock_lazy_exec_page(vmcb,arena,&v->lazy);
            if (ex) handler=3;
            else HV_LOG_NPT( if ((fault & ~0x1fffffull)==0x3a00000ull) {
                stock_uart("HV:LAZYFAIL:GPA="); stock_uart_hex(fault); stock_uart(":RIP="); stock_uart_hex(FIELD(UINT64,Rip)); stock_uart(":CUR="); stock_uart_hex(v->lazy.dbg_cur); stock_uart(":NEW="); stock_uart_hex(v->lazy.dbg_new); stock_uart(":TI="); stock_uart_hex(v->lazy.dbg_ti); stock_uart(":PDE="); stock_uart_hex(v->lazy.dbg_pde); stock_uart(":ST="); stock_uart_hex(v->lazy.stage); stock_uart("\r\n");
            } );
        }
        if (handler) {
            if (ep==v->last_ep) {
                ++v->rep;
                if (v->rep<=5 || v->rep==100 || v->rep==1000) {
                    stock_uart("HV:REPEXE:P="); stock_uart_hex(ep); stock_uart(":H="); stock_uart_hex(handler);
                    stock_uart(":RIP="); stock_uart_hex(FIELD(UINT64,Rip));
                    stock_uart(":CUR="); stock_uart_hex(v->lazy.dbg_cur); stock_uart(":NEW="); stock_uart_hex(v->lazy.dbg_new);
                    stock_uart(":TI="); stock_uart_hex(v->lazy.dbg_ti); stock_uart(":PDE="); stock_uart_hex(v->lazy.dbg_pde);
                    stock_uart(":LW="); stock_uart_hex(v->lazy.write_last_page); stock_uart("\r\n");
                }
            } else { v->last_ep=ep; v->rep=0; }
            return NULL;
        }
    }
    stock_uart("HV:NPF:GPA="); stock_uart_hex(fault);
    stock_uart(":RIP="); stock_uart_hex(FIELD(UINT64,Rip));
    stock_uart(":INFO="); stock_uart_hex(info);
    if (frame) { stock_uart(":RAX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,0)); stock_uart(":RBX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,3)); stock_uart(":CR3="); stock_uart_hex(FIELD(UINT64,Cr3)); stock_uart(":RCX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,1)); stock_uart(":MST="); stock_uart_hex(v->mmio.stage); stock_uart(":MVA="); stock_uart_hex(v->mmio.va); stock_uart(":MWG="); stock_uart_hex(v->mmio.wgpa); stock_uart(":RFL="); stock_uart_hex(FIELD(UINT64,Flags)); stock_uart(":CS="); stock_uart_hex(FIELD(UINT16,Cs+2)); stock_uart(":EFER="); stock_uart_hex(FIELD(UINT64,GuestEfer)); stock_uart(":CR0="); stock_uart_hex(FIELD(UINT64,Cr0)); stock_uart(":CR4="); stock_uart_hex(FIELD(UINT64,Cr4)); stock_uart(":SH="); stock_uart_hex(FIELD(UINT64,0x68)); stock_uart(":DR7="); stock_uart_hex(FIELD(UINT64,Dr7)); }
    stock_uart(":LZ="); stock_uart_hex(v->lazy.stage); /* why the lazy execute owner refused; 0: it was not the one */
    stock_uart(":EI="); stock_uart_hex(FIELD(UINT64,0x88)); /* EXITINTINFO; bit 31: the fault interrupted a delivery */
    stock_uart("\r\n");
    return "NESTED PAGE FAULT";
}

/** Board serial transmit hook: one guest UART byte to the L1 serial log. */
static void stock_uart_tx(UINT8 c)
{
    char s[2]={(char)c,0};
    stock_uart(s);
}
static void stock_rtc_tick(StockPeiPorts *board, StockXapic *apic, uint64_t now_ns, uint64_t *next_ns)
{
    if (!board || !board->ram || !next_ns) return;
    uint8_t rb=(board->ram->cmos_written[0x0b]?board->ram->cmos[0x0b]:0x02u);
    uint8_t ra=(board->ram->cmos_written[0x0a]?board->ram->cmos[0x0a]:0x26u);
    if (!(rb&0x40u)) { *next_ns=0; return; }
    unsigned rate=ra&0x0fu;
    if (rate<1u || rate>15u) { *next_ns=0; return; }
    uint64_t hz=32768ull >> (rate-1u);
    if (!hz) { *next_ns=0; return; }
    uint64_t period=1000000000ull/hz;
    if (!*next_ns) *next_ns=now_ns+period;
    if (now_ns>=*next_ns) {
        uint32_t lo=board->ioapic.redir[16];
        if (!(lo&0x10000u)) {
            unsigned vec=lo&0xffu;
            if (vec>=16u && vec<256u) apic->irr[vec>>5]|=UINT32_C(1)<<(vec&31);
        }
        *next_ns=now_ns+period;
    }
}
/** Private state of one run of the exit loop, handed to every handler. */
typedef struct {
    StockBoard *board;      /* the board: devices, admitted constants, RTC edge */
    StockVcpu *vcpu;        /* the vCPU whose exit is dispatched */
#if HV_FORCED_EXIT
    StockCpu *cpu;          /* the processor running it: its forced-exit state */
#endif
} StockExitCtx;

/** Log one named observation for the exit in the VMCB:
 * `HV:<marker>:EX=..:RIP=..:INFO1=..:RCX=..:RAX=..[shutdown dump]:K=<Table C-1 name>`.
 * Reads guest registers and, for SHUTDOWN only, guest IDT/code/stack bytes
 * through the bounded data walk over the nested table of the control arena
 * `arena`. No guest state changes. */
static void stock_exit_mark(const char *marker, UINT8 *vmcb, StockArena *arena, UINT64 *frame)
{
    UINT64 reason=FIELD(UINT64,ExitCode);
    const StockExitRow *row=stock_exit_find(reason);
    stock_uart("HV:"); stock_uart(marker);
    stock_uart(":EX="); stock_uart_hex(reason); stock_uart(":RIP="); stock_uart_hex(FIELD(UINT64,Rip)); stock_uart(":INFO1="); stock_uart_hex(FIELD(UINT64,Info1)); stock_uart(":RCX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,1)); stock_uart(":RAX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,0));
    if (reason==0x7f) {
        stock_uart(":IDTB="); stock_uart_hex(FIELD(UINT64,0x488)); stock_uart(":IDTL="); stock_uart_hex(FIELD(UINT32,0x484));
        stock_uart(":CS="); stock_uart_hex(FIELD(UINT16,Cs)); stock_uart(":RFL="); stock_uart_hex(FIELD(UINT64,Flags));
        stock_uart(":CR0="); stock_uart_hex(FIELD(UINT64,Cr0)); stock_uart(":CR4="); stock_uart_hex(FIELD(UINT64,Cr4));
        StockDataWalk w; UINT64 pa0=0;
        stock_uart(":CR2="); stock_uart_hex(FIELD(UINT64,0x640));
        if (stock_data_walk(vmcb,arena,FIELD(UINT64,Rip),FALSE,&w) && q35_low_ram_span(&stock_ram,w.gpa,16,&pa0))
            stock_uart(":CODE="), stock_uart_hex(*(volatile UINT64 *)(UINTN)pa0), stock_uart("_"), stock_uart_hex(*(volatile UINT64 *)(UINTN)(pa0+8));
        {
            UINT64 idtb=FIELD(UINT64,0x488);
            static const UINT64 dbgvecs[3]={3,13,14};
            for (unsigned di=0; di<3; ++di) {
                UINT64 g=idtb+dbgvecs[di]*16;
                if (!stock_data_walk(vmcb,arena,g,FALSE,&w) || !q35_low_ram_span(&stock_ram,w.gpa,16,&pa0)) continue;
                const UINT8 *d=(const UINT8 *)(UINTN)pa0;
                UINT64 lo=*(const UINT64 *)d, hi=*(const UINT64 *)(d+8);
                UINT32 o=(UINT32)(lo&0xffffu)|((UINT32)((lo>>48)&0xffffu)<<16);
                UINT64 h=((UINT64)(UINT32)(hi&0xffffffffu)<<32)|o;
                stock_uart(":ID"); stock_uart_hex(dbgvecs[di]); stock_uart("="); stock_uart_hex(lo); stock_uart("_"); stock_uart_hex(hi);
                stock_uart(":H"); stock_uart_hex(dbgvecs[di]); stock_uart("="); stock_uart_hex(h);
            }
        }
        UINT64 rsp=*stock_cpu_gpr(vmcb,frame,4);
        if (stock_data_walk(vmcb,arena,rsp,FALSE,&w) && q35_low_ram_span(&stock_ram,w.gpa,8,&pa0))
            stock_uart(":STK="), stock_uart_hex(*(volatile UINT64 *)(UINTN)pa0);
    }
    stock_uart(":K="); stock_uart(row ? row->name : "UNLISTED");
    stock_uart("\r\n");
}

/* ---- Exit-kind handlers. Each owns one StockExitKind; see the table below.
 * `context` is the run's StockExitCtx. ---- */

/** NPF (400h): MMIO emulation, lazy/shadow NPT work or a named stop. The
 * faulting access restarts; nothing is retired here. */
static StockExitResult stock_handle_npf(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    StockExitCtx *c=context;
#if HV_DBG_COUNTERS
    ++c->vcpu->run.npf;
#endif
    const char *stop=stock_page_exit(vmcb,c->vcpu,c->board,frame);
    return stop ? stock_exit_terminal(stop,0) : stock_exit_resume();
}

/** IOIO (7Bh): stock_port_exit decodes EXITINFO1 and retires through
 * EXITINFO2 itself, so success is Resume. A refusal logs `HV:IOFAIL` with
 * the decoder's reason (`:WHY=`) and stops; it is never skipped. */
static StockExitResult stock_handle_ioio(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    StockExitCtx *c=context;
    StockPeiPorts *board=&c->board->ports;
#if HV_DBG_COUNTERS
    ++c->vcpu->run.io;
#endif
    if (stock_port_exit(vmcb,c->board->arena,board,frame,&c->vcpu->port,&c->vcpu->events)) return stock_exit_resume();
    stock_uart("HV:IOFAIL="); stock_uart_hex(FIELD(UINT64,Info1)); stock_uart(":"); stock_uart_hex(FIELD(UINT64,Rax)); stock_uart(":"); stock_uart_hex(FIELD(UINT64,Rip));
    stock_uart(":I2="); stock_uart_hex(FIELD(UINT64,Info2));
    stock_uart(":RCX="); stock_uart_hex(frame[1]); stock_uart(":RDX="); stock_uart_hex(frame[2]);
    stock_uart(":RDI="); stock_uart_hex(frame[5]); stock_uart(":RFL="); stock_uart_hex(FIELD(UINT64,Flags)); stock_uart(":ST="); stock_uart_hex(c->vcpu->port.fw_cfg.stage);
    stock_uart(":I1="); stock_uart_hex(FIELD(UINT64,Info1));
    stock_uart(":E="); stock_uart_hex(c->vcpu->port.fw_cfg.expected);
    stock_uart(":EX="); stock_uart_hex(FIELD(UINT64,ExitCode));
    stock_uart(":NCR="); stock_uart_hex(FIELD(UINT64,NestedCr3));
    stock_uart(":IT="); stock_uart_hex(board->item);
    stock_uart(":PLM="); stock_uart_hex(stock_completing_long_mode(vmcb)?1u:0u);
    if (c->vcpu->port.fw_cfg.stage==4) {
        UINT64 g=c->vcpu->port.fw_cfg.gpa, w=g&~0x1fffffull;
        UINT64 ti=stock_dxe_window_find(w);
        stock_uart(":G="); stock_uart_hex(g); stock_uart(":T="); stock_uart_hex(ti);
        stock_uart(":EX="); stock_uart_hex(stock_dxe_is_exec_any(g)?1u:0u);
        if (ti) stock_uart(":LEAF="), stock_uart_hex(w01_table(c->board->arena,ti)[(g>>12)&511]);
        stock_uart(":RWA="); stock_uart_hex(stock_ram_write_at(vmcb,c->board->arena,g)?1u:0u);
        stock_uart(":DXW="); stock_uart_hex(stock_dxe_ram_write_at(vmcb,c->board->arena,g)?1u:0u);
    }
    stock_uart(":WHY="); stock_uart(c->vcpu->port.refusal ? c->vcpu->port.refusal : "?");
    stock_uart("\r\n");
    return stock_exit_terminal("IOIO REFUSED",0);
}

/** HLT (78h). SVM has no halted activity state: the halted vCPU is this
 * handler. It completes HLT itself (stock_event_insn_done; next RIP is nRIP
 * when that is 1..15 bytes ahead, else RIP+1: HLT is the one-byte opcode
 * F4h), which ends the interrupt shadow, then
 * polls the reference clock until the board xAPIC has a deliverable vector
 * or its timer deadline passes. The woken vector is not armed here: the
 * next stock_event_enter() arms it as V_IRQ, or requests the VINTR window
 * when the guest halted with IF = 0. A halt with no possible wake source
 * (no pending vector, no timer deadline, RTC periodic interrupt off) stops
 * with "GUEST HLT". A single-stepped HLT (RFLAGS.TF) stops with "HLT WITH
 * TF" before it retires: a #DB follows an instruction that completes
 * (AMD64 APM Vol. 2, physical p. 516), and the manual does not say whether
 * that is before or after the halt. Resume otherwise. */
static StockExitResult stock_handle_hlt(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    StockExitCtx *c=context;
    StockPeiPorts *board=&c->board->ports;
    (void)frame;
    UINT64 nr=FIELD(UINT64,NextRip), ip=FIELD(UINT64,Rip);
    if (FIELD(UINT64,Flags)&0x100u) return stock_exit_terminal("HLT WITH TF","UNH");
    (void)stock_event_insn_done(&c->vcpu->events,vmcb,(nr>ip && nr<=ip+15)?nr:ip+1); /* refuses only with TF */
    uint64_t ns=stock_elapsed_ns(c->board);
    if (!stock_apic_advance(&c->vcpu->apic,ns)) return stock_exit_terminal("GUEST HLT",0);
    HV_LOG_EVENT(
        static unsigned hlt_log;
        if (hlt_log++<8) {
            stock_uart("HV:HLT:RIP="); stock_uart_hex(ip); stock_uart(":IF="); stock_uart_hex((FIELD(UINT64,Flags)>>9)&1);
            stock_uart(":SH="); stock_uart_hex(FIELD(UINT64,0x68)&1); stock_uart(":V="); stock_uart_hex(stock_apic_pending(&c->vcpu->apic)); stock_uart("\r\n");
        }
    );
    unsigned v=stock_apic_pending(&c->vcpu->apic);
    if (!v) {
        uint64_t deadline=stock_apic_deadline(&c->vcpu->apic);
        uint8_t hrb=(board->ram->cmos_written[0x0b]?board->ram->cmos[0x0b]:0x02u);
        uint8_t hra=(board->ram->cmos_written[0x0a]?board->ram->cmos[0x0a]:0x26u);
        BOOLEAN rtc_on=((hrb&0x40u) && (hra&0x0fu)>=1u && (hra&0x0fu)<=15u);
        if (!deadline && !rtc_on) return stock_exit_terminal("GUEST HLT",0);
#if HV_FORCED_EXIT
        /* The poll below reads the clock itself. A count left running would
         * expire unheard here and end the next entry once for nothing. */
        stock_fexit_disarm(&c->cpu->fexit);
#endif
        for (;;) {
            UINT64 nowt=__readmsr(0x40000020);
            if (nowt<c->board->start_clock) return stock_exit_terminal("REFERENCE CLOCK",0);
            c->board->last_clock=nowt;
            ns=(nowt-c->board->start_clock)*100;
            if (!stock_apic_advance(&c->vcpu->apic,ns)) return stock_exit_terminal("GUEST HLT",0);
            stock_rtc_tick(board,&c->vcpu->apic,ns,&c->board->rtc_next_ns);
            stock_ramfb_bind(board); stock_scanout(ns);
            v=stock_apic_pending(&c->vcpu->apic);
            if (v) break;
            if (deadline && ns>=deadline) break;
        }
    }
    return stock_exit_resume();
}

/** VINTR (64h) and IRET (74h): the two intercepts the guest event layer
 * requests per entry (stock_event.h). 64h: the guest reached an
 * interruptible boundary and the next stock_event_enter() delivers the
 * pending vector or NMI. 74h: NMI blocking ends once this IRET has retired.
 * Neither retires an instruction: Resume. An exit the event state did not
 * request stops under the event layer's name. */
static StockExitResult stock_handle_event(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    StockExitCtx *c=context;
    const char *stop;
    (void)frame;
    if (!stock_event_exit(&c->vcpu->events,vmcb,FIELD(UINT64,ExitCode),&stop)) return stock_exit_terminal("EVENT EXIT WITHOUT OWNER","UNH");
    return stop ? stock_exit_terminal(stop,"UNH") : stock_exit_resume();
}

/** Exception intercept (40h + vector): with HV_DBG_EVENT, log the first
 * eight with the opcode byte at guest RIP and the stack word. The walks
 * are diagnostic only. Always re-inject through stock_exit_exception.
 * The Inject verdict is completed
 * by the guest event layer, which combines it with an interrupted delivery
 * (EXITINTINFO) when there is one. */
static StockExitResult stock_handle_exception(void *context, UINT8 *vmcb, UINT64 frame[14])
{
#if HV_DBG_EVENT
    StockExitCtx *c=context;
    static unsigned gexc_log;
    unsigned vec=(unsigned)(FIELD(UINT64,ExitCode)-0x40);
    if (gexc_log<8) {
        unsigned op=0; UINT64 pa=0; StockDataWalk w;
        if (stock_data_walk(vmcb,c->board->arena,FIELD(UINT64,Rip),FALSE,&w) && q35_low_ram_span(&stock_ram,w.gpa,1,&pa)) op=*(volatile UINT8 *)(UINTN)pa;
        UINT64 rsp=FIELD(UINT64,Rsp), ret=0, pa2=0; StockDataWalk wr;
        if (stock_data_walk(vmcb,c->board->arena,rsp,FALSE,&wr) && q35_low_ram_span(&stock_ram,wr.gpa,8,&pa2)) ret=*(volatile UINT64 *)(UINTN)pa2;
        stock_uart("HV:EXC="); stock_uart_hex(vec); stock_uart(":RIP="); stock_uart_hex(FIELD(UINT64,Rip)); stock_uart(":I1="); stock_uart_hex(FIELD(UINT64,Info1)); stock_uart(":I2="); stock_uart_hex(FIELD(UINT64,Info2)); stock_uart(":OP="); stock_uart_hex(op); if (frame) { stock_uart(":RAX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,0)); stock_uart(":RBX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,3)); stock_uart(":RCX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,1)); }
        stock_uart(":RSP="); stock_uart_hex(rsp); stock_uart(":RET="); stock_uart_hex(ret);
        stock_uart(":CR3="); stock_uart_hex(FIELD(UINT64,Cr3)); stock_uart(":GPA="); stock_uart_hex(w.gpa); stock_uart(":RFL="); stock_uart_hex(FIELD(UINT64,Flags)); stock_uart(":DR6="); stock_uart_hex(FIELD(UINT64,Dr6)); stock_uart(":DR7="); stock_uart_hex(FIELD(UINT64,Dr7)); stock_uart(":TPR="); stock_uart_hex(c->vcpu->apic.tpr);
        UINT64 pab=0;
        if (q35_low_ram_span(&stock_ram,w.gpa,16,&pab)) { stock_uart(":B="); stock_uart_hex(*(volatile UINT64 *)(UINTN)pab); stock_uart("_"); stock_uart_hex(*(volatile UINT64 *)(UINTN)(pab+8)); }
        stock_uart("\r\n"); ++gexc_log;
    }
#else
    (void)context; (void)frame;
#endif
    return stock_exit_exception(vmcb);
}

/** CPUID (72h): leaf policy or diagnostic wire. Emits one `HV:WIRE` receipt
 * per consumed wire request, with the guest's CPL and CR3 so a CPL3 line
 * identifies an L2 user process (stock_hypercall.h).
 * Forced-exit image: an accepted session retire first prints the lines of the
 * run so far. Before the receipt, because a watcher of the serial port may
 * end the machine on it. */
static StockExitResult stock_handle_cpuid(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    StockExitCtx *c=context;
    UINT64 wire_before=stock_wire_stats.wire_requests;
    StockExitResult r=stock_exit_cpuid(vmcb,frame,STOCK_XPROF_OF(c->vcpu));
    if (stock_wire_stats.wire_requests!=wire_before) {
#if HV_FORCED_EXIT
        if (stock_wire_stats.wire_last_rcx==stock_wire_pack(HV_WIRE_SLOT_SESSION,0,1) &&
            *stock_cpu_gpr(vmcb,frame,10)==HV_WIRE_ACCEPTED)
            stock_fexit_snapshot(&c->cpu->fexit,c->board->start_clock);
#endif
        stock_uart("HV:WIRE:RCX="); stock_uart_hex(stock_wire_stats.wire_last_rcx);
        stock_uart(":R10="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,10));
        stock_uart(":RAX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,0));
        stock_uart(":CPL="); stock_uart_hex(FIELD(UINT8,0x4cb));
        stock_uart(":CR3="); stock_uart_hex(FIELD(UINT64,Cr3));
        stock_uart("\r\n");
    }
    return r;
}

/** MSR (7Ch): the MSR contract, with the guest TSC base taken from the
 * loop's latest reference-clock sample (25 TSC ticks per 100 ns). With
 * HV_DBG_CPU, emits one `HV:MSR:SAME` line for each of the first accepted
 * same-value writes (stock_msr_trace_same). */
static StockExitResult stock_handle_msr(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    StockExitCtx *c=context;
#if HV_DBG_CPU
    const UINT64 same_before=c->vcpu->msr.same_writes;
#endif
    StockExitResult r=stock_exit_msr(vmcb,frame,&c->vcpu->msr,stock_tsc_base(c->board->start_clock,c->board->last_clock));
    HV_LOG_CPU( stock_msr_trace_same(&c->vcpu->msr,vmcb,same_before); );
    return r;
}

#if HV_FAULT_CLOCK
#if HV_STOCK_SMP
#error stock_uefi.h: HV_FAULT_CLOCK counts the exits of one processor and is not built with HV_STOCK_SMP
#endif
/** Serial lines of the clock fault: one for each of the first this many
 * injections of a run, none after. */
#define STOCK_CLOCK_FAULT_LINES 4u

/** Clock-fault image only (HV_FAULT_CLOCK, hv_config.h): pass the value
 * stock_exit_rdtsc has just written through the rule of stock_clock_fault.h
 * and, on an injection, replace it. RDMSR(10h) does not come here.
 * @param run   this run. `run->clock_fault` is the rule's state; the run
 *              starts with it all zero.
 * @param vmcb  VMCB of the stopped guest. RAX holds the low half of the
 *              true guest TSC of this exit, upper half clear. RIP is still
 *              that of the intercepted RDTSC: the dispatcher advances it
 *              after the handler returns. It is the guest's RIP as the VMCB
 *              holds it, not a linear address. The privilege level the
 *              guest ran at is the VMCB's CPL byte, read as
 *              stock_cpu_insn_gate reads it; the rule counts CPL 3 only.
 *              VMCB byte 4CBh = 400h + 0CBh: the state save area starts
 *              at offset 400h of the VMCB page and CPL is the byte at
 *              offset 0CBh of that area. "If the guest is real-mode then
 *              the CPL is forced to 0; if the guest is virtual-mode then
 *              the CPL is forced to 3". AMD64 Architecture Programmer's
 *              Manual Volume 2, publication 24593 Rev. 3.46 (October
 *              2026), Appendix B, Table B-2 "VMCB Layout, State Save
 *              Area" (document pages 786-787).
 * @param frame the guest's other registers; RDX holds the high half of
 *              the true value, upper half clear.
 * Precondition: stock_wire_stats.exits was incremented once for this exit
 * and for every other exit of the run, of any kind; it is the rule's exit
 * number.
 * Side effects: `run->clock_fault` on every call. On an injection only:
 * RAX and RDX get the faulted value in the same form, and for the first
 * STOCK_CLOCK_FAULT_LINES injections of the run one serial line, every
 * number as 16 hexadecimal digits:
 *   HV:FAULT:TSC:N=<injections so far>:X=<exit number>:RIP=<guest RIP>
 *   :V=<value handed out, guest TSC ticks>:P=<value handed out by the
 *   RDTSC exit before it>
 * No host test covers this function: not the read of the two halves, not
 * the write of both halves on an injection and not the line. The
 * observation of it is the boot of journal trial 263, whose lines show
 * `V=` and `P=` 1000 apart with values above 2^32. */
static void stock_clock_fault_rdtsc(StockRun *run, UINT8 *vmcb, UINT64 frame[14])
{
    StockClockFault *f=&run->clock_fault;
    volatile UINT64 *rax=stock_cpu_gpr(vmcb,frame,0), *rdx=stock_cpu_gpr(vmcb,frame,2);
    const UINT64 previous=f->last_value, injected=f->injected, rip=FIELD(UINT64,Rip);
    const UINT8 cpl=FIELD(UINT8,0x4cb);
    UINT64 tsc=*rdx<<32;
    tsc|=*rax;
    const UINT64 value=stock_clock_fault_tsc(f,stock_wire_stats.exits,cpl,rip,tsc);
    if (f->injected==injected) return;
    *rax=(UINT32)value;
    *rdx=(UINT32)(value>>32);
    if (f->injected>STOCK_CLOCK_FAULT_LINES) return;
    stock_uart("HV:FAULT:TSC:N="); stock_uart_hex(f->injected);
    stock_uart(":X="); stock_uart_hex(stock_wire_stats.exits);
    stock_uart(":RIP="); stock_uart_hex(rip);
    stock_uart(":V="); stock_uart_hex(value);
    stock_uart(":P="); stock_uart_hex(previous);
    stock_uart("\r\n");
}
#endif

/** Sample at the same point as RDMSR(10h), before device work on this
 * exit. The loop stops on "REFERENCE CLOCK" before dispatch on a bad
 * sample. Do not read the outer MSR again or move the board clock here.
 * In the clock-fault image only (HV_FAULT_CLOCK), the value then passes
 * through stock_clock_fault_rdtsc. */
static StockExitResult stock_handle_rdtsc(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    const StockExitCtx *c=context;
#if HV_FAULT_CLOCK
    const StockExitResult r=stock_exit_rdtsc(vmcb,frame,&c->vcpu->msr,stock_tsc_base(c->board->start_clock,c->board->last_clock));
    stock_clock_fault_rdtsc(&c->vcpu->run,vmcb,frame);
    return r;
#else
    return stock_exit_rdtsc(vmcb,frame,&c->vcpu->msr,stock_tsc_base(c->board->start_clock,c->board->last_clock));
#endif
}

static StockExitResult stock_handle_cr(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    StockExitCtx *c=context;
    return stock_exit_cr(vmcb,frame,&c->vcpu->apic.tpr);
}
static StockExitResult stock_handle_dr(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    (void)context;
    return stock_exit_dr(vmcb,frame);
}

/** WBINVD (89h): retired as a no-op only under the VMware outer hypervisor
 * (L1 has no cache to flush on the guest's behalf there); on any other
 * outer vendor, including bare metal, it stops until a real policy exists. */
static StockExitResult stock_handle_wbinvd(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    (void)context; (void)frame;
    const char *gate=stock_cpu_insn_gate(vmcb,0x89);
    if (gate) return stock_exit_terminal(gate,"UNH");
    int r[4]; __cpuid(r,0x40000000);
    if (r[1]!=0x61774d56 || r[2]!=0x4d566572 || r[3]!=0x65726177) return stock_exit_terminal("WBINVD OUTSIDE VMWARE","UNH");
    return stock_exit_advance();
}

static StockExitResult stock_handle_xsetbv(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    (void)context; (void)frame;
    return stock_exit_xsetbv(vmcb);
}
static StockExitResult stock_handle_svm_insn(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    (void)context; (void)vmcb; (void)frame;
    return stock_exit_svm_insn();
}
static StockExitResult stock_handle_vmmcall(void *context, UINT8 *vmcb, UINT64 frame[14])
{
#if HV_TSC_PROBE
    const StockExitCtx *c=context;
    return stock_tsc_probe_call(vmcb,frame,c->board->last_clock);
#elif HV_FEXIT_EVENTS
    (void)context;
    return stock_fevt_call(&stock_fevt,vmcb,frame);
#else
    (void)context; (void)vmcb; (void)frame;
    return stock_exit_vmmcall();
#endif
}
static StockExitResult stock_handle_rdtscp(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    (void)context; (void)vmcb; (void)frame;
    return stock_exit_rdtscp();
}
static StockExitResult stock_handle_rsm(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    (void)context; (void)vmcb; (void)frame;
    return stock_exit_rsm();
}
static StockExitResult stock_handle_rdpru(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    (void)context; (void)vmcb; (void)frame;
    return stock_exit_rdpru();
}
static StockExitResult stock_handle_monitor(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    (void)context; (void)vmcb; (void)frame;
    return stock_exit_monitor();
}
static StockExitResult stock_handle_mwait(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    (void)context; (void)vmcb; (void)frame;
    return stock_exit_mwait();
}

/** SHUTDOWN (7Fh): the guest triple-faulted. Terminal, with the IDT/code/
 * stack dump of stock_exit_mark. The guest is not reset. */
static StockExitResult stock_handle_shutdown(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    (void)context; (void)vmcb; (void)frame;
    return stock_exit_terminal("GUEST SHUTDOWN","UNH");
}
/** VMEXIT_INVALID (-1): the processor refused L1's own VMCB (APM vol. 2
 * §15.5.1). Never a guest fault, retirement or resume. */
static StockExitResult stock_handle_invalid(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    (void)context; (void)vmcb; (void)frame;
    return stock_exit_terminal("INVALID VMCB",0);
}
/** FERR_FREEZE (7Eh) is normally caught by stock_switch_enter; reaching the
 * table is the same terminal. */
static StockExitResult stock_handle_ferr(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    (void)context; (void)vmcb; (void)frame;
    return stock_exit_terminal("FERR FREEZE",0);
}
#if HV_FORCED_EXIT
/** INTR (60h), forced-exit image only: a physical interrupt ended the guest's
 * run and is held pending for L1 (APM vol. 2 §15.13, physical p. 1006). L1
 * takes it in the window (stock_fexit_take), which sends the EOI for its own
 * timer. No guest event is raised and RIP, the interrupt shadow and V_IRQ
 * stay as the exit left them: the guest's timer edge comes from the clock
 * sample the loop has already taken for this exit, and the next
 * stock_event_enter() delivers it. An interrupted delivery was queued again
 * before dispatch. An exit the run goes on from prints nothing here; the
 * first ones are kept for stock_fexit_lines().
 * Stops by name when nothing, another vector (its number is printed), an NMI
 * or an INIT was taken. */
static StockExitResult stock_handle_intr(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    const StockExitCtx *c=context;
    StockFexit *s=&c->cpu->fexit;
    (void)frame;
    const StockFexitTook took=stock_fexit_take(s);
    const char *stop=stock_fexit_took_stop(took);
    if (stop) { stock_fexit_stray(s); return stock_exit_terminal(stop,"UNH"); }
    StockFexitHit hit={0,0,0};
    if (took==StockFexitTookTimer) hit=stock_fexit_fired(s,stock_elapsed_ns(c->board));
    else s->armed=0; /* the spurious vector alone, perhaps in the timer's place (p. 1134): the next entry arms again */
    stock_fexit_count_exit(s,FIELD(UINT64,Rip),hit);
    return stock_exit_resume();
}
#endif
/** Named refusal for an intercept that has no emulation: physical
 * INTR/NMI/SMI/INIT (L1 has no host IDT window for them; a forced-exit image
 * opens one for INTR alone, stock_handle_intr), RDPMC, INVD,
 * task switch, INVLPGB/INVPCID/TLBSYNC, and the kinds the policy never
 * requests (ICEBP among them: an exit for one of those is contained by the
 * dispatcher before it gets here). The stop
 * reason is the Table C-1 mnemonic of the EXITCODE. */
static StockExitResult stock_handle_refuse(void *context, UINT8 *vmcb, UINT64 frame[14])
{
    (void)context; (void)frame;
    const StockExitRow *row=stock_exit_find(FIELD(UINT64,ExitCode));
    return stock_exit_terminal(row ? row->name : "UNLISTED EXITCODE","UNH");
}

/** Exit kind -> owning handler. Every kind has an entry (checked before the
 * first entry by stock_exit_handlers_complete); StockExitUnlisted has none
 * on purpose: the dispatcher contains it before any handler runs. */
static const StockExitHandler stock_exit_handlers[StockExitKindCount]={
    [StockExitCrAccess]=stock_handle_cr,
    [StockExitDrAccess]=stock_handle_dr,
    [StockExitException]=stock_handle_exception,
#if HV_FORCED_EXIT
    [StockExitIntr]=stock_handle_intr,
#else
    [StockExitIntr]=stock_handle_refuse,
#endif
    [StockExitNmi]=stock_handle_refuse,
    [StockExitSmi]=stock_handle_refuse,
    [StockExitInit]=stock_handle_refuse,
    [StockExitVintr]=stock_handle_event,
    [StockExitDescriptor]=stock_handle_refuse,
    [StockExitRdtsc]=stock_handle_rdtsc,
    [StockExitCpuid]=stock_handle_cpuid,
    [StockExitNmiWindow]=stock_handle_event,
    [StockExitPause]=stock_handle_refuse,
    [StockExitHlt]=stock_handle_hlt,
    [StockExitInvlpg]=stock_handle_refuse,
    [StockExitIoio]=stock_handle_ioio,
    [StockExitMsr]=stock_handle_msr,
    [StockExitFerrFreeze]=stock_handle_ferr,
    [StockExitShutdown]=stock_handle_shutdown,
    [StockExitSvmInsn]=stock_handle_svm_insn,
    [StockExitVmmcall]=stock_handle_vmmcall,
    [StockExitRdtscp]=stock_handle_rdtscp,
    [StockExitWbinvd]=stock_handle_wbinvd,
    [StockExitMonitor]=stock_handle_monitor,
    [StockExitMwait]=stock_handle_mwait,
    [StockExitXsetbv]=stock_handle_xsetbv,
    [StockExitRsm]=stock_handle_rsm,
    [StockExitRdpru]=stock_handle_rdpru,
    [StockExitNpf]=stock_handle_npf,
    [StockExitInvalid]=stock_handle_invalid,
    [StockExitOther]=stock_handle_refuse
};

/** Run one vCPU of the admitted board on the calling processor: one ordered
 * pass per #VMEXIT until a terminal.
 *   1 decide this entry's events (stock_event_enter): EVENTINJ from the
 *     queue, else a latched NMI, else the xAPIC vector above PPR as V_IRQ,
 *     or the VINTR / IRET window, or the vector only TPR masks as an offer
 *     the processor takes when the guest lowers CR8; V_TPR; the CR8-write
 *     intercept for a nonzero TPR sub-class
 *   2 check the control area against the intercept policy and the event
 *     gate, enter (StockSwitch). With HV_FORCED_EXIT the processor's timer
 *     is first armed for the earliest emulated timer edge, and RFLAGS.IF is
 *     1 across the entry (stock_forced_exit.h)
 *   3 snapshot EXITCODE/EXITINFO/RIP; restore the exception policy after an
 *     injection; stop on FERR freeze
 *   4 account for the entry's events (stock_event_exited): the xAPIC TPR
 *     follows a guest CR8 write (V_TPR), an offered vector the processor
 *     took is accepted, EVENTINJ is consumed and an interrupted delivery
 *     (EXITINTINFO.V) is queued for re-injection, or nothing is queued
 *     where the instruction executes again (INTn, INT3, INTO; an INT1 that
 *     stock_event_int1_exit finds not retired), before step 5 changes the
 *     xAPIC and before any handler changes RIP or queues an exception
 *   5 sample the reference clock; advance xAPIC timer, RTC and scanout
 *   6 dispatch: EXITCODE -> kind -> handler (stock_exit_dispatch); the
 *     requested-intercept rule sees the VINTR / IRET / CR8-write bits of
 *     this entry
 *   7 complete: resume | advance (RIP <- nRIP) | inject | terminal. Inject
 *     hands the exception to the event layer (stock_exit_inject), the one
 *     owner of EVENTINJ: an intercepted exception that interrupted a
 *     delivery is combined with it there (#DF, triple-fault stop)
 * Ordinary CR8 accesses do not force step 5. Only a write with a nonzero
 * TPR sub-class exits (stock_event.h). While the guest runs without an
 * exit the board samples no clock and cannot raise a new timer edge; with
 * HV_FORCED_EXIT the processor's own timer makes that exit once the edge is
 * due: later than it by up to STOCK_FEXIT_FLOOR_NS when the edge was nearer
 * than that, plus what the timer and the exit take. It also makes exits at
 * which no edge is due: at the end of each slice of a far deadline, and for a
 * count that expired but no longer belongs to a deadline.
 * The entry count bounds L1 dispatches, NOT time spent between VMEXITs. A
 * guest that never exits needs the independent attended capture/stop
 * procedure. Only an admitted board, with the BSP stopped, GIF = 0 and
 * interrupts disabled, may call. Returns a non-null terminal reason (static
 * string); never restart an exhausted trial. No allocation and no blocking
 * wait other than the halted-vCPU poll and the disk commands of a guest PxCI
 * write (outer_nvme.h: onvme_io_rw, bounded by the reference counter; a
 * counter that stands still is not detected).
 * @param board the board the vCPU belongs to: control arena, devices,
 *              admitted constants, clock. stock_board_cold() has given it
 *              its cold state and started its clock; nothing of the board
 *              is constructed here.
 * @param cpu   the calling processor's host pages and XSAVE facts.
 * @param v     the vCPU to run, cold from stock_vcpu_cold_first(); its
 *              intercept vectors and event state get their cold values
 *              here, before the first entry.
 * The function keeps nothing of its own beyond the exit context. In the
 * three records: the state of the vCPU, the board's devices, clock and
 * marker log, and the processor's pages. Still outside them, in file-scope
 * objects as before the split, and outliving a pass, are among others the
 * state of the page owners and of some devices, the wire statistics
 * and session (stock_wire_stats, stock_wire_session), the profile latch
 * (stock_xprof_latch), the exit trace (stock_probe_trace,
 * stock_trace_exit) and the log throttles (stock_npf_resumes, hlt_log,
 * gexc_log, apicw_log, and logged / taken_logged of the event layer). */
static const char *stock_run_vcpu(StockBoard *board, StockCpu *cpu, StockVcpu *v)
{
    UINT8 *vmcb=v->vmcb;
    UINT64 *frame=v->frame;
    if (!stock_policy_vectors(board->vector5,v->policy) || !stock_exit_handlers_complete(stock_exit_handlers)) return "EXIT TABLE INCOMPLETE";
    stock_event_init(&v->events,board->features);
    StockExitCtx ctx={board,v};
#if HV_FORCED_EXIT
    ctx.cpu=cpu;
#endif
#if HV_DBG_CPU
#define STOCK_MARK_DUE(marker) stock_exit_mark_due(&board->marks,marker)
#else /* the markers of resumable outcomes are null then (HV_CPU_MARK) */
#define STOCK_MARK_DUE(marker) 0
#endif
    HV_LOG_EVENT( stock_event_trace_gates(&v->events); );
    while (v->run.entries<67108864ull) {
        /* EVENTINJ, V_IRQ / V_TPR and the interrupt and NMI windows for this
         * entry (stock_event.h). */
        { const char *event_stop=stock_event_enter(&v->events,vmcb,&v->apic); if (event_stop) return event_stop; }
        if (!stock_cpu_controls_ready(vmcb,board->arena,board->vector5,&v->events,v->inject_vec)) { stock_uart("HV:CC:IC="); stock_uart_hex(FIELD(UINT64,IntControl)); stock_uart(":EX="); stock_uart_hex(FIELD(UINT64,ExitCode)); stock_uart(":C0="); stock_uart_hex(FIELD(UINT32,0xc0)); stock_uart(":V="); stock_uart_hex(FIELD(UINT32,0x14)); stock_uart(":I3="); stock_uart_hex(FIELD(UINT32,Intercepts)); stock_uart(":I0="); stock_uart_hex(FIELD(UINT32,0)); stock_uart("\r\n"); return "CPU CONTROLS CHANGED"; }
        FIELD(UINT32,0xc0)=0; /* never reuse cached VMCB fields */
        FIELD(UINT64,ExitCode)=~0ull;
        FIELD(UINT64,Info1)=FIELD(UINT64,Info2)=0;
#if HV_FORCED_EXIT
        /* The count follows the earliest emulated timer edge as this exit's
         * handler left it; unchanged, no register is touched. Before the
         * profile's mark, so that its cost counts as the exit's. */
        stock_fexit_arm(&cpu->fexit,stock_fexit_deadline(&v->apic,board->ports.ram,&board->ports.ioapic,
            board->rtc_next_ns,stock_elapsed_ns(board)),board->start_clock);
#endif
        STOCK_XPROF_ENTER(&v->xprof,board); /* stock_exit_profile.h: closes the previous exit's interval */
#if HV_TSC_PROBE
        stock_tsc_probe_enter(vmcb); /* after the gate: a probe case may change 00Ch and 050h */
#endif
#if HV_FEXIT_EVENTS
        if (stock_fevt_enter(&stock_fevt,vmcb)) { /* the guest asked to hold this entry back */
#if HV_FORCED_EXIT
            stock_fevt_waited(&stock_fevt,stock_fevt_hold(&cpu->fexit,board->start_clock));
#endif
        }
#endif
#if HV_FORCED_EXIT
        /* IF = 1 for VMRUN to save (APM vol. 2 p. 986): with V_INTR_MASKING
         * the saved host IF governs physical interrupts while the guest runs
         * (p. 1018). GIF is 0 in the whole loop, so nothing is delivered in
         * L1 (Table 15-10, p. 1015), and #VMEXIT reloads the saved state
         * (p. 991) for CLI to clear. STI's delay of one instruction (vol. 3
         * p. 1807) is over long before VMRUN. */
        const StockFexitPlace entry_place={FIELD(UINT64,Rip),*stock_cpu_gpr(vmcb,frame,4)};
        _enable();
#endif
        StockEntryResult entered=stock_switch_enter(vmcb,board->arena,frame,cpu->ext_host,cpu->banks,cpu->xstate_bytes,cpu->xcr0);
#if HV_FORCED_EXIT
        _disable();
#endif
#if HV_TSC_PROBE
        stock_tsc_probe_exit(vmcb);
#endif
#if HV_FEXIT_EVENTS
        stock_fevt_exit(&stock_fevt,vmcb);
#endif
        if (entered==StockEntryRefused) return "CPU ENTRY REFUSED";
        ++v->run.entries;
        /* Snapshot before emulation, including a terminal fault or refusal. */
        v->run.exitcode=FIELD(UINT64,ExitCode); v->run.info1=FIELD(UINT64,Info1); v->run.info2=FIELD(UINT64,Info2);
        v->run.rip=FIELD(UINT64,Rip); v->run.cs_base=FIELD(UINT64,Cs+8); v->run.rcx=frame[1];
        if (v->inject_vec<32u) { FIELD(UINT32,Exceptions)=STOCK_POLICY_VECTOR2; v->inject_vec=0xffffffffu; }
        if (entered==StockEntryFerrFreeze) return "FERR FREEZE";
#if HV_FORCED_EXIT
        /* before stock_event_exited() forgets what this entry injected */
        if (v->run.exitcode==0x60 &&
            stock_fexit_same_rip(&cpu->fexit,v->events.submitted,entry_place,FIELD(UINT64,0x88),
                (StockFexitPlace){v->run.rip,*stock_cpu_gpr(vmcb,frame,4)}) &&
            stock_fexit_unreturned(v->events.submitted,v->apic.isr,v->events.vnmi))
            stock_fexit_now(&cpu->fexit,v->events.submitted,v->run.rip,board->start_clock);
#endif
        /* The xAPIC model takes over from the processor: TPR from V_TPR,
         * and an offered vector the guest took. An interrupted IDT delivery
         * (EXITINTINFO) is queued for the next entry instead of ending the
         * run (stock_event.h). This runs before the clock sample below
         * changes the xAPIC and before any handler changes RIP or queues an
         * exception. An interrupted INT1 is settled here too, while RIP is
         * still the saved one (stock_event_int1.h). */
        { const char *event_stop=stock_event_exited(&v->events,vmcb,&v->apic);
          stock_event_int1_exit(&v->events,vmcb,board->arena);
          HV_LOG_EVENT( stock_event_trace_exit(&v->events,vmcb,FIELD(UINT64,ExitCode)); );
          if (event_stop) return event_stop; }
        FIELD(UINT8,TlbControl)=0; /* prior request consumed; dispatch may set it again */
        UINT64 reason=FIELD(UINT64,ExitCode);
        ++stock_wire_stats.exits; /* reported by the wire diag op (slot 32) */
        STOCK_XPROF_EXIT(&v->xprof,reason); /* per-EXITCODE count; same total as the line above */
        {
            UINT64 now=__readmsr(0x40000020);
            if (now<board->last_clock || now-board->start_clock>~0ull/100) return "REFERENCE CLOCK";
            board->last_clock=now;
            /* Deliver LAPIC timer edges even while the guest is not halted. */
            UINT64 now_ns=(now-board->start_clock)*100;
#if HV_FORCED_EXIT
            stock_fexit_sampled(&cpu->fexit,now_ns); /* before a handler arms, disarms or takes the timer */
            const UINT64 owed=cpu->fexit.armed;
            if (reason!=0x60 && stock_fexit_lost(&cpu->fexit,now_ns))
                stock_fexit_lost_now(&cpu->fexit,owed,now_ns,reason,v->run.rip,board->start_clock);
#endif
            if (!stock_apic_advance(&v->apic,now_ns)) return "REFERENCE CLOCK";
            stock_rtc_tick(&board->ports,&v->apic,now_ns,&board->rtc_next_ns);
            stock_ramfb_bind(&board->ports); stock_scanout(now_ns);
#if HV_FEXIT_EVENTS == 2
            stock_fevt_sampled(&stock_fevt,vmcb,&v->apic);
#endif
        }
        HV_LOG_CPU(
        if (stock_probe_trace && stock_trace_exit<600 && reason!=0x6e &&
            !(reason==0x7b && (((FIELD(UINT64,Info1)>>16)&0xffffu)>=0x3f8u) && (((FIELD(UINT64,Info1)>>16)&0xffffu)<=0x3ffu))) {
            stock_trace_exit++;
            stock_uart("HV:EX:"); stock_uart_hex(reason); stock_uart(":RIP="); stock_uart_hex(FIELD(UINT64,Rip));
            stock_uart(":RAX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,0)); stock_uart(":RCX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,1)); stock_uart("\r\n");
        }
        );
        UINT32 pc;
        if (!board->sec_ip && reason==0x7b && w01_pc(vmcb,board->arena,&pc) && pc>=STOCK_SEC_XIP_START && pc<STOCK_SEC_XIP_END) {
            board->sec_ip=pc;
            stock_observe("SEC IO PC ",pc); stock_observe("SEC IO INFO ",FIELD(UINT64,Info1));
        }
        /* Vectors 0 and 3 as the entry just left ran with them: the policy
         * rows plus the CR8-write and VINTR / IRET bits stock_event_enter()
         * requested, which stock_cpu_controls_ready() checked before the
         * VMRUN. */
        v->policy[0]=STOCK_POLICY_VECTOR0|(FIELD(UINT32,0)&STOCK_EVENT_DYNAMIC_CR_INTERCEPTS);
        v->policy[3]=STOCK_POLICY_VECTOR3|(FIELD(UINT32,Intercepts)&STOCK_EVENT_DYNAMIC_INTERCEPTS);
        StockExitResult result=stock_exit_dispatch(stock_exit_handlers,v->policy,&ctx,vmcb,frame);
        /* A terminal always logs its marker, in every build; resumable
         * observations (an injected #GP or #UD, a zero CPUID answer) are component output
         * (HV_DBG_CPU), throttled per marker name. */
        if (result.marker && (result.outcome==StockOutcomeTerminal || STOCK_MARK_DUE(result.marker)))
            stock_exit_mark(result.marker,vmcb,board->arena,frame);
        const char *stop=stock_exit_complete(vmcb,board->features,result,&v->events,&v->apic,&v->inject_vec);
        if (stop) {
            if (result.outcome!=StockOutcomeTerminal) stock_exit_mark("UNH:COMPLETE",vmcb,board->arena,frame);
            return stop;
        }
#if HV_DBG_COUNTERS
        if (result.outcome==StockOutcomeAdvance) ++v->run.cpu;
#endif
    }
    if (v->run.entries) { stock_uart("HV:LIMIT:EX="); stock_uart_hex(v->run.exitcode); stock_uart(":RIP="); stock_uart_hex(v->run.rip);
        stock_uart(":I1="); stock_uart_hex(v->run.info1); stock_uart(":I2="); stock_uart_hex(v->run.info2);
        stock_uart(":ST="); stock_uart_hex(board->start_clock); stock_uart(":LT="); stock_uart_hex(board->last_clock);
        stock_uart(":NOW="); stock_uart_hex(__readmsr(0x40000020)); stock_uart("\r\n"); }
    return "EXIT COUNT LIMIT";
}

/** Give the board its cold state: the admitted constants and the devices.
 * Call once, on the first processor, after admission and before the first
 * entry.
 * @param board    record to fill; every byte is written, zero first, so
 *                 the cold state does not depend on what the storage held.
 * @param arena    base of the control arena (StockBoard.arena); stored, not
 *                 read or written here.
 * @param features CPUID Fn8000_000A_EDX of the first processor.
 * @param vector5  intercept vector 5 as admitted (stock_cpu_host_ready).
 * The devices get the cold values of STOCK_PEI_COLD over the board's DRAM
 * descriptor, the clock and serial hooks and, with HV_OUTER_NVME, the disk
 * backend. Also binds the fw_cfg alternate write check
 * (stock_fw_cfg_alt_write), of which the image has one. Last, it starts
 * the board clock: epoch and latest sample are one read of the reference
 * counter, so the board's time is zero when this returns. Call it directly
 * before the run loop: time that passes between the two is guest time.
 * @return NULL when the board may run. "DISK TIMEOUT" when a disk read made
 *         before the board existed was lost (stock_disk_report): enter no
 *         guest; the clock is not started then. */
static const char *stock_board_cold(StockBoard *board, StockArena *arena, UINT32 features, UINT32 vector5)
{
    static const StockPeiPorts cold=STOCK_PEI_COLD(&stock_ram);
    __stosb((UINT8 *)board,0,sizeof(*board));
    board->arena=arena;
    board->features=features;
    board->vector5=vector5;
    __movsb((UINT8 *)&board->ports,(const UINT8 *)&cold,sizeof(board->ports));
    board->ports.elapsed_ns=stock_elapsed_ns; board->ports.clock_context=board; board->ports.serial_tx=stock_uart_tx;
    stock_fw_cfg_alt_write=stock_dxe_ram_write_at;
#ifdef HV_OUTER_NVME
    board->ports.disk_rw=stock_disk_rw;
#if HV_DBG_DISK
    /* Only these images read the disk before the board runs (l1_handoff.c:
     * the HV:NVME:INIT probe reads). A lost one ends the run here, before the
     * first guest entry. */
    { const char *disk_stop=stock_disk_report(); if (disk_stop) return disk_stop; }
#endif
#if HV_FAULT_DISK
#if HV_STOCK_SMP
#error stock_uefi.h: HV_FAULT_DISK is not built with HV_STOCK_SMP
#endif
    onvme_fault_armed=TRUE; /* disk-lost image: from here on, not for the probe reads */
#endif
#endif
    board->start_clock=board->last_clock=__readmsr(0x40000020);
    return NULL;
}

/** Record of the one board. Static storage, like the two records below. */
static StockBoard stock_board;

/** Record of the first processor: the one that enters run_standalone_l2
 * and runs the board. Static storage, so that it exists in every
 * configuration (with HV_STOCK_SMP off there are no per-processor slot
 * pages). Written once by stock_cpu_bind_first() in run_standalone_l2 and
 * reached only through the pointer that function hands on. */
static StockCpu stock_bsp;

/** Record of the board's first vCPU: the one the first processor runs.
 * Static storage for the same reason. Given its cold state by
 * stock_vcpu_cold_first() in run_standalone_l2, before the cold reset of
 * the control arena, and reached only through the pointer that function
 * hands on. */
static StockVcpu stock_vcpu0;

/** Post-ExitBootServices L1 entry. Both reservations were admitted against
 * the outer final memory map. Consume fresh private split flash, cleared
 * DRAM and control pages. No EFI calls. Host port I/O is the serial line and,
 * with HV_FORCED_EXIT, the mask registers of the two 8259s (ports 21h and
 * A1h: stock_fexit_setup, stock_fexit_teardown). Restore host software-owned
 * registers, GDTR, HSAVE and EFER before reporting a stop. */
static const char *run_standalone_l2(void *reservation)
{
    StockArena *arena=reservation; /* base of the control arena */
    UINT64 efer;
    const char *reason=w01_host_ready(&efer);
    if (reason) return reason;
    UINT32 vector5;
    if (!stock_cpu_host_ready(&vector5)) return "CPU FLOOR REFUSED";
    if (!stock_ref_clock_available()) return "NO REFERENCE CLOCK";
    int r[4]; __cpuid(r,(int)0x8000000au);
    UINT32 features=(UINT32)r[3];
    if (!(features&(1u<<7))) return "NO DECODE ASSISTS";
    if (!(__readcr4()&(1u<<18))) __writecr4(__readcr4()|(1u<<18));
    if ((_xgetbv(0)&3u)!=3u) _xsetbv(0,3);
    unsigned xs=stock_xstate_cpu_bytes();
    if (!xs) {
        int x[4]; __cpuid(x,1);
        stock_uart("HV:XSTATE:P1ECX="); stock_uart_hex((UINT32)x[2]);
        stock_uart(":P1EDX="); stock_uart_hex((UINT32)x[3]);
        __cpuidex(x,0xd,0);
        stock_uart(":D0EAX="); stock_uart_hex((UINT32)x[0]);
        stock_uart(":D0EBX="); stock_uart_hex((UINT32)x[1]);
        stock_uart(":XCR0="); stock_uart_hex(_xgetbv(0));
        stock_uart("\r\n");
        return "HOST XSTATE LAYOUT";
    }
    UINT64 xcr0=_xgetbv(0);
    StockCpu *cpu=&stock_bsp;
    stock_cpu_bind_first(cpu,arena,xs,xcr0);
    StockVcpu *v=&stock_vcpu0;
    stock_vcpu_cold_first(v,arena);
    StockBoard *board=&stock_board;
    w01_reset_state(arena);
    if (!stock_cpu_controls(v->vmcb,arena,vector5)) return "MSR CONTRACT";
    if (!stock_flash_xip_cold(v->vmcb,arena)) return "COLD FLASH OR NPT";
    stock_xstate_cold(cpu->banks);
    v->frame[2]=STOCK_CPU_SIGNATURE;
#ifdef HV_EVENT_FIXTURE
    /* build.cmd ... event-fixture[-negative|-sti]: the audited cold board
     * starts in a fixture guest instead of at the reset vector. Mode 3
     * (EF_MODE_STI) has a blob of its own in event_guest.asm. */
#if HV_EVENT_FIXTURE==3
    reason=event_fixture_cold(v->vmcb,arena,EfStiStart,(UINTN)(EfStiEnd-EfStiStart),EfStiGates,(UINTN)(EfStiGatesEnd-EfStiGates),EF_MODE_STI);
#else
    reason=event_fixture_cold(v->vmcb,arena,EfStart,(UINTN)(EfEnd-EfStart),EfGates,(UINTN)(EfGatesEnd-EfGates),HV_EVENT_FIXTURE);
#endif
    if (reason) return reason;
#endif
#if HV_TSC_PROBE
    /* build.cmd ... tsc-probe[-negative]: the audited cold board starts in
     * the probe guest (stock_tsc_probe.h). */
    reason=event_fixture_cold(v->vmcb,arena,TscStart,(UINTN)(TscEnd-TscStart),TscGates,(UINTN)(TscGatesEnd-TscGates),EF_MODE_RUN);
    if (reason) return reason;
#endif
#if HV_FEXIT_EVENTS
    /* build.cmd ... fexit-events[-negative]: the audited cold board starts in
     * the forced-exit guest (fexit_fixture.h). */
    reason=event_fixture_cold(v->vmcb,arena,FxStart,(UINTN)(FxEnd-FxStart),FxGates,(UINTN)(FxGatesEnd-FxGates),EF_MODE_RUN);
    if (reason) return reason;
#endif
    UINT8 gdtrs[20];
    if (!W01PrepareHostGdt(cpu->host_gdt,gdtrs)) return "HOST GDT";
    UINT64 cr2=__readcr2(), dr6=__readdr(6), dr7=__readdr(7);
    __writemsr(MSR_EFER,efer|SVME|0x800);
    UINT64 hsave=__readmsr(MSR_HSAVE);
    __svm_clgi(); W01LoadGdtr(gdtrs+10);
    __writemsr(MSR_HSAVE,(UINTN)cpu->hsave);
    reason=stock_smp_start(v->vmcb,arena); /* HOOK: failed BSP HSAVE restoration permits cleanup only. */
#if HV_FORCED_EXIT
    /* Before the board clock starts: the rate measurement is no guest time.
     * A refusal is a stop before the first entry. */
    if (!reason) reason=stock_fexit_host_start(&cpu->fexit);
#endif
    if (!reason) reason=stock_board_cold(board,arena,features,vector5);
    if (!reason) reason=stock_run_vcpu(board,cpu,v);
#if HV_FORCED_EXIT
    stock_fexit_end(&cpu->fexit,board->start_clock); /* GIF still 0: the host's interrupt sources as before the run */
#endif
    __writecr2(cr2); __writedr(6,dr6); __writedr(7,dr7);
    __writemsr(MSR_HSAVE,hsave); W01LoadGdtr(gdtrs);
    __svm_stgi(); __writemsr(MSR_EFER,efer);
    STOCK_XPROF_STOP(&v->xprof); /* serial HV:XPROF table of the whole run */
    HV_LOG_NPT( if (stock_lazy_shadow_restarts) { /* all of them; HV:NPT:INTSHADOW lines exist for the first few only */
        stock_uart("HV:NPT:INTSHADOW:TOTAL="); stock_uart_hex(stock_lazy_shadow_restarts); stock_uart("\r\n");
    } );
    pkg_observe("ENTRIES ",v->run.entries);
    if (v->run.entries) {
        pkg_observe("EXIT ",v->run.exitcode); pkg_observe("INFO1 ",v->run.info1);
        pkg_observe("INFO2 ",v->run.info2); pkg_observe("RIP ",v->run.rip);
        pkg_observe("CS BASE ",v->run.cs_base); pkg_observe("RCX ",v->run.rcx);
    }
#if HV_DBG_COUNTERS
    pkg_observe("IO EXITS ",v->run.io); pkg_observe("NPF EXITS ",v->run.npf); pkg_observe("CPU RETIRED ",v->run.cpu);
#endif
    return reason;
}
#endif
