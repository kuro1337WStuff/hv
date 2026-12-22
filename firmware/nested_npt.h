/** @file NPT02: the host's composition of the guest hypervisor's nested page
 * tables (NPT12) with the host's own (NPT01), kept in a bounded arena.
 *
 * Role names as in nested_vmcb.h. Address domains:
 *   g     nested-guest physical address (what NPT12 translates),
 *   gpa1  guest-hypervisor physical address (what NPT01 translates),
 *   hpa   host physical address.
 * Hardware walks only NPT02 while the nested guest runs. NPT02 behaves like
 * a software TLB of the two-stage translation: a leaf is written only after
 * both walks allow the access, its frame always comes from NPT01 and its
 * rights are the intersection of the two walks. NPT12 is plain guest memory:
 * each entry is read through NPT01 plus the host's frame-ownership predicate,
 * never through a guest-supplied pointer.
 *
 * Pure: all memory is reached through NestedNptEnv callbacks. AMD64 APM
 * Vol. 2 (24593 r3.46) §5.3–5.4 (entry formats), §15.16 (TLB control),
 * §15.25.5–15.25.9 (nested walk, NPF EXITINFO1, attribute and type
 * combination). Fault classes: figure "address-translation" panel B.
 */
#ifndef HV_NESTED_NPT_H
#define HV_NESTED_NPT_H
#include "nested_vmcb.h"

#define NN_P    (1ull<<0)
#define NN_W    (1ull<<1)
#define NN_U    (1ull<<2)
#define NN_PWT  (1ull<<3)
#define NN_PCD  (1ull<<4)
#define NN_A    (1ull<<5)
#define NN_D    (1ull<<6)
#define NN_PS   (1ull<<7)
#define NN_NX   (1ull<<63)
#define NN_ADDR 0x000ffffffffff000ull
#define NN_LINK (NN_P|NN_W|NN_U|NN_A)   /* every NPT02 non-leaf entry */

/** Kinds of host memory the composer may ask its environment for. */
typedef enum {
    NN_MEM_NPT01_TABLE=1, /**< a page-table page of NPT01 */
    NN_MEM_GUEST_FRAME=2  /**< a frame NPT01 maps for the guest hypervisor */
} NestedNptMem;

/** Environment of one composition. All callbacks run on the stopped vCPU.
 * `mem` returns a host pointer to the whole 4 KiB page at `hpa` if the host
 * owns it for that purpose, else NULL; a guest value never becomes a pointer
 * without passing it. `private_frame` is the host's ownership predicate: it
 * returns nonzero for any frame the guest must never reach (hypervisor image,
 * control arena, VMCBs, NPT01/NPT02 pages, other private state), whatever
 * NPT01 currently says. */
typedef struct {
    void *ctx;
    void *(*mem)(void *ctx, uint64_t hpa, NestedNptMem kind);
    int (*private_frame)(void *ctx, uint64_t hpa);
    uint64_t npt01_root;     /**< host-physical NPT01 PML4 (VMCB01 N_CR3 base) */
    uint64_t host_pat;       /**< host PAT MSR: decodes NPT01 and NPT02 cache bits (§15.25.9) */
    uint64_t pat12;          /**< guest hypervisor's PAT (VMCB01 G_PAT): decodes NPT12 cache bits */
    uint8_t guest_pa_bits;   /**< guest hypervisor's physical-address width */
    uint8_t host_pa_bits;    /**< host physical-address width */
    uint8_t nxe12;           /**< guest hypervisor's EFER.NXE: NX is reserved in NPT12 without it */
    uint8_t page1gb12;       /**< guest hypervisor sees Page1GB: PDPE.PS legal in NPT12 */
    uint8_t page1gb01;       /**< host has Page1GB: PDPE.PS legal in NPT01 */
} NestedNptEnv;

typedef enum { NN01_OK=0, NN01_DENIED, NN01_TERMINAL } NestedNpt01Status;
typedef struct {
    NestedNpt01Status status;
    uint64_t hpa;     /**< host-physical 4 KiB frame (valid when NN01_OK) */
    uint8_t w, nx;    /**< cumulative write permission / no-execute over the walk */
    uint8_t cache;    /**< leaf PAT index: PWT | PCD<<1 | PAT<<2 */
} NestedNpt01;

