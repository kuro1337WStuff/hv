/** @file The nested map of the hypervisor under the machine's own operating
 * system: every guest-physical address leads to the same system-physical
 * address, except those of the hypervisor's own memory.
 *
 * Pure: the caller gives memory and register values. Nothing here reads a
 * register, allocates, or keeps state of its own. Every refusal is a returned
 * name, NULL is success, and a refused call has changed no table.
 * Page numbers are physical pages of the APM volumes 1-5 PDF (24593 Rev. 3.46,
 * 24594 Rev. 3.39); "PPR" is 57896 Rev. 3.00, which covers Family 1Ah Model 44h B0 only.
 *
 * Reach. The guest-physical size is GuestPhysAddrSize, or PhysAddrSize where
 * that is zero (p. 1984); memory encryption, once enabled, takes PhysAddrReduction
 * bits off the physical size (pp. 702, 705, 1997). The map covers all of the
 * smaller one. The nested walk uses the paging mode of the host at VMRUN
 * (p. 1035). Four levels end at 48 bits, so more is refused, not cut off.
 *
 * Leaves are 1 GiB where Fn8000_0001_EDX[26] offers them (pp. 617, 1976; the
 * SVM feature list, pp. 1987-1988, has no bit of its own for nested tables), else
 * 2 MiB, and 4 KiB where the rules ask for it. Present, writable, user (without
 * U/S no guest access at all, p. 1039), executable. Accessed and dirty are set
 * beforehand, so that the processor has no reason to write to a table (p. 1036).
 *
 * Memory type. PAT, PCD and PWT are clear and select PA0 of the host's PAT, which
 * has to be WB. The MTRRs act on the system-physical address by themselves
 * (pp. 1039-1040), so WB is right for device ranges too. What the map has to do:
 * if a large page spans MTRR regions of different types, the type is undefined
 * (p. 690). A leaf therefore never covers two types.
 *
 * "Type" is here everything that Table 7-13 ties together (p. 698): the MTRR type
 * and whether the access goes to memory or to memory-mapped I/O. That depends on:
 *  - E clear: all UC, whatever the ranges say (p. 688);
 *  - the fixed ranges, before the variable ones (p. 690), and the overlap rules
 *    (p. 691). Where they leave the type undefined, a leaf stays inside one and
 *    the same set of overlapping registers;
 *  - Tom2ForceMemTypeWB: WB as default from 4 GiB to TOP_MEM2 (p. 525);
 *  - TOP_MEM, TOP_MEM2 and the IORRs, each with its enable bit (pp. 524, 698-702);
 *  - RdMem and WrMem of the fixed ranges. Firmware is told to hide them after use
 *    (PPR p. 202) and they then read as zero (p. 697), so while MtrrFixDramEn is
 *    set the first 2 MiB are always mapped by 4 KiB leaves;
 *  - TSeg and ASeg, whose type comes before that of the MTRRs (PPR pp. 40, 214;
 *    APM pp. 796-797).
 * The question is decided at the ends of these ranges that lie inside the leaf,
 * not by a walk over addresses: between two ends nothing can change. A mask with
 * holes breaks the rule for ranges (p. 687); such a range has many ends, and every
 * leaf it cuts is split without a closer look. Counting stops as soon as the result
 * exceeds the pages there are, so such a mask ends in a quick refusal.
 *
 * Several processors share one map. Each may have other MTRR values for a time.
 * ip_map_fit() splits what does not suit the values it is given, and nothing is
 * ever merged. A part of a leaf of one type has one type, so the map still suits
 * all values it was fitted to before. Hence the order: fit first, then WRMSR.
 * The two threads of a core can share these registers (PPR pp. 43, 126), so a write
 * by one makes the record of the other old. A record is therefore read again, with
 * the loop at ip_map_cpu_init(), right before each ip_map_write().
 *
 * The hypervisor's memory. An address in a hidden range leads to the page at the
 * same offset of the range's shown pages: ordinary zeroed pages, writable, no exit.
 * Known trace: the shown pages are guest memory at their own address as well. Who
 * writes to one of the two and searches for the echo finds it. Without it there
 * would be a hole or an exit instead. The shown pages adjoin the block, so that both
 * lie in the one range that the memory map calls reserved; anything else is refused.
 *
 * What the caller does:
 *  - every call that may change the map: with the lock held and no other processor
 *    in guest mode. It is not safe to change an upper entry in use (p. 624).
 *    ip_map_open_write() alone may be called while others run on the map;
 *  - *flush is only ever set. If it is, every processor that runs on the map
 *    flushes this guest's translations before its next VMRUN (Table 15-9, p. 1014);
 *  - the host runs with four-level paging and EFER.NXE = 1, otherwise NX is a
 *    reserved bit (p. 620); GMET and SSS in the VMCB stay off, since they give U/S
 *    another meaning (pp. 1041-1042);
 *  - the tables lie in WB memory (stock_memory_type.h) and in a hidden range.
 *
 * Not covered: MMIO configuration space and the APIC page are UC by address,
 * before the MTRRs (PPR p. 40); a leaf is not split around them. SMM code is not
 * subject to intercepts (p. 1023): if it changes an MTRR, nobody fits the map. A
 * guest that enables memory encryption is refused only where that changes the
 * reach; what the encryption bit of its page tables then means is not looked at.
 *
 * lab/tests/ip_map_test.c plays the machines. */
