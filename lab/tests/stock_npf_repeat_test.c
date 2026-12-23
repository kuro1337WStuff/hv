/* Host test of the repeat rule for nested page faults on a board with several
 * vCPUs (firmware/stock_npt_fault.h: stock_npf_judge() with HV_STOCK_SMP = 2).
 * stock_npt_fault_test.c has the rule of one vCPU.
 *  - each clause of the rule by itself;
 *  - the longest row of answers that no lost right explains, by a search of
 *    every state the record can reach;
 *  - a model of two to four vCPUs on one page in seeded orders. Its processors
 *    fault only on a leaf that refuses the access and its owners always grant:
 *    no order may stop. Two defects are planted for vCPU 0: an owner that never
 *    grants, while the others change other pages all the time, and a processor
 *    that faults on every leaf, while the others change this page. Each order
 *    then has to stop: the first by the third report, the second within the
 *    bound of the row that no lost right explains.
 * The model has no TLB and no run loop; stock_run_smp_test.c and
 * stock_run_interleave_test.c run the rule in the loop.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_npf_repeat_test.c
 */
#include <stdio.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#define HV_STOCK_SMP 2
#include "../../firmware/stock_npt_fault.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)
enum { Read, Write, Fetch };
enum { Gone=0, Ro=1, Rw=3, Rx=5, Rwx=7, Bad=8 };
#define US STOCK_NPF_US

static volatile UINT64 epoch;
static StockNptRights rights(unsigned leaf)
{
    StockNptRights r={1,0,1,1,1,1};
    if (leaf==Bad) { r.user=0; return r; }
    r.present=(UINT8)(leaf&1); r.write=(UINT8)(leaf>>1&1); r.exec=(UINT8)(leaf>>2&1);
    return r;
}
/* One report of a guest access to RAM: P as reported, the leaf the gate finds. */
static StockNpfVerdict report(StockNpfRetry *r, unsigned access, unsigned present, unsigned now)
{
    StockNpfInput in;
    memset(&in,0,sizeof in);
    in.exitcode=STOCK_NPF_EXITCODE; in.info2=0x5000; in.rip=0x1000; in.kind=StockGpaRam;
    in.info1=STOCK_NPF_FINAL|US|(present?STOCK_NPF_P:0)|(access==Write?STOCK_NPF_RW:0)|(access==Fetch?STOCK_NPF_ID:0);
    in.host=rights(Rwx); in.installed=rights(now);
    return stock_npf_classify(&in,r);
}
/* What stock_npf_look() (stock_npt_ownership.h) does with the record. */
static void look(StockNpfRetry *r, unsigned leaf)
{
    const StockNptRights now=rights(leaf);
    r->looked=epoch;
    if (!r->pending) return;
    r->entry=stock_npf_leaf(&now); r->granted|=r->entry;
}
static void cold(StockNpfRetry *r) { memset(r,0,sizeof *r); epoch=7; r->tables=&epoch; r->looked=epoch; }
static int is(StockNpfVerdict v, StockNpfClass cls, StockNpfOutcome outcome) { return v.cls==cls && v.outcome==outcome; }

