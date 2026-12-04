/** Host arithmetic and receipt controls only. No Windows, firmware or bench outcome is simulated. */
#include <stdio.h>
#include "../../firmware/w04_boot_map.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)
int main(void)
{
    const unsigned frame=0x4000108; unsigned long long a[5]={frame+56,0,frame+64,frame+72,frame+84};
    CHECK(w04_map_shape(a,0,frame)); CHECK(!w04_map_shape(a,0,frame+8));
    a[4]=frame+40; CHECK(!w04_map_shape(a,0,frame)); /* fifth pointer slot is not an output */
    a[4]=frame+76; CHECK(!w04_map_shape(a,0,frame)); /* tail of stride */
    a[4]=frame+84; a[1]=frame+48; CHECK(w04_map_shape(a,8,frame)); CHECK(!w04_map_shape(a,9,frame));
    a[1]=frame-8; CHECK(!w04_map_shape(a,16,frame)); a[1]=0xfffffff8u;
    CHECK(w04_map_shape(a,8,frame)); CHECK(!w04_map_shape(a,16,frame)); a[1]+=1ull<<32; CHECK(!w04_map_shape(a,0,frame));
    a[1]=0x6000000; CHECK(w04_map_shape(a,W04MapMax,frame)); CHECK(!w04_map_shape(a,W04MapMax+1,frame));
    CHECK(!w04_map_shape(a,~0ull,frame)); a[4]=frame+85; CHECK(!w04_map_shape(a,8,frame));
    for (unsigned i=0;i<5;++i) a[i]=0;
    CHECK(w04_map_shape(a,0,frame)); CHECK(!w04_map_shape(a,0,0xfffffff8u));
    CHECK(w04_map_pop(frame,frame,0x4000,0x4000,0x4000,frame+8));
    CHECK(!w04_map_pop(frame,frame-8,0x4000,0x4000,0x4000,frame+8));
    CHECK(!w04_map_pop(frame,frame,0x4001,0x4000,0x4000,frame+8));
    CHECK(!w04_map_pop(frame,frame,0x4000,0x4000,0x4001,frame+8));
    CHECK(!w04_map_pop(frame,frame,0x4000,0x4000,0x4000,frame+16));
    unsigned long long lo=0;
    CHECK(w04_map_rep(0x2000,2,8,1,&lo) && lo==0x1ff8); CHECK(w04_map_rep(0x2000,1,8,0,&lo) && lo==0x2000);
    CHECK(w04_map_rep(0xfffffff8u,1,8,0,&lo)); CHECK(!w04_map_rep(0xffffffffu,2,1,0,&lo));
    CHECK(!w04_map_rep(0,2,8,1,&lo)); CHECK(!w04_map_rep(0x2000,0,8,1,&lo));
    CHECK(!w04_map_rep(0,1,4,0,&lo)); CHECK(!w04_map_rep(0,W04MapMax/8+1,8,0,&lo));
    CHECK(w04_map_descriptor(0,1)); CHECK(w04_map_descriptor(~4095ull,1)); CHECK(!w04_map_descriptor(~4095ull,2));
    CHECK(!w04_map_descriptor(0,0)); CHECK(!w04_map_descriptor(0x2001,1));
    W04BootMap m={0}; unsigned valid=77; m.status=W04_MAP_INVALID;
    CHECK(w04_map_result(&m,&valid) && !valid); m.arg[0]=1; m.arg[1]=2; CHECK(!w04_map_result(&m,&valid));
    m.status=W04_MAP_SHORT; m.value[0]=96; CHECK(!w04_map_result(&m,&valid)); m.stores=29;
    CHECK(w04_map_result(&m,&valid) && valid==1); m.capacity=96; CHECK(!w04_map_result(&m,&valid) && !valid);
    m.status=0; m.key_load=1; m.value[2]=m.key=0xabc; m.value[3]=48; m.value[4]=1;
    CHECK(!w04_map_result(&m,&valid)); m.stores=31; CHECK(!w04_map_result(&m,&valid)); /* missing actual outputs */
    for (unsigned i=0;i<5;++i) m.arg[i]=frame+64+8*i;
    CHECK(w04_map_result(&m,&valid) && valid==31);
    --m.key; CHECK(!w04_map_result(&m,&valid)); ++m.key; m.key_load=0; CHECK(!w04_map_result(&m,&valid)); m.key_load=1;
    --m.value[0]; CHECK(!w04_map_result(&m,&valid)); ++m.value[0]; m.value[3]=32; CHECK(!w04_map_result(&m,&valid));
    m.value[3]=0; CHECK(!w04_map_result(&m,&valid)); m.value[3]=48; --m.capacity; CHECK(!w04_map_result(&m,&valid));
    ++m.capacity; m.value[4]=2; CHECK(!w04_map_result(&m,&valid)); m.value[4]=1; m.status=2; CHECK(!w04_map_result(&m,&valid));
    puts("W04 map shape, return, descriptor and status controls passed"); return 0;
}
