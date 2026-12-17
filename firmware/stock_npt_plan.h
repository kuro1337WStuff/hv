/** @file Leaf-size and ownership policy of a nested page table. Pure: the
 * caller supplies the MTRR register values, the ownership view and the
 * table pages; nothing here reads an MSR or CPUID.
 *
 * Rules (Figure 5 panels A and C):
 *  - a leaf is 1 GiB, 2 MiB or 4 KiB (AMD64 APM Vol. 2 §5.3.3-5.3.5);
 *  - a large leaf never spans host frames of differing MTRR memory type
 *    (§7.7.4 "Large Page Sizes": the effective type is undefined otherwise);
 *  - a large leaf never spans two owners, and no leaf of any size names a
 *    frame the hypervisor keeps private;
 *  - the frame of a leaf is derived from the view, never taken from a
 *    caller or from a table.
 * Address domains: gpa = guest-physical, hpa = system-physical (what the
 * nested entry holds and what the MTRRs describe, §15.25.9). */
#ifndef HV_STOCK_NPT_PLAN_H
#define HV_STOCK_NPT_PLAN_H
#include "stock_npt_fault.h"

#define STOCK_NPT_NX    (1ull<<63)
#define STOCK_NPT_FRAME 0x000ffffffffff000ull
#define STOCK_MTRR_MAX_VARIABLE 32
/** MTRR memory types (APM Vol. 2 §7.7.1). Mixed is not an AMD encoding: it
 * marks an overlap whose effective type the manual leaves undefined. */
enum { StockMtrrUc=0, StockMtrrWc=1, StockMtrrWp=5, StockMtrrWt=4, StockMtrrWb=6, StockMtrrMixed=0xff };

/** Raw MTRR state of the processor that will run the guest (APM Vol. 2
 * §7.7.2-7.7.3; TOM2 §7.9.4; SYS_CFG bits 21 MtrrTom2En and 22
 * Tom2ForceMemTypeWB: PPR 57896 Core::X86::Msr::SYS_CFG). The caller copies
 * the registers in; see each field. */
typedef struct {
    BOOLEAN enabled;       /**< MTRRdefType (MSR 2FFh) bit 11 E */
    BOOLEAN fixed_enabled; /**< MTRRdefType bit 10 FE, and MTRRcap (0FEh) bit 8 FIX */
    UINT8 default_type;    /**< MTRRdefType bits 7:0 */
    UINT8 phys_bits;       /**< CPUID Fn8000_0008_EAX[7:0], 36..52 */
    UINT32 count;          /**< MTRRcap bits 7:0 VCNT, at most STOCK_MTRR_MAX_VARIABLE */
    UINT64 base[STOCK_MTRR_MAX_VARIABLE]; /**< MTRRphysBasen (200h+2n): type 7:0, base 51:12 */
    UINT64 mask[STOCK_MTRR_MAX_VARIABLE]; /**< MTRRphysMaskn (201h+2n): V bit 11, mask 51:12 */
    UINT64 fixed[11];      /**< MSRs 250h, 258h, 259h, 268h..26Fh, in that order */
    UINT64 tom2;           /**< TOM2 (C001_001Dh) bits 51:23 if SYS_CFG bits 21 and 22 are both set, else 0:
                                the default type of [4 GiB, tom2) is then WB */
} StockMtrr;

static inline UINT64 stock_mtrr_field(const StockMtrr *m)
{
    return (m->phys_bits>=52 ? STOCK_NPT_FRAME : ((1ull<<m->phys_bits)-1)) & ~0xfffull;
}

/** Effective MTRR type of the 4 KiB frame at system-physical address pa.
 * Overlap rules of §7.7.4: UC wins, WT with WB gives WT, any other
 * disagreement is StockMtrrMixed. With MTRRs disabled everything is UC. */
