/** Host-only CR3 receipt and prospective guest page-table controls. No guest or host CR3 is switched. */
#include <stdio.h>
#include "../../firmware/w04_guest_cr3.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)
typedef struct { unsigned long long t[4][512]; unsigned calls; } Tables;
static int table_word(void *ctx,unsigned long long gpa,unsigned index,unsigned long long *p)
{
    Tables *v=(Tables *)ctx; ++v->calls;
    if (gpa<0x1000 || gpa>=0x5000 || (gpa&4095) || index>=512) return 0;
    *p=v->t[(unsigned)(gpa>>12)-1][index]; return 1;
}
int main(void)
{
    const unsigned long long hi=1ull<<32,nx=1ull<<63,pc=0x07ef0cc2;
    CHECK(w04_root_receipt(pc,pc,pc+3,0x13,nx,1,0,~0u));
    CHECK(w04_root_receipt(pc,pc,pc+3,0x13,0,0,0,~0u));
    CHECK(!w04_root_receipt(pc,pc,pc+3,3,nx,1,0,~0u)); /* CR3 read */
    CHECK(!w04_root_receipt(pc,pc+3,pc+3,0x41,nx,1,0,~0u)); /* preceding #DB */
    CHECK(!w04_root_receipt(pc,pc,pc+3,0x13,nx+1,1,0,~0u)); /* wrong GPR */
    CHECK(!w04_root_receipt(pc,pc,pc+3,0x13,0,1,0,~0u));
    CHECK(!w04_root_receipt(pc,pc+hi,pc+3,0x13,nx,1,0,~0u));
    CHECK(!w04_root_receipt(pc,pc,pc+hi+3,0x13,nx,1,0,~0u));
    CHECK(!w04_root_receipt(pc,pc,pc+3,0x13,nx,1,3,~0u));
    CHECK(!w04_root_receipt(pc,pc,pc+3,0x13,nx,1,0,~(1u<<19)));
    CHECK(w04_root_link(0x200067,0x200000,7));
    CHECK(!w04_root_link(0x201007,0x200000,7) && !w04_root_link(0x200087,0x200000,7));
    CHECK(w04_root_link(nx|0x300067,0x300000,nx|7));
    CHECK(!w04_root_link(0x300007,0x300000,nx|7)); /* table must not be executable */
    CHECK(!w04_root_link(nx|0x300005,0x300000,nx|7));
    CHECK(!w04_root_link(0x300007,0x300000,5)); /* text must not be writable */
    static Tables t; W04RootSwitch s={0};
    unsigned va=0x40a37020,stack=0x40c00000;
    t.t[0][0]=0x2003; t.t[1][1]=0x3003; t.t[2][5]=0x4003; t.t[3][0x37]=0x40a37003;
#define WALK(w,x,n) w04_root_walk(&s,0x1000,va,stack,(w),(x),(n),table_word,&t)
    CHECK(!WALK(0,1,0) && t.calls==4); /* full four-level identity fetch */
    CHECK(!WALK(1,0,0));
    t.t[0][0]&=~2ull; CHECK(WALK(1,0,0)==W02WalkPermission && s.level==3 && s.bad_table==0x1000);
    t.t[0][0]=0x2003; t.t[1][1]|=nx; CHECK(WALK(0,1,1)==W02WalkPermission && s.level==2);
    CHECK(WALK(0,0,0)==W02WalkFormat); /* NX bit with guest NXE disabled */
    t.t[1][1]=0x3003; t.t[3][0x37]|=1ull<<53; CHECK(WALK(0,1,0)==W02WalkFormat);
    t.t[3][0x37]=0x40a38003; CHECK(WALK(0,1,0)==W02WalkAlias && s.bad_va==va);
    t.t[3][0x37]=0; CHECK(WALK(0,1,0)==W02WalkAbsent && s.level==0);
    t.t[2][5]=0x40a01083; CHECK(!WALK(0,1,0)); /* 2 MiB PAT */
    t.t[2][5]=0x40a02083; CHECK(WALK(0,1,0)==W02WalkFormat); /* reserved alignment bit */
    t.t[2][5]=0x40c00083; CHECK(WALK(0,1,0)==W02WalkAlias);
    t.t[2][5]=0x4003; t.t[1][1]=0x40000083; CHECK(WALK(0,1,0)==W04RootGigabyte);
    t.t[1][1]=0x1003; CHECK(WALK(0,1,0)==W04RootCycle);
    t.t[1][1]=stack|3; CHECK(WALK(0,1,0)==W04RootStackAlias);
    t.t[1][1]=hi|3; CHECK(WALK(0,1,0)==W04RootTable && s.bad_table==hi);
    CHECK(w04_root_walk(&s,0,va,stack,0,1,0,table_word,&t)==W04RootTable);
    return 0;
}
