/** @file Host control for the processor roster parsed from ACPI tables and
 * for the guest MADT processor entries. Synthetic tables in a fake physical
 * address space; no firmware table of this machine is read.
 *
 * Two forms of the roster are tested against each other: the bounded one the
 * bring-up uses (stock_smp_madt.h) and the two-pass one that replaces it
 * (stock_smp_roster.h). Every table of the bounded form's cases goes through
 * both, and so do generated tables with at most 8 enabled entries. */
#include <stdio.h>
#include <string.h>
#include "../../firmware/stock_smp_roster.h"
#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)

enum { Base=0x7ff00000, Rsdp=0, Xsdt=0x100, Fadt=0x200, Madt=0x300, Size=0x1000 };
#define BIG UINT64_C(0x90000000)
static uint8_t mem[Size]; static unsigned refused;
static uint8_t big[0x20000]; /* a second region, for tables larger than `mem` */
static const uint8_t *map(void *ctx, uint64_t pa, uint32_t len)
{
    (void)ctx;
    if (pa>=BIG && pa-BIG<=sizeof big && len<=sizeof big-(pa-BIG)) return big+(pa-BIG);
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
/* The fixture's four enabled processors, and its RSDP checksums after an edit. */
static const uint8_t ids4[]={0,2,4,6}; static const uint32_t on4[]={1,1,1,1};
static void rebuild(void) { build(ids4,on4,4); }
static void fix_rsdp(void) { fix(mem+Rsdp,20,8); fix(mem+Rsdp,36,32); }

/* Finish the MADT of `len` bytes whose entries stand in `big`. */
static void big_madt(uint32_t len)
{
    memset(big,0,44);
    memcpy(big,"APIC",4);
    le32(big+4,len);
    le32(big+36,0xfee00000u);
    le32(big+40,1);
    fix(big,len,9);
}
/* RSDP and XSDT of the fixture, leading to the MADT in `big`. */
static void walk_to_big(void)
{
    rebuild(); le32(mem+Xsdt+44,(uint32_t)BIG); fix(mem+Xsdt,52,9);
}
/* xorshift32 generator with a fixed seed for the generated tables. */
static uint32_t xorshift32(uint32_t *state)
{
    uint32_t x=*state;
    x^=x<<13; x^=x>>17; x^=x<<5;
    *state=x;
    return x;
}

/* The only allowed difference between the two forms is `overflow`, which the
 * two-pass form does not have: same ids in the same order, disabled and
 * unaddressable counts and local APIC address. */
static int same_roster(const StockSmpRoster *o, const StockSmpCensus *c, const uint32_t *ids)
{
    const uint32_t n=c->count<STOCK_SMP_MAX_CPUS ? c->count : STOCK_SMP_MAX_CPUS;
    if (o->count!=n || o->overflow!=c->count-n || o->disabled!=c->disabled || o->unaddressable!=c->unaddressable ||
        o->lapic_address!=c->lapic_address) return 0;
    for (uint32_t i=0;i<n;++i) if (o->ids[i]!=ids[i]) return 0;
    return 1;
}
static int census_zero(const StockSmpCensus *c)
{ return !c->count && !c->unaddressable && !c->disabled && !c->lapic_address; }

/* Parse level: one MADT image through both. */
static unsigned verdicts[StockMadtVerdictCount];
static int agree(const uint8_t *m, uint32_t len)
{
    StockSmpRoster o; StockSmpCensus c, again; uint32_t ids[255];
    const StockMadtVerdict a=stock_smp_madt_parse(m,len,&o), b=stock_smp_roster_scan(m,len,0,0,&c);
    if (a!=b) return 0;
    ++verdicts[a];
    if (a!=StockMadtOk) return census_zero(&c);
    return stock_smp_roster_scan(m,len,ids,c.count,&again)==StockMadtOk && again.count==c.count &&
           same_roster(&o,&c,ids);
}

/* Walk level: the whole way from the RSDP through both. */
static unsigned disagreements;
static StockMadtVerdict both_roster(uint64_t rsdp, StockSmpRoster *r)
{
    const StockMadtVerdict v=stock_smp_roster(rsdp,map,0,r);
    StockSmpCensus c; uint32_t ids[255];
    const StockMadtVerdict w=stock_smp_roster_count(rsdp,map,0,&c);
    int same=v==w;
    if (same && v==StockMadtOk) same=!stock_smp_roster_fill(rsdp,map,0,&c,ids,255) && same_roster(r,&c,ids);
    else if (same) same=census_zero(&c);
    disagreements+=!same;
    return v;
}
static StockMadtVerdict both_parse(const uint8_t *m, uint32_t len, StockSmpRoster *r)
{
    if (!agree(m,len)) ++disagreements;
    return stock_smp_madt_parse(m,len,r);
}
/* What the two-pass walk alone says, where the parse would hide it. */
static StockMadtVerdict walk(uint64_t rsdp)
{
    const uint8_t *m=0; uint32_t len=0;
    return stock_smp_roster_find(rsdp,map,0,&m,&len);
}
/* Both forms and the walk give `v` for the tables now in memory. */
static int refuses(StockMadtVerdict v)
{
    StockSmpRoster r;
    return both_roster(Base+Rsdp,&r)==v && walk(Base+Rsdp)==v;
}
static int accepts(void)
{
    StockSmpRoster r;
    return both_roster(Base+Rsdp,&r)==StockMadtOk && walk(Base+Rsdp)==StockMadtOk && r.count==4 && r.ids[3]==6;
}

/* One case per check of the walk, each with every other check satisfied. */
static int walk_checks(void)
{
    StockSmpRoster r;
    rebuild(); CHECK(accepts());
    /* RSDP: mapping, each signature byte, checksum of bytes 0-19, revision,
     * Length, extended checksum. */
    CHECK(both_roster(0,&r)==StockMadtNoRsdp && walk(0)==StockMadtNoRsdp);
    for (unsigned i=0;i<8;++i) { rebuild(); mem[Rsdp+i]^=0x20; fix_rsdp(); CHECK(refuses(StockMadtNoRsdp)); }
    rebuild(); mem[Rsdp+9]=1; fix(mem+Rsdp,36,32); CHECK(refuses(StockMadtNoRsdp));
    rebuild(); mem[Rsdp+15]=1; fix_rsdp(); CHECK(refuses(StockMadtNoRsdp));
    rebuild(); mem[Rsdp+15]=3; fix_rsdp(); CHECK(accepts()); /* larger revisions are compatible */
    rebuild(); le32(mem+Rsdp+20,35); fix_rsdp(); CHECK(refuses(StockMadtNoRsdp));
    rebuild(); mem[Rsdp+33]^=1; CHECK(refuses(StockMadtNoRsdp));
    /* Today's behaviour for a Length above 36, pinned until stage 2 decides:
     * 36 bytes are summed, not Length. A valid 40-byte RSDP is refused, and a
     * damaged tail behind a valid first 36 bytes is not noticed. ACPI 6.6
     * Table 5.3 says the extended checksum covers the entire table. */
    rebuild(); le32(mem+Rsdp+20,40); mem[Rsdp+36]=1; fix(mem+Rsdp,40,32); CHECK(refuses(StockMadtNoRsdp));
    rebuild(); le32(mem+Rsdp+20,40); fix_rsdp(); mem[Rsdp+36]=1; CHECK(accepts());

    /* XSDT: mapping, each signature byte, the two length limits, the entry
     * size, mapping of the whole table, checksum. */
    rebuild(); le32(mem+Rsdp+24,0x1000); fix_rsdp(); CHECK(refuses(StockMadtNoXsdt));
    for (unsigned i=0;i<4;++i) { rebuild(); mem[Xsdt+i]^=0x20; fix(mem+Xsdt,52,9); CHECK(refuses(StockMadtNoXsdt)); }
    rebuild(); le32(mem+Xsdt+4,28); fix(mem+Xsdt,28,9); CHECK(refuses(StockMadtNoXsdt));
    for (unsigned over=0;over<2;++over) { /* the largest length taken, and the next one */
        const uint32_t xlen=36+8*(8187+over);
        CHECK((xlen<=STOCK_SMP_ACPI_TABLE_MAX)==!over);
        rebuild(); memset(big,0,xlen); memcpy(big,"XSDT",4); le32(big+4,xlen); le32(big+36,Base+Madt); fix(big,xlen,9);
        le32(mem+Rsdp+24,(uint32_t)BIG); fix_rsdp();
        CHECK(over ? refuses(StockMadtNoXsdt) : accepts());
    }
    rebuild(); le32(mem+Xsdt+4,36+12); fix(mem+Xsdt,48,9); CHECK(refuses(StockMadtNoXsdt));
    rebuild(); memcpy(mem+Size-36,"XSDT",4); le32(mem+Size-32,44); le32(mem+Rsdp+24,Base+Size-36); fix_rsdp();
    CHECK(refuses(StockMadtNoXsdt));
    rebuild(); mem[Xsdt+40]^=0x10; CHECK(refuses(StockMadtNoXsdt));

    /* The entries: one that cannot be mapped and one that is nearly "APIC"
     * are passed over. */
    rebuild(); le32(mem+Xsdt+36,0x1000); fix(mem+Xsdt,52,9); CHECK(accepts());
    for (unsigned i=0;i<4;++i) { rebuild(); memcpy(mem+Fadt,"APIC",4); mem[Fadt+i]^=0x20; fix(mem+Fadt,36,9); CHECK(accepts()); }
    rebuild(); memcpy(mem+Madt,"HPET",4); CHECK(refuses(StockMadtAbsent));

    /* Two tables with signature "APIC": the first listed one is taken. */
    rebuild();
    { const uint32_t len=44+lapic(big+44,9,1); big_madt(len); }
    le32(mem+Xsdt+36,Base+Madt); le32(mem+Xsdt+44,(uint32_t)BIG); fix(mem+Xsdt,52,9);
    CHECK(accepts());
    le32(mem+Xsdt+36,(uint32_t)BIG); le32(mem+Xsdt+44,Base+Madt); fix(mem+Xsdt,52,9);
    CHECK(both_roster(Base+Rsdp,&r)==StockMadtOk && r.count==1 && r.ids[0]==9);

    /* MADT: the two length limits and mapping of the whole table. Checksum,
     * signature of the image and entries are the parse's. */
    rebuild(); le32(mem+Madt+4,43); CHECK(refuses(StockMadtHeader));
    walk_to_big(); memcpy(big,"APIC",4); le32(big+4,STOCK_SMP_ACPI_TABLE_MAX+4); CHECK(refuses(StockMadtHeader));
    rebuild(); memcpy(mem+Size-44,"APIC",4); le32(mem+Size-40,100); le32(mem+Xsdt+44,Base+Size-44); fix(mem+Xsdt,52,9);
    CHECK(refuses(StockMadtHeader));
    CHECK(!disagreements);
    return 0;
}

/* The two passes beyond the old bound of 8, and their refusals. */
static int two_passes(void)
{
    static uint32_t ids[300];
    StockSmpCensus c;
    const char *refusal;
    uint32_t len;

    /* Case A: 300 enabled entries; first the 45 unaddressable x2APIC ids,
     * then 255 type 0 entries with distinct ids. */
    len=44;
    for (uint32_t i=255;i<300;++i) len+=x2apic(big+len,i,1);
    for (uint32_t i=0;i<255;++i) len+=lapic(big+len,(uint8_t)((i*7)%255),1);
    big_madt(len); walk_to_big();
    CHECK(stock_smp_roster_count(Base+Rsdp,map,0,&c)==StockMadtOk && c.count==255 && c.unaddressable==45 &&
          !c.disabled && c.lapic_address==0xfee00000u && c.count+c.unaddressable+c.disabled==300);
    for (uint32_t i=0;i<300;++i) ids[i]=0xAAAAAAAAu;
    CHECK(!stock_smp_roster_fill(Base+Rsdp,map,0,&c,ids,c.count));
    for (uint32_t i=0;i<255;++i) CHECK(ids[i]==(i*7)%255);
    CHECK(ids[255]==0xAAAAAAAAu);

    /* Case B: storage too small; then the tables change between the passes.
     * Every refusal leaves the output zeroed. */
    const uint32_t room=c.count-1;
    for (uint32_t i=0;i<300;++i) ids[i]=0xAAAAAAAAu;
    refusal=stock_smp_roster_fill(Base+Rsdp,map,0,&c,ids,room);
    CHECK(refusal && !strcmp(refusal,"MADT ROOM"));
    for (uint32_t i=0;i<room;++i) CHECK(ids[i]==0);
    CHECK(ids[room]==0xAAAAAAAAu);
    big[44+45*16+4]=0; /* one processor now disabled */
    fix(big,len,9);
    for (uint32_t i=0;i<300;++i) ids[i]=0xAAAAAAAAu;
    refusal=stock_smp_roster_fill(Base+Rsdp,map,0,&c,ids,300);
    CHECK(refusal && !strcmp(refusal,"MADT CHANGED"));
    for (uint32_t i=0;i<300;++i) CHECK(ids[i]==0);
    /* The count as before, the local APIC address moved. */
    big[44+45*16+4]=1;
    le32(big+36,0xfee01000u); fix(big,len,9);
    for (uint32_t i=0;i<300;++i) ids[i]=0xAAAAAAAAu;
    refusal=stock_smp_roster_fill(Base+Rsdp,map,0,&c,ids,300);
    CHECK(refusal && !strcmp(refusal,"MADT CHANGED"));
    for (uint32_t i=0;i<300;++i) CHECK(ids[i]==0);
    le32(big+36,0xfee00000u); fix(big,len,9);
    CHECK(!stock_smp_roster_fill(Base+Rsdp,map,0,&c,ids,300));
    /* One processor more than pass 1 counted. */
    { StockSmpCensus fewer;
      big[44+45*16+4]=0; fix(big,len,9);
      CHECK(stock_smp_roster_count(Base+Rsdp,map,0,&fewer)==StockMadtOk && fewer.count==254);
      big[44+45*16+4]=1; fix(big,len,9);
      for (uint32_t i=0;i<300;++i) ids[i]=0xAAAAAAAAu;
      refusal=stock_smp_roster_fill(Base+Rsdp,map,0,&fewer,ids,300);
      CHECK(refusal && !strcmp(refusal,"MADT CHANGED"));
      for (uint32_t i=0;i<300;++i) CHECK(ids[i]==0); }
    big[10]^=1;
    for (uint32_t i=0;i<300;++i) ids[i]=0xAAAAAAAAu;
    refusal=stock_smp_roster_fill(Base+Rsdp,map,0,&c,ids,300);
    CHECK(refusal && !strcmp(refusal,"MADT CHECKSUM"));
    for (uint32_t i=0;i<300;++i) CHECK(ids[i]==0);
    mem[Rsdp]='X';
    for (uint32_t i=0;i<300;++i) ids[i]=0xAAAAAAAAu;
    refusal=stock_smp_roster_fill(Base+Rsdp,map,0,&c,ids,300);
    CHECK(refusal && !strcmp(refusal,"NO RSDP"));
    for (uint32_t i=0;i<300;++i) CHECK(ids[i]==0);

    /* Case C: more than 45 disabled. */
    uint32_t below=0, above=0;
    len=44;
    for (uint32_t i=0;i<300;++i) {
        const uint32_t flags=(i%4)?1u:0u;
        if (flags) { if (i<255) ++below; else ++above; }
        if (i<255) len+=lapic(big+len,(uint8_t)i,flags);
        else len+=x2apic(big+len,i,flags);
    }
    big_madt(len); walk_to_big();
    CHECK(stock_smp_roster_count(Base+Rsdp,map,0,&c)==StockMadtOk && c.disabled==75 &&
          c.count==below && c.unaddressable==above && c.count+c.unaddressable+c.disabled==300);
    for (uint32_t i=0;i<300;++i) ids[i]=0xAAAAAAAAu;
    CHECK(!stock_smp_roster_fill(Base+Rsdp,map,0,&c,ids,c.count));
    uint32_t j=0;
    for (uint32_t i=0;i<255;++i) if (i%4) CHECK(ids[j++]==i);
    CHECK(j==below && ids[c.count]==0xAAAAAAAAu);

    /* Case D: duplicate past the eighth entry. The bounded parse compares
     * with the ids it stored only, so it misses a duplicate among the rest and
     * reports overflow; the two passes check every enabled addressable id.
     * This is the one difference besides overflow, and only above 8. */
    len=44;
    for (uint32_t i=0;i<12;++i) len+=lapic(big+len,(uint8_t)i,1);
    len+=lapic(big+len,10,1);
    big_madt(len);
    StockSmpRoster old;
    CHECK(stock_smp_roster_scan(big,len,0,0,&c)==StockMadtDuplicate && census_zero(&c));
    CHECK(stock_smp_madt_parse(big,len,&old)==StockMadtOk && old.count==STOCK_SMP_MAX_CPUS && old.overflow==5);

    /* Image checks the walk never lets through, so only a direct parse sees
     * them: each byte of the signature, a table shorter than its header with
     * a matching length field and checksum, and an entry of length 1 that a
     * walker without the minimum would step over. */
    for (uint32_t i=0;i<4;++i) {
        len=44+lapic(big+44,0,1);
        big_madt(len); big[i]^=0x20; fix(big,len,9);
        CHECK(agree(big,len) && stock_smp_roster_scan(big,len,0,0,&c)==StockMadtHeader);
    }
    big_madt(40);
    CHECK(agree(big,40) && stock_smp_roster_scan(big,40,0,0,&c)==StockMadtHeader);
    len=44+lapic(big+44,0,1);
    { static const uint8_t short_entry[8]={3,1,7,0,0,0,0,0}; memcpy(big+len,short_entry,8); len+=8; }
    big_madt(len);
    CHECK(agree(big,len) && stock_smp_roster_scan(big,len,0,0,&c)==StockMadtEntry);

    /* Case E: above 8 only overflow differs. */
    for (uint32_t n=9;n<=255;++n) {
        len=44;
        for (uint32_t i=0;i<n;++i)
            len+=i%3==0 ? x2apic(big+len,i,1) : lapic(big+len,(uint8_t)i,1);
        big_madt(len);
        CHECK(agree(big,len));
    }
    return 0;
}

/* Case F: generated tables with at most 8 enabled entries. */
static int generated(void)
{
    uint32_t rng=0x12345678u;
    memset(verdicts,0,sizeof verdicts);
    for (uint32_t t=0;t<100000;++t) {
        const uint32_t n=xorshift32(&rng)%15u;
        uint32_t len=44, enabled=0;
        for (uint32_t k=0;k<n;++k) {
            const uint32_t kind=xorshift32(&rng)%5u;
            if (kind==0 || kind==1) {
                const uint32_t pick=xorshift32(&rng)%100u;
                uint32_t id;
                if (kind==0) {
                    if (pick<90u) id=xorshift32(&rng)%12u;
                    else if (pick<95u) id=254u;
                    else id=255u;
                } else {
                    if (pick<85u) id=xorshift32(&rng)%12u;
                    else if (pick<90u) id=254u;
                    else if (pick<95u) id=255u;
                    else if (pick<98u) id=256u;
                    else id=1000u;
                }
                const uint32_t want=xorshift32(&rng)&1u;
                const uint32_t flags=enabled<8u ? want : 0u;
                if (flags) ++enabled;
                if (kind==0) len+=lapic(big+len,(uint8_t)id,flags);
                else len+=x2apic(big+len,id,flags);
            } else if (kind==2) {
                uint8_t *p=big+len; memset(p,0,12); p[0]=1; p[1]=12; len+=12;
            } else if (kind==3) {
                uint8_t *p=big+len; memset(p,0,10); p[0]=2; p[1]=10; len+=10;
            } else {
                uint8_t *p=big+len; memset(p,0,12); p[0]=5; p[1]=12;
                le32(p+4,xorshift32(&rng)); le32(p+8,0); len+=12;
            }
        }
        big_madt(len);
        /* One in eight tables: corrupt one byte >= 36; half are re-fixed. */
        if ((t&7u)==0) {
            const uint32_t at=36u+xorshift32(&rng)%(len-36u);
            big[at]=(uint8_t)xorshift32(&rng);
            if (xorshift32(&rng)&1u) fix(big,len,9);
        }
        /* One in sixteen tables: pass a wrong length. */
        uint32_t passed=len;
        if ((t&15u)==0) passed=(xorshift32(&rng)&1u)?40u:len+1u;
        CHECK(agree(big,passed));
    }
    CHECK(verdicts[StockMadtOk]>10000 && verdicts[StockMadtEntry]>100 &&
          verdicts[StockMadtDuplicate]>100 && verdicts[StockMadtEmpty]>100 &&
          verdicts[StockMadtChecksum]>100 && verdicts[StockMadtHeader]>100);
    return 0;
}

int main(void)
{
    StockSmpRoster r; memset(&r,0xa5,sizeof r);
    /* Bench-like machine: four enabled processors, ids not assumed contiguous. */
    uint32_t len=build(ids4,on4,4);
    CHECK(both_roster(Base+Rsdp,&r)==StockMadtOk && r.count==4 && r.ids[0]==0 && r.ids[1]==2 &&
          r.ids[2]==4 && r.ids[3]==6 && !r.overflow && !r.disabled && !r.unaddressable && r.lapic_address==0xfee00000u);
    /* One processor, and a disabled/hot-pluggable entry that must not be started. */
    const uint8_t ids2[]={0,1}; const uint32_t f2[]={1,2};
    build(ids2,f2,2);
    CHECK(both_roster(Base+Rsdp,&r)==StockMadtOk && r.count==1 && r.ids[0]==0 && r.disabled==1);
    /* More processors than the list holds: counted, not silently dropped. */
    uint8_t ids12[12]; uint32_t on12[12]; for (unsigned i=0;i<12;++i) { ids12[i]=(uint8_t)(i*3); on12[i]=1; }
    build(ids12,on12,12);
    CHECK(both_roster(Base+Rsdp,&r)==StockMadtOk && r.count==STOCK_SMP_MAX_CPUS && r.overflow==12-STOCK_SMP_MAX_CPUS &&
          r.ids[STOCK_SMP_MAX_CPUS-1]==(STOCK_SMP_MAX_CPUS-1)*3);
    /* x2APIC entries: small ids join the roster, ids above 254 and FFh are counted apart. */
    len=build(ids2,on4,2);
    { uint8_t *m=mem+Madt; len+=x2apic(m+len,7,1); len+=x2apic(m+len,0x100,1); len+=lapic(m+len,0xff,1); len+=x2apic(m+len,9,0);
      le32(m+4,len); fix(m,len,9); }
    CHECK(both_roster(Base+Rsdp,&r)==StockMadtOk && r.count==3 && r.ids[2]==7 && r.unaddressable==2 && r.disabled==1);
    /* Local APIC Address Override (type 5): its 64-bit address replaces the
     * header's, before or after the processor entries; the roster is the
     * same. A second override or a wrong length is a malformed table. */
    { static const StockSmpRoster none={0};
      const uint64_t over=UINT64_C(0x00000001fee00000);
      len=build(ids4,on4,4);
      uint8_t *m=mem+Madt, *e=m+len; memset(e,0,12); e[0]=5; e[1]=12; le32(e+4,(uint32_t)over); le32(e+8,(uint32_t)(over>>32));
      le32(m+4,len+12); fix(m,len+12,9);
      CHECK(both_roster(Base+Rsdp,&r)==StockMadtOk && r.lapic_address==over && r.count==4 && r.ids[3]==6);
      memcpy(e+12,e,12); le32(m+4,len+24); fix(m,len+24,9);
      CHECK(both_roster(Base+Rsdp,&r)==StockMadtEntry && !memcmp(&r,&none,sizeof r));
      memset(e+12,0,12); e[1]=16; le32(m+4,len+16); fix(m,len+16,9);
      CHECK(both_roster(Base+Rsdp,&r)==StockMadtEntry);
      /* The override in front of the processor entries. */
      len=build(ids4,on4,4); m=mem+Madt; memmove(m+44+12,m+44,len-44); e=m+44; memset(e,0,12); e[0]=5; e[1]=12;
      le32(e+4,(uint32_t)over); le32(e+8,(uint32_t)(over>>32)); le32(m+4,len+12); fix(m,len+12,9);
      CHECK(both_roster(Base+Rsdp,&r)==StockMadtOk && r.lapic_address==over && r.count==4 && r.ids[0]==0); }

    /* Wrong inputs: each has its own verdict and leaves the roster zeroed. */
    static const StockSmpRoster zero={0};
    len=build(ids4,on4,4); mem[Madt+50]^=1;
    CHECK(both_roster(Base+Rsdp,&r)==StockMadtChecksum && !memcmp(&r,&zero,sizeof r));
    len=build(ids4,on4,4); mem[Madt+44+1]=1; fix(mem+Madt,len,9);
    CHECK(both_roster(Base+Rsdp,&r)==StockMadtEntry && !memcmp(&r,&zero,sizeof r));
    len=build(ids4,on4,4); mem[Madt+len-10+1]=40; fix(mem+Madt,len,9);  /* last entry runs past the table */
    CHECK(both_roster(Base+Rsdp,&r)==StockMadtEntry);
    len=build(ids4,on4,4); mem[Madt+44+1]=12; fix(mem+Madt,len,9);      /* type 0 with a wrong length */
    CHECK(both_roster(Base+Rsdp,&r)==StockMadtEntry);
    const uint8_t dup[]={0,3,3};
    build(dup,on4,3); CHECK(both_roster(Base+Rsdp,&r)==StockMadtDuplicate && !r.count);
    const uint32_t off4[]={0,0,0,0};
    build(ids4,off4,4); CHECK(both_roster(Base+Rsdp,&r)==StockMadtEmpty);
    len=build(ids4,on4,4); le32(mem+Madt+4,len+8); CHECK(both_parse(mem+Madt,len,&r)==StockMadtHeader);
    build(ids4,on4,4); CHECK(both_parse(mem+Madt,40,&r)==StockMadtHeader && both_parse(0,64,&r)==StockMadtHeader);
    build(ids4,on4,4); le32(mem+Madt+4,STOCK_SMP_ACPI_TABLE_MAX+1);
    CHECK(both_roster(Base+Rsdp,&r)==StockMadtHeader);
    build(ids4,on4,4); memcpy(mem+Madt,"HPET",4);
    CHECK(both_roster(Base+Rsdp,&r)==StockMadtAbsent && !strcmp(stock_smp_madt_name(StockMadtAbsent),"NO MADT"));
    build(ids4,on4,4); mem[Xsdt+40]^=0x10;
    CHECK(both_roster(Base+Rsdp,&r)==StockMadtNoXsdt);
    build(ids4,on4,4); le32(mem+Xsdt+4,36+12); fix(mem+Xsdt,48,9);       /* entry area not a multiple of 8 */
    CHECK(both_roster(Base+Rsdp,&r)==StockMadtNoXsdt);
    build(ids4,on4,4); le32(mem+Rsdp+24,0x1000); fix(mem+Rsdp,36,32);    /* XSDT outside mappable memory */
    refused=0; CHECK(stock_smp_roster(Base+Rsdp,map,0,&r)==StockMadtNoXsdt && refused==1);
    CHECK(both_roster(Base+Rsdp,&r)==StockMadtNoXsdt);
    build(ids4,on4,4); mem[Rsdp+15]=0; fix(mem+Rsdp,20,8); fix(mem+Rsdp,36,32); /* ACPI 1.0 RSDP: no XSDT field */
    CHECK(both_roster(Base+Rsdp,&r)==StockMadtNoRsdp);
    build(ids4,on4,4); mem[Rsdp+33]^=1;                                  /* extended checksum */
    CHECK(both_roster(Base+Rsdp,&r)==StockMadtNoRsdp);
    build(ids4,on4,4); mem[Rsdp]='X';
    CHECK(both_roster(Base+Rsdp,&r)==StockMadtNoRsdp && both_roster(0,&r)==StockMadtNoRsdp);

    /* Guest MADT entries round-trip through the same parser. */
    uint8_t g[44+8*3+4]; memset(g,0xcc,sizeof g); memcpy(g,"APIC",4);
    CHECK(stock_smp_madt_emit_lapics(g+44,8*3-1,3)==0 && g[44]==0xcc);   /* does not fit: nothing written */
    CHECK(stock_smp_madt_emit_lapics(g+44,8*3,0)==0 && stock_smp_madt_emit_lapics(g+44,4096,256)==0);
    CHECK(stock_smp_madt_emit_lapics(g+44,8*3,3)==24 && g[44+24]==0xcc);
    le32(g+4,44+24); le32(g+36,0xfee00000u); le32(g+40,1); fix(g,44+24,9);
    CHECK(both_parse(g,44+24,&r)==StockMadtOk && r.count==3 && r.ids[0]==0 && r.ids[1]==1 && r.ids[2]==2 &&
          g[44+8+2]==1 && g[44+16+3]==2);

    if (walk_checks() || two_passes() || generated()) return 1;
    CHECK(!disagreements);
    puts("stock SMP roster: RSDP/XSDT/MADT walk, enabled-only, overflow and x2APIC counted, LAPIC address override, "
         "15 malformed inputs refused by name, guest LAPIC entries round-trip, two-pass roster of 300 entries "
         "(255 stored, 45 unaddressable), each walk check alone, old and new form agree: PASS");
    return 0;
}
