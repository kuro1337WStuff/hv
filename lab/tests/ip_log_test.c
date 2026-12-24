/* Host test of firmware/ip_log.h: a UART made here from the PC16550D data sheet
 * (SNLS378C, pp. 17-24), one that goes away and comes back, and ports without one.
 * The start state of the guest's port is in ip_uart_test.c.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_log_test.c */
#include <stdio.h>
#include <string.h>
#include <stdint.h>

typedef enum { Uart, Floating, Echo, NoScratch } Kind;
static Kind kind;
static uint8_t dll, dlm, ier, line_control, mcr, fcr, scratch, last;
static unsigned busy, busy_for, early, foreign, sent, reads, die_at;
static unsigned gone;                  /* every read gives ones, a write does nothing */
static unsigned zeros;                 /* every read gives zeros, a write does nothing */
static unsigned shifting;              /* reads of LSR with THRE set and TEMT still clear */
static uint8_t fifo_error;             /* LSR bit 7 (p. 22) */
static uint8_t came[64];               /* what has come from the other side, in the FIFO */
static unsigned in_count, in_next, plain; /* plain: no FIFO, so IIR bits 7:6 are 0 (p. 17) */
static char line[40000];

static uint8_t in8(uint16_t port)
{
    const unsigned reg=(unsigned)port-0x3f8;
    ++reads;
    if (reg>7) { ++foreign; return 0xff; }
    if (gone || kind==Floating) return 0xff;
    if (zeros) return 0;
    if (kind==Echo) return last;
    switch (reg) {
    case 0: return line_control&0x80 ? dll : in_next<in_count ? came[in_next++] : 0;
    case 1: return line_control&0x80 ? dlm : ier;
    case 2: return fcr&1 && !plain ? 0xc1 : 0x01;
    case 3: return line_control;
    case 4: return mcr;
    case 5:
        if (busy) { --busy; return in_next<in_count; }
        if (shifting) { --shifting; return 0x20; }
        return (uint8_t)(0x60 | fifo_error | (in_next<in_count));
    case 6: return 0;
    default: return kind==NoScratch ? 0 : scratch;
    }
}
static void out8(uint16_t port, uint8_t value)
{
    const unsigned reg=(unsigned)port-0x3f8;
    last=value;
    if (reg>7) { ++foreign; return; }
    if (gone || zeros || kind==Floating || kind==Echo) return;
    switch (reg) {
    case 0:
        if (line_control&0x80) { dll=value; break; }
        if (busy) ++early;
        line[sent++]=(char)value; busy=busy_for;
        if (sent==die_at) gone=1;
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

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: failed: %s\n",__LINE__,#e); return 1; } } while (0)
static IpLog text;

static void fresh(Kind k)
{
    kind=k; dll=12; dlm=0x11; ier=5;    /* a divisor that is no IER: bits 7:4 set */ line_control=0x9b; mcr=0; fcr=0; scratch=0x3c; last=0;
    busy=busy_for=early=foreign=sent=reads=die_at=gone=zeros=shifting=0; fifo_error=0; in_count=in_next=plain=0;
    memset(line,0,sizeof line); memset(&text,0,sizeof text);
}

static int check_find(void)
{
    fresh(Uart);
    CHECK(ip_log_uart(0x3f8) && line_control==0x9b && scratch==0x3c && ier==5 && dll==12 && dlm==0x11 && !foreign);
    CHECK(!ip_log_open(&text,0x3f8,1,IpUartPorts) && text.base==0x3f8 && text.ports==8 && text.found==IpLogLegacy);
    CHECK(dll==1 && dlm==0 && line_control==3 && ier==0 && fcr==7 && mcr==3 && !sent && !foreign);
    /* Another divisor, both bytes of it, also at the set-up after a reset. */
    fresh(Uart);
    CHECK(!ip_log_open(&text,0x3f8,0x0102,4) && dll==2 && dlm==1 && text.ports==4 && !foreign);
    dll=0x77; dlm=0x66; line_control=0;
    ip_log_text(&text,"x");
    CHECK(dll==2 && dlm==1 && line_control==3 && !foreign);
    for (Kind k=Floating;k<=NoScratch;++k) {
        fresh(k);
        const char *stop=ip_log_open(&text,0x3f8,1,IpUartPorts);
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
    CHECK(!ip_log_open(&text,0x3f8,1,IpUartPorts));
    busy_for=3;
    ip_log_text(&text,"HV:A="); ip_log_hex(&text,UINT64_C(0x0123456789abcdef)); ip_log_text(&text,"\r\n");
    CHECK(!strcmp(line,"HV:A=0123456789ABCDEF\r\n") && !early && !text.lost && text.written==23);
    CHECK(busy); ip_log_drain(&text); CHECK(!busy);
    shifting=5; ip_log_drain(&text); CHECK(!shifting);   /* until the last character has left */
    fifo_error=0x80; ip_log_text(&text,"\n"); fifo_error=0;   /* every bit but FFh is a port */
    CHECK(!text.gone && !text.lost && line[sent-1]=='\n' && text.written==24);
    /* The ring keeps the last text and never writes behind its end. */
    for (unsigned i=text.written;i<IpLogRing+5;++i) ip_log_text(&text,"x");
    ip_log_text(&text,"END");
    CHECK(text.written==IpLogRing+8 && !memcmp(text.ring,"xxxxxEND",8) && text.ring[8]=='3' && text.ring[IpLogRing-1]=='x');
    return 0;
}

static int check_stuck(void)
{
    fresh(Uart);
    CHECK(!ip_log_open(&text,0x3f8,1,IpUartPorts));
    busy=0xffffffffu; reads=0;
    ip_log_text(&text,"abcd");
    CHECK(!sent && text.lost==4 && text.stuck && reads==IpLogPolls+4 && !memcmp(text.ring,"abcd",4));
    busy=0;                                                 /* it comes back */
    ip_log_text(&text,"ef");
    CHECK(sent==2 && !strcmp(line,"ef") && text.lost==4 && !text.stuck);
    return 0;
}

/* What a removed or switched-off device leaves of its registers is not known: set all. */
static void forget(void) { dll=0x77; dlm=0x66; ier=0x0f; line_control=0x80; mcr=0x10; fcr=0; busy=0; }
static int set_up(void) { return dll==1 && dlm==0 && line_control==3 && ier==0 && fcr==7 && mcr==3; }

#define BACK(n) "\r\nHV:IP:LOG:BACK:LOST=" n "\r\n"

static int check_gone(void)
{
    fresh(Uart);
    CHECK(!ip_log_open(&text,0x3f8,1,IpUartPorts));
    ip_log_text(&text,"one ");
    gone=1; reads=0;
    ip_log_text(&text,"two");
    CHECK(text.gone && text.lost==3 && reads==4 && sent==4 && text.written==7);   /* one per text, one per character */
    reads=0; ip_log_drain(&text); CHECK(!reads);
    ip_log_hex(&text,0); CHECK(text.lost==19 && reads==16);

    forget(); gone=0;
    ip_log_text(&text,"three");
    CHECK(set_up() && !text.gone && !early && text.lost==19);
    CHECK(!strcmp(line,"one " BACK("0000000000000013") "three"));
    CHECK(text.written==4+3+16+40+5 && !memcmp(text.ring,"one two0000000000000000" BACK("0000000000000013") "three",68));
    ip_log_text(&text,"!");                            /* said once */
    CHECK(sent==50 && line[sent-1]=='!');

    /* Gone while the transmitter is waited for, and at the end of a text. */
    gone=1; busy=0;
    ip_log_drain(&text);
    CHECK(text.gone && !text.stuck && text.lost==19);
    forget(); gone=0; sent=0; memset(line,0,sizeof line);
    ip_log_text(&text,"x");
    CHECK(!strcmp(line,BACK("0000000000000013") "x") && set_up());

    /* Gone again in the middle of the line: nothing loops, and the next time says all. */
    gone=1; ip_log_text(&text,"ab"); CHECK(text.lost==21);
    forget(); gone=0; sent=0; memset(line,0,sizeof line); die_at=5;
    ip_log_text(&text,"c");
    CHECK(text.gone && !strcmp(line,"\r\nHV:") && text.lost==21+35+1);
    forget(); gone=0; die_at=0; sent=0; memset(line,0,sizeof line);
    ip_log_text(&text,"d");
    CHECK(!strcmp(line,BACK("0000000000000039") "d") && text.lost==57 && set_up());

    /* A transmitter that was stuck before it went is waited for again after. */
    busy=0xffffffffu; ip_log_text(&text,"e"); CHECK(text.stuck && !text.gone && text.lost==58);
    gone=1; busy=0; ip_log_text(&text,"f"); CHECK(text.gone && text.lost==59);
    forget(); gone=0; busy=busy_for=3; sent=0; early=0; memset(line,0,sizeof line);
    ip_log_text(&text,"g");
    CHECK(!strcmp(line,BACK("000000000000003B") "g") && !text.stuck && text.lost==59 && !early && !foreign);
    return 0;
}

/* Switched off and on again between two texts: it answers, with the reset values of p. 19
 * and without its divisor. */
static int check_reset(void)
{
    fresh(Uart);
    CHECK(!ip_log_open(&text,0x3f8,1,IpUartPorts));
    ip_log_text(&text,"one ");
    reads=0; ip_log_text(&text,"ab"); CHECK(reads==3 && !text.gone);  /* one more read for a text */
    dll=dlm=0; ier=0; fcr=0; line_control=0; mcr=0; sent=0; memset(line,0,sizeof line);
    ip_log_text(&text,"two");
    CHECK(set_up() && !text.gone && !text.lost && !early && !foreign);
    CHECK(!strcmp(line,BACK("0000000000000000") "two"));
    line_control=0x1b; sent=0; memset(line,0,sizeof line);    /* any other value */
    ip_log_hex(&text,1);
    CHECK(set_up() && !strcmp(line,BACK("0000000000000000") "0000000000000001"));
    /* Zeros everywhere: set up and waited for once, then one question per character. */
    zeros=1; ip_log_text(&text,"ab"); CHECK(text.stuck && !text.gone && text.lost==40+2);
    reads=0; ip_log_text(&text,"cd"); CHECK(reads==2 && text.stuck && text.lost==44);
    /* It answers again, reset: the transmitter first, the set-up with the next text. */
    zeros=0; dll=dlm=0; line_control=0; sent=0; memset(line,0,sizeof line);
    ip_log_text(&text,"e"); CHECK(!text.stuck && sent==1);
    sent=0; memset(line,0,sizeof line);
    ip_log_text(&text,"f"); CHECK(set_up() && !strcmp(line,BACK("000000000000002C") "f"));
    return 0;
}

/* Bytes that are no text. No call of these waits: the reads are counted. */
static int check_bytes(void)
{
    uint8_t got[16];
    fresh(Uart);
    CHECK(!ip_log_in(&text,got,16) && !ip_log_room(&text) && !reads);                  /* no port */
    CHECK(!ip_log_open(&text,0x3f8,1,IpUartPorts));
    reads=0; CHECK(!ip_log_in(&text,got,16) && reads==2);                              /* nothing has come: LCR and LSR */
    for (unsigned i=0;i<20;++i) came[i]=(uint8_t)(0xc0+i);
    in_count=20;
    CHECK(ip_log_in(&text,got,16)==16 && got[0]==0xc0 && got[15]==0xcf && ip_log_in(&text,got,16)==4 && got[3]==0xd3);
    CHECK(!ip_log_in(&text,got,16) && !sent && !text.written);
    CHECK(ip_log_room(&text)==16); plain=1; CHECK(ip_log_room(&text)==1);
    busy=1; reads=0; CHECK(!ip_log_room(&text) && reads==1 && ip_log_room(&text)==1);  /* not empty yet */
    /* Bytes stay out of the ring, and the next text begins a line. */
    ip_log_put(&text,0xe5); ip_log_put(&text,0x80);
    CHECK(sent==2 && !text.written);
    ip_log_text(&text,"HV:"); ip_log_text(&text,"A\r\n");
    CHECK(!strcmp(line,"\xe5\x80\r\nHV:A\r\n") && !memcmp(text.ring,"\r\nHV:A\r\n",8) && text.written==8);
    /* Gone: no byte either way. Back again: set up first, and what it said before is not taken. */
    gone=1; reads=0;
    CHECK(!ip_log_in(&text,got,16) && text.gone && !ip_log_room(&text) && reads==2);
    forget(); gone=0; in_next=0; in_count=3; sent=0; memset(line,0,sizeof line);
    CHECK(!ip_log_in(&text,got,16) && set_up() && !strcmp(line,BACK("0000000000000000")) && ip_log_in(&text,got,16)==3);
    line_control=0;                                                                     /* reset in between */
    in_next=0;
    CHECK(!ip_log_in(&text,got,16) && set_up() && ip_log_in(&text,got,16)==3);
    gone=1; CHECK(!ip_log_room(&text) && text.gone);
    /* Who opens the way to a card sets it up, not this. */
    text.by_way=1; gone=0; reads=0; CHECK(!ip_log_in(&text,got,16) && !reads && text.gone);
    CHECK(!foreign);
    return 0;
}

int main(void)
{
    if (check_find() || check_text() || check_stuck() || check_gone() || check_reset() || check_bytes()) return 1;
    puts("ip_log: port found and refused, text, ring, a stuck transmitter, a port that goes and one that is reset passed");
    return 0;
}
