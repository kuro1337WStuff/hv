/** Host-only controls for call-stop attribution and matching full guest return words. */
#include <stdio.h>
#include "../../firmware/w04_call_stop.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)

int main(void)
{
    const unsigned top=0x7fc9da8, rsp=0x7fc9960;
    unsigned long long page[512]={0};
    unsigned sp[W04PostDepth],ret[W04PostDepth];
    for (unsigned i=0;i<W04PostDepth;++i) {
        sp[i]=top-48-64*i;
        ret[i]=0x7000000+16*i;
        page[(sp[i]&4095u)/8]=ret[i];
    }
    CHECK(!w04_call_blockers(W04PostDepth-1,1));
    CHECK(w04_call_blockers(W04PostDepth,1)==W04CallFull);
    CHECK(w04_call_blockers(W04PostDepth-1,0)==W04CallBadSlot);
    CHECK(w04_call_blockers(W04PostDepth,0)==(W04CallFull|W04CallBadSlot));
    CHECK(w04_call_prefix(page,top,rsp,W04PostDepth,sp,ret)==W04PostDepth);
    CHECK(!w04_call_prefix(page,top,rsp,W04PostDepth+1,sp,ret));
    CHECK(!w04_call_prefix(page,top,rsp+(1ull<<32),W04PostDepth,sp,ret));
    /* Prefix attribution must stop at the first mismatch, even with a valid top frame. */
    page[(sp[3]&4095u)/8]|=1ull<<32;
    CHECK(w04_call_prefix(page,top,rsp,W04PostDepth,sp,ret)==3);
    page[(sp[3]&4095u)/8]=ret[3];
    sp[3]=sp[2]; ret[3]=ret[2];
    CHECK(w04_call_prefix(page,top,rsp,W04PostDepth,sp,ret)==3);
    sp[3]=sp[2]-1;
    CHECK(w04_call_prefix(page,top,rsp,W04PostDepth,sp,ret)==3);
    sp[3]=rsp-8; page[(sp[3]&4095u)/8]=ret[3];
    CHECK(w04_call_prefix(page,top,rsp,W04PostDepth,sp,ret)==3);
    sp[0]+=4096;
    CHECK(!w04_call_prefix(page,top,rsp,W04PostDepth,sp,ret));
    /* Neither edge of a complete page requires reading an adjacent page. */
    sp[0]=0x7fc9ff8; sp[1]=0x7fc9000;
    page[511]=ret[0]; page[0]=ret[1];
    CHECK(w04_call_prefix(page,sp[0],sp[1],2,sp,ret)==2);
    CHECK(!w04_call_prefix(page,sp[0],sp[1]-8,2,sp,ret));
    CHECK(!w04_call_prefix(page,sp[0],sp[1]+1,2,sp,ret));
    return 0;
}
