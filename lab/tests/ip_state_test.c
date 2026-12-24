/* Host test of firmware/ip_state.h. The whole VMCB is compared with one that is
 * written here field by field from AMD APM vol. 2 (24593 Rev. 3.46), physical pp.
 * 988 and 1241-1250, so a field too many is found as well as one too few. The
 * controls must also pass the entry gate.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_state_test.c */
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_state.h"
#include "../../firmware/ip_gate.h"

#define CHECK(e) do { if (!(e)) { printf("line %d: failed: %s\n",__LINE__,#e); return 1; } } while (0)

static __declspec(align(4096)) uint8_t vmcb[4096], want[4096];
static uint8_t gdt[0x40];
static void w(unsigned at, uint64_t v, unsigned bytes) { memcpy(want+at,&v,bytes); }
static void descriptor(unsigned selector, uint64_t v) { memcpy(gdt+selector,&v,8); }

static IpLive good(void)
{
    IpLive l;
    memset(&l,0,sizeof l);
    memset(gdt,0,sizeof gdt);
    descriptor(0x08,UINT64_C(0x12cf93345678abcd)); /* data, base 12345678h, G = 1 */
    descriptor(0x18,UINT64_C(0x004092000000ffff)); /* data, byte limit FFFFh, G = 0 */
    descriptor(0x38,UINT64_C(0x00af9b000000ffff)); /* 64-bit code */
    l.es=0x08; l.cs=0x38; l.ss=0x18; l.ds=0;
    l.gdt_base=UINT64_C(0x7f00001000); l.gdt_limit=0x3f; l.idt_base=UINT64_C(0x7f00002000); l.idt_limit=0xfff;
    l.cr0=0x80010033u; l.cr2=0x1111; l.cr3=0x22222000; l.cr4=0x668; l.efer=0xd01;
    l.dr6=0xffff0ff0u; l.dr7=0x400; l.rflags=0x246; l.pat=UINT64_C(0x0007040600070406);
    l.rip=UINT64_C(0x33333333); l.rsp=UINT64_C(0x44444440);
    return l;
}

static int check_state(void)
{
    const IpLive l=good();
    memset(vmcb,0,sizeof vmcb); memset(want,0,sizeof want);
    CHECK(!ip_state_fill(vmcb,&l,gdt));
    w(0x400,0x08,2); w(0x402,0xc93,2); w(0x404,0xfabcdfffu,4); w(0x408,0x12345678,8);
    w(0x410,0x38,2); w(0x412,0xa9b,2); w(0x414,0xffffffffu,4);
    w(0x420,0x18,2); w(0x422,0x492,2); w(0x424,0xffff,4);
    w(0x464,0x3f,4); w(0x468,l.gdt_base,8); w(0x484,0xfff,4); w(0x488,l.idt_base,8);
    w(0x4d0,0x1d01,8); w(0x548,l.cr4,8); w(0x550,l.cr3,8); w(0x558,l.cr0,8);
    w(0x560,l.dr7,8); w(0x568,l.dr6,8); w(0x570,l.rflags,8); w(0x578,l.rip,8);
    w(0x5d8,l.rsp,8); w(0x640,l.cr2,8); w(0x668,l.pat,8);
    /* The null DS: a limit of 0 and attributes 0, as `want` has it. */
    for (unsigned i=0;i<sizeof vmcb;++i)
        if (vmcb[i]!=want[i]) { printf("line %d: failed: state byte %03x is %02x, not %02x\n",__LINE__,i,vmcb[i],want[i]); return 1; }
    return 0;
}

static int refused(const IpLive *l, const char *name)
{
    memset(vmcb,0,sizeof vmcb);
    const char *got=ip_state_fill(vmcb,l,gdt);
    return got && !strcmp(got,name);
}

static int check_refusals(void)
{
    IpLive l;
    l=good(); l.efer&=~(uint64_t)0x400; CHECK(refused(&l,"STATE LONG MODE"));
    l=good(); l.cr0&=0x7fffffffu;       CHECK(refused(&l,"STATE LONG MODE"));
    l=good(); l.cr0&=~(uint64_t)1;      CHECK(refused(&l,"STATE LONG MODE"));
    l=good(); l.cr4|=1u<<12;            CHECK(refused(&l,"STATE LA57"));
    l=good(); l.cr4|=1u<<23;            CHECK(refused(&l,"STATE SHADOW STACK"));
    l=good(); l.cs=0;                   CHECK(refused(&l,"STATE SEGMENT"));
    l=good(); l.cs=0x18;                CHECK(refused(&l,"STATE SEGMENT")); /* data */
    l=good(); l.cs=0x3b;                CHECK(refused(&l,"STATE SEGMENT")); /* RPL 3 */
    l=good(); l.ds=0x0c;                CHECK(refused(&l,"STATE SEGMENT")); /* LDT */
    l=good(); l.gdt_limit=0x3e;         CHECK(refused(&l,"STATE SEGMENT")); /* one byte short */
    l=good(); descriptor(0x38,UINT64_C(0x00af1b000000ffff)); CHECK(refused(&l,"STATE SEGMENT")); /* P = 0 */
    l=good(); descriptor(0x38,UINT64_C(0x00cf9b000000ffff)); CHECK(refused(&l,"STATE SEGMENT")); /* L = 0, D = 1 */
    return 0;
}

static int check_controls(void)
{
    const IpLive l=good();
    for (int way=0;way<4;++way) {
        const int wire=way&1, several=way>>1;
        memset(vmcb,0,sizeof vmcb); memset(want,0,sizeof want);
        ip_state_controls(vmcb,0x10000,0x20000,0x30000,wire,several);
        w(0x008,several?0x40000000u:0,4);
        w(0x00c,several?0x9c400002u:0x9c400000u,4); w(0x010,wire?0x7f:0x7d,4);
        w(0x040,0x10000,8); w(0x048,0x20000,8); w(0x058,UINT64_C(0x100000001),8);
        w(0x090,1,8); w(0x0b0,0x30000,8);
        for (unsigned i=0;i<sizeof vmcb;++i)
            if (vmcb[i]!=want[i]) { printf("line %d: failed: controls byte %03x is %02x, not %02x\n",__LINE__,i,vmcb[i],want[i]); return 1; }
        CHECK(!ip_state_fill(vmcb,&l,gdt));
        CHECK(!ip_entry_gate(vmcb,1u<<11,several,0,IpListenNo));
    }
    return 0;
}

int main(void)
{
    if (check_state() || check_refusals() || check_controls()) return 1;
    puts("ip_state: state, refusals and controls passed");
    return 0;
}
