/** @file Host check of the nested map (firmware/ip_map.h). The header runs as it
 * is; the machines under it are played here: CPUID words and the MSRs that decide
 * memory types, with RdMem and WrMem hidden as SYSCFG says.
 *
 * What is expected comes from the manual's tables, written down here again, and
 * from nothing in the header: label() gives what the processor does with one 4 KiB
 * page, look() cuts the address space where that can change, and walk() reads the
 * finished tables as the processor would and holds every entry against it. scan()
 * holds look() itself against label() for every page of a machine.
 * Pages: APM volumes 1-5 PDF, 24593 Rev. 3.46; PPR 57896 Rev. 3.00, Family 1Ah Model
 * 44h B0 only.
 *
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_map_test.c
 * One machine (48 bits without 1 GiB leaves) takes 1 GiB of memory. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#define HV_NPT_HOST_TYPES 1
#include "../../firmware/stock_npt_plan.h"
/* Counts how often ip_map.h asks for the type of an address. */
static uint64_t lookups;
#define stock_mtrr_type(m,pa) (++lookups,stock_mtrr_type(m,pa))
#include "../../firmware/ip_map.h"
#undef stock_mtrr_type

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)
#define OK(call) CHECK(!(call))
#define KIB 0x400ull
#define MIB 0x100000ull
#define GIB 0x40000000ull
#define TIB 0x10000000000ull
enum { UC=0, WC=1, WT=4, WP=5, WB=6 };

static int is(const char *why, const char *name) { return why && !strcmp(why,name); }

/* ---- the machine ---- */
typedef struct {
    uint32_t edx1, eax8, ebx1f;
    uint64_t pat, cap, def, syscfg, top, top2, iorr[4], smm[2], var[64], fix[11];
} Machine;

/* Table 7-7, pp. 684-685: register, first address, bytes of each of its eight fields. */
static const struct { uint32_t msr, start, bytes; } fixed_range[11]={
    {0x250,0x00000,0x10000},{0x258,0x80000,0x4000},{0x259,0xa0000,0x4000},{0x268,0xc0000,0x1000},
    {0x269,0xc8000,0x1000},{0x26a,0xd0000,0x1000},{0x26b,0xd8000,0x1000},{0x26c,0xe0000,0x1000},
    {0x26d,0xe8000,0x1000},{0x26e,0xf0000,0x1000},{0x26f,0xf8000,0x1000}};
#define RD_WR_MEM 0x1818181818181818ull

/* Table A-3, pp. 1229-1230; NULL: no such register, RDMSR faults. */
static uint64_t *reg(Machine *m, uint32_t msr)
{
    switch (msr) {
    case 0xfe: return &m->cap;
    case 0x2ff: return &m->def;
    case 0xc0010010: return &m->syscfg;
    case 0xc0010016: case 0xc0010017: case 0xc0010018: case 0xc0010019: return &m->iorr[msr-0xc0010016];
    case 0xc001001a: return &m->top;
    case 0xc001001d: return &m->top2;
    case 0xc0010112: case 0xc0010113: return &m->smm[msr-0xc0010112];
    }
    for (unsigned i=0;i<11;++i) if (fixed_range[i].msr==msr) return m->cap>>8&1 ? &m->fix[i] : NULL;
    return msr>=0x200 && msr<0x200+2*(m->cap&0xff) ? &m->var[msr-0x200] : NULL;
}
static int is_fixed(uint32_t msr) { return msr>=0x250 && msr<=0x26f; }
/* p. 697: without MtrrFixDramModEn RdMem and WrMem read as 0 and are not written. */
static uint64_t rdmsr(Machine *m, uint32_t msr)
{
    const uint64_t value=*reg(m,msr);
    return is_fixed(msr) && !(m->syscfg>>19&1) ? value&~RD_WR_MEM : value;
}
static void wrmsr(Machine *m, uint32_t msr, uint64_t value)
{
    uint64_t *at=reg(m,msr);
    *at=is_fixed(msr) && !(m->syscfg>>19&1) ? (value&~RD_WR_MEM)|(*at&RD_WR_MEM) : value;
}

/* seen: type and destination of an access outside SMM, as one number. all: also
 * which registers have a say, so that the test knows where a cut has a reason. */
typedef struct { uint64_t seen, all; } Label;

static int in_range(uint64_t pa, uint64_t base, uint64_t mask, uint64_t field)
{
    return ((mask&field)&base)==((mask&field)&pa); /* pseudo-code of p. 687 */
}
/* Bits 22:0 of TOP_MEM and TOP_MEM2 are ignored (p. 701), of SMM_MASK bits 16:2 are no mask (p. 797). */
static uint64_t top_of(uint64_t value) { return value&0x000fffffff800000ull; }
static uint64_t field_of(const Machine *m)
{
    return ((1ull<<(m->eax8&0xff))-1)&~0xfffull;
}
static Label label(const Machine *m, uint64_t pa)
{
    enum { Undefined=15, Unsaid=9 };
    const uint64_t field=field_of(m);
    const int enabled=m->def>>11&1, fixed=m->def>>10&1 && m->cap>>8&1;
    const int var_dram=m->syscfg>>20&1, tom2=m->syscfg>>21&1, force_wb=m->syscfg>>22&1;
    uint64_t type, to=0, set=0, all=0;
    unsigned byte=0;
    if (pa<MIB) for (unsigned i=0;i<11;++i)
        if (pa>=fixed_range[i].start && pa<fixed_range[i].start+8ull*fixed_range[i].bytes)
            byte=(unsigned)(m->fix[i]>>8*((pa-fixed_range[i].start)/fixed_range[i].bytes))&0xff;
    /* Memory type, pp. 688-691 and 525. */
    if (!enabled) type=UC;
    else if (pa<MIB && fixed) {
        type=byte&7;
        if (m->syscfg>>19&1) all|=(uint64_t)(byte>>3&3)<<50; /* not hidden, so the header sees it */
    } else {
        unsigned kinds=0;
        for (unsigned i=0;i<(m->cap&0xff);++i)
            if (m->var[2*i+1]>>11&1 && in_range(pa,m->var[2*i],m->var[2*i+1],field)) {
                set|=1ull<<i; kinds|=1u<<(m->var[2*i]&7);
            }
        if (!kinds) type=force_wb && pa>=4*GIB && pa<top_of(m->top2) ? (tom2 ? WB : Unsaid) : m->def&7;
        else if (kinds&1u<<UC) type=UC;
        else if (kinds==(1u<<WT|1u<<WB)) type=WT;
        else if (kinds&(kinds-1)) type=Undefined;
        else for (type=0;!(kinds>>type&1);) ++type;
        if (type!=Undefined) set=0;
    }
    /* Destination, pp. 696-702: 3 memory, 0 I/O, 1 and 2 only one direction. */
    if (pa<MIB) to=m->syscfg>>18&1 ? byte>>3&3 : 0;
    else if (pa<4*GIB) to=var_dram && pa<top_of(m->top) ? 3 : 0;
    else to=tom2 && pa<top_of(m->top2) ? 3 : 0;
    all|=type|to<<4|set<<8;
    if (pa>=4*GIB && tom2 && pa<top_of(m->top2)) all|=1ull<<44;
    for (unsigned i=0,in=0;i<2;++i)
        if (var_dram && m->iorr[2*i+1]>>11&1 && in_range(pa,m->iorr[2*i],m->iorr[2*i+1],field)) {
            to=in ? 4 : m->iorr[2*i]>>3&3; /* two IORRs: implementation dependent, p. 700 */
            in=1; all|=1ull<<(40+i);
        }
    /* TSeg and ASeg come before the MTRRs, PPR pp. 40, 214-215: I/O, UC or WC. */
    if (m->smm[1]>>1&1 && in_range(pa,m->smm[0],m->smm[1]&~0x1ffffull,field)) {
        type=m->smm[1]>>5&1 ? WC : UC; to=set=0; all|=1ull<<42;
    } else if (m->smm[1]&1 && pa>=0xa0000 && pa<0xc0000) {
        type=m->smm[1]>>4&1 ? WC : UC; to=set=0; all|=1ull<<43;
    }
    return (Label){type|to<<4|set<<8,all};
}

/* A processor: its machine, and its address space cut wherever a label can change. */
enum { CutsMost=1<<15 };
typedef struct {
    Machine m;
    int rough;    /* a mask with holes below bit 30: the header may cut more than it must */
    unsigned n, last;
    uint64_t at[CutsMost];
    Label is[CutsMost];
} Cpu;
static Cpu cpu_a, cpu_b;

static int by_value(const void *a, const void *b)
{
    const uint64_t x=*(const uint64_t *)a, y=*(const uint64_t *)b;
    return x<y ? -1 : x>y;
}
static void cut(Cpu *p, uint64_t at)
{
    if (at>=1ull<<52) return;
    if (p->n==CutsMost) { fputs("too many cuts for the test\n",stderr); exit(1); }
    p->at[p->n++]=at;
}
static void cut_range(Cpu *p, uint64_t base, uint64_t mask)
{
    const uint64_t field=field_of(&p->m);
    mask&=field;
    if (!mask) return;
    const uint64_t least=mask&(0-mask), open=field&~mask&~(least-1);
    if (open&(GIB-1)) p->rough=1;
    for (uint64_t piece=0;;) { /* every combination of the address bits that the mask leaves open */
        cut(p,(base&mask)|piece); cut(p,((base&mask)|piece)+least);
        piece=(piece-open)&open;
        if (!piece) break;
    }
}
static void look(Cpu *p)
{
    unsigned n=0;
    p->n=0; p->last=0; p->rough=0;
    for (uint64_t at=0;at<=MIB;at+=4*KIB) cut(p,at);
    cut(p,4*GIB); cut(p,top_of(p->m.top)); cut(p,top_of(p->m.top2));
    for (unsigned i=0;i<(p->m.cap&0xff);++i)
        if (p->m.var[2*i+1]>>11&1) cut_range(p,p->m.var[2*i],p->m.var[2*i+1]);
    for (unsigned i=0;i<2;++i) if (p->m.iorr[2*i+1]>>11&1) cut_range(p,p->m.iorr[2*i],p->m.iorr[2*i+1]);
    if (p->m.smm[1]>>1&1) cut_range(p,p->m.smm[0],p->m.smm[1]&~0x1ffffull);
    qsort(p->at,p->n,sizeof p->at[0],by_value);
    for (unsigned i=0;i<p->n;++i) if (!n || p->at[i]!=p->at[n-1]) p->at[n++]=p->at[i];
    p->n=n;
    for (unsigned i=0;i<n;++i) p->is[i]=label(&p->m,p->at[i]);
}
static unsigned piece_of(Cpu *p, uint64_t pa)
{
    if (p->at[p->last]<=pa && (p->last+1==p->n || pa<p->at[p->last+1])) return p->last;
    unsigned low=0, high=p->n;
    while (high-low>1) { const unsigned mid=(low+high)/2; if (p->at[mid]<=pa) low=mid; else high=mid; }
    return p->last=low;
}
static int uniform(Cpu *p, uint64_t pa, uint64_t bytes, int all)
{
    const unsigned first=piece_of(p,pa);
    for (unsigned i=first+1;i<p->n && p->at[i]<pa+bytes;++i)
        if (all ? p->is[i].all!=p->is[first].all : p->is[i].seen!=p->is[first].seen) return 0;
    return 1;
}
/* look() against label(), page by page, over the whole address space. */
static int scan(Cpu *p)
{
    unsigned i=0;
    for (uint64_t pa=0;pa<1ull<<(p->m.eax8&0xff);pa+=4*KIB) {
        while (i+1<p->n && p->at[i+1]<=pa) ++i;
        const Label l=label(&p->m,pa);
        CHECK(l.seen==p->is[i].seen && l.all==p->is[i].all);
    }
    return 0;
}