/** Walk the host's NPT01 for one guest-hypervisor physical address.
 * A guest access is a user access at the nested level (APM §15.25.5).
 * @param gpa1   guest-hypervisor physical address (any offset in the page).
 * @param write  the access needs write permission.
 * @param exec   the access is an instruction fetch.
 * @return NN01_OK with the 4 KiB frame and its rights; NN01_DENIED when an
 *         entry is not present, lacks U/S or the requested right, or the
 *         address is outside the guest's width; NN01_TERMINAL when a
 *         reserved bit is set, a table page is not the host's, or the frame
 *         is host-private. Reads only; NPT01 A/D bits are not changed. */
static inline NestedNpt01 nested_npt01_walk(const NestedNptEnv *env, uint64_t gpa1, int write, int exec)
{
    NestedNpt01 r={NN01_DENIED,0,1,0,0};
    const uint64_t rsv=NN_ADDR&~((1ull<<env->host_pa_bits)-1);
    uint64_t table=env->npt01_root&NN_ADDR;
    if (env->guest_pa_bits<64 && (gpa1>>env->guest_pa_bits)) return r;
    if (gpa1>>48) return r;
    for (unsigned level=4;;--level) {
        const unsigned shift=12+9*(level-1);
        const uint64_t *t=(const uint64_t *)env->mem(env->ctx,table,NN_MEM_NPT01_TABLE);
        if (!t) { r.status=NN01_TERMINAL; return r; }
        const uint64_t e=t[(gpa1>>shift)&511];
        if (!(e&NN_P)) return r;
        const int leaf=level==1 || (e&NN_PS);
        if ((e&rsv) || (level==4 && (e&0x180)) || (level==3 && (e&NN_PS) && !env->page1gb01) ||
            (leaf && level>1 && (e&(((1ull<<shift)-1)&~0x1fffull)))) { r.status=NN01_TERMINAL; return r; }
        if (!(e&NN_U)) return r;
        r.w&=(uint8_t)((e>>1)&1);
        r.nx|=(uint8_t)(e>>63);
        if (leaf) {
            const uint64_t mask=(1ull<<shift)-1;
            r.hpa=((e&NN_ADDR&~mask)|(gpa1&mask))&~0xfffull;
            r.cache=(uint8_t)(((e>>3)&3)|(((e>>(level>1?12:7))&1)<<2));
            break;
        }
        table=e&NN_ADDR;
    }
    if ((write && !r.w) || (exec && r.nx)) return r;
    if (env->private_frame(env->ctx,r.hpa)) { r.status=NN01_TERMINAL; return r; }
    r.status=NN01_OK;
    return r;
}

/** Checked access to guest-hypervisor physical memory: the only way the
 * nested code reads or writes VMCB12, MSRPM12, IOPM12 and NPT12.
 * @param gpa1    guest-hypervisor physical address; the returned pointer
 *                addresses that byte and is valid to the end of its page.
 * @param write   nonzero when the caller will store.
 * @param status  optional out: the NPT01 classification on refusal.
 * @return host pointer, or NULL when NPT01 does not grant the access, the
 *         frame is host-private or the host does not back it. Nothing is
 *         touched on refusal. */
static inline uint8_t *nested_guest_ptr(const NestedNptEnv *env, uint64_t gpa1, int write,
                                        NestedNpt01Status *status)
{
    const NestedNpt01 r=nested_npt01_walk(env,gpa1,write,0);
    uint8_t *page=r.status==NN01_OK ? (uint8_t *)env->mem(env->ctx,r.hpa,NN_MEM_GUEST_FRAME) : NULL;
    if (status) *status=r.status==NN01_OK && !page ? NN01_TERMINAL : r.status;
    return page ? page+(gpa1&0xfff) : NULL;
}

/** Arena bookkeeping for one NPT02 page (host-private). */
typedef struct {
    uint8_t level;          /**< 0 free, 4 PML4 (page 0), 3 PDPT, 2 PD, 1 PT */
    uint16_t parent_index;  /**< slot in the parent table that links this page */
    uint32_t parent_page;   /**< arena index of the parent table */
    uint32_t seq;           /**< allocation order: the FIFO key of PT pages */
} NestedNptPage;

