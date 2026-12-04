#include <stdio.h>
#include <string.h>
#include "../../firmware/w04_stage_context.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)
static void put(unsigned char *p,unsigned n,unsigned long long v)
{
    while (n--) { *p++=(unsigned char)v; v>>=8; }
}
int main(void)
{
    const unsigned rva[]={0x3141d,0x14b010,0x14b013,0x14b017},len[]={3,3,4,4};
    const unsigned char bytes[][4]={{15,32,0xd9},{15,1,1},{15,1,0x49,10},{15,0,0x41,20}};
    for (unsigned i=0;i<4;++i) {
        unsigned site=w04_ctx_site(rva[i]); CHECK(site==i+1);
        CHECK(w04_ctx_decode(site,bytes[i],len[i])==len[i]);
        CHECK(!w04_ctx_decode(site,bytes[i],len[i]-1));
        for (unsigned j=0;j<len[i];++j) {
            unsigned char bad[4]; memcpy(bad,bytes[i],4); bad[j]^=1;
            CHECK(!w04_ctx_decode(site,bad,len[i]));
        }
    }
    CHECK(!w04_ctx_site(0x14b01b));
    CHECK(w04_ctx_range(0x200000,0x2007f6,10)); CHECK(!w04_ctx_range(0x200000,0x2007f7,10));
    CHECK(!w04_ctx_range(0x200000,0x1fffff,2)); CHECK(!w04_ctx_range(~0ull-8,~0ull-5,10));
    CHECK(w04_ctx_receipt(3,0x23451d,0x23451d,~0u));
    CHECK(!w04_ctx_receipt(0x41,0x234520,0x23451d,~0u)); CHECK(!w04_ctx_receipt(3,0x234520,0x23451d,~0u));
    CHECK(!w04_ctx_receipt(3,0x23451d,0x23451d,8));
    /* An independently laid-out packed trial shape, including intentionally unaligned tables. */
    unsigned char p[0x1f8]={0};
    const unsigned image=0x2340000,size=0x1bf000,handle=0x45670,table=0x543210,src=0x1000000;
    W04StageContext c={0}; c.receipts=4; c.cr3=0x12345000; c.gdt=0x13245678; c.idt=0x91012421;
    c.gdlim=0x37; c.idlim=0xfff; c.ldt=0x38;
    memcpy(p,"BOOT APP",8); p[8]=2; put(p+12,4,sizeof(p)); put(p+16,4,0x8664);
    put(p+24,8,image); put(p+32,4,size); p[0x24]=0x3c; p[0x28]=0x80;
    put(p+0x2c,4,0x14e); put(p+0x30,4,0x196); put(p+0x34,4,0x1dc); p[0x1dc]=1;
    p[0x3c]=1; p[0x40]=0x14; p[0x44]=1; p[0x48]=0x30; p[0x4c]=0x10;
    put(p+0x60,8,image>>12); put(p+0x70,8,size>>12); p[0x78]=8; put(p+0x7c,4,0xd0000002);
    memcpy(p+0x80,"BTAPENT",7); put(p+0x88,4,0x8001);
    unsigned char *d=p+0xac,*f=p+0x11c,*a=p+0x1ba;
    put(d,4,0x11000001); d[4]=0x18; d[8]=0x58; d[16]=0x70; d[0x30]=0x48; d[0x38]=3;
    put(d+0x3c,8,src); put(d+0x44,8,0x12344); memcpy(p+0x14e,d+0x28,0x48);
    put(f,4,0x12000002); f[4]=0x18; f[8]=0x1a; f[0x14]=1;
    p[0x196]=2; put(p+0x19e,8,handle); put(p+0x1a6,8,table); put(p+0x1b2,8,c.cr3);
    put(a,2,c.gdlim); put(a+2,8,c.gdt); put(a+10,2,c.idlim); put(a+12,8,c.idt); put(a+20,2,c.ldt);
    for (unsigned i=0;i<6;++i) { c.selectors[i]=(unsigned short)(0x10+8*i); put(a+22+2*i,2,c.selectors[i]); }
#define BLOCK(n) w04_ctx_block(p,n,&c,image,size,handle,table,src,0x12345)
    CHECK(BLOCK(sizeof(p))); CHECK(!BLOCK(sizeof(p)-1));
    const unsigned corrupt[]={0,12,0x24,0x28,0x2c,0x30,0x34,0x70,0x80,0xbc,0x14e,0x1a2,0x1aa,0x1b6,0x1dc};
    for (unsigned i=0;i<sizeof(corrupt)/sizeof(corrupt[0]);++i) {
        p[corrupt[i]]^=1; CHECK(!BLOCK(sizeof(p))); p[corrupt[i]]^=1;
    }
    for (unsigned i=0;i<34;++i) { a[i]^=1; CHECK(!BLOCK(sizeof(p))); a[i]^=1; }
    c.receipts=3; CHECK(!BLOCK(sizeof(p)));
    return 0;
}