static int clauses(void)
{
    StockNpfRetry r;
    /* An owner that says it answered and does not grant: the second report. */
    cold(&r);
    CHECK(is(report(&r,Fetch,1,Rw),StockNpfCacheMiss,StockNpfMaterialize) && r.pending && r.reports==1);
    look(&r,Rw);
    CHECK(is(report(&r,Fetch,1,Rw),StockNpfCacheMiss,StockNpfTerminal) && !r.pending && r.reports==2);
    CHECK(r.seen==0x93319330 && !r.longest);
    /* The same, with a change of any page between the entry and the report: the
     * leaf of the first entry is unknown, and the third report stops. */
    cold(&r); ++epoch;
    CHECK(is(report(&r,Fetch,1,Rw),StockNpfCacheMiss,StockNpfMaterialize));
    for (unsigned n=2;;++n) {
        look(&r,Rw); ++epoch;
        const StockNpfVerdict v=report(&r,Fetch,1,Rw);
        if (n==2) { CHECK(v.outcome==StockNpfMaterialize); continue; }
        CHECK(is(v,StockNpfCacheMiss,StockNpfTerminal) && n==3 && r.seen==0x9f3193329330);
        break;
    }
    /* A processor that reports a leaf that grants: every resume flushes, the
     * second report stops, whatever P says. */
    for (unsigned present=0;present<2;++present) {
        const StockNpfClass cls=present ? StockNpfUnexplained : StockNpfSpurious;
        cold(&r);
        CHECK(is(report(&r,Write,present,Rw),cls,StockNpfFlushResume));
        look(&r,Rw);
        CHECK(is(report(&r,Write,1-present,Rw),present ? StockNpfSpurious : StockNpfUnexplained,StockNpfTerminal));
    }
    /* The stop has the class of the leaf the vCPU entered on, not of the leaf
     * another vCPU has made of it since. */
    cold(&r);
    CHECK(report(&r,Fetch,1,Rw).outcome==StockNpfMaterialize);
    look(&r,Rw); ++epoch;
    CHECK(is(report(&r,Fetch,1,Rx),StockNpfCacheMiss,StockNpfTerminal));
    /* Answered, and the right taken away before the entry: legal, any number of
     * times, whoever has the page when the report is looked at. */
    cold(&r);
    CHECK(report(&r,Write,1,Rx).outcome==StockNpfMaterialize);
    for (unsigned n=1;n<=100000;++n) {
        look(&r,Rw); look(&r,Rx);
        const unsigned now=n%3 ? Rx : Rw;
        const StockNpfVerdict v=report(&r,Write,1,now);
        CHECK(v.outcome==(now==Rw ? StockNpfFlushResume : StockNpfMaterialize) && r.reports==n+1 && r.lost==n && r.longest==n);
        CHECK((r.seen&0xf)==StockNpfSeenLost);
    }
    /* The loss is forgotten by the answer: from here on it is not granted. */
    look(&r,Rx);
    CHECK(report(&r,Write,1,Rx).outcome==StockNpfTerminal && r.longest==100000);
    /* What was met before a loss does not count after it. */
    cold(&r);
    CHECK(report(&r,Write,1,Rx).outcome==StockNpfMaterialize);
    look(&r,Rw); look(&r,Rx);
    CHECK(report(&r,Write,1,Rx).outcome==StockNpfMaterialize);
    look(&r,Rw);
    CHECK(is(report(&r,Write,1,Rw),StockNpfUnexplained,StockNpfFlushResume) && !r.lost && r.longest==1);
    cold(&r);
    CHECK(report(&r,Write,1,Rw).outcome==StockNpfFlushResume);
    look(&r,Rw); look(&r,Rx);
    CHECK(report(&r,Write,1,Rx).outcome==StockNpfMaterialize && r.lost==1);
    look(&r,Rw);
    CHECK(is(report(&r,Write,1,Rw),StockNpfUnexplained,StockNpfFlushResume));
    look(&r,Rw);
    CHECK(is(report(&r,Write,1,Rw),StockNpfUnexplained,StockNpfTerminal));
    /* Another right than the one the access needs explains nothing. */
    cold(&r);
    CHECK(report(&r,Fetch,1,Ro).outcome==StockNpfMaterialize);
    look(&r,Rw); look(&r,Ro);
    CHECK(report(&r,Fetch,1,Ro).outcome==StockNpfTerminal);
    /* A fetch from an absent page: writable first, executable second. */
    cold(&r);
    CHECK(report(&r,Fetch,0,Gone).outcome==StockNpfMaterialize);
    look(&r,Rw);
    CHECK(report(&r,Fetch,1,Rw).outcome==StockNpfMaterialize);
    look(&r,Rx);
    CHECK(report(&r,Fetch,1,Rx).outcome==StockNpfFlushResume);
    /* Another vCPU mapped the absent page before the report was looked at: no
     * owner is asked with it, and that is done once. */
    cold(&r); ++epoch;
    CHECK(is(report(&r,Fetch,0,Rw),StockNpfCacheMiss,StockNpfFlushResume));
    look(&r,Rw);
    CHECK(is(report(&r,Fetch,1,Rw),StockNpfCacheMiss,StockNpfMaterialize));
    cold(&r);
    CHECK(report(&r,Fetch,0,Rw).outcome==StockNpfFlushResume);
    look(&r,Rw);
    CHECK(is(report(&r,Fetch,0,Rw),StockNpfCacheMiss,StockNpfTerminal));
    /* A write and a fetch at one address and RIP are two faults. */
    cold(&r);
    CHECK(report(&r,Write,1,Ro).outcome==StockNpfMaterialize);
    look(&r,Ro);
    CHECK(report(&r,Fetch,1,Ro).outcome==StockNpfMaterialize && r.reports==1);
    look(&r,Ro);
    CHECK(report(&r,Fetch,1,Ro).outcome==StockNpfTerminal);
    /* Without a look the board has one vCPU: its rule, its outcomes. */
    memset(&r,0,sizeof r);
    for (unsigned n=0;n<5;++n) CHECK(is(report(&r,Fetch,1,Rw),StockNpfCacheMiss,StockNpfMaterialize) && !r.pending && !r.reports);
    CHECK(is(report(&r,Read,0,Rw),StockNpfSpurious,StockNpfResume));
    CHECK(is(report(&r,Read,0,Rw),StockNpfSpurious,StockNpfTerminal) && !r.reports);
    return 0;
}