static inline UINT8 stock_mtrr_type(const StockMtrr *m, UINT64 pa)
{
    if (!m->enabled) return StockMtrrUc;
    if (pa<0x100000 && m->fixed_enabled) {
        if (pa<0x80000) return (UINT8)(m->fixed[0]>>(8*(pa>>16)));
        if (pa<0xc0000) return (UINT8)(m->fixed[1+((pa-0x80000)>>17)]>>(8*(((pa-0x80000)>>14)&7)));
        return (UINT8)(m->fixed[3+((pa-0xc0000)>>15)]>>(8*(((pa-0xc0000)>>12)&7)));
    }
    const UINT64 field=stock_mtrr_field(m);
    BOOLEAN any=FALSE, uc=FALSE, differ=FALSE, cacheable=TRUE;
    UINT8 first=0;
    for (UINT32 i=0;i<m->count && i<STOCK_MTRR_MAX_VARIABLE;++i) {
        if (!(m->mask[i]&0x800) || ((pa^m->base[i])&m->mask[i]&field)) continue;
        UINT8 type=(UINT8)m->base[i];
        if (type==StockMtrrUc) uc=TRUE;
        if (type!=StockMtrrWt && type!=StockMtrrWb) cacheable=FALSE;
        if (!any) { first=type; any=TRUE; } else if (type!=first) differ=TRUE;
    }
    if (uc) return StockMtrrUc;
    if (!any) return (m->tom2 && pa>=0x100000000ull && pa<m->tom2) ? (UINT8)StockMtrrWb : m->default_type;
    if (!differ) return first;
    return cacheable ? (UINT8)StockMtrrWt : (UINT8)StockMtrrMixed;
}

/** Do all frames of [pa, pa+bytes) have one defined MTRR type? bytes is a
 * power of two and pa a multiple of it. The scan steps by the finest
 * granularity at which any register can change its answer inside the
 * range, so it is exact, not sampled. */
static inline BOOLEAN stock_mtrr_uniform(const StockMtrr *m, UINT64 pa, UINT64 bytes)
{
    const UINT64 field=stock_mtrr_field(m);
    UINT64 step=bytes;
    if (m->enabled) {
        if (pa<0x100000 && m->fixed_enabled) step=0x1000;
        for (UINT32 i=0;i<m->count && i<STOCK_MTRR_MAX_VARIABLE;++i) {
            UINT64 bits=m->mask[i]&field;
            if (!(m->mask[i]&0x800) || !bits) continue;
            if ((bits&(0-bits))<step) step=bits&(0-bits);
        }
        if (m->tom2 && (m->tom2&(0-m->tom2))<step) step=m->tom2&(0-m->tom2);
        if (step<0x1000) step=0x1000;
    }
    const UINT8 type=stock_mtrr_type(m,pa);
    if (type==StockMtrrMixed) return FALSE;
    for (UINT64 offset=step;offset<bytes;offset+=step)
        if (stock_mtrr_type(m,pa+offset)!=type) return FALSE;
    return TRUE;
}

/** Guest-owned memory: [gpa, gpa+bytes) is backed one-to-one by
 * [hpa, hpa+bytes). One extent = one owner and one policy. */
typedef struct {
    UINT64 gpa, bytes, hpa; /**< all multiples of 4 KiB */
    UINT8 write;            /**< policy may grant R/W */
    UINT8 exec;             /**< policy may grant execute */
    UINT8 lazy;             /**< not mapped when the table is built; 4 KiB on first touch */
    UINT8 rom;              /**< a guest write is a device operation, never a grant */
} StockNptExtent;

/** A half-open address range: private host frames, or a device aperture. */
typedef struct { UINT64 start, bytes; } StockNptRange;

/** Everything the policy knows about one guest's physical address space. */
typedef struct {
    const StockNptExtent *extent; unsigned extents;
    const StockNptRange *priv;    unsigned privates; /**< system-physical, hypervisor-private */
    const StockNptRange *device;  unsigned devices;  /**< guest-physical, emulated, never mapped */
    const StockMtrr *mtrr;
    BOOLEAN page1g;  /**< CPUID Fn8000_0001_EDX[26] Page1GB */
    UINT8 max_shift; /**< largest leaf this guest's owner can later split: 30, 21 or 12 */
} StockNptView;

static inline BOOLEAN stock_npt_overlap(UINT64 a, UINT64 a_bytes, UINT64 b, UINT64 b_bytes)
{
    return a<b+b_bytes && b<a+a_bytes;
}