enum { NN_BINDINGS=2, NN_MIN_PAGES=4 };

/** One composed root: the NPT02 of one (nCR3_12, ASID12) pair. */
typedef struct {
    uint8_t valid;
    uint8_t flush_pending;  /**< an entry was dropped or narrowed: flush before the next run */
    uint32_t asid12;
    uint64_t ncr3_12;       /**< page-aligned NPT12 root, guest-hypervisor physical */
    uint64_t last_use;
    uint32_t next_seq;
    uint64_t *tables;       /**< host pointer to `pages` contiguous arena pages; page 0 is the root */
    uint64_t tables_hpa;    /**< host-physical address of page 0 */
    NestedNptPage *meta;    /**< `pages` records */
} NestedNptBinding;

typedef struct {
    NestedNptBinding b[NN_BINDINGS];
    uint32_t pages;         /**< arena pages per binding */
    uint64_t clock;
    uint64_t fills, evictions, resets; /**< observation counters */
} NestedNpt;

static inline void nested_npt_reset(NestedNpt *n, unsigned b)
{
    NestedNptBinding *x=&n->b[b];
    NESTED_ZERO(x->tables,NV_PAGE);
    NESTED_ZERO(x->meta,(size_t)n->pages*sizeof(NestedNptPage));
    x->meta[0].level=4;
    x->next_seq=1;
    x->flush_pending=1;
    ++n->resets;
}

/** Take ownership of the arena.
 * @param tables      host pointer to NN_BINDINGS * pages contiguous, host-
 *                    private, identity-addressable 4 KiB pages.
 * @param tables_hpa  their host-physical address.
 * @param meta        NN_BINDINGS * pages records, host-private.
 * @param pages       pages per binding; at least NN_MIN_PAGES (root plus one
 *                    full path), the figure's value is 2048.
 * @return 1, or 0 (nothing changed) when the geometry is refused. */
static inline int nested_npt_init(NestedNpt *n, uint64_t *tables, uint64_t tables_hpa,
                                  NestedNptPage *meta, uint32_t pages)
{
    if (!n || !tables || !meta || pages<NN_MIN_PAGES || (tables_hpa&0xfff)) return 0;
    NESTED_ZERO(n,sizeof(*n));
    n->pages=pages;
    for (unsigned b=0;b<NN_BINDINGS;++b) {
        n->b[b].tables=tables+(size_t)b*pages*512;
        n->b[b].tables_hpa=tables_hpa+(uint64_t)b*pages*NV_PAGE;
        n->b[b].meta=meta+(size_t)b*pages;
        nested_npt_reset(n,b);
    }
    n->resets=0;
    return 1;
}

/** Select the composed root for a VMRUN of the nested guest.
 * @param ncr3_12  validated VMCB12 N_CR3 (MBZ bits clear).
 * @param asid12   VMCB12 ASID.
 * @param flush    VMCB12 asked for a TLB flush (TLB_CONTROL != 0): any
 *                 cached composition for this pair is dropped.
 * @return binding index. A pair without a binding takes the least recently
 *         used one, whose tables are dropped. A dropped binding has
 *         `flush_pending` set; the caller turns that into a hardware flush
 *         of the nested ASID (nested_npt_take_flush). */
static inline unsigned nested_npt_bind(NestedNpt *n, uint64_t ncr3_12, uint32_t asid12, int flush)
{
    unsigned pick=0;
    const uint64_t root=ncr3_12&NN_ADDR;
    for (unsigned b=0;b<NN_BINDINGS;++b) {
        if (n->b[b].valid && n->b[b].ncr3_12==root && n->b[b].asid12==asid12) {
            if (flush) nested_npt_reset(n,b);
            n->b[b].last_use=++n->clock;
            return b;
        }
    }
    for (unsigned b=0;b<NN_BINDINGS;++b) {
        if (!n->b[b].valid) { pick=b; break; }
        if (n->b[b].last_use<n->b[pick].last_use) pick=b;
    }
    nested_npt_reset(n,pick);
    n->b[pick].valid=1; n->b[pick].ncr3_12=root; n->b[pick].asid12=asid12;
    n->b[pick].last_use=++n->clock;
    return pick;
}

/** Host-physical root of a binding: the N_CR3 of VMCB02. */
static inline uint64_t nested_npt_root(const NestedNpt *n, unsigned b) { return n->b[b].tables_hpa; }

