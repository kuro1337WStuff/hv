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
 #include "stock_hypercall.h"
 #include "stock_pei_pins.h"
#include "stock_pei_fetch.h"
#include "stock_dxe_admit.h"
#include "stock_pei_admit.h"
#include "stock_pe_store.h"
#include "stock_flash_noop.h"

static void stock_observe(const char *label, UINT64 value);
#if defined(HV_STOCK_UEFI)
static void stock_uart(const char *s);
static void stock_uart_hex(UINT64 v);
#if defined(HV_STANDALONE_L2)
static void stock_ramfb_bind(StockPeiPorts *board);
static void stock_scanout(uint64_t now_ns);
#endif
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
    if (info==((1ull<<32)|0x3) && stock_dxe_data_copy_write(vmcb)) return NULL;
    if (info==((1ull<<32)|0x3) && stock_lazy_write_page(vmcb)) return NULL;
    if (info==((1ull<<32)|0x3) && stock_flash_noop_write(vmcb,frame,features)) return NULL;
    if (info==((1ull<<32)|0x3) && stock_pe_store_exit(vmcb,frame)) return NULL;
    if (fault>=Q35_PC_HOLE_START && fault<Q35_PC_HOLE_END) {
        /* Late OS runtime may probe the legacy VGA/ROM hole. Back the page
         * with its private RAM frame (zero-filled by the board owner). */
        UINT64 page=fault&~0xfffull;
        UINT64 *hpt=w01_table(vmcb,W01PtRam);
        if (hpt && !(hpt[(page>>12)&511]&1)) {
            hpt[(page>>12)&511]=(stock_ram.backing_pa+page)|W01_NX|7ull;
            FIELD(UINT8,TlbControl)=1;
            return NULL;
        }
    }
    if (fault>=W01PeiFvGpa && fault<W01PeiFvGpa+W01PeiFvBytes && FIELD(UINT64,Rip)<0x100000000ull) {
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
    if (info==((1ull<<32)|0x11)) {
        BOOLEAN restored_fault=FALSE;
        if (!stock_dxe_restore_deferred(vmcb,fault,&restored_fault)) return "DEFERRED RESTORE FAIL";
        if (restored_fault) return NULL;
    }
    if (info==((1ull<<32)|0x11)) {
        UINT64 ep=fault&~0xfffull;
        static UINT64 last_ep; static unsigned rep;
        int handler=0;
        if (stock_activate_pei(vmcb)) handler=1;
        else if (stock_dxe_window_ok(ep&~0x1fffffull) && stock_activate_dxe(vmcb)) handler=2;
        else {
            BOOLEAN ex=stock_lazy_exec_page(vmcb);
            if (ex) handler=3;
            else if ((fault & ~0x1fffffull)==0x3a00000ull) {
                stock_uart("HV:LAZYFAIL:GPA="); stock_uart_hex(fault); stock_uart(":RIP="); stock_uart_hex(FIELD(UINT64,Rip)); stock_uart(":CUR="); stock_uart_hex(stock_lazy_dbg_cur); stock_uart(":NEW="); stock_uart_hex(stock_lazy_dbg_new); stock_uart(":TI="); stock_uart_hex(stock_lazy_dbg_ti); stock_uart(":PDE="); stock_uart_hex(stock_lazy_dbg_pde); stock_uart(":ST="); stock_uart_hex(stock_lazy_stage); stock_uart("\r\n");
            }
        }
        if (handler) {
            if (ep==last_ep) {
                ++rep;
                if (rep<=5 || rep==100 || rep==1000) {
                    stock_uart("HV:REPEXE:P="); stock_uart_hex(ep); stock_uart(":H="); stock_uart_hex(handler);
                    stock_uart(":RIP="); stock_uart_hex(FIELD(UINT64,Rip));
                    stock_uart(":CUR="); stock_uart_hex(stock_lazy_dbg_cur); stock_uart(":NEW="); stock_uart_hex(stock_lazy_dbg_new);
                    stock_uart(":TI="); stock_uart_hex(stock_lazy_dbg_ti); stock_uart(":PDE="); stock_uart_hex(stock_lazy_dbg_pde);
                    stock_uart(":LW="); stock_uart_hex(stock_lazy_write_last_page); stock_uart("\r\n");
                }
            } else { last_ep=ep; rep=0; }
            return NULL;
        }
    }
    stock_uart("HV:NPF:GPA="); stock_uart_hex(fault);
    stock_uart(":RIP="); stock_uart_hex(FIELD(UINT64,Rip));
    stock_uart(":INFO="); stock_uart_hex(info);
    if (frame) { stock_uart(":RAX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,0)); stock_uart(":RBX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,3)); stock_uart(":CR3="); stock_uart_hex(FIELD(UINT64,Cr3)); stock_uart(":RCX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,1)); stock_uart(":MST="); stock_uart_hex(stock_mmio_stage); stock_uart(":MVA="); stock_uart_hex(stock_mmio_va); stock_uart(":MWG="); stock_uart_hex(stock_mmio_wgpa); stock_uart(":RFL="); stock_uart_hex(FIELD(UINT64,Flags)); stock_uart(":CS="); stock_uart_hex(FIELD(UINT16,Cs+2)); stock_uart(":EFER="); stock_uart_hex(FIELD(UINT64,GuestEfer)); stock_uart(":CR0="); stock_uart_hex(FIELD(UINT64,Cr0)); stock_uart(":CR4="); stock_uart_hex(FIELD(UINT64,Cr4)); stock_uart(":SH="); stock_uart_hex(FIELD(UINT64,0x68)); stock_uart(":DR7="); stock_uart_hex(FIELD(UINT64,Dr7)); }
    stock_uart("\r\n");
    return "NESTED PAGE FAULT";
}

/** Execute ordinary instructions until the first unsupported exit. The exit
 * budget bounds L1 dispatches, NOT time spent between VMEXITs. A guest that
 * never exits needs the independent attended capture/stop procedure. Only
 * an admitted board, with the BSP stopped and interrupts disabled, may call.
 * Return a non-null terminal reason; never restart an exhausted trial. */
static void stock_uart_tx(UINT8 c)
{
    char s[2]={(char)c,0};
    stock_uart(s);
}
static void stock_rtc_tick(StockPeiPorts *board, uint64_t now_ns, uint64_t *next_ns)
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
            if (vec>=16u && vec<256u) board->apic.irr[vec>>5]|=UINT32_C(1)<<(vec&31);
        }
        *next_ns=now_ns+period;
    }
}
static const char *stock_run_board(UINT8 *vmcb, UINT32 features, UINT32 vector5, unsigned xs,
                                   UINT64 xcr0, StockRun *run)
{
    static const StockPeiPorts cold=STOCK_PEI_COLD(&stock_ram);
    StockPeiPorts board;
    __movsb((UINT8 *)&board,(const UINT8 *)&cold,sizeof(board));
    board.elapsed_ns=stock_elapsed_ns; board.clock_context=run; board.serial_tx=stock_uart_tx;
    stock_fw_cfg_alt_write=stock_dxe_ram_write_at;
#ifdef HV_OUTER_NVME
    board.disk_rw=onvme_buf_rw;
#endif
    UINT64 *frame=w01_table(vmcb,Code);
    run->start_clock=run->last_clock=__readmsr(0x40000020);
    UINT64 tsc_bias=0, rtc_next_ns=0;
    while (run->entries<67108864ull) {
        /* Virtual-interrupt delivery clears V_IRQ; normalize the now-unused
         * priority/vector request fields back to the admitted baseline. */
        if (!(FIELD(UINT64,IntControl)&0x100ull)) FIELD(UINT64,IntControl)=(1ull<<24);
        /* Arm a pending APIC vector only for a clean guest entry: no
         * injected exception (EventInject), no interrupt shadow, IF=1, and
         * no already-armed V_IRQ.  Never combine V_IRQ with EventInject in
         * the same VMRUN. */
        if (!(FIELD(UINT32,0xa8)&(1u<<31)) && !(FIELD(UINT32,0x68)&1) &&
            (FIELD(UINT64,Flags)&0x200ull) && !(FIELD(UINT64,IntControl)&0x100ull)) {
            unsigned pv=stock_apic_pending(&board.apic);
            if (pv && stock_apic_accept(&board.apic,pv)) {
                FIELD(UINT64,IntControl)=(1ull<<24)|(1ull<<8)|((UINT64)(pv>>4)<<16)|((UINT64)pv<<32);
            }
        }
        if (!stock_cpu_controls_ready(vmcb,vector5)) { stock_uart("HV:CC:IC="); stock_uart_hex(FIELD(UINT64,IntControl)); stock_uart(":EX="); stock_uart_hex(FIELD(UINT64,ExitCode)); stock_uart(":C0="); stock_uart_hex(FIELD(UINT32,0xc0)); stock_uart(":V="); stock_uart_hex(FIELD(UINT32,0x14)); stock_uart("\r\n"); return "CPU CONTROLS CHANGED"; }
        FIELD(UINT32,0xc0)=0; /* never reuse cached VMCB fields */
        FIELD(UINT64,ExitCode)=~0ull;
        FIELD(UINT64,Info1)=FIELD(UINT64,Info2)=0;
        STOCK_XPROF_ENTER(run); /* stock_exit_profile.h: closes the previous exit's interval */
        StockEntryResult entered=stock_switch_enter(vmcb,xs,xcr0,&board.apic.tpr);
        if (entered==StockEntryRefused) return "CPU ENTRY REFUSED";
        ++run->entries;
        /* Snapshot before emulation, including a terminal fault or refusal. */
        run->exitcode=FIELD(UINT64,ExitCode); run->info1=FIELD(UINT64,Info1); run->info2=FIELD(UINT64,Info2);
        run->rip=FIELD(UINT64,Rip); run->cs_base=FIELD(UINT64,Cs+8); run->rcx=frame[1];
        if (stock_inject_vec<32u) { FIELD(UINT32,Exceptions)=0xffffffffu; stock_inject_vec=0xffffffffu; }
        if (entered==StockEntryFerrFreeze) return "FERR FREEZE";
        if (FIELD(UINT32,0x88)&(1u<<31)) {
            stock_uart("HV:ID:EX="); stock_uart_hex(FIELD(UINT64,ExitCode)); stock_uart(":EI="); stock_uart_hex(FIELD(UINT32,0x88));
            stock_uart(":I1="); stock_uart_hex(FIELD(UINT64,Info1)); stock_uart(":EV="); stock_uart_hex(FIELD(UINT32,0xa8)); stock_uart(":RIP="); stock_uart_hex(FIELD(UINT64,Rip));
            UINT64 idtb=FIELD(UINT64,0x488), pa3=0; StockDataWalk w3;
            static const unsigned idvec[5]={0,1,3,13,14};
            for (unsigned ii=0; ii<5; ++ii) {
                if (stock_data_walk(vmcb,idtb+idvec[ii]*16,FALSE,&w3) && q35_low_ram_span(&stock_ram,w3.gpa,16,&pa3)) {
                    stock_uart(":ID"); stock_uart_hex(idvec[ii]); stock_uart("="); stock_uart_hex(*(volatile UINT64 *)(UINTN)pa3); stock_uart("_"); stock_uart_hex(*(volatile UINT64 *)(UINTN)(pa3+8));
                }
            }
            stock_uart("\r\n");
            return "INTERRUPTED DELIVERY";
        }
        FIELD(UINT8,TlbControl)=0; /* prior request consumed; dispatch may set it again */
        UINT64 reason=FIELD(UINT64,ExitCode);
        ++stock_wire_stats.exits; /* reported by the wire diag op (slot 32) */
        STOCK_XPROF_EXIT(reason); /* per-EXITCODE count; same total as the line above */
        /* CR8 intercepts are very frequent in Windows memory-management
         * loops. Retire them before the clock/APIC/RTC work; sample wall
         * time every 256 entries so timers still progress. */
        if ((reason==0x08 || reason==0x18) && (FIELD(UINT16,Cs+2)&0x200)) {
            unsigned gpr=(unsigned)(FIELD(UINT64,Info1)&15);
            volatile UINT64 *reg=stock_cpu_gpr(vmcb,frame,gpr);
            if (reason==0x08) *reg=(board.apic.tpr>>4)&0xf;
            else board.apic.tpr=((UINT32)*reg&0xf)<<4;
            FIELD(UINT64,Rip)=FIELD(UINT64,NextRip);
            if ((run->entries&255ull)==0) {
                UINT64 tnow=__readmsr(0x40000020);
                if (tnow<run->last_clock || tnow-run->start_clock>~0ull/100) return "REFERENCE CLOCK";
                run->last_clock=tnow;
                UINT64 tns=(tnow-run->start_clock)*100;
                if (!stock_apic_advance(&board.apic,tns)) return "REFERENCE CLOCK";
                stock_rtc_tick(&board,tns,&rtc_next_ns);
                stock_ramfb_bind(&board); stock_scanout(tns);
            }
#if HV_WITH_EXIT_TRACE
            ++run->cpu;
#endif
            continue;
        }
        UINT64 now=__readmsr(0x40000020);
        if (now<run->last_clock || now-run->start_clock>~0ull/100) return "REFERENCE CLOCK";
        run->last_clock=now;
        /* Deliver LAPIC timer edges even while the guest is not halted. */
        UINT64 now_ns=(now-run->start_clock)*100;
        if (!stock_apic_advance(&board.apic,now_ns)) return "REFERENCE CLOCK";
        stock_rtc_tick(&board,now_ns,&rtc_next_ns);
        stock_ramfb_bind(&board); stock_scanout(now_ns);
        if (stock_probe_trace && stock_trace_exit<600 && reason!=0x6e &&
            !(reason==0x7b && (((FIELD(UINT64,Info1)>>16)&0xffffu)>=0x3f8u) && (((FIELD(UINT64,Info1)>>16)&0xffffu)<=0x3ffu))) {
            stock_trace_exit++;
            stock_uart("HV:EX:"); stock_uart_hex(reason); stock_uart(":RIP="); stock_uart_hex(FIELD(UINT64,Rip));
            stock_uart(":RAX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,0)); stock_uart(":RCX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,1)); stock_uart("\r\n");
        }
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
                stock_uart("HV:IOFAIL="); stock_uart_hex(FIELD(UINT64,Info1)); stock_uart(":"); stock_uart_hex(FIELD(UINT64,Rax)); stock_uart(":"); stock_uart_hex(FIELD(UINT64,Rip));
                stock_uart(":I2="); stock_uart_hex(FIELD(UINT64,Info2));
                stock_uart(":RCX="); stock_uart_hex(frame[1]); stock_uart(":RDX="); stock_uart_hex(frame[2]);
                 stock_uart(":RDI="); stock_uart_hex(frame[5]); stock_uart(":RFL="); stock_uart_hex(FIELD(UINT64,Flags)); stock_uart(":ST="); stock_uart_hex(stock_fw_cfg_refuse_stage);
                 stock_uart(":I1="); stock_uart_hex(FIELD(UINT64,Info1));
                 stock_uart(":E="); stock_uart_hex(stock_fw_cfg_expected);
                 stock_uart(":EX="); stock_uart_hex(FIELD(UINT64,ExitCode));
                 stock_uart(":NCR="); stock_uart_hex(FIELD(UINT64,NestedCr3));
                 stock_uart(":IT="); stock_uart_hex(board.item);
                 stock_uart(":PLM="); stock_uart_hex(stock_plain_long_mode(vmcb)?1u:0u);
                 if (stock_fw_cfg_refuse_stage==4) {
                    UINT64 g=stock_fw_cfg_last_gpa, w=g&~0x1fffffull;
                    UINT64 ti=stock_dxe_window_find(w);
                    stock_uart(":G="); stock_uart_hex(g); stock_uart(":T="); stock_uart_hex(ti);
                    stock_uart(":EX="); stock_uart_hex(stock_dxe_is_exec_any(g)?1u:0u);
                    if (ti) stock_uart(":LEAF="), stock_uart_hex(w01_table(vmcb,ti)[(g>>12)&511]);
                    stock_uart(":RWA="); stock_uart_hex(stock_ram_write_at(vmcb,g)?1u:0u);
                    stock_uart(":DXW="); stock_uart_hex(stock_dxe_ram_write_at(vmcb,g)?1u:0u);
                }
                stock_uart("\r\n");
                return "IOIO REFUSED";
            }
        } else {
            if (reason==0x78) {
                UINT64 nr=FIELD(UINT64,NextRip), ip=FIELD(UINT64,Rip);
                FIELD(UINT64,Rip)=(nr>ip && nr<=ip+15)?nr:ip+1;
                FIELD(UINT32,0x68)&=~1u; /* HLT retires the STI interrupt-shadow instruction */
                uint64_t ns=stock_elapsed_ns(run);
                if (!stock_apic_advance(&board.apic,ns)) return "GUEST HLT";
                { static unsigned hlt_log; if (hlt_log++<8) { stock_uart("HV:HLT:RIP="); stock_uart_hex(ip); stock_uart(":IF="); stock_uart_hex((FIELD(UINT64,Flags)>>9)&1); stock_uart(":SH="); stock_uart_hex(FIELD(UINT64,0x68)&1); stock_uart(":V="); stock_uart_hex(stock_apic_pending(&board.apic)); stock_uart("\r\n"); } }
                unsigned v=stock_apic_pending(&board.apic);
                if (!v) {
                    uint64_t deadline=stock_apic_deadline(&board.apic);
                    uint8_t hrb=(board.ram->cmos_written[0x0b]?board.ram->cmos[0x0b]:0x02u);
                    uint8_t hra=(board.ram->cmos_written[0x0a]?board.ram->cmos[0x0a]:0x26u);
                    BOOLEAN rtc_on=((hrb&0x40u) && (hra&0x0fu)>=1u && (hra&0x0fu)<=15u);
                    if (!deadline && !rtc_on) return "GUEST HLT";
                    for (;;) {
                        UINT64 nowt=__readmsr(0x40000020);
                        if (nowt<run->start_clock) return "REFERENCE CLOCK";
                        run->last_clock=nowt;
                        ns=(nowt-run->start_clock)*100;
                        if (!stock_apic_advance(&board.apic,ns)) return "GUEST HLT";
                        stock_rtc_tick(&board,ns,&rtc_next_ns);
                        stock_ramfb_bind(&board); stock_scanout(ns);
                        v=stock_apic_pending(&board.apic);
                        if (v) break;
                        if (deadline && ns>=deadline) break;
                    }
                    if (!v) v=stock_apic_pending(&board.apic);
                }
                if (v && stock_apic_accept(&board.apic,v)) {
                    FIELD(UINT64,IntControl)=(1ull<<24)|(1ull<<8)|((UINT64)(v>>4)<<16)|((UINT64)v<<32);
                }
                continue;
            }
            if (reason==~0ull) return "INVALID VMCB";
            if (reason>=0x40 && reason<0x60) {
                static unsigned gexc_log;
                unsigned vec=(unsigned)(reason-0x40);
                UINT32 err=(UINT32)FIELD(UINT64,Info1);
                BOOLEAN has_err=(vec==8||vec==10||vec==11||vec==12||vec==13||vec==14||vec==17||vec==21||vec==29||vec==30);
                unsigned op=0; UINT64 pa=0; StockDataWalk w;
                if (stock_data_walk(vmcb,FIELD(UINT64,Rip),FALSE,&w) && q35_low_ram_span(&stock_ram,w.gpa,1,&pa)) op=*(volatile UINT8 *)(UINTN)pa;
                if (gexc_log<8) {
                    UINT64 rsp=FIELD(UINT64,Rsp), ret=0, pa2=0; StockDataWalk wr;
                    if (stock_data_walk(vmcb,rsp,FALSE,&wr) && q35_low_ram_span(&stock_ram,wr.gpa,8,&pa2)) ret=*(volatile UINT64 *)(UINTN)pa2;
                    stock_uart("HV:EXC="); stock_uart_hex(vec); stock_uart(":RIP="); stock_uart_hex(FIELD(UINT64,Rip)); stock_uart(":I1="); stock_uart_hex(FIELD(UINT64,Info1)); stock_uart(":I2="); stock_uart_hex(FIELD(UINT64,Info2)); stock_uart(":OP="); stock_uart_hex(op); if (frame) { stock_uart(":RAX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,0)); stock_uart(":RBX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,3)); stock_uart(":RCX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,1)); }
                    stock_uart(":RSP="); stock_uart_hex(rsp); stock_uart(":RET="); stock_uart_hex(ret);
                    stock_uart(":CR3="); stock_uart_hex(FIELD(UINT64,Cr3)); stock_uart(":GPA="); stock_uart_hex(w.gpa); stock_uart(":RFL="); stock_uart_hex(FIELD(UINT64,Flags)); stock_uart(":DR6="); stock_uart_hex(FIELD(UINT64,Dr6)); stock_uart(":DR7="); stock_uart_hex(FIELD(UINT64,Dr7)); stock_uart(":TPR="); stock_uart_hex(board.apic.tpr);
                    UINT64 pab=0;
                    if (q35_low_ram_span(&stock_ram,w.gpa,16,&pab)) { stock_uart(":B="); stock_uart_hex(*(volatile UINT64 *)(UINTN)pab); stock_uart("_"); stock_uart_hex(*(volatile UINT64 *)(UINTN)(pab+8)); }
                    stock_uart("\r\n"); ++gexc_log;
                }
                if (vec==3 && op==0xcc) FIELD(UINT64,Rip)=FIELD(UINT64,Rip)+1;
                if (vec==14) FIELD(UINT64,0x640)=FIELD(UINT64,Info2); /* guest linear fault address */
                FIELD(UINT32,0xa8)=vec|(3u<<8)|(has_err?(1u<<11):0u)|(1u<<31);
                FIELD(UINT32,0xac)=has_err?err:0u;
                FIELD(UINT32,Exceptions)=0xffffffffu & ~(1u<<vec);
                stock_inject_vec=vec;
                continue;
            }
            if (reason>=0x20 && reason<0x28) {
                unsigned n=(unsigned)(reason&7), gpr=(unsigned)(FIELD(UINT64,Info1)&15);
                volatile UINT64 *reg=stock_cpu_gpr(vmcb,frame,gpr);
                *reg=(n==6)?FIELD(UINT64,Dr6):((n==7)?FIELD(UINT64,Dr7):0);
                FIELD(UINT64,Rip)=FIELD(UINT64,NextRip);
#if HV_WITH_EXIT_TRACE
                ++run->cpu;
#endif
                continue;
            }
            if (reason>=0x30 && reason<0x38) {
                unsigned n=(unsigned)(reason&7), gpr=(unsigned)(FIELD(UINT64,Info1)&15);
                UINT64 v=*stock_cpu_gpr(vmcb,frame,gpr);
                if (n==6) FIELD(UINT64,Dr6)=v;
                else if (n==7) { if (v&0xffu) return "DEBUG BREAKPOINT"; FIELD(UINT64,Dr7)=v; }
                else if (n>=4) return "DR4/DR5";
                FIELD(UINT64,Rip)=FIELD(UINT64,NextRip);
#if HV_WITH_EXIT_TRACE
                ++run->cpu;
#endif
                continue;
            }
            if (reason==0x7c) {
                UINT64 dir=FIELD(UINT64,Info1);
                UINT32 msr=(UINT32)*stock_cpu_gpr(vmcb,frame,1);
                if (msr==0x10u) {
                    UINT64 base=(run->last_clock-run->start_clock)*25ull;
                    if (dir==0) {
                        UINT64 tsc=base+tsc_bias;
                        *stock_cpu_gpr(vmcb,frame,0)=(UINT32)tsc;
                        *stock_cpu_gpr(vmcb,frame,2)=(UINT32)(tsc>>32);
                    } else {
                        UINT64 val=((UINT64)(UINT32)*stock_cpu_gpr(vmcb,frame,2)<<32)|(UINT32)*stock_cpu_gpr(vmcb,frame,0);
                        tsc_bias=val-base;
                    }
                    FIELD(UINT64,Rip)=FIELD(UINT64,NextRip);
#if HV_WITH_EXIT_TRACE
                    ++run->cpu;
#endif
                    continue;
                }
            }
            if (reason==0x6e) {
                UINT64 ref=__readmsr(0x40000020);
                if (ref<run->start_clock || ref-run->start_clock>~0ull/25ull) return "TSC CLOCK";
                run->last_clock=ref;
                UINT64 tsc=(ref-run->start_clock)*25ull+tsc_bias;
                *stock_cpu_gpr(vmcb,frame,0)=(UINT32)tsc;
                *stock_cpu_gpr(vmcb,frame,2)=(UINT32)(tsc>>32);
                FIELD(UINT64,Rip)=FIELD(UINT64,NextRip);
#if HV_WITH_EXIT_TRACE
                ++run->cpu;
#endif
                continue;
            }
             if (reason==0x08 || reason==0x18) {
                 if (!(FIELD(UINT16,Cs+2)&0x200)) return "CR8 OUTSIDE LONG MODE";
                unsigned gpr=(unsigned)(FIELD(UINT64,Info1)&15);
                volatile UINT64 *reg=stock_cpu_gpr(vmcb,frame,gpr);
                if (reason==0x08) *reg=(board.apic.tpr>>4)&0xf;
                else board.apic.tpr=((UINT32)*reg&0xf)<<4;
                FIELD(UINT64,Rip)=FIELD(UINT64,NextRip);
#if HV_WITH_EXIT_TRACE
                ++run->cpu;
#endif
                continue;
            }
            UINT64 wire_before=stock_wire_stats.wire_requests;
            int cpu_ok=stock_cpu_exit(vmcb,frame);
            /* Guest receipt: one line per consumed diagnostic-wire request,
             * with the guest's CPL and CR3 so a CPL3 line identifies an L2
             * user process (stock_hypercall.h). */
            if (stock_wire_stats.wire_requests!=wire_before) {
                stock_uart("HV:WIRE:RCX="); stock_uart_hex(stock_wire_stats.wire_last_rcx);
                stock_uart(":R10="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,10));
                stock_uart(":RAX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,0));
                stock_uart(":CPL="); stock_uart_hex(FIELD(UINT8,0x4cb));
                stock_uart(":CR3="); stock_uart_hex(FIELD(UINT64,Cr3));
                stock_uart("\r\n");
            }
            if (!cpu_ok) {
                stock_uart("HV:UNH:EX="); stock_uart_hex(reason); stock_uart(":RIP="); stock_uart_hex(FIELD(UINT64,Rip)); stock_uart(":INFO1="); stock_uart_hex(FIELD(UINT64,Info1)); stock_uart(":RCX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,1)); stock_uart(":RAX="); stock_uart_hex(*stock_cpu_gpr(vmcb,frame,0));
                if (reason==0x7f) {
                    stock_uart(":IDTB="); stock_uart_hex(FIELD(UINT64,0x488)); stock_uart(":IDTL="); stock_uart_hex(FIELD(UINT32,0x484));
                    stock_uart(":CS="); stock_uart_hex(FIELD(UINT16,Cs)); stock_uart(":RFL="); stock_uart_hex(FIELD(UINT64,Flags));
                    stock_uart(":CR0="); stock_uart_hex(FIELD(UINT64,Cr0)); stock_uart(":CR4="); stock_uart_hex(FIELD(UINT64,Cr4));
                    StockDataWalk w; UINT64 pa0=0;
                    stock_uart(":CR2="); stock_uart_hex(FIELD(UINT64,0x640));
                    if (stock_data_walk(vmcb,FIELD(UINT64,Rip),FALSE,&w) && q35_low_ram_span(&stock_ram,w.gpa,16,&pa0))
                        stock_uart(":CODE="), stock_uart_hex(*(volatile UINT64 *)(UINTN)pa0), stock_uart("_"), stock_uart_hex(*(volatile UINT64 *)(UINTN)(pa0+8));
                    {
                        UINT64 idtb=FIELD(UINT64,0x488);
                        static const UINT64 dbgvecs[3]={3,13,14};
                        for (unsigned di=0; di<3; ++di) {
                            UINT64 g=idtb+dbgvecs[di]*16;
                            if (!stock_data_walk(vmcb,g,FALSE,&w) || !q35_low_ram_span(&stock_ram,w.gpa,16,&pa0)) continue;
                            const UINT8 *d=(const UINT8 *)(UINTN)pa0;
                            UINT64 lo=*(const UINT64 *)d, hi=*(const UINT64 *)(d+8);
                            UINT32 o=(UINT32)(lo&0xffffu)|((UINT32)((lo>>48)&0xffffu)<<16);
                            UINT64 h=((UINT64)(UINT32)(hi&0xffffffffu)<<32)|o;
                            stock_uart(":ID"); stock_uart_hex(dbgvecs[di]); stock_uart("="); stock_uart_hex(lo); stock_uart("_"); stock_uart_hex(hi);
                            stock_uart(":H"); stock_uart_hex(dbgvecs[di]); stock_uart("="); stock_uart_hex(h);
                        }
                    }
                    UINT64 rsp=*stock_cpu_gpr(vmcb,frame,4);
                    if (stock_data_walk(vmcb,rsp,FALSE,&w) && q35_low_ram_span(&stock_ram,w.gpa,8,&pa0))
                        stock_uart(":STK="), stock_uart_hex(*(volatile UINT64 *)(UINTN)pa0);
                }
                stock_uart("\r\n"); return "UNHANDLED CPU EXIT";
            }
#if HV_WITH_EXIT_TRACE
            ++run->cpu;
#endif
        }
    }
    if (run->entries) { stock_uart("HV:LIMIT:EX="); stock_uart_hex(run->exitcode); stock_uart(":RIP="); stock_uart_hex(run->rip);
        stock_uart(":I1="); stock_uart_hex(run->info1); stock_uart(":I2="); stock_uart_hex(run->info2);
        stock_uart(":ST="); stock_uart_hex(run->start_clock); stock_uart(":LT="); stock_uart_hex(run->last_clock);
        stock_uart(":NOW="); stock_uart_hex(__readmsr(0x40000020)); stock_uart("\r\n"); }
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
    STOCK_XPROF_STOP(); /* serial HV:XPROF table of the whole run */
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