/** Validate a view before any use. Refuses: no MTRR state, too many
 * variable ranges, an unaligned, empty or wrapping extent, two extents
 * sharing a guest page or a host frame (an alias), an extent over a
 * private frame, a device aperture over an extent. A refused view must
 * stop the caller; no function below is defined for it. */
static inline BOOLEAN stock_npt_view_ok(const StockNptView *v)
{
    if (!v || !v->mtrr || v->mtrr->count>STOCK_MTRR_MAX_VARIABLE || v->mtrr->phys_bits<36 ||
        v->mtrr->phys_bits>52 || (v->max_shift!=12 && v->max_shift!=21 && v->max_shift!=30))
        return FALSE;
    for (unsigned i=0;i<v->extents;++i) {
        const StockNptExtent *e=&v->extent[i];
        if (!e->bytes || ((e->gpa|e->bytes|e->hpa)&0xfff) || e->gpa>(1ull<<48)-e->bytes ||
            e->bytes>(1ull<<48) || e->hpa>(1ull<<52)-e->bytes) return FALSE;
        for (unsigned j=0;j<i;++j)
            if (stock_npt_overlap(e->gpa,e->bytes,v->extent[j].gpa,v->extent[j].bytes) ||
                stock_npt_overlap(e->hpa,e->bytes,v->extent[j].hpa,v->extent[j].bytes)) return FALSE;
        for (unsigned j=0;j<v->privates;++j)
            if (stock_npt_overlap(e->hpa,e->bytes,v->priv[j].start,v->priv[j].bytes)) return FALSE;
        for (unsigned j=0;j<v->devices;++j)
            if (stock_npt_overlap(e->gpa,e->bytes,v->device[j].start,v->device[j].bytes)) return FALSE;
    }
    return TRUE;
}

/** Extent that holds the whole range [gpa, gpa+bytes), or NULL. */
static inline const StockNptExtent *stock_npt_extent(const StockNptView *v, UINT64 gpa, UINT64 bytes)
{
    if (!bytes || gpa>~0ull-(bytes-1)) return NULL;
    for (unsigned i=0;i<v->extents;++i) {
        const StockNptExtent *e=&v->extent[i];
        if (gpa>=e->gpa && gpa-e->gpa<e->bytes && bytes<=e->bytes-(gpa-e->gpa)) return e;
    }
    return NULL;
}

static inline BOOLEAN stock_npt_private(const StockNptView *v, UINT64 hpa, UINT64 bytes)
{
    for (unsigned j=0;j<v->privates;++j)
        if (stock_npt_overlap(hpa,bytes,v->priv[j].start,v->priv[j].bytes)) return TRUE;
    return FALSE;
}

/** Host policy for the page holding gpa, in classifier terms. */
static inline StockGpaKind stock_npt_kind(const StockNptView *v, UINT64 gpa)
{
    const UINT64 page=gpa&~0xfffull;
    const StockNptExtent *e=stock_npt_extent(v,page,0x1000);
    if (e) return stock_npt_private(v,e->hpa+(page-e->gpa),0x1000) ? StockGpaPrivate : StockGpaRam;
    for (unsigned j=0;j<v->devices;++j)
        if (page>=v->device[j].start && page-v->device[j].start<v->device[j].bytes) return StockGpaDevice;
    return StockGpaUnbacked;
}

/** May a leaf of 1<<shift bytes map the aligned block that holds gpa?
 * @param hpa receives the system-physical base of that block on success.
 * Refused when the block leaves its extent (ownership boundary), touches a
 * private frame, is not equally aligned in host memory, exceeds the
 * capability or the view's cap, or (large leaves) is not MTRR-uniform. */
static inline BOOLEAN stock_npt_leaf_allowed(const StockNptView *v, UINT64 gpa, unsigned shift, UINT64 *hpa)
{
    if ((shift!=12 && shift!=21 && shift!=30) || shift>v->max_shift || (shift==30 && !v->page1g))
        return FALSE;
    const UINT64 bytes=1ull<<shift, base=gpa&~(bytes-1);
    const StockNptExtent *e=stock_npt_extent(v,base,bytes);
    if (!e || (shift>12 && e->lazy)) return FALSE;
    const UINT64 frame=e->hpa+(base-e->gpa);
    if ((frame&(bytes-1)) || stock_npt_private(v,frame,bytes) ||
        (shift>12 && !stock_mtrr_uniform(v->mtrr,frame,bytes))) return FALSE;
    *hpa=frame;
    return TRUE;
}