/* Another classified fault, an address or a RIP in between ends the row. */
static int other_faults(void)
{
    StockNpfInput in, other;
    StockNpfRetry r;
    memset(&in,0,sizeof in);
    in.exitcode=STOCK_NPF_EXITCODE; in.info2=0x5000; in.rip=0x1000; in.kind=StockGpaRam;
    in.info1=STOCK_NPF_FINAL|US|STOCK_NPF_P|STOCK_NPF_RW; in.host=rights(Rwx); in.installed=rights(Rx);
    for (unsigned n=0;n<4;++n) {
        other=in;
        if (n==0) other.info2+=8;
        if (n==1) other.rip+=2;
        if (n==2) { other.kind=StockGpaDevice; other.host=rights(Gone); other.installed=rights(Gone); other.info2=0xfee00000u; }
        cold(&r);
        CHECK(stock_npf_classify(&in,&r).outcome==StockNpfMaterialize); look(&r,Rx);
        if (n<3) {
            const StockNpfVerdict v=stock_npf_classify(&other,&r);
            CHECK(n==2 ? v.outcome==StockNpfEmulate && !r.pending && !r.reports : v.outcome==StockNpfMaterialize && r.reports==1);
            look(&r,Rx);
        }
        CHECK(stock_npf_classify(&in,&r).outcome==(n<3 ? StockNpfMaterialize : StockNpfTerminal));
    }
    /* A device access repeats for ever at one address and RIP. */
    cold(&r);
    other=in; other.kind=StockGpaDevice; other.host=rights(Gone); other.installed=rights(Gone); other.info1&=~STOCK_NPF_P;
    for (unsigned n=0;n<1000;++n) { CHECK(is(stock_npf_classify(&other,&r),StockNpfDevice,StockNpfEmulate) && !r.pending); look(&r,Gone); }
    return 0;
}

/* The longest row of answers without a lost right, over every report, every
 * leaf at the gate and every leaf at the look. `leaves` are the values a leaf
 * can have. With one look per answer `met` and `entry` are all that decides
 * after the first report: a state seen before is not searched again. */
static UINT8 known[1<<16][16];
enum { NoEnd=100 };
static unsigned longest_row(const StockNpfRetry *r, unsigned access, const unsigned *leaves, unsigned count)
{
    unsigned best=0;
    if (r->reports>20) return NoEnd;
    UINT8 *const memo=r->pending ? &known[r->met][r->entry] : 0;
    if (memo && *memo) return *memo-1u;
    for (unsigned p=0;p<2;++p) for (unsigned now=0;now<count;++now) {
        StockNpfRetry a=*r;
        if (report(&a,access,p,leaves[now]).outcome==StockNpfTerminal || a.lost) continue;
        unsigned here=1;
        for (unsigned l=0;l<count;++l) {
            StockNpfRetry b=a;
            look(&b,leaves[l]);
            const unsigned more=1+longest_row(&b,access,leaves,count);
            if (more>here) here=more;
        }
        if (here>best) best=here;
    }
    if (memo) *memo=(UINT8)(best+1u);
    return best;
}
static int bound(void)
{
    static const unsigned every[]={Gone,Ro,Rw,Rx,Rwx,Bad}, owners[]={Gone,Rw,Rx,Rwx};
    for (unsigned access=Read;access<=Fetch;++access) for (unsigned set=0;set<2;++set) {
        StockNpfRetry r;
        cold(&r); ++epoch; /* the first entry unknown: one answer more */
        memset(known,0,sizeof known);
        const unsigned row=set ? longest_row(&r,access,every,6) : longest_row(&r,access,owners,4);
        /* A leaf that is present grants a read: no report of one comes late. */
        CHECK(row==(set ? 8u : 6u)-(access==Read));
    }
    return 0;
}

/* ---- the model ---- */
static UINT64 state;
static UINT64 rnd(void) { state^=state<<13; state^=state>>7; state^=state<<17; return state; }
enum { Honest, NeverGrants, FaultsAlways, Variants };
typedef struct { StockNpfRetry r; unsigned access, entry, in, p, row; } Vcpu;
static unsigned page; /* the one leaf */
static UINT64 steps_done, faults, lost, stops;
static unsigned latest[Variants]; /* the latest stop: reports since the last lost right */

