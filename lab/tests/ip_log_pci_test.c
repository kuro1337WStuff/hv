/* Host test of firmware/ip_log_pci.h: machines made here as lists of PCI functions. The
 * card's identity is written from the MCS9922 data sheet (ASIX, Rev. 2.00), pp. 19 and 27,
 * the bridge registers from SCPS212J (Texas Instruments), pp. 45, 50, 54-55 and 57.
 * Whether a bridge passes a port on is also asked of a model that decides port by port.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_log_pci_test.c */
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_log_pci.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#e); return 1; } } while (0)
#define AT(bus,device,function) ((uint32_t)(bus)<<16|(uint32_t)(device)<<11|(uint32_t)(function)<<8)
enum { Max=300 };
static struct { uint32_t at, word[16]; } machine[Max];
static unsigned functions, foreign;

static uint32_t read(void *ctx, uint32_t address)
{
    if (ctx!=machine || (address&3) || (address&0xff)>=0x40 || address>>24) { ++foreign; return 0; }
    for (unsigned i=0;i<functions;++i)
        if (machine[i].at==(address&~0xffu)) return machine[i].word[(address&0xff)/4];
    return 0xffffffff;
}
static uint32_t *add(uint32_t at, uint32_t id, uint32_t class_code)
{
    machine[functions].at=at;
    uint32_t *w=memset(machine[functions++].word,0,sizeof machine[0].word);
    w[0]=id; w[2]=class_code<<8;
    return w;
}
/* An I/O window as the registers hold it: `first` and `last` are 4 KiB steps. */
static void window(uint32_t *w, uint32_t first, uint32_t last, unsigned type)
{
    w[7]=(first>>8&0xf0)|type|((last>>8&0xf0)|type)<<8|0xabcd0000; /* above: secondary status */
    w[12]=first>>16|(last&0xffff0000);
}
/* A bridge that is on and passes E000h to EFFFh. */
static uint32_t *bridge(uint32_t at, unsigned below)
{
    uint32_t *w=add(at,0x14db1022,0x060400);
    w[1]=0x00100007; w[3]=0x00010000; w[6]=0x00ff0000|below<<8|(at>>16);
    window(w,0xe000,0xefff,1);
    return w;
}
/* One serial port of the card, as `lspci` shows it: I/O decode on, BAR0 8 ports. */
static uint32_t *port(uint32_t at, uint32_t base)
{
    uint32_t *w=add(at,0x99229710,0x070002);
    w[1]=0x00100003; w[3]=0x00800000; w[4]=base|1; w[5]=0xf7c03000; w[9]=0xf7c02000; w[11]=0x1000a000;
    return w;
}
/* A machine without a serial port: host bridge, a graphics card below a bridge, a modem,
 * a parallel port and a controller of subclass 80h. */
static void fresh(void)
{
    functions=foreign=0;
    add(AT(0,0,0),0x14d81022,0x060000);
    bridge(AT(0,1,1),1); add(AT(1,0,0),0x268410de,0x030000);
    machine[0].word[3]=0x00800000;                          /* several functions, 1 to 7 absent */
    add(AT(0,1,0),0x14da1022,0x060000)[3]=0x00800000;       /* the bridge is function 1 of this device */
    add(AT(0,20,0),0x00011234,0x070302); add(AT(0,20+1,0),0x00021234,0x070100);
    add(AT(0,22,0),0x99009710,0x078000);
}
static IpLogPci log_;
static const char *find(void) { memset(&log_,0xa5,sizeof log_); return ip_log_pci_find(read,machine,&log_); }
static int is(const char *got, const char *want) { return got && !strcmp(got,want) && !foreign; }
static int place(unsigned bus, unsigned device, unsigned function)
{
    return log_.bus==bus && log_.device==device && log_.function==function;
}
static int stops(const char *want) { return is(find(),want) && !log_.ports; }

