/** @file Execute admission for a started vCPU before it reaches 64-bit mode.
 *
 * DRAM is not executable until somebody executes it, and the owners that admit
 * a first fetch (stock_page_exit, stock_uefi.h) serve 64-bit mode only. A
 * STARTUP puts a vCPU into real mode on a page that nobody may have executed.
 * This owner is asked ahead of them, and only for a vCPU between its STARTUP and
 * its first 64-bit code (StockVcpu.pre_long).
 *
 * What it admits, for such a vCPU at CPL 0 with no interrupted delivery:
 *  - a fetch with guest paging off, from the page CS base + RIP lies on or,
 *    when the instruction can cross, from the next one. Without guest paging
 *    that sum is the guest-physical address: "the final guest-physical address
 *    is equal to the guest-linear address, and is still translated in the
 *    nested page tables" (AMD APM vol. 2, 24593 Rev. 3.46, §15.25.5, physical
 *    p. 1036). In real mode the page lies below the legacy hole; in protected
 *    mode DRAM from 1 MiB up is admitted too, because the pinned firmware
 *    leaves real mode with a far jump to a page of its general allocator;
 *  - a fetch with guest paging on, from a page that this or another vCPU was
 *    granted already. Another vCPU that enters an image has every leaf of the
 *    image's 2 MiB block written anew (stock_dxe_rebuild_window), and a start
 *    page in it is cold again. Of several vCPUs started on one page only the
 *    first one faults and has it in its record; the others run on the leaf it
 *    got, which all of them share. What carries the rule is that it gives a vCPU
 *    no page that a fetch of its own with paging off could not have had, within
 *    the same limits. It does not say that the page was executable just before:
 *    a write in the phase described below, or an image that became void, can
 *    have left it cold as well. CS base + RIP is a linear address then, so
 *    EXITINFO2 alone names the page: it holds the "faulting guest physical
 *    address", and EXITINFO1 bit 32 says that this is the final one, reached
 *    after the guest's own tables (APM vol. 2, 24593 Rev. 3.46, §15.25.7,
 *    physical pp. 1037-1038);
 *  - a write to a page of the record below. The page stays executable, except in
 *    the phase described below.
 * Never admitted: the 2 MiB block of the PEI volume, whose seal compares every
 * leaf of the block (w01_seal_exec_page); a page whose leaf is not one the lazy
 * owners manage; with guest paging on before 64-bit code, a page that no vCPU
 * was granted here, also when 64-bit code has made it executable: that is not
 * recorded, so such a page is a stop once its block was written anew.
 *
 * The leaf is changed by the lazy owners' code (stock_dxe_admit.h), so the
 * page is an ordinary lazily admitted page from then on and nothing is undone
 * when the vCPU reaches 64-bit mode.
 *
 * Until the DXE core is admitted, stock_firmware_fetch() (stock_pei_admit.h)
 * judges firmware images by content, and the rule at stock_firmware_phase()
 * holds between the two owners. For this one it means:
 *  - A write to a granted page, by any vCPU, takes the right to execute
 *    (stock_firmware_store). The DXE core loaded over a former start page faults
 *    at its first fetch and is judged, also when that page holds its entry. The
 *    image registry learns judged images only meanwhile, so a block that a later
 *    start splits makes no other page of a loaded core executable. A later
 *    start on a written page faults and is granted again. Of several started
 *    vCPUs on one page, one can so report the same fetch or write again and
 *    again, each time because another one took the right away before the
 *    instruction ran. stock_npf_judge() answers that however often it comes
 *    (lab/tests/stock_apstart_test.c, three_on_one_page;
 *    stock_run_interleave_test.c, mode 7).
 *  - A store of a started vCPU into a page of its own, one in its record or the
 *    one it runs on, is refused. It would lose the page it executes from, get it
 *    back and store again, without end. The pinned firmware makes no such store
 *    (trials 293, 300 and 302).
 *  - A page of an image is never granted, the sealed PEI core and an image that
 *    is loaded and not entered yet among them (stock_firmware_image_page). Once
 *    the DXE core is admitted that memory is served like any other. The audit
 *    does not count the record for a page of an admitted image
 *    (stock_npt_ownership.h).
 *  - A page of the firmware's unpacked DXE volume, which the DXE core is loaded
 *    from, is never granted. The firmware records the volume as boot services
 *    data (edk2 556dcfb4, OvmfPkg/PlatformPei/Fv.c), "available for general use"
 *    once an operating system has called ExitBootServices() (UEFI 2.11 §7.2,
 *    table 7.10, physical p. 237), so this ends with the phase.
 * Neither the address of an image nor the owner that split its block plays a
 * part. Data of a disk command would reach a granted page without a nested
 * fault, because the board stores them; the board stops at such a command as
 * long as the phase lasts (stock_disk_command_early, stock_uefi.h).
 * Not covered: a page granted and written before the phase begins. It keeps the
 * right to execute, and an image loaded over it would run unjudged. The pinned
 * firmware starts its processors from a module of the PEI volume (CpuMpPei), so
 * its first start comes after the first sealed page of that volume.
 *
 * All of it runs on the vCPU's own processor inside the board lock, after the
 * world stop (stock_npt_world.h). HV_STOCK_SMP >= 2 only; include after
 * stock_vcpu.h and stock_dxe_admit.h. */
