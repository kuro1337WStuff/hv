/** @file Stock BSP scalar IN/OUT retirement. AMD APM vol. 2 §15.10.3.
 * No host port, guest pointer, or instruction bytes are used. */
#ifndef HV_STOCK_PORT_EXIT_H
#define HV_STOCK_PORT_EXIT_H
#include "stock_fw_cfg_ins.h"

/** Service one intercepted CPL0 port instruction from the stock x64 board.
 * EXITINFO1 supplies direction, port and operand size; EXITINFO2 is the
 * following RIP for IOIO only. Byte/word IN preserve other RAX bits; dword
 * IN zero-extends. A refused transaction does not retire or change RAX.
 * String operations use their separate bounded guest translation contract. */
static BOOLEAN stock_port_exit(UINT8 *vmcb, StockPeiPorts *board, UINT64 frame[14])
{
    if (!vmcb || !frame || !board || board->ram!=&stock_ram || FIELD(UINT64,ExitCode)!=0x7b ||
        (FIELD(UINT32,0x88)&(1u<<31)) || !stock_plain_long_mode(vmcb)) return FALSE;
     UINT64 info=FIELD(UINT64,Info1);
     if (info&0xc) {
         if (info&1) return stock_fw_cfg_rep_insb(vmcb,board,frame)!=StockInsRefused;
         return stock_fw_cfg_rep_outsb(vmcb,board,frame)!=StockInsRefused;
     }
    if (info&~0xffff1ff1ull) return FALSE;
    UINT64 ip=FIELD(UINT64,Rip), next=FIELD(UINT64,Info2);
    if (!stock_canonical48(ip) || !stock_canonical48(next) || next<=ip || next-ip>15) return FALSE;
    unsigned bytes=(unsigned)(info>>4)&7;
    if (bytes!=1 && bytes!=2 && bytes!=4) return FALSE;
    UINT64 ax=FIELD(UINT64,Rax);
    UINT32 value=(UINT32)ax;
    if (!stock_pei_port(board,(UINT16)(info>>16),bytes,(int)(info&1),&value)) return FALSE;
    if (info&1) {
        UINT64 mask=bytes==1?0xffull:bytes==2?0xffffull:0xffffffffull;
        FIELD(UINT64,Rax)=(bytes==4?0:ax&~mask)|(value&mask);
    }
    FIELD(UINT64,Rip)=next;
    return TRUE;
}
#endif
