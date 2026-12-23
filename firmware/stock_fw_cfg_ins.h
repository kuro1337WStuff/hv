/** @file Stopped-BSP fw_cfg REP INSB for the stock x64 firmware board.
 * AMD APM vol. 2 §§5.4.2, 15.10.2–3 and vol. 3 INS. No host port I/O.
 */
#ifndef HV_STOCK_FW_CFG_INS_H
#define HV_STOCK_FW_CFG_INS_H
#include "stock_data_walk.h"
#include "stock_event.h"
#include "stock_breakpoint.h"
#include "stock_gpr.h"
#include "stock_last_call.h"

/* A and D updates are guest-visible. Stage only addresses resolved through
 * owned writable NPT leaves. Commit before the byte itself: RDI may alias a
 * paging entry. No DMA or running peer is allowed to race this walk. */
typedef struct { StockDataWalk walk; UINT8 *byte; } StockInsWrite;
static UINT8 *(*stock_fw_cfg_alt_write)(UINT8 *vmcb, StockArena *arena, UINT64 gpa);
static inline UINT8 *stock_fw_cfg_write_at(UINT8 *vmcb, StockArena *arena, UINT64 gpa)
{
    UINT8 *p=stock_ram_write_at(vmcb,arena,gpa);
    if (!p && stock_fw_cfg_alt_write) p=stock_fw_cfg_alt_write(vmcb,arena,gpa);
    return p;
}
static int stock_ins_store(void *context, uint8_t byte)
{
    StockInsWrite *w=context;
    stock_data_commit(&w->walk,TRUE);
    *w->byte=byte;
    return 1;
}

typedef enum { StockInsRefused, StockInsMore, StockInsRetired } StockInsResult;
/** StockFwCfgLast.stage of the refusal by stock_event_step_refused(): a debug
 * trap is due behind the element and another event is queued already. Refused
 * before any byte moves. */
enum { StockInsStageStep=6 };
/** Breakpoints one element hits: port 511h and its byte in memory. The segment
 * bases of ES and DS are 0 in 64-bit mode. A count of zero accesses nothing. */
static inline unsigned stock_ins_hits(UINT8 *vmcb, UINT64 count, StockAccessKind memory, UINT64 at)
{
    return count ? stock_breakpoint_hits(vmcb,StockAccessIo,0x511,1)|stock_breakpoint_hits(vmcb,memory,at,1) : 0;
}

/** Account for at most one element from a hardware IOIO exit. frame is the
 * private RunGprGuest bank (RCX/RDX/RDI slots 1/2/5). Require CPL0 64-bit
 * code/addressing, ordinary four-level paging, no extended
 * protection mode (stock_completing_long_mode). ES base is ignored in 64-bit
 * code. A refusal is a terminal, not injected #PF or permission to skip the
 * instruction. More leaves RIP on REP; either honor pending events or resume
 * the same instruction. Retired completes it (stock_event_insn_done) with
 * IOIO EXITINFO2 as the next RIP, never the operand GPA or nRIP from a
 * different exit. No guest count controls a host loop.
 * With RFLAGS.TF set or a breakpoint hit, the #DB comes behind each element,
 * with RIP still on REP while elements are left (APM vol. 2 Table 13-2, p. 869,
 * and p. 871); a processor may report a data breakpoint later (p. 870).
 * RFLAGS.RF is left as it is then: p. 517 sets it for an interrupted string
 * instruction, p. 713 clears it for a #DB. Without a trap More leaves the
 * interrupt shadow and the event queue alone.
 * @param last   the stopped vCPU's record (stock_last_call.h).
 * @param events the same vCPU's event state. */