#ifndef HV_IP_MAP_H
#define HV_IP_MAP_H
#include "stock_npt_plan.h"       /* StockMtrr, stock_mtrr_type, StockNptPool */
#include "stock_npt_invalidate.h" /* stock_npt_edit_narrows */

/** Rights of a 4 KiB leaf. A present page can be read: W and X need R. */
enum { IpMapR=1, IpMapW=2, IpMapX=4 };
enum {
    IpMapHiddenMost=4,
    /** Places at which one MTRR set can cut leaves: one for each variable range,
     * IORR and TSeg, since a range is aligned to its size (p. 687) and so cuts at
     * most one leaf of each size; TOP_MEM, TOP_MEM2 and the first 2 MiB. Masks with
     * holes have no such bound. A guest that writes a new set register by register
     * passes through sets in between, and what they cut stays cut. */
    IpMapSetPlaces=STOCK_MTRR_MAX_VARIABLE+3+3,
    IpMapViewPages=64, /**< tables for all watches of a run: IpViewPages in ip_view.h */
    /** The reserve that the loader asks ip_map_pages() for, and the look program with it: 16 leaves
     * for hidden pages, one more MTRR set, and the watches. */
    IpMapLaterPlaces=16+IpMapSetPlaces+IpMapViewPages,
    /** Most table pages ever asked for: 4 GiB of them. 48 bits in 2 MiB leaves
     * take 1 GiB. */
    IpMapPagesMost=1<<20
};
/** Entry bits (pp. 613, 616-617): P, R/W, U/S, A; a leaf has D too. */
#define IP_MAP_TABLE 0x27ull
#define IP_MAP_LEAF  0x67ull
#define IP_MAP_PS    0x80ull
/** SYSCFG bits (p. 524). */
#define IP_MAP_FIX_DRAM (1ull<<18)
#define IP_MAP_VAR_DRAM (1ull<<20)
#define IP_MAP_TOM2     (1ull<<21)
#define IP_MAP_TOM2_WB  (1ull<<22)
#define IP_MAP_ENCRYPT  (1ull<<23|1ull<<26)
/** Address field of TOP_MEM and TOP_MEM2 (p. 701). */
#define IP_MAP_TOP      0x000fffffff800000ull

/** What one processor says about physical memory. Filled by ip_map_cpu_init()
 * and ip_map_cpu_set(); registers as RDMSR gives them. `mtrr` follows from
 * them and can be given to stock_memory_type.h. */
typedef struct {
    UINT32 fn80000001_edx, fn80000008_eax;
    UINT32 fn8000001f_ebx; /**< 0 where the processor lacks the function */
    UINT64 pat;            /**< the HOST's PAT, MSR 277h */
    UINT64 cap, def, syscfg, top, top2;
    UINT64 iorr[4];        /**< base 0, mask 0, base 1, mask 1 */
    UINT64 smm[2];         /**< SMM_ADDR, SMM_MASK */
    StockMtrr mtrr;
} IpMapCpu;

/** Memory of the hypervisor: guest accesses to [start, start+bytes) reach
 * [shown, shown+bytes). System-physical, multiples of 4 KiB. The caller has
 * zeroed the shown pages and never uses them itself. */
typedef struct { UINT64 start, bytes, shown; } IpMapHidden;

/** The map. `root` is the value for N_CR3, 0 until a build has succeeded. */
typedef struct {
    StockNptPool pool;
    UINT64 root;
    UINT64 reach;   /**< first address that is not mapped */
    BOOLEAN page1g; /**< 1 GiB leaves may be used */
    UINT32 hiddens;
    IpMapHidden hidden[IpMapHiddenMost];
} IpMap;

/** What ip_map_check() counted. */
typedef struct {
    UINT64 leaves[3]; /**< of 4 KiB, 2 MiB, 1 GiB */
    UINT64 absent;    /**< of the 4 KiB ones: rights 0 */
    UINT32 tables;
} IpMapSeen;

/** Where the value of an MSR is kept; NULL: it has no part in memory types on
 * this processor. MSR numbers: pp. 1229-1230, SMM: PPR pp. 213-214. */
static inline UINT64 *ip_map_cpu_slot(IpMapCpu *c, UINT32 msr)
{
    if (msr==0xfe) return &c->cap;
    if (msr==0x2ff) return &c->def;
    if (msr>=0x200 && msr<0x200+2*STOCK_MTRR_MAX_VARIABLE && msr-0x200<2*c->mtrr.count)
        return msr&1 ? &c->mtrr.mask[(msr-0x200)>>1] : &c->mtrr.base[(msr-0x200)>>1];
    if (c->cap&0x100) {
        if (msr==0x250) return &c->mtrr.fixed[0];
        if (msr==0x258 || msr==0x259) return &c->mtrr.fixed[msr-0x257];
        if (msr>=0x268 && msr<=0x26f) return &c->mtrr.fixed[msr-0x265];
    }
    if (msr==0xc0010010u) return &c->syscfg;
    if (msr>=0xc0010016u && msr<=0xc0010019u) return &c->iorr[msr-0xc0010016u];
    if (msr==0xc001001au) return &c->top;
    if (msr==0xc001001du) return &c->top2;
    if (msr==0xc0010112u || msr==0xc0010113u) return &c->smm[msr-0xc0010112u];
    return NULL;
}

