/** Host controls for firmware GDT provenance and exact immutable backing. No table-register or NPT writes. */
#include <stdio.h>
#include "../../firmware/w04_firmware_gdt.h"
#include "../../firmware/w04_guest_dt.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)
int main(void)
{
    const unsigned long long gdt=0xfffffeb0, high=1ull<<32, nx=1ull<<63;
    const unsigned start=0xffc84000, size=0x37c000;
    CHECK(w04_fw_gdt_matches(0,gdt,63,gdt,63,gdt,63));
    CHECK(!w04_fw_gdt_matches(1,gdt,63,gdt,63,gdt,63)); /* not an IDT policy */
    CHECK(!w04_fw_gdt_matches(0,gdt+8,63,gdt,63,gdt+8,63)); /* other bytes on the very same pinned page */
    CHECK(!w04_fw_gdt_matches(0,gdt,63,gdt,63,gdt+high,63)); /* captured context differs */
    CHECK(!w04_fw_gdt_matches(0,gdt,63,gdt,62,gdt,63));
    CHECK(!w04_fw_gdt_matches(0,gdt,63,gdt,63,gdt,62));
    CHECK(!w04_fw_gdt_matches(0,0,0,0,0,0,0)); /* no VTF receipt */
    CHECK(!w04_fw_gdt_matches(0,gdt,0x10000,gdt,0x10000,gdt,0x10000));
    /* Real pseudo-descriptor stays a 10-byte private-RAM input, including unaligned high-order bytes. */
    unsigned char operand[]={0x3f,0,0xb0,0xfe,0xff,0xff,0,0,0,0};
    CHECK(w04_ctx_desc(operand,63,gdt)); operand[6]=1; CHECK(!w04_ctx_desc(operand,63,gdt));
    CHECK(w04_fw_gdt_span(gdt,63,start,size));
    CHECK(w04_fw_gdt_span(0xffffffff,0,start,size));
    CHECK(w04_fw_gdt_span(start,0xffff,start,size));
    CHECK(!w04_fw_gdt_span(0xffffffff,1,start,size)); /* end exactly 4 GiB excluded */
    CHECK(!w04_fw_gdt_span(start-1ull,1,start,size)); /* VARS and CODE in one span */
    CHECK(!w04_fw_gdt_span(0xffc00000,0xff,start,size));
    CHECK(!w04_fw_gdt_span(high+gdt,63,start,size));
    CHECK(!w04_fw_gdt_span(~0ull-32,63,start,size));
    CHECK(!w04_fw_gdt_span(gdt,0x10000,start,size));
    CHECK(!w04_fw_gdt_span(gdt,63,start,size+1)); /* overflowing CODE geometry */
    CHECK(!w04_fw_gdt_span(gdt,63,start,0));
    const unsigned long long a=0x3000,b=0x4000,c=0x5000,f=0x100000000ull+0x9000;
#define NPT(l4,l3,l2,l1) w04_fw_gdt_npt((l4),(l3),(l2),(l1),a,b,c,f)
    CHECK(NPT(a|7,b|7,c|7,nx|f|5));
    CHECK(NPT(a|0x27,b|0x67,c|0x27,nx|f|0x65)); /* accessed + dirty bookkeeping only */
    CHECK(!NPT(a|7,b|7,c|7,nx|f|7)); /* writable alias */
    CHECK(!NPT(a|7,b|7,c|7,f|5)); /* VTF must still be NX */
    CHECK(!NPT(a|7,b|7,c|7,nx|f|4));
    CHECK(!NPT(a|7,b|7,c|7,nx|(f-0x1000)|5)); /* neighboring read-only page */
    CHECK(!NPT(a|7,b|7,c|7,nx|(f-high)|5)); /* low address bits match */
    CHECK(!NPT(a|7,b|7,c|0x87,nx|f|5)); /* nested large leaf instead of PT */
    CHECK(!NPT(a|7,c|7,c|7,nx|f|5) && !NPT(b|7,b|7,c|7,nx|f|5));
    return 0;
}