/** Return and clear the binding's pending-flush flag. */
static inline int nested_npt_take_flush(NestedNpt *n, unsigned b)
{
    const int f=n->b[b].flush_pending;
    n->b[b].flush_pending=0;
    return f;
}

/** Drop every composition made for one guest-hypervisor ASID (its INVLPGA).
 * @return number of bindings dropped. */
static inline unsigned nested_npt_invalidate_asid(NestedNpt *n, uint32_t asid12)
{
    unsigned dropped=0;
    for (unsigned b=0;b<NN_BINDINGS;++b)
        if (n->b[b].valid && n->b[b].asid12==asid12) { nested_npt_reset(n,b); n->b[b].valid=0; ++dropped; }
    return dropped;
}

/** Drop every composition. Required whenever the owner of NPT01 narrows or
 * remaps an NPT01 entry, and when the guest hypervisor leaves SVM. */
static inline void nested_npt_invalidate_all(NestedNpt *n)
{
    for (unsigned b=0;b<NN_BINDINGS;++b) { nested_npt_reset(n,b); n->b[b].valid=0; }
}

/* Unlink the oldest PT page of a binding. Returns its arena index or 0. */
static inline uint32_t nested_npt_retire_pt(NestedNpt *n, NestedNptBinding *x)
{
    uint32_t oldest=0;
    for (uint32_t i=1;i<n->pages;++i)
        if (x->meta[i].level==1 && (!oldest || x->meta[i].seq<x->meta[oldest].seq)) oldest=i;
    if (!oldest) return 0;
    x->tables[(size_t)x->meta[oldest].parent_page*512+x->meta[oldest].parent_index]=0;
    x->meta[oldest].level=0;
    x->flush_pending=1;
    ++n->evictions;
    return oldest;
}

/* Allocate a zeroed table page. Returns 0 when the binding had to be reset
 * (the caller restarts its walk from the root). Retiring a PT never
 * invalidates the caller's walk: its path consists of PML4/PDPT/PD pages,
 * which are only ever dropped by a reset. */
static inline uint32_t nested_npt_alloc(NestedNpt *n, NestedNptBinding *x, unsigned b, unsigned level,
                                        uint32_t parent, unsigned index)
{
    uint32_t page=0;
    for (uint32_t i=1;i<n->pages;++i) if (!x->meta[i].level) { page=i; break; }
    if (!page) page=nested_npt_retire_pt(n,x);
    if (!page || x->next_seq==0xffffffffu) {
        const uint8_t valid=x->valid;
        nested_npt_reset(n,b);
        x->valid=valid;
        return 0;
    }
    NESTED_ZERO(x->tables+(size_t)page*512,NV_PAGE);
    x->meta[page].level=(uint8_t)level;
    x->meta[page].parent_page=parent;
    x->meta[page].parent_index=(uint16_t)index;
    x->meta[page].seq=x->next_seq++;
    return page;
}

/* Find or create the PTE slot of g. NULL: a link does not point at this
 * binding's own table of the expected level (corrupt composition). */
static inline uint64_t *nested_npt_slot(NestedNpt *n, unsigned b, uint64_t g)
{
    NestedNptBinding *x=&n->b[b];
    for (unsigned attempt=0;attempt<2;++attempt) {
        uint32_t page=0;
        unsigned level=4;
        for (;level>1;--level) {
            const unsigned index=(unsigned)(g>>(12+9*(level-1)))&511;
            uint64_t *slot=&x->tables[(size_t)page*512+index];
            uint32_t child;
            if (*slot&NN_P) {
                const uint64_t off=(*slot&NN_ADDR)-x->tables_hpa;
                child=(uint32_t)(off>>12);
                if ((*slot&~NN_ADDR)!=NN_LINK || off>=(uint64_t)n->pages*NV_PAGE || !child ||
                    x->meta[child].level!=level-1 || x->meta[child].parent_page!=page ||
                    x->meta[child].parent_index!=index) return NULL;
            } else {
                if (*slot) return NULL;
                child=nested_npt_alloc(n,x,b,level-1,page,index);
                if (!child) break;      /* binding was reset: start over */
                *slot=(x->tables_hpa+(uint64_t)child*NV_PAGE)|NN_LINK;
            }
            page=child;
        }
        if (level==1) return &x->tables[(size_t)page*512+((g>>12)&511)];
    }
    return NULL;
}

