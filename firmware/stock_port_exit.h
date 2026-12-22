/** @file Stock BSP IN/OUT retirement. AMD APM vol. 2 §15.10.2–15.10.3.
 * No host port, guest pointer, or instruction bytes are used. */
#ifndef HV_STOCK_PORT_EXIT_H
#define HV_STOCK_PORT_EXIT_H
#include "stock_fw_cfg_ins.h"
#include "stock_exit_ioio.h"
#include "stock_last_call.h"

/** Service one intercepted CPL0 port instruction from the stock x64 board.
 * EXITINFO1 is decoded by stock_ioio_decode (direction, port, operand size,
 * string/REP form, address size, segment); EXITINFO2 is the following RIP
 * for IOIO only (nRIP is not used). Byte/word IN preserve other RAX bits;
 * dword IN zero-extends. String forms are served only as the two fw_cfg
 * streams on port 511h (REP INSB to ES:RDI, REP OUTSB from DS:RSI, 64-bit
 * addressing) under their bounded guest translation contract. Returns FALSE
 * for anything else: a malformed or unsupported EXITINFO1, a mode other
 * than plain 64-bit CPL0, an implausible EXITINFO2 or a port the board
 * refuses. A refusal neither retires nor changes RAX and records its name
 * in `last->refusal`; the caller stops.
 * @param vmcb VMCB of the stopped vCPU.
 * @param arena base of the control arena; only the string forms reach it.
 * @param last the stopped vCPU's record (stock_last_call.h). */
static BOOLEAN stock_port_exit(UINT8 *vmcb, StockArena *arena, StockPeiPorts *board, UINT64 frame[14], StockPortLast *last)
{
    last->refusal="IOIO PRECONDITION";
    if (!vmcb || !arena || !frame || !board || board->ram!=&stock_ram || FIELD(UINT64,ExitCode)!=0x7b ||
        (FIELD(UINT32,0x88)&(1u<<31)) || !stock_plain_long_mode(vmcb)) return FALSE;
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
        last->refusal="IOIO FW_CFG STREAM";
        if ((io.in ? stock_fw_cfg_rep_insb(vmcb,arena,board,frame,&last->fw_cfg)
                   : stock_fw_cfg_rep_outsb(vmcb,arena,board,frame,&last->fw_cfg))==StockInsRefused)
            return FALSE;
        last->refusal=0;
        return TRUE;
    }
    last->refusal="IOIO NEXT RIP";
    UINT64 ip=FIELD(UINT64,Rip), next=FIELD(UINT64,Info2);
    if (!stock_canonical48(ip) || !stock_canonical48(next) || next<=ip || next-ip>15) return FALSE;
    UINT64 ax=FIELD(UINT64,Rax);
    UINT32 value=(UINT32)ax;
    last->refusal="IOIO PORT REFUSED BY BOARD";
    if (!stock_pei_port(board,io.port,io.bytes,io.in,&value)) return FALSE;
    if (io.in) {
        UINT64 mask=io.bytes==1?0xffull:io.bytes==2?0xffffull:0xffffffffull;
        FIELD(UINT64,Rax)=(io.bytes==4?0:ax&~mask)|(value&mask);
    }
    FIELD(UINT64,Rip)=next;
    last->refusal=0;
    return TRUE;
}
#endif