static int check_card(void)
{
    static IpLogPci untouched;
    fresh();
    memset(&untouched,0xa5,sizeof untouched);
    CHECK(is(find(),"NO LOG CARD") && !memcmp(&log_,&untouched,sizeof log_));
    functions=0;                                            /* nothing answers at all */
    CHECK(is(find(),"NO LOG CARD"));

    /* The card in a slot below one bridge: two ports, port 1 is taken. */
    fresh();
    bridge(AT(0,2,1),2); add(AT(0,2,0),0x14da1022,0x060000)[3]=0x00800000;
    port(AT(2,0,1),0xe000); port(AT(2,0,0),0xe010);
    CHECK(!find() && !foreign && place(2,0,0) && log_.id==0x99229710 && log_.class_code==0x070002);
    CHECK(log_.bar==0 && log_.base==0xe010 && log_.ports==8 && log_.divisor==1);
    CHECK(log_.decode==1 && log_.window==1 && log_.functions==3 && log_.choices==2);
    CHECK(log_.bridges==1 && log_.path[0]==(0<<8|2<<3|1));

    /* I/O decode off is said, not refused, and other bits of the register do not count. */
    fresh(); port(AT(0,3,0),0xe010)[1]=0x00100006;
    CHECK(!find() && !log_.decode && log_.window==1 && !log_.bridges && log_.functions==1 && log_.choices==1);
    /* Function 1 alone usable; a third function of the device is counted, not taken. */
    fresh(); port(AT(0,3,0),0); port(AT(0,3,1),0xe000); add(AT(0,3,5),0x99229710,0x118000);
    CHECK(!find() && place(0,3,1) && log_.base==0xe000 && log_.functions==0x23 && log_.choices==1);
    /* Highest place there is. */
    fresh(); add(AT(255,31,0),0x00011234,0x020000)[3]=0x00800000; port(AT(255,31,1),0xfff8);
    CHECK(!find() && place(255,31,1) && log_.base==0xfff8 && log_.functions==3);
    return 0;
}

static int check_order(void)
{
    /* Bus before device before function, whatever order the machine lists them in. */
    static const uint32_t places[]={AT(0,30,0),AT(3,1,0),AT(3,1,1),AT(3,2,0),AT(4,0,0),AT(200,0,0)};
    enum { Places=sizeof places/sizeof places[0] };
    for (unsigned first=0;first<Places;++first) for (unsigned turn=0;turn<2;++turn) {
        fresh();
        for (unsigned i=0;i<Places-first;++i) {
            const unsigned n=turn?Places-1-i:first+i;
            port(places[n],0xe000+8*n);
        }
        if (places[first]==AT(3,1,1)) add(AT(3,1,0),0x00011234,0x020000)[3]=0x00800000;
        CHECK(!find() && log_.base==0xe000+8*first && log_.choices==Places-first);
    }
    /* More ports than the counter holds. */
    fresh();
    for (unsigned i=0;i<258;++i) port(AT(i/32+1,i%32,0),0xe000);
    CHECK(!find() && log_.choices==255);
    /* A function behind a function 0 that is alone does not exist: it is an echo. */
    fresh(); add(AT(0,3,0),0x00011234,0x020000); port(AT(0,3,1),0xe000);
    CHECK(is(find(),"NO LOG CARD"));
    return 0;
}

static int check_refusals(void)
{
    static const struct { unsigned word; uint32_t value; const char *stop; } bad[]={
        {0,0x99009710,"LOG CARD LAYOUT"}, {0,0x99229711,"LOG CARD LAYOUT"},
        {2,0x07000000,"LOG CARD LAYOUT"}, {2,0x07000500,"LOG CARD LAYOUT"},
        {11,0x3002a000,"LOG CARD LAYOUT"}, {11,0x1000a001,"LOG CARD LAYOUT"},
        {4,0xf7c03000,"LOG CARD BAR"}, {4,0,"LOG CARD BAR"}, {4,0xe015,"LOG CARD BAR"}, {4,0x1e011,"LOG CARD BAR"},
        {4,1,"LOG CARD NO ADDRESS"},
    };
    for (unsigned i=0;i<sizeof bad/sizeof bad[0];++i) {
        fresh();
        uint32_t *w=port(AT(5,4,0),0xe010);
        w[bad[i].word]=bad[i].value;
        CHECK(stops(bad[i].stop) && place(5,4,0) && log_.id==w[0] && log_.class_code==w[2]>>8 && log_.functions==1);
        /* Neither of two refused ones hides the lower; a usable one wins from both sides. */
        port(AT(6,0,0),0xe020)[11]=0;
        CHECK(stops(bad[i].stop) && place(5,4,0));
        port(AT(7,0,0),0xe030);
        CHECK(!find() && place(7,0,0) && log_.base==0xe030 && log_.choices==1);
        port(AT(4,0,0),0xe040);
        CHECK(!find() && place(4,0,0) && log_.base==0xe040 && log_.choices==2);
    }
    /* The data sheet has serial ports on functions 0 and 1 only. */
    fresh(); add(AT(5,4,0),0x00011234,0x020000)[3]=0x00800000; port(AT(5,4,2),0xe010);
    CHECK(stops("LOG CARD LAYOUT") && place(5,4,2) && log_.functions==5);
    return 0;
}