/* ---- the finished map ---- */
static struct {
    IpMap map;
    IpMapCpu cpu;               /* what the header was told */
    IpMapHidden hidden[4];
    unsigned hiddens, phys;
    uint64_t reach;
    int page1g;
    uint32_t pages;
    uint64_t *mem;              /* the table pages; memory for `room` of them */
    unsigned char *met;
    size_t room;
    struct { uint64_t at; unsigned rights; } trap[64];
    unsigned traps;
    Cpu *cpus[2];               /* the map has to suit all of them */
    unsigned n;
    int exact;                  /* leaves have to be the largest that are allowed for cpus[0] */
    uint32_t tables;
    uint64_t leaves[3], absent;
} w;

static int overlap(uint64_t a, uint64_t a_bytes, uint64_t b, uint64_t b_bytes)
{
    return a<b ? b-a<a_bytes : a-b<b_bytes;
}
/* Where one page has to lead. */
static uint64_t target(uint64_t gpa)
{
    for (unsigned i=0;i<w.hiddens;++i)
        if (gpa>=w.hidden[i].start && gpa-w.hidden[i].start<w.hidden[i].bytes)
            return w.hidden[i].shown+(gpa-w.hidden[i].start);
    return gpa;
}
static int leaf_allowed(uint64_t gpa, unsigned shift)
{
    const uint64_t size=1ull<<shift;
    if (shift==39 || (shift==30 && !w.page1g) || (!gpa && w.cpus[0]->m.syscfg>>18&1)) return 0;
    for (unsigned i=0;i<w.hiddens;++i)
        if (overlap(gpa,size,w.hidden[i].start,w.hidden[i].bytes) &&
            (gpa<w.hidden[i].start || gpa+size>w.hidden[i].start+w.hidden[i].bytes)) return 0;
    return !(target(gpa)&(size-1)) && uniform(w.cpus[0],target(gpa),size,1);
}

/* Figures 5-29, 5-33 and 5-34, pp. 613, 616-617; bit meanings pp. 618-620. */
static int walk_table(uint64_t phys, uint64_t gpa, unsigned shift)
{
    const uint64_t size=1ull<<shift, address=0x000ffffffffff000ull, beyond=address&~((1ull<<w.phys)-1);
    CHECK(!(phys&0xfff) && phys>=w.map.pool.phys && (phys-w.map.pool.phys)>>12<w.map.pool.pages);
    const size_t page=(size_t)((phys-w.map.pool.phys)>>12);
    CHECK(!w.met[page]);
    w.met[page]=1; ++w.tables;
    for (unsigned i=0;i<512;++i) {
        const uint64_t e=w.mem[page*512+i], at=gpa+i*size;
        if (at>=w.reach) { CHECK(!e); continue; }
        if (shift==39 || (shift>12 && !(e>>7&1))) {
            /* P, R/W, U/S, A; PWT, PCD, NX clear; no address bit the processor lacks */
            CHECK((e&0x3f)==0x27 && !(e>>63) && !(e&beyond) && (shift!=39 || !(e&0x180)));
            if (w.exact) CHECK(!leaf_allowed(at,shift));
            OK(walk_table(e&address,at,shift-9));
            continue;
        }
        const uint64_t frame=e&address&~(size-1);
        const unsigned pat=(unsigned)(e>>(shift==12 ? 7 : 12)&1), index=(unsigned)(e>>3&3)|pat<<2;
        unsigned rights=7;
        for (unsigned t=0;t<w.traps;++t) if (overlap(at,size,w.trap[t].at,4*KIB)) {
            CHECK(shift==12);
            rights=w.trap[t].rights;
        }
        CHECK(shift<30 || w.page1g);
        CHECK((e&1)==(rights&1) && (e>>1&1)==(rights>>1&1) && (e>>63)==!(rights>>2) && (e>>2&1));
        CHECK((e>>5&1) && (e>>6&1)==(rights>>1&1));                   /* A; D where a write may come */
        CHECK((w.cpus[0]->m.pat>>8*index&7)==WB);
        CHECK(!(e&beyond) && !(shift>12 && e&(size-1)&~0x1fffull));   /* reserved, MBZ */
        CHECK(!(e&0xf00) && !(e>>52&0x7ff));                          /* nothing that is not meant */
        CHECK(frame==target(at) && frame+(size-4*KIB)==target(at+(size-4*KIB)));
        for (unsigned h=0;h<w.hiddens;++h) {
            CHECK(!overlap(frame,size,w.hidden[h].start,w.hidden[h].bytes));
            /* first and last page lead right; between them no range may begin or end */
            CHECK(shift==12 || !overlap(at,size,w.hidden[h].start,w.hidden[h].bytes) ||
                  (at>=w.hidden[h].start && at+size<=w.hidden[h].start+w.hidden[h].bytes));
        }
        CHECK(!overlap(frame,size,w.map.pool.phys,(uint64_t)w.map.pool.pages<<12));
        for (unsigned c=0;c<w.n;++c) CHECK(uniform(w.cpus[c],frame,size,0));
        ++w.leaves[(shift-12)/9]; w.absent+=!(rights&1);
    }
    return 0;
}
/* The whole map, and the header's own check beside it. */
static int walk(void)
{
    IpMapSeen seen;
    memset(w.met,0,w.map.pool.pages);
    w.tables=0; w.leaves[0]=w.leaves[1]=w.leaves[2]=w.absent=0;
    OK(walk_table(w.map.root,0,39));
    CHECK(w.tables==w.map.pool.used && w.tables<=w.map.pool.pages);
    CHECK(!ip_map_check(&w.map,&w.cpu,&seen));
    CHECK(!memcmp(seen.leaves,w.leaves,sizeof seen.leaves) && seen.absent==w.absent && seen.tables==w.tables);
    return 0;
}

/* The loop that the header describes. */
static int tell(IpMapCpu *c, Machine *m)
{
    uint32_t msr;
    memset(c,0xcc,sizeof *c);
    ip_map_cpu_init(c,m->edx1,m->eax8,m->ebx1f,m->pat);
    for (unsigned i=0;(msr=ip_map_cpu_msr(c,i))!=0;++i) {
        CHECK(reg(m,msr));
        ip_map_cpu_set(c,msr,rdmsr(m,msr));
        CHECK(ip_map_cpu_get(c,msr)==rdmsr(m,msr));
    }
    return 0;
}

/* Memory for the tables, full of rubbish. */
static int memory(uint32_t pages)
{
    if (pages>w.room) {
        _aligned_free(w.mem); free(w.met);
        w.mem=_aligned_malloc((size_t)pages<<12,4096); w.met=malloc(pages);
        w.room=pages;
        CHECK(w.mem && w.met);
    }
    memset(w.mem,0xcc,(size_t)pages<<12);
    return 0;
}

/* The block, a page below 1 MiB if `low`, and the shown pages: one piece of
 * memory, first or last address `at`. */
typedef struct {
    uint64_t at;
    int ends;        /* `at` is the end and not the start */
    int shown_first; /* shown pages below the block */
    uint64_t low;
    uint64_t round;  /* the block is a multiple of this */
} Place;
static const Place plain={0x76543000,0,0,0x9000,0}, no_low={0x76543000,0,0,0,0};

/* Compute the pages, lay out the memory, build, walk. */
static int build(Cpu *p, Place place, uint32_t places)
{
    const uint64_t own=37*4*KIB, round=place.round ? place.round : 4*KIB, low=place.low ? 4*KIB : 0;
    const uint32_t ranges=place.low ? 2 : 1;
    StockNptPool pool;
    look(p);
    OK(tell(&w.cpu,&p->m));
    CHECK(!ip_map_pages(&w.cpu,own+low+(place.round ? round : 0),ranges,places,&w.pages));
    const uint64_t block=(own+((uint64_t)w.pages<<12)+round-1)&~(round-1), all=2*block+low;
    const uint64_t start=place.ends ? place.at-all : place.at;
    IpMapHidden *h=w.hidden;
    w.hiddens=ranges;
    if (place.low) {
        h->start=place.low; h->bytes=4*KIB; h->shown=place.shown_first ? start : start+2*block;
        ++h;
    }
    h->start=place.shown_first ? start+low+block : start;
    h->bytes=block;
    h->shown=place.shown_first ? start+low : start+block;
    pool.phys=place.shown_first ? h->start : h->start+block-((uint64_t)w.pages<<12);
    OK(memory(w.pages));
    pool.virt=w.mem; pool.pages=w.pages; pool.used=77;
    w.phys=p->m.eax8&0xff; w.page1g=p->m.edx1>>26&1;
    w.reach=1ull<<((p->m.eax8>>16&0xff) ? (p->m.eax8>>16&0xff) : w.phys);
    w.cpus[0]=p; w.n=1; w.traps=0; w.exact=!p->rough;
    CHECK(!ip_map_build(&w.map,&w.cpu,w.hidden,w.hiddens,pool));
    CHECK(w.map.root==pool.phys && w.map.reach==w.reach);
    CHECK(w.map.pool.used+places*(w.page1g ? 2 : 1)<=w.pages); /* the reserve is whole */
    return walk();
}

