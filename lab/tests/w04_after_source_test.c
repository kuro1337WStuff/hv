/* Host-only controls. No firmware runs and no Windows bytes are embedded. */
#include <stdio.h>
#include "../../firmware/w04_after_source_edge.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)

int main(void)
{
    const unsigned rva[]={0x3128a,0x3128d,0x31290,0x31296,0x3129a,0x312a2,
                          0x312a7,0x312b3,0x312b5,0x312b9,0x312bd,0x312bf};
    const unsigned long long rsp=0x08001e00, high=1ull<<32, top=rsp+0xb8, word=rsp+0xa8;
    for (unsigned i=0;i<11;++i) {
        unsigned a=rva[i], b=rva[i+1];
        CHECK(w04_after_step(i,a,b-a));
        CHECK(!w04_after_step(i,a+1,b-a));
        CHECK(!w04_after_step(i,a,b-a+1));
        if (i==10) break; /* A CALL cannot be counted as a linear setup edge. */
        CHECK(w04_after_edge(i,a,b,rsp,rsp,i>2?high:0,i?0x40:0));
        CHECK(!w04_after_edge(i,a,b+1,rsp,rsp,0,0x40));
        CHECK(!w04_after_edge(i,a,b,rsp,rsp+high,0,0x40));
    }
    CHECK(!w04_after_step(11,rva[11],3));
    CHECK(!w04_after_step(~0u,rva[0],3));
    CHECK(!w04_after_edge(10,rva[10],rva[11],rsp,rsp,0,0x40));
    CHECK(!w04_after_edge(1,rva[1],rva[2],rsp,rsp,high,0x40));
    CHECK(!w04_after_edge(1,rva[1],rva[2],rsp,rsp,0,0));
    CHECK(!w04_after_edge(2,rva[2],0x3144c,rsp,rsp,0,0));

    CHECK(w04_pages_args(rsp,top,2,2,1,word,0x102000));
    CHECK(!w04_pages_args(rsp,top,1,2,1,word,0x102000));
    CHECK(!w04_pages_args(rsp,top,2,high+2,1,word,0x102000));
    CHECK(!w04_pages_args(rsp,top,2,2,high+1,word,0x102000));
    CHECK(!w04_pages_args(rsp,top,2,2,1,rsp+0x50,0x102000)); /* second HandleProtocol output */
    CHECK(!w04_pages_args(rsp,top,2,2,1,word,high+0x102000));
    CHECK(!w04_pages_word(rsp,top,word+high));
    CHECK(!w04_pages_word(rsp,word,word)); /* overlaps the saved Windows entry return */
    CHECK(!w04_pages_word(0x1ff0,0x20a8,0x2098)); /* cannot borrow next stack page */

    const unsigned long long entry=0x05008130, ret=0x060312bf;
    CHECK(w04_pages_frame(entry,entry,rsp,rsp-8,ret,ret));
    CHECK(!w04_pages_frame(entry,entry,rsp,rsp,ret,ret)); /* matching RIP without a push */
    CHECK(!w04_pages_frame(entry,entry+high,rsp,rsp-8,ret,ret));
    CHECK(!w04_pages_frame(entry,entry,rsp,rsp-8,ret,0x0603128a));
    CHECK(!w04_pages_frame(0,0,rsp,rsp-8,ret,ret));
    return 0;
}
