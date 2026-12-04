/** Pure bounds/receipt controls only. No native service, NT status or map is simulated here. */
#include <stdio.h>
#include "../../firmware/w04_after_bound.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)
int main(void)
{
    const unsigned long long base=0x5400000;
    CHECK(w04_aba_subset(base,4,base,4)); CHECK(w04_aba_subset(base,4,base,1));
    CHECK(w04_aba_subset(base,4,base+4096,2)); CHECK(w04_aba_subset(base,4,base+3*4096,1));
    CHECK(!w04_aba_subset(base,4,base-4096,2)); CHECK(!w04_aba_subset(base,4,base+4096,4));
    CHECK(!w04_aba_subset(base,4,base+1,1)); CHECK(!w04_aba_subset(base,4,base,0));
    CHECK(!w04_aba_subset(base,18,base,1)); CHECK(!w04_aba_subset(base,4,base,~0ull));
    CHECK(w04_aba_subset(~4095ull,1,~4095ull,1)); CHECK(!w04_aba_subset(~4095ull,2,~4095ull,1));
    CHECK(w04_aba_step_limit(W04AbaInitial,2)==16384 && w04_aba_step_limit(W04AbaFixed,1)==16384);
    CHECK(w04_aba_step_limit(W04AbaFree,2)==16384+8192 && w04_aba_step_limit(W04AbaFree,17)==16384+17*4096);
    CHECK(w04_aba_retry_range(base,2,base,576) && w04_aba_retry_range(base,2,base,8192));
    CHECK(!w04_aba_retry_range(base,2,base,8193) && !w04_aba_retry_range(base,2,base+4096,576));
    CHECK(!w04_aba_retry_range(base,2,base,0) && !w04_aba_retry_range(base+1,2,base+1,576));
    CHECK(w04_aba_branch(W04AbaFree,0x9b1fa,0x79,0,2,0,0,0x9b205));
    CHECK(w04_aba_branch(W04AbaFree,0x9b1fa,0x79,0,2,0xc000000du,0x80,0x9b1fc));
    CHECK(!w04_aba_branch(W04AbaFree,0x9b1fa,0x79,0,2,0xc000000du,0,0x9b1fc));
    CHECK(!w04_aba_branch(W04AbaFree,0x9b1fa,0x78,0,2,0,0,0x9b205));
    CHECK(w04_aba_branch(W04AbaInitial,0x9b1e4,15,0x88,6,0,0,0x9b1ea));
    CHECK(w04_aba_branch(W04AbaFixed,0x9b242,0x78,0,2,0,0,0x9b244));
    CHECK(!w04_aba_branch(W04AbaFixed,0x9b242,0x78,0,2,0,0,0x9b1fc));
    CHECK(!w04_aba_branch(W04AbaInitial,0x9b242,0x78,0,2,0,0,0x9b244));
    CHECK(w04_aba_mask(base,4,base-4096,8)==15); CHECK(w04_aba_mask(base,4,base+4096,2)==6);
    CHECK(w04_aba_mask(base,4,base-4096,2)==1); CHECK(w04_aba_mask(base,4,base+3*4096,2)==8);
    CHECK(!w04_aba_mask(base,4,base+4*4096,1)); CHECK(!w04_aba_mask(base,4,base+1,2));
    CHECK(w04_aba_mask(~4095ull,1,~8191ull,2)==1); CHECK(!w04_aba_mask(base,4,~4095ull,2));
    /* Free interior pages 1,2; page 2 alone was later reclaimed. Retained pages 0,3 stay loader data. */
    CHECK(w04_aba_types(15,6,4,13,2,0)); CHECK(!w04_aba_types(15,6,4,5,2,0)); /* missing retained page */
    CHECK(!w04_aba_types(15,6,4,13,6,0)); CHECK(!w04_aba_types(15,6,4,13,2,4)); /* conflicting descriptors */
    CHECK(!w04_aba_types(15,6,1,13,2,0)); CHECK(!w04_aba_types(15,31,4,4,27,0));
    CHECK(w04_aba_types(3,3,1,1,2,0)); CHECK(w04_aba_types(3,1,1,3,0,0));
    puts("W04 allocation lifecycle bounds, branches and serialized page coverage passed"); return 0;
}
