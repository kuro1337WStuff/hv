/* Host test of firmware/ip_acpi.h: tables made here at physical addresses that are not
 * their pointers, behind a mapper that refuses everything else. Layouts are written from
 * ACPI 6.6, physical pp. 175-176, 181, 205, 207, 213 and 222.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_acpi_test.c */
#include <stdio.h>
#include <string.h>
#include "../../firmware/ip_acpi.h"

#define CHECK(e) do { if (!(e)) { printf("line %d: failed: %s\n",__LINE__,#e); return 1; } } while (0)
#define BASE UINT64_C(0x7f000000)
enum { Bytes=0x1000, Rsdp=0, Xsdt=0x100, Decoy=0x200, Fadt=0x300, Madt=0x500 };
static uint8_t mem[Bytes];

static const uint8_t *map(void *ctx, uint64_t pa, uint32_t len)
{
    (void)ctx;
    return pa<BASE || pa-BASE>Bytes || len>Bytes-(pa-BASE) ? 0 : mem+(pa-BASE);
}
static void put32(uint32_t at, uint32_t v) { memcpy(mem+at,&v,4); }
static void put64(uint32_t at, uint64_t v) { memcpy(mem+at,&v,8); }
static void seal(uint32_t at, uint32_t bytes, uint32_t sum)
{
    uint8_t s=0;
    mem[at+sum]=0;
    for (uint32_t i=0;i<bytes;++i) s=(uint8_t)(s+mem[at+i]);
    mem[at+sum]=(uint8_t)(0-s);
}
static void table(uint32_t at, const char *signature, uint32_t bytes)
{
    memcpy(mem+at,signature,4); put32(at+4,bytes); mem[at+8]=1; seal(at,bytes,9);
}
static void rsdp(uint32_t bytes)
{
    memcpy(mem+Rsdp,"RSD PTR ",8); mem[Rsdp+15]=2; put32(Rsdp+20,bytes); put64(Rsdp+24,BASE+Xsdt);
    seal(Rsdp,20,8); seal(Rsdp,bytes,32);
}
/* An unreachable entry and a table whose name differs in its last letter come first. */
static void make(void)
{
    memset(mem,0,sizeof mem);
    rsdp(36);
    put64(Xsdt+36,UINT64_C(0x123456789000)); put64(Xsdt+44,BASE+Decoy);
    put64(Xsdt+52,BASE+Fadt); put64(Xsdt+60,BASE+Madt);
    table(Xsdt,"XSDT",68); table(Decoy,"APIX",40); table(Fadt,"FACP",276); table(Madt,"APIC",44);
}
static int refused(const char *signature, const char *name)
{
    const uint8_t *t=mem+7; uint32_t len=77;
    const char *got=ip_acpi_find(BASE+Rsdp,map,0,signature,&t,&len);
    return got && !strcmp(got,name) && t==mem+7 && len==77;
}

static int check_find(void)
{
    const uint8_t *t=0; uint32_t len=0;
    make();
    CHECK(!ip_acpi_find(BASE+Rsdp,map,0,"FACP",&t,&len) && t==mem+Fadt && len==276);
    CHECK(!ip_acpi_find(BASE+Rsdp,map,0,"APIC",&t,&len) && t==mem+Madt && len==44);
    CHECK(refused("HPET","NO ACPI TABLE"));
    mem[Rsdp+38]=0x5a; rsdp(40);                 /* a longer RSDP is summed as a whole */
    CHECK(!ip_acpi_find(BASE+Rsdp,map,0,"APIC",&t,&len) && t==mem+Madt);
    mem[Rsdp+38]^=1; CHECK(refused("APIC","NO RSDP"));
    return 0;
}

static int check_refusals(void)
{
    make(); mem[Rsdp]='X'; seal(Rsdp,20,8); seal(Rsdp,36,32); CHECK(refused("APIC","NO RSDP"));
    make(); mem[Rsdp+9]^=1; seal(Rsdp,36,32);                 CHECK(refused("APIC","NO RSDP"));
    make(); mem[Rsdp+15]=0; seal(Rsdp,20,8); seal(Rsdp,36,32); CHECK(refused("APIC","NO RSDP"));
    make(); mem[Rsdp+33]^=1;                                  CHECK(refused("APIC","NO RSDP"));
    make(); put32(Rsdp+20,35);                                CHECK(refused("APIC","NO RSDP"));
    make(); put64(Rsdp+24,1); seal(Rsdp,36,32);               CHECK(refused("APIC","NO XSDT"));
    make(); table(Xsdt,"RSDT",68);                            CHECK(refused("APIC","NO XSDT"));
    make(); table(Xsdt,"XSDT",64);                            CHECK(refused("HPET","NO XSDT"));
    make(); mem[Xsdt+10]^=1;                                  CHECK(refused("APIC","NO XSDT"));
    make(); mem[Madt+43]^=1;                                  CHECK(refused("APIC","ACPI TABLE"));
    make(); put32(Madt+4,35);                                 CHECK(refused("APIC","ACPI TABLE"));
    make(); put32(Madt+4,STOCK_SMP_ACPI_TABLE_MAX+1);         CHECK(refused("APIC","ACPI TABLE"));
    make(); put32(Madt+4,Bytes);                              CHECK(refused("APIC","ACPI TABLE")); /* leaves the memory */
    return 0;
}

