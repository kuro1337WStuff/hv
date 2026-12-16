/** @file Ordinary diskless stock OVMF on one nested AMD BSP (#363).
 * Guest code runs through SVM, not the reset tracer. A stop describes the
 * last hardware exit or a named L1 refusal; neither is a boot verdict. */
#ifndef HV_STOCK_UEFI_H
#define HV_STOCK_UEFI_H
#include "w01_flash.h"
#include "w01_cold.h"
#include "stock_flash_xip.h"
#include "stock_shadow_seal.h"
#include "stock_port_exit.h"
#include "stock_mmio_exit.h"
#include "stock_switch.h"
#include "stock_cpu_exit.h"
#include "stock_pei_pins.h"
#include "stock_pei_fetch.h"

static void stock_observe(const char *label, UINT64 value);
#if defined(HV_STOCK_UEFI)
static void stock_uart(const char *s);
static void stock_uart_hex(UINT64 v);
#endif

typedef struct {
    UINT64 entries, sec_ip, pei_fault, last_clock, start_clock;
    UINT64 exitcode, info1, info2, rip, cs_base, rcx;
#if HV_WITH_EXIT_TRACE
    UINT64 io, cpu, npf;
#endif
} StockRun;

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
    const StockRun *run=context;
    return (run->last_clock-run->start_clock)*100;
}

/* Never interpret a guest-supplied address as a host pointer, or a generic
 * NPF as a code fault. A final fetch can report a page-granular GPA. Resolve
 * the current guest RIP separately before consulting the pinned page set. */
static const char *stock_page_exit(UINT8 *vmcb, StockPeiPorts *board, UINT64 *frame,
                                   UINT32 features, StockRun *run)
{
    if (stock_mmio_mov_exit(vmcb,board,frame,features)) return NULL;
    if (stock_shadow_write_stop(vmcb)) return "SEALED SHADOW WRITE";
    UINT64 info=FIELD(UINT64,Info1)&~4ull, fault=FIELD(UINT64,Info2);
    if (fault>=W01PeiFvGpa && fault<W01PeiFvGpa+W01PeiFvBytes) {
        const char *stop=stock_peifv_fault(vmcb,stock_pei_exec_pins,sizeof(stock_pei_exec_pins)/sizeof(stock_pei_exec_pins[0]));
        if (!stop && !run->pei_fault) {
            run->pei_fault=fault;
            stock_observe("FV FAULT GPA",fault); stock_observe("FV FETCH RIP",FIELD(UINT64,Rip));
        }
        return stop;
    }
    if (info==((1ull<<32)|0x11) && stock_seal_shadow(vmcb)) {
        const UINT64 *seal=w01_table(vmcb,StockShadowInfo);
        stock_observe("SHADOW BASE ",seal[0]); stock_observe("HOB GPA ",seal[1]); stock_observe("HOB BYTES ",seal[2]);
        stock_observe("MEM TOP ",seal[3]); stock_observe("FREE TOP ",seal[4]);
        return NULL;
    }
    stock_uart("HV:NPF:GPA="); stock_uart_hex(fault);
    stock_uart(":RIP="); stock_uart_hex(FIELD(UINT64,Rip));
    stock_uart(":INFO="); stock_uart_hex(info);
    stock_uart("\r\n");
    return "NESTED PAGE FAULT";
}

/** Execute ordinary instructions until the first unsupported exit. The exit
 * budget bounds L1 dispatches, NOT time spent between VMEXITs. A guest that
 * never exits needs the independent attended capture/stop procedure. Only
 * an admitted board, with the BSP stopped and interrupts disabled, may call.
 * Return a non-null terminal reason; never restart an exhausted trial. */