/** Largest leaf allowed at gpa: 30, 21, 12, or 0 when nothing may be
 * mapped there (unbacked, device or private). */
static inline unsigned stock_npt_leaf_shift(const StockNptView *v, UINT64 gpa, UINT64 *hpa)
{
    for (unsigned shift=30;shift>=12;shift-=9)
        if (stock_npt_leaf_allowed(v,gpa,shift,hpa)) return shift;
    return 0;
}

/** Figure 5 `guest_ram_span_allowed`: may software copy the whole byte
 * span [gpa, gpa+bytes) of guest memory? The span must lie inside one
 * extent that is mapped (not lazy), must not touch a private frame, and
 * for a store the extent must be writable and not ROM. Checked for the
 * whole span before the first byte moves; translation of the first byte is
 * not a lease on the rest.
 * @param hpa receives the system-physical address of the first byte. */
static inline BOOLEAN stock_npt_span_allowed(const StockNptView *v, UINT64 gpa, UINT64 bytes,
                                             BOOLEAN store, UINT64 *hpa)
{
    const StockNptExtent *e=stock_npt_extent(v,gpa,bytes);
    if (!e || e->lazy || (store && (!e->write || e->rom))) return FALSE;
    const UINT64 first=e->hpa+(gpa-e->gpa), page=first&~0xfffull;
    if (stock_npt_private(v,page,((first+bytes-1)&~0xfffull)-page+0x1000)) return FALSE;
    *hpa=first;
    return TRUE;
}

/** Table pages of one nested table: `pages` contiguous 4 KiB pages at
 * system-physical `phys`, visible to the hypervisor at `virt`. A table
 * address read from an entry is dereferenced only if it lies in here. */
typedef struct { UINT64 *virt; UINT64 phys; UINT32 pages, used; } StockNptPool;

static inline UINT64 *stock_npt_pool_at(const StockNptPool *pool, UINT64 phys)
{
    if ((phys&0xfff) || phys<pool->phys || (phys-pool->phys)>>12>=pool->pages) return NULL;
    return pool->virt+((phys-pool->phys)>>12)*512;
}

/** Take the next table page. The caller zeroed the pool. NULL when empty. */
static inline UINT64 *stock_npt_pool_take(StockNptPool *pool, UINT64 *phys)
{
    if (pool->used>=pool->pages) return NULL;
    *phys=pool->phys+((UINT64)pool->used<<12);
    return pool->virt+(UINT64)(pool->used++)*512;
}

/** Result of a software walk of a nested table for one guest page. */
typedef struct {
    StockNptRights rights; /**< effective rights, in classifier terms */
    UINT64 frame;          /**< system-physical 4 KiB frame backing the page; valid if present */
    UINT8 shift;           /**< size of the leaf that maps it; 0 if not present */
} StockNptLookup;

/** Walk the four-level table rooted at system-physical `root` for gpa
 * (long-mode format, APM Vol. 2 §5.3.3-5.3.5). Never writes, never sets
 * accessed or dirty. Reserved: bits 51:phys_bits, PML4E bits 8:7, and the
 * bits between PAT (12) and the base of a large leaf. Precondition: host
 * EFER.NXE = 1, so NX is a defined bit. rights.walked = 0 when a table
 * address on the path is outside the pool. */
