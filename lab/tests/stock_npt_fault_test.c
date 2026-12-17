/* Host test of the nested page fault classifier (firmware/stock_npt_fault.h).
 * One case per row of the Figure 5 fault table, the spurious retry bound,
 * a private page, and every EXITINFO1 bit the classifier decodes.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\stock_npt_fault_test.c
 */
#include <stdio.h>
#include <string.h>
#define HV_NPT_HOST_TYPES 1
#include "../../firmware/stock_npt_fault.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)

static const StockNptRights absent={1,0,0,0,0,0};
static const StockNptRights rwx={1,0,1,1,1,1};
static const StockNptRights rw_nx={1,0,1,1,1,0};
static const StockNptRights ro_x={1,0,1,0,1,1};
static const StockNptRights rsv={1,1,1,1,1,1};
static const StockNptRights unread={0,0,0,0,0,0};
static const StockNptRights supervisor={1,0,1,1,0,1};

/* A final-translation fault at GPA 0x5000, RIP 0x1000, on guest RAM that
 * host policy fully allows and the installed table does not map yet. */
static StockNpfInput fault(UINT64 info1)
{
    StockNpfInput in;
    memset(&in,0,sizeof in);
    in.exitcode=STOCK_NPF_EXITCODE; in.info1=info1; in.info2=0x5000; in.rip=0x1000;
    in.kind=StockGpaRam; in.host=rwx; in.installed=absent;
    return in;
}
static int is(StockNpfVerdict v, StockNpfClass cls, StockNpfOutcome outcome)
{
    return v.cls==cls && v.outcome==outcome;
}