static const char *stock_run_board(UINT8 *vmcb, UINT32 features, UINT32 vector5, unsigned xs,
                                   UINT64 xcr0, StockRun *run)
{
    static const StockPeiPorts cold=STOCK_PEI_COLD(&stock_ram);
    StockPeiPorts board;
    __movsb((UINT8 *)&board,(const UINT8 *)&cold,sizeof(board));
    board.elapsed_ns=stock_elapsed_ns; board.clock_context=run;
    UINT64 *frame=w01_table(vmcb,Code);
    run->start_clock=run->last_clock=__readmsr(0x40000020);
    while (run->entries<1048576) {
        if (!stock_cpu_controls_ready(vmcb,vector5)) return "CPU CONTROLS CHANGED";
        FIELD(UINT32,0xc0)=0; /* never reuse cached VMCB fields */
        FIELD(UINT64,ExitCode)=~0ull;
        FIELD(UINT64,Info1)=FIELD(UINT64,Info2)=0;
        StockEntryResult entered=stock_switch_enter(vmcb,xs,xcr0);
        if (entered==StockEntryRefused) return "CPU ENTRY REFUSED";
        ++run->entries;
        /* Snapshot before emulation, including a terminal fault or refusal. */
        run->exitcode=FIELD(UINT64,ExitCode); run->info1=FIELD(UINT64,Info1); run->info2=FIELD(UINT64,Info2);
        run->rip=FIELD(UINT64,Rip); run->cs_base=FIELD(UINT64,Cs+8); run->rcx=frame[1];
        if (entered==StockEntryFerrFreeze) return "FERR FREEZE";
        if (FIELD(UINT32,0x88)&(1u<<31)) return "INTERRUPTED DELIVERY";
        FIELD(UINT8,TlbControl)=0; /* prior request consumed; dispatch may set it again */
        UINT64 now=__readmsr(0x40000020);
        if (now<run->last_clock || now-run->start_clock>~0ull/100) return "REFERENCE CLOCK";
        run->last_clock=now;
        UINT64 reason=FIELD(UINT64,ExitCode);
        UINT32 pc;
        if (!run->sec_ip && reason==0x7b && w01_pc(vmcb,&pc) && pc>=STOCK_SEC_XIP_START && pc<STOCK_SEC_XIP_END) {
            run->sec_ip=pc;
            stock_observe("SEC IO PC ",pc); stock_observe("SEC IO INFO ",FIELD(UINT64,Info1));
        }
        if (reason==0x400) {
#if HV_WITH_EXIT_TRACE
            ++run->npf;
#endif
            const char *stop=stock_page_exit(vmcb,&board,frame,features,run);
            if (stop) return stop;
        } else if (reason==0x7b) {
#if HV_WITH_EXIT_TRACE
            ++run->io;
#endif
            if (!stock_port_exit(vmcb,&board,frame)) {
                pkg_observe("IO RAX ",FIELD(UINT64,Rax));
                pkg_observe("PCI SELECT ",board.pci_address);
                return "IOIO REFUSED";
            }
        } else {
            if (reason==0x78) return "GUEST HLT";
            if (reason==~0ull) return "INVALID VMCB";
            if (reason>=0x40 && reason<0x60) return "GUEST EXCEPTION";
            if (!stock_cpu_exit(vmcb,frame)) return "UNHANDLED CPU EXIT";
#if HV_WITH_EXIT_TRACE
            ++run->cpu;
#endif
        }
    }
    return "EXIT COUNT LIMIT";
}

/** Post-ExitBootServices L1 entry. Both reservations were admitted against
 * the outer final memory map. Consume fresh private split flash, cleared
 * DRAM and control pages. No EFI calls, host port I/O or disk. Restore host
 * software-owned registers, GDTR, HSAVE and EFER before reporting a stop. */
static const char *run_standalone_l2(void *reservation)
{
    UINT8 *vmcb=reservation;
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
    w01_reset_state(vmcb);
    stock_cpu_controls(vmcb,vector5);
    if (!stock_flash_xip_cold(vmcb)) return "COLD FLASH OR NPT";
    stock_xstate_cold(stock_cpu_banks(vmcb));
    w01_table(vmcb,Code)[2]=STOCK_CPU_SIGNATURE;
    UINT8 gdtrs[20];
    if (!W01PrepareHostGdt(w01_page(vmcb,W01HostGdt),gdtrs)) return "HOST GDT";
    StockRun run; __stosb((UINT8 *)&run,0,sizeof(run));
    UINT64 cr2=__readcr2(), dr6=__readdr(6), dr7=__readdr(7);
    __writemsr(MSR_EFER,efer|SVME|0x800);
    UINT64 hsave=__readmsr(MSR_HSAVE);
    __svm_clgi(); W01LoadGdtr(gdtrs+10);
    __writemsr(MSR_HSAVE,(UINTN)w01_page(vmcb,HostSave));
    reason=stock_run_board(vmcb,features,vector5,xs,xcr0,&run);
    __writecr2(cr2); __writedr(6,dr6); __writedr(7,dr7);
    __writemsr(MSR_HSAVE,hsave); W01LoadGdtr(gdtrs);
    __svm_stgi(); __writemsr(MSR_EFER,efer);
    pkg_observe("ENTRIES ",run.entries);
    if (run.entries) {
        pkg_observe("EXIT ",run.exitcode); pkg_observe("INFO1 ",run.info1);
        pkg_observe("INFO2 ",run.info2); pkg_observe("RIP ",run.rip);
        pkg_observe("CS BASE ",run.cs_base); pkg_observe("RCX ",run.rcx);
    }
#if HV_WITH_EXIT_TRACE
    pkg_observe("IO EXITS ",run.io); pkg_observe("NPF EXITS ",run.npf); pkg_observe("CPU RETIRED ",run.cpu);
#endif
    return reason;
}
#endif
