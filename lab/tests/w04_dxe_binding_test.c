/** Host contracts for original register mediation. These checks do not execute Windows or EFI. */
#include <stdio.h>
#include "../../firmware/w04_dxe_binding.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)
int main(void)
{
    const unsigned pcs[]={0x33474,0x33477,0x3347a,0x3347d,0x3347f};
    unsigned char shape[][3]={{0x4c,0x8b,0xce},{0x4c,0x8b,0xc5},{0x41,0x8b,0xd6},{0x8b,0xcf,0},{0xff,0xd0,0}};
    for (unsigned i=0;i<5;++i) {
        unsigned n=i<3?3:2; CHECK(w04_bind_form(i+1,pcs[i],shape[i],n));
        CHECK(!w04_bind_form(i+1,pcs[i]+1,shape[i],n) && !w04_bind_form(i+1,pcs[i],shape[i],n-1));
        for (unsigned j=0;j<n;++j) { shape[i][j]^=1; CHECK(!w04_bind_form(i+1,pcs[i],shape[i],n)); shape[i][j]^=1; }
    }
    CHECK(!w04_bind_form(0,pcs[0],shape[0],3) && !w04_bind_form(6,pcs[4],shape[4],2) && !w04_bind_form(5,pcs[4],NULL,2));
    const unsigned pc=0x7e1647f,tab=0x7fe1a00,v=0x7fd2130;
    CHECK(w04_bind_link(5,pc,pc,12,12,tab,tab,tab+0x28,v,v));
    CHECK(!w04_bind_link(4,pc,pc,12,12,tab,tab,tab+0x28,v,v)); /* missed argument move */
    CHECK(!w04_bind_link(5,pc,pc+1,12,12,tab,tab,tab+0x28,v,v));
    CHECK(!w04_bind_link(5,pc,pc,12,13,tab,tab,tab+0x28,v,v)); /* stale slot receipt, unchanged RAX */
    CHECK(!w04_bind_link(5,pc,pc,12,12,tab,tab+8,tab+0x30,v,v)); /* cloned table, same service address */
    CHECK(!w04_bind_link(5,pc,pc,12,12,tab,tab,tab+0x38,v,v)); /* wrong slot holding same pointer */
    CHECK(!w04_bind_link(5,pc,pc,12,12,tab,tab,tab+0x28,v,v+1));
    CHECK(!w04_bind_link(5,pc,pc,12,12,~0ull,~0ull,39,v,v));
    CHECK(w04_bind_pages(576,48,2) && w04_bind_pages(4096,48,3));
    CHECK(!w04_bind_pages(576,48,1) && !w04_bind_pages(0,48,2) && !w04_bind_pages(576,0,2));
    CHECK(!w04_bind_pages(~0ull,48,2) && !w04_bind_pages(64,~0ull,2) && !w04_bind_pages(65536,48,17));
    CHECK(w04_bind_member(0x10040,64,0x10000,2) && w04_bind_member(0x1007f,1,0x10000,2));
    CHECK(w04_bind_member(0x10fc0,64,0x10000,1ull<<63)); CHECK(!w04_bind_member(0x10040,0,0x10000,2));
    CHECK(!w04_bind_member(0x1007f,2,0x10000,2) && !w04_bind_member(0x10080,1,0x10000,2));
    CHECK(!w04_bind_member(0x11040,8,0x10000,2) && !w04_bind_member(0x10040,8,0x10001,2));
    CHECK(w04_bind_coverage(0x3000,8192,7,0x2000,0x5fff,7)==1);
    CHECK(w04_bind_coverage(0x3000,8192,2,0x3000,0x4fff,2)==1);
    CHECK(w04_bind_coverage(0x3000,8192,2,0x5000,0x5fff,7)==0);
    CHECK(w04_bind_coverage(0x3000,8192,7,0x3000,0x3fff,7)<0); /* partial covering descriptor */
    CHECK(w04_bind_coverage(0x3000,8192,7,0x3000,0x4fff,2)<0); /* wrong initial type */
    CHECK(w04_bind_coverage(0x3000,8192,2,0x2fff,0x5fff,2)<0);
    CHECK(w04_bind_coverage(0x3000,8192,2,0x3000,0x5000,2)<0);
    CHECK(w04_bind_coverage(~4095ull,8192,2,0,~0ull,2)<0 && w04_bind_coverage(0x3000,8192,2,0x5000,0x3fff,2)<0);
    puts("W04 mediated slot, sizing, descriptor ownership and type controls passed"); return 0;
}