/* Would this bridge pass one port on? SCPS212J, read again and written for one port. */
static int model(const uint32_t *w, uint32_t p)
{
    const unsigned low=w[7]&0xff, high=w[7]>>8&0xff;
    uint32_t first=(uint32_t)(low>>4)<<12, last=((uint32_t)(high>>4)<<12)+4095;
    if ((low&15)==1) { first+=(w[12]&0xffff)*65536u; last+=(w[12]>>16)*65536u; }
    if (!(w[1]&1) || p<first || p>last) return 0;
    return !(w[15]&0x40000) || p%1024<256;
}
static int check_bridges(void)
{
    static const uint16_t bases[]={0x0008,0x0100,0xd000,0xdff8,0xe000,0xe010,0xe0f8,0xe100,0xe200,0xe300,0xe3f8,0xe400,0xeff8,0xf000,0xfff8};
    static const uint32_t edges[][2]={{0xe000,0xefff},{0xd000,0xdfff},{0xf000,0xffff},{0xd000,0xffff},{0xf000,0xefff},
        {0,0xfff},{0,0xffff},{0x1e000,0x1efff},{0xe000,0x10fff},{0x1d000,0xffff}};
    unsigned passed=0, held=0;
    for (unsigned b=0;b<sizeof bases/sizeof bases[0];++b) for (unsigned e=0;e<sizeof edges/sizeof edges[0];++e)
        for (unsigned type=0;type<2;++type) for (unsigned isa=0;isa<2;++isa) for (unsigned on=0;on<2;++on) {
            fresh();
            uint32_t *w=bridge(AT(0,2,0),2);
            window(w,edges[e][0],edges[e][1],type);
            w[1]=on?0x00100001:0x00100006;
            w[15]=isa?0x000401ff:0x00fb01ff;                /* every other bit the other way round */
            port(AT(2,0,0),bases[b]);
            CHECK(!find() && !foreign && log_.bridges==1);
            unsigned all=1;
            for (unsigned p=0;p<8;++p) all&=(unsigned)model(w,bases[b]+p);
            CHECK(log_.window==all);
            if (all) ++passed; else ++held;
        }
    CHECK(passed>50 && held>50);

    /* Three bridges in a row: each is named, the card's own first, and each can cut it off. */
    for (unsigned closed=0;closed<4;++closed) {
        fresh();
        uint32_t *w[3]={bridge(AT(0,2,1),2),bridge(AT(2,0,0),3),bridge(AT(3,8,0),6)};
        add(AT(0,2,0),0x14da1022,0x060000)[3]=0x00800000;
        w[1][3]=0x00810000;                                 /* itself one of several functions */
        port(AT(6,0,0),0xe010);
        if (closed<3) window(w[closed],0xd000,0xdfff,1);
        CHECK(!find() && log_.bridges==3 && log_.window==(closed==3));
        CHECK(log_.path[0]==(3<<8|8<<3) && log_.path[1]==2<<8 && log_.path[2]==(2<<3|1));
    }
    /* As many as the record holds, and one more. */
    for (unsigned deep=IpLogPciPath;deep<IpLogPciPath+2;++deep) {
        fresh();
        for (unsigned i=0;i<deep;++i) bridge(AT(i?i+9:0,9,0),i+10);
        port(AT(deep+9,0,0),0xe010);
        if (deep==IpLogPciPath) CHECK(!find() && log_.bridges==deep && log_.window==1 && log_.path[deep-1]==9<<3);
        else CHECK(stops("LOG CARD BRIDGES") && place(deep+9,0,0));
    }
    /* Bus numbers that lead back or nowhere are not followed; the first bridge to a bus counts. */
    fresh(); bridge(AT(5,0,0),5); bridge(AT(5,1,0),4); bridge(AT(5,2,0),0); port(AT(5,3,0),0xe010);
    CHECK(!find() && !log_.bridges && log_.window==1);
    fresh(); bridge(AT(0,2,0),7); window(bridge(AT(0,3,0),7),0xd000,0xdfff,1); port(AT(7,0,0),0xe010);
    CHECK(!find() && log_.bridges==1 && log_.path[0]==2<<3 && log_.window==1);
    return 0;
}

int main(void)
{
    if (check_card() || check_order() || check_refusals() || check_bridges()) return 1;
    puts("ip_log_pci: card, order, refusals and bridges passed");
    return 0;
}
