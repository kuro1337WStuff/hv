/* Host test of firmware/ip_pci_way.h: a machine with a root port, the card's bridge and the card,
 * whose I/O ports answer only while every register on the way lets them through. The guest closes
 * the way in each manner that is named, and the text has to come out again, or the reason stays
 * in the ring and not one register is written. Behind the other root port is a device that can
 * get the card's ports: nothing may be written to it.
 * Registers from the XIO2001 data sheet SCPS212J, pp. 45, 49, 50, 54-57, 61 and 69.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_pci_way_test.c */
#define HV_NPT_HOST_TYPES /* ip_msr.h's chain uses the firmware's integer names */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

static uint8_t in8(uint16_t port);
static void out8(uint16_t port, uint8_t value);
static uint32_t way_read(uint64_t at);
static void way_write(uint64_t at, unsigned bytes, uint32_t value);
#define IP_LOG_IN(port) in8(port)
#define IP_LOG_OUT(port, value) out8(port, value)
#define IP_WAY_READ(at) way_read(at)
#define IP_WAY_WRITE(at, bytes, value) way_write(at, bytes, value)
#define IP_MSR_READ(msr, value) (abort(), (void)(msr), (void)(value), 1) /* nothing here uses an MSR */
#define IP_MSR_WRITE(msr, value) (abort(), (void)(msr), (void)(value), 1)
#include "../../firmware/ip_pci_way.h"
#include "../../firmware/ip_shut_line.h"

static int line_;
#define CHECK(e) do { if (!(e)) { printf("line %d: failed: %s (case of line %d)\n",__LINE__,#e,line_); exit(1); } } while (0)
#define PLACE(bus,device,function) ((uint32_t)(bus)<<8|(uint32_t)(device)<<3|(uint32_t)(function))
#define BASE UINT64_C(0xe0000000)
enum { Max=70, Port=0xe010 };
static struct { uint32_t at, word[64]; } machine[Max];
static unsigned functions, writes, away; /* away: this many functions from `Root` down do not answer */
static uint32_t *Root, *Bridge, *Card, *Other;

static uint32_t *find(uint32_t at)
{
    for (unsigned i=0;i<functions;++i) if (machine[i].at==at) return machine[i].word;
    return 0;
}
/* A function behind a bridge answers only through its bus numbers, with a link, out of reset. */
static int through(const uint32_t *b, uint32_t bus)
{
    return (b[6]>>8&0xff)<=bus && (b[6]>>16&0xff)>=bus && !(b[15]>>16&0x40) && !(b[19]&3) && (b[32]>>29&1);
}
static int visible(uint32_t at)
{
    const uint32_t bus=at>>8;
    if (!bus) return 1;
    if (away || !through(Root,bus)) return 0;
    if (bus==1) return 1;
    return (Bridge[6]>>8&0xff)==bus;
}
static uint32_t config(void *ctx, uint32_t address)
{
    const uint32_t *w=find(address>>8);
    (void)ctx;
    CHECK(!(address&3));
    return w && visible(address>>8) ? w[(address&0xff)/4] : 0xffffffff;
}
static uint32_t way_read(uint64_t at)
{
    CHECK(at>=BASE && at<BASE+0x10000000 && !(at&3) && !(at&0xf00));
    return config(0,(uint32_t)(((at-BASE)>>12)<<8|(at&0xff)));
}
static void way_write(uint64_t at, unsigned bytes, uint32_t value)
{
    const uint32_t place=(uint32_t)((at-BASE)>>12), offset=at&0xfff;
    uint32_t *w=find(place);
    ++writes;
    CHECK(w && offset<0x100 && !(offset&(bytes-1)));
    if (visible(place)) memcpy((uint8_t *)w+offset,&value,bytes);
    /* A port of the board that begins to pass I/O has its window by then. */
    if (w==Root && offset==4 && (w[1]&1)) CHECK((w[7]&0xf0)<=0xe0 && (w[7]&0xf000)>=0xe000 && ((w[7]&0xf)!=1 || !w[12]));
}