#ifndef HV_STOCK_APSTART_H
#define HV_STOCK_APSTART_H
#include "stock_acpi.h" /* STOCK_ACPI_VCPU_MAX */
#include "stock_apstart_pages.h"
#include "stock_dxe_admit.h"
#include "stock_pei_admit.h"
#include "stock_vcpu.h"

/** Different pages one vCPU may be granted in the whole boot, how many of them
 * from 1 MiB up, and the writes admitted for one start. No manual bounds them:
 * they are policy, set above what was observed on VMware nested SVM. In trials
 * 293 and 300 (two vCPUs) and 302 (four) the pinned firmware ran its starts of
 * one vCPU on two low and two high pages, Windows its one start on a further
 * low page: five pages in a boot, two of them high, and no write by a vCPU
 * before its 64-bit code. Another system that needs more stops by name. */
#define STOCK_APSTART_PAGES 8u
#define STOCK_APSTART_HIGH_PAGES 4u
#define STOCK_APSTART_FLIPS 8u
_Static_assert(STOCK_APSTART_PAGES*STOCK_ACPI_VCPU_MAX<=STOCK_APSTART_GRANTS,"a record for every vCPU's pages");

/** Pages granted to one vCPU so far. */
typedef struct { unsigned pages, high; } StockApstartCount;

/** Count the pages granted to vCPU `vcpu`.
 * @param known receives whether the page of `gpa` is one of them. */
static StockApstartCount stock_apstart_count(unsigned vcpu, UINT64 gpa, BOOLEAN *known)
{
    StockApstartCount c={0,0};
    *known=FALSE;
    for (unsigned i=0;i<stock_apstart_grant_count;++i) {
        const StockApstartGrant *g=&stock_apstart_grants[i];
        if (g->vcpu!=vcpu) continue;
        ++c.pages;
        if (g->number>=(Q35_PC_HOLE_END>>12)) ++c.high;
        if (g->number==(gpa>>12)) *known=TRUE;
    }
    return c;
}

/** Whether the VMCB shows 64-bit code: "If long mode is active, CS.L = 1, and
 * CS.D = 0, the processor is running in 64-bit mode" (APM vol. 2, 24593
 * Rev. 3.46, §14.6, physical p. 974). */
static inline BOOLEAN stock_apstart_long(UINT8 *vmcb)
{
    return (FIELD(UINT64,GuestEfer)&(1u<<10)) && (FIELD(UINT16,Cs+2)&0x600)==0x200;
}