int main(void)
{
    const UINT64 final_read=STOCK_NPF_FINAL|STOCK_NPF_US;
    const UINT64 final_write=final_read|STOCK_NPF_RW;
    const UINT64 final_fetch=final_read|STOCK_NPF_ID;
    StockNpfInput in;
    StockNpfVerdict v;
    StockNpfRetry retry={0,0,0};

    /* Row l1_denied: the guest hypervisor's table lacks the page. Reflect
     * with P = 0 taken from ITS walk, the access bits and the stage. */
    in=fault(final_write); in.nested=TRUE; in.guest=absent;
    v=stock_npf_classify(&in,&retry);
    CHECK(is(v,StockNpfGuestDenied,StockNpfReflect));
    CHECK(v.reflect_info1==(STOCK_NPF_FINAL|STOCK_NPF_US|STOCK_NPF_RW));
    /* Same row, second half: present but denies the write. P = 1. */
    in.guest=ro_x;
    v=stock_npf_classify(&in,&retry);
    CHECK(is(v,StockNpfGuestDenied,StockNpfReflect));
    CHECK(v.reflect_info1==(STOCK_NPF_FINAL|STOCK_NPF_US|STOCK_NPF_RW|STOCK_NPF_P));
    /* An unreadable guest table is an absent one. */
    in.guest=unread;
    v=stock_npf_classify(&in,&retry);
    CHECK(is(v,StockNpfGuestDenied,StockNpfReflect) && !(v.reflect_info1&STOCK_NPF_P));
    /* The guest's denial wins even where the host would also deny: the host
     * view must not leak into what is reflected. */
    in.guest=absent; in.kind=StockGpaPrivate;
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfGuestDenied,StockNpfReflect));

    /* Row l1_misconfiguration: reserved bit in the guest's table. */
    in=fault(final_read); in.nested=TRUE; in.guest=rsv;
    v=stock_npf_classify(&in,&retry);
    CHECK(is(v,StockNpfGuestMisconfigured,StockNpfReflect));
    CHECK(v.reflect_info1==(STOCK_NPF_FINAL|STOCK_NPF_US|STOCK_NPF_RSV|STOCK_NPF_P));

    /* Row cache_miss: both walks allow, the installed table has no leaf. */
    in=fault(final_fetch); in.nested=TRUE; in.guest=rwx;
    v=stock_npf_classify(&in,&retry);
    CHECK(is(v,StockNpfCacheMiss,StockNpfMaterialize) && v.reflect_info1==0);
    /* Without a guest hypervisor the same fault is the lazy-leaf case. */
    in.nested=FALSE; in.guest=unread;
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfCacheMiss,StockNpfMaterialize));
    /* Present but narrower than policy (write to an installed RO+X leaf). */
    in=fault(final_write|STOCK_NPF_P); in.installed=ro_x;
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfCacheMiss,StockNpfMaterialize));
    /* U/S = 0 denies every guest access, so it is a miss, not a grant. */
    in=fault(final_read|STOCK_NPF_P); in.installed=supervisor;
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfCacheMiss,StockNpfMaterialize));

    /* Row l0_denied: the host denies what the guest's table allows.
     * Terminal, nothing reflected. */
    in=fault(final_write); in.nested=TRUE; in.guest=rwx; in.host=ro_x; in.installed=ro_x;
    in.info1|=STOCK_NPF_P;
    v=stock_npf_classify(&in,&retry);
    CHECK(is(v,StockNpfHostDenied,StockNpfTerminal) && v.reflect_info1==0);
    /* Negative case of the assignment: a write fault on a read-only page
     * that policy does not allow to be written is terminal, not widened. */
    in.nested=FALSE;
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfHostDenied,StockNpfTerminal));
    /* A fetch from a page policy keeps non-executable. */
    in=fault(final_fetch|STOCK_NPF_P); in.host=rw_nx; in.installed=rw_nx;
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfHostDenied,StockNpfTerminal));
    /* A private page: terminal whatever the access, whatever is installed. */
    in=fault(final_read); in.kind=StockGpaPrivate;
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfHostDenied,StockNpfTerminal));
    in=fault(final_write); in.kind=StockGpaPrivate; in.host=absent;
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfHostDenied,StockNpfTerminal));
    in=fault(final_read); in.kind=StockGpaUnbacked;
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfHostDenied,StockNpfTerminal));

    /* Row l0_terminal: reserved bits in, or no walk of, the host's tables. */
    in=fault(final_read); in.nested=TRUE; in.guest=rwx; in.host=rsv;
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfHostTerminal,StockNpfTerminal));
    in.host=unread;
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfHostTerminal,StockNpfTerminal));
    in=fault(final_read); in.installed=rsv;
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfHostTerminal,StockNpfTerminal));
    in.installed=unread;
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfHostTerminal,StockNpfTerminal));
    /* Hardware reports RSV = 1 and the guest's table does not explain it. */
    in=fault(final_read|STOCK_NPF_RSV|STOCK_NPF_P);
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfHostTerminal,StockNpfTerminal));
    in.nested=TRUE; in.guest=rwx;
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfHostTerminal,StockNpfTerminal));

    /* Row spurious P = 0 (erratum 1621): the first is resumed unchanged,
     * the repeat at the same GPA and RIP is terminal. */
    memset(&retry,0,sizeof retry);
    in=fault(final_read); in.installed=rwx;
    v=stock_npf_classify(&in,&retry);
    CHECK(is(v,StockNpfSpurious,StockNpfResume) && retry.pending && retry.gpa==0x5000 && retry.rip==0x1000);
    v=stock_npf_classify(&in,&retry);
    CHECK(is(v,StockNpfSpurious,StockNpfTerminal) && !retry.pending);
    /* A different RIP or GPA is a different fault: one retry each. */
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfSpurious,StockNpfResume));
    in.rip=0x1008;
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfSpurious,StockNpfResume));
    in.info2=0x6000;
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfSpurious,StockNpfResume));
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfSpurious,StockNpfTerminal));
    /* Any other classified fault in between supersedes the record. */
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfSpurious,StockNpfResume));
    { StockNpfInput other=fault(final_write);
      CHECK(is(stock_npf_classify(&other,&retry),StockNpfCacheMiss,StockNpfMaterialize) && !retry.pending); }
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfSpurious,StockNpfResume));
    /* No record to bound the retry: terminal at once. */
    CHECK(is(stock_npf_classify(&in,NULL),StockNpfSpurious,StockNpfTerminal));
    /* Spurious needs a leaf that grants THIS access: a write to an RO leaf
     * reported with P = 0 is not spurious. */
    in=fault(final_write); in.installed=ro_x;
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfCacheMiss,StockNpfMaterialize));
    /* P = 1 reported for an access the installed leaf grants: no table
     * explains it. Flush and resume once; the repeat is terminal; with no
     * record to bound it, terminal at once. */
    in=fault(final_write|STOCK_NPF_P); in.installed=rwx;
    memset(&retry,0,sizeof retry);
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfUnexplained,StockNpfFlushResume) && retry.pending);
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfUnexplained,StockNpfTerminal) && !retry.pending);
    CHECK(is(stock_npf_classify(&in,NULL),StockNpfUnexplained,StockNpfTerminal));
    /* The record is one per vCPU: a spurious fault and then an unexplained
     * one at the same GPA and RIP is still a repeat. */
    in.info1&=~STOCK_NPF_P;
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfSpurious,StockNpfResume));
    in.info1|=STOCK_NPF_P;
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfUnexplained,StockNpfTerminal));

    /* Device page: emulate while absent, and a write to a present read-only
     * ROM leaf; a leaf that grants the access there is unexplained. */
    in=fault(final_write); in.kind=StockGpaDevice; in.host=absent;
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfDevice,StockNpfEmulate));
    in.info1|=STOCK_NPF_P; in.installed=ro_x;
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfDevice,StockNpfEmulate));
    in.installed=rwx;
    CHECK(is(stock_npf_classify(&in,NULL),StockNpfUnexplained,StockNpfTerminal));

    /* EXITINFO1 decode. Bit 33: a guest page-table access is a user write;
     * it needs a writable leaf, so a read-only table page is a miss. */
    in=fault(STOCK_NPF_TABLE|STOCK_NPF_US|STOCK_NPF_RW|STOCK_NPF_P); in.installed=ro_x;
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfCacheMiss,StockNpfMaterialize));
    in.nested=TRUE; in.guest=absent;
    v=stock_npf_classify(&in,&retry);
    CHECK(is(v,StockNpfGuestDenied,StockNpfReflect) &&
          v.reflect_info1==(STOCK_NPF_TABLE|STOCK_NPF_US|STOCK_NPF_RW));
    /* US = 0 in the report does not change the class (guest accesses are
     * user accesses; the reflected code always carries US = 1). */
    in=fault(STOCK_NPF_FINAL);
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfCacheMiss,StockNpfMaterialize));
    /* Undecodable: no stage, both stages, write+fetch, fetch of a table,
     * a bit of a feature that is off, or not an NPF at all. */
    in=fault(STOCK_NPF_US);
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfHostTerminal,StockNpfTerminal));
    in=fault(STOCK_NPF_FINAL|STOCK_NPF_TABLE|STOCK_NPF_US);
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfHostTerminal,StockNpfTerminal));
    in=fault(final_write|STOCK_NPF_ID);
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfHostTerminal,StockNpfTerminal));
    in=fault(STOCK_NPF_TABLE|STOCK_NPF_US|STOCK_NPF_ID);
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfHostTerminal,StockNpfTerminal));
    in=fault(final_read|(1ull<<6));
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfHostTerminal,StockNpfTerminal));
    in=fault(final_read|(1ull<<38)); in.nested=TRUE; in.guest=absent;
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfHostTerminal,StockNpfTerminal));
    in=fault(final_read); in.exitcode=0x401;
    CHECK(is(stock_npf_classify(&in,&retry),StockNpfHostTerminal,StockNpfTerminal));
    CHECK(is(stock_npf_classify(NULL,&retry),StockNpfHostTerminal,StockNpfTerminal));

    for (unsigned c=0;c<StockNpfClassCount;++c) CHECK(stock_npf_class_name((StockNpfClass)c)[0]);
    puts("PASS: nested page fault classes: guest_denied, guest_misconfiguration, cache_miss, "
         "host_denied, host_terminal, spurious (retry once, repeat terminal), private page terminal.");
    return 0;
}