/* ---- the UART behind it ---- */
static uint8_t lcr;
static char out[60000];
static unsigned sent, setups, busy;
/* The device behind the other root port, and what it has seen. */
static struct { uint8_t on, lsr, lcr; } device;
static unsigned device_reads, device_writes, cut; /* cut: at this read the ports change hands, and it gives FFh */
static void take(void) { Other[7]=0xe1e1; Root[7]=0xf1f1; }
static void give(void) { Other[7]=0xf1f1; Root[7]=0xabcde1e1; }
static int open_to(const uint32_t *b)
{
    const uint32_t upper=(b[7]&0xf)==1?b[12]:0;             /* no upper halves with 16-bit windows */
    const uint32_t first=(b[7]&0xf0)<<8|upper<<16, last=(b[7]&0xf000)|0xfff|(upper&0xffff0000);
    return (b[1]&1) && Port>=first && Port<=last && !((b[15]>>16&4) && (Port&0x300));
}
static int answers(void)
{
    return visible(PLACE(2,0,0)) && open_to(Root) && open_to(Bridge) && (Card[1]&1) && Card[4]==(Port|1);
}
static uint8_t in8(uint16_t port)
{
    CHECK(port>=Port && port<Port+8);
    if (cut && !--cut) { take(); return 0xff; }
    if (!answers()) {
        if (!device.on || !open_to(Other)) return 0xff;
        ++device_reads;
        return port==Port+3?device.lcr:port==Port+5?device.lsr:0;
    }
    return port==Port+3?lcr:port==Port+5?busy?0:0x60:0;
}
static void out8(uint16_t port, uint8_t value)
{
    CHECK(port>=Port && port<Port+8);
    if (!answers()) { device_writes+=device.on && open_to(Other); return; }
    if (port==Port+2) ++setups;                             /* FCR: once in each ip_log_setup() */
    if (port==Port+3) lcr=value;
    if (port==Port && !(lcr&0x80)) { out[sent++]=(char)value; out[sent]=0; }
}

/* ---- the machine ---- */
static uint32_t *add(uint32_t at, uint32_t id, unsigned header)
{
    machine[functions].at=at;
    uint32_t *w=memset(machine[functions++].word,0,sizeof machine[0].word);
    w[0]=id; w[3]=header<<16;
    return w;
}
static uint32_t *bridge(uint32_t at, uint32_t id, unsigned below, unsigned last, unsigned type)
{
    uint32_t *w=add(at,id,1);
    w[1]=0x00100407; w[6]=0x20000000|last<<16|below<<8|at>>8; w[7]=0xabcde1e1;
    w[13]=0x48; w[18]=0x00037001; w[28]=0x00020010|type<<20;
    w[31]=1u<<20; w[32]=1u<<29;                             /* link reports itself, and is up */
    return w;
}
static IpPciHide h;
static IpPciWay w_;
static IpLog text;
static void start(void)
{
    IpLogPci card;
    functions=writes=away=sent=setups=busy=device_reads=device_writes=cut=0; out[0]=0; lcr=3;
    memset(&device,0,sizeof device);
    memset(&card,0,sizeof card); memset(&h,0,sizeof h); memset(&w_,0,sizeof w_); memset(&text,0,sizeof text);
    memset(machine,0,sizeof machine);
    add(PLACE(0,0,0),0x14d81022,0);
    add(PLACE(0,1,0),0x14da1022,0x80);
    Root=bridge(PLACE(0,1,1),0x14db1022,1,2,4);
    Other=bridge(PLACE(0,2,0),0x14db1022,5,6,4); Other[7]=0xf1f1; /* it has F000h to FFFFh */
    Bridge=bridge(PLACE(1,0,0),0x8240104c,2,2,7);
    Card=add(PLACE(2,0,0),0x99229710,0); Card[1]=0x00100003; Card[4]=Port|1; Card[2]=0x07000200; Card[11]=0x1000a000;
    CHECK(!ip_log_pci_find(config,0,&card) && card.window && card.decode && card.bridges==2);
    ip_pci_hide_card(config,0,&card,&h);
    h.memory=BASE;
    CHECK(h.devices==2 && !ip_way_record(config,0,&card,&h,&w_) && w_.on && !writes);
    text.base=Port; text.ports=8; text.divisor=1;
}
static void say(const char *s) { ip_pci_log_way(&w_,&text); ip_log_text(&text,s); }
/* The text of the ring, which has not wrapped. */
static int held(const char *s) { CHECK(text.written<IpLogRing); text.ring[text.written]=0; return strstr(text.ring,s)!=0; }
static uint32_t before[Max][64];
static void keep(void) { for (unsigned i=0;i<functions;++i) memcpy(before[i],machine[i].word,sizeof before[0]); }
static int same(void)
{
    for (unsigned i=0;i<functions;++i) if (memcmp(before[i],machine[i].word,sizeof before[0])) return 0;
    return 1;
}
/* After this the machine is as at the start, the line names the place, and the text is out. */
static void opened(const char *place, unsigned count)
{
    char want[120];
    say("AFTER\r\n");
    snprintf(want,sizeof want,"HV:IP:LOG:WAY=OPEN:AT=%s:WRITES=%016X:TRIES=0000000000000001\r\n",place,count);
    CHECK(answers() && strstr(out,want) && strstr(out,"AFTER\r\n") && writes==count && same());
    say("MORE\r\n"); CHECK(writes==count && strstr(out,"MORE") && w_.lines==1);
}
/* Nothing is written, the reason is in the ring once, and the text with it. */
static void refused(const char *name)
{
    char want[80];
    keep(); sent=0; out[0]=0;
    say("ONE\r\n"); say("TWO\r\n");
    snprintf(want,sizeof want,"HV:IP:LOG:WAY=%s:AT=",name);
    CHECK(!writes && same() && !sent && held(want) && held("ONE\r\nTWO\r\n") && w_.lines==1 && !w_.tries);
    CHECK(!device_writes);
}
#define ROOT "0000000000000009"
#define BRIDGE "0000000000000100"
#define CARD "0000000000000200"

