/** @file Stopped-BSP fw_cfg REP INSB for the stock x64 firmware board.
 * AMD APM vol. 2 §§5.4.2, 15.10.2–3 and vol. 3 INS. No host port I/O.
 */
#ifndef HV_STOCK_FW_CFG_INS_H
#define HV_STOCK_FW_CFG_INS_H
#include "stock_data_walk.h"

/* A and D updates are guest-visible. Stage only addresses resolved through
 * owned writable NPT leaves. Commit before the byte itself: RDI may alias a
 * paging entry. No DMA or running peer is allowed to race this walk. */
typedef struct { StockDataWalk walk; UINT8 *byte; } StockInsWrite;
static int stock_ins_store(void *context, uint8_t byte)
{
    StockInsWrite *w=context;
    stock_data_commit(&w->walk,TRUE);
    *w->byte=byte;
    return 1;
}

typedef enum { StockInsRefused, StockInsMore, StockInsRetired } StockInsResult;

/** Account for at most one element from a hardware IOIO exit. frame is the
 * private RunGprGuest bank (RCX/RDX/RDI slots 1/2/5). Require CPL0 64-bit
 * code/addressing, ordinary four-level paging, no active debug trap, shadow,
 * or extended protection mode. ES base is ignored in 64-bit code. A refusal
 * is a terminal, not injected #PF or permission to skip the instruction.
 * More leaves RIP on REP; either honor pending events or resume the same
 * instruction. Retired uses IOIO EXITINFO2, never the operand GPA or nRIP
 * from a different exit. No guest count controls a host loop. */
static StockInsResult stock_fw_cfg_rep_insb(UINT8 *vmcb, StockPeiPorts *board, UINT64 frame[14])
{
    enum { Ioio=0x7b };
    const UINT64 fw_input=(0x511ull<<16)|(1u<<9)|0x1du; /* A64 SZ8 REP STR IN, ES */
    if (!vmcb || !frame || !board || board->ram!=&stock_ram || !stock_ram.backing_pa ||
        FIELD(UINT64,NpEnable)!=1 || FIELD(UINT64,NestedCr3)!=(UINTN)w01_page(vmcb,Pml4) ||
        FIELD(UINT64,ExitCode)!=Ioio || FIELD(UINT64,Info1)!=fw_input || (UINT16)frame[2]!=0x511 ||
        !stock_plain_long_mode(vmcb)) return StockInsRefused;
    UINT64 ip=FIELD(UINT64,Rip), next=FIELD(UINT64,Info2);
    if (!stock_canonical48(ip) || !stock_canonical48(next) || next<=ip || next-ip>15)
        return StockInsRefused;
    if (frame[1]) {
        StockInsWrite write;
        if (!stock_data_walk(vmcb,frame[5],TRUE,&write.walk) ||
            !(write.byte=stock_ram_write_at(vmcb,write.walk.gpa)) ||
            !stock_fw_cfg_input(board,stock_ins_store,&write)) return StockInsRefused;
        frame[5]+=FIELD(UINT64,Flags)&(1u<<10)?~0ull:1ull;
        if (--frame[1]) return StockInsMore;
    }
    FIELD(UINT64,Rip)=next;
    return StockInsRetired;
}
#endif
