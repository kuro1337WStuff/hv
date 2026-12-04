/** Host predicates only. No guest, status synthesis or privileged instruction. */
#include <stdio.h>
#include "../../firmware/w04_allocate_edge.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)

int main(void)
{
    const unsigned long long asked=0x102000, pre=0x8001e00, ret=0x60312bf, high=1ull<<32;
    CHECK(w04_pages_frame(0x5008130,0x5008130,pre,pre-8,ret,ret));
    CHECK(w04_handle_return_edge(pre-8,ret,pre-8,ret,1,ret,pre));
    CHECK(!w04_handle_return_edge(pre-8,ret,pre-16,ret,1,ret,pre)); /* nested RET */
    CHECK(!w04_handle_return_edge(pre-8,ret,pre-8,ret+high,1,ret,pre));
    CHECK(!w04_handle_return_edge(pre-8,ret,pre-8,ret,0,ret,pre)); /* jump to same target */
    CHECK(!w04_handle_return_edge(pre-8,ret,pre-8,ret,1,ret,pre+8));
    CHECK(w04_alloc_output(0,1,asked,asked,asked));
    CHECK(!w04_alloc_output(0,0,asked,asked,asked)); /* unchanged input is not a write */
    CHECK(!w04_alloc_output(0,1,asked,asked+high,asked));
    CHECK(!w04_alloc_output(0,1,asked+4096,asked+4096,asked));
    CHECK(w04_alloc_output(0x800000000000000eull,0,0,asked,asked));
    CHECK(w04_alloc_output(0x8000000000000002ull,0,0,0,asked)); /* unspecified on error */

    unsigned long long lo=0;
    CHECK(w04_alloc_copy_range(0x1000,8,8,0,&lo) && lo==0x1000);
    CHECK(w04_alloc_copy_range(0x1000,8,8,1,&lo) && lo==0xfc8);
    CHECK(w04_alloc_copy_range(63,64,1,1,&lo) && lo==0);
    CHECK(!w04_alloc_copy_range(0,2,8,1,&lo));
    CHECK(!w04_alloc_copy_range(~0ull-6,1,8,0,&lo));
    CHECK(!w04_alloc_copy_range(0x1000,9,8,0,&lo));
    CHECK(!w04_alloc_copy_range(0x1000,65,1,1,&lo));
    CHECK(!w04_alloc_copy_range(0x1000,1,4,0,&lo));
    CHECK(!w04_alloc_copy_range(0x1000,0,8,0,&lo));
    CHECK(w04_alloc_copy_edge(0x300,3,0x300,8,7,8,0,0x100,0x200,0x108,0x208));
    CHECK(w04_alloc_copy_edge(0x300,2,0x302,2,0,1,1,0x101,0x201,0xff,0x1ff));
    CHECK(w04_alloc_copy_edge(0x300,3,0x303,0,0,8,0,1,2,1,2));
    CHECK(!w04_alloc_copy_edge(0x300,3,0x303,8,7,8,0,0x100,0x200,0x108,0x208));
    CHECK(!w04_alloc_copy_edge(0x300,3,0x300,8,8,8,0,0x100,0x200,0x100,0x200));
    CHECK(!w04_alloc_copy_edge(0x300,2,0x302,2,0,1,1,0x101,0x201,0xff,0x200));

    CHECK(w04_alloc_decision(0x3132d,0x3144c,1,high,1));
    CHECK(w04_alloc_decision(0x3132d,0x31333,high,1,0));
    CHECK(w04_alloc_decision(0x3132d,0x31333,1,1,0));
    CHECK(!w04_alloc_decision(0x3132d,0x31333,1,high,1));
    CHECK(!w04_alloc_decision(0x3132d,0x3144c,1,high,0));
    CHECK(!w04_alloc_decision(0x3132d,high+0x3144c,1,high,1));
    CHECK(!w04_alloc_decision(0x3132a,0x3144c,1,high,1));
    return 0;
}
