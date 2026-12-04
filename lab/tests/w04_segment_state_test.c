/** Host controls of the successor's actual exit-field auditor; none are evidence of guest execution. */
#include <stdio.h>
#include "../../firmware/w04_segment.h"
#include "../../firmware/w04_segment_state.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)
#define BIT(f) (1ull<<W04S##f)
int main(void)
{
    const unsigned long long fixture=0x00af9b000000ffffull, hi=1ull<<48;
    W04SegState r={0};
    r.want_sel=r.post_sel=0x38; r.want_attr=w04_seg_attr(fixture); r.post_attr=r.want_attr;
    r.want_ip=r.got_ip=0x07f2e05e; r.want_sp=r.got_sp=0x07fc9af8;
    CHECK(r.want_attr==0xa9b && w04_seg_desc(fixture,1));
    CHECK(!w04_seg_desc(fixture^(1ull<<47),1)); /* Entry presence is mandatory even for CS. */
    w04_seg_exit_fields(&r); CHECK(!r.failed);
    for (unsigned i=0;i<12;++i) {
        r.failed=0; r.post_attr=r.want_attr^(1u<<i); w04_seg_exit_fields(&r);
        CHECK(r.failed==(i==7?0:BIT(Attr))); /* DPL, A, G, L, D etc. still compared */
    }
    r.post_attr=r.want_attr^0x80; r.post_cpl=3; r.post_sel=0x3b; r.post_base=hi;
    r.got_ip|=hi; r.got_sp-=8; r.failed=0; w04_seg_exit_fields(&r);
    CHECK(r.failed==(BIT(Cpl)|BIT(Sel)|BIT(Base)|BIT(Rip)|BIT(Rsp)));
    CHECK(r.first==W04SCpl && r.expected==0 && r.observed==3 && r.post_attr==0xa1b);
    r.post_cpl=0; r.post_sel=r.want_sel; r.post_base=0; r.got_sp=r.want_sp; r.failed=0;
    w04_seg_exit_fields(&r); CHECK(r.failed==BIT(Rip) && r.expected==r.want_ip && r.observed==r.want_ip+hi);
    r.got_ip=r.want_ip; r.want_sel=r.post_sel=0x18; r.want_attr=0xc93;
    for (r.index=1;r.index<=5;++r.index) {
        r.failed=0; r.post_attr=r.want_attr; w04_seg_exit_fields(&r); CHECK(!r.failed);
        for (unsigned i=0;i<12;++i) {
            r.failed=0; r.post_attr=r.want_attr^(1u<<i); w04_seg_exit_fields(&r); CHECK(r.failed==BIT(Attr));
        }
    }
    r.index=3; r.want_sel=r.post_sel=0; r.failed=0; w04_seg_exit_fields(&r); CHECK(!r.failed);
    r.post_base=hi; r.post_sel=8; w04_seg_exit_fields(&r); CHECK(r.failed==(BIT(Base)|BIT(Sel)));
    r.failed=0;
    for (unsigned i=0;i<(unsigned)W04SCount;++i) {
        w04_seg_compare(&r,(enum W04SegField)i,hi+i,hi+i); CHECK(!r.failed);
        w04_seg_compare(&r,(enum W04SegField)i,hi+i,i); CHECK(r.failed==(1ull<<i) && r.first==i && r.expected==hi+i && r.observed==i);
        r.failed=0;
    }
    return 0;
}
