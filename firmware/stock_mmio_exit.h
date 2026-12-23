/** @file Stopped BSP data-fault retirement for guest-private MMIO providers.
 * AMD APM vol. 2 §§15.10, 15.25.7, Appendix B; vol. 3 MOV and MOVZX.
 */
#ifndef HV_STOCK_MMIO_EXIT_H
#define HV_STOCK_MMIO_EXIT_H
#include "hv_config.h"
#include "stock_data_walk.h"
#include "stock_event.h"
#include "stock_breakpoint.h"
#include "stock_gpr.h"
#include "stock_last_call.h"

/** Retire one supported register-indirect MOV or MOVZX on the stopped BSP.
 * @param vmcb VMCB containing the fresh hardware #NPF and decode bytes.
 * @param arena Base of the control arena that holds the active NPT.
 * @param b Guest-private device provider bound to the active RAM owner.
 * @param apic Local APIC of the vCPU that stopped.
 * @param frame Software GPR bank belonging to the same exit.
 * @param svm_features Trusted host CPUID 8000000Ah:EDX (DecodeAssists).
 * @param last That vCPU's record of the call (stock_last_call.h).
 * @return TRUE only after a complete device transaction and retirement.
 *
 * Accept only a final, not-present data access in a hole of our active NPT.
 * Decode assists are trusted only for this exit, on sealed executing pages
 * with one stopped vCPU and no DMA. Resolve the actual guest linear operand;
 * neither RIP, nRIP nor the fault GPA identifies a device by itself. Provider
 * refusal leaves the GPRs, RIP and staged guest paging A/D bits untouched.
 *
 * The access is retired inside this one call or not at all: nothing is
 * carried to a later exit. `last` describes this call only and is reset at
 * its start. A retired access is completed by stock_event_insn_done() on
 * `events`, the stopped vCPU's event state.
 */
#if HV_STOCK_SMP >= 2 && HV_DBG_NPT
/** Walks printed as HV:MW:LV on a board with several vCPUs, where a refused
 * walk can be resumed (stock_mmio_rewalk(), stock_uefi.h) and come again. */
