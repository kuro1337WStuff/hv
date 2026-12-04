/** Host boundary controls only; no GDTR/IDTR instructions and no claim of guest execution. */
#include <stdio.h>
#include "../../firmware/w04_guest_dt.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)
int main(void)
{
    const unsigned char gd[]={15,1,0x11}, id[]={15,1,0x59,10}, ld[]={15,0,0x51,20};
    const unsigned char wrong[]={15,1,0x59,11}, store[]={15,1,1}, reg[]={15,1,0xd1};
    const unsigned long long wide=1ull<<32, pc=0x7f2e040, slot=0x7f6cca8, cx=slot+12;
    CHECK(w04_dt_form(0,gd,3) && w04_dt_form(1,id,4));
    CHECK(!w04_dt_form(2,id,4) && !w04_dt_form(0,id,4) && !w04_dt_form(1,gd,3));
    CHECK(!w04_dt_form(0,gd,2) && !w04_dt_form(1,id,3));
    CHECK(!w04_dt_form(1,wrong,4) && !w04_dt_form(0,store,3) && !w04_dt_form(0,reg,3));
    CHECK(w04_dt_context(slot,cx,cx,0) && w04_dt_context(slot,cx,cx+10,1));
    CHECK(!w04_dt_context(slot,cx,cx+10,0) && !w04_dt_context(slot,cx,cx,1));
    CHECK(!w04_dt_context(slot,cx+wide,cx+wide,0) && !w04_dt_context(slot,cx,cx+wide+10,1));
    CHECK(!w04_dt_context(0xffffffff,0x10000000bull,0x10000000bull,0));
    CHECK(w04_dt_receipt(0,0,W04DtWrites,pc,pc,pc+3,0x6b));
    CHECK(w04_dt_receipt(1,0,W04DtWrites,pc+3,pc+3,pc+7,0x6a));
    CHECK(!w04_dt_receipt(0,0,W04DtWrites,pc,pc,pc+3,0x67)); /* read, not write */
    CHECK(!w04_dt_receipt(0,0,W04DtWrites,pc,pc,pc+3,0x6a)); /* wrong table */
    CHECK(!w04_dt_receipt(0,3,W04DtWrites,pc,pc,pc+3,0x6b));
    CHECK(!w04_dt_receipt(0,0,1u<<10,pc,pc,pc+3,0x6b));
    CHECK(!w04_dt_receipt(1,0,1u<<11,pc,pc,pc+4,0x6a));
    CHECK(!w04_dt_receipt(0,0,W04DtWrites,pc,pc+3,pc+3,0x41)); /* old native #DB */
    CHECK(!w04_dt_receipt(0,0,W04DtWrites,pc,pc,pc+wide+3,0x6b));
    CHECK(!w04_dt_receipt(1,0,W04DtWrites,pc,pc+wide,pc+4,0x6a));
    CHECK(!w04_dt_receipt(1,0,W04DtWrites,pc,pc,pc+3,0x6a));
    unsigned char operand[11]={0,0xff,0x0f,0x78,0x56,0x34,0x02}; /* unaligned packed m16:64 */
    CHECK(w04_ctx_desc(operand+1,4095,0x2345678));
    CHECK(!w04_ctx_desc(operand+1,4094,0x2345678));
    operand[7]=1; CHECK(!w04_ctx_desc(operand+1,4095,0x2345678));
    CHECK(w04_dt_extent(0x7fff000,4095,0x8000000));
    CHECK(!w04_dt_extent(0x7fff000,4096,0x8000000)); /* include base+limit */
    CHECK(!w04_dt_extent(~0ull-3,8,0x8000000));
    CHECK(!w04_dt_extent(0,0x10000,0x8000000));
    CHECK(w04_dt_local(ld,4,0,0,0));
    CHECK(!w04_dt_local(ld,3,0,0,0) && !w04_dt_local(id,4,0,0,0));
    CHECK(!w04_dt_local(ld,4,8,8,8) && !w04_dt_local(ld,4,0,8,0) && !w04_dt_local(ld,4,0,0,8));
    return 0;
}
