/* Host test of firmware/ip_pci_hide.h: what is hidden on machines made here as lists of PCI
 * functions, and a guest's accesses by both ways against a machine that decides port by port.
 *
 * Sources: CF8h and CFCh PPR 57896 Rev. 3.00 (Family 1Ah Model 44h) pp. 42-43, the memory way
 * pp. 40-41, IoCfgGpFault p. 203; the permission map and EXITINFO1 APM pp. 1000-1001, the
 * nested page fault p. 1038; the bridge XIO2001 data sheet SCPS212J pp. 46, 55 and 65; the SMI
 * for an I/O access PPR p. 208.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_pci_hide_test.c, and with /DHV_INPLACE=1 /DHV_IP_IOMMU=1 the function
 * of the hypervisor's own IOMMU too. */
#define HV_NPT_HOST_TYPES /* ip_msr.h's chain uses the firmware's integer names */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

static uint32_t port_in(uint16_t port, unsigned bytes);
static void port_out(uint16_t port, unsigned bytes, uint32_t value);
static int msr_in(uint32_t msr, uint64_t *value);
#define IP_PCI_IN(port, bytes) port_in(port, bytes)
#define IP_PCI_OUT(port, bytes, value) port_out(port, bytes, value)
#define IP_MSR_READ(msr, value) msr_in(msr, value)
#define IP_MSR_WRITE(msr, value) (abort(), (void)(msr), (void)(value), 1) /* nothing here writes one */
#include "../../firmware/ip_port.h"
#include "../../firmware/ip_pci_hide.h"

static int line_;
#define CHECK(e) do { if (!(e)) { printf("line %d: failed: %s (case of line %d)\n",__LINE__,#e,line_); exit(1); } } while (0)
#define PLACE(bus,device,function) ((uint32_t)(bus)<<8|(uint32_t)(device)<<3|(uint32_t)(function))
static int is(const char *got, const char *want) { return got && !strcmp(got,want); }

/* ---- machines ---- */
enum { Max=64 };
static struct { uint32_t at, word[64]; } machine[Max];
static unsigned functions;
static uint32_t read(void *ctx, uint32_t address)
{
    CHECK(ctx==machine && !(address&3) && !(address>>24));
    for (unsigned i=0;i<functions;++i)
        if (machine[i].at==address>>8) return machine[i].word[(address&0xff)/4];
    return 0xffffffff;
}
static uint32_t *add(uint32_t at, uint32_t id, uint32_t class_code, unsigned header)
{
    machine[functions].at=at;
    uint32_t *w=memset(machine[functions++].word,0,sizeof machine[0].word);
    w[0]=id; w[2]=class_code<<8; w[3]=header<<16;
    return w;
}
/* A bridge with a list of capabilities: power management at 48h, then PCI Express at 70h with
 * this port type. The window passes E000h to EFFFh. */
