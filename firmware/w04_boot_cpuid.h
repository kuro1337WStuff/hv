/** @file w04_boot_cpuid.h Actual BlArchCpuId calling convention and receipt boundaries. */
#ifndef HV_W04_BOOT_CPUID_H
#define HV_W04_BOOT_CPUID_H
#include "w02_cpu_model.h"
enum { W04CpuEntry=0x14b080,W04CpuOp=W04CpuEntry+9,W04CpuRet=W04CpuEntry+27,W04CpuSize=28 };
typedef struct {
    unsigned active, phase, calls, replies, returns, leaf, sub, call, frame, caller, parent, nrip, first_store,
             stores, returned, resumed, consumed, first_return, first_read, usage, seen, tried, fw_hvp, fw_id;
    unsigned long long out, saved_bx, flags, exitcode, exitrip, exitnext, first_input;
    W02CpuReply reply, first_reply;
} W04BootCpu;
/** MOV EAX,ECX and MOV ECX,EDX at the pinned prologue zero-extend their destinations; the upper
 * half of the original RDX ABI argument is not part of the requested 32-bit subfunction. */
static inline int w04_cpu_args(unsigned leaf,unsigned sub,unsigned long long ax,unsigned long long cx,unsigned long long dx)
{ return ax==leaf && cx==sub && (unsigned)dx==sub; }
static inline unsigned w04_cpu_class(unsigned leaf)
{
    switch (leaf) {
    case 0: return 1; case 1: return 2; case 0x80000000u: return 4; case 0x80000001u: return 8;
    case 0x40000000u: return 16; default: return 32;
    }
}
static inline int w04_cpu_helper(const unsigned char *p,unsigned n)
{
    static const unsigned char exact[W04CpuSize]={0x48,0x53,0x8b,0xc1,0x8b,0xca,0x4d,0x8b,0xc8,0x0f,0xa2,
        0x41,0x89,0x01,0x41,0x89,0x59,0x04,0x41,0x89,0x49,0x08,0x41,0x89,0x51,0x0c,0x5b,0xc3};
    if (!p || n<sizeof(exact)) return 0;
    for (unsigned i=0;i<sizeof(exact);++i) if (p[i]!=exact[i]) return 0;
    return 1;
}
/** The caller reserved its own 16-byte output directly above the four ABI home slots. Never follow a
 * pointer into code, unrelated RAM, another frame, the saved RBX slot or a return word. */
static inline int w04_cpu_buffer(unsigned long long frame,unsigned long long parent,unsigned long long ptr)
{ return frame>=8 && !(frame&7) && frame<=0xffffffffu-56u && parent<=0xffffffffu && ptr==frame+40 && ptr+16<=parent && (frame>>12)==((ptr+15)>>12); }
static inline int w04_cpu_receipt(unsigned long long pc,unsigned long long code,unsigned long long ip,unsigned long long nrip,
                                  unsigned long long flags,unsigned long long after,unsigned long long sp,unsigned long long saved)
{ return pc<=0xfffffffdu && code==0x72 && ip==pc && nrip==pc+2 && flags==after && sp==saved; }
/** Phase 0 intercept, 1–4 native result stores, 5 POP RBX, 6 native RET. No instruction after the
 * intercept is modeled. Each native #DB must have the exact IP and stack transition. */
static inline unsigned w04_cpu_offset(unsigned phase)
{ static const unsigned char at[]={9,11,14,18,22,26,27}; return phase<7?at[phase]:0; }
static inline int w04_cpu_edge(unsigned phase,unsigned long long base,unsigned frame,unsigned caller,unsigned long long ip,unsigned long long sp)
{
    if (phase<1 || phase>6 || frame<8) return 0;
    return ip==(phase==6?caller:base+W04CpuEntry+w04_cpu_offset(phase+1)) &&
           sp==(phase==6?(unsigned long long)frame+8:phase==5?frame:frame-8u);
}
#endif
