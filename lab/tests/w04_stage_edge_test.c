/** Host-only controls for handoff identity, table-slot provenance and unanswered hardware requests. */
#include <stdio.h>
#include "../../firmware/w04_stage_edge.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)
int main(void)
{
    const unsigned long long base=0x6020000, sp=0x7fc9da8, ret=base+0x1fbd9, entry=base+0x311dc, hi=1ull<<32;
    CHECK(w04_stage_outer(base,sp,sp-48,entry,ret));
    CHECK(!w04_stage_outer(base,sp,sp-40,entry,ret));
    CHECK(!w04_stage_outer(base,sp,sp-48,entry+hi,ret));
    CHECK(!w04_stage_outer(base,sp,sp-48,entry,base+0x313b5));
    CHECK(!w04_stage_outer(base,sp+8,sp-40,entry,ret));
    CHECK(!w04_stage_outer(base,8,8-48ull,entry,ret));
    CHECK(w04_stage_word(0x81,0) && w04_stage_word(0x83,0) && w04_stage_word(0x09,0));
    CHECK(!w04_stage_word(0x68,0) && !w04_stage_word(0x58,0) && !w04_stage_word(0xe8,0));
    CHECK(!w04_stage_word(0xff,0) && !w04_stage_word(0xc3,0) && !w04_stage_word(0x0f,0xba));
    CHECK(w04_stage_slot_link(0x1100,0x1100,0,0,0x55330,0x55330));
    CHECK(!w04_stage_slot_link(0x1100,0x1101,0,0,0x55330,0x55330));
    CHECK(!w04_stage_slot_link(0x1100,0x1100,1,0,0x55330,0x55330));
    CHECK(!w04_stage_slot_link(0x1100,0x1100,0,0,hi+0x55330,0x55330));
    CHECK(!w04_stage_slot_link(0x1100,0x1100,0,0,0,0));
    CHECK(w04_stage_msr_receipt(0x1800,0x1800,0x1802,0x7c,0));
    CHECK(!w04_stage_msr_receipt(0x1800,0x1800,0x1802,0x7c,1)); /* WRMSR */
    CHECK(!w04_stage_msr_receipt(0x1800,0x1800,0x1802,0x6e,0)); /* earlier RDTSC */
    CHECK(!w04_stage_msr_receipt(0x1800,0x1802,0x1802,0x41,0)); /* earlier native #DB */
    CHECK(!w04_stage_msr_receipt(0x1800,0x1800,hi+0x1802,0x7c,0));
    return 0;
}