static uint32_t *bridge(uint32_t at, unsigned below, unsigned type)
{
    uint32_t *w=add(at,0x8240104c,0x060400,0x01);
    w[1]=0x00100007; w[6]=0x00000000|below<<16|below<<8|at>>8; w[7]=0xe1e1;
    w[13]=0x40; w[16]=0x0000480d; w[18]=0x00037001; w[28]=0x00020010|type<<20;
    return w;
}
static uint32_t *port(uint32_t at, uint32_t base)
{
    uint32_t *w=add(at,0x99229710,0x070002,0x80);
    w[1]=0x00100003; w[4]=base|1; w[11]=0x1000a000;
    return w;
}
/* The board: host bridge, a root port with nothing below that concerns us. */
static void board(void)
{
    functions=0;
    add(PLACE(0,0,0),0x14d81022,0x060000,0);
}
/* The card of the real machine: root port 0:1.1, XIO2001 1:0.0, MCS9922 2:0.0 and 2:0.1. */
static void slot(void)
{
    board();
    add(PLACE(0,1,0),0x14da1022,0x060000,0x80);
    bridge(PLACE(0,1,1),1,4);
    machine[functions-1].word[6]=2u<<16|1<<8;
    bridge(PLACE(1,0,0),2,7);
    port(PLACE(2,0,0),0xe010); port(PLACE(2,0,1),0xe000);
}
static IpLogPci card;
static IpPciHide h;
static void hide(void)
{
    memset(&card,0,sizeof card); memset(&h,0,sizeof h);
    CHECK(!ip_log_pci_find(read,machine,&card));
    ip_pci_hide_card(read,machine,&card,&h);
    CHECK(h.port==card.base && h.ports==8 && !h.lock && h.device[0]==PLACE(card.bus,card.device,0));
}
static void check_choice(void)
{
    line_=__LINE__; slot(); hide();                         /* card behind its bridge */
    CHECK(h.devices==2 && h.device[0]==PLACE(2,0,0) && h.device[1]==PLACE(1,0,0) && h.port==0xe010);
    CHECK(ip_pci_hidden(&h,PLACE(2,0,0)) && ip_pci_hidden(&h,PLACE(2,0,1)) && ip_pci_hidden(&h,PLACE(2,0,7)));
    CHECK(ip_pci_hidden(&h,PLACE(1,0,0)) && ip_pci_hidden(&h,PLACE(1,0,3)));
    CHECK(!ip_pci_hidden(&h,PLACE(0,1,1)) && !ip_pci_hidden(&h,PLACE(2,1,0)) && !ip_pci_hidden(&h,PLACE(1,1,0)));
    CHECK(!ip_pci_hidden(&h,PLACE(0,0,0)) && !ip_pci_hidden(&h,PLACE(3,0,0)));

    line_=__LINE__; board(); port(PLACE(0,3,0),0xe000); hide(); /* on the root bus */
    CHECK(h.devices==1 && h.device[0]==PLACE(0,3,0) && !ip_pci_hidden(&h,PLACE(0,0,0)));
    line_=__LINE__; board(); add(PLACE(0,3,0),0x1111,0x020000,0x80); port(PLACE(0,3,1),0xe000); hide();
    CHECK(h.devices==1 && h.device[0]==PLACE(0,3,0));       /* a function of a device: all of it */

    line_=__LINE__; slot(); add(PLACE(2,4,0),0x1111,0x020000,0); hide(); /* another one behind the bridge */
    CHECK(h.devices==1);
    line_=__LINE__; slot(); add(PLACE(2,31,0),0x1111,0x020000,0); hide(); CHECK(h.devices==1);
    line_=__LINE__; slot(); add(PLACE(2,4,2),0x1111,0x020000,0); hide(); CHECK(h.devices==2); /* an echo: no function 0 */
    line_=__LINE__; slot(); add(PLACE(3,0,0),0x1111,0x020000,0); hide(); CHECK(h.devices==2); /* another bus */
    for (unsigned type=0;type<16;++type) {                  /* only a bridge from PCI Express to PCI */
        line_=__LINE__; slot(); machine[3].word[28]=0x00020010|type<<20;
        CHECK(machine[3].at==PLACE(1,0,0));
        hide(); CHECK(h.devices==(type==7?2u:1u));
    }
    line_=__LINE__; slot(); machine[3].word[1]&=~0x00100000u; hide(); CHECK(h.devices==1); /* no list */
    line_=__LINE__; slot(); machine[3].word[18]=0x00030001; hide(); CHECK(h.devices==1);   /* it ends early */
    line_=__LINE__; slot(); machine[3].word[18]=0x00034801; hide(); CHECK(h.devices==1);   /* a circle */
    line_=__LINE__; slot(); machine[3].word[3]|=0x00800000; add(PLACE(1,0,2),0x1111,0x020000,0); hide();
    CHECK(h.devices==1);                                    /* the bridge is one function of several */
    line_=__LINE__; slot(); machine[3].word[3]|=0x00800000; hide(); CHECK(h.devices==2); /* it says so, alone */
    line_=__LINE__; slot(); add(PLACE(1,0,2),0x8240104c,0x060400,1); hide(); CHECK(h.devices==2); /* its echo */

    /* Two cards: the first one is the log and hidden, the other stays. */
    line_=__LINE__; slot(); bridge(PLACE(3,0,0),4,7); port(PLACE(4,0,0),0xe020); hide();
    CHECK(h.devices==2 && !ip_pci_hidden(&h,PLACE(4,0,0)) && !ip_pci_hidden(&h,PLACE(3,0,0)));
    line_=__LINE__; slot(); port(PLACE(2,1,0),0xe020); hide(); /* both behind one bridge */
    CHECK(h.devices==1 && h.device[0]==PLACE(2,0,0) && !ip_pci_hidden(&h,PLACE(2,1,0)));

    /* By class. */
    static const uint32_t classes[]={0x040300,0x0c0320};
    for (unsigned i=0;i<2;++i) {
        line_=__LINE__; slot(); memset(&h,0,sizeof h);
        add(PLACE(2,1,0),0x197715ad,0x040300,0); add(PLACE(2,2,0),0x077015ad,0x0c0320,0); add(PLACE(2,3,0),0x1,0x040300,0);
        CHECK(!ip_pci_hide_class(read,machine,classes[i]>>8,&h) && h.devices==1 && !h.ports);
        CHECK(h.device[0]==PLACE(2,1+i,0));
    }
    line_=__LINE__; memset(&h,0,sizeof h);
    CHECK(is(ip_pci_hide_class(read,machine,0x0108,&h),"HIDE CLASS NOT FOUND") && !h.devices);
    CHECK(is(ip_pci_hide_class(read,machine,0x0604,&h),"HIDE CLASS NOT FOUND") && !h.devices); /* bridges */
    slot(); add(PLACE(5,0,0),0x1,0x040300,0x80); add(PLACE(5,0,1),0x2,0x040300,0);
    CHECK(is(ip_pci_hide_class(read,machine,0x0403,&h),"HIDE CLASS NOT FOUND") && !h.devices);
}

