/** Compile both with and without /DHV_W04_BOOT_CPUID: predecessor and transparent successor banks. */
#include <stdio.h>
#include "../../firmware/w04_boot_cpuid.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)
int main(void)
{
    const unsigned long long hi=1ull<<40; const unsigned base=0x07de3000,pc=base+W04CpuOp,caller=base+0x10c5fc,frame=0x07fc9918;
    W02CpuReply r=w02_cpu_reply(0); CHECK(w02_cpu_matches(&r,1,0x68747541,0x444d4163,0x69746e65));
    CHECK(!w02_cpu_matches(&r,hi+1,r.reg[1],r.reg[2],r.reg[3])); CHECK(!w02_cpu_matches(&r,1,hi+r.reg[1],r.reg[2],r.reg[3]));
    CHECK(!w02_cpu_matches(&r,1,r.reg[1],hi+r.reg[2],r.reg[3])); CHECK(!w02_cpu_matches(&r,1,r.reg[1],r.reg[2],hi+r.reg[3]));
    r=w02_cpu_reply(1);
#ifdef HV_W04_BOOT_CPUID
    CHECK(w02_cpu_matches(&r,0x20f32,0x10000,0x80000000u,0x07008371u));
    r=w02_cpu_reply(0x40000000u); CHECK(w02_cpu_matches(&r,0x40000000u,0x614c7648,0x444d4162,0x74736554));
#else
    CHECK(w02_cpu_matches(&r,0x20f32,0x10000,0,0x07008371u));
    r=w02_cpu_reply(0x40000000u); CHECK(w02_cpu_matches(&r,0,0,0,0));
#endif
    r=w02_cpu_reply(0x80000000u); CHECK(w02_cpu_matches(&r,0x80000001u,0,0,0));
    r=w02_cpu_reply(0x80000001u); CHECK(w02_cpu_matches(&r,0x20f32,0,0,0x21108371u));
    const unsigned missing[]={2,7,0xd,0x40000001u,0x40000003u,0x80000008u,0x8000000au,0xffffffffu};
    for (unsigned j=0;j<sizeof(missing)/sizeof(missing[0]);++j) { r=w02_cpu_reply(missing[j]); CHECK(w02_cpu_matches(&r,0,0,0,0)); }
    unsigned char bytes[]={0x48,0x53,0x8b,0xc1,0x8b,0xca,0x4d,0x8b,0xc8,0x0f,0xa2,0x41,0x89,1,0x41,0x89,0x59,4,0x41,0x89,0x49,8,0x41,0x89,0x51,12,0x5b,0xc3};
    CHECK(w04_cpu_helper(bytes,sizeof(bytes)) && !w04_cpu_helper(bytes,27) && !w04_cpu_helper(NULL,28));
    for (unsigned i=0;i<sizeof(bytes);++i) { bytes[i]^=1; CHECK(!w04_cpu_helper(bytes,sizeof(bytes))); bytes[i]^=1; }
    CHECK(w04_cpu_args(1,0xdeadbeefu,1,0xdeadbeefu,hi+0xdeadbeefu));
    CHECK(!w04_cpu_args(1,0,hi+1,0,0) && !w04_cpu_args(1,0,1,hi,0) && !w04_cpu_args(1,0,1,0,1));
    CHECK(w04_cpu_buffer(frame,frame+64,frame+40)); CHECK(!w04_cpu_buffer(frame,frame+55,frame+40));
    CHECK(!w04_cpu_buffer(frame,frame+64,frame) && !w04_cpu_buffer(frame,frame+64,frame+40+hi));
    CHECK(!w04_cpu_buffer(0xfffffff8u,0xffffffffu,0x100000020ull) && !w04_cpu_buffer(0xff0,0x1100,0x1018));
    CHECK(w04_cpu_receipt(pc,0x72,pc,pc+2,0x346,0x346,frame-8,frame-8));
    CHECK(!w04_cpu_receipt(pc,0x41,pc,pc+2,0x346,0x346,frame-8,frame-8));
    CHECK(!w04_cpu_receipt(pc,0x72,pc+1,pc+2,2,2,frame,frame) && !w04_cpu_receipt(pc,0x72,pc,pc+2+hi,2,2,frame,frame));
    CHECK(!w04_cpu_receipt(pc,0x72,pc,pc+2,0x346,0x146,frame,frame) && !w04_cpu_receipt(pc,0x72,pc,pc+2,2,2,frame+8,frame));
    const unsigned offsets[]={14,18,22,26,27};
    for (unsigned phase=1;phase<=6;++phase) {
        unsigned ip=phase==6?caller:base+W04CpuEntry+offsets[phase-1],sp=phase==6?frame+8:phase==5?frame:frame-8;
        CHECK(w04_cpu_edge(phase,base,frame,caller,ip,sp)); CHECK(!w04_cpu_edge(phase,base,frame,caller,ip+hi,sp));
        CHECK(!w04_cpu_edge(phase,base,frame,caller,ip,sp+8));
    }
    CHECK(!w04_cpu_edge(0,base,frame,caller,pc+2,frame) && !w04_cpu_edge(7,base,frame,caller,caller,frame+8));
    return 0;
}