static StockInsResult stock_fw_cfg_rep_insb(UINT8 *vmcb, StockArena *arena, StockPeiPorts *board, UINT64 frame[14],
                                            StockFwCfgLast *last, StockEvents *events)
{
    enum { Ioio=0x7b };
    const UINT64 fw_input=(0x511ull<<16)|(1u<<9)|0x1du; /* A64 SZ8 REP STR IN, ES */
    if (!vmcb || !arena || !frame || !board || board->ram!=&stock_ram || !stock_ram.backing_pa ||
        FIELD(UINT64,NpEnable)!=1 || FIELD(UINT64,NestedCr3)!=(UINTN)w01_page(arena,Pml4) ||
        FIELD(UINT64,ExitCode)!=Ioio || FIELD(UINT64,Info1)!=fw_input || (UINT16)frame[2]!=0x511 ||
        !stock_completing_long_mode(vmcb)) { last->stage=1; return StockInsRefused; }
    UINT64 ip=FIELD(UINT64,Rip), next=FIELD(UINT64,Info2);
    if (!stock_canonical48(ip) || !stock_canonical48(next) || next<=ip || next-ip>15) { last->stage=2; return StockInsRefused; }
    const unsigned hits=stock_ins_hits(vmcb,frame[1],StockAccessWrite,frame[5]);
    if (stock_event_step_refused(events,vmcb,hits)) { last->stage=StockInsStageStep; return StockInsRefused; }
    if (frame[1]) {
        StockInsWrite write;
        if (!stock_data_walk(vmcb,arena,frame[5],TRUE,&write.walk)) { last->stage=3; return StockInsRefused; }
        last->gpa=write.walk.gpa;
        write.byte=stock_fw_cfg_write_at(vmcb,arena,write.walk.gpa);
        if (!write.byte) { last->stage=4; return StockInsRefused; }
        if (!stock_fw_cfg_input(board,stock_ins_store,&write)) { last->stage=5; return StockInsRefused; }
        last->stage=0;
        frame[5]+=FIELD(UINT64,Flags)&(1u<<10)?~0ull:1ull;
        if (--frame[1]) { stock_event_debug_trap(events,vmcb,hits); return StockInsMore; }
    }
    return stock_event_insn_done(events,vmcb,next,hits) ? StockInsRefused : StockInsRetired;
}

/** Account for QemuRamfbDxe's `rep outsb` configuration stream on fw_cfg
 * port 0x511. The pinned OVMF ramfb driver calls this PIO path because the
 * board advertises fw_cfg revision 1 (no DMA). Read exactly one byte from
 * the guest's DS:RSI stream per exit, validate the destination mapping, then
 * pass it to the board-private 28-byte latch. Completion, TF and the other
 * preconditions are those of stock_fw_cfg_rep_insb().
 * @param last   the stopped vCPU's record (stock_last_call.h).
 * @param events the same vCPU's event state. */
static StockInsResult stock_fw_cfg_rep_outsb(UINT8 *vmcb, StockArena *arena, StockPeiPorts *board,
                                             UINT64 frame[14], StockFwCfgLast *last, StockEvents *events)
{
    enum { Ioio=0x7b };
    /* AMD APM vol. 2 §15.10.2 Fig. 15-2: A64=bit9, SZ8=bit4,
     * REP=bit3, STR=bit2, OUT means TYPE bit0=0. */
    const UINT64 fw_output=UINT64_C(0x05110e1c);
    last->expected=fw_output;
    if (!vmcb || !arena || !frame || !board || board->ram!=&stock_ram || !stock_ram.backing_pa ||
         FIELD(UINT64,NpEnable)!=1 || FIELD(UINT64,NestedCr3)!=(UINTN)w01_page(arena,Pml4) ||
         FIELD(UINT64,ExitCode)!=Ioio || FIELD(UINT64,Info1)!=fw_output ||
         (UINT16)frame[2]!=0x511 || !stock_completing_long_mode(vmcb)) {
         last->stage=1;
         return StockInsRefused;
     }
    UINT64 ip=FIELD(UINT64,Rip), next=FIELD(UINT64,Info2);
    if (!stock_canonical48(ip) || !stock_canonical48(next) ||
        next<=ip || next-ip>15) { last->stage=2; return StockInsRefused; }
    /* OUTSB reads DS:RSI (AMD APM vol. 3, OUTS); INSB above writes ES:RDI.
     * Resolve RSI through the shared operand map, not a literal slot. */
    volatile UINT64 *rsi=stock_cpu_gpr(vmcb,frame,6);
    const unsigned hits=stock_ins_hits(vmcb,frame[1],StockAccessRead,*rsi);
    if (stock_event_step_refused(events,vmcb,hits)) { last->stage=StockInsStageStep; return StockInsRefused; }
    if (frame[1]) {
        StockDataWalk read;
        if (!stock_data_walk(vmcb,arena,*rsi,FALSE,&read)) {
            last->stage=3; return StockInsRefused;
        }
        last->gpa=read.gpa;
        UINT64 pa=0;
        if (!q35_low_ram_span(&stock_ram,read.gpa,1,&pa)) {
            last->stage=4; return StockInsRefused;
        }
        if (!stock_fw_cfg_ramfb_write(board,*(volatile UINT8 *)(UINTN)pa)) {
            last->stage=5; return StockInsRefused;
        }
        stock_data_commit(&read,FALSE);
        last->stage=0;
        *rsi+=FIELD(UINT64,Flags)&(1u<<10)?~0ull:1ull;
        if (--frame[1]) { stock_event_debug_trap(events,vmcb,hits); return StockInsMore; }
    }
    return stock_event_insn_done(events,vmcb,next,hits) ? StockInsRefused : StockInsRetired;
}
#endif
