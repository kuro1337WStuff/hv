/** @file w04_guest_tsc.h Read-only, modeled guest TSC contract for the sealed Windows stage. */
#ifndef HV_W04_GUEST_TSC_H
#define HV_W04_GUEST_TSC_H
#include "w04_stage_edge.h"
#include "w02_clock.h"
/** Require both permission bits for mapped registers. MSR_PROT unconditionally intercepts unmapped ranges.
 * map is the fixed supervisor-owned 8 KiB MSRPM, never a guest-supplied pointer. */
static inline int w04_msr_trapped(unsigned index,const unsigned char *map)
{
    unsigned base;
    if (index<0x2000u) base=0;
    else if (index-0xc0000000u<0x2000u) base=0x800;
    else if (index-0xc0010000u<0x2000u) base=0x1000;
    else return 1;
    unsigned slot=index&0x1fff, mask=3u<<((slot&3)*2);
    return (map[base+(slot>>2)]&mask)==mask;
}
/** Only a real CPL0 RDMSR(TSC) read receipt can consume one W02 clock sample. Denials leave
 * counter and register outputs untouched; the caller commits the verified NRIP separately. */
static inline int w04_guest_tsc(unsigned ecx,unsigned cpl,unsigned long long pc,unsigned long long rip,
                                unsigned long long nrip,unsigned long long exitcode,unsigned long long info,
                                unsigned long long *counter,unsigned long long *rax,unsigned long long *rdx)
{
    if (ecx!=0x10 || cpl || pc>0xfffffffdu || !w04_stage_msr_receipt(pc,rip,nrip,exitcode,info)) return 0;
    *rax=w02_clock_read(counter,rdx);
    return 1;
}
#endif