/** Start a processor's record: CPUID Fn8000_0001_EDX, Fn8000_0008_EAX,
 * Fn8000_001F_EBX (0 without that function) and the host's PAT. The MSRs
 * follow, in this order:
 *   for (i=0;(msr=ip_map_cpu_msr(&c,i))!=0;++i) ip_map_cpu_set(&c,msr,value);
 * with value 0 for an MSR that cannot be read. */
static inline void ip_map_cpu_init(IpMapCpu *c, UINT32 fn80000001_edx, UINT32 fn80000008_eax,
                                   UINT32 fn8000001f_ebx, UINT64 pat)
{
    volatile UINT8 *bytes=(volatile UINT8 *)c; /* freestanding image: no memset call */
    for (UINTN i=0;i<sizeof(*c);++i) bytes[i]=0;
    c->fn80000001_edx=fn80000001_edx; c->fn80000008_eax=fn80000008_eax;
    c->fn8000001f_ebx=fn8000001f_ebx; c->pat=pat;
    c->mtrr.phys_bits=(UINT8)fn80000008_eax;
}

/** The MSR to read as number i, 0 after the last. The first is MTRRcap, which
 * decides how many follow. None without MTRRs (Fn8000_0001_EDX[12], p. 1976). */
static inline UINT32 ip_map_cpu_msr(const IpMapCpu *c, unsigned i)
{
    static const UINT32 always[]={0xfe,0x2ff,0xc0010010u,0xc0010016u,0xc0010017u,0xc0010018u,0xc0010019u,
                                  0xc001001au,0xc001001du,0xc0010112u,0xc0010113u};
    static const UINT32 fixed[]={0x250,0x258,0x259,0x268,0x269,0x26a,0x26b,0x26c,0x26d,0x26e,0x26f};
    if (!(c->fn80000001_edx&(1u<<12))) return 0;
    if (i<sizeof always/sizeof always[0]) return always[i];
    i-=sizeof always/sizeof always[0];
    if (c->cap&0x100) {
        if (i<sizeof fixed/sizeof fixed[0]) return fixed[i];
        i-=sizeof fixed/sizeof fixed[0];
    }
    return i<2*c->mtrr.count ? 0x200+i : 0;
}

/** Record the value of an MSR; one without a part in memory types is ignored. */
static inline void ip_map_cpu_set(IpMapCpu *c, UINT32 msr, UINT64 value)
{
    UINT64 *slot=ip_map_cpu_slot(c,msr);
    if (!slot) return;
    *slot=value;
    c->mtrr.count=(c->cap&0xff)<STOCK_MTRR_MAX_VARIABLE ? (UINT32)(c->cap&0xff) : STOCK_MTRR_MAX_VARIABLE;
    c->mtrr.enabled=(c->def>>11)&1;
    c->mtrr.fixed_enabled=(c->def>>10)&(c->cap>>8)&1;
    c->mtrr.default_type=(UINT8)c->def;
    c->mtrr.tom2=(c->syscfg&IP_MAP_TOM2) && (c->syscfg&IP_MAP_TOM2_WB) ? c->top2&IP_MAP_TOP : 0;
}

/** The recorded value, 0 for an MSR that is not kept. */
static inline UINT64 ip_map_cpu_get(IpMapCpu *c, UINT32 msr)
{
    const UINT64 *slot=ip_map_cpu_slot(c,msr);
    return slot ? *slot : 0;
}

/** Address bits that the map covers. */
static inline unsigned ip_map_reach_bits(const IpMapCpu *c)
{
    const unsigned guest=(c->fn80000008_eax>>16)&0xff;
    unsigned bits=c->fn80000008_eax&0xff;
    if (c->syscfg&IP_MAP_ENCRYPT) bits-=(c->fn8000001f_ebx>>6)&0x3f;
    return guest && guest<bits ? guest : bits;
}

static inline BOOLEAN ip_map_page1g(const IpMapCpu *c) { return (c->fn80000001_edx>>26)&1; }

/** May a map be made for this processor at all? NULL, or why not. */
static inline const char *ip_map_cpu_refused(const IpMapCpu *c)
{
    const unsigned bits=ip_map_reach_bits(c);
    if (!(c->fn80000001_edx&(1u<<12))) return "MAP WITHOUT MTRR";
    if ((c->cap&0xff)>STOCK_MTRR_MAX_VARIABLE) return "MAP MTRR COUNT";
    if (c->mtrr.phys_bits>52 || bits<36 || bits>48) return "MAP ADDRESS SIZE";
    if ((c->pat&0xff)!=StockMtrrWb) return "MAP HOST PAT";
    return NULL;
}

/** Range i of this processor: the variable MTRRs, two IORRs, TSeg. An address
 * lies in it if it agrees with *base in all bits of *mask (pp. 687, 700, 796).
 * @return FALSE if the range is not in use. */
