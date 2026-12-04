/** Host-only controls for the sealed far frame, live descriptor policy, selector sequence and SS/RET edge. */
#include <stdio.h>
#include "../../firmware/w04_segment.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)
int main(void)
{
    const unsigned long long cs=0x00af9b000000ffffull, data=0x00cf93000000ffffull,hi=1ull<<32;
    const unsigned long long frame=0x7fb3a08,landing=0x7f2e05e,caller=0x7ef0c5a;
    CHECK(w04_seg_slot(0x38,0x38,0x3f));
    CHECK(!w04_seg_slot(0x38,0x38,0x3e) && !w04_seg_slot(0x38,0x30,0x3f));
    CHECK(!w04_seg_slot(0,0,0x3f) && !w04_seg_slot(0x3b,0x3b,0x3f)); /* null/RPL3 */
    CHECK(!w04_seg_slot(0x3c,0x3c,0xff) && !w04_seg_slot(hi+0x38,0x38,0xffff)); /* LDT/wide */
    CHECK(w04_seg_attr(cs)==0xa9b && w04_seg_desc(cs,1) && w04_seg_desc(data,0));
    CHECK(!w04_seg_desc(cs,0) && !w04_seg_desc(data,1));
    CHECK(!w04_seg_desc(cs^(1ull<<40),1) && !w04_seg_desc(data^(1ull<<40),0)); /* A clear on immutable page */
    CHECK(!w04_seg_desc(cs^(1ull<<47),1) && !w04_seg_desc(cs|(3ull<<45),1)); /* P/DPL */
    CHECK(!w04_seg_desc(cs^(1ull<<44),1) && !w04_seg_desc(cs|(1ull<<42),1)); /* system/conforming */
    CHECK(!w04_seg_desc(cs^(1ull<<53),1) && !w04_seg_desc(cs|(1ull<<54),1)); /* compatibility or L/D reserved */
    CHECK(!w04_seg_desc(data^(1ull<<41),0) && !w04_seg_desc(data|(1ull<<42),0)); /* read-only, expand-down */
    CHECK(!w04_seg_desc(cs|(1ull<<16),1) && !w04_seg_desc(data|(1ull<<63),0)); /* hidden nonzero base */
    CHECK(w04_seg_far_frame(frame,frame-16,landing,landing,0x38,0x38,0x38));
    CHECK(!w04_seg_far_frame(frame,frame-8,landing,landing,0x38,0x38,0x38));
    CHECK(!w04_seg_far_frame(frame,frame-16,landing-2,landing,0x38,0x38,0x38));
    CHECK(!w04_seg_far_frame(frame,frame-16,hi+landing,landing,0x38,0x38,0x38));
    CHECK(!w04_seg_far_frame(frame,frame-16,landing,landing,0x30,0x38,0x38));
    CHECK(!w04_seg_far_frame(frame,frame-16,landing,landing,0x38,0x38,0x30));
    CHECK(!w04_seg_far_frame(frame,frame-16,landing,landing,0x3b,0x3b,0x3b));
    unsigned char ops[]={0x8e,0x59,0x18,0x8e,0x41,0x1a,0x8e,0x69,0x1e,0x8e,0x61,0x1c,0x8e,0x51,0x20,0xc3};
    const unsigned order[]={1,2,4,3,5};
    for (unsigned i=0;i<5;++i) CHECK(w04_seg_mov(i,ops+3*i,16-3*i)==order[i]);
    CHECK(!w04_seg_mov(0,ops+3,3) && !w04_seg_mov(2,ops+9,3));
    CHECK(!w04_seg_mov(5,ops,16) && !w04_seg_mov(4,ops+12,3));
    ops[15]=0xcf; CHECK(!w04_seg_mov(4,ops+12,4)); /* unknown instruction in MOV SS shadow */
    ops[2]=0x19; CHECK(!w04_seg_mov(0,ops,3));
    CHECK(w04_seg_pair(frame,frame,caller,caller,caller,frame+8,0));
    CHECK(!w04_seg_pair(frame,frame-8,caller,caller,caller,frame+8,0));
    CHECK(!w04_seg_pair(frame,frame,caller+hi,caller,caller,frame+8,0));
    CHECK(!w04_seg_pair(frame,frame,caller,caller,caller+hi,frame+8,0));
    CHECK(!w04_seg_pair(frame,frame,caller,caller,caller,frame,0));
    CHECK(!w04_seg_pair(frame,frame,caller,caller,caller,frame+8,1));
    return 0;
}