static inline StockNptLookup stock_npt_lookup(const StockNptPool *pool, UINT64 root, UINT64 gpa,
                                              UINT8 phys_bits)
{
    StockNptLookup r={{0,0,0,1,1,1},0,0};
    const UINT64 high=phys_bits>=52 ? 0 : (STOCK_NPT_FRAME & ~((1ull<<phys_bits)-1));
    UINT64 table=root;
    if (gpa>>48) { r.rights.walked=1; return r; }
    for (unsigned shift=39;;shift-=9) {
        const UINT64 *t=stock_npt_pool_at(pool,table);
        if (!t) return r;
        const UINT64 entry=t[(gpa>>shift)&511];
        r.rights.walked=1;
        if (!(entry&1)) return r;
        const BOOLEAN leaf=shift==12 || ((entry&0x80) && shift!=39);
        const UINT64 low=leaf && shift>12 ? (((1ull<<shift)-1) & ~0x1fffull) : 0;
        if ((entry&high) || (shift==39 && (entry&0x180)) || (entry&low)) { r.rights.reserved=1; return r; }
        if (!(entry&2)) r.rights.write=0;
        if (!(entry&4)) r.rights.user=0;
        if (entry&STOCK_NPT_NX) r.rights.exec=0;
        if (leaf) {
            const UINT64 span=(1ull<<shift)-1;
            r.frame=(entry&STOCK_NPT_FRAME&~span)+(gpa&span&~0xfffull);
            r.shift=(UINT8)shift; r.rights.present=1;
            return r;
        }
        table=entry&STOCK_NPT_FRAME;
    }
}

/** Cold rights of a leaf over extent e: writable memory starts
 * non-executable (execution is admitted later, page by page); read-only
 * executable memory starts executable. P and U/S are always set. */
static inline UINT64 stock_npt_cold_rights(const StockNptExtent *e)
{
    return 5ull | (e->write ? 2ull : 0) | ((e->exec && !e->write) ? 0 : STOCK_NPT_NX);
}

/** Entry value of the cold leaf of 1<<shift bytes over the aligned block
 * that holds gpa. FALSE when no such leaf may exist now: the policy
 * refuses it (stock_npt_leaf_allowed) or its extent is mapped lazily. */
static inline BOOLEAN stock_npt_cold_entry(const StockNptView *v, UINT64 gpa, unsigned shift, UINT64 *entry)
{
    UINT64 frame;
    if (!stock_npt_leaf_allowed(v,gpa,shift,&frame)) return FALSE;
    const StockNptExtent *e=stock_npt_extent(v,gpa&~((1ull<<shift)-1),1ull<<shift);
    if (!e || e->lazy) return FALSE;
    *entry=frame|stock_npt_cold_rights(e)|(shift>12 ? 0x80ull : 0);
    return TRUE;
}

/** Build the mapping of [gpa, gpa+bytes) into a zeroed pool whose first
 * taken page is the PML4 at `root`. Each address gets the largest leaf
 * stock_npt_leaf_allowed grants that also fits the requested range; a
 * larger request is split, never granted. Lazy extents, device apertures,
 * unbacked addresses and private frames are left not present.
 * @return FALSE when the pool runs out or a slot is already in use; the
 *         table is then incomplete and must not be given to VMRUN. */
static inline BOOLEAN stock_npt_map(const StockNptView *v, StockNptPool *pool, UINT64 root,
                                    UINT64 gpa, UINT64 bytes)
{
    if ((gpa|bytes)&0xfff || !bytes || gpa>(1ull<<48)-bytes) return FALSE;
    const UINT64 end=gpa+bytes;
    for (UINT64 at=gpa;at<end;) {
        unsigned shift=30; UINT64 entry=0;
        for (;shift>=12;shift-=9) {
            const UINT64 size=1ull<<shift;
            if (!(at&(size-1)) && size<=end-at && stock_npt_cold_entry(v,at,shift,&entry)) break;
        }
        if (shift<12) { at+=0x1000; continue; }
        UINT64 *table=stock_npt_pool_at(pool,root);
        for (unsigned level=39;table && level>shift;level-=9) {
            UINT64 *slot=&table[(at>>level)&511], next;
            if (!(*slot&1)) {
                if (*slot || !stock_npt_pool_take(pool,&next)) return FALSE;
                *slot=next|7;
            } else if (*slot&0x80) return FALSE;
            table=stock_npt_pool_at(pool,*slot&STOCK_NPT_FRAME);
        }
        if (!table || table[(at>>shift)&511]) return FALSE;
        table[(at>>shift)&511]=entry;
        at+=1ull<<shift;
    }
    return TRUE;
}
#endif