static inline BOOLEAN ip_map_range(const IpMapCpu *c, unsigned i, UINT64 *base, UINT64 *mask)
{
    const StockMtrr *m=&c->mtrr;
    const UINT64 field=stock_mtrr_field(m);
    if (i<m->count) {
        *base=m->base[i]; *mask=m->mask[i]&field;
        return m->enabled && (m->mask[i]&0x800);
    }
    i-=m->count;
    if (i<2) {
        *base=c->iorr[2*i]; *mask=c->iorr[2*i+1]&field;
        return (c->syscfg&IP_MAP_VAR_DRAM) && (c->iorr[2*i+1]&0x800);
    }
    *base=c->smm[0]; *mask=c->smm[1]&field&~0x1ffffull;
    return (c->smm[1]>>1)&1;
}

/** The type of the 4 KiB page at pa, as one number that is only good for
 * comparing: bits 7:0 the MTRR type; 39:8 the registers that overlap, where the
 * manual leaves the result undefined; 40 memory, not I/O; 43:41 in an IORR or
 * TSeg; 44 in ASeg. The first 1 MiB counts as I/O unless MtrrFixDramEn is set
 * (p. 697), and then no large leaf gets there.
 * What SYSCFG bit 22 does without bit 21 is not said (p. 525): with E set, the
 * default type below TOP_MEM2 may then be WB or that of MTRRdefType. 45 marks a
 * page there that no variable range covers. */
static inline UINT64 ip_map_type(const IpMapCpu *c, UINT64 pa)
{
    const unsigned count=c->mtrr.count;
    UINT64 type=stock_mtrr_type(&c->mtrr,pa), base, mask;
    const BOOLEAN undefined=type==StockMtrrMixed;
    BOOLEAN unsaid=c->mtrr.enabled && (c->syscfg&(IP_MAP_TOM2|IP_MAP_TOM2_WB))==IP_MAP_TOM2_WB &&
                   pa>=0x100000000ull && pa<(c->top2&IP_MAP_TOP);
    for (unsigned i=undefined || unsaid ? 0 : count;i<count+3;++i) {
        if (!ip_map_range(c,i,&base,&mask) || ((pa^base)&mask)) continue;
        if (i>=count) { type|=1ull<<(41+i-count); continue; }
        if (undefined) type|=1ull<<(8+i);
        unsaid=FALSE;
    }
    if (unsaid) type|=1ull<<45;
    if (pa>=0x100000 && (pa<0x100000000ull ? (c->syscfg&IP_MAP_VAR_DRAM) && pa<(c->top&IP_MAP_TOP)
                                           : (c->syscfg&IP_MAP_TOM2) && pa<(c->top2&IP_MAP_TOP)))
        type|=1ull<<40;
    if ((c->smm[1]&1) && pa>=0xa0000 && pa<0xc0000) type|=1ull<<44;
    return type;
}

/** Does the block of 1<<shift bytes at pa, a multiple of its size, have one
 * type on this processor? Never TRUE wrongly; FALSE without need only for a
 * mask with holes and for the first 2 MiB (see the top of this file). */
static inline BOOLEAN ip_map_one_type(const IpMapCpu *c, UINT64 pa, unsigned shift)
{
    const UINT64 size=1ull<<shift;
    if (shift==12) return TRUE;
    const UINT64 first=ip_map_type(c,pa);
    if (!pa) {
        /* Table 7-7: 64 KiB, 16 KiB, 4 KiB fields; the last step is 1 MiB. */
        if (c->syscfg&IP_MAP_FIX_DRAM) return FALSE;
        for (UINT64 at=0x10000;at<=0x100000;at+=at<0x80000 ? 0x10000 : at<0xc0000 ? 0x4000 : 0x1000)
            if (ip_map_type(c,at)!=first) return FALSE;
    }
    for (unsigned i=0;i<3;++i) {
        const UINT64 top=i==0 ? 0x100000000ull : (i==1 ? c->top : c->top2)&IP_MAP_TOP;
        if (top>pa && top-pa<size && ip_map_type(c,top)!=first) return FALSE;
    }
    for (unsigned i=0;i<c->mtrr.count+3;++i) {
        UINT64 base, mask;
        if (!ip_map_range(c,i,&base,&mask) || ((pa^base)&mask&~(size-1))) continue;
        const UINT64 inside=mask&(size-1), least=inside&(0-inside);
        if (!inside) continue;                /* covers the whole block */
        if (inside!=size-least) return FALSE; /* holes: more than one piece */
        const UINT64 start=pa|(base&inside), end=start+least;
        if (ip_map_type(c,start)!=first || (end-pa<size && ip_map_type(c,end)!=first)) return FALSE;
    }
    return TRUE;
}

/** Where the block of 1<<shift bytes at gpa leads. FALSE if one leaf cannot
 * do it: the block is partly hidden, or its shown pages are not aligned. */
static inline BOOLEAN ip_map_target(const IpMap *map, UINT64 gpa, unsigned shift, UINT64 *hpa)
{
    const UINT64 size=1ull<<shift;
    *hpa=gpa;
    for (UINT32 i=0;i<map->hiddens;++i) {
        const IpMapHidden *h=&map->hidden[i];
        if (!stock_npt_overlap(gpa,size,h->start,h->bytes)) continue;
        *hpa=h->shown+(gpa-h->start);
        return gpa>=h->start && size<=h->bytes-(gpa-h->start) && !(*hpa&(size-1));
    }
    return TRUE;
}

static inline BOOLEAN ip_map_leaf_size(const IpMap *map, unsigned shift)
{
    return shift<30 || (shift==30 && map->page1g);
}

