/** @file w04_guest_cr.h Pure admission checks for the Windows paging-mode query; no machine register access. */
#ifndef HV_W04_GUEST_CR_H
#define HV_W04_GUEST_CR_H
#include "w04_stage_edge.h"
/* RVAs in the frozen Windows image, not architectural register encodings. */
enum { W04PagingCr0=0x10c5ab, W04PagingEfer=0x10c5bd, W04PagingCr4=0x10c5cd, W04PagingRet=0x10c5e5 };
enum { W04ReadCr0, W04ReadEfer, W04ReadCr4, W04QueryReads };
typedef struct {
    unsigned long long value[W04QueryReads]; /**< First query: actual architectural outputs from the guest model. */
    unsigned nrip[W04QueryReads], retired[W04QueryReads]; /**< First independent native #DB after each reply. */
    unsigned phase, frame, expect_al, returns, first_return, first_al, pending;
    int assists;
} W04PagingQuery;
/** Verify long-mode four-level W02 backing before applying W02's existing guest-visible EFER model.
 * The only variable backing bit in this stage is NXE. Refuse corrupt/unmodeled bits instead of
 * silently clearing them. Bit 12 is VMRUN's private SVME requirement, not guest W02 state. */
static inline int w04_query_long_mode(unsigned long long cr0,unsigned long long cr4,unsigned cs,
                                     unsigned long long efer)
{
    return (cr0&0x80000001ull)==0x80000001ull && (cr4&0x1020)==0x20 && (cs&0x600)==0x200 &&
           (efer&~0x800ull)==0x1500;
}
/** The queried EFER index and READ receipt, not just an MSR-class exit, are required. */
static inline int w04_query_efer_read(unsigned ecx,unsigned cpl,unsigned long long pc,unsigned long long rip,
                                     unsigned long long nrip,unsigned long long code,unsigned long long info)
{
    return ecx==0xc0000080u && !cpl && pc<=0xfffffffdu && w04_stage_msr_receipt(pc,rip,nrip,code,info);
}
/** All three immediate successors are ordinary scalar, fall-through instructions. Do not count a
 * modeled operation, a stale trap, or retirement from a different RIP as resumption. */
static inline int w04_query_successor(unsigned expected,unsigned pc,unsigned n,unsigned long long next,
                                     unsigned long long prior_steps,unsigned long long steps)
{
    return expected && pc==expected && n && n<=15 && next==(unsigned long long)pc+n && steps==prior_steps+1;
}
/** All three reads belong to the same original guest leaf CALL. No stack assignment or synthetic branch. */
static inline int w04_query_site(const W04PagingQuery *q,unsigned which,unsigned rva,unsigned long long frame,
                                 unsigned long long rsp)
{
    unsigned site=which==W04ReadCr0?W04PagingCr0:which==W04ReadEfer?W04PagingEfer:W04PagingCr4;
    return which<W04QueryReads && rva==site &&
           q->phase==which && frame && frame<=0xffffffffu && frame==rsp && (!which || frame==q->frame);
}
static inline void w04_query_sample(W04PagingQuery *q,unsigned which,unsigned frame,unsigned nrip,unsigned long long value)
{
    q->frame=frame; q->phase=which+1;
    if (which==W04ReadCr4) q->expect_al=(unsigned)((value>>12)&1);
    if (!q->returns) { q->nrip[which]=nrip; q->value[which]=value; q->pending=which+1; }
}
/** Called only after the shared verifier witnessed the original RET pop the matching guest return word. */
static inline int w04_query_return(W04PagingQuery *q,unsigned long long frame,unsigned next,unsigned al)
{
    if (q->phase!=W04QueryReads || frame!=q->frame || al!=q->expect_al) return 0;
    if (!q->returns) { q->first_return=next; q->first_al=al; }
    ++q->returns; q->phase=0; q->frame=0; return 1;
}
/** Accept canonical register forms of MOV FROM CR0/CR4. Reject an RSP destination: this stage's
 * independently verified Windows frame must not be replaced. No CR writes or memory operands. */
static inline int w04_cr_read_form(unsigned op2,unsigned rex,unsigned modrm,unsigned n,unsigned *cr,unsigned *dst)
{
    if (op2!=0x20 || (rex && (rex<0x40 || rex>0x4f)) || n!=(rex?4u:3u) ||
        modrm<0xc0 || modrm>0xff || (rex&4)) return 0;
    unsigned src=(modrm>>3)&7, reg=(modrm&7)+((rex&1)?8:0);
    if ((src!=0 && src!=4) || reg==4) return 0;
    *cr=src; *dst=reg; return 1;
}
/** A fault-like SVM read exit is not a native retirement. nRIP and the exact exit code must agree
 * with the sealed decode. If SVM DecodeAssists is advertised, also require its MOV/GPR receipt. */
static inline int w04_cr_read_receipt(unsigned cr,unsigned dst,unsigned n,unsigned cpl,unsigned mask,int assists,
    unsigned long long pc,unsigned long long rip,unsigned long long nrip,unsigned long long code,unsigned long long info)
{
    return (cr==0 || cr==4) && dst<16 && dst!=4 && (n==3 || n==4) && !cpl && mask==0xffffffffu &&
           pc<=0xffffffffull-n && rip==pc && nrip==pc+n && code==cr &&
           (!assists || info==((1ull<<63)|dst));
}
#endif