static uint32_t end;
static void lapic(uint8_t id, uint32_t flags) { mem[Madt+end]=0; mem[Madt+end+1]=8; mem[Madt+end+3]=id; put32(Madt+end+4,flags); end+=8; }
static void x2apic(uint32_t id) { mem[Madt+end]=9; mem[Madt+end+1]=16; put32(Madt+end+4,id); put32(Madt+end+8,1); end+=16; }
static void other(uint8_t type, uint8_t bytes) { mem[Madt+end]=type; mem[Madt+end+1]=bytes; end+=bytes; }
static uint32_t ids[4];
static const char *verdict(StockSmpCensus *c) { table(Madt,"APIC",end); return ip_acpi_processors(mem+Madt,end,ids,4,c); }
static int is(const char *got, const char *want) { return got && !strcmp(got,want); }

static int check_processors(void)
{
    StockSmpCensus c;
    make(); end=44; other(1,12); lapic(0,1); lapic(1,0); lapic(2,2);
    CHECK(!verdict(&c) && c.count==1 && c.disabled==2 && ids[0]==0);
    /* All enabled ones in the order of the table, whichever entry names them. */
    make(); end=44; lapic(4,1); lapic(9,0); x2apic(7); lapic(0,1);
    CHECK(!verdict(&c) && c.count==3 && c.disabled==1 && ids[0]==4 && ids[1]==7 && ids[2]==0);
    /* The first call only counts; too little room is filled and not overrun. */
    CHECK(!ip_acpi_processors(mem+Madt,end,0,0,&c) && c.count==3);
    memset(ids,0xff,sizeof ids);
    CHECK(!ip_acpi_processors(mem+Madt,end,ids,2,&c) && c.count==3 && ids[0]==4 && ids[1]==7 && ids[2]==UINT32_MAX);
    make(); end=44; lapic(0,1); lapic(254,1); CHECK(!verdict(&c) && c.count==2 && ids[1]==254);
    make(); end=44; lapic(0,1); x2apic(255); CHECK(is(verdict(&c),"PROCESSOR ID") && c.unaddressable==1);
    make(); end=44; lapic(0,1); x2apic(300); CHECK(is(verdict(&c),"PROCESSOR ID") && c.unaddressable==1);
    make(); end=44; lapic(0,1); other(0x10,24); CHECK(is(verdict(&c),"PROCESSOR MAILBOX"));
    make(); end=44; lapic(0,1); other(0x11,15); CHECK(!verdict(&c));
    make(); end=44; lapic(0,1); (void)verdict(&c); mem[Madt+end-1]^=1;
    CHECK(is(ip_acpi_processors(mem+Madt,end,ids,4,&c),"MADT CHECKSUM") && !c.count);
    return 0;
}

static const char *later(uint32_t present) { return ip_acpi_later(mem+Madt,end,mem+Fadt,276,2,present); }
static void version(uint8_t madt, uint8_t major, uint8_t minor) { mem[Madt+8]=madt; mem[Fadt+8]=major; mem[Fadt+131]=minor; }
static int check_later(void)
{
    static const char old[]="TABLES BEFORE ACPI 6.3";
    make(); end=44; other(1,12); lapic(0,1); lapic(1,1);
    CHECK(!later(0));                                    /* none is off: nothing else is asked */
    lapic(2,0);
    version(5,6,3); CHECK(!later(2) && !later(1));
    CHECK(is(later(3),"PROCESSOR COUNT") && is(later(0),"PROCESSOR COUNT"));
    CHECK(is(ip_acpi_later(mem+Madt,end,mem+Fadt,131,2,2),old)); /* ends before the minor version */
    CHECK(!ip_acpi_later(mem+Madt,end,mem+Fadt,132,2,2));
    version(5,6,2);    CHECK(is(later(2),old));          /* 6.2 Errata B: the same MADT revision */
    version(5,6,0x32); CHECK(is(later(2),old));          /* bits 7:4 are the errata */
    version(5,6,0x13); CHECK(!later(2));
    version(5,5,15);   CHECK(is(later(2),old));
    version(7,7,0);    CHECK(!later(2));
    version(4,6,3);    CHECK(is(later(2),old));
    version(5,6,3);
    lapic(3,2); CHECK(is(later(2),"ONLINE CAPABLE"));
    end-=8; x2apic(300); put32(Madt+end-8,0); CHECK(!later(2));
    put32(Madt+end-8,2); CHECK(is(later(2),"ONLINE CAPABLE"));
    return 0;
}

