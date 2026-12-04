/** Ownership arithmetic only; no firmware execution or runtime receipt is simulated. */
#include <stdio.h>
#include "../../firmware/w04_population_owner.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)
int main(void)
{
    W04PopOwner o={0};
    const unsigned base=0x3400000, first=0x3800008,second=first+0x50;
    CHECK(w04_pop_head_phase(0x2edf)==1 && w04_pop_head_phase(0x2f4f)==2);
    CHECK(w04_pop_head_phase(0x2ffa)==3 && w04_pop_head_phase(0x339c)==4 && !w04_pop_head_phase(0x2ffb));
    CHECK(w04_pop_next_head(&o,1) && !w04_pop_next_head(&o,3));
    o.phase=1; o.head=base+w04_pop_head_rva(o.phase); o.link=first;
    CHECK(o.head==base+0x17750 && !w04_pop_next_head(&o,2));
    CHECK(w04_pop_signed_node(1,0x6d646367,o.head,o.head));
    CHECK(!w04_pop_signed_node(1,0x70616d6d,o.head,o.head));
    CHECK(!w04_pop_signed_node(1,0x6d646367,first,o.head));
    CHECK(w04_pop_visit(&o,first)); CHECK(!w04_pop_visit(&o,first));
    CHECK(!w04_pop_visit(&o,first+0x48)); CHECK(!w04_pop_visit(&o,second+1));
    CHECK(w04_pop_visit(&o,second) && w04_pop_visit(&o,o.head));
    CHECK(w04_pop_link_field(&o,0x2ef2,first-8,8)); CHECK(w04_pop_link_field(&o,0x2f00,first+0x30,4));
    CHECK(!w04_pop_link_field(&o,0x2f00,first+0x30,8)); CHECK(!w04_pop_link_field(&o,0x2f00,second+0x30,4));
    CHECK(!w04_pop_link_field(&o,0x3046,first+0x30,8));
    o.link=o.head; CHECK(!w04_pop_link_field(&o,0x2f24,o.head,8)); CHECK(w04_pop_next_head(&o,2));
    o.phase=2; o.head=base+w04_pop_head_rva(2); o.link=first; o.visits=0;
    CHECK(o.head==base+0x17450 && w04_pop_signed_node(2,0x70616d6d,o.head,o.head));
    CHECK(w04_pop_visit(&o,first)); CHECK(w04_pop_link_field(&o,0x2f6f,first,8));
    o.link=o.head; CHECK(w04_pop_next_head(&o,3)); o.phase=3; o.visits=0;
    CHECK(!w04_pop_visit(&o,o.head)); CHECK(!w04_pop_visit(&o,second));
    CHECK(w04_pop_visit(&o,first) && !w04_pop_visit(&o,second) && w04_pop_visit(&o,o.head));
    o.link=first; CHECK(w04_pop_link_field(&o,0x3006,first-8,8)); CHECK(w04_pop_link_field(&o,0x304e,first+0x14,4));
    CHECK(!w04_pop_link_field(&o,0x304e,first+0x18,4));
    CHECK(w04_pop_link_field(&o,0x3014,first+0x18,8)); CHECK(!w04_pop_link_field(&o,0x3014,~0ull,8));
    o.phase=4; o.head=base+w04_pop_head_rva(4); o.visits=0;
    CHECK(!w04_pop_visit(&o,second)); CHECK(w04_pop_visit(&o,first)); CHECK(!w04_pop_visit(&o,o.head));
    CHECK(w04_pop_visit(&o,second) && w04_pop_visit(&o,o.head));
    CHECK(w04_pop_link_field(&o,0x33e3,first+0x34,4)); CHECK(!w04_pop_link_field(&o,0x33e3,first+0x34,8));
    o.visits=W04PopNodeLimit; CHECK(!w04_pop_visit(&o,first));
    CHECK(w04_pop_copy(&o,0x357d,0x145a5,first-8,0x50)); CHECK(w04_pop_copy(&o,0x357d,0x145a5,first,0x48));
    CHECK(!w04_pop_copy(&o,0x357d,0x145a5,first-8,0x48)); CHECK(!w04_pop_copy(&o,0x357d,0x145a5,second-8,0x50));
    CHECK(!w04_pop_copy(&o,0x357d,0x145b6,first-8,0x50));
    o.link=o.head; CHECK(!w04_pop_copy(&o,0x357d,0x145a5,o.head-8,0x50));
    o.buffer=0x4100000; o.capacity=0x90;
    CHECK(w04_pop_copy(&o,0x2e48,0x145a5,o.buffer+0x30,0x30)); CHECK(w04_pop_copy(&o,0x2e48,0x145a5,o.buffer+0x38,0x28));
    CHECK(!w04_pop_copy(&o,0x2e48,0x145b6,o.buffer+0x30,8)); CHECK(!w04_pop_copy(&o,0x2e48,0x145a5,o.buffer,0x60));
    CHECK(!w04_pop_copy(&o,0x31e4,0x145b6,o.buffer+0x30,0x47));
    o.phase=3; o.link=o.head=base+w04_pop_head_rva(3);
    CHECK(w04_pop_copy(&o,0x31e4,0x145b6,o.buffer+0x30,0x47)); CHECK(!w04_pop_copy(&o,0x31e4,0x145b6,o.buffer+0x31,0x47));
    CHECK(!w04_pop_copy(&o,0x3309,0x145b6,o.buffer+0x60,0x31)); CHECK(!w04_pop_copy(&o,0x357d,0x145a5,o.buffer,0x50));
    CHECK(!w04_pop_copy(&o,0x1234,0x145a5,o.buffer,0x30)); CHECK(!w04_pop_copy(&o,0x3274,0x145a5,~0ull,0x30));
    CHECK(w04_pop_row(base+W04PopStats+15*48+0x29,1,base+W04PopStats,16*48,0x29));
    CHECK(!w04_pop_row(base+W04PopStats+16*48+0x29,1,base+W04PopStats,16*48,0x29));
    CHECK(!w04_pop_row(base+W04PopStats+0x28,1,base+W04PopStats,16*48,0x29));
    CHECK(w04_pop_lock_cell(1,0x2edf,0)==0x176b0 && w04_pop_lock_cell(1,0x2f4b,0)==0x174b0);
    CHECK(w04_pop_lock_cell(1,0x360b,8)==0x174b8 && w04_pop_lock_cell(1,0x3610,8)==0x176b8);
    CHECK(!w04_pop_lock_cell(2,0x3610,8) && !w04_pop_lock_cell(1,0x3610,0) && !w04_pop_lock_cell(1,0x1234,8));
    CHECK(w04_pop_operand(0x2ec0).offset==40 && w04_pop_operand(0x2ec0).kind==W04PoHome);
    CHECK(w04_pop_operand(0x2e24).offset==-0x98 && w04_pop_operand(0x2e24).kind==W04PoFrame);
    CHECK(w04_pop_operand(0x2fa5).width==1 && w04_pop_operand(0x2fab).width==8);
    CHECK(w04_pop_operand(0x35f8).offset==0x18768 && w04_pop_operand(0x35cc).kind==W04PoArg);
    CHECK(w04_pop_operand(0x3629).kind==W04PoDeny && w04_pop_operand(0xa7f3).kind==W04PoDeny);
    puts("W04 map population source ownership controls passed"); return 0;
}
