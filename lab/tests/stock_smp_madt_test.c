/** @file Host control for the processor roster parsed from ACPI tables and
 * for the guest MADT processor entries. Synthetic tables in a fake physical
 * address space; no firmware table of this machine is read. */
#include <stdio.h>
#include <string.h>
#include "../../firmware/stock_smp_madt.h"
#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)

enum { Base=0x7ff00000, Rsdp=0, Xsdt=0x100, Fadt=0x200, Madt=0x300, Size=0x1000 };
static uint8_t mem[Size]; static unsigned refused;
static const uint8_t *map(void *ctx, uint64_t pa, uint32_t len)
{
    (void)ctx;
    if (pa<Base || pa-Base>Size || len>Size-(pa-Base)) { ++refused; return 0; }
    return mem+(pa-Base);
}
static void le32(uint8_t *p, uint32_t v) { p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8); p[2]=(uint8_t)(v>>16); p[3]=(uint8_t)(v>>24); }
static void fix(uint8_t *t, uint32_t len, unsigned at) { uint8_t s=0; t[at]=0; for (uint32_t i=0;i<len;++i) s=(uint8_t)(s+t[i]); t[at]=(uint8_t)(0u-s); }
static uint32_t lapic(uint8_t *p, uint8_t id, uint32_t flags) { p[0]=0; p[1]=8; p[2]=id; p[3]=id; le32(p+4,flags); return 8; }
static uint32_t x2apic(uint8_t *p, uint32_t id, uint32_t flags) { memset(p,0,16); p[0]=9; p[1]=16; le32(p+4,id); le32(p+8,flags); le32(p+12,id); return 16; }
/* Rebuild the fixture; returns the MADT length. `ids`: type-0 entries. */
static uint32_t build(const uint8_t *ids, const uint32_t *flags, unsigned n)
{
    memset(mem,0,sizeof mem);
    uint8_t *m=mem+Madt; uint32_t len=44;
    memcpy(m,"APIC",4); le32(m+36,0xfee00000u); le32(m+40,1);
    for (unsigned i=0;i<n;++i) len+=lapic(m+len,ids[i],flags[i]);
    m[len]=1; m[len+1]=12; le32(m+len+4,0xfec00000u); len+=12;   /* I/O APIC: skipped by length */
    m[len]=2; m[len+1]=10; m[len+3]=0; le32(m+len+4,2); len+=10; /* override */
    le32(m+4,len); fix(m,len,9);
    memcpy(mem+Fadt,"FACP",4); le32(mem+Fadt+4,36); fix(mem+Fadt,36,9);
    uint8_t *x=mem+Xsdt; memcpy(x,"XSDT",4); le32(x+4,36+16); le32(x+36,Base+Fadt); le32(x+44,Base+Madt); fix(x,52,9);
    uint8_t *r=mem+Rsdp; memcpy(r,"RSD PTR ",8); r[15]=2; le32(r+20,36); le32(r+24,Base+Xsdt); fix(r,20,8); fix(r,36,32);
    return len;
}

