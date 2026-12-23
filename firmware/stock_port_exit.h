/** @file Stock BSP IN/OUT retirement. AMD APM vol. 2 §15.10.2–15.10.3.
 * No host port, guest pointer, or instruction bytes are used. */
#ifndef HV_STOCK_PORT_EXIT_H
#define HV_STOCK_PORT_EXIT_H
#include "stock_event.h"
#include "stock_fw_cfg_ins.h"
#include "stock_exit_ioio.h"
#include "stock_last_call.h"

/* The observation image of the processor start (HV_APSTART_OBSERVE,
 * hv_config.h) has a second caller, which judges the processor state itself and
 * passes `judged`: a started vCPU before 64-bit mode. The string forms stay
 * refused there, by their own handlers' mode check. */
#if HV_APSTART_OBSERVE
#define STOCK_PORT_STATE(vmcb) (judged || stock_completing_long_mode(vmcb))
#else
#define STOCK_PORT_STATE(vmcb) stock_completing_long_mode(vmcb)
#endif
/** Service one intercepted CPL0 port instruction from the stock x64 board.
 * EXITINFO1 is decoded by stock_ioio_decode (direction, port, operand size,
 * string/REP form, address size, segment); EXITINFO2 is the following RIP
 * for IOIO only (nRIP is not used). Byte/word IN preserve other RAX bits;
 * dword IN zero-extends. String forms are served only as the two fw_cfg
 * streams on port 511h (REP INSB to ES:RDI, REP OUTSB from DS:RSI, 64-bit
 * addressing) under their bounded guest translation contract. Returns FALSE
 * for anything else: a malformed or unsupported EXITINFO1, a mode other
 * than 64-bit CPL0 (stock_completing_long_mode), an implausible EXITINFO2 or
 * a port the board refuses. A refusal neither retires nor changes RAX and
 * records its name in `last->refusal`; the caller stops. A served access is
 * completed by stock_event_insn_done(), with the I/O breakpoints it hit; a REP
 * string with elements left is not, and leaves RIP alone, and without a debug
 * trap behind the element the interrupt shadow and the event queue too.
 * @param vmcb VMCB of the stopped vCPU.
 * @param arena base of the control arena; only the string forms reach it.
 * @param last   the stopped vCPU's record (stock_last_call.h).
 * @param events the same vCPU's event state. */
#if HV_APSTART_OBSERVE
static BOOLEAN stock_port_exit_as(UINT8 *vmcb, StockArena *arena, StockPeiPorts *board, UINT64 frame[14], StockPortLast *last,
                                  StockEvents *events, BOOLEAN judged)
#else
static BOOLEAN stock_port_exit(UINT8 *vmcb, StockArena *arena, StockPeiPorts *board, UINT64 frame[14], StockPortLast *last,
                               StockEvents *events)
#endif
{
    last->refusal="IOIO PRECONDITION";
    if (!vmcb || !arena || !frame || !board || !events || board->ram!=&stock_ram || FIELD(UINT64,ExitCode)!=0x7b ||
        (FIELD(UINT32,0x88)&(1u<<31)) || !STOCK_PORT_STATE(vmcb)) return FALSE;
    StockIoio io;
    last->refusal=stock_ioio_decode(FIELD(UINT64,Info1),&io);
    /* A string form refused before the fw_cfg handlers run reports their
     * stage 1 (EXITINFO1 mismatch), not a stale stage from an earlier exit. */
    if (last->refusal) { if (FIELD(UINT64,Info1)&0xc) last->fw_cfg.stage=1; return FALSE; }
    if (io.string) {
        /* The fw_cfg handlers compare the whole EXITINFO1 again; this names
         * the form they would refuse. */
        last->refusal="IOIO STRING FORM";
        if (!io.rep || io.bytes!=1 || io.address_bytes!=8 || io.port!=0x511 || io.segment!=(io.in?0:3)) {
            last->fw_cfg.stage=1;
            return FALSE;
        }
        if ((io.in ? stock_fw_cfg_rep_insb(vmcb,arena,board,frame,&last->fw_cfg,events)
                   : stock_fw_cfg_rep_outsb(vmcb,arena,board,frame,&last->fw_cfg,events))==StockInsRefused) {
            last->refusal=last->fw_cfg.stage==StockInsStageStep ? "SINGLE STEP WITH EVENT QUEUED" : "IOIO FW_CFG STREAM";
            return FALSE;
        }
        last->refusal=0;
        return TRUE;
    }
    last->refusal="IOIO NEXT RIP";
    UINT64 ip=FIELD(UINT64,Rip), next=FIELD(UINT64,Info2);
    if (!stock_canonical48(ip) || !stock_canonical48(next) || next<=ip || next-ip>15) return FALSE;
    UINT64 ax=FIELD(UINT64,Rax);
    UINT32 value=(UINT32)ax;
    const unsigned hits=stock_breakpoint_hits(vmcb,StockAccessIo,io.port,io.bytes);
    last->refusal=stock_event_step_refused(events,vmcb,hits);
    if (last->refusal) return FALSE;
    last->refusal="IOIO PORT REFUSED BY BOARD";
    if (!stock_pei_port(board,io.port,io.bytes,io.in,&value)) return FALSE;
    if (io.in) {
        UINT64 mask=io.bytes==1?0xffull:io.bytes==2?0xffffull:0xffffffffull;
        FIELD(UINT64,Rax)=(io.bytes==4?0:ax&~mask)|(value&mask);
    }
    last->refusal=stock_event_insn_done(events,vmcb,next,hits);
    return !last->refusal;
}
#undef STOCK_PORT_STATE
#if HV_APSTART_OBSERVE
static BOOLEAN stock_port_exit(UINT8 *vmcb, StockArena *arena, StockPeiPorts *board, UINT64 frame[14], StockPortLast *last,
                               StockEvents *events)
{
    return stock_port_exit_as(vmcb,arena,board,frame,last,events,FALSE);
}
#endif
#endif
