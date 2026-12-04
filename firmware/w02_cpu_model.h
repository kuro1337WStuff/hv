/** @file w02_cpu_model.h Fixed single-BSP W02 register bank. No host CPUID or host-derived feature data.
 * All defined functions are non-indexed (ignore input ECX). Unlisted requests return four zeroes. */
#ifndef HV_W02_CPU_MODEL_H
#define HV_W02_CPU_MODEL_H
typedef struct { unsigned reg[4]; } W02CpuReply; /* EAX, EBX, ECX, EDX, also the Windows output order */
static inline W02CpuReply w02_cpu_reply(unsigned leaf)
{
    W02CpuReply r={{0,0,0,0}};
    switch (leaf) {
    case 0: r.reg[0]=1; r.reg[1]=0x68747541; r.reg[2]=0x444d4163; r.reg[3]=0x69746e65; break; /* B,D,C */
    case 1: r.reg[0]=0x00020f32; r.reg[1]=1u<<16; r.reg[3]=0x07008371u;
#ifdef HV_W04_BOOT_CPUID
        r.reg[2]=1u<<31; /* identify the virtual machine to firmware as well as to Windows */
#endif
        break;
    case 0x80000000u: r.reg[0]=0x80000001u; break;
    case 0x80000001u: r.reg[0]=0x00020f32; r.reg[3]=0x21108371u; break;
#ifdef HV_W04_BOOT_CPUID
    case 0x40000000u: r.reg[0]=0x40000000u; r.reg[1]=0x614c7648; r.reg[2]=0x444d4162; r.reg[3]=0x74736554; break; /* project HvLabAMDTest B,C,D */
#endif
    }
    return r;
}
static inline int w02_cpu_matches(const W02CpuReply *r,unsigned long long a,unsigned long long b,unsigned long long c,unsigned long long d)
{ return a==r->reg[0] && b==r->reg[1] && c==r->reg[2] && d==r->reg[3]; }
#endif
