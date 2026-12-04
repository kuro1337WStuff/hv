/** Host controls for static forms, address classification and register receipts; no Windows execution or observed boot outcome. */
#include <stdio.h>
#include "../../firmware/w04_population_windows.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)

int main(void)
{
    const unsigned long long base=0x420000,local=0x705080;
    W04BootMap m={0}; m.arg[1]=base; m.returned=10; m.resumed=13; m.valid=m.stores=31;
    m.value[0]=96; m.value[3]=48; m.value[4]=1; m.desc_count=2; m.capacity=4096;
    CHECK(w04_win_cursor(&m,0,base)); CHECK(w04_win_cursor(&m,1,base+48));
    CHECK(!w04_win_cursor(&m,0,base+8)); CHECK(!w04_win_cursor(&m,2,base+96));
    CHECK(!w04_win_cursor(&m,1,base+40)); /* 48-byte stride, not the ABI prefix size */
    m.status=W04_MAP_SHORT; CHECK(!w04_win_cursor(&m,0,base)); m.status=0;
    m.valid=1; CHECK(!w04_win_cursor(&m,0,base)); m.valid=31;
    m.active=1; CHECK(!w04_win_cursor(&m,0,base)); m.active=0;
    m.stores=29; CHECK(!w04_win_cursor(&m,0,base)); m.stores=31;
    m.value[4]=0; CHECK(!w04_win_cursor(&m,0,base)); m.value[4]=1;
    m.value[0]=95; CHECK(!w04_win_cursor(&m,0,base)); m.value[0]=96;
    m.value[3]=0; CHECK(!w04_win_cursor(&m,0,base)); m.value[3]=48;
    m.desc_count=1; CHECK(!w04_win_cursor(&m,0,base)); m.desc_count=2;
    m.capacity=95; CHECK(!w04_win_cursor(&m,0,base)); m.capacity=96;
    m.arg[1]=0xffffffe0u; CHECK(!w04_win_cursor(&m,0,m.arg[1])); m.arg[1]=base;
    m.returned=0; CHECK(!w04_win_cursor(&m,0,base)); m.returned=1;
    m.resumed=0; CHECK(!w04_win_cursor(&m,0,base));

    for (unsigned i=0;i<2;++i) for (unsigned f=0;f<W04WinFields;++f) {
        unsigned idx=~0u,field=~0u,n=f?8:4; unsigned long long ea=base+48*i+8*f;
        CHECK(w04_win_field(base,96,48,ea,n,0,&idx,&field) && idx==i && field==f);
        CHECK(!w04_win_field(base,96,48,ea,n,1,&idx,&field)); /* write is not a read */
        CHECK(!w04_win_field(base,96,48,ea,n==8?4:8,0,&idx,&field));
        CHECK(!w04_win_field(base,96,48,ea+1,n,0,&idx,&field));
    }
    unsigned idx=0,f=0,reg=0,rex=0,modrm=0;
    CHECK(!w04_win_field(base,96,48,base+4,4,0,&idx,&f)); /* reserved DWORD */
    CHECK(!w04_win_field(base,96,48,base+40,8,0,&idx,&f)); /* extension/padding */
    CHECK(!w04_win_field(base,96,48,base+96,4,0,&idx,&f)); /* unused allocation capacity */
    CHECK(!w04_win_field(base,95,48,base,4,0,&idx,&f));
    CHECK(!w04_win_field(0xfffffff8u,48,48,0xfffffff8u,4,0,&idx,&f));
    CHECK(!w04_win_field(base,96,0,base,4,0,&idx,&f));

    /* Controls use independent instruction bytes, not the decoder's own table as the oracle. */
    const unsigned char ins[6][6]={{0x41,0x0f,0x10,0x06},{0x41,0x0f,0x10,0x4e,0x10},
        {0x0f,0x11,0x45,0xd7},{0xf2,0x41,0x0f,0x10,0x46,0x20},{0xf2,0x0f,0x11,0x45,0xf7},{0x0f,0x11,0x4d,0xe7}};
    const unsigned rv[]={0x9b3ad,0x9b3b1,0x9b3b6,0x9b3ba,0x9b3c0,0x9b3c5},len[]={4,5,4,6,5,4};
    for (unsigned i=0;i<6;++i) {
        unsigned char changed[6];
        CHECK(w04_win_vec_form(i,rv[i],ins[i],len[i]));
        CHECK(!w04_win_vec_form(i,rv[i],ins[i],len[i]-1));
        CHECK(!w04_win_vec_form(i,rv[i]+1,ins[i],len[i]));
        CHECK(!w04_win_vec_form((i+1)%6,rv[i],ins[i],len[i]));
        for (unsigned j=0;j<len[i];++j) changed[j]=ins[i][j];
        for (unsigned j=0;j<len[i];++j) { changed[j]^=1; CHECK(!w04_win_vec_form(i,rv[i],changed,len[i])); changed[j]^=1; }
    }
    CHECK(!w04_win_vec_form(6,rv[0],ins[0],4));
    CHECK(w04_win_use(0x9b3d9,&f,&reg,&rex,&modrm) && f==W04WinType && reg==1 && !rex && modrm==0x4d);
    CHECK(w04_win_use(0x9b3e1,&f,&reg,&rex,&modrm) && f==W04WinPhysical && reg==7);
    CHECK(w04_win_use(0x9b3e8,&f,&reg,&rex,&modrm) && f==W04WinPages && reg==14);
    CHECK(w04_win_use(0x9b488,&f,&reg,&rex,&modrm) && f==W04WinAttribute && reg==1);
    CHECK(!w04_win_use(0x9b3ba,&f,&reg,&rex,&modrm)); /* vector load, not scalar use */
    CHECK(!w04_win_use(0x9b3c0,&f,&reg,&rex,&modrm)); /* stack store */
    CHECK(!w04_win_use(0x9b389,&f,&reg,&rex,&modrm)); /* size/empty test is not a field */

    W04PopWindows w={0}; unsigned char serialized[48];
    for (unsigned i=0;i<sizeof(serialized);++i) serialized[i]=(unsigned char)(7*i+1);
    w04_win_snapshot(&w,serialized);
    for (unsigned i=0;i<40;++i) CHECK(w.returned_prefix[i]==serialized[i]);
    ++serialized[32]; CHECK(w.returned_prefix[32]!=serialized[32]); /* detached from mutable guest bytes */
    CHECK(!w.descriptors && !w.field[W04WinType].pc && !w.field[W04WinAttribute].use_pc);
    unsigned long long padded=0xdeadbeef00000007ull;
    CHECK(w04_win_loaded(W04WinType,0x8b,4,local,local,padded,7,7));
    CHECK(w04_win_loaded(W04WinType,0x8b,4,local,local,0,0,0)); /* reserved type zero still a real value */
    CHECK(!w04_win_loaded(W04WinType,0x8b,4,local,local,padded,7,padded)); /* full destination not zero-extended */
    CHECK(!w04_win_loaded(W04WinType,0x89,4,local,local,padded,7,7));
    CHECK(!w04_win_loaded(W04WinType,0x8b,8,local,local,padded,padded,padded));
    CHECK(!w04_win_loaded(W04WinType,0x8b,4,local,base,padded,7,7));
    CHECK(!w04_win_loaded(W04WinType,0x8b,4,local,local+4,padded,7,7));
    CHECK(!w04_win_loaded(W04WinType,0x8b,4,local,local,padded,8,8));
    CHECK(w04_win_loaded(W04WinPhysical,0x8b,8,local,local+8,1ull<<38,1ull<<38,1ull<<38));
    CHECK(!w04_win_loaded(W04WinPhysical,0x8b,8,local,local+8,1ull<<38,1ull<<38,0));
    CHECK(w04_win_type_edge(9,0,0x98387)); CHECK(w04_win_type_edge(8,0x40,0x98335));
    CHECK(w04_win_type_edge(0,0x80,0x98335)); CHECK(w04_win_type_edge(0x80000000u,0x800,0x98335));
    CHECK(!w04_win_type_edge(9,0x40,0x98387)); CHECK(!w04_win_type_edge(9,0,0x98335));
    CHECK(!w04_win_type_edge(0xffffffffu,0,0x98387));
    puts("W04 Windows descriptor field, copy and native-decision controls passed"); return 0;
}
