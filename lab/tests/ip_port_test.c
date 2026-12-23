/* Host test of firmware/ip_port.h: the whole map bit by bit, and each access of 1, 2
 * and 4 bytes around the hidden range against a model that looks at single bytes.
 * EXITINFO1 is written from AMD APM vol. 2 (24593 Rev. 3.46), physical p. 1001.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_port_test.c */
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_port.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)
enum { First=0x3f8, Ports=8 };
static uint8_t map[IpIopmBytes+1];

static int is(const char *got, const char *want) { return got && !strcmp(got,want); }
static uint64_t info(uint32_t port, unsigned bytes, unsigned in) { return (uint64_t)port<<16 | bytes<<4 | in; }

static int check_map(uint16_t first, uint32_t ports)
{
    memset(map,0xa5,sizeof map);
    ip_iopm_build(map,first,ports);
    for (uint32_t bit=0;bit<IpIopmBytes*8u;++bit)
        CHECK((map[bit>>3]>>(bit&7)&1)==(bit>=first && bit<first+ports));
    CHECK(map[IpIopmBytes]==0xa5);
    return 0;
}

static int check_accesses(void)
{
    static const uint64_t old=UINT64_C(0x1122334455667788);
    static const uint64_t read[5]={0,UINT64_C(0x11223344556677ff),UINT64_C(0x112233445566ffff),0,0xffffffffu};
    ip_iopm_build(map,First,Ports);
    for (uint32_t port=First-8;port<First+Ports+8;++port)
        for (unsigned bytes=1;bytes<=4;bytes*=2) for (unsigned in=0;in<2;++in) {
            unsigned hidden=0, exits=0;
            for (uint32_t b=port;b<port+bytes;++b) { hidden+=b>=First && b<First+Ports; exits|=map[b>>3]>>(b&7)&1; }
            uint64_t rax=old;
            const char *stop=ip_port_exit(info(port,bytes,in),First,Ports,&rax);
            CHECK(!exits==!hidden);
            if (hidden==bytes) CHECK(!stop && rax==(in?read[bytes]:old));
            else CHECK(is(stop,hidden?"PORT ACROSS THE EDGE":"PORT NOT HIDDEN") && rax==old);
        }
    return 0;
}

static int check_refusals(void)
{
    uint64_t rax=7;
    CHECK(is(ip_port_exit(info(First,1,1)|1u<<2|1u<<9,First,Ports,&rax),"PORT STRING") && rax==7);
    CHECK(is(ip_port_exit(info(First,1,0)|1u<<2|1u<<3|1u<<9,First,Ports,&rax),"PORT STRING") && rax==7);
    CHECK(is(ip_port_exit(info(First,0,1),First,Ports,&rax),"IOIO OPERAND SIZE") && rax==7);
    CHECK(is(ip_port_exit(info(First,1,1),First,0,&rax),"PORT NOT HIDDEN") && rax==7);
    return 0;
}

int main(void)
{
    if (check_map(First,Ports) || check_map(0xfff8,8) || check_map(0,1) || check_map(First,0) ||
        check_accesses() || check_refusals()) return 1;
    puts("ip_port: map, accesses around the range and refusals passed");
    return 0;
}