int main(void)
{
    StockSmpRoster r; memset(&r,0xa5,sizeof r);
    /* Bench-like machine: four enabled processors, ids not assumed contiguous. */
    const uint8_t ids4[]={0,2,4,6}; const uint32_t on4[]={1,1,1,1};
    uint32_t len=build(ids4,on4,4);
    CHECK(stock_smp_roster(Base+Rsdp,map,0,&r)==StockMadtOk && r.count==4 && r.ids[0]==0 && r.ids[1]==2 &&
          r.ids[2]==4 && r.ids[3]==6 && !r.overflow && !r.disabled && !r.unaddressable && r.lapic_address==0xfee00000u);
    /* One processor, and a disabled/hot-pluggable entry that must not be started. */
    const uint8_t ids2[]={0,1}; const uint32_t f2[]={1,2};
    build(ids2,f2,2);
    CHECK(stock_smp_roster(Base+Rsdp,map,0,&r)==StockMadtOk && r.count==1 && r.ids[0]==0 && r.disabled==1);
    /* More processors than the list holds: counted, not silently dropped. */
    uint8_t ids12[12]; uint32_t on12[12]; for (unsigned i=0;i<12;++i) { ids12[i]=(uint8_t)(i*3); on12[i]=1; }
    build(ids12,on12,12);
    CHECK(stock_smp_roster(Base+Rsdp,map,0,&r)==StockMadtOk && r.count==STOCK_SMP_MAX_CPUS && r.overflow==12-STOCK_SMP_MAX_CPUS &&
          r.ids[STOCK_SMP_MAX_CPUS-1]==(STOCK_SMP_MAX_CPUS-1)*3);
    /* x2APIC entries: small ids join the roster, ids above 254 and FFh are counted apart. */
    len=build(ids2,on4,2);
    { uint8_t *m=mem+Madt; len+=x2apic(m+len,7,1); len+=x2apic(m+len,0x100,1); len+=lapic(m+len,0xff,1); len+=x2apic(m+len,9,0);
      le32(m+4,len); fix(m,len,9); }
    CHECK(stock_smp_roster(Base+Rsdp,map,0,&r)==StockMadtOk && r.count==3 && r.ids[2]==7 && r.unaddressable==2 && r.disabled==1);
    /* Local APIC Address Override (type 5): its 64-bit address replaces the
     * header's, before or after the processor entries; the roster is the
     * same. A second override or a wrong length is a malformed table. */
    { static const StockSmpRoster none={0};
      const uint64_t over=UINT64_C(0x00000001fee00000);
      len=build(ids4,on4,4);
      uint8_t *m=mem+Madt, *e=m+len; memset(e,0,12); e[0]=5; e[1]=12; le32(e+4,(uint32_t)over); le32(e+8,(uint32_t)(over>>32));
      le32(m+4,len+12); fix(m,len+12,9);
      CHECK(stock_smp_roster(Base+Rsdp,map,0,&r)==StockMadtOk && r.lapic_address==over && r.count==4 && r.ids[3]==6);
      memcpy(e+12,e,12); le32(m+4,len+24); fix(m,len+24,9);
      CHECK(stock_smp_roster(Base+Rsdp,map,0,&r)==StockMadtEntry && !memcmp(&r,&none,sizeof r));
      memset(e+12,0,12); e[1]=16; le32(m+4,len+16); fix(m,len+16,9);
      CHECK(stock_smp_roster(Base+Rsdp,map,0,&r)==StockMadtEntry);
      /* The override in front of the processor entries. */
      len=build(ids4,on4,4); m=mem+Madt; memmove(m+44+12,m+44,len-44); e=m+44; memset(e,0,12); e[0]=5; e[1]=12;
      le32(e+4,(uint32_t)over); le32(e+8,(uint32_t)(over>>32)); le32(m+4,len+12); fix(m,len+12,9);
      CHECK(stock_smp_roster(Base+Rsdp,map,0,&r)==StockMadtOk && r.lapic_address==over && r.count==4 && r.ids[0]==0); }

    /* Wrong inputs: each has its own verdict and leaves the roster zeroed. */
    static const StockSmpRoster zero={0};
    len=build(ids4,on4,4); mem[Madt+50]^=1;
    CHECK(stock_smp_roster(Base+Rsdp,map,0,&r)==StockMadtChecksum && !memcmp(&r,&zero,sizeof r));
    len=build(ids4,on4,4); mem[Madt+44+1]=1; fix(mem+Madt,len,9);
    CHECK(stock_smp_roster(Base+Rsdp,map,0,&r)==StockMadtEntry && !memcmp(&r,&zero,sizeof r));
    len=build(ids4,on4,4); mem[Madt+len-10+1]=40; fix(mem+Madt,len,9);  /* last entry runs past the table */
    CHECK(stock_smp_roster(Base+Rsdp,map,0,&r)==StockMadtEntry);
    len=build(ids4,on4,4); mem[Madt+44+1]=12; fix(mem+Madt,len,9);      /* type 0 with a wrong length */
    CHECK(stock_smp_roster(Base+Rsdp,map,0,&r)==StockMadtEntry);
    const uint8_t dup[]={0,3,3};
    build(dup,on4,3); CHECK(stock_smp_roster(Base+Rsdp,map,0,&r)==StockMadtDuplicate && !r.count);
    const uint32_t off4[]={0,0,0,0};
    build(ids4,off4,4); CHECK(stock_smp_roster(Base+Rsdp,map,0,&r)==StockMadtEmpty);
    len=build(ids4,on4,4); le32(mem+Madt+4,len+8); CHECK(stock_smp_madt_parse(mem+Madt,len,&r)==StockMadtHeader);
    build(ids4,on4,4); CHECK(stock_smp_madt_parse(mem+Madt,40,&r)==StockMadtHeader && stock_smp_madt_parse(0,64,&r)==StockMadtHeader);
    build(ids4,on4,4); le32(mem+Madt+4,STOCK_SMP_ACPI_TABLE_MAX+1);
    CHECK(stock_smp_roster(Base+Rsdp,map,0,&r)==StockMadtHeader);
    build(ids4,on4,4); memcpy(mem+Madt,"HPET",4);
    CHECK(stock_smp_roster(Base+Rsdp,map,0,&r)==StockMadtAbsent && !strcmp(stock_smp_madt_name(StockMadtAbsent),"NO MADT"));
    build(ids4,on4,4); mem[Xsdt+40]^=0x10;
    CHECK(stock_smp_roster(Base+Rsdp,map,0,&r)==StockMadtNoXsdt);
    build(ids4,on4,4); le32(mem+Xsdt+4,36+12); fix(mem+Xsdt,48,9);       /* entry area not a multiple of 8 */
    CHECK(stock_smp_roster(Base+Rsdp,map,0,&r)==StockMadtNoXsdt);
    build(ids4,on4,4); le32(mem+Rsdp+24,0x1000); fix(mem+Rsdp,36,32);    /* XSDT outside mappable memory */
    refused=0; CHECK(stock_smp_roster(Base+Rsdp,map,0,&r)==StockMadtNoXsdt && refused==1);
    build(ids4,on4,4); mem[Rsdp+15]=0; fix(mem+Rsdp,20,8); fix(mem+Rsdp,36,32); /* ACPI 1.0 RSDP: no XSDT field */
    CHECK(stock_smp_roster(Base+Rsdp,map,0,&r)==StockMadtNoRsdp);
    build(ids4,on4,4); mem[Rsdp+33]^=1;                                  /* extended checksum */
    CHECK(stock_smp_roster(Base+Rsdp,map,0,&r)==StockMadtNoRsdp);
    build(ids4,on4,4); mem[Rsdp]='X';
    CHECK(stock_smp_roster(Base+Rsdp,map,0,&r)==StockMadtNoRsdp && stock_smp_roster(0,map,0,&r)==StockMadtNoRsdp);

    /* Guest MADT entries round-trip through the same parser. */
    uint8_t g[44+8*3+4]; memset(g,0xcc,sizeof g); memcpy(g,"APIC",4);
    CHECK(stock_smp_madt_emit_lapics(g+44,8*3-1,3)==0 && g[44]==0xcc);   /* does not fit: nothing written */
    CHECK(stock_smp_madt_emit_lapics(g+44,8*3,0)==0 && stock_smp_madt_emit_lapics(g+44,4096,256)==0);
    CHECK(stock_smp_madt_emit_lapics(g+44,8*3,3)==24 && g[44+24]==0xcc);
    le32(g+4,44+24); le32(g+36,0xfee00000u); le32(g+40,1); fix(g,44+24,9);
    CHECK(stock_smp_madt_parse(g,44+24,&r)==StockMadtOk && r.count==3 && r.ids[0]==0 && r.ids[1]==1 && r.ids[2]==2 &&
          g[44+8+2]==1 && g[44+16+3]==2);
    puts("stock SMP roster: RSDP/XSDT/MADT walk, enabled-only, overflow and x2APIC counted, LAPIC address override, 15 malformed inputs refused by name, guest LAPIC entries round-trip: PASS");
    return 0;
}