/* ---- MCFG ---- */
static uint8_t table[44+16*4];
static void entry(unsigned n, uint64_t base, unsigned segment, unsigned first, unsigned last)
{
    uint8_t *e=table+44+16*n;
    memcpy(e,&base,8); e[8]=(uint8_t)segment; e[9]=(uint8_t)(segment>>8); e[10]=(uint8_t)first; e[11]=(uint8_t)last;
}
static int mcfg(uint32_t len, const char *want)
{
    h.memory=0x55;
    const char *got=ip_pci_mcfg(table,len,&h);
    return want?is(got,want) && h.memory==0x55:!got;
}
#define BASE UINT64_C(0xe0000000)
static void check_mcfg(void)
{
    line_=__LINE__; slot(); hide(); memset(table,0,sizeof table);
    entry(0,BASE,0,0,0x7f);
    CHECK(mcfg(60,0) && h.memory==BASE && ip_pci_page(&h,PLACE(2,0,1))==BASE+0x201000);
    CHECK(ip_pci_page(&h,PLACE(1,31,7))==BASE+0x1ff000);
    CHECK(mcfg(44,"PCI MCFG") && mcfg(59,"PCI MCFG") && mcfg(61,"PCI MCFG") && mcfg(0,"PCI MCFG"));
    entry(0,BASE,0,0,1); CHECK(mcfg(60,"PCI MCFG BUS"));    /* the bridge's bus alone */
    entry(0,BASE,0,2,9); CHECK(mcfg(60,"PCI MCFG BUS"));
    entry(0,BASE,0,1,2); CHECK(mcfg(60,0) && ip_pci_page(&h,PLACE(1,0,0))==BASE+0x100000);
    entry(0,BASE,1,0,255); CHECK(mcfg(60,"PCI MCFG BUS"));
    entry(0,BASE,256,0,255); CHECK(mcfg(60,"PCI MCFG BUS"));
    entry(1,2*BASE,0,0,255); CHECK(mcfg(76,0) && h.memory==2*BASE); /* the second entry */
    entry(0,BASE+0x80000,0,0,255); CHECK(mcfg(60,"PCI MCFG"));
    entry(0,UINT64_C(1)<<47,0,0,255); CHECK(mcfg(60,"PCI MCFG"));
}

