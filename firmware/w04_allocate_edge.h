/** @file w04_allocate_edge.h Fixed AllocatePages return and following caller comparison. */
#ifndef HV_W04_ALLOCATE_EDGE_H
#define HV_W04_ALLOCATE_EDGE_H
#include "w04_after_source_edge.h"
#include "w04_return_edge.h"

enum { W04AllocStore=0x297c, W04CopyQ=0x145a5, W04CopyB=0x145b6,
       W04AllocCmp=0x3132a, W04AllocJb=0x3132d, W04AllocFall=0x31333, W04AllocTaken=0x3144c,
       W04AllocLimit=16384 };

/** A real write is required even if AllocateAddress leaves the qword numerically unchanged.
 * An EFI error makes no promise about the caller's in/out word; retain it as an observation only. */
static inline int w04_alloc_output(unsigned long long status, int stored, unsigned long long written,
                                   unsigned long long output, unsigned long long requested)
{
    return (status>>63) || (stored && written==output && output==requested);
}

/** Compute the lowest address in the finite REP MOVS range (AMD APM vol. 3).
 * Accept only the 64-byte DXE descriptor-copy budget, not a pointer/count interface.
 * A zero count has no memory operand and is handled separately by the caller. */
static inline int w04_alloc_copy_range(unsigned long long ptr, unsigned long long count,
                                       unsigned width, int backwards, unsigned long long *lo)
{
    if ((width!=1 && width!=8) || !count || count>64/width) return 0;
    unsigned long long back=backwards?(count-1)*width:0;
    if (ptr<back) return 0;
    *lo=ptr-back;
    return *lo<=~0ull-(count*width-1);
}
/** Verify the architectural progress of either a TF repeat iteration or completed MOVS. */
static inline int w04_alloc_copy_edge(unsigned long long pc, unsigned len, unsigned long long next,
                                      unsigned long long count, unsigned long long left,
                                      unsigned width, int backwards, unsigned long long src,
                                      unsigned long long dst, unsigned long long next_src, unsigned long long next_dst)
{
    if ((width!=1 && width!=8) || count>64/width || left>count || (count && left==count)) return 0;
    unsigned long long delta=(count-left)*width;
    if (backwards) delta=0-delta;
    return next==(left?pc:pc+len) && next_src==src+delta && next_dst==dst+delta;
}
/** First subsequent Windows branch: unsigned JB after CMP RDX,RCX. It is not a test of EFI_STATUS. */
static inline int w04_alloc_decision(unsigned rva, unsigned long long next_rva, unsigned long long rdx,
                                     unsigned long long rcx, unsigned long long flags)
{
    int below=rdx<rcx;
    return rva==W04AllocJb && (flags&1)==(unsigned)below && next_rva==(unsigned)(below?W04AllocTaken:W04AllocFall);
}
#endif
