/** Host controls for the exact classifier and provenance/extent gates used before VMRUN. */
#include <stdio.h>
#include "../../firmware/w04_stage_vector.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)

static int lanes(void)
{
    W04StageVectors v={0}; W04VecInsn d;
    unsigned char p[]={0x0f,0x10,0};
    /* Every register form, both directions, including rejected lanes and all
     * non-self XORs. Before any native producer no move has a valid source. */
    const unsigned char ops[]={0x10,0x11,0x28,0x29,0x57};
    for (unsigned i=0;i<sizeof ops;++i) {
        p[1]=ops[i];
        for (unsigned reg=0;reg<8;++reg) for (unsigned rm=0;rm<8;++rm) {
            p[2]=(unsigned char)(0xc0|(reg<<3)|rm);
            enum W04VecOp op=w04_vec_decode(p,3,&d);
            if (reg>=5 || rm>=5 || (p[1]==0x57 && reg!=rm)) { CHECK(op==W04VecReject); continue; }
            unsigned store=p[1]==0x11 || p[1]==0x29;
            CHECK(op==W04VecRegister && d.n==3);
            CHECK(d.reads==(p[1]==0x57?0:1u<<(store?reg:rm)) && d.defines==(1u<<(store?rm:reg)));
            CHECK(w04_vec_ready(&v,&d)==(p[1]==0x57));
        }
    }
    unsigned char load[]={0xf3,0x0f,0x6f,0x20}, copy[]={0x66,0x0f,0x7f,0xe3},
                  store[]={0x0f,0x11,0x18}, zero[]={0x0f,0x57,0xc9};
    CHECK(w04_vec_decode(copy,sizeof copy,&d)==W04VecRegister && !w04_vec_ready(&v,&d));
    CHECK(w04_vec_decode(store,sizeof store,&d)==W04VecStore && !w04_vec_ready(&v,&d));
    CHECK(w04_vec_decode(load,sizeof load,&d)==W04VecLoad && w04_vec_ready(&v,&d) && !d.aligned);
    v.ready|=d.defines; CHECK(v.ready==16);
    CHECK(w04_vec_decode(copy,sizeof copy,&d)==W04VecRegister && w04_vec_ready(&v,&d));
    v.ready|=d.defines; CHECK(v.ready==24);
    CHECK(w04_vec_decode(store,sizeof store,&d)==W04VecStore && w04_vec_ready(&v,&d) && !d.defines);
    CHECK(w04_vec_decode(zero,sizeof zero,&d)==W04VecRegister && w04_vec_ready(&v,&d));
    v.ready|=d.defines; CHECK(v.ready==26);
    return 0;
}

static int addresses(void)
{
    W04VecInsn d;
    /* MOVDQU XMM4,[R13+4*R12-8]; early EOF may never produce an executable form. */
    unsigned char sib[]={0xf3,0x43,0x0f,0x6f,0xa4,0xa5,0xf8,0xff,0xff,0xff};
    for (unsigned n=0;n<sizeof sib;++n) CHECK(w04_vec_decode(sib,n,&d)==(n<4?W04VecOther:W04VecReject));
    CHECK(w04_vec_decode(sib,sizeof sib,&d)==W04VecLoad && d.n==10 && d.defines==16 && !d.reads);
    CHECK(d.base==13 && d.index==12 && d.shift==2 && d.disp==0ull-8 && !d.aligned);
    unsigned char rip[]={0x41,0x0f,0x28,0x05,0,0,0,0x80};
    CHECK(w04_vec_decode(rip,sizeof rip,&d)==W04VecLoad && d.n==8 && d.aligned);
    CHECK(d.base==W04VecRip && d.index==W04VecNoGpr && d.disp==0ull-0x80000000ull);
    unsigned char abs[]={0x41,0x0f,0x11,0x04,0x25,0x78,0x56,0x34,0x12};
    CHECK(w04_vec_decode(abs,sizeof abs,&d)==W04VecStore && !d.aligned && d.reads==1);
    CHECK(d.base==W04VecNoGpr && d.index==W04VecNoGpr && d.disp==0x12345678 && d.n==9);
    unsigned char sp[]={0x66,0x0f,0x7f,0x5c,0x24,0x80,0x90};
    CHECK(w04_vec_decode(sp,sizeof sp,&d)==W04VecStore && d.n==6 && d.reads==8 && d.aligned);
    CHECK(d.base==4 && d.index==W04VecNoGpr && d.disp==0ull-128);
    unsigned char movaps[]={0x0f,0x29,0x10};
    CHECK(w04_vec_decode(movaps,sizeof movaps,&d)==W04VecStore && d.n==3 && d.aligned);
    CHECK(d.base==0 && d.index==W04VecNoGpr && !d.disp && d.reads==4);
    return 0;
}

static int bad_forms(void)
{
    W04VecInsn d;
    static const unsigned char bad[][8]={
        {0x0f,0x57,0x00}, {0x44,0x0f,0x10,0x00}, {0x41,0x0f,0x29,0xc0},
        {0x0f,0x6f,0xc0}, {0xf3,0x0f,0x10,0xc0}, {0x66,0x0f,0x57,0xc0},
        {0xf2,0x0f,0x11,0x00}, {0x67,0x0f,0x28,0x00}, {0xf0,0x0f,0x29,0x00},
        {0x65,0x0f,0x11,0x00}, {0xf3,0xf3,0x0f,0x6f,0x00}, {0x66,0xf3,0x0f,0x7f,0x00},
        {0x41,0xf3,0x0f,0x6f,0x00}, {0x41,0x40,0x0f,0x11,0x00}
    };
    for (unsigned i=0;i<sizeof bad/sizeof bad[0];++i)
        CHECK(w04_vec_decode(bad[i],sizeof bad[i],&d)==W04VecReject);
    static const unsigned char other[][6]={
        {0xc5,0xf8,0x10,0x00}, {0x62,0xf1,0x7c,0x08,0x10,0x00}, {0x0f,0x58,0xc0}, {0x48,0x89,0xc8}
    };
    for (unsigned i=0;i<sizeof other/sizeof other[0];++i)
        CHECK(w04_vec_decode(other[i],sizeof other[i],&d)==W04VecOther);
    return 0;
}

static int extent(void)
{
    unsigned low=0x2000000, image=low+0x1000, size=0x3000, rsp=image+0x7200, stack=rsp&~4095u;
#define IN(a,al) w04_vec_extent((a),(al),low,image,size,rsp)
    CHECK(IN(image,1) && IN(image+size-16,1) && !IN(image+size-15,0));
    CHECK(IN(image+0xfff,0) && !IN(image+0xfff,1));
    CHECK(IN(stack,1) && IN(stack+4080,1) && !IN(stack+4081,0));
    CHECK(!IN(stack-1,0) && !IN(image-1,0) && !IN(image+size,0));
    CHECK(!IN(image+(1ull<<32),0) && !IN(~0ull-7,0));
    CHECK(!w04_vec_extent(0x1000,0,low,0x1000,size,rsp));
    CHECK(!w04_vec_extent(0x1000,0,low,image,size,0x1100));
    return 0;
}

int main(void)
{
    return lanes() || addresses() || bad_forms() || extent();
}