#if HV_APSTART_OBSERVE
/* ---- The observation image (HV_APSTART_OBSERVE, hv_config.h) ----
 *
 * One line for each step of a start, on the processor of vCPU k:
 *   HV:APSTART:V=<k>:N=<step of this start>:<KIND>
 *     :MODE=<real|protected|compatibility|long>:CS=<base>:RIP=<rip>:GPA=<..>
 *     :INFO=<..>
 * GPA is a guest-physical address and INFO EXITINFO1, unless the kind says
 * otherwise:
 *   STARTUP     GPA the start address, INFO the vector
 *   INIT        before it is applied, GPA and INFO 0; then the totals below
 *   EXEC        a page granted
 *   WRITE       a write to a granted page; then :SELF=<1: with paging off, the
 *               storing instruction lies on the page it writes>
 *   PEER-WRITE  the same by vCPU k when it is past its start
 *   MMIO        a data access outside DRAM; then :INSN=<VMCB 0D0h>_<0D8h>, the
 *               count and bytes of the instruction (APM vol. 2 §15.8.4,
 *               physical p. 997). The board stops after it
 *   REFUSED     any other nested page fault no owner served, a fetch among
 *               them. The board stops after it
 *   IO          GPA the port
 *   MSR, CPUID  GPA the MSR number, the leaf
 *   CR4, HLT    GPA the EXITCODE
 *   EXIT        any other exit but a kick; GPA the EXITCODE
 *   LONG        the first 64-bit code; then the totals
 * Totals: :PAGES=:HIGH= of this vCPU in the boot, :FLIPS=:STEPS= of the start.
 * FLIPS counts admitted writes. Once the DXE core is admitted, a written page is
 * writable and executable from then on and faults no more until its block is
 * rebuilt; before, it faults again at its next fetch.
 * Bounded: STOCK_APSTART_START_LINES from one STARTUP of a vCPU to the next
 * (vCPU 0, which gets none: for the boot), INIT, LONG, MMIO and REFUSED lines
 * not counted; the first step without a line is told once, by
 * HV:APSTART:CUT:V=<k>:N=<step>. And STOCK_APSTART_BOOT_LINES for the boot,
 * after which one line HV:APSTART:CUT:LINES=<lines> says so. */
#define STOCK_APSTART_START_LINES 32u
#define STOCK_APSTART_BOOT_LINES 2048u
static unsigned stock_apstart_lines;