typedef enum {
    NN_FILLED=1,      /**< "cache_miss": leaf written or widened; resume the nested guest */
    NN_SPURIOUS,      /**< the composed leaf already allows the access; flush requested, resume */
    NN_L1_DENIED,     /**< NPT12 absent or denies the access: reflect NPF */
    NN_L1_MISCONFIG,  /**< NPT12 entry with a reserved bit: reflect NPF with RSV = 1 */
    NN_L0_DENIED,     /**< NPT01 denies what NPT12 allows: terminal for the host */
    NN_L0_TERMINAL    /**< NPT01 reserved bit/unavailable, private frame, or corrupt arena: terminal */
} NestedNptStatus;

typedef struct {
    NestedNptStatus status;
    uint64_t info1;   /**< EXITINFO1 to reflect (NN_L1_DENIED, NN_L1_MISCONFIG) */
    uint64_t gpa1;    /**< guest-hypervisor physical address NPT12 produced (from the leaf on) */
    uint64_t leaf;    /**< NPT02 PTE written or found (NN_FILLED, NN_SPURIOUS) */
} NestedNptFault;

/* PAT type of an index; the eight types are one byte each (APM §7.8.1). */
static inline unsigned nested_pat_type(uint64_t pat, unsigned index) { return (unsigned)(pat>>(8*index))&7; }

/* Host-PAT index for an NPT02 leaf that is no more cacheable than either
 * walk: equal types keep the type, WB (6) yields to the other type, any
 * other disagreement becomes UC (0). Returns 8 when the host PAT cannot
 * express the result. */
static inline unsigned nested_npt_cache(const NestedNptEnv *env, unsigned index12, unsigned index01)
{
    const unsigned t12=nested_pat_type(env->pat12,index12), t01=nested_pat_type(env->host_pat,index01);
    const unsigned want=t12==t01 ? t01 : t12==6 ? t01 : t01==6 ? t12 : 0;
    if (want==t01) return index01;
    for (unsigned i=0;i<8;++i) if (nested_pat_type(env->host_pat,i)==want) return i;
    for (unsigned i=0;i<8;++i) if (nested_pat_type(env->host_pat,i)==0) return i;
    return 8;
}

/** Handle one nested page fault of the nested guest on the composed table.
 *
 * @param n         the arena.
 * @param b         binding selected by nested_npt_bind for the running VMCB12.
 * @param env       environment (NPT01 root, memory callbacks, widths, PATs).
 * @param g         faulting nested-guest physical address (hardware EXITINFO2).
 * @param hw_info1  hardware EXITINFO1 of the NPT02 fault: RW (bit 1) and ID
 *                  (bit 4) give the access; bits 32/33 (final address / guest
 *                  page-table walk) are passed through to a reflected fault.
 * @return the fault class:
 *  - NN_L1_DENIED / NN_L1_MISCONFIG: `info1` is the EXITINFO1 the guest
 *    hypervisor must see, built from its own NPT12 walk (P, RW, US, RSV, ID
 *    per APM §15.25.7); the caller reflects NPF with EXITINFO2 = g.
 *  - NN_FILLED: a 4 KiB leaf now maps g; frame from NPT01, R/W only if both
 *    walks grant it and the NPT12 leaf is dirty, NX if either walk has it.
 *  - NN_SPURIOUS: the tables are unchanged; `flush_pending` is set so that a
 *    stale hardware translation cannot make the same fault repeat.
 *  - NN_L0_DENIED / NN_L0_TERMINAL: nothing is mapped and nothing may be
 *    reflected; the caller stops.
 * Side effects: sets Accessed on the NPT12 path and Dirty on its leaf for a
 * write (as a hardware walk would), only once both walks have succeeded;
 * may retire PT pages or reset the binding (then `flush_pending` is set).
 */