/* ---- by memory ---- */
static __declspec(align(4096)) uint8_t vmcb[4096];
static IpBank bank;
static void put64(unsigned at, uint64_t v) { memcpy(vmcb+at,&v,8); }
static void check_memory(void)
{
    line_=__LINE__; slot(); hide(); h.memory=BASE;
    for (uint32_t at=0;at<0x400;++at) {
        const uint64_t page=BASE+((uint64_t)at<<12);
        const int want=(at>>3)==PLACE(2,0,0)>>3 || (at>>3)==PLACE(1,0,0)>>3;
        CHECK(ip_pci_by_memory(&h,page)==want && ip_pci_by_memory(&h,page+0xfff)==want);
    }
    /* Not in the range: below, and 256 buses above. */
    CHECK(!ip_pci_by_memory(&h,BASE-1) && !ip_pci_by_memory(&h,BASE+0x10000000+0x200000) && !ip_pci_by_memory(&h,0x200000));
    IpPciHide none=h; none.devices=0; CHECK(!ip_pci_by_memory(&none,BASE+0x200000));

    static const struct { uint8_t length, insn[8]; } store[]={
        {2,{0x89,0x01}},{3,{0x66,0x89,0x01}},{2,{0x88,0x01}},{6,{0xc7,0x01,1,2,3,4}},
        {3,{0x48,0x89,0x01}},{3,{0x49,0x89,0x1a}},{7,{0x48,0xc7,0x01,1,2,3,4}}}; /* 8 bytes: lost like the others */
    memset(vmcb,0,sizeof vmcb);
    vmcb[0x412]=0x9b; vmcb[0x413]=0x02; vmcb[0x4d1]=0x15;   /* 64-bit code */
    put64(0x078,UINT64_C(0x100000007)); put64(0x080,BASE+0x200004); put64(0x578,0x1000);
    for (unsigned i=0;i<sizeof store/sizeof store[0];++i) {
        uint64_t next=0;
        vmcb[0xd0]=15; memcpy(vmcb+0xd1,store[i].insn,8);
        CHECK(!ip_pci_store(vmcb,&bank,&next) && next==0x1000u+store[i].length);
    }
    uint64_t next=7;
    memcpy(vmcb+0xd1,"\x09\x01\x90",3); CHECK(is(ip_pci_store(vmcb,&bank,&next),"PCI STORE FORM"));
    vmcb[0xd0]=0; CHECK(is(ip_pci_store(vmcb,&bank,&next),"PCI STORE BYTES"));
    put64(0x078,UINT64_C(0x100000005)); CHECK(is(ip_pci_store(vmcb,&bank,&next),"PCI FAULT KIND") && next==7);
}

/* ---- by port ---- */
/* The machine's ports: each processor's CF8h, or one for all; byte n of a register is found by
 * its whole address. Accesses to the pair need the lock. */