/* Begin the line of one step. @return FALSE: no line, print nothing. */
static BOOLEAN stock_apstart_line(StockVcpu *v, const char *kind, UINT64 gpa, UINT64 info, BOOLEAN always)
{
    UINT8 *vmcb=v->vmcb;
    ++v->start_steps;
    const BOOLEAN cut=!always && v->start_lines>=STOCK_APSTART_START_LINES;
    if (cut && v->start_lines>STOCK_APSTART_START_LINES) return FALSE;
    if (stock_apstart_lines>=STOCK_APSTART_BOOT_LINES) {
        if (stock_apstart_lines==STOCK_APSTART_BOOT_LINES) {
            ++stock_apstart_lines;
            stock_uart("HV:APSTART:CUT:LINES="); stock_uart_hex(STOCK_APSTART_BOOT_LINES); stock_uart("\r\n");
        }
        return FALSE;
    }
    ++stock_apstart_lines;
    if (!always) ++v->start_lines;
    if (cut) {
        stock_uart("HV:APSTART:CUT:V="); stock_uart_hex(v->index); stock_uart(":N="); stock_uart_hex(v->start_steps); stock_uart("\r\n");
        return FALSE;
    }
    stock_uart("HV:APSTART:V="); stock_uart_hex(v->index); stock_uart(":N="); stock_uart_hex(v->start_steps);
    stock_uart(":"); stock_uart(kind);
    stock_uart(":MODE="); stock_uart(!(FIELD(UINT64,Cr0)&1) ? "real" : !(FIELD(UINT64,GuestEfer)&(1u<<10)) ? "protected" :
                                     stock_apstart_long(vmcb) ? "long" : "compatibility");
    stock_uart(":CS="); stock_uart_hex(FIELD(UINT64,Cs+8)); stock_uart(":RIP="); stock_uart_hex(FIELD(UINT64,Rip));
    stock_uart(":GPA="); stock_uart_hex(gpa); stock_uart(":INFO="); stock_uart_hex(info);
    return TRUE;
}
static void stock_apstart_step(StockVcpu *v, const char *kind, UINT64 gpa, UINT64 info)
{
    if (stock_apstart_line(v,kind,gpa,info,FALSE)) stock_uart("\r\n");
}
/* The steps that end a start: INIT and LONG. */
static void stock_apstart_end(StockVcpu *v, const char *kind)
{
    if (!stock_apstart_line(v,kind,0,0,TRUE)) return;
    BOOLEAN known;
    const StockApstartCount c=stock_apstart_count(v->index,0,&known);
    stock_uart(":PAGES="); stock_uart_hex(c.pages); stock_uart(":HIGH="); stock_uart_hex(c.high);
    stock_uart(":FLIPS="); stock_uart_hex(v->start_flips); stock_uart(":STEPS="); stock_uart_hex(v->start_steps);
    stock_uart("\r\n");
}
/** An exit of a started vCPU before its handler runs; the nested page faults
 * and the kicks have lines of their own or none. */
static void stock_apstart_observe_exit(StockVcpu *v)
{
    UINT8 *vmcb=v->vmcb;
    const UINT64 code=FIELD(UINT64,ExitCode), info=FIELD(UINT64,Info1);
    if (!v->pre_long || code==0x400 || code==0x61) return;
    if (code==0x72) stock_apstart_step(v,"CPUID",(UINT32)FIELD(UINT64,Rax),info);
    else if (code==0x7b) stock_apstart_step(v,"IO",(UINT16)(info>>16),info);
    else if (code==0x7c) stock_apstart_step(v,"MSR",(UINT32)v->frame[1],info);
    else stock_apstart_step(v,code==0x14 ? "CR4" : code==0x78 ? "HLT" : "EXIT",code,info);
}
/** A nested page fault no owner has served, before its stop line. */
static void stock_apstart_observe_refused(StockVcpu *v)
{
    UINT8 *vmcb=v->vmcb;
    const UINT64 gpa=FIELD(UINT64,Info2), info=FIELD(UINT64,Info1);
    UINT64 pa;
    if (!v->pre_long) return;
    const BOOLEAN device=!(info&0x10) && !q35_low_ram_span(&stock_ram,gpa,1,&pa);
    if (!stock_apstart_line(v,device ? "MMIO" : "REFUSED",gpa,info,TRUE)) return;
    if (!device) { stock_uart("\r\n"); return; }
    stock_uart(":INSN="); stock_uart_hex(FIELD(UINT64,0xd0)); stock_uart("_"); stock_uart_hex(FIELD(UINT64,0xd8)); stock_uart("\r\n");
}
/** After an execute owner served a fetch: say once in a boot that this image
 * checks the DXE core too, when the core's content was compared and admitted
 * (stock_firmware_fetch, stock_pei_admit.h):
 *   HV:APSTART:DXECORE:CHECKED:BASE=<base>
 * A core that differs stops the board, after HV:FWIMAGE:REFUSED and without
 * this line.
 * @param core base of the admitted core (StockPeRecord.core); 0: none yet. */
static BOOLEAN stock_apstart_core_told;
static void stock_apstart_observe_dxe_core(UINT64 core)
{
    if (!core || stock_apstart_core_told) return;
    stock_apstart_core_told=TRUE;
    stock_uart("HV:APSTART:DXECORE:CHECKED:BASE="); stock_uart_hex(core); stock_uart("\r\n");
}
#endif

