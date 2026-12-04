/** Host controls only. Exercise the same original-entry predicate and exact byte-limit reader as firmware. */
#include <stdio.h>
#define HV_W04_SEGMENT_LIMIT 1
#include "../../firmware/w04_segment.h"
#include "../../firmware/w04_segment_state.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)
#define F(x) (1ull<<W04S##x)
static void sample(W04SegState *s,unsigned idx,unsigned sel,unsigned long long entry,unsigned cached,unsigned limit)
{
    unsigned bit=1u<<idx;
    s->index=idx; s->post_sel=s->want_sel=sel; s->post_attr=cached; s->want_attr=w04_seg_attr(entry);
    s->attempted=s->exited=bit; s->sampled=sel?bit:0;
    s->valid=sel && w04_seg_desc(entry,idx==0)?bit:0;
    s->limits[idx].source=w04_limit_word(sel,s->want_attr,w04_limit_bytes(entry));
    s->limits[idx].after=w04_limit_word(sel,cached,limit);
    s->failed=0; w04_seg_exit_fields(s);
}
int main(void)
{
    const unsigned long long cs=0x00af9b000000ffffull, data=0x00cf93000000ffffull,
                             small=0x000093000000ffffull, g=1ull<<55;
    W04SegState r={0};
    CHECK(w04_limit_bytes(cs)==0xffffffffu && w04_limit_bytes(data)==0xffffffffu && w04_limit_bytes(small)==0xffff);
    CHECK(w04_limit_bytes(0x000a000000001234ull)==0xa1234 && w04_limit_bytes(0x008a000000001234ull)==0xa1234fffu);
    CHECK(w04_limit_bytes(0)==0 && w04_limit_bytes(g)==0xfff);
    CHECK(w04_limit_bytes(0xfff)==w04_limit_bytes(g)); /* cannot recover original G from the byte limit */
    CHECK(w04_limit_word(0x38,0xa9b,0xffffffffu)==0x00380a9bffffffffull);
    sample(&r,0,0x38,cs,0x29b,0xffffffffu); CHECK(!r.failed); /* trial 168 raw attrs; limit is a control, not observed */
    sample(&r,0,0x38,cs,0xa9b,0xffffffffu); CHECK(!r.failed);
    sample(&r,0,0x38,cs,0x21b,0xffffffffu); CHECK(!r.failed); /* inherited CS.P rule */
    for (unsigned i=0;i<32;++i) {
        unsigned bad=0xffffffffu^(1u<<i);
        sample(&r,0,0x38,cs,0x29b,bad);
        CHECK(r.failed==F(ByteLimit) && r.expected==0xffffffffu && r.observed==bad);
    }
    for (unsigned idx=0;idx<6;++idx) {
        unsigned long long entry=idx?data:cs; unsigned attr=w04_seg_attr(entry),sel=idx?0x18u:0x38u;
        for (unsigned i=0;i<12;++i) {
            sample(&r,idx,sel,entry,attr^(1u<<i),0xffffffffu);
            CHECK(r.failed==((i==11 || (!idx && i==7))?0:F(Attr)));
        }
        sample(&r,idx,sel,entry,attr^0x840,0xffff); CHECK(r.failed==(F(Attr)|F(ByteLimit)));
        sample(&r,idx,sel,entry,attr,0xffffffffu);
        r.sampled=0; w04_seg_exit_fields(&r); CHECK(r.failed==F(Descriptor));
        r.sampled=r.valid; r.failed=0; r.limits[idx].source^=1ull<<48;
        w04_seg_exit_fields(&r); CHECK(r.failed==F(Descriptor));
    }
    sample(&r,1,0x30,small,0x893,0xffff); CHECK(!r.failed); /* raw G not authoritative in either direction */
    sample(&r,1,0x30,small,0x93,0xfffff); CHECK(r.failed==F(ByteLimit));
    sample(&r,1,0x18,cs,0x29b,0xffffffffu); CHECK(r.failed==F(Descriptor));
    sample(&r,0,0x38,data,0xc93,0xffffffffu); CHECK(r.failed==F(Descriptor));
    sample(&r,1,8,0,0,0); CHECK(r.failed==F(Descriptor)); /* an in-bounds zero GDT slot is not a null selector */
    sample(&r,0,0x38,cs^(1ull<<47),0x29b,0xffffffffu); CHECK(r.failed==F(Descriptor));
    sample(&r,1,0x18,data^(1ull<<40),0xc93,0xffffffffu); CHECK(r.failed==F(Descriptor));
    CHECK(!w04_seg_slot(0x38,0x38,0x3e) && !w04_seg_slot(0x1b,0x1b,0x3f));
    sample(&r,0,0,0,0,0); CHECK(r.failed==F(Descriptor));
    for (unsigned idx=1;idx<6;++idx) {
        r.pre_attr=0; r.limits[idx].before=0x1234;
        sample(&r,idx,0,0,0,0x1234); CHECK(!r.failed);
        sample(&r,idx,0,0,0x800,0xfff); CHECK(r.failed==((idx==3 || idx==4)?F(Attr)|F(ByteLimit):0));
        r.sampled|=1u<<idx; r.failed=0; w04_seg_exit_fields(&r); CHECK((r.failed&F(Descriptor))!=0);
    }
    return 0;
}
