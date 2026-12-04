/** Host controls for the W02 RDTSC/W04 RDMSR(TSC) alias, not guest execution evidence. */
#include <stdio.h>
#include "../../firmware/w04_guest_tsc.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)
static int denied(unsigned ecx,unsigned cpl,unsigned long long pc,unsigned long long rip,
                  unsigned long long next,unsigned long long code,unsigned long long info)
{
    unsigned long long counter=2345,ax=0x13579bdfabcdef01ull,dx=0xfedcba9876543210ull;
    return !w04_guest_tsc(ecx,cpl,pc,rip,next,code,info,&counter,&ax,&dx) &&
           counter==2345 && ax==0x13579bdfabcdef01ull && dx==0xfedcba9876543210ull;
}
int main(void)
{
    const unsigned long long pc=0x612c3f0,hi=1ull<<32;
    unsigned long long counter=0xfffff800ull,ax=~0ull,dx=~0ull;
    CHECK(w02_clock_read(&counter,&dx)==0xfffffc00 && dx==0 && counter==0xfffffc00);
    CHECK(w04_guest_tsc(0x10,0,pc,pc,pc+2,0x7c,0,&counter,&ax,&dx));
    CHECK(counter==hi && ax==0 && dx==1);
    CHECK(w02_clock_read(&counter,&dx)==1024 && dx==1 && counter==hi+1024);
    counter=~0ull-1023;
    CHECK(w04_guest_tsc(0x10,0,pc,pc,pc+2,0x7c,0,&counter,&ax,&dx) && !counter && !ax && !dx);
    CHECK(denied(0x1b,0,pc,pc,pc+2,0x7c,0)); /* not another MSR, even one recognized at firmware boot */
    CHECK(denied(0xc0000010u,0,pc,pc,pc+2,0x7c,0));
    CHECK(denied(0x10,3,pc,pc,pc+2,0x7c,0));
    CHECK(denied(0x10,0,pc,pc,pc+2,0x7c,1)); /* write */
    CHECK(denied(0x10,0,pc,pc,pc+2,0x7c,hi));
    CHECK(denied(0x10,0,pc,pc,pc+2,0x6e,0)); /* RDTSC is not an RDMSR receipt */
    CHECK(denied(0x10,0,pc,pc+2,pc+2,0x41,0)); /* previously retired native step */
    CHECK(denied(0x10,0,pc,hi+pc,pc+2,0x7c,0));
    CHECK(denied(0x10,0,pc,pc,hi+pc+2,0x7c,0));
    CHECK(denied(0x10,0,pc,pc,pc+1,0x7c,0));
    CHECK(denied(0x10,0,0xffffffff,0xffffffff,hi+1,0x7c,0));
    static unsigned char map[8192];
    map[4]=0xfc; CHECK(!w04_msr_trapped(0x10,map) && w04_msr_trapped(0x11,map));
    map[4]=1; CHECK(!w04_msr_trapped(0x10,map));
    map[4]=2; CHECK(!w04_msr_trapped(0x10,map));
    map[4]=3; CHECK(w04_msr_trapped(0x10,map) && !w04_msr_trapped(0xc0000010u,map));
    map[0xfff]=0xc0; CHECK(w04_msr_trapped(0xc0001fffu,map) && !w04_msr_trapped(0xc0001ffeu,map));
    map[0x1000]=3; CHECK(w04_msr_trapped(0xc0010000u,map) && !w04_msr_trapped(0xc0010001u,map));
    CHECK(w04_msr_trapped(0x2000,map) && w04_msr_trapped(0xffffffffu,map)); /* outside all three MSRPM ranges */
    return 0;
}