/** Table pages that are not in use. */
static inline UINT32 ip_map_room(const IpMap *map) { return map->pool.pages-map->pool.used; }

/** Fill a table whose entries cover 1<<shift bytes each, and all below it.
 * @param table NULL: write nothing, only count, and stop once there is no room.
 * @param one   the whole table leads to the block at hpa, which has one type:
 *              nothing in it needs another look.
 * @return the table pages below this one. The pool must hold them. */
static inline UINT64 ip_map_make(IpMap *map, const IpMapCpu *c, UINT64 *table, UINT64 gpa, UINT64 hpa,
                                 unsigned shift, BOOLEAN one)
{
    UINT64 pages=0;
    if (!table && one && ip_map_leaf_size(map,shift)) return 0;
    for (unsigned i=0;i<512;++i) {
        const UINT64 at=gpa+((UINT64)i<<shift);
        UINT64 to=hpa+((UINT64)i<<shift), entry=0;
        if (at<map->reach) {
            const BOOLEAN whole=one || (ip_map_target(map,at,shift,&to) && ip_map_one_type(c,to,shift));
            if (whole && ip_map_leaf_size(map,shift)) entry=to|IP_MAP_LEAF|(shift>12 ? IP_MAP_PS : 0);
            else {
                UINT64 *lower=table ? stock_npt_pool_take(&map->pool,&entry) : NULL;
                pages+=1+ip_map_make(map,c,lower,at,to,shift-9,whole);
                entry|=IP_MAP_TABLE;
            }
        }
        if (table) table[i]=entry;
        else if (pages>ip_map_room(map)) break;
    }
    return pages;
}

/** How many table pages to ask for, before there is any memory: enough for
 * every position of the hidden ranges, the tables themselves included.
 * @param hidden bytes of all hidden ranges together, WITHOUT the tables.
 * @param ranges number of hidden ranges.
 * @param places reserve: 4 KiB leaves that ip_map_leaf() may have to cut out
 *               later, plus IpMapSetPlaces for each further MTRR set. */
static inline const char *ip_map_pages(const IpMapCpu *c, UINT64 hidden, UINT32 ranges, UINT32 places,
                                       UINT32 *pages)
{
    IpMap map;
    const char *why=ip_map_cpu_refused(c);
    if (why) return why;
    map.reach=1ull<<ip_map_reach_bits(c); map.page1g=ip_map_page1g(c); map.hiddens=0;
    map.pool.pages=IpMapPagesMost; map.pool.used=0;
    if (!ranges || ranges>IpMapHiddenMost || (hidden&0xfff) || hidden>map.reach) return "MAP HIDDEN RANGE";
    /* A cut splits at most a 1 GiB and a 2 MiB leaf. A range of b bytes touches
     * at most b/2 MiB + 2 blocks of 2 MiB, the same with 1 GiB. */
    const UINT64 least=1+ip_map_make(&map,c,NULL,0,0,39,FALSE)+(UINT64)places*(map.page1g ? 2 : 1);
    UINT64 all=least, before;
    do {
        before=all;
        const UINT64 bytes=hidden+(before<<12);
        all=least+(bytes>>21)+2*ranges+(map.page1g ? (bytes>>30)+2*ranges : 0);
    } while (all!=before);
    if (all>IpMapPagesMost) return "MAP PAGES OUT";
    *pages=(UINT32)all;
    return NULL;
}

/** The hidden ranges and the pool of a map: whole pages inside the reach, no
 * overlap, the tables hidden, and all shown pages in one piece with the range
 * that holds the tables. */
static inline const char *ip_map_hidden_refused(const IpMap *map)
{
    const UINT64 tables=(UINT64)map->pool.pages<<12;
    const IpMapHidden *home=NULL;
    for (UINT32 i=0;i<map->hiddens;++i) {
        const IpMapHidden *h=&map->hidden[i];
        if (!h->bytes || ((h->start|h->bytes|h->shown)&0xfff) || h->bytes>map->reach ||
            h->start>map->reach-h->bytes || h->shown>map->reach-h->bytes) return "MAP HIDDEN RANGE";
        for (UINT32 j=0;j<map->hiddens;++j) {
            const IpMapHidden *o=&map->hidden[j];
            if (stock_npt_overlap(h->shown,h->bytes,o->start,o->bytes)) return "MAP HIDDEN RANGE";
            if (j<i && (stock_npt_overlap(h->start,h->bytes,o->start,o->bytes) ||
                        stock_npt_overlap(h->shown,h->bytes,o->shown,o->bytes))) return "MAP HIDDEN RANGE";
        }
        if (map->pool.phys>=h->start && tables<=h->bytes && map->pool.phys-h->start<=h->bytes-tables) home=h;
    }
    if (!home || (map->pool.phys&0xfff)) return "MAP TABLES OUTSIDE BLOCK";
    UINT64 low=home->start, high=low+home->bytes;
    for (UINT32 i=0;i<2*map->hiddens*map->hiddens;++i) {
        const IpMapHidden *h=&map->hidden[i%map->hiddens];
        if (h->shown+h->bytes==low) low=h->shown;
        if (h->shown==high) high+=h->bytes;
        if (h->start+h->bytes==low) low=h->start;
        if (h->start==high) high+=h->bytes;
    }
    for (UINT32 i=0;i<map->hiddens;++i)
        if (map->hidden[i].shown<low || map->hidden[i].shown>=high) return "SHOWN PAGES APART";
    return NULL;
}