/* ---- sets of registers ---- */
static void range(Machine *m, unsigned n, uint64_t base, uint64_t bytes, unsigned type)
{
    m->var[2*n]=base|type;
    m->var[2*n+1]=(~(bytes-1)&field_of(m))|0x800;
}
static void iorr(Machine *m, unsigned n, uint64_t base, uint64_t bytes, unsigned rd_wr)
{
    m->iorr[2*n]=base|rd_wr<<3;
    m->iorr[2*n+1]=(~(bytes-1)&field_of(m))|0x800;
}
static void tseg(Machine *m, uint64_t base, uint64_t bytes, unsigned low_bits)
{
    m->smm[0]=base;
    m->smm[1]=(~(bytes-1)&field_of(m)&~0x1ffffull)|low_bits;
}
/* What all sets share: fixed ranges with RAM, the video hole and shadowed ROM, their
 * RdMem and WrMem in use and hidden, as the PPR says for firmware (p. 202). */
static void machine(Machine *m, unsigned bits, int page1g)
{
    memset(m,0,sizeof *m);
    m->edx1=0x2bd3fbff|(page1g ? 1u<<26 : 0);
    m->eax8=0x3000|bits;
    m->pat=0x0007040600070406ull;
    m->cap=0x508; m->def=0xc00; m->syscfg=1ull<<18|1ull<<20;
    m->fix[0]=m->fix[1]=0x1e1e1e1e1e1e1e1eull;
    for (unsigned i=3;i<11;++i) m->fix[i]=0x1515151515151515ull;
}
enum { Desk, Bench, WbDefault, Off, Overlaps, Small, Full, Full32, NoFixed, NoVariable, Iorrs, Half, Above4, Shadow, Sets };
static void registers(Machine *m, unsigned set, unsigned bits, int page1g)
{
    machine(m,bits,page1g);
    m->top=0xc0000000;
    switch (set) {
    case Desk: /* the usual way on AMD: ranges below 4 GiB, Tom2ForceMemTypeWB above */
        range(m,0,0,2*GIB,WB); range(m,1,2*GIB,GIB,WB); range(m,2,0xbc000000,64*MIB,UC);
        m->top=0xbc000000; m->top2=0x83e000000; m->syscfg|=3ull<<21;
        tseg(m,0xbb000000,16*MIB,0x6603); /* the types inside SMM are WB */
        break;
    case Bench: /* read on the VMware bench: 256 GiB WB, 1 GiB UC at 3 GiB, no TOP_MEM2 */
        range(m,0,0,256*GIB,WB); range(m,1,3*GIB,GIB,UC);
        m->syscfg=0; m->top=0;
        break;
    case WbDefault: /* everything WB but the device window */
        m->def=0xc06; range(m,0,0xe0000000,512*MIB,UC); range(m,1,0xd0000000,256*MIB,WC);
        break;
    case Off: /* E clear, ranges and FE left in place */
        range(m,0,0,4*GIB,WB); range(m,1,5*GIB+4*KIB,4*KIB,WT); m->def=0x406;
        break;
    case Overlaps:
        range(m,0,0,32*GIB,WB); range(m,1,5*GIB+3*MIB,MIB,UC); range(m,2,6*GIB,2*MIB,WT);
        range(m,3,7*GIB+0x5000,4*KIB,WC);             /* WC over WB: undefined */
        range(m,4,8*GIB,4*GIB,WP); range(m,5,9*GIB,GIB,WC); /* two sets of undefined type side by side */
        range(m,6,16*GIB,16*GIB,WB);                  /* WB over WB: no cut */
        range(m,7,20*GIB,GIB,UC);
        break;
    case Small: /* a type change on a 4 KiB boundary and at the ends of 2 MiB and 1 GiB blocks */
        range(m,0,0,16*GIB,WB); range(m,1,4*GIB+2*MIB-4*KIB,4*KIB,UC); range(m,2,5*GIB,4*KIB,UC);
        range(m,3,7*GIB-4*KIB,4*KIB,WT); range(m,4,8*GIB+64*MIB,2*MIB,UC); range(m,5,9*GIB+8*KIB,8*KIB,WC);
        break;
    case Full:
        for (unsigned i=0;i<8;++i) range(m,i,(4+3*i)*GIB+(0x5000ull<<i),0x1000ull<<i,i&1 ? WT : WB);
        break;
    case Full32:
        m->cap=0x520;
        for (unsigned i=0;i<32;++i) range(m,i,(1+i)*GIB+i*31*MIB,MIB,i%3 ? WC : WP);
        break;
    case NoFixed: m->cap=0x408; m->def=0xc06; range(m,0,0,64*KIB,UC); break;
    case NoVariable: m->cap=0x500; m->def=0xc06; break;
    case Iorrs: /* I/O and memory apart from the type */
        range(m,0,0,8*GIB,UC); m->top=0x7f923456; m->top2=0x100ffffff; m->syscfg|=1ull<<21;
        iorr(m,0,0x40000000,16*MIB,0); iorr(m,1,0xa0000000,2*MIB,3);
        break;
    case Half: /* bit 22 of SYSCFG without bit 21; TSeg and ASeg as WC, fixed ranges all UC */
        m->syscfg=1ull<<20|1ull<<22; m->top2=0x140800000; m->def=0x800; range(m,0,0x70000000,256*MIB,WB);
        range(m,1,0x130000000,MIB,UC); range(m,2,0x138000000,2*MIB,WB); /* p. 525 leaves the type around them open */
        tseg(m,0x7f000000,8*MIB,0x33);
        break;
    case Above4: /* all WB, all I/O but a piece that begins at 4 GiB: no register names that end */
        m->def=0xc06; m->syscfg=1ull<<21; m->top=0; m->top2=0x140800000;
        for (unsigned i=0;i<11;++i) m->fix[i]=0x0606060606060606ull;
        break;
    case Shadow: /* all UC; only the hidden RdMem and WrMem tell memory from I/O below 1 MiB */
        m->syscfg=1ull<<18; m->top=0;
        for (unsigned i=0;i<11;++i) m->fix[i]=i<2 ? 0x1818181818181818ull : 0;
        break;
    }
}

static int machines(void)
{
    static const unsigned bits[]={36,40,45,48};
    unsigned built=0;
    for (unsigned b=0;b<4;++b) for (int page1g=0;page1g<2;++page1g) for (unsigned set=0;set<Sets;++set) {
        const unsigned only=bits[b]==45 ? Bench : Desk;
        if (!page1g && bits[b]>40 && set!=only) continue; /* 128 MiB and 1 GiB of tables */
        registers(&cpu_a.m,set,bits[b],page1g);
        if (build(&cpu_a,plain,0)) { fprintf(stderr,"set %u, %u bits, 1 GiB leaves %d\n",set,bits[b],page1g); return 1; }
        /* Every size is in use where it is offered. */
        CHECK(w.leaves[0] && w.leaves[1] && !!w.leaves[2]==page1g);
        ++built;
    }
    CHECK(built==4*Sets+2*Sets+2);
    /* The cuts of the test itself are right: every page of 64 GiB, for the four hardest sets. */
    static const unsigned hard[]={Desk,Overlaps,Iorrs,Half};
    for (unsigned i=0;i<4;++i) { registers(&cpu_a.m,hard[i],36,1); look(&cpu_a); OK(scan(&cpu_a)); }
    /* Each of the 88 fixed fields alone, and the end of all of them at 1 MiB, cuts the first 2 MiB. */
    for (unsigned n=0;n<=89;++n) {
        machine(&cpu_a.m,36,1);
        cpu_a.m.syscfg=0; cpu_a.m.def=0xc06;
        for (unsigned i=0;i<88;++i) {
            uint64_t *f=&cpu_a.m.fix[i/8];
            *f=(*f&~(0xffull<<8*(i%8)))|(uint64_t)(i==n || n==88 ? WT : WB)<<8*(i%8);
        }
        OK(build(&cpu_a,no_low,0));
        CHECK(stock_npt_lookup(&w.map.pool,w.map.root,0,36).shift==(n==89 ? 30 : 12));
    }
    /* No block in the first 512 GiB, so that they are judged as one: only 4 GiB tells them apart. */
    const Place far_away={600*GIB,0,0,0,0};
    for (int page1g=0;page1g<2;++page1g) { registers(&cpu_a.m,Above4,40,page1g); OK(build(&cpu_a,far_away,0)); }
    /* One count by hand. 45 bits, set Bench, plain place, 1 GiB leaves: the first and the second
     * gigabyte are cut, the first by the fixed ranges, the second by the block. */
    registers(&cpu_a.m,Bench,45,1);
    OK(build(&cpu_a,plain,0));
    CHECK(w.leaves[2]==32768-2 && w.map.pool.used==1+64+2+(uint32_t)(w.leaves[0]/512));
    return 0;
}