/** At a #VMEXIT, before it is handled: the first one that shows 64-bit code
 * ends the start. A guest that leaves 64-bit mode later gets nothing here. */
static inline void stock_apstart_exited(StockVcpu *v)
{
    if (!v->pre_long || !stock_apstart_long(v->vmcb)) return;
    v->pre_long=0;
#if HV_APSTART_OBSERVE
    stock_apstart_end(v,"LONG");
#endif
}

/* Whether the fetch that faulted on `page` is the one at CS base + RIP. Linear
 * addresses have 32 bits here. An instruction has at most 15 bytes (APM vol. 3,
 * 24594 Rev. 3.39, §1.1, physical p. 1330), so one that starts in the last 14
 * bytes of a page can continue on the next. */
static BOOLEAN stock_apstart_fetch_at(UINT8 *vmcb, UINT64 page)
{
    const UINT32 first=(UINT32)(FIELD(UINT64,Cs+8)+FIELD(UINT64,Rip)), last=first+14;
    return (first&~0xfffu)==page || (last&~0xfffu)==page;
}

/** Where the pinned firmware unpacks its DXE volume, guest-physical (edk2
 * 556dcfb4, OvmfPkg/Include/Fdf/MemFd.fdf.inc: PcdOvmfDxeMemFvBase and
 * PcdOvmfDxeMemFvSize). */
#define STOCK_DXE_FV_GPA UINT64_C(0x900000)
#define STOCK_DXE_FV_BYTES UINT64_C(0xe80000)

/* Whether the owner may make `page` executable at all. Its leaf is judged by
 * stock_lazy_exec_as(); while the phase lasts, pages of firmware images, the
 * sealed PEI core among them, are refused before (stock_firmware_image_page). */
static BOOLEAN stock_apstart_page_allowed(UINT8 *vmcb, StockArena *arena, UINT64 page)
{
    const UINT64 block=~(UINT64)0x1fffff;
    if (page<Q35_PC_HOLE_START) return TRUE;
    if (!(FIELD(UINT64,Cr0)&1) || page<Q35_PC_HOLE_END || page>=Q35_LOW_DRAM_BYTES) return FALSE;
    if (page>=STOCK_DXE_FV_GPA && page-STOCK_DXE_FV_GPA<STOCK_DXE_FV_BYTES && stock_firmware_phase(arena)) return FALSE;
    return (page&block)!=((UINT64)W01PeiFvGpa&block);
}

/* The line before the stop of a limit:
 *   HV:SMP:STOP:AP START:VCPU=<k>:GPA=<page>:PAGES=<granted in this boot>
 *     :HIGH=<of those from 1 MiB up>:FLIPS=<writes of this start> */
static void stock_apstart_print_limit(const StockVcpu *v, UINT64 page, StockApstartCount c)
{
    stock_uart("HV:SMP:STOP:AP START:VCPU="); stock_uart_hex(v->index);
    stock_uart(":GPA="); stock_uart_hex(page);
    stock_uart(":PAGES="); stock_uart_hex(c.pages); stock_uart(":HIGH="); stock_uart_hex(c.high);
    stock_uart(":FLIPS="); stock_uart_hex(v->start_flips); stock_uart("\r\n");
}

/** Serve a nested page fault of a vCPU that has not reached 64-bit mode.
 *
 * Counted per vCPU: a new page once for the whole boot, a write each time. A
 * page the record holds for this vCPU already is granted again without
 * counting (its window may have been rebuilt). With guest paging on only a page
 * of the record is granted, whoever's it is; another vCPU's counts for this one
 * too from then on. A write is served on a page granted to any vCPU: two of
 * them may start on one page, and only the first takes the fault. Until the DXE
 * core is admitted it is served only if the page is not the vCPU's own. The
 * observation image counts and does not enforce; there only the record's room
 * ends in the page limit's stop.
 *
 * @param pins the images of the pinned firmware, `count` of them, as for
 *             stock_firmware_fetch().
 * @param stop receives NULL (the instruction restarts), or the board stop
 *             "AP START PAGE LIMIT", "AP START HIGH PAGE LIMIT" (from 1 MiB
 *             up) or "AP START FLIP LIMIT", with no leaf changed and the line
 *             of stock_apstart_print_limit() printed.
 * @return FALSE when the fault is not one this owner serves: nothing is
 *         changed and *stop is NULL. */