/** Build the map for one processor. The others follow with ip_map_fit().
 * @param pool the table pages, contents of no matter. All of them belong to the
 *             map from now on; what the build leaves is the reserve.
 * @return NULL, and map->root is the value for N_CR3; else the refusal, with
 *         map->root = 0 and no table page touched. */
static inline const char *ip_map_build(IpMap *map, const IpMapCpu *c, const IpMapHidden *hidden,
                                       UINT32 hiddens, StockNptPool pool)
{
    const char *why=ip_map_cpu_refused(c);
    UINT64 root;
    map->root=0;
    if (why) return why;
    if (hiddens>IpMapHiddenMost) return "MAP HIDDEN RANGE";
    map->reach=1ull<<ip_map_reach_bits(c); map->page1g=ip_map_page1g(c);
    map->pool=pool; map->pool.used=0;
    map->hiddens=hiddens;
    for (UINT32 i=0;i<hiddens;++i) map->hidden[i]=hidden[i];
    why=ip_map_hidden_refused(map);
    if (why) return why;
    if (1+ip_map_make(map,c,NULL,0,0,39,FALSE)>pool.pages) return "MAP PAGES OUT";
    ip_map_make(map,c,stock_npt_pool_take(&map->pool,&root),0,0,39,FALSE);
    map->root=root;
    return NULL;
}

/** Replace a large leaf of 1<<shift bytes by a table of 512 smaller ones that
 * lead to the same addresses with the same rights. Takes one table page. */
static inline void ip_map_split(IpMap *map, UINT64 *slot, unsigned shift)
{
    UINT64 next, *lower=stock_npt_pool_take(&map->pool,&next);
    const UINT64 leaf=shift==21 ? *slot&~IP_MAP_PS : *slot;
    for (unsigned i=0;i<512;++i) lower[i]=leaf+((UINT64)i<<(shift-9));
    *slot=next|IP_MAP_TABLE;
}

/** Table pages it takes to split the leaf at hpa, 1 GiB or 2 MiB, until every
 * part has one type. */
static inline UINT64 ip_map_cut(const IpMapCpu *c, UINT64 hpa, unsigned shift)
{
    if (ip_map_one_type(c,hpa,shift)) return 0;
    UINT64 pages=1;
    if (shift==30) for (unsigned i=0;i<512;++i) pages+=!ip_map_one_type(c,hpa+((UINT64)i<<21),21);
    return pages;
}

/** Split the leaves below `table` that have more than one type on c.
 * @param split FALSE: change nothing, only count, and stop once there is no room.
 * @return the table pages it takes (counted only when split is FALSE). */
static inline UINT64 ip_map_suit(IpMap *map, const IpMapCpu *c, UINT64 *table, UINT64 gpa, unsigned shift,
                                 BOOLEAN split)
{
    UINT64 pages=0, to;
    for (unsigned i=0;i<512;++i) {
        const UINT64 at=gpa+((UINT64)i<<shift);
        if (at>=map->reach || (!split && pages>ip_map_room(map))) break;
        if (table[i]&IP_MAP_PS) {
            const UINT64 frame=table[i]&STOCK_NPT_FRAME;
            if (!split) { pages+=ip_map_cut(c,frame,shift); continue; }
            if (ip_map_one_type(c,frame,shift)) continue;
            ip_map_split(map,&table[i],shift);
        } else if (ip_map_target(map,at,shift,&to) && to==at && ip_map_one_type(c,at,shift)) continue;
        if (shift>21)
            pages+=ip_map_suit(map,c,stock_npt_pool_at(&map->pool,table[i]&STOCK_NPT_FRAME),at,shift-9,split);
    }
    return pages;
}

/** Would the map stay as it is for these values, with `value` in `msr`? Then no processor
 * has to be held for it. Also TRUE for values that ip_map_fit() refuses.
 * @param msr 0: the values as they are. */
static inline BOOLEAN ip_map_suits(IpMap *map, IpMapCpu *c, UINT32 msr, UINT64 value)
{
    const UINT64 old=ip_map_cpu_get(c,msr);
    ip_map_cpu_set(c,msr,value);
    const BOOLEAN suits=ip_map_cpu_refused(c) ||
                        !ip_map_suit(map,c,stock_npt_pool_at(&map->pool,map->root),0,39,FALSE);
    ip_map_cpu_set(c,msr,old);
    return suits;
}

/** Make the map suit these values as well: for a processor that joins, and for
 * one whose MTRRs are about to change. Splits only. */
static inline const char *ip_map_fit(IpMap *map, const IpMapCpu *c, BOOLEAN *flush)
{
    const char *why=ip_map_cpu_refused(c);
    if (why) return why;
    if (!map->root || map->reach!=1ull<<ip_map_reach_bits(c) || (map->page1g && !ip_map_page1g(c)))
        return "MAP PROCESSOR DIFFERS";
    UINT64 *top=stock_npt_pool_at(&map->pool,map->root);
    const UINT64 pages=ip_map_suit(map,c,top,0,39,FALSE);
    if (!pages) return NULL;
    if (pages>ip_map_room(map)) return "MAP PAGES OUT";
    ip_map_suit(map,c,top,0,39,TRUE);
    *flush=TRUE;
    return NULL;
}