static int sizes(void)
{
    IpMapCpu c;
    Machine m;
    uint32_t pages;
    static const struct { uint32_t eax8, ebx1f; uint64_t syscfg; unsigned bits; } row[]={
        {0x003030,0,0,48},{0x00302d,0,0,45},{0x283030,0,0,40},{0x303034,0,0,48},{0x303028,0,0,40}, /* p. 1984 */
        {0x003030,0x173,0,48},{0x003030,0x173,1ull<<23,43},{0x003030,0x173,1ull<<26,43},           /* pp. 702, 705, 1997 */
        {0x283030,0x173,1ull<<23,40},{0x2f3030,0x173,1ull<<23,43}};
    for (unsigned i=0;i<sizeof row/sizeof row[0];++i) {
        machine(&m,48,1); m.eax8=row[i].eax8; m.ebx1f=row[i].ebx1f; m.syscfg=row[i].syscfg;
        OK(tell(&c,&m));
        CHECK(!ip_map_cpu_refused(&c) && ip_map_reach_bits(&c)==row[i].bits);
    }
    machine(&m,48,1); m.eax8=0x283030; cpu_a.m=m; range(&cpu_a.m,0,0,4*GIB,WB);
    OK(build(&cpu_a,plain,0)); /* 40 of 48 bits: nothing above */
    static const uint32_t refused[]={0x003034,0x003023,0x003000,0x003035,0x203030};
    for (unsigned i=0;i<5;++i) {
        m.eax8=refused[i]; OK(tell(&c,&m));
        CHECK(is(ip_map_cpu_refused(&c),"MAP ADDRESS SIZE") && is(ip_map_pages(&c,4*KIB,1,0,&pages),"MAP ADDRESS SIZE"));
    }
    machine(&m,48,1); m.ebx1f=63<<6; m.syscfg|=1ull<<23; OK(tell(&c,&m));
    CHECK(is(ip_map_cpu_refused(&c),"MAP ADDRESS SIZE"));
    machine(&m,48,1); m.edx1&=~(1u<<12); OK(tell(&c,&m));
    CHECK(ip_map_cpu_msr(&c,0)==0 && is(ip_map_cpu_refused(&c),"MAP WITHOUT MTRR"));
    machine(&m,48,1); m.pat=0x0007040600070400ull; OK(tell(&c,&m));
    CHECK(is(ip_map_cpu_refused(&c),"MAP HOST PAT"));
    machine(&m,48,1); m.cap=0x521; ip_map_cpu_init(&c,m.edx1,m.eax8,0,m.pat); ip_map_cpu_set(&c,0xfe,m.cap);
    CHECK(is(ip_map_cpu_refused(&c),"MAP MTRR COUNT") && c.mtrr.count==STOCK_MTRR_MAX_VARIABLE);
    /* What stock_memory_type.h gets. */
    registers(&m,Desk,48,1); OK(tell(&c,&m));
    CHECK(c.mtrr.enabled && c.mtrr.fixed_enabled && c.mtrr.count==8 && c.mtrr.phys_bits==48 && c.mtrr.tom2==m.top2);
    CHECK(!c.mtrr.default_type && c.mtrr.base[1]==m.var[2] && c.mtrr.mask[2]==m.var[5] && c.mtrr.fixed[3]==0x0505050505050505ull);
    for (unsigned i=0;i<11;++i) m.fix[i]=i*0x0100000000000001ull; /* the order of StockMtrr is that of Table 7-7 */
    m.syscfg|=1ull<<19; OK(tell(&c,&m));
    for (unsigned i=0;i<11;++i) CHECK(c.mtrr.fixed[i]==m.fix[i]);
    CHECK(is(ip_map_pages(&c,4*KIB,0,0,&pages),"MAP HIDDEN RANGE") && is(ip_map_pages(&c,4*KIB,5,0,&pages),"MAP HIDDEN RANGE"));
    CHECK(is(ip_map_pages(&c,1,1,0,&pages),"MAP HIDDEN RANGE") && is(ip_map_pages(&c,GIB<<20,1,0,&pages),"MAP HIDDEN RANGE"));
    CHECK(is(ip_map_pages(&c,4*KIB,1,0xffffffff,&pages),"MAP PAGES OUT"));
    /* The size is not a guess on the safe side: 48 bits in 1 GiB leaves are 513 pages. */
    CHECK(!ip_map_pages(&c,64*KIB,1,0,&pages) && pages>=513 && pages<513+16);
    return 0;
}

static int positions(void)
{
    static const uint64_t round[]={0,2*MIB,GIB};
    for (int page1g=0;page1g<2;++page1g) for (unsigned set=0;set<2;++set) {
        registers(&cpu_a.m,set ? Small : Desk,40,page1g);
        const Place where[]={
            {0x100000,0,0,0,0},{0x100000,0,1,0x1000,0},        /* right above 1 MiB, in the first 2 MiB */
            {0x60000000,0,0,0x9f000,0},{0x60000000,0,1,0x9000,0}, /* 1 GiB / 2 MiB boundary, both orders */
            {0x60001000,0,0,0,0},{0x5ffff000,0,1,0x8000,0},
            {2*GIB-0x5000,0,0,0x9000,0},{2*GIB+0x3000,1,0,0x9000,0}, /* across a 1 GiB boundary */
            {4*GIB,1,1,0x9000,0},{4*GIB,0,0,0x9000,0},{4*GIB-0x7000,0,0,0,0},
            {512*GIB-0x9000,0,0,0x9000,0},{512*GIB,1,1,0,0},{512*GIB,0,1,0,0}, /* another PML4 entry */
            {TIB,1,0,0x9000,0},{TIB,1,1,0x9000,0},             /* the last bytes there are */
            {0xbb800000-0x4000,0,0,0x9000,0},                  /* over the end of memory types */
            {4*GIB+2*MIB-0x6000,0,0,0x9000,0}};
        for (unsigned i=0;i<sizeof where/sizeof where[0];++i)
            if (build(&cpu_a,where[i],4)) { fprintf(stderr,"position %u, 1 GiB leaves %d, set %u\n",i,page1g,set); return 1; }
        /* Block and shown pages aligned alike: large leaves to the shown pages, of either size. */
        for (unsigned i=1;i<3;++i) {
            const Place even={32*GIB,0,0,0x9000,round[i]};
            OK(build(&cpu_a,even,0));
            const StockNptLookup l=stock_npt_lookup(&w.map.pool,w.map.root,32*GIB+5*MIB*(i==2),40);
            CHECK(l.shift==(i==2 && page1g ? 30 : 21) && l.frame==w.hidden[1].shown+5*MIB*(i==2));
        }
    }
    return 0;
}

/* A guest's WRMSR, in the order the header asks for. */
static int guest_wrmsr(Cpu *p, IpMapCpu *c, uint32_t msr, uint64_t value, BOOLEAN *flush)
{
    IpMapCpu now;
    /* Asked first, it says whether the write will split, and changes nothing itself. */
    const IpMapCpu asked=*c;
    const uint32_t tables=w.map.pool.used;
    const BOOLEAN suits=ip_map_suits(&w.map,c,msr,value);
    CHECK(!memcmp(&asked,c,sizeof asked) && w.map.pool.used==tables);
    CHECK(!ip_map_write(&w.map,c,msr,value,flush));
    CHECK(suits==(w.map.pool.used==tables));
    CHECK(ip_map_suits(&w.map,c,0,0));                  /* fitted now, as the values are */
    w.cpu=*c;
    /* Fitted, not yet written: the old values still rule on every processor. */
    IpMapSeen seen;
    CHECK(!ip_map_check(&w.map,c,&seen));
    memset(w.met,0,w.map.pool.pages); w.tables=0;
    OK(walk_table(w.map.root,0,39));
    wrmsr(&p->m,msr,value);
    look(p);
    OK(tell(&now,&p->m));
    CHECK(!memcmp(&now.def,&c->def,sizeof now-offsetof(IpMapCpu,def)));
    return walk();
}