int main(void)
{
    line_=__LINE__; start();                                /* the record */
    CHECK(w_.bridges==2 && w_.others==1 && w_.other[0]==PLACE(0,2,0) && w_.bridge[0].own && !w_.bridge[1].own);
    CHECK(w_.bridge[1].power==0x48 && w_.bridge[1].express==0x70 && w_.at==PLACE(2,0,0) && w_.bar==(Port|1));
    CHECK(ip_way_place(&w_,0)==PLACE(1,0,0) && ip_way_place(&w_,1)==PLACE(0,1,1) && ip_way_place(&w_,2)==PLACE(0,2,0));
    CHECK(ip_way_place(&w_,3)==PLACE(2,0,0) && ip_way_place(&w_,4)==~0u);
    say("HELLO\r\n"); CHECK(!strcmp(out,"HELLO\r\n") && !writes && !w_.lines);
    w_.on=0; Root[1]&=~1u; CHECK(ip_way_place(&w_,0)==~0u); /* no card: nothing is looked at */
    ip_pci_log_way(&w_,&text); CHECK(!writes && !w_.lines && !text.gone);

    /* The guest changes the root port. */
    line_=__LINE__; start(); keep(); Root[1]&=~1u; opened(ROOT,1);
    line_=__LINE__; start(); keep(); Root[7]=Root[7]&0xffff0000|0x01f1; opened(ROOT,1);
    line_=__LINE__; start(); keep(); Root[12]=0x00000001; opened(ROOT,1); /* closed by the upper halves alone */
    line_=__LINE__; start(); keep(); Root[7]=Root[7]&0xffff0000|0x01f1; Root[12]=0x00010001; Root[1]&=~1u; opened(ROOT,3);
    /* A window that is open somewhere else serves another device, also while I/O decode is off. */
    line_=__LINE__; start(); Root[7]=Root[7]&0xffff0000|0xd1d1; refused("WINDOW MOVED"); CHECK(held(":AT=" ROOT));
    line_=__LINE__; start(); Root[12]=0x00010001; refused("WINDOW MOVED");
    line_=__LINE__; start(); Root[7]=Root[7]&0xffff0000|0xd1d1; Root[1]&=~1u; refused("WINDOW MOVED");
    /* One that is wider than at the start stays. One that was wider gets the card's 4 KiB. */
    line_=__LINE__; start(); Root[7]=Root[7]&0xffff0000|0xe1d1; keep(); Root[1]&=~1u; opened(ROOT,1);
    line_=__LINE__; start(); w_.bridge[1].window=0xf1e1; w_.bridge[1].upper=0x00010000; keep();
    Root[7]=Root[7]&0xffff0000|0x01f1; opened(ROOT,1);
    /* A bridge with 16-bit windows: what stands at the upper halves is not a part of them. */
    line_=__LINE__; start(); w_.bridge[1].window=0xe0e0; Root[7]=0xe0e0; Root[12]=0x00070007; keep();
    Root[7]=0x00f0; opened(ROOT,1);
    /* Its other bits stay as the guest has them now. */
    line_=__LINE__; start(); Root[1]=0x00100000; Root[7]&=0x0000ffff; Root[15]=0x00030000; keep(); before[2][1]|=1; opened(ROOT,1);
    /* A card with ports that ISA enable would hold back. */
    line_=__LINE__; start(); keep(); Root[15]=4u<<16; Root[1]&=~1u; opened(ROOT,2);

    /* A reset behind the port: the bridge and the card have lost what they had. */
    line_=__LINE__; start(); keep();
    Bridge[1]=0x00100000; Bridge[6]=0; Bridge[7]=0x0101; Card[1]=0x00100000; Card[4]=1; lcr=0;
    before[4][7]=0xe1e1;                                    /* secondary status is not put back, */
    before[4][1]=before[5][1]=0x00100001;                   /* nor memory decode: the memory BARs are lost */
    opened(CARD,5); CHECK(lcr==3 && strstr(out,"HV:IP:LOG:BACK:LOST=") && !strstr(out,"SILENT"));
    line_=__LINE__; start(); Card[1]&=~2u; keep(); Card[4]=1; Card[1]&=~1u; opened(CARD,2);
    line_=__LINE__; start(); keep(); Bridge[6]=0x20000000; opened(BRIDGE,1);

    /* The way closes and opens between two pieces of one line: its own line starts at the start of
     * a line, and there is no empty one before it when the last one had its end. */
    line_=__LINE__; start(); say("ONE:"); Root[1]&=~1u; say("TWO\r\n");
    CHECK(strstr(out,"ONE:\r\nHV:IP:LOG:WAY=OPEN:AT=" ROOT) && strstr(out,":TRIES=0000000000000001\r\nTWO\r\n"));
    line_=__LINE__; start(); say("ONE\r\n"); Root[1]&=~1u; say("TWO\r\n");
    CHECK(strstr(out,"ONE\r\nHV:IP:LOG:WAY=OPEN:AT=" ROOT) && strstr(out,"\r\nTWO\r\n"));

    /* What is the guest's own business. */
    line_=__LINE__; start(); Root[19]=3; Root[1]&=~1u; refused("PORT NOT IN D0");
    line_=__LINE__; start(); Root[19]=1; Root[1]&=~1u; refused("PORT NOT IN D0");
    line_=__LINE__; start(); Root[32]=0; Root[1]&=~1u; refused("LINK DOWN");
    line_=__LINE__; start(); Root[15]=0x40u<<16; Root[1]&=~1u; refused("PORT IN RESET");
    line_=__LINE__; start(); Root[6]=0x20070600; Root[1]&=~1u; refused("BUSES MOVED");
    line_=__LINE__; start(); Root[0]=0xffffffff; Root[1]&=~1u; refused("BRIDGE NO ANSWER");
    line_=__LINE__; start(); Other[7]=0xe1e1; Root[7]=0xf1f1; refused("PORTS TAKEN");
    CHECK(held(":AT=0000000000000010"));
    line_=__LINE__; start();                                /* the last one of several bridges has them */
    bridge(PLACE(0,3,0),0x14db1022,7,7,4)[7]=0x01f1;
    uint32_t *last=bridge(PLACE(0,4,0),0x14db1022,8,8,4); last[7]=0x01f1;
    bridge(PLACE(0,2,3),0x14db1022,9,9,4);                  /* an echo: 0:2.0 says it is alone */
    IpLogPci found; memset(&found,0,sizeof found); memset(&w_,0,sizeof w_);
    CHECK(!ip_log_pci_find(config,0,&found) && !ip_way_record(config,0,&found,&h,&w_));
    CHECK(w_.others==3 && w_.other[0]==PLACE(0,2,0) && w_.other[1]==PLACE(0,3,0) && w_.other[2]==PLACE(0,4,0));
    last[7]=0xe1e1; Root[7]=0xf1f1; refused("PORTS TAKEN"); CHECK(held(":AT=0000000000000020"));
    line_=__LINE__; start(); keep(); Other[7]=0xe1e1; before[3][7]=0xe1e1; Other[1]&=~1u; before[3][1]&=~1u; /* closed: not taken */
    Root[1]&=~1u; opened(ROOT,1);
    /* A link that does not report itself is no reason. */
    line_=__LINE__; start(); Root[31]=0; keep(); Root[1]&=~1u; opened(ROOT,1);
    /* Another card in the slot, or none: the hidden functions are left alone. */
    line_=__LINE__; start(); Bridge[0]=0x12345678; Bridge[1]=0; refused("CARD NO ANSWER");
    line_=__LINE__; start(); Card[0]=0x12345678; Card[1]=0; refused("CARD NO ANSWER");
    line_=__LINE__; start(); away=1; refused("CARD NO ANSWER");
    /* The way is open and the port reads ones all the same: said, not written. */
    line_=__LINE__; start(); Card[4]=Port|1; w_.bar=0x9991; Card[4]=0x9991; refused("NOTHING CLOSED");

    /* Silent until the guest opens the way: the first reason is the first line then, once. */
    line_=__LINE__; start(); Root[19]=3; Root[1]&=~1u; refused("PORT NOT IN D0");
    Root[19]=0; Root[32]=0; say("THREE\r\n"); CHECK(!sent && held("HV:IP:LOG:WAY=LINK DOWN:"));
    Root[32]=1u<<29; say("FOUR\r\n");
    static const char first[]="\r\nHV:IP:LOG:SILENT=PORT NOT IN D0:AT=" ROOT "\r\nHV:IP:LOG:BACK:LOST=";
    CHECK(!strncmp(out,first,sizeof first-1) && !strstr(out+sizeof first,"SILENT") && strstr(out,"FOUR\r\n"));
    sent=0; out[0]=0; Other[7]=0xe1e1; Root[7]=0xf1f1; say("FIVE\r\n"); CHECK(!sent); /* the next silence has its own */
    give(); say("SIX\r\n"); CHECK(!strncmp(out,"\r\nHV:IP:LOG:SILENT=PORTS TAKEN:AT=0000000000000010\r\n",52));
    sent=0; out[0]=0; lcr=0; say("SEVEN\r\n"); CHECK(strstr(out,"HV:IP:LOG:BACK:LOST=") && !strstr(out,"SILENT"));

    /* The ports are another device's, and it does not read FFh. */
    static const uint8_t reads[][2]={{0,0},{0x20,0},{0x60,0x03},{0x01,0x03}};
    for (unsigned i=0;i<4;++i) {
        line_=__LINE__; start(); device.on=1; device.lsr=reads[i][0]; device.lcr=reads[i][1]; take();
        text.stuck=device.lcr==3;                           /* else it reads like the log's own port */
        refused("PORTS TAKEN"); CHECK(device_reads<=2);
        line_=__LINE__; start(); take(); refused("PORTS TAKEN"); /* it is switched on only now */
        device.on=1; device.lsr=reads[i][0]; device.lcr=reads[i][1];
        say("THREE\r\n"); ip_log_drain(&text);
        CHECK(!device_reads && !device_writes && !sent && held("THREE\r\n") && text.lost==text.written);
        give(); say("FOUR\r\n");                            /* and the guest gives them back */
        CHECK(!device_writes && !writes && setups==1 && strstr(out,"HV:IP:LOG:BACK:LOST=") &&
              strstr(out,"HV:IP:LOG:WAY=NOTHING CLOSED:") && strstr(out,"FOUR\r\n") && !text.gone);
    }
    /* They change hands at any read of a line: at most the character of that moment is on its way. */
    for (unsigned i=1;i<12;++i) {
        line_=__LINE__; start(); device.on=1; device.lsr=0x60; device.lcr=0x03; cut=i;
        say("0123456789\r\n"); say("NEXT\r\n");
        CHECK(!cut && !device_writes && text.gone && held("HV:IP:LOG:WAY=PORTS TAKEN:") && held("NEXT\r\n"));
    }
    /* The way is open: a port that was reset is set up once, one that is stuck not at all. */
    line_=__LINE__; start(); lcr=0; say("ONE\r\n"); say("TWO\r\n");
    CHECK(setups==1 && !writes && lcr==3 && strstr(out,"HV:IP:LOG:BACK:LOST=0000000000000000\r\n") && strstr(out,"ONE\r\nTWO\r\n"));
    line_=__LINE__; start(); busy=1; say("ONE\r\n"); say("TWO\r\n"); CHECK(text.stuck && !text.gone && !sent);
    busy=0; say("THREE\r\n"); say("FOUR\r\n");
    CHECK(!setups && !writes && !text.stuck && strstr(out,"THREE\r\nFOUR\r\n"));
    line_=__LINE__; start(); busy=1; say("ONE\r\n"); lcr=0; say("TWO\r\n"); say("THREE\r\n"); /* reads 00h everywhere */
    CHECK(text.stuck && !text.gone && !setups && !writes && !sent);
    busy=0; say("FOUR\r\n"); say("FIVE\r\n"); CHECK(setups==1 && lcr==3 && !text.stuck && strstr(out,"FIVE\r\n"));

    /* The guest closes it again and again: 16 times, then the log stays in the ring. */
    line_=__LINE__; start();
    for (unsigned i=0;i<IpWayTries;++i) {
        Root[1]&=~1u; writes=0; say("x\r\n");
        CHECK(writes==1 && answers() && w_.tries==i+1);
    }
    Root[1]&=~1u; writes=0; sent=0;
    for (unsigned i=0;i<100;++i) say("y\r\n");
    CHECK(!writes && !sent && held("HV:IP:LOG:WAY=LIMIT:") && w_.lines==IpWayTries+1);
    Root[1]|=1; say("z\r\n"); CHECK(!writes && strstr(out,"HV:IP:LOG:BACK:LOST=") && strstr(out,"z\r\n"));
    /* Reasons that take turns end as well. */
    line_=__LINE__; start(); Root[1]&=~1u;
    for (unsigned i=0;i<200;++i) { Root[19]=i&1?3:0; Root[32]=i&1?1u<<29:0; ip_pci_log_way(&w_,&text); }
    CHECK(!writes && w_.lines==IpWayLines);

    /* A guest that switches decode off, sizes the windows and switches it on again, with a line about each
     * write where ip_way_shut() allows one: nothing is written for the log in between. */
    line_=__LINE__; start(); CHECK(!ip_way_shut(&w_,&text)); say("ONE\r\n");
    Root[1]&=~1u; Root[7]=0xffff;
    for (unsigned i=0;i<4;++i) CHECK(ip_way_shut(&w_,&text));
    CHECK(!writes && !(Root[1]&1) && !text.gone);
    Root[7]=0xabcde1e1; Root[1]|=1;
    CHECK(!ip_way_shut(&w_,&text)); say("TWO\r\n"); CHECK(!writes && !w_.tries && strstr(out,"ONE\r\nTWO\r\n"));
    text.gone=1; CHECK(ip_way_shut(&w_,&text));             /* and a port that is gone is not read */
    w_.on=0; CHECK(!ip_way_shut(&w_,&text));                /* no card, no way */

    /* More bridges beside the way than the record holds. */
    line_=__LINE__; start();
    for (unsigned i=0;i<IpWayOthers;++i) bridge(PLACE(0,8+i/8,i%8),0x14db1022,0x40,0x40,4)[3]=0x00810000;
    IpLogPci card; memset(&card,0,sizeof card); memset(&w_,0,sizeof w_);
    CHECK(!ip_log_pci_find(config,0,&card));
    const char *why=ip_way_record(config,0,&card,&h,&w_);
    CHECK(why && !strcmp(why,"LOG WAY BRIDGES") && !w_.on);
    puts("ip_pci_way: passed");
    return 0;
}