static inline NestedNptFault nested_npt_fault(NestedNpt *n, unsigned b, const NestedNptEnv *env,
                                              uint64_t g, uint64_t hw_info1)
{
    NestedNptFault f={NN_L0_TERMINAL,0,0,0};
    const int write=(int)((hw_info1>>1)&1), exec=(int)((hw_info1>>4)&1);
    const uint64_t access=(write?2u:0u)|4u|(exec?0x10u:0u)|(hw_info1&(3ull<<32));
    const uint64_t rsv=NN_ADDR&~((1ull<<env->guest_pa_bits)-1);
    uint64_t path[4], table=n->b[b].ncr3_12, leaf12=0;
    unsigned depth=0, index12=0;
    int w=1, u=1, nx=0;
    NestedNpt01Status st;

    if (g>>48) { f.status=NN_L1_DENIED; f.info1=access; return f; }
    for (unsigned level=4;;--level) {
        const unsigned shift=12+9*(level-1);
        const uint64_t ea=table+8*((g>>shift)&511);
        const uint64_t *p=(const uint64_t *)nested_guest_ptr(env,ea,0,&st);
        if (!p) { f.status=st==NN01_DENIED ? NN_L0_DENIED : NN_L0_TERMINAL; return f; }
        const uint64_t e=*p;
        path[depth++]=ea;
        if (!(e&NN_P)) { f.status=NN_L1_DENIED; f.info1=access; return f; }
        const int leaf=level==1 || (e&NN_PS);
        if ((e&rsv) || (!env->nxe12 && (e&NN_NX)) || (level==4 && (e&0x180)) ||
            (level==3 && (e&NN_PS) && !env->page1gb12) ||
            (leaf && level>1 && (e&(((1ull<<shift)-1)&~0x1fffull)))) {
            f.status=NN_L1_MISCONFIG; f.info1=access|1u|8u; return f;
        }
        w&=(int)((e>>1)&1); u&=(int)((e>>2)&1); nx|=(int)(e>>63);
        if (leaf) {
            const uint64_t mask=(1ull<<shift)-1;
            f.gpa1=(e&NN_ADDR&~mask)|(g&mask);
            index12=(unsigned)(((e>>3)&3)|(((e>>(level>1?12:7))&1)<<2));
            leaf12=e;
            break;
        }
        table=e&NN_ADDR;
    }
    if (!u || (write && !w) || (exec && nx)) { f.status=NN_L1_DENIED; f.info1=access|1u; return f; }

    const NestedNpt01 r=nested_npt01_walk(env,f.gpa1,write,exec);
    if (r.status!=NN01_OK) { f.status=r.status==NN01_DENIED ? NN_L0_DENIED : NN_L0_TERMINAL; return f; }
    const unsigned cache=nested_npt_cache(env,index12,r.cache);
    if (cache>7) return f;

    /* Both walks allow the access: commit A/D into NPT12 as hardware would. */
    for (unsigned i=0;i<depth;++i) {
        const uint64_t want=NN_A|((i+1==depth && write)?NN_D:0);
        const uint64_t *p=(const uint64_t *)nested_guest_ptr(env,path[i],0,&st);
        if (p && (*p&want)==want) continue;
        uint64_t *q=(uint64_t *)nested_guest_ptr(env,path[i],1,&st);
        if (!q) { f.status=st==NN01_DENIED ? NN_L0_DENIED : NN_L0_TERMINAL; return f; }
        *q|=want;
    }
    const int dirty=write || (leaf12&NN_D);
    const int writable=w && r.w && dirty;
    f.leaf=r.hpa|NN_P|NN_U|NN_A|(writable?NN_W|NN_D:0)|((nx||r.nx)?NN_NX:0)|
           ((cache&1)?NN_PWT:0)|((cache&2)?NN_PCD:0)|((cache&4)?NN_PS:0); /* bit 7 is PAT in a PTE */

    uint64_t *slot=nested_npt_slot(n,b,g);
    if (!slot) { f.status=NN_L0_TERMINAL; return f; }
    const uint64_t old=*slot;
    if (old==f.leaf) { n->b[b].flush_pending=1; f.status=NN_SPURIOUS; return f; }
    /* Replacing a live leaf (other frame, type or rights) needs a hardware
     * flush when it narrows; a widened leaf is flushed too so that a stale
     * narrower translation cannot fault again. */
    if (old&NN_P) n->b[b].flush_pending=1;
    *slot=f.leaf;
    ++n->fills;
    f.status=NN_FILLED;
    return f;
}
#endif