static int changes(void)
{
    static uint64_t before[512*64];
    IpMapCpu a, b;
    BOOLEAN flush=FALSE;
    IpMapSeen seen;
    for (int page1g=0;page1g<2;++page1g) {
        registers(&cpu_a.m,Desk,40,page1g);
        cpu_b.m=cpu_a.m;
        OK(build(&cpu_a,plain,2*IpMapSetPlaces));
        look(&cpu_b); OK(tell(&a,&cpu_a.m)); OK(tell(&b,&cpu_b.m));
        w.cpus[1]=&cpu_b; w.n=2;
        flush=FALSE;
        CHECK(!ip_map_fit(&w.map,&b,&flush) && !flush); /* the same values: nothing to do */
        w.exact=0;

        /* A driver sets a write-combining window in a 2 MiB block: E off, base, mask, E on.
         * First one processor through all of it while the other keeps the old values. */
        const uint64_t base=(9*GIB+3*MIB)|WC, mask=(~(MIB-1)&field_of(&cpu_a.m))|0x800;
        const struct { uint32_t msr; uint64_t value; int cuts; } step[]={
            {0x2ff,0x400,0},{0x20a,base,0},{0x20b,mask,0},{0x2ff,0xc00,1}};
        for (unsigned i=0;i<4;++i) {
            const uint32_t used=w.map.pool.used;
            flush=FALSE;
            OK(guest_wrmsr(&cpu_a,&a,step[i].msr,step[i].value,&flush));
            CHECK(flush==step[i].cuts && (w.map.pool.used>used)==step[i].cuts);
        }
        const uint32_t used=w.map.pool.used;
        flush=FALSE;
        for (unsigned i=0;i<4;++i) OK(guest_wrmsr(&cpu_b,&b,step[i].msr,step[i].value,&flush));
        CHECK(!flush && w.map.pool.used==used);         /* already cut there */
        /* Without E off in between: base and mask one after the other, each a set of its own. */
        OK(guest_wrmsr(&cpu_a,&a,0x20a,(10*GIB+5*MIB)|UC,&flush));
        CHECK(flush);
        OK(guest_wrmsr(&cpu_a,&a,0x20b,(~(64*KIB-1)&field_of(&cpu_a.m))|0x800,&flush));
        /* A range goes away on both: nothing is merged, nothing to flush. */
        const uint32_t most=w.map.pool.used;
        flush=FALSE;
        OK(guest_wrmsr(&cpu_a,&a,0x20b,0,&flush)); OK(guest_wrmsr(&cpu_b,&b,0x20b,0,&flush));
        CHECK(!flush && w.map.pool.used==most);
        /* The other registers that have a say. TOP_MEM and TOP_MEM2 are multiples of 8 MiB
         * (p. 701): they cut 1 GiB leaves and never one of 2 MiB. */
        flush=FALSE; OK(guest_wrmsr(&cpu_b,&b,0xc001001d,0x7ff800000,&flush)); CHECK(flush==page1g);
        flush=FALSE; OK(guest_wrmsr(&cpu_b,&b,0xc001001a,0xfc800000,&flush)); CHECK(flush==page1g);
        flush=FALSE; OK(guest_wrmsr(&cpu_b,&b,0xc0010018,6*GIB+6*MIB,&flush)); CHECK(!flush);
        OK(guest_wrmsr(&cpu_b,&b,0xc0010019,(~(8*KIB-1)&field_of(&cpu_a.m))|0x800,&flush)); CHECK(flush);
        OK(guest_wrmsr(&cpu_b,&b,0x250,0x0606060604060606ull,&flush)); /* RdMem and WrMem are kept */
        OK(guest_wrmsr(&cpu_b,&b,0xc0010010,0,&flush));

        /* The WRMSR faulted: the old value is back in the record, and the map suits it. */
        const uint64_t old=ip_map_cpu_get(&a,0x20c);
        CHECK(!ip_map_write(&w.map,&a,0x20c,12*GIB+7,&flush) && ip_map_cpu_get(&a,0x20c)==12*GIB+7);
        ip_map_cpu_set(&a,0x20c,old);
        w.cpu=a; OK(walk());
        /* Registers without a say, and one that cannot be written, change nothing. */
        flush=FALSE;
        CHECK(!ip_map_write(&w.map,&a,0x277,0,&flush) && !ip_map_write(&w.map,&a,0x210,5,&flush));
        CHECK(!ip_map_write(&w.map,&a,0xfe,0,&flush) && !flush && a.cap==0x508 && ip_map_cpu_get(&a,0x277)==0);

        /* A processor with other abilities. */
        Machine odd=cpu_a.m; IpMapCpu c;
        odd.eax8=0x3027; OK(tell(&c,&odd)); CHECK(is(ip_map_fit(&w.map,&c,&flush),"MAP PROCESSOR DIFFERS"));
        odd=cpu_a.m; odd.edx1&=~(1u<<26); OK(tell(&c,&odd));
        if (page1g) CHECK(is(ip_map_fit(&w.map,&c,&flush),"MAP PROCESSOR DIFFERS")); else CHECK(!ip_map_fit(&w.map,&c,&flush));
        odd=cpu_a.m; odd.pat=1; OK(tell(&c,&odd)); CHECK(is(ip_map_fit(&w.map,&c,&flush),"MAP HOST PAT"));
        CHECK(ip_map_suits(&w.map,&c,0,0));             /* refused by name: nobody is held for it */
    }

    /* A processor joins whose set cuts at every place there is, each in a gigabyte of its own.
     * 32 ranges, two IORRs, TSeg and the first 2 MiB cut a leaf of 1 GiB and one of 2 MiB,
     * TOP_MEM and TOP_MEM2 only one of 1 GiB: 74 pages, inside the reserve; 73 are refused. */
    const uint32_t worst=2*(32+2+1+1)+2;
    CHECK(worst<=2*IpMapSetPlaces);
    for (unsigned less=0;less<2;++less) {
        machine(&cpu_a.m,40,1);
        cpu_a.m.cap=0x520; cpu_a.m.syscfg=0; cpu_a.m.top=0; cpu_a.m.def=0x806;
        cpu_b.m=cpu_a.m;
        OK(build(&cpu_a,no_low,IpMapSetPlaces));
        cpu_b.m.def=0xc06; cpu_b.m.syscfg=3ull<<20; cpu_b.m.top=3*GIB+8*MIB; cpu_b.m.top2=4*GIB+8*MIB;
        for (unsigned i=0;i<32;++i) range(&cpu_b.m,i,(8+i)*GIB+MIB,i&1 ? 4*KIB : MIB,UC);
        iorr(&cpu_b.m,0,50*GIB+64*KIB,64*KIB,3); iorr(&cpu_b.m,1,51*GIB+64*KIB,64*KIB,3);
        tseg(&cpu_b.m,52*GIB+MIB,MIB,3);
        look(&cpu_b); OK(tell(&b,&cpu_b.m));
        w.cpus[1]=&cpu_b; w.n=2; w.exact=0; flush=FALSE;
        const uint32_t used=w.map.pool.used;
        w.map.pool.pages=used+worst-less;
        const char *why=ip_map_fit(&w.map,&b,&flush);
        if (less) { CHECK(is(why,"MAP PAGES OUT") && !flush && w.map.pool.used==used); continue; }
        CHECK(!why && flush && w.map.pool.used==used+worst);
        w.cpu=b;
        OK(walk());
    }

    /* The block shows its pages through large leaves. A range that cuts these pages cuts
     * the leaves at both addresses, though nothing changes where the block itself lies. */
    for (unsigned big=0;big<2;++big) {
        const Place even={16*GIB,0,0,0,big ? GIB : 2*MIB}; /* WB there */
        registers(&cpu_a.m,Desk,40,1);
        OK(build(&cpu_a,even,8));
        OK(tell(&a,&cpu_a.m));
        w.exact=0;
        const uint32_t used=w.map.pool.used;
        OK(guest_wrmsr(&cpu_a,&a,0x20a,(w.hidden[0].shown+MIB)|UC,&flush));
        OK(guest_wrmsr(&cpu_a,&a,0x20b,(~(64*KIB-1)&field_of(&cpu_a.m))|0x800,&flush));
        CHECK(w.map.pool.used>=used+2*(1+big));
        /* Another one, now that both are tables already. */
        OK(guest_wrmsr(&cpu_a,&a,0x20c,(w.hidden[0].shown+(big ? 101*MIB : MIB+128*KIB))|UC,&flush));
        OK(guest_wrmsr(&cpu_a,&a,0x20d,(~(64*KIB-1)&field_of(&cpu_a.m))|0x800,&flush));
    }

    /* No room: a named refusal, and neither a table nor the record has changed. */
    for (unsigned room=0;room<2;++room) {
        registers(&cpu_a.m,Desk,36,1);
        OK(build(&cpu_a,plain,0));
        OK(tell(&a,&cpu_a.m));
        flush=FALSE;
        CHECK(!ip_map_write(&w.map,&a,0x20a,(11*GIB+3*MIB)|UC,&flush) && !flush);
        w.map.pool.pages=w.map.pool.used+room; /* the range needs two pages */
        CHECK(w.map.pool.used<=64);
        memcpy(before,w.mem,(size_t)w.map.pool.used<<12);
        const uint64_t mask=(~(MIB-1)&field_of(&cpu_a.m))|0x800;
        const uint32_t used=w.map.pool.used;
        CHECK(!ip_map_suits(&w.map,&a,0x20b,mask) && !ip_map_cpu_get(&a,0x20b)); /* a split that has no room is one */
        CHECK(is(ip_map_write(&w.map,&a,0x20b,mask,&flush),"MAP PAGES OUT"));
        CHECK(!flush && !ip_map_cpu_get(&a,0x20b) && w.map.pool.used==used && !memcmp(before,w.mem,(size_t)used<<12));
        UINT64 *slot;
        CHECK(is(ip_map_leaf(&w.map,11*GIB,&slot,&flush),"MAP PAGES OUT"));
        CHECK(!flush && w.map.pool.used==used && !memcmp(before,w.mem,(size_t)used<<12));
        w.map.pool.pages=used+2;
        CHECK(!ip_map_write(&w.map,&a,0x20b,mask,&flush) && flush && w.map.pool.used==used+2);
        CHECK(!ip_map_check(&w.map,&a,&seen));
    }
    /* A build without room touches nothing and leaves no root. */
    registers(&cpu_a.m,Desk,36,1);
    OK(build(&cpu_a,plain,0));
    StockNptPool pool=w.map.pool;
    pool.pages=w.map.pool.used;
    memset(w.mem,0xcc,(size_t)w.pages<<12);
    CHECK(!ip_map_build(&w.map,&w.cpu,w.hidden,w.hiddens,pool) && w.map.pool.used==pool.pages);
    memset(w.mem,0xcc,(size_t)w.pages<<12);
    --pool.pages;
    CHECK(is(ip_map_build(&w.map,&w.cpu,w.hidden,w.hiddens,pool),"MAP PAGES OUT") && !w.map.root);
    for (size_t i=0;i<(size_t)w.pages*512;++i) CHECK(w.mem[i]==0xccccccccccccccccull);
    UINT64 *slot;
    CHECK(is(ip_map_fit(&w.map,&w.cpu,&flush),"MAP PROCESSOR DIFFERS") && is(ip_map_leaf(&w.map,0,&slot,&flush),"MAP ADDRESS"));
    CHECK(is(ip_map_check(&w.map,&w.cpu,&seen),"MAP BROKEN"));
    return 0;
}

/* A write that takes WB from the hidden ranges is refused, one beside them is not. */
static int own_type(void)
{
    IpMapCpu a, c;
    registers(&cpu_a.m,Desk,40,1);
    OK(build(&cpu_a,plain,0));
    OK(tell(&a,&cpu_a.m));
    const IpMapHidden low=w.hidden[0], block=w.hidden[1];
    const uint64_t page=field_of(&cpu_a.m)|0x800; /* a mask for 4 KiB */
    const struct { uint32_t msr; uint64_t base, mask; const char *why; } row[]={
        {0x20a,block.start|UC,page,"MTRR OVER BLOCK"},
        {0x20a,(block.start+block.bytes-4*KIB)|UC,page,"MTRR OVER BLOCK"},
        {0x20a,(block.start+4*KIB)|WT,page,"MTRR OVER BLOCK"},
        {0x20a,(block.start+4*KIB)|WC,page,"MTRR OVER BLOCK"}, /* over WB: undefined */
        {0x20a,(block.start+4*KIB)|WB,page,NULL},
        {0x20a,(block.start+4*KIB)|UC,page&~0x800ull,NULL},    /* not valid */
        {0x20a,(block.start-4*KIB)|UC,page,NULL},
        {0x20a,(block.start+block.bytes)|UC,page,NULL},
    };
    CHECK(low.start==0x9000 && !ip_map_own_type(&w.map,&a));
    for (unsigned i=0;i<sizeof row/sizeof row[0];++i) {
        c=a;
        ip_map_cpu_set(&c,row[i].msr,row[i].base); ip_map_cpu_set(&c,row[i].msr+1,row[i].mask);
        const char *why=ip_map_own_type(&w.map,&c);
        CHECK(row[i].why ? is(why,row[i].why) : !why);
    }
    c=a; ip_map_cpu_set(&c,0x2ff,0x406); CHECK(is(ip_map_own_type(&w.map,&c),"MTRR OVER BLOCK")); /* E clear: all UC */
    c=a; ip_map_cpu_set(&c,0x2ff,0xc00); CHECK(!ip_map_own_type(&w.map,&c)); /* the default has no say in a range */
    /* The low page lies in the first field of the first fixed range. */
    c=a; ip_map_cpu_set(&c,0x250,0x1e1e1e1e1e1e1e18ull); CHECK(is(ip_map_own_type(&w.map,&c),"MTRR OVER BLOCK"));
    ip_map_cpu_set(&c,0x2ff,0x800); CHECK(!ip_map_own_type(&w.map,&c)); /* FE clear: the variable range counts */
    c=a; ip_map_cpu_set(&c,0x250,0x1e1e1e1e1e1e181eull); CHECK(!ip_map_own_type(&w.map,&c));
    return 0;
}

/* Two threads of a core with one set of MTRRs (PPR pp. 43, 126). One moves a range, the
 * other then makes it smaller. With its old record the second fits a set that never
 * exists; with a record read again, as the header asks, the one that does. */