static uint32_t cf8[2], cpu, shared, hwcr_bits, msr_faults;
static struct { int in; uint16_t port; unsigned bytes; uint32_t value; } seen[8];
static unsigned accesses, address_reads;
static uint32_t *address(void) { return &cf8[shared?0:cpu]; }
static uint8_t port_byte(uint32_t port)
{
    if (port>=0xcf8 && port<0xcfc) return (uint8_t)(*address()>>8*(port-0xcf8));
    if (port>=0xcfc && port<0xd00) return (uint8_t)(0x11*(port-0xcfb)+(*address()>>8));
    return (uint8_t)(port^0x5a);
}
static void log_access(int in, uint16_t port, unsigned bytes, uint32_t value)
{
    const int pair=port<0xd00 && port+bytes>0xcf8;
    CHECK(h.lock==(pair?1:h.lock) && (uint32_t)port+bytes<=0x10000);
    CHECK(accesses<8);
    seen[accesses].in=in; seen[accesses].port=port; seen[accesses].bytes=bytes; seen[accesses++].value=value;
}
static uint32_t port_in(uint16_t port, unsigned bytes)
{
    uint32_t value=0;
    for (unsigned i=0;i<bytes;++i) value|=(uint32_t)port_byte(port+i)<<8*i;
    if (port==0xcf8 && bytes==4 && h.lock) ++address_reads; /* the hypervisor's own or the guest's */
    log_access(1,port,bytes,value);
    return value;
}
static void port_out(uint16_t port, unsigned bytes, uint32_t value)
{
    if (port==0xcf8 && bytes==4) *address()=value;
    log_access(0,port,bytes,value);
}
static int msr_in(uint32_t msr, uint64_t *value)
{
    CHECK(msr==0xc0010015);
    if (msr_faults) return 1;
    *value=hwcr_bits;
    return 0;
}
/* EXITINFO1: port, address size 64, operand size, direction (p. 1001). */
static uint64_t info(int in, uint32_t port, unsigned bytes) { return (uint64_t)port<<16|0x200|bytes<<4|(unsigned)in; }
static uint64_t rax;
static int fault;
static const char *go(int in, uint32_t port, unsigned bytes, uint64_t value)
{
    rax=value; accesses=address_reads=0;
    CHECK(ip_pci_port_mine(&h,info(in,port,bytes)));
    const char *why=ip_pci_port(&h,info(in,port,bytes),&rax,&fault);
    CHECK(!h.lock);
    return why;
}
static uint64_t merged(uint64_t old, uint32_t value, unsigned bytes)
{
    return bytes==4?value:(old&~((UINT64_C(1)<<8*bytes)-1))|value;
}
#define RAX UINT64_C(0xdeadbeefa5a5c3c3)
static void check_ports(void)
{
    static const uint32_t places[]={PLACE(2,0,0),PLACE(2,0,1),PLACE(2,0,7),PLACE(1,0,0),PLACE(0,1,1),PLACE(2,1,0),PLACE(1,1,0),PLACE(0,0,0)};
    static uint8_t map[IpIopmBytes];
    line_=__LINE__; slot(); hide(); h.memory=BASE;

    /* The map: these ports exit and no other, CF9h least of all. */
    ip_iopm_build(map,h.port,h.ports); ip_pci_iopm(map,&h);
    for (uint32_t p=0;p<IpIopmBytes*8;++p) {
        const int want=p==0xcf8 || (p>=0xcfc && p<0xd00) || (p>=0xe010 && p<0xe018);
        CHECK((map[p>>3]>>(p&7)&1)==want);
    }
    IpPciHide none; memset(&none,0,sizeof none);
    ip_iopm_build(map,0x3f8,8); ip_pci_iopm(map,&none);
    for (uint32_t p=0;p<IpIopmBytes*8;++p) CHECK((map[p>>3]>>(p&7)&1)==(p>=0x3f8 && p<0x400));
    for (unsigned bytes=1;bytes<=4;bytes*=2) for (uint32_t p=0;p<0x10000;++p) { /* mine: one of its bytes */
        const int pair=p<0xd00 && p+bytes>0xcf8, own=p<0xe018 && p+bytes>0xe010;
        if (ip_pci_port_mine(&h,info(1,p,bytes))!=(pair||own)) CHECK(0);
        if (ip_pci_port_mine(&none,info(0,p,bytes))) CHECK(0);
    }

    for (unsigned n=0;n<sizeof places/sizeof places[0];++n) for (unsigned on=0;on<2;++on) for (unsigned upper=0;upper<16;upper+=15) {
        const uint32_t a=on<<31|upper<<24|places[n]<<8|0x44;
        const int hidden=on && n<4;
        line_=__LINE__;
        CHECK(!go(0,0xcf8,4,RAX&~0xffffffffull|a) && !fault && accesses==1 && !seen[0].in && seen[0].value==a && *address()==a);
        CHECK(rax==(RAX&~0xffffffffull|a));                 /* OUT changes nothing */
        CHECK(!go(1,0xcf8,4,RAX) && rax==a);                /* the guest reads back what it wrote */
        for (unsigned bytes=1;bytes<=4;bytes*=2) for (uint32_t p=0xcfc;p+bytes<=0xd00;++p) {
            const uint32_t mask=bytes==4?~0u:(1u<<8*bytes)-1;
            uint32_t want=0;
            for (unsigned i=0;i<bytes;++i) want|=(uint32_t)port_byte(p+i)<<8*i;
            CHECK(!go(1,p,bytes,RAX) && !fault && address_reads==1);
            CHECK(rax==merged(RAX,hidden?mask:want,bytes));
            CHECK(accesses==(hidden?1u:2u));                /* with the width asked for */
            if (!hidden) CHECK(seen[1].in && seen[1].port==p && seen[1].bytes==bytes);
            CHECK(!go(0,p,bytes,RAX) && rax==RAX && accesses==(hidden?1u:2u));
            if (!hidden) CHECK(!seen[1].in && seen[1].port==p && seen[1].bytes==bytes && !((seen[1].value^RAX)&mask));
        }
        /* Over the lower edge: CFBh is a byte of the address register, CFCh of the function. */
        for (unsigned bytes=2;bytes<=4;bytes*=2) {
            uint32_t want=0;
            for (unsigned i=0;i<bytes;++i) want|=(uint32_t)(hidden && 0xcfb+i>=0xcfc?0xff:port_byte(0xcfb+i))<<8*i;
            CHECK(!go(1,0xcfb,bytes,RAX) && rax==merged(RAX,want,bytes));
            CHECK(!go(0,0xcfb,bytes,0x44332211) && *address()==a);
            if (hidden) CHECK(accesses==2 && seen[1].port==0xcfb && seen[1].bytes==1 && seen[1].value==0x11);
            else CHECK(accesses==2 && seen[1].port==0xcfb && seen[1].bytes==bytes);
        }
        /* Over the upper edge: D00h answers as ever. */
        for (unsigned bytes=2;bytes<=4;bytes*=2) {
            uint32_t want=0;
            for (unsigned i=0;i<bytes;++i) want|=(uint32_t)(hidden && 0xcff+i<0xd00?0xff:port_byte(0xcff+i))<<8*i;
            CHECK(!go(1,0xcff,bytes,RAX) && rax==merged(RAX,want,bytes));
            CHECK(!go(0,0xcff,bytes,0x44332211) && accesses==(hidden?bytes:2u));
            if (hidden) CHECK(seen[1].port==0xd00 && seen[1].bytes==1 && seen[1].value==0x22);
        }
    }
    /* Not the address register: narrower, or not at CF8h. No look at CF8h is needed. */
    *address()=0x80000000u|PLACE(2,0,0)<<8;
    CHECK(!go(1,0xcf8,1,RAX) && accesses==1 && seen[0].bytes==1);
    CHECK(!go(0,0xcf8,2,RAX) && accesses==1 && seen[0].bytes==2);
    CHECK(!go(1,0xcf6,4,RAX) && accesses==1 && seen[0].port==0xcf6 && seen[0].bytes==4);

    /* Two processors, each with a register of its own, then with one for both. */
    line_=__LINE__; shared=0;
    cpu=0; CHECK(!go(0,0xcf8,4,0x80000000u|PLACE(2,0,0)<<8));
    cpu=1; CHECK(!go(0,0xcf8,4,0x80000000u|PLACE(0,0,0)<<8));
    cpu=0; CHECK(!go(1,0xcfc,4,RAX) && rax==0xffffffff);
    cpu=1; CHECK(!go(1,0xcfc,4,RAX) && rax!=0xffffffff);
    cpu=0; CHECK(!go(1,0xcfc,4,RAX) && rax==0xffffffff);
    shared=1;
    cpu=0; CHECK(!go(0,0xcf8,4,0x80000000u|PLACE(2,0,0)<<8));
    cpu=1; CHECK(!go(1,0xcfc,4,RAX) && rax==0xffffffff);
    cpu=1; CHECK(!go(0,0xcf8,4,0x80000000u|PLACE(0,0,0)<<8));
    cpu=0; CHECK(!go(1,0xcfc,4,RAX) && rax!=0xffffffff);
    shared=0;

    /* The card's ports: nobody is there, and nothing reaches it. */
    line_=__LINE__;
    for (unsigned bytes=1;bytes<=4;bytes*=2) for (uint32_t p=0xe010-bytes+1;p<0xe018;++p) {
        uint32_t want=0; unsigned beside=0;
        for (unsigned i=0;i<bytes;++i) {
            const int own=p+i>=0xe010 && p+i<0xe018;
            want|=(uint32_t)(own?0xff:port_byte(p+i))<<8*i;
            beside+=!own;
        }
        CHECK(!go(1,p,bytes,RAX) && rax==merged(RAX,want,bytes) && accesses==beside);
        CHECK(!go(0,p,bytes,RAX) && rax==RAX && accesses==beside);
        for (unsigned i=0;i<accesses;++i) CHECK(seen[i].port<0xe010 || seen[i].port>=0xe018);
    }
    h.port=0xfff8;                                          /* at the end of all ports */
    CHECK(!go(1,0xfffe,4,RAX) && rax==0xffffffff && !accesses);
    CHECK(!go(0,0xffff,2,RAX) && !accesses);
    h.port=0xe010;

    /* HWCR bit 20: the guest's instruction faults and none is made here. Others do not count. */
    line_=__LINE__; hwcr_bits=1<<20;
    CHECK(!go(1,0xcfc,4,RAX) && fault && rax==RAX && !accesses);
    CHECK(!go(0,0xcf8,4,RAX) && fault && !accesses);
    CHECK(!go(1,0xe010,1,RAX) && !fault);                   /* not one of the pair */
    hwcr_bits=~(1u<<20); CHECK(!go(1,0xcf8,4,RAX) && !fault);
    msr_faults=1; hwcr_bits=~0u; CHECK(!go(1,0xcf8,4,RAX) && !fault); msr_faults=0; hwcr_bits=0;

    /* INS and OUTS are not carried out, and a size that is none is the decoder's stop. */
    uint64_t value=RAX;
    accesses=0;
    CHECK(is(ip_pci_port(&h,info(1,0xcfc,4)|4,&value,&fault),"PORT STRING") && !accesses && value==RAX && !h.lock);
    CHECK(ip_pci_port(&h,(uint64_t)0xcfc<<16|0x200,&value,&fault) && !accesses);
}

