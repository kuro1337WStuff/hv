/** Host controls for the post-allocation contract; no firmware or hardware execution. */
#include <stdio.h>
#include "../../firmware/w04_post_edge.h"
#include "../../firmware/w04_return_edge.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)
int main(void)
{
    const unsigned long long hi=1ull<<32, nf=0x800000000000000eull;
    CHECK(w04_post_arm(nf,0,0x102000,0x31333));
    CHECK(!w04_post_arm(0,0,0x102000,0x31333));
    CHECK(!w04_post_arm(nf,1,0x102000,0x31333));
    CHECK(!w04_post_arm(nf,0,hi+0x102000,0x31333));
    CHECK(!w04_post_arm(nf,0,0x102000,0x3144c));
    CHECK(!w04_post_arm(nf,0,0x102000,hi+0x31333));
    CHECK(w04_post_span(0x1010,16,0x1000,32));
    CHECK(!w04_post_span(0x1011,16,0x1000,32));
    CHECK(!w04_post_span(hi+0x1010,16,0x1000,32));
    CHECK(!w04_post_span(~0ull,16,0x1000,32));
    CHECK(!w04_post_span(~0ull,2,~0ull-1,32));
    CHECK(!w04_post_span(0x1000,0,0x1000,32));
    CHECK(w04_post_source(0x180301,0,0x1000000,0x100001f,0x4ff7f,0x1000000,32));
    CHECK(!w04_post_source(0x180301,0,0x1000000,0x1000020,0x4ff7f,0x1000000,32));
    CHECK(!w04_post_source(0x180301,0,hi+0x1000000,hi+0x100001f,0x4ff7f,0x1000000,32));
    CHECK(!w04_post_source(0x180301,0,0x1000000,0x100001f,0x4017f,0x1000000,32));
    unsigned char z[]={0x0f,0x57,0xc0}, store[]={0x41,0x0f,0x11,0};
    CHECK(w04_post_xmm(0x31af4,z,3)==3 && w04_post_xmm(0x31b7d,z,3)==3);
    CHECK(w04_post_xmm(0x31af7,store,4)==4 && w04_post_xmm(0x31b83,store,4)==4);
    CHECK(!w04_post_xmm(0x31af4,z,2) && !w04_post_xmm(0x31af7,store,3));
    CHECK(!w04_post_xmm(0x31af7,z,3) && !w04_post_xmm(0x31af4,store,4));
    z[2]=0xc1; CHECK(!w04_post_xmm(0x31af4,z,3)); /* must not import XMM1 */
    store[2]=0x10; CHECK(!w04_post_xmm(0x31af7,store,4)); /* no vector load */
    store[2]=0x11; store[3]=8; CHECK(!w04_post_xmm(0x31af7,store,4));
    unsigned char dev[0x70]={0}; dev[0]=1; dev[3]=0x11; dev[4]=0x18; dev[8]=0x58; dev[0x30]=0x48; dev[0x38]=3;
    CHECK(w04_post_device_option(dev,0x1000000,31,0x1000000,32));
    CHECK(!w04_post_device_option(dev,0x1000000,32,0x1000000,32));
    CHECK(!w04_post_device_option(dev,hi+0x1000000,31,0x1000000,32));
    dev[0x38]=2; CHECK(!w04_post_device_option(dev,0x1000000,31,0x1000000,32));
    unsigned char file[0x1a]={0}; file[0]=2; file[3]=0x12; file[4]=0x18; file[8]=0x1a; file[0x14]=1;
    CHECK(w04_post_empty_option(file)); file[0x19]=1; CHECK(!w04_post_empty_option(file));
    file[0x19]=0; file[0x14]=0; CHECK(!w04_post_empty_option(file));
    CHECK(w04_handle_return_edge(0x1108,0x313b5,0x1108,0x313b5,1,0x313b5,0x1110));
    CHECK(!w04_handle_return_edge(0x1108,0x313b5,0x1008,0x313b5,1,0x313b5,0x1010));
    return 0;
}