static int threads(void)
{
    for (int again=0;again<2;++again) {
        IpMapCpu one, two, now;
        IpMapSeen seen;
        BOOLEAN flush=FALSE;
        registers(&cpu_a.m,Desk,40,1);
        range(&cpu_a.m,5,12*GIB,GIB,UC);
        OK(build(&cpu_a,plain,8));
        w.exact=0;
        const uint64_t base=20*GIB|UC, mask=(~(MIB-1)&field_of(&cpu_a.m))|0x800;
        OK(tell(&one,&cpu_a.m)); OK(tell(&two,&cpu_a.m));
        CHECK(!ip_map_write(&w.map,&one,0x20a,base,&flush));
        wrmsr(&cpu_a.m,0x20a,base);
        if (again) OK(tell(&two,&cpu_a.m));
        CHECK(!ip_map_write(&w.map,&two,0x20b,mask,&flush));
        wrmsr(&cpu_a.m,0x20b,mask);
        OK(tell(&now,&cpu_a.m));
        const char *why=ip_map_check(&w.map,&now,&seen);
        if (!again) { CHECK(is(why,"MAP TWO TYPES")); continue; }
        CHECK(!why);
        look(&cpu_a); w.cpu=now;
        OK(walk());
    }
    return 0;
}

static int trap(uint64_t gpa, unsigned rights, int flushes)
{
    BOOLEAN flush=FALSE;
    unsigned t=0;
    CHECK(!ip_map_rights(&w.map,gpa,rights,&flush) && flush==flushes);
    flush=TRUE;
    CHECK(!ip_map_rights(&w.map,gpa,rights,&flush) && flush);     /* never taken back */
    flush=FALSE;
    CHECK(!ip_map_rights(&w.map,gpa,rights,&flush) && !flush);    /* no change, no flush */
    while (t<w.traps && w.trap[t].at!=(gpa&~0xfffull)) ++t;
    if (t==w.traps) ++w.traps;
    w.trap[t].at=gpa&~0xfffull; w.trap[t].rights=rights;
    return walk();
}
/* More rights while others run on the map: one entry changes, by the two bits alone. */
static uint64_t *entry_of(uint64_t gpa, unsigned shift);
static int open_write(uint64_t gpa, unsigned rights)
{
    const uint32_t used=w.map.pool.used;
    uint64_t *e=entry_of(gpa,12);
    const uint64_t old=*e;
    unsigned t=0;
    CHECK(!ip_map_open_write(&w.map,gpa) && *e==(old|0x42) && w.map.pool.used==used);
    while (t<w.traps && w.trap[t].at!=(gpa&~0xfffull)) ++t;
    CHECK(t<w.traps);
    w.trap[t].rights=rights;
    return walk();
}
static int traps(void)
{
    enum { R=1, W=2, X=4 };
    for (int page1g=0;page1g<2;++page1g) {
        registers(&cpu_a.m,Desk,40,page1g);
        OK(build(&cpu_a,plain,8));
        w.exact=0;
        BOOLEAN flush=FALSE;
        UINT64 *slot, *again;
        const uint32_t used=w.map.pool.used;
        const uint64_t at=0xfee00000, high=700*GIB+0x123456;
        CHECK(!ip_map_leaf(&w.map,high,&slot,&flush) && flush && w.map.pool.used==used+1+page1g);
        CHECK((*slot&0x000ffffffffff000ull)==(high&~0xfffull));
        flush=FALSE;
        CHECK(!ip_map_leaf(&w.map,high+1,&again,&flush) && again==slot && !flush && w.map.pool.used==used+1+page1g);
        OK(walk());
        OK(trap(at,R|X,1));               /* the page of the APIC: split and write taken away */
        OK(trap(at,R|W|X,0));             /* more rights: none */
        OK(trap(at,R|W,1)); OK(trap(at,R|X,1)); OK(trap(at,R,1)); OK(trap(at,0,1));
        OK(trap(at,R,0)); OK(trap(at,R|W,0)); OK(trap(at,0,1)); OK(trap(at,R|W|X,0));
        OK(trap(at,R|X,1)); OK(open_write(at+0x300,R|W|X)); OK(open_write(at,R|W|X)); /* NX stays as it was */
        OK(trap(at,R,1)); OK(open_write(at,R|W)); OK(trap(at,R,1));
        OK(trap(at,0,1)); CHECK(is(ip_map_open_write(&w.map,at),"MAP RIGHTS")); OK(walk());
        {
            const uint32_t before=w.map.pool.used;
            CHECK(is(ip_map_open_write(&w.map,300*GIB),"MAP PAGE LARGE") && w.map.pool.used==before);
            CHECK(is(ip_map_open_write(&w.map,TIB),"MAP ADDRESS") && is(ip_map_open_write(&w.map,~0ull),"MAP ADDRESS"));
        }
        OK(trap(at,R|W|X,0));
        OK(trap(high,R,1));
        OK(trap(w.hidden[1].start+0x2345,R|X,1)); /* a hidden address keeps its shown page */
        OK(trap(w.hidden[1].shown,R,1));
        OK(trap(TIB-1,0,1)); OK(trap(0,R|W,1));
        CHECK(is(ip_map_rights(&w.map,at,W,&flush),"MAP RIGHTS") && is(ip_map_rights(&w.map,at,X,&flush),"MAP RIGHTS"));
        CHECK(is(ip_map_rights(&w.map,at,8|R,&flush),"MAP RIGHTS") && is(ip_map_rights(&w.map,TIB,R,&flush),"MAP ADDRESS"));
        CHECK(is(ip_map_leaf(&w.map,~0ull,&slot,&flush),"MAP ADDRESS") && !flush);
        /* Traps survive a change of the MTRRs around them. */
        IpMapCpu a;
        OK(tell(&a,&cpu_a.m));
        OK(guest_wrmsr(&cpu_a,&a,0x20a,(700*GIB+0x120000)|WT,&flush));
        OK(guest_wrmsr(&cpu_a,&a,0x20b,(~(64*KIB-1)&field_of(&cpu_a.m))|0x800,&flush));
    }
    /* The reserve is enough at the worst places: each leaf in a gigabyte of its own. */
    registers(&cpu_a.m,Desk,40,1);
    OK(build(&cpu_a,plain,40));
    for (unsigned i=0;i<40;++i) {
        BOOLEAN flush=FALSE; UINT64 *slot;
        CHECK(!ip_map_leaf(&w.map,(100+i)*GIB+i*6*MIB,&slot,&flush));
    }
    w.exact=0;
    return walk();
}

/* Every fault that ip_map_check() is there for, put into a good map by hand. */
static uint64_t *entry_of(uint64_t gpa, unsigned shift)
{
    uint64_t phys=w.map.root;
    for (unsigned s=39;;s-=9) {
        uint64_t *e=w.mem+((phys-w.map.pool.phys)>>3)+(gpa>>s&511);
        if (s==shift) return e;
        phys=*e&0x000ffffffffff000ull;
    }
}
static int found(uint64_t *e, uint64_t value, const char *name)
{
    IpMapSeen seen;
    const uint64_t good=*e;
    *e=value;
    const char *why=ip_map_check(&w.map,&w.cpu,&seen);
    *e=good;
    if (!is(why,name)) { fprintf(stderr,"%s in place of %s\n",why ? why : "nothing",name); return 1; }
    return ip_map_check(&w.map,&w.cpu,&seen)!=NULL;
}
static int checked(void)
{
    registers(&cpu_a.m,Small,40,1);
    OK(build(&cpu_a,no_low,0));
    OK(found(entry_of(0,21),0xe7,"MAP TWO TYPES"));
    OK(found(entry_of(4*GIB,21),4*GIB|0xe7,"MAP TWO TYPES"));
    registers(&cpu_a.m,Desk,40,1);
    OK(build(&cpu_a,plain,2));
    const uint64_t block=w.hidden[1].start, low=w.hidden[0].start;
    uint64_t *e=entry_of(block,12), *big=entry_of(20*GIB,30), *two=entry_of(0xa0000000,21), *link=entry_of(block,21);
    OK(found(e,block|0x67,"HV MEMORY VISIBLE"));
    OK(found(entry_of(low,12),low|0x67,"HV MEMORY VISIBLE"));
    OK(found(entry_of(5*MIB,21),w.map.pool.phys&~(2*MIB-1)|0xe7,"HV MEMORY VISIBLE"));
    OK(found(link,(block&~(2*MIB-1))|0xe7,"HV MEMORY VISIBLE"));
    OK(found(entry_of(block,30),GIB|0xe7,"HV MEMORY VISIBLE"));
    OK(found(e,*e+0x1000,"MAP WRONG FRAME"));
    OK(found(big,*big+GIB,"MAP WRONG FRAME"));
    OK(found(entry_of(3*GIB,30),2*GIB|0xe7,"MAP WRONG FRAME"));
    OK(found(entry_of(2*GIB,30),2*GIB|0xe7,"MAP TWO TYPES"));
    OK(found(entry_of(0,21),0xe7,"HV MEMORY VISIBLE"));
    static const uint64_t bit[]={1,2,4,8,0x10,0x20,0x40,0x100,0x1000,0x2000,1ull<<52,1ull<<63};
    for (unsigned i=0;i<sizeof bit/sizeof bit[0];++i) {
        OK(found(big,*big^bit[i],bit[i]==0x1000 || bit[i]==0x2000 ? "MAP WRONG FRAME" : "MAP BROKEN"));
        OK(found(two,*two^bit[i],bit[i]==0x1000 || bit[i]==0x2000 ? "MAP WRONG FRAME" : "MAP BROKEN"));
        if (bit[i]<0x1000 && bit[i]!=0x40 && bit[i]!=0x100) OK(found(link,*link^bit[i],"MAP BROKEN"));
    }
    OK(found(e,*e^4,"MAP BROKEN")); OK(found(e,*e^8,"MAP BROKEN")); OK(found(e,*e^0x80,"MAP BROKEN"));
    OK(found(e,*e^2,"MAP BROKEN")); OK(found(e,0,"MAP BROKEN")); OK(found(big,0,"MAP BROKEN"));
    OK(found(link,0x27,"MAP BROKEN"));                               /* a table outside the pool */
    OK(found(link,(w.map.pool.phys+((uint64_t)w.map.pool.used<<12))|0x27,"MAP BROKEN")); /* one not in use */
    memcpy(w.mem+(size_t)w.map.pool.used*512,entry_of(block&~(2*MIB-1),12),4096);        /* not in use, but a good copy */
    OK(found(link,(w.map.pool.phys+((uint64_t)w.map.pool.used<<12))|0x27,"MAP BROKEN"));
    OK(found(link,*entry_of(low,21),"MAP WRONG FRAME"));             /* one of another address */
    OK(found(w.mem+(TIB>>39),TIB|0xe7,"MAP BROKEN"));                /* above the reach */
    ++w.map.pool.used;                                               /* a lost table page */
    IpMapSeen seen;
    CHECK(is(ip_map_check(&w.map,&w.cpu,&seen),"MAP BROKEN"));
    w.map.pool.used-=1;
    w.map.page1g=FALSE;
    CHECK(is(ip_map_check(&w.map,&w.cpu,&seen),"MAP BROKEN"));
    /* The tables are looked for by themselves, not only as part of a hidden range. */
    OK(build(&cpu_a,no_low,2));
    *entry_of(5*MIB,21)=(w.map.pool.phys&~(2*MIB-1))|0xe7;
    w.map.hiddens=0;
    CHECK(is(ip_map_check(&w.map,&w.cpu,&seen),"HV MEMORY VISIBLE"));
    return 0;
}

