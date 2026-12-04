/** Host predicates for the guest paging-mode query, not a Windows execution trace. */
#include <stdio.h>
#include "../../firmware/w04_guest_cr.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)
int main(void)
{
    const unsigned long long pc=0x07eef5ab, valid=1ull<<63, wide=1ull<<32;
    const unsigned mask=0xffffffffu, frame=0x7cde008;
    unsigned cr=42,dst=42;
    CHECK(!w04_cr_read_form(0x22,0,0xc0,3,&cr,&dst) && cr==42 && dst==42); /* write */
    CHECK(!w04_cr_read_form(0x20,0,0,3,&cr,&dst)); /* noncanonical ModRM */
    CHECK(!w04_cr_read_form(0x20,0x44,0xc0,4,&cr,&dst)); /* CR8 */
    CHECK(!w04_cr_read_form(0x20,0,0xd8,3,&cr,&dst)); /* CR3 is not a query result */
    CHECK(!w04_cr_read_form(0x20,0,0xc4,3,&cr,&dst)); /* RSP */
    CHECK(!w04_cr_read_form(0x20,0x41,0xc0,3,&cr,&dst));
    CHECK(w04_cr_read_form(0x20,0,0xc0,3,&cr,&dst) && cr==0 && dst==0);
    CHECK(w04_cr_read_form(0x20,0,0xe0,3,&cr,&dst) && cr==4 && dst==0);
    CHECK(w04_cr_read_form(0x20,0x41,0xe0,4,&cr,&dst) && cr==4 && dst==8);
    CHECK(w04_cr_read_receipt(0,0,3,0,mask,1,pc,pc,pc+3,0,valid));
    CHECK(w04_cr_read_receipt(4,0,3,0,mask,0,pc,pc,pc+3,4,0)); /* sealed instruction without DecodeAssists */
    CHECK(!w04_cr_read_receipt(0,0,3,3,mask,1,pc,pc,pc+3,0,valid));
    CHECK(!w04_cr_read_receipt(0,0,3,0,mask-1,1,pc,pc,pc+3,0,valid));
    CHECK(!w04_cr_read_receipt(0,0,3,0,mask,1,pc,pc,pc+3,0,0)); /* no MOV indication */
    CHECK(!w04_cr_read_receipt(4,0,3,0,mask,1,pc,pc,pc+3,4,valid+1)); /* different GPR */
    CHECK(!w04_cr_read_receipt(0,0,3,0,mask,1,pc,pc,pc+3,0,valid+16)); /* reserved EXITINFO */
    CHECK(!w04_cr_read_receipt(0,0,3,0,mask,1,pc,pc,pc+3,0x10,valid)); /* write */
    CHECK(!w04_cr_read_receipt(4,0,3,0,mask,1,pc,pc,pc+3,0,valid)); /* wrong CR */
    CHECK(!w04_cr_read_receipt(0,0,3,0,mask,1,pc,pc+3,pc+3,0x41,valid)); /* stale #DB */
    CHECK(!w04_cr_read_receipt(0,0,3,0,mask,1,pc,pc+wide,pc+3,0,valid));
    CHECK(!w04_cr_read_receipt(0,0,3,0,mask,1,pc,pc,pc+3+wide,0,valid));
    CHECK(w04_query_long_mode(0x80010033,0x220,0x29b,0x1500));
    CHECK(w04_query_long_mode(0x80010033,0x220,0x29b,0x1d00)); /* existing guest NXE */
    CHECK(!w04_query_long_mode(0x33,0x220,0x29b,0x1500)); /* LMA but PG clear */
    CHECK(!w04_query_long_mode(0x80010033,0x200,0x29b,0x1500)); /* missing PAE */
    CHECK(!w04_query_long_mode(0x80010033,0x1220,0x29b,0x1500)); /* five-level paging outside W02 contract */
    CHECK(!w04_query_long_mode(0x80010033,0x220,0x49b,0x1500));
    CHECK(!w04_query_long_mode(0x80010033,0x220,0x29b,0x1100)); /* LMA absent */
    CHECK(!w04_query_long_mode(0x80010033,0x220,0x29b,wide+0x1500));
    CHECK(!w04_query_long_mode(0x80010033,0x220,0x29b,0x1700)); /* MBZ */
    CHECK(!w04_query_long_mode(0x80010033,0x220,0x29b,0x1502)); /* RAZ */
    CHECK(w04_query_efer_read(0xc0000080u,0,pc,pc,pc+2,0x7c,0));
    CHECK(!w04_query_efer_read(0x10,0,pc,pc,pc+2,0x7c,0));
    CHECK(!w04_query_efer_read(0xc0000080u,0,pc,pc,pc+2,0x7c,1));
    CHECK(!w04_query_efer_read(0xc0000080u,3,pc,pc,pc+2,0x7c,0));
    CHECK(!w04_query_efer_read(0xc0000080u,0,pc,pc,pc+3,0x7c,0));
    CHECK(!w04_query_efer_read(0xc0000080u,0,pc,pc,pc+2,0x41,0));
    W04PagingQuery q={0};
    CHECK(!w04_query_site(&q,W04ReadEfer,W04PagingEfer,frame,frame));
    CHECK(w04_query_site(&q,W04ReadCr0,W04PagingCr0,frame,frame));
    w04_query_sample(&q,W04ReadCr0,frame,10,0x80010033);
    CHECK(q.pending==1 && q.retired[0]==0 && q.value[0]==0x80010033 && q.nrip[0]==10);
    CHECK(!w04_query_site(&q,W04ReadEfer,W04PagingEfer,frame+8,frame+8));
    CHECK(!w04_query_site(&q,W04ReadEfer,W04PagingEfer,frame,frame-8));
    CHECK(!w04_query_site(&q,W04ReadEfer,W04PagingEfer+1,frame,frame));
    CHECK(w04_query_site(&q,W04ReadEfer,W04PagingEfer,frame,frame));
    w04_query_sample(&q,W04ReadEfer,frame,20,0xd00);
    CHECK(!w04_query_return(&q,frame,123,0));
    CHECK(w04_query_site(&q,W04ReadCr4,W04PagingCr4,frame,frame));
    w04_query_sample(&q,W04ReadCr4,frame,30,0x220);
    CHECK(!w04_query_return(&q,frame+wide,123,0));
    CHECK(!w04_query_return(&q,frame,123,1) && !q.returns);
    CHECK(w04_query_return(&q,frame,123,0) && q.first_return==123 && !q.first_al && !q.phase && q.returns==1);
    CHECK(w04_query_site(&q,W04ReadCr0,W04PagingCr0,frame+8,frame+8));
    w04_query_sample(&q,W04ReadCr0,frame+8,110,0x80000033);
    CHECK(q.value[0]==0x80010033 && q.nrip[0]==10); /* retain the first witnessed query */
    CHECK(w04_query_successor(10,10,5,15,100,101));
    CHECK(!w04_query_successor(10,11,4,15,100,101));
    CHECK(!w04_query_successor(10,10,5,15,100,100)); /* no new #DB */
    CHECK(!w04_query_successor(10,10,5,15+wide,100,101));
    return 0;
}