/** The guest writes an MSR: call this before the WRMSR. Any MSR may be given;
 * one without a part in memory types changes nothing. If the WRMSR faults, the
 * caller puts the old value back with ip_map_cpu_set(); the splits stay.
 * @param c the record of the processor that writes, just read from its registers:
 *          the other thread of its core may have changed them. It holds the new
 *          value after success and the old one after a refusal. */
static inline const char *ip_map_write(IpMap *map, IpMapCpu *c, UINT32 msr, UINT64 value, BOOLEAN *flush)
{
    if (msr==0xfe || !ip_map_cpu_slot(c,msr)) return NULL; /* MTRRcap is read-only: the WRMSR faults (p. 688) */
    const UINT64 old=ip_map_cpu_get(c,msr);
    ip_map_cpu_set(c,msr,value);
    const char *why=ip_map_fit(map,c,flush);
    if (why) ip_map_cpu_set(c,msr,old);
    return why;
}

/** Is every hidden range still WB memory with these values? The VMCB "should be mapped as
 * writeback (WB) memory" (p. 985), and it lies in one. The loader has asked the same
 * before the first entry; this is for a guest that writes a register afterwards.
 * @param c the record with the new value, before the WRMSR. E is set in it: ip_msr.h
 *          holds a write back that clears it.
 * @return NULL; "MTRR OVER BLOCK" if a range or the default type gives a hidden page
 *         another type. */
static inline const char *ip_map_own_type(const IpMap *map, const IpMapCpu *c)
{
    for (UINT32 i=0;i<map->hiddens;++i)
        for (UINT64 at=0;at<map->hidden[i].bytes;at+=0x1000)
            /* bits 4:3 of a fixed range are RdMem and WrMem (p. 696) */
            if ((stock_mtrr_type(&c->mtrr,map->hidden[i].start+at)&7)!=StockMtrrWb) return "MTRR OVER BLOCK";
    return NULL;
}

/** One write on the way from one set of MTRRs to another. */
typedef struct { UINT32 msr; UINT64 value; } IpMapStep;

/** The next WRMSR on the way from `now` to `want`, with E set all the time. After each of
 * them the hidden ranges are WB. A pair of which both registers change is off while its base
 * is written (V, p. 686); MTRRdefType comes last if it can. The sets in between suit no map:
 * no processor that shares the registers may be in guest mode.
 * @param now  what the registers hold; the same again on return.
 * @param step msr is 0 when there is nothing left to write.
 * @return NULL; "MTRR NO ORDER": each write that is left would take WB from a hidden range. */
static inline const char *ip_map_step(const IpMap *map, IpMapCpu *now, IpMapCpu *want, IpMapStep *step)
{
    BOOLEAN left=FALSE;
    UINT32 msr;
    step->msr=0; step->value=0;
    for (int last=0;last<2;++last)
        for (unsigned i=0;(msr=ip_map_cpu_msr(now,i))!=0;++i) {
            const UINT64 old=ip_map_cpu_get(now,msr);
            UINT64 value=ip_map_cpu_get(want,msr);
            if (value==old || (msr==0x2ff)!=last) continue;
            left=TRUE;
            if (msr>=0x200 && msr<0x200+2*STOCK_MTRR_MAX_VARIABLE) {
                const UINT32 other=msr^1;
                const BOOLEAN both=ip_map_cpu_get(now,other)!=ip_map_cpu_get(want,other);
                const UINT32 on=(UINT32)(ip_map_cpu_get(now,msr|1)>>11)&1;
                if (both && (msr&1)!=on) continue; /* the other one first */
                if (both && on) value&=~0x800ull;
            }
            ip_map_cpu_set(now,msr,value);
            const BOOLEAN kept=!ip_map_own_type(map,now);
            ip_map_cpu_set(now,msr,old);
            if (!kept) continue;
            step->msr=msr; step->value=value;
            return NULL;
        }
    return left ? "MTRR NO ORDER" : NULL;
}

/** The entry of the 4 KiB leaf at gpa. Larger leaves on the way are split. */
static inline const char *ip_map_leaf(IpMap *map, UINT64 gpa, UINT64 **slot, BOOLEAN *flush)
{
    if (!map->root || gpa>=map->reach) return "MAP ADDRESS";
    UINT64 *table=stock_npt_pool_at(&map->pool,map->root);
    for (unsigned shift=39;shift>12;shift-=9) {
        UINT64 *entry=&table[(gpa>>shift)&511];
        if (*entry&IP_MAP_PS) {
            /* All that is still to split, so that no refusal comes half-way. */
            if ((shift-12)/9>ip_map_room(map)) return "MAP PAGES OUT";
            ip_map_split(map,entry,shift);
            *flush=TRUE;
        }
        table=stock_npt_pool_at(&map->pool,*entry&STOCK_NPT_FRAME);
    }
    *slot=&table[(gpa>>12)&511];
    return NULL;
}

/** Set the rights of the 4 KiB page at gpa: a sum of IpMapR, IpMapW, IpMapX, or
 * 0 for not present. The target never changes. Asks for a flush when something is
 * taken away (p. 1014); more rights need none (p. 624), and an entry that was not
 * present is in no TLB (p. 618). */