static BOOLEAN stock_apstart_page(UINT8 *vmcb, StockArena *arena, StockVcpu *v,
                                  const StockImagePin *pins, UINTN count, const char **stop)
{
    const UINT64 info=FIELD(UINT64,Info1)&~4ull, page=FIELD(UINT64,Info2)&~0xfffull;
    *stop=0;
    if (!v->pre_long || FIELD(UINT64,ExitCode)!=0x400 || FIELD(UINT8,0x4cb) || (FIELD(UINT32,0x88)&(1u<<31))) return FALSE;
    if (stock_firmware_image_page(arena,pins,count,page)) return FALSE;
    BOOLEAN known;
    const StockApstartCount c=stock_apstart_count(v->index,page,&known);
    if (info==((1ull<<32)|0x3)) {
        if (!stock_apstart_granted(page)) return FALSE;
        if (stock_firmware_phase(arena) && (known || stock_apstart_fetch_at(vmcb,page))) return FALSE;
#if !HV_APSTART_OBSERVE
        if (v->start_flips>=STOCK_APSTART_FLIPS) {
            stock_apstart_print_limit(v,page,c);
            *stop="AP START FLIP LIMIT";
            return TRUE;
        }
#endif
        if (!(stock_firmware_phase(arena) ? stock_firmware_store(vmcb,arena,&v->lazy)
                                          : stock_lazy_write_as(vmcb,arena,&v->lazy,TRUE))) return FALSE;
        ++v->start_flips;
#if HV_APSTART_OBSERVE
        if (stock_apstart_line(v,"WRITE",FIELD(UINT64,Info2),FIELD(UINT64,Info1),FALSE)) {
            stock_uart(":SELF="); stock_uart_hex(!(FIELD(UINT64,Cr0)&0x80000000u) && stock_apstart_fetch_at(vmcb,page));
            stock_uart("\r\n");
        }
#endif
        return TRUE;
    }
    if (info!=((1ull<<32)|0x11) || !stock_apstart_page_allowed(vmcb,arena,page)) return FALSE;
    if ((FIELD(UINT64,Cr0)&0x80000000u) ? !stock_apstart_granted(page) : !stock_apstart_fetch_at(vmcb,page)) return FALSE;
#if HV_APSTART_OBSERVE
    if (!known && stock_apstart_grant_count>=STOCK_APSTART_GRANTS) {
#else
    if (!known && (c.pages>=STOCK_APSTART_PAGES || (page>=Q35_PC_HOLE_END && c.high>=STOCK_APSTART_HIGH_PAGES))) {
#endif
        stock_apstart_print_limit(v,page,c);
        *stop=!HV_APSTART_OBSERVE && c.pages<STOCK_APSTART_PAGES ? "AP START HIGH PAGE LIMIT" : "AP START PAGE LIMIT";
        return TRUE;
    }
    if (!stock_lazy_exec_as(vmcb,arena,&v->lazy,TRUE)) return FALSE;
    if (!known) {
        StockApstartGrant *g=&stock_apstart_grants[stock_apstart_grant_count++];
        g->number=(UINT32)(page>>12); g->vcpu=v->index;
    }
#if HV_APSTART_OBSERVE
    stock_apstart_step(v,"EXEC",FIELD(UINT64,Info2),FIELD(UINT64,Info1));
#endif
    return TRUE;
}
#endif