static int hidden_ranges(void)
{
    registers(&cpu_a.m,Desk,40,1);
    OK(build(&cpu_a,plain,0));
    const IpMapHidden low=w.hidden[0], block=w.hidden[1];
    IpMapHidden h[5]={low,block};
    StockNptPool pool=w.map.pool;
    #define REFUSED(name) CHECK(is(ip_map_build(&w.map,&w.cpu,h,2,pool),name) && !w.map.root)
    #define RESET() (h[0]=low,h[1]=block)
    CHECK(!ip_map_build(&w.map,&w.cpu,h,2,pool));
    h[1].shown=block.start+4*KIB; REFUSED("MAP HIDDEN RANGE"); RESET();       /* shows itself */
    h[0].shown=block.start; REFUSED("MAP HIDDEN RANGE"); RESET();             /* shows the block */
    h[0].shown=block.shown; REFUSED("MAP HIDDEN RANGE"); RESET();             /* one page for two */
    h[0].start=block.start+4*KIB; REFUSED("MAP HIDDEN RANGE"); RESET();
    h[1].bytes=0; REFUSED("MAP HIDDEN RANGE"); RESET();
    h[1].start+=0x800; REFUSED("MAP HIDDEN RANGE"); RESET();
    h[0].shown+=8; REFUSED("MAP HIDDEN RANGE"); RESET();
    h[1].bytes-=1; REFUSED("MAP HIDDEN RANGE"); RESET();
    h[0].shown=TIB; REFUSED("MAP HIDDEN RANGE"); RESET();
    h[0].start=~0xfffull; REFUSED("MAP HIDDEN RANGE"); RESET();
    h[1].bytes=2*TIB; REFUSED("MAP HIDDEN RANGE"); RESET();
    h[0].shown+=4*KIB; REFUSED("SHOWN PAGES APART"); RESET();
    h[1].shown=block.start-block.bytes-4*KIB; REFUSED("SHOWN PAGES APART"); RESET();
    CHECK(is(ip_map_build(&w.map,&w.cpu,h,5,pool),"MAP HIDDEN RANGE"));
    CHECK(is(ip_map_build(&w.map,&w.cpu,h,0,pool),"MAP TABLES OUTSIDE BLOCK"));
    CHECK(is(ip_map_build(&w.map,&w.cpu,h,1,pool),"MAP TABLES OUTSIDE BLOCK"));
    pool.phys+=4*KIB; REFUSED("MAP TABLES OUTSIDE BLOCK");                    /* the last one sticks out */
    pool.phys=block.start-4*KIB; REFUSED("MAP TABLES OUTSIDE BLOCK");
    pool.phys=block.start+0x800; REFUSED("MAP TABLES OUTSIDE BLOCK");
    /* Four ranges in any order, with shown pages on both sides of the block. */
    pool.phys=block.start;
    h[0]=(IpMapHidden){0x9000,4*KIB,block.start-8*KIB}; h[1]=(IpMapHidden){0x20000,8*KIB,block.shown+block.bytes};
    h[2]=(IpMapHidden){0x5000,4*KIB,block.start-4*KIB}; h[3]=block;
    CHECK(!ip_map_build(&w.map,&w.cpu,h,4,pool));
    memcpy(w.hidden,h,sizeof w.hidden); w.hiddens=4;
    OK(walk());
    /* Block and shown pages are aligned alike, and the block ends inside a 2 MiB leaf. The gap
     * between them is the shown pages of the other range. */
    const uint64_t at=20*GIB;
    pool.phys=at;
    h[0]=(IpMapHidden){at,4*MIB+4*KIB,at+6*MIB}; h[1]=(IpMapHidden){7*GIB+0x3000,2*MIB-4*KIB,at+4*MIB+4*KIB};
    CHECK(!ip_map_build(&w.map,&w.cpu,h,2,pool));
    memcpy(w.hidden,h,sizeof w.hidden); w.hiddens=2;
    OK(walk());
    CHECK(stock_npt_lookup(&w.map.pool,w.map.root,at,40).shift==21 && stock_npt_lookup(&w.map.pool,w.map.root,at+4*MIB,40).shift==12);
    return 0;
}

/* Masks with holes: right where they fit, a quick refusal where they do not. */
static int holes(void)
{
    IpMapCpu c;
    uint32_t pages;
    registers(&cpu_a.m,WbDefault,48,1);
    range(&cpu_a.m,5,6*GIB+MIB,64*KIB,UC);
    cpu_a.m.var[11]&=~(0xfff000000000ull|1ull<<25); /* a mask made for 36 bits: again every 64 GiB */
    OK(build(&cpu_a,plain,0));
    /* 2^12 times: a directory and, with bit 25 open, two page tables; above them 1 + 512.
     * The rest: the first gigabyte, that of the block, that of the device window. */
    CHECK(w.map.pool.used>=513+3*4096 && w.map.pool.used<513+3*4096+64);
    /* With E clear such a mask is not in use and cuts nothing. */
    registers(&cpu_a.m,Desk,40,1);
    range(&cpu_a.m,5,6*GIB+MIB,64*KIB,UC);
    cpu_a.m.var[11]&=~(1ull<<25); cpu_a.m.def=0x400;
    OK(build(&cpu_a,plain,0));
    CHECK(stock_npt_lookup(&w.map.pool,w.map.root,6*GIB,40).shift==30);
    /* Bits above the physical address size are no part of a range. */
    registers(&cpu_a.m,Desk,40,1);
    range(&cpu_a.m,5,9*GIB+MIB,64*KIB,UC);
    cpu_a.m.var[10]|=1ull<<45; cpu_a.m.var[11]|=1ull<<45;
    OK(build(&cpu_a,plain,0));
    CHECK(stock_npt_lookup(&w.map.pool,w.map.root,9*GIB,40).shift==12);
    registers(&cpu_a.m,Desk,40,1);
    OK(build(&cpu_a,plain,IpMapSetPlaces));
    OK(tell(&c,&cpu_a.m));
    BOOLEAN flush=FALSE;
    const uint32_t used=w.map.pool.used;
    lookups=0;
    CHECK(!ip_map_write(&w.map,&c,0x20a,UC,&flush));
    CHECK(is(ip_map_write(&w.map,&c,0x20b,0x1800,&flush),"MAP PAGES OUT") && w.map.pool.used==used && !flush);
    CHECK(lookups<1000000);
    /* Before there is memory. Every second page UC cuts every 2 MiB: with 40 bits that is
     * 1 + 2 + 1024 + 2^19 tables, still counted out, and 1034 for a block that holds them
     * (2.01 GiB: 1028 + 2 and 2 + 2). With 48 bits it is more than IpMapPagesMost. */
    ip_map_cpu_set(&c,0x20b,0x1800);
    CHECK(!ip_map_pages(&c,64*KIB,1,0,&pages) && pages==1+2+1024+(1u<<19)+1034);
    registers(&cpu_a.m,Desk,48,1);
    cpu_a.m.var[10]=UC; cpu_a.m.var[11]=0x1800;
    OK(tell(&c,&cpu_a.m));
    lookups=0;
    CHECK(is(ip_map_pages(&c,64*KIB,1,0,&pages),"MAP PAGES OUT") && lookups<20000000);
    return 0;
}

/* Finding 12: the cost depends on the number of ranges, not on their size. */
static int cost(void)
{
    IpMapCpu c;
    BOOLEAN flush=FALSE;
    registers(&cpu_a.m,Small,48,1);
    OK(build(&cpu_a,plain,2*IpMapSetPlaces));
    OK(tell(&c,&cpu_a.m));
    StockNptPool pool=w.map.pool;
    lookups=0;
    CHECK(!ip_map_build(&w.map,&w.cpu,w.hidden,w.hiddens,pool));
    CHECK(lookups && lookups<100000); /* one look at every 4 KiB page would be 6.9e10 */
    lookups=0;
    CHECK(!ip_map_write(&w.map,&c,0x20e,(77*TIB+4*KIB)|WB,&flush));
    CHECK(!ip_map_write(&w.map,&c,0x20f,0xfffffffff800ull,&flush) && flush);
    CHECK(lookups && lookups<100000);
    return 0;
}

/* WB is the right type for every leaf: what a guest gets through both tables against
 * what it gets on the machine alone. Tables 15-19 and 15-20 (p. 1040), 7-11 (pp. 694-695). */
static int memory_types(void)
{
    enum { Uc, UcMinus, Wc, Wp, Wt, Wb, WcPlus, Cd };
    static const unsigned char nested_wb[6]={Uc,Uc,WcPlus,Wp,Wt,Wb}; /* column "WB" of Table 15-19 */
    static const unsigned char with_mtrr[7][5]={                     /* Table 15-20; UC WC WP WT WB */
        {Uc,Cd,Cd,Cd,Cd},{Uc,Wc,Cd,Cd,Cd},{Wc,Wc,Wc,Wc,Wc},{Uc,Cd,Wp,Cd,Wp},{Uc,Cd,Cd,Wt,Wt},
        {Uc,Wc,Wp,Wt,Wb},{Wc,Wc,WcPlus,WcPlus,WcPlus}};
    static const unsigned char alone[6][5]={                         /* Table 7-11 */
        {Uc,Cd,Cd,Cd,Cd},{Uc,Wc,Cd,Cd,Cd},{Wc,Wc,Wc,Wc,Wc},{Uc,Cd,Wp,Cd,Wp},{Uc,Cd,Cd,Wt,Wt},{Uc,Wc,Wp,Wt,Wb}};
    unsigned differ=0;
    for (unsigned guest=0;guest<6;++guest) for (unsigned mtrr=0;mtrr<5;++mtrr) {
        const unsigned here=with_mtrr[nested_wb[guest]][mtrr], there=alone[guest][mtrr];
        if (here==there) continue;
        CHECK((guest==Wc && mtrr>=2 && here==WcPlus && there==Wc) || (guest==UcMinus && mtrr==1 && here==Cd && there==Wc));
        ++differ;
    }
    CHECK(differ==4); /* the two known differences: snooped WC, and no WC for UC- */
    return 0;
}

