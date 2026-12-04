/** Host arithmetic and proof controls only; no guest instruction, EFI service or result is simulated. */
#include <stdio.h>
#include "../../firmware/w04_population.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)
typedef struct { unsigned start,end,first,second,reads; } Pages;
static unsigned probe(void *ctx,unsigned va)
{ Pages *p=ctx; ++p->reads; return va==p->start?p->first:va==p->end?p->second:0; }
static void word(unsigned char *p,unsigned long long x)
{ for (unsigned i=0;i<8;++i) p[i]=(unsigned char)(x>>(8*i)); }
int main(void)
{
    Pages p={0x7fccffa,0x7fcd000,7,7,0}; unsigned mask=0;
    CHECK(w04_pop_text(0x2ffa,7) && w04_pop_split(p.start,7,probe,&p,&mask) && mask==63 && p.reads==2);
    CHECK(w04_pop_text(0x12ba,1) && !w04_pop_text(0x12b9,2) && !w04_pop_text(0x1356,2));
    CHECK(!w04_pop_text(0x365c,2) && !w04_pop_text(0x2ffa,0) && !w04_pop_text(0x2ffa,16));
    CHECK(!w04_pop_split(p.start,6,probe,&p,&mask) && mask==0 && p.reads==2);
    CHECK(!w04_pop_split(0xfffffffa,7,probe,&p,&mask) && p.reads==2);
    p.second=1; CHECK(!w04_pop_split(p.start,7,probe,&p,&mask) && mask==15 && p.reads==4);
    p.second=3; CHECK(!w04_pop_split(p.start,7,probe,&p,&mask) && mask==31);
    p.first=0; p.reads=0; CHECK(!w04_pop_split(p.start,7,probe,&p,&mask) && !mask && p.reads==1);
    CHECK(w04_pop_slot(0x1327,48,4,96)); CHECK(w04_pop_slot(0x3024,56,8,96));
    CHECK(!w04_pop_slot(0x3024,48,8,96) && !w04_pop_slot(0x3024,56,4,96) && !w04_pop_slot(0x3024,56,8,63));
    CHECK(!w04_pop_slot(0x2ffa,8,8,96)); CHECK(!w04_pop_slot(0x3024,8,8,W04MapMax+1));
    static W04PopBytes b; unsigned missing=~0u;
    CHECK(!w04_pop_formed(&b,0,&missing) && missing==0);
    for (unsigned i=0;i<40;++i) if (i<4 || i>=8) w04_pop_set(&b,i,1);
    CHECK(w04_pop_formed(&b,0,&missing)); CHECK(!w04_pop_formed(&b,1,&missing));
    CHECK(w04_pop_transfer(&b,144,48,0,48,1,0) && w04_pop_formed(&b,48,&missing));
    CHECK(w04_pop_transfer(&b,144,88,40,56,1,1)); /* backwards overlapping transfer preserves provenance */
    CHECK(w04_pop_formed(&b,96,&missing));
    CHECK(w04_pop_transfer(&b,144,104,0,8,0,0)); CHECK(!w04_pop_formed(&b,96,&missing) && missing==104);
    CHECK(!w04_pop_transfer(&b,144,143,0,2,0,0) && !w04_pop_transfer(&b,144,0,143,2,1,0));
    CHECK(!w04_pop_transfer(&b,144,0,0,0,0,0));
    unsigned char buf[3*W04PopStride]={0}; unsigned bad=0,other=0;
    word(buf+8,0x5000); word(buf+24,2); word(buf+48+8,0x1000); word(buf+48+24,2);
    word(buf+96+8,0x3000); word(buf+96+24,2);
    CHECK(w04_pop_ranges(buf,3,b.order,&bad,&other)); /* disjoint unsorted, exact adjacency */
    word(buf+96+24,3); CHECK(!w04_pop_ranges(buf,3,b.order,&bad,&other) && bad==0 && other==2);
    word(buf+96+24,2); word(buf+96+8,0x1000); CHECK(!w04_pop_ranges(buf,3,b.order,&bad,&other) && bad!=other);
    word(buf+96+8,~4095ull); word(buf+96+24,2); CHECK(!w04_pop_ranges(buf,3,b.order,&bad,&other) && bad==2 && other==2);
    word(buf+96+24,1); CHECK(w04_pop_ranges(buf,3,b.order,&bad,&other));
    word(buf+96+16,1); CHECK(!w04_pop_ranges(buf,3,b.order,&bad,&other));
    word(buf+96+16,0); word(buf+24,0); CHECK(!w04_pop_ranges(buf,3,b.order,&bad,&other) && bad==0);
    CHECK(!w04_pop_ranges(buf,0,b.order,&bad,&other) && !w04_pop_ranges(buf,W04PopMaxDesc+1,b.order,&bad,&other));
    puts("W04 split RX fetch, serialized field provenance and descriptor interval controls passed"); return 0;
}