#if HV_IP_IOMMU
/* ---- the function of the hypervisor's own IOMMU ---- */
/** Which places does a guest not find, by memory and by port? Bit n of the answer is the n-th of these. */
static uint32_t missing(const uint32_t *place, unsigned count)
{
    uint32_t gone=0;
    for (unsigned n=0;n<count;++n) {
        const uint64_t page=ip_pci_page(&h,place[n]);
        const int memory=ip_pci_by_memory(&h,page);
        CHECK(memory==ip_pci_by_memory(&h,page+0xfff));
        CHECK(!go(0,0xcf8,4,0x80000000u|place[n]<<8|0x40) && !go(1,0xcfc,4,RAX));
        CHECK((rax==0xffffffff)==memory);
        gone|=(uint32_t)memory<<n;
    }
    return gone;
}
static void check_unit(void)
{
    static const uint32_t place[]={PLACE(0,0,2),PLACE(0,0,0),PLACE(0,0,3),PLACE(0,0,1),PLACE(1,0,2),PLACE(0,1,2),PLACE(2,0,0),PLACE(1,0,0)};
    static uint8_t map[IpIopmBytes];
    line_=__LINE__; functions=0; memset(&h,0,sizeof h);     /* one function of several */
    add(PLACE(0,0,0),0x14d81022,0x060000,0x80); add(PLACE(0,0,2),0x14d91022,0x080600,0x80); add(PLACE(0,0,3),0x1,0x088000,0);
    CHECK(!ip_pci_hide_unit(read,machine,PLACE(0,0,2),&h) && !h.devices);
    h.memory=BASE;
    CHECK(missing(place,8)==1);
    for (uint32_t at=0;at<0x10000;++at) if (ip_pci_hidden(&h,at)!=(at==PLACE(0,0,2))) CHECK(0);
    ip_iopm_build(map,0x3f8,8); ip_pci_iopm(map,&h);        /* with no device hidden CF8h and CFCh exit all the same */
    for (uint32_t p=0;p<IpIopmBytes*8;++p) CHECK((map[p>>3]>>(p&7)&1)==((p>=0x3f8 && p<0x400) || p==0xcf8 || (p>=0xcfc && p<0xd00)));
    CHECK(!ip_pci_port_mine(&h,info(1,0x3f8,1)) && !ip_pci_port_mine(&h,info(1,0,1)));

    line_=__LINE__; slot(); hide(); h.memory=BASE;          /* beside the serial card and its bridge, 2:0 and 1:0 */
    CHECK(!ip_pci_hide_unit(read,machine,PLACE(0,0,2),&h) && h.devices==2 && missing(place,8)==(1|1<<4|1<<6|1<<7));

    line_=__LINE__; board(); memset(&h,0,sizeof h);         /* the only function, as the bench has it */
    add(PLACE(0,2,0),0x15771022,0x080600,0); add(PLACE(0,2,1),0x1,0x088000,0);
    CHECK(!ip_pci_hide_unit(read,machine,PLACE(0,2,0),&h) && ip_pci_hidden(&h,PLACE(0,2,0)) && !ip_pci_hidden(&h,PLACE(0,2,1)));
    machine[1].word[3]=0x00800000; memset(&h,0,sizeof h);   /* the first of two */
    CHECK(is(ip_pci_hide_unit(read,machine,PLACE(0,2,0),&h),"IOMMU FUNCTION 0") && !h.unit);
    CHECK(!ip_pci_hide_unit(read,machine,PLACE(0,2,1),&h) && h.unit==(0x10000u|PLACE(0,2,1)));

    line_=__LINE__; slot(); hide(); memset(table,0,sizeof table); /* one range has to hold its bus too */
    h.unit=0x10000u|PLACE(5,0,2);
    entry(0,BASE,0,0,4); CHECK(mcfg(60,"PCI MCFG BUS"));
    entry(0,BASE,0,0,5); CHECK(mcfg(60,0));
    memset(&h,0,sizeof h); h.unit=0x10000u|PLACE(1,0,2);
    entry(0,BASE,0,2,9); CHECK(mcfg(60,"PCI MCFG BUS"));
    entry(0,BASE,0,1,1); CHECK(mcfg(60,0) && h.memory==BASE);
}
#endif

