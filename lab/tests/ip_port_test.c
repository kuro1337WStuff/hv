/* Host test of firmware/ip_port.h: the whole map bit by bit, and each access of 1, 2
 * and 4 bytes around the hidden range against a model that looks at single bytes. The
 * registers behind the range are those of firmware/ip_uart.h (ip_uart_test.c).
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

/* A port whose registers show different values: offsets 0 to 7 read as in Shows. */
static const uint8_t Shows[8]={0x00,0x05,0x01,0x1b,0x0b,0x60,0x00,0x3c};
static IpUart port_state(void)
{
    IpUart u;
    memset(&u,0,sizeof u);
    u.ier=0x05; u.lcr=0x1b; u.mcr=0x0b; u.scr=0x3c;
    return u;
}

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
    const IpUart before=port_state();
    ip_iopm_build(map,First,Ports);
    for (uint32_t port=First-8;port<First+Ports+8;++port)
        for (unsigned bytes=1;bytes<=4;bytes*=2) for (unsigned in=0;in<2;++in) {
            unsigned hidden=0, exits=0;
            for (uint32_t b=port;b<port+bytes;++b) { hidden+=b>=First && b<First+Ports; exits|=map[b>>3]>>(b&7)&1; }
            uint64_t rax=old;
            IpUart u=before;
            const char *stop=ip_port_exit(info(port,bytes,in),&u,First,Ports,&rax);
            CHECK(!exits==!hidden);
            if (hidden!=bytes) {
                CHECK(is(stop,hidden?"PORT ACROSS THE EDGE":"PORT NOT HIDDEN") && rax==old && !memcmp(&u,&before,sizeof u));
                continue;
            }
            uint64_t want=old;
            if (in) {
                if (bytes==4) want=0;
                for (unsigned i=0;i<bytes;++i)
                    want=(want&~(UINT64_C(0xff)<<8*i)) | (uint64_t)Shows[port-First+i]<<8*i;
                CHECK(!memcmp(&u,&before,sizeof u));
            }
            CHECK(!stop && rax==want);
        }
    return 0;
}

/* The bytes of one access go to consecutive registers, the lowest first. */
static int check_writes(void)
{
    uint64_t rax=UINT64_C(0xffffffff80010a41);      /* 41h THR, 0Ah IER, 01h FCR, 80h LCR */
    IpUart u=port_state();
    CHECK(!ip_port_exit(info(First,4,0),&u,First,Ports,&rax) && rax==UINT64_C(0xffffffff80010a41));
    CHECK(u.ier==0x0a && u.fifo==1 && u.lcr==0x80 && !u.dll && !u.dlm);
    rax=0x3412;                                     /* DLAB is set now: the latches */
    CHECK(!ip_port_exit(info(First,2,0),&u,First,Ports,&rax) && u.dll==0x12 && u.dlm==0x34 && u.ier==0x0a);
    rax=0;
    CHECK(!ip_port_exit(info(First,2,1),&u,First,Ports,&rax) && rax==0x3412);
    rax=0x1703;                                     /* LCR, MCR: the rest of RAX is not sent */
    u=port_state();
    CHECK(!ip_port_exit(info(First+3,2,0),&u,First,Ports,&rax) && u.lcr==0x03 && u.mcr==0x17 && u.scr==0x3c);
    rax=0x41;                                       /* in loopback what goes out comes in */
    CHECK(!ip_port_exit(info(First,1,0),&u,First,Ports,&rax));
    rax=UINT64_C(0xaaaaaaaaaaaaaaaa);
    CHECK(!ip_port_exit(info(First,1,1),&u,First,Ports,&rax) && rax==UINT64_C(0xaaaaaaaaaaaaaa41) && !u.count);
    return 0;
}

static int check_refusals(void)
{
    const IpUart before=port_state();
    IpUart u=before;
    uint64_t rax=7;
    CHECK(is(ip_port_exit(info(First,1,1)|1u<<2|1u<<9,&u,First,Ports,&rax),"PORT STRING") && rax==7);
    CHECK(is(ip_port_exit(info(First,1,0)|1u<<2|1u<<3|1u<<9,&u,First,Ports,&rax),"PORT STRING") && rax==7);
    CHECK(is(ip_port_exit(info(First+3,1,0)|1u<<2|1u<<9,&u,First,Ports,&rax),"PORT STRING") && rax==7);
    CHECK(is(ip_port_exit(info(First,0,1),&u,First,Ports,&rax),"IOIO OPERAND SIZE") && rax==7);
    CHECK(is(ip_port_exit(info(First,1,1),&u,First,0,&rax),"PORT NOT HIDDEN") && rax==7);
    CHECK(!memcmp(&u,&before,sizeof u));
    return 0;
}

int main(void)
{
    if (check_map(First,Ports) || check_map(0xfff8,8) || check_map(0,1) || check_map(First,0) ||
        check_accesses() || check_writes() || check_refusals()) return 1;
    puts("ip_port: map, accesses around the range, writes in order and refusals passed");
    return 0;
}