static UINT32 stock_mmio_walk_logs;
#define STOCK_MMIO_WALK_LOGS 4u
#endif
static BOOLEAN stock_mmio_mov_exit(UINT8 *vmcb, StockArena *arena, StockPeiPorts *b, StockXapic *apic, UINT64 frame[14],
                                   UINT32 svm_features, StockMmioLast *last, StockEvents *events)
{
    last->stage=0; last->va=0; last->wgpa=0;
    if (!vmcb || !arena || !frame || !b || !events || b->ram!=&stock_ram || !stock_ram.backing_pa ||
        !(svm_features&(1u<<7)) || FIELD(UINT64,ExitCode)!=0x400 ||
        (FIELD(UINT32,0x88)&(1u<<31)) || !stock_completing_long_mode(vmcb) ||
        FIELD(UINT64,NpEnable)!=1 || FIELD(UINT64,NestedCr3)!=(UINTN)w01_page(arena,Pml4)) return FALSE;
    UINT64 fault=FIELD(UINT64,Info1), gpa=FIELD(UINT64,Info2);
    last->stage=1; last->va=0; last->wgpa=0;
    /* Only the top 1 GiB directory below private flash can supply a device
     * hole. Reject RAM/flash even if a corrupt PDE was changed to zero.
     * Which registers actually decode in the hole is the board's decision. */
    UINT64 *root=w01_table(arena,Pml4);
    UINT64 *pdpt=w01_table(arena,W01Pdpt);
    if ((fault&~6ull)!=(1ull<<32) ||
        (root[0]&~0x20ull)!=((UINTN)w01_page(arena,W01Pdpt)|7ull)) return FALSE;
    BOOLEAN hole=FALSE;
    if (gpa>=0x80000000ull && gpa<0xC0000000ull) {
        hole=(pdpt[2]&~0x20ull)==0;
    } else if (gpa>=0xC0000000ull && gpa<W01_FLASH_GPA) {
        hole=(pdpt[3]&~0x20ull)==((UINTN)w01_page(arena,W01PdFlash)|7ull) &&
             w01_table(arena,W01PdFlash)[(gpa>>21)&511]==0;
    }
    if (!hole) return FALSE;
    last->stage=2;

    unsigned count=FIELD(UINT8,0xd0), length=0, rex=0;
    if (count<2 || count>15) return FALSE;
    const volatile UINT8 *insn=vmcb+0xd1;
    BOOLEAN word=insn[length]==0x66;
    if (word) ++length;
    if ((insn[length]&0xf8)==0x40) rex=insn[length++]; /* no REX.W */
    if (count-length<2) return FALSE;
    unsigned op=insn[length++], bytes=word?2u:4u;
    BOOLEAN extend=op==0x0f, immediate=(op==0xc7 || op==0xc6), store=op==0x89 || op==0x88 || immediate;
    if (extend) {
        if (word || count-length<2) return FALSE;
        op=insn[length++];
        if (op!=0xb6 && op!=0xb7) return FALSE;
        bytes=op==0xb6?1u:2u; /* MOVZX r32,r/m8 or r/m16 */
    } else if (op==0x88 || op==0x8a) {
        if (word) return FALSE;
        bytes=1;
    } else if (op==0xc6) {
        if (word) return FALSE;
        bytes=1;
    } else if (op==0xc7) {
        bytes=word?2u:4u;
    } else if (op!=0x89 && op!=0x8b) return FALSE;
    if (rex&8u) return FALSE; /* no REX.W 64-bit data */
    unsigned m=insn[length++], mod=m>>6, rm=m&7u, r=(m>>3)&7u;
    if (mod==3 || store!=((fault&2)!=0)) return FALSE;
    if (immediate && r!=0) return FALSE;
    int base_reg=-1, index_reg=-1;
    UINT32 scale=1;
    BOOLEAN rip_rel=FALSE, disp32=FALSE, disp8=FALSE;
    if (rm==4) {
        if (count-length<1) return FALSE;
        unsigned sib=insn[length++];
        unsigned ss=sib>>6, idx=(sib>>3)&7u, bc=sib&7u;
        scale=1u<<ss;
        if (!(idx==4u && !(rex&2u))) index_reg=(int)(idx | ((rex&2u)?8u:0u));
        if (mod==0 && bc==5u) { base_reg=-1; disp32=TRUE; }
        else {
            base_reg=(int)(bc | ((rex&1u)?8u:0u));
            if (mod==1) disp8=TRUE; else if (mod==2) disp32=TRUE;
        }
    } else if (mod==0 && rm==5u) {
        rip_rel=TRUE; disp32=TRUE;
    } else {
        base_reg=(int)(rm | ((rex&1u)?8u:0u));
        if (mod==1) disp8=TRUE; else if (mod==2) disp32=TRUE;
    }
    INT64 disp=0;
    if (disp8) {
        if (count-length<1) return FALSE;
        disp=(INT64)(INT8)insn[length];
        ++length;
    }
    if (disp32) {
        if (count-length<4) return FALSE;
        UINT32 d32=(UINT32)insn[length] | ((UINT32)insn[length+1]<<8) |
                   ((UINT32)insn[length+2]<<16) | ((UINT32)insn[length+3]<<24);
        disp=(INT64)(INT32)d32;
        length+=4;
    }
    UINT32 imm=0;
    if (immediate) {
        if (count-length<bytes) return FALSE;
        for (unsigned bi=0; bi<bytes; ++bi) imm |= ((UINT32)insn[length+bi]) << (8u*bi);
        length+=bytes;
    }
    if (!rex && !extend && bytes==1 && r>=4) return FALSE; /* AH..BH are not SPL..DIL */
    UINT64 ip=FIELD(UINT64,Rip), next=ip+length;
    if (next<=ip || !stock_canonical48(ip) || !stock_canonical48(next)) return FALSE;
    UINT64 va=0;
    if (rip_rel) va=next+(UINT64)disp;
    else {
        if (base_reg>=0) va += *stock_cpu_gpr(vmcb,frame,(unsigned)base_reg);
        if (index_reg>=0) va += *stock_cpu_gpr(vmcb,frame,(unsigned)index_reg)*(UINT64)scale;
        va += (UINT64)disp;
    }
    /* Natural alignment of 1/2/4 bytes implies the whole operand fits in
     * the translated 4 KiB page, including at the top of address space. */
    StockDataWalk walk;
    last->va=va; last->wgpa=0; last->stage=3;
    if ((va&(bytes-1)) || !stock_data_walk(vmcb,arena,va,store,&walk)) {
#ifdef HV_STOCK_UEFI
#if HV_STOCK_SMP >= 2 && HV_DBG_NPT
        if (b->vcpus<2 || (stock_mmio_walk_logs<STOCK_MMIO_WALK_LOGS && ++stock_mmio_walk_logs))
#endif
        HV_LOG_NPT(
        UINT64 cr3pa=FIELD(UINT64,Cr3)&0x000ffffffffff000ull;
        for (unsigned s=39;;s-=9) {
            UINT64 slot=cr3pa+((va>>s)&511)*8;
            const UINT64 *p=(const UINT64 *)stock_ram_write_at(vmcb,arena,slot);
            stock_uart("HV:MW:LV="); stock_uart_hex(s);
            stock_uart(":GPA="); stock_uart_hex(slot);
            stock_uart(":RAW="); stock_uart_hex(p?*p:~0ull);
            stock_uart(p?":OK\r\n":":REFUSED\r\n");
            if (!p || !(*p&1) || (*p&0x80) || s==12) break;
            cr3pa=*p&0x000ffffffffff000ull;
        }
        );
#endif
        last->stage=4; return FALSE;
    }
    last->wgpa=walk.gpa;
    if (walk.gpa!=gpa) { last->stage=5; return FALSE; }
    /* The DS base is 0 in 64-bit mode, so the operand address is linear. */
    const unsigned hits=stock_breakpoint_hits(vmcb,store ? StockAccessWrite : StockAccessRead,va,bytes);
    if (stock_event_step_refused(events,vmcb,hits)) return FALSE;
    volatile UINT64 *reg=0;
    UINT32 mask=bytes==4?0xffffffffu:(bytes==2?0xffffu:0xffu);
    UINT32 value=0;
    if (immediate) value=imm;
    else {
        reg=stock_cpu_gpr(vmcb,frame,r+((rex&4u)<<1));
        value=store?((UINT32)*reg&mask):0;
    }
    HV_LOG_EVENT( if (store && gpa>=0xFEE00000ull && gpa<0xFEE01000ull) {
        static unsigned apicw_log;
        if (apicw_log<4) {
            ++apicw_log;
            stock_uart("HV:APICW="); stock_uart_hex(gpa); stock_uart(":"); stock_uart_hex(value);
            stock_uart(":"); stock_uart_hex(bytes); stock_uart("\r\n");
        }
    } );
    if (!stock_pei_mmio(b,apic,gpa,bytes,!store,&value)) { last->stage=6; return FALSE; }
    stock_data_commit(&walk,store);
    if (!store) {
        if (extend || bytes==4) *reg=value; /* destination r32 clears high half */
        else *reg=(*reg&~(UINT64)mask)|value; /* r8/r16 preserve upper bits */
    }
    return !stock_event_insn_done(events,vmcb,next,hits);
}
#endif