static inline const char *ip_map_rights(IpMap *map, UINT64 gpa, unsigned rights, BOOLEAN *flush)
{
    UINT64 *slot;
    if (rights>7 || (rights && !(rights&IpMapR))) return "MAP RIGHTS";
    const char *why=ip_map_leaf(map,gpa,&slot,flush);
    if (why) return why;
    const UINT64 entry=(*slot&STOCK_NPT_FRAME)|0x24|(rights&IpMapR ? 1 : 0)|(rights&IpMapW ? 0x42 : 0)|
                       (rights&IpMapX ? 0 : STOCK_NPT_NX);
    if (stock_npt_edit_narrows(*slot,entry)) *flush=TRUE;
    *(volatile UINT64 *)slot=entry;
    return NULL;
}

/** Make a readable 4 KiB page writable as well, with the lock held, while other processors
 * may run on the map. That is safe because one aligned quadword of the last level changes, and
 * only towards more rights: no table is split, nothing is taken away, the target stays. No
 * flush is needed (p. 624). A processor can use an old translation without the right for a
 * while; its write is a nested page fault then, and the caller has to be ready for it.
 * @return NULL; "MAP ADDRESS"; "MAP PAGE LARGE": a larger leaf covers the page; "MAP RIGHTS":
 *         the page is not present. A refusal has changed nothing. */
static inline const char *ip_map_open_write(IpMap *map, UINT64 gpa)
{
    if (!map->root || gpa>=map->reach) return "MAP ADDRESS";
    UINT64 *table=stock_npt_pool_at(&map->pool,map->root);
    for (unsigned shift=39;shift>12;shift-=9) {
        const UINT64 entry=table[(gpa>>shift)&511];
        if (entry&IP_MAP_PS) return "MAP PAGE LARGE";
        table=stock_npt_pool_at(&map->pool,entry&STOCK_NPT_FRAME);
    }
    volatile UINT64 *slot=&table[(gpa>>12)&511];
    if (!(*slot&1)) return "MAP RIGHTS";
    *slot|=0x42; /* R/W, and D as ip_map_rights() sets it */
    return NULL;
}

/** ip_map_check() for one table and all below it. */
static inline const char *ip_map_check_table(const IpMap *map, const IpMapCpu *c, UINT64 phys, UINT64 gpa,
                                             unsigned shift, BOOLEAN one, IpMapSeen *seen)
{
    const UINT64 *table=stock_npt_pool_at(&map->pool,phys), size=1ull<<shift;
    if (!table || (phys-map->pool.phys)>>12>=map->pool.used) return "MAP BROKEN";
    ++seen->tables;
    for (unsigned i=0;i<512;++i) {
        const UINT64 at=gpa+((UINT64)i<<shift), entry=table[i], frame=entry&STOCK_NPT_FRAME;
        const char *why;
        UINT64 to;
        if (at>=map->reach) {
            if (entry) return "MAP BROKEN";
            continue;
        }
        if (shift>12 && !(entry&IP_MAP_PS)) {
            if ((entry&~STOCK_NPT_FRAME)!=IP_MAP_TABLE) return "MAP BROKEN";
            why=ip_map_check_table(map,c,frame,at,shift-9,one || ip_map_one_type(c,at,shift),seen);
            if (why) return why;
            continue;
        }
        if (stock_npt_overlap(frame,size,map->pool.phys,(UINT64)map->pool.pages<<12)) return "HV MEMORY VISIBLE";
        for (UINT32 h=0;h<map->hiddens;++h)
            if (stock_npt_overlap(frame,size,map->hidden[h].start,map->hidden[h].bytes)) return "HV MEMORY VISIBLE";
        if (shift>12 ? !ip_map_leaf_size(map,shift) || (entry&~STOCK_NPT_FRAME)!=(IP_MAP_LEAF|IP_MAP_PS)
                     : (entry&~STOCK_NPT_FRAME&~STOCK_NPT_NX&~0x43ull)!=0x24 ||
                       ((entry&0x42) && (entry&0x43)!=0x43)) return "MAP BROKEN";
        if (!ip_map_target(map,at,shift,&to) || to!=frame) return "MAP WRONG FRAME";
        if (!(one && frame==at) && !ip_map_one_type(c,frame,shift)) return "MAP TWO TYPES";
        ++seen->leaves[(shift-12)/9];
        if (!(entry&1)) ++seen->absent;
    }
    return NULL;
}

/** Walk the whole map as it stands in memory and prove for every entry: no leaf
 * covers a hidden page or a table ("HV MEMORY VISIBLE"), every address below the
 * reach leads where it should, nothing above it, WB, no bit that is not meant,
 * and one memory type per leaf on processor c. *seen is complete only if the
 * result is NULL. */
static inline const char *ip_map_check(const IpMap *map, const IpMapCpu *c, IpMapSeen *seen)
{
    seen->leaves[0]=seen->leaves[1]=seen->leaves[2]=seen->absent=0; seen->tables=0;
    const char *why=ip_map_check_table(map,c,map->root,0,39,FALSE,seen);
    if (why) return why;
    return seen->tables==map->pool.used ? NULL : "MAP BROKEN";
}
#endif