/* ---- SMI instead of the access ---- */
#define READS (UINT64_C(1)<<63)
#define WRITES (UINT64_C(1)<<62)
#define CONFIG (UINT64_C(1)<<61)
#define EVERY (UINT64_C(0xffffff)<<32)                      /* no address bit is masked */
static const char *trapped(unsigned n, uint64_t trap, uint64_t control)
{
    uint64_t five[5]={0};
    five[n]=trap; five[4]=control;
    return ip_pci_trapped(five);
}
static void check_traps(void)
{
    for (unsigned n=0;n<4;++n) {
        const uint64_t on=0x8000|2u<<2*n;
        line_=__LINE__; CHECK(is(trapped(n,READS|EVERY|0xcfc,on),"CF8 TRAPS") && is(trapped(n,WRITES|EVERY|0xcf8,on),"CF8 TRAPS"));
        CHECK(is(trapped(n,READS|CONFIG|EVERY|0x80000,on),"CF8 TRAPS")); /* the address of a register */
        line_=__LINE__; CHECK(!trapped(n,EVERY|CONFIG|0xcfc,on));    /* neither reads nor writes */
        CHECK(!trapped(n,READS|EVERY|0xcfc,on&~UINT64_C(0x8000)) && !trapped(n,READS|EVERY|0xcfc,0x80aa&~(2u<<2*n)));
        line_=__LINE__; CHECK(!trapped(n,READS|WRITES|EVERY|0xb2,on)); /* another port */
    }
    line_=__LINE__;
    for (uint32_t p=0xcf0;p<0xd08;++p) CHECK(!trapped(0,READS|EVERY|p,0x8002)==(p<0xcf5 || p>0xcff));
    line_=__LINE__; CHECK(trapped(1,READS|UINT64_C(0xfff000)<<32|0x0b2,0x8008)); /* all of 0 to FFFh */
    CHECK(!trapped(1,READS|UINT64_C(0xfff000)<<32|0x10b2,0x8008) && !trapped(1,READS|0x01000cfc,0x8008));
}

int main(void)
{
    check_traps();
    check_choice();
    check_mcfg();
    check_memory();
    check_ports();
#if HV_IP_IOMMU
    check_unit();
#endif
    puts("ip_pci_hide: passed");
    return 0;
}