static int check_reset(void)
{
    uint8_t value=0x11;
    make();
    uint8_t *f=mem+Fadt;
    CHECK(!ip_acpi_reset_port(f,276,&value) && value==0x11);         /* a table without one */
    put32(Fadt+112,1u<<10); f[116]=1; f[117]=8; f[118]=0; put64(Fadt+120,0xcf9); f[128]=6;
    CHECK(ip_acpi_reset_port(f,276,&value)==0xcf9 && value==6);
    CHECK(ip_acpi_reset_port(f,129,&value)==0xcf9);
    value=0x11;
    CHECK(!ip_acpi_reset_port(f,128,&value));                        /* ends before the value */
    put32(Fadt+112,~(1u<<10)); CHECK(!ip_acpi_reset_port(f,276,&value)); put32(Fadt+112,1u<<10);
    f[116]=0; CHECK(!ip_acpi_reset_port(f,276,&value));              /* memory */
    f[116]=2; CHECK(!ip_acpi_reset_port(f,276,&value)); f[116]=1;    /* PCI */
    f[117]=16; CHECK(!ip_acpi_reset_port(f,276,&value)); f[117]=8;
    f[118]=1; CHECK(!ip_acpi_reset_port(f,276,&value)); f[118]=0;
    put64(Fadt+120,0x10cf9); CHECK(!ip_acpi_reset_port(f,276,&value) && value==0x11);
    return 0;
}

/* Descriptors as UEFI 2.11 p. 241 lays them out, 48 bytes apart as firmwares give them. */
enum { Stride=48 };
static uint8_t ranges[4*Stride];
static void range(unsigned n, uint32_t type, uint64_t start, uint64_t pages)
{
    uint8_t *d=ranges+n*Stride;
    memset(d,0xee,Stride);                       /* what is not a field must not matter */
    for (unsigned i=0;i<4;++i) d[i]=(uint8_t)(type>>8*i);
    for (unsigned i=0;i<8;++i) { d[8+i]=(uint8_t)(start>>8*i); d[24+i]=(uint8_t)(pages>>8*i); }
}
static int readable(uint64_t pa, uint64_t len) { return ip_acpi_readable(ranges,sizeof ranges,Stride,pa,len); }

static int check_readable(void)
{
    static const uint8_t table_type[]={1,0,0,1,1,1,1,0,0,1,1,0,0,0,0,0};
    range(0,9,0x5000,2); range(1,7,0x1000,3); range(2,10,0x7000,1); range(3,11,0x8000,1);
    CHECK(readable(0x5000,0x2000) && readable(0x6fff,1) && readable(0x5000,1));
    CHECK(readable(0x6ff0,0x20));                /* goes on in the next range */
    CHECK(!readable(0x7ff0,0x20));               /* and ends in a device's registers */
    CHECK(!readable(0x4fff,2) && !readable(0x1000,36) && !readable(0x8000,36));
    CHECK(!readable(0x4000,36) && !readable(0x9000,36)); /* described by nobody */
    CHECK(!readable(0,36) && !readable(0x5000,0));
    CHECK(!readable(UINT64_C(1)<<47,36) && !readable((UINT64_C(1)<<47)-8,36) && !readable(0x5000,UINT64_MAX));
    for (uint32_t type=0;type<sizeof table_type;++type) {
        range(0,type,0x5000,2);
        CHECK(readable(0x5010,36)==table_type[type]);
    }
    range(0,0x70000009u,0x5000,2); CHECK(!readable(0x5010,36)); /* an OEM's type */
    range(0,9,0x5000,0);           CHECK(!readable(0x5000,36)); /* a range of no page */
    range(0,9,0x5000,2);
    CHECK(!ip_acpi_readable(0,0,Stride,0x5000,36));
    CHECK(!ip_acpi_readable(ranges,Stride-1,Stride,0x5000,36)); /* the map ends within it */
    CHECK(!ip_acpi_readable(ranges,sizeof ranges,0,0x5000,36));
    return 0;
}

int main(void)
{
    if (check_find() || check_refusals() || check_processors() || check_later() || check_reset() || check_readable()) return 1;
    puts("ip_acpi: finder, refusals, the processors, those that may come later, the reset port and the readable ranges passed");
    return 0;
}
