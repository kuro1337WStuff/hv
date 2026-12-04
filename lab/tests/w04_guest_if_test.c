/** Host controls of the bounded Windows STI/RET contract, not a simulated boot or IRQ. */
#include <stdio.h>
#include "../../firmware/w04_guest_if.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)
int main(void)
{
    const unsigned base=0x07de3000u,call=base+W04IfCall,caller=base+W04IfCaller,sti=base+W04IfSti,frame=0x07fc9af8;
    const unsigned long long hi=1ull<<40, ctrl=1ull<<24, off=0x146, on=0x346;
    unsigned char p[]={0xfb,0xc3};
    CHECK(w04_if_form(W04IfSti,p,2)); CHECK(!w04_if_form(W04IfSti,p,1) && !w04_if_form(W04IfSti+1,p,2));
    p[1]=0xcf; CHECK(!w04_if_form(W04IfSti,p,2)); p[1]=0xc3; p[0]=0xfa; CHECK(!w04_if_form(W04IfSti,p,2));
    CHECK(w04_if_frame(base,frame,frame,caller,caller,call,frame));
    CHECK(!w04_if_frame(base,frame,frame+8,caller,caller,call,frame));
    CHECK(!w04_if_frame(base,frame,frame,caller+hi,caller,call,frame));
    CHECK(!w04_if_frame(base,frame,frame,caller,caller+1,call,frame));
    CHECK(!w04_if_frame(base,frame,frame,caller,caller,call+1,frame));
    CHECK(!w04_if_frame(base,frame,frame,caller,caller,call,frame+8));
    CHECK(!w04_if_frame(base,0xfffffff8u,0xfffffff8u,caller,caller,call,0xfffffff8u));
    CHECK(w04_if_flags(0,off) && w04_if_flags(0,on));
    CHECK(!w04_if_flags(1,on) && !w04_if_flags(0,on|0x1000) && !w04_if_flags(0,on^0x100));
    CHECK(!w04_if_flags(0,on|0x4000) && !w04_if_flags(0,on|0x20000) && !w04_if_flags(0,on|0x180000));
    CHECK(!w04_if_control_fail(ctrl,0,0,W04_IF_INTERCEPTS,~0u,0x3fff,0,2));
    for (unsigned bit=0;bit<64;++bit)
        CHECK(w04_if_control_fail(ctrl^(1ull<<bit),0,0,W04_IF_INTERCEPTS,~0u,0x3fff,0,2)==1);
    CHECK(w04_if_control_fail(ctrl,0x80000041,0,W04_IF_INTERCEPTS,~0u,0x3fff,0,2)==2);
    CHECK(w04_if_control_fail(ctrl,0,1u<<31,W04_IF_INTERCEPTS,~0u,0x3fff,0,2)==4);
    CHECK(w04_if_control_fail(ctrl,0,0,W04_IF_INTERCEPTS^1,~0u,0x3fff,0,2)==8);
    CHECK(w04_if_control_fail(ctrl,0,0,W04_IF_INTERCEPTS,~2u,0x3ffe,1,0x202)==(16|32|64|128));
    CHECK(w04_if_edge(0,off,on,1,sti+1,frame,sti,frame,caller)==W04IfAtRet);
    CHECK(w04_if_edge(1,off,on,0,caller,frame+8,sti,frame,caller)==W04IfAtCaller);
    CHECK(w04_if_edge(0,off,on,0,caller,frame+8,sti,frame,caller)==W04IfAtCaller);
    CHECK(w04_if_edge(0,on,on,0,sti+1,frame,sti,frame,caller)==W04IfAtRet);
    CHECK(w04_if_edge(1,on,on,0,caller,frame+8,sti,frame,caller)==W04IfAtCaller);
    CHECK(!w04_if_edge(0,on,on,0,caller,frame+8,sti,frame,caller));
    CHECK(!w04_if_edge(0,off,on,0,sti+1,frame,sti,frame,caller) && !w04_if_edge(0,on,on,1,sti+1,frame,sti,frame,caller));
    CHECK(!w04_if_edge(0,off,off,1,sti+1,frame,sti,frame,caller) && !w04_if_edge(0,off,on^0x40,1,sti+1,frame,sti,frame,caller));
    CHECK(!w04_if_edge(1,off,on,1,caller,frame+8,sti,frame,caller) && !w04_if_edge(1,off,on,0,caller,frame,sti,frame,caller));
    CHECK(!w04_if_edge(1,off,on,0,caller+hi,frame+8,sti,frame,caller) && !w04_if_edge(2,off,on,0,caller,frame+8,sti,frame,caller));
    return 0;
}
