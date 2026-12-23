/* Host test of firmware/ip_log.h: a UART made here from the PC16550D data sheet
 * (SNLS378C, pp. 17-24), and two kinds of ports without one.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_log_test.c */
#include <stdio.h>
#include <string.h>
#include <stdint.h>

typedef enum { Uart, Floating, Echo, NoScratch } Kind;
static Kind kind;
static uint8_t dll, dlm, ier, line_control, mcr, fcr, scratch, last;
static unsigned busy, busy_for, early, foreign, sent, reads;
static char line[40000];

static uint8_t in8(uint16_t port)
{
    const unsigned reg=(unsigned)port-0x3f8;
    ++reads;
    if (reg>7) { ++foreign; return 0xff; }
    if (kind==Floating) return 0xff;
    if (kind==Echo) return last;
    switch (reg) {
    case 0: return line_control&0x80 ? dll : 0;
    case 1: return line_control&0x80 ? dlm : ier;
    case 2: return 1;
    case 3: return line_control;
    case 4: return mcr;
    case 5: if (busy) { --busy; return 0; } return 0x60;
    case 6: return 0;
    default: return kind==NoScratch ? 0 : scratch;
    }
}
static void out8(uint16_t port, uint8_t value)
{
    const unsigned reg=(unsigned)port-0x3f8;
    last=value;
    if (reg>7) { ++foreign; return; }
    if (kind==Floating || kind==Echo) return;
    switch (reg) {
    case 0:
        if (line_control&0x80) { dll=value; break; }
        if (busy) ++early;
        line[sent++]=(char)value; busy=busy_for;
        break;
    case 1: if (line_control&0x80) dlm=value; else ier=value&0x0f; break;
    case 2: fcr=value; break;
    case 3: line_control=value; break;
    case 4: mcr=value; break;
    case 7: scratch=value; break;
    default: ++foreign;
    }
}
#define IP_LOG_IN(port) in8(port)
#define IP_LOG_OUT(port,value) out8(port,value)
#include "../../firmware/ip_log.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)
static IpLog text;

static void fresh(Kind k)
{
    kind=k; dll=12; dlm=0x11; ier=5;    /* a divisor that is no IER: bits 7:4 set */ line_control=0x9b; mcr=0; fcr=0; scratch=0x3c; last=0;
    busy=busy_for=early=foreign=sent=reads=0;
    memset(line,0,sizeof line); memset(&text,0,sizeof text);
}

static int check_find(void)
{
    fresh(Uart);
    CHECK(ip_log_uart(0x3f8) && line_control==0x9b && scratch==0x3c && ier==5 && dll==12 && dlm==0x11 && !foreign);
    CHECK(!ip_log_open(&text) && text.base==0x3f8 && text.ports==8 && text.found==IpLogLegacy);
    CHECK(dll==1 && dlm==0 && line_control==3 && ier==0 && fcr==7 && mcr==3 && !sent && !foreign);
    for (Kind k=Floating;k<=NoScratch;++k) {
        fresh(k);
        const char *stop=ip_log_open(&text);
        CHECK(stop && !strcmp(stop,"NO LOG PORT") && !text.ports && text.found==IpLogNowhere && !sent);
        reads=0;
        ip_log_text(&text,"kept"); ip_log_drain(&text);     /* the ring takes it, no port is touched */
        CHECK(!memcmp(text.ring,"kept",4) && text.written==4 && !text.lost && !reads);
    }
    return 0;
}

static int check_text(void)
{
    fresh(Uart);
    CHECK(!ip_log_open(&text));
    busy_for=3;
    ip_log_text(&text,"HV:A="); ip_log_hex(&text,UINT64_C(0x0123456789abcdef)); ip_log_text(&text,"\r\n");
    CHECK(!strcmp(line,"HV:A=0123456789ABCDEF\r\n") && !early && !text.lost && text.written==23);
    CHECK(busy); ip_log_drain(&text); CHECK(!busy);
    /* The ring keeps the last text and never writes behind its end. */
    for (unsigned i=text.written;i<IpLogRing+5;++i) ip_log_text(&text,"x");
    ip_log_text(&text,"END");
    CHECK(text.written==IpLogRing+8 && !memcmp(text.ring,"xxxxxEND",8) && text.ring[8]=='3' && text.ring[IpLogRing-1]=='x');
    return 0;
}

static int check_stuck(void)
{
    fresh(Uart);
    CHECK(!ip_log_open(&text));
    busy=0xffffffffu; reads=0;
    ip_log_text(&text,"abcd");
    CHECK(!sent && text.lost==4 && text.stuck && reads==IpLogPolls+3 && !memcmp(text.ring,"abcd",4));
    busy=0;                                                 /* it comes back */
    ip_log_text(&text,"ef");
    CHECK(sent==2 && !strcmp(line,"ef") && text.lost==4 && !text.stuck);
    return 0;
}

int main(void)
{
    if (check_find() || check_text() || check_stuck()) return 1;
    puts("ip_log: port found and refused, text, ring and a stuck transmitter passed");
    return 0;
}
