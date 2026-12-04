/** Host-side form and register-lifetime contracts only. No firmware or Windows execution. */
#include <stdio.h>
#include "../../firmware/w04_dxe_binding.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while (0)
int main(void)
{
    const unsigned pc[]={0x33500,0x33503,0x33506},len[]={3,3,2};
    unsigned char bytes[][3]={{0x48,0x8b,0xd7},{0x48,0x8b,0xce},{0xff,0xd0,0}};
    for (unsigned i=0;i<3;++i) {
        CHECK(w04_bind_free_form(i+1,pc[i],bytes[i],len[i]));
        CHECK(!w04_bind_free_form(i+1,pc[i]+1,bytes[i],len[i]));
        CHECK(!w04_bind_free_form(i+1,pc[i],bytes[i],len[i]-1));
        CHECK(!w04_bind_free_form(i+2,pc[i],bytes[i],len[i]));
        CHECK(!w04_bind_form(i+1,pc[i],bytes[i],len[i]));
        for (unsigned j=0;j<len[i];++j) {
            bytes[i][j]^=1; CHECK(!w04_bind_free_form(i+1,pc[i],bytes[i],len[i])); bytes[i][j]^=1;
        }
    }
    CHECK(!w04_bind_free_form(3,pc[2],NULL,2));
    const unsigned t=0x10000,v=0x20000,p=pc[2];
    CHECK(w04_bind_table_link(3,p,p,18,18,t,t,t+0x30,0x30,v,v));
    CHECK(!w04_bind_table_link(2,p,p,18,18,t,t,t+0x30,0x30,v,v)); /* missing RCX receipt */
    CHECK(!w04_bind_table_link(3,p,p,18,19,t,t,t+0x30,0x30,v,v)); /* same numbers, stale slot */
    CHECK(!w04_bind_table_link(3,p,p+1,18,18,t,t,t+0x30,0x30,v,v));
    CHECK(!w04_bind_table_link(3,p,p,18,18,t,t+8,t+0x38,0x30,v,v)); /* cloned table */
    CHECK(!w04_bind_table_link(3,p,p,18,18,t,t,t+0x28,0x30,v,v));
    CHECK(!w04_bind_table_link(3,p,p,18,18,t,t,t+0x38,0x38,v,v));
    CHECK(!w04_bind_table_link(3,p,p,18,18,t,t,t+0x30,0x30,v,v+1));
    CHECK(!w04_bind_table_link(3,p,p,18,18,0xffffffd0u,0xffffffd0u,0,0x30,v,v));
    puts("W04 FreePages register shuffle and slot link controls passed"); return 0;
}
