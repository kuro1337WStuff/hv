/** @file Retire a defined store into read-only CODE flash as a no-op.
 * QEMU code pflash ignores ordinary memory writes; OVMF probes that fact.
 * The instruction is decoded from the fresh SVM decode assist, its guest
 * linear address is validated against the NPF GPA, and only the guest A/D
 * bits are committed. Flash contents are never modified. A retired store is
 * completed by stock_event_insn_done() on `events`, the stopped vCPU's event
 * state; a refusal touches neither that state nor the VMCB. */
#ifndef HV_STOCK_FLASH_NOOP_H
#define HV_STOCK_FLASH_NOOP_H
#include "stock_data_walk.h"
#include "stock_event.h"
#include "stock_breakpoint.h"
#include "stock_gpr.h"

static BOOLEAN stock_flash_noop_write(UINT8 *vmcb, StockArena *arena, UINT64 frame[14], UINT32 svm_features,
                                      StockEvents *events)
{
    if (!vmcb || !arena || !frame || !events || !(svm_features&(1u<<7)) || FIELD(UINT64,ExitCode)!=0x400 ||
        (FIELD(UINT32,0x88)&(1u<<31)) || !stock_completing_long_mode(vmcb)) return FALSE;
    UINT64 fault=FIELD(UINT64,Info1), gpa=FIELD(UINT64,Info2);
    if ((fault&~6ull)!=((1ull<<32)|1) || !(fault&2)) return FALSE; /* write data NPF only */
    if (gpa<W01_CODE_GPA || gpa>=0x100000000ull) return FALSE; /* CODE flash only */
    unsigned count=FIELD(UINT8,0xd0), length=0, rex=0;
    if (count<2 || count>15) return FALSE;
    const volatile UINT8 *insn=vmcb+0xd1;
    BOOLEAN word=FALSE;
    if (insn[length]==0x66) { word=TRUE; ++length; }
    if ((insn[length]&0xf8)==0x40) rex=insn[length++];
    if (count-length<2) return FALSE;
    unsigned op=insn[length++];
    unsigned bytes=word?2u:4u;
    BOOLEAN imm_op=(op==0xc6 || op==0xc7);
    if (op==0x88) bytes=1;
    else if (op==0x89) { /* register store, word handled above */ }
    else if (op==0xc6) bytes=1;
    else if (op==0xc7) { /* immediate store, word handled above */ }
    else return FALSE;
    if (imm_op && word && op==0xc6) return FALSE;
    if (word && op==0x88) return FALSE;
    if (count-length<1) return FALSE;
    unsigned m=insn[length++], rm=m&7u, r=(m>>3)&7u;
    if ((m>>6)!=0) return FALSE; /* register-indirect / RIP-relative only */
    if (imm_op && r!=0) return FALSE; /* MOV r/m, imm has /0 */
    UINT64 disp=0;
    if (rm==4) {
        if (count-length<1) return FALSE;
        unsigned sib=insn[length++];
        if ((sib&7u)!=4u || ((sib>>3)&7u)!=4u || (sib&0xc0u)) return FALSE;
        rm=4; /* base r12 */
    } else if (rm==5) {
        if (count-length<4) return FALSE;
        UINT32 d=(UINT32)insn[length]|((UINT32)insn[length+1]<<8)|((UINT32)insn[length+2]<<16)|((UINT32)insn[length+3]<<24);
        length+=4; disp=(UINT64)(INT64)(INT32)d;
    }
    unsigned imm_bytes=imm_op?bytes:0;
    if (imm_op) {
        if (count-length<imm_bytes) return FALSE;
        length+=imm_bytes;
    }
    UINT64 ip=FIELD(UINT64,Rip), next=ip+length;
    if (next<=ip || !stock_canonical48(ip) || !stock_canonical48(next)) return FALSE;
    UINT64 va;
    if (rm==5) va=(UINT64)(INT64)(next+disp);
    else va=*stock_cpu_gpr(vmcb,frame,rm+((rex&1u)<<3));
    if (va&(bytes-1)) return FALSE;
    StockDataWalk walk;
    if (!stock_data_walk(vmcb,arena,va,TRUE,&walk) || walk.gpa!=gpa) return FALSE;
    const unsigned hits=stock_breakpoint_hits(vmcb,StockAccessWrite,va,bytes);
    if (stock_event_step_refused(events,vmcb,hits)) return FALSE;
    stock_data_commit(&walk,TRUE);
    return !stock_event_insn_done(events,vmcb,next,hits);
}
#endif