static uint64_t seed=0x9e3779b97f4a7c15ull;
static uint64_t any(uint64_t below)
{
    seed^=seed<<13; seed^=seed>>7; seed^=seed<<17;
    return (seed>>11)%below;
}
static void random_range(Machine *m, unsigned n, unsigned bits)
{
    static const unsigned types[]={UC,WC,WT,WP,WB};
    const unsigned shift=12+(unsigned)any(any(2) ? 10 : bits-12);
    uint64_t base=any(3) ? any(16*GIB) : any(1ull<<bits);
    if (n && any(2)) base=m->var[2*(unsigned)any(n)]^any(4*MIB); /* near an earlier one: overlaps */
    range(m,n,base&field_of(m)&~((1ull<<shift)-1),1ull<<shift,types[any(5)]);
    if (!any(8)) m->var[2*n+1]&=~0x800ull;
    if (!any(16)) m->var[2*n+1]&=~(1ull<<(30+any(bits-30)));     /* a hole above 1 GiB */
}
static int random_machines(void)
{
    static const unsigned widths[]={36,36,40,40,40,45,48,39};
    for (unsigned round=0;round<240;++round) {
        const unsigned bits=widths[any(8)];
        Machine *m=&cpu_a.m;
        machine(m,bits,bits>40 || any(3));
        m->cap=0x500|any(11);
        if (!any(6)) m->cap&=~0x100ull;
        m->def=(any(8) ? 0x800 : 0)|(any(6) ? 0x400 : 0)|(any(2) ? WB : UC);
        m->syscfg=any(32)<<18&~(1ull<<23);
        m->top=any(512)<<23; m->top2=4*GIB+(any(1024)<<23);
        for (unsigned i=0;i<11;++i) if (!any(3)) for (unsigned f=0;f<8;++f)
            m->fix[i]=(m->fix[i]&~(0xffull<<8*f))|(uint64_t)(any(2) ? WB : UC)<<8*f;
        for (unsigned i=0;i<(m->cap&0xff);++i) random_range(m,i,bits);
        if (!any(3)) iorr(m,0,any(8*GIB)&~(128*KIB-1),128*KIB,(unsigned)any(4));
        if (!any(4)) iorr(m,1,any(64)*GIB,GIB,(unsigned)any(4));
        if (any(2)) tseg(m,(any(384)<<23),8*MIB,0x6600|(unsigned)any(4)|(unsigned)any(4)<<4);
        const Place place={any(2) ? 3*GIB+(any(1000)<<12) : (any((1ull<<bits)-8*GIB)&~0xfffull)+4*GIB,0,(int)any(2),any(2) ? 0x9000 : 0,0};
        if (build(&cpu_a,place,100)) { fprintf(stderr,"round %u\n",round); return 1; }
        for (unsigned i=0;i<2000;++i) {
            const uint64_t pa=any(any(2) ? 8*GIB : 1ull<<bits)&~0xfffull;
            const Label l=label(m,pa);
            CHECK(l.seen==cpu_a.is[piece_of(&cpu_a,pa)].seen);
        }
        /* A second processor with other ranges, then writes on either. */
        IpMapCpu c[2];
        Cpu *p[2]={&cpu_a,&cpu_b};
        BOOLEAN flush=FALSE;
        w.exact=0;
        cpu_b.m=*m;
        const unsigned count=(unsigned)(m->cap&0xff);
        if (count) random_range(&cpu_b.m,count-1,bits);
        look(&cpu_b);
        OK(tell(&c[0],m)); OK(tell(&c[1],&cpu_b.m));
        CHECK(!ip_map_fit(&w.map,&c[1],&flush));
        w.cpus[1]=&cpu_b; w.n=2;
        w.cpu=c[1]; OK(walk());
        for (unsigned i=0;i<8;++i) {
            const unsigned who=(unsigned)any(2);
            Machine *q=&p[who]->m;
            uint32_t msr=0x2ff;
            uint64_t value=q->def^0x800;
            if (count && any(4)) {
                const unsigned n=(unsigned)any(count);
                const uint64_t base=q->var[2*n], mask=q->var[2*n+1];
                random_range(q,n,bits);
                msr=0x200+2*n+(unsigned)any(2);
                value=q->var[msr-0x200];
                q->var[2*n]=base; q->var[2*n+1]=mask;
            }
            if (guest_wrmsr(p[who],&c[who],msr,value,&flush)) { fprintf(stderr,"round %u, write %u\n",round,i); return 1; }
        }
    }
    return 0;
}

/* Do the hidden ranges have the type WB, by the tables of the manual? */
static int hidden_wb(const Machine *m)
{
    for (unsigned i=0;i<w.hiddens;++i)
        for (uint64_t at=0;at<w.hidden[i].bytes;at+=4*KIB)
            if ((label(m,w.hidden[i].start+at).seen&15)!=WB) return 0;
    return 1;
}
static uint32_t last_written; /* by go(), 0: nothing */
/* Write the registers of `from` in the order of ip_map_step() until they are those of `to`.
 * `end`: NULL, or the name it has to end with. */
static int go(Machine *from, Machine *to, const char *end)
{
    IpMapCpu now, want;
    IpMapStep step;
    uint32_t msr;
    last_written=0;
    OK(tell(&now,from)); OK(tell(&want,to));
    for (unsigned n=0;;++n) {
        CHECK(n<=3*8+11+1); /* a pair takes three writes at most */
        const IpMapCpu kept=now;
        const char *why=ip_map_step(&w.map,&now,&want,&step);
        CHECK(!memcmp(&kept,&now,sizeof now));
        if (why) { CHECK(end && is(why,end) && !step.msr); return 0; }
        if (!step.msr) break;
        if (step.msr<0x200+2*(from->cap&0xff)) { /* no valid pair of an old and a new register */
            const uint32_t pair=(step.msr-0x200)&~1u;
            if (step.msr&1) CHECK(!(step.value>>11&1) || from->var[pair]==to->var[pair]);
            else CHECK(!(from->var[pair+1]>>11&1) || from->var[pair+1]==to->var[pair+1]);
        }
        wrmsr(from,step.msr,step.value);
        last_written=step.msr;
        ip_map_cpu_set(&now,step.msr,step.value);
        CHECK(hidden_wb(from));
    }
    CHECK(!end);
    for (unsigned i=0;(msr=ip_map_cpu_msr(&now,i))!=0;++i) CHECK(rdmsr(from,msr)==rdmsr(to,msr));
    return 0;
}
/* From one set of MTRRs to another with E set: the block and the low page stay WB. */
static int steps(void)
{
    Machine desk, from, to;
    registers(&cpu_a.m,Desk,40,1);
    OK(build(&cpu_a,plain,0));
    desk=cpu_a.m;
    CHECK(hidden_wb(&desk));
    from=to=desk; OK(go(&from,&to,NULL));                                  /* nothing to write */
    from=to=desk; range(&to,5,20*GIB,GIB,UC); OK(go(&from,&to,NULL));      /* a new pair */
    range(&to,5,12*GIB,MIB,WT); OK(go(&from,&to,NULL));                    /* moved and made smaller */
    from=to=desk; range(&to,0,2*GIB,GIB,WB); range(&to,1,0,2*GIB,WB); OK(go(&from,&to,NULL)); /* the block changes its pair */
    from=to=desk; to.def=0xc06; to.var[1]=0; OK(go(&from,&to,NULL));       /* the default first */
    CHECK(last_written==0x201);
    from=to; to=desk; OK(go(&from,&to,NULL));                              /* and last on the way back */
    CHECK(last_written==0x2ff);
    from=to=desk; to.def=0xc06; range(&to,5,20*GIB,GIB,UC); OK(go(&from,&to,NULL)); /* free to choose: last */
    CHECK(last_written==0x2ff);
    from=to; to=desk; OK(go(&from,&to,NULL));                              /* both ways */
    CHECK(last_written==0x2ff);
    from=to=desk; to.fix[0]=0x1e1e1e1e1e1e181eull; OK(go(&from,&to,NULL)); /* a fixed range beside the low page */
    from=to=desk; range(&to,0,GIB,GIB,WB); OK(go(&from,&to,"MTRR NO ORDER")); /* its only pair, both registers */
    from=to=desk; to.var[1]=0; OK(go(&from,&to,"MTRR NO ORDER"));          /* a set that must not come */
    for (unsigned round=0;round<200;++round) {                             /* the pairs in any order */
        from=to=desk;
        for (unsigned i=7;i;--i) {
            const unsigned k=(unsigned)any(i+1);
            for (unsigned r=0;r<2;++r) {
                const uint64_t kept=to.var[2*i+r];
                to.var[2*i+r]=to.var[2*k+r]; to.var[2*k+r]=kept;
            }
        }
        if (go(&from,&to,NULL)) { fprintf(stderr,"round %u\n",round); return 1; }
    }
    return 0;
}

int main(void)
{
    static const struct { const char *name; int (*run)(void); } part[]={
        {"sizes",sizes},{"machines",machines},{"positions",positions},{"changes",changes},{"own type",own_type},{"steps",steps},{"threads",threads},{"traps",traps},
        {"checked",checked},{"hidden ranges",hidden_ranges},{"holes",holes},{"cost",cost},
        {"memory types",memory_types},{"random machines",random_machines}};
    for (unsigned i=0;i<sizeof part/sizeof part[0];++i)
        if (part[i].run()) { fprintf(stderr,"failed: %s\n",part[i].name); return 1; }
    puts("PASS: nested map over 36 to 48 bits, one memory type in every leaf on every processor, "
         "the hidden ranges nowhere in it, splits only, refusals change nothing.");
    return 0;
}