/* The owners of stock_page_exit(): the hole owner maps an absent page writable,
 * whatever the access; a fetch gets read+execute; a write gets writable (image)
 * or both (lazy). A report that no longer fits the leaf has no owner. */
static int answer(unsigned access, unsigned p, unsigned lazy)
{
    if (!p) { if (page&1) return 0; page=Rw; return 1; }
    if (!(page&1) || access==Read) return 0;
    page=access==Fetch ? Rx : lazy ? Rwx : Rw;
    return 1;
}
static int order(unsigned variant, UINT64 seed, unsigned vcpus)
{
    static Vcpu v[4];
    state=seed*0x9e3779b97f4a7c15ull+variant+1; for (unsigned i=0;i<8;++i) (void)rnd();
    epoch=0; page=rnd()%4 ? Rw : Gone;
    /* The image owner takes execute away with every write; after the lazy one
     * the page stays writable and executable and nothing is lost any more. */
    const unsigned lazy=rnd()%4==0;
    for (unsigned k=0;k<vcpus;++k) {
        memset(&v[k],0,sizeof v[k]);
        v[k].access=k==0 ? Fetch : rnd()%2 ? Write : Fetch;
        v[k].r.tables=&epoch; v[k].entry=page; look(&v[k].r,page); v[k].in=1;
    }
    if (variant==NeverGrants) page=Rw;
    for (unsigned n=0;n<4000;++n) {
        Vcpu *a=&v[rnd()%vcpus];
        const int planted=a==&v[0] && variant!=Honest; /* vCPU 0 meets the defect */
        ++steps_done;
        if (variant==NeverGrants && !planted) { ++epoch; continue; } /* a change of another page */
        if (a->in) { /* the guest runs on the leaf of its entry, or a kick ends it before that */
            if (rnd()%3==0) { a->entry=page; look(&a->r,page); continue; }
            const unsigned need=a->access==Write ? 2u : a->access==Fetch ? 4u : 1u;
            if ((a->entry&need) && !(planted && variant==FaultsAlways)) { /* done: it goes on elsewhere and comes back */
                a->r.pending=0; a->row=0; a->entry=page; look(&a->r,page);
                if (a!=&v[0] || variant==Honest) a->access=rnd()%2 ? Write : Fetch;
                continue;
            }
            a->p=a->entry&1; a->in=0; ++faults;
            continue; /* others may act before the lock is taken */
        }
        const unsigned before=page;
        const StockNpfVerdict got=report(&a->r,a->access,a->p,page);
        if (a->r.reports>1 && (a->r.seen&0xf)==StockNpfSeenLost) { ++lost; a->row=1; } else ++a->row;
        if (got.outcome==StockNpfTerminal) {
            if (!planted) { fprintf(stderr,"variant %u seed %llu: vCPU %u stopped, seen %llx\n",variant,(unsigned long long)seed,(unsigned)(a-v),(unsigned long long)a->r.seen); return 1; }
            if (a->row>(variant==NeverGrants ? 3u : 7u)) { fprintf(stderr,"variant %u seed %llu: stop at report %u\n",variant,(unsigned long long)seed,a->row); return 1; }
            if (a->row>latest[variant]) latest[variant]=a->row;
            ++stops;
            return 0;
        }
        if (got.outcome==StockNpfMaterialize) {
            if (!answer(a->access,a->p,lazy)) { fprintf(stderr,"variant %u seed %llu: a report no owner takes, P %u leaf %u\n",variant,(unsigned long long)seed,a->p,page); return 1; }
            ++epoch;
            if (planted && variant==NeverGrants) page=before;
        }
        a->entry=page; look(&a->r,page); a->in=1;
    }
    if (variant!=Honest) { fprintf(stderr,"variant %u seed %llu: the defect never stopped the board\n",variant,(unsigned long long)seed); return 1; }
    return 0;
}

int main(void)
{
    CHECK(!clauses());
    CHECK(!other_faults());
    CHECK(!bound());
    for (unsigned variant=0;variant<Variants;++variant) for (UINT64 seed=1;seed<=3000;++seed)
        CHECK(!order(variant,seed,2+(unsigned)(seed%3)));
    printf("nested fault repeats on several vCPUs: %llu steps, %llu faults, %llu of them after a lost right; "
           "%llu planted boards stopped, at the latest at report %u (never granted) and %u (always faulting)\n",
           (unsigned long long)steps_done,(unsigned long long)faults,(unsigned long long)lost,(unsigned long long)stops,
           latest[NeverGrants],latest[FaultsAlways]);
    CHECK(lost>1000 && stops==2*3000 && latest[NeverGrants]==3);
    puts("PASS");
    return 0;
}
