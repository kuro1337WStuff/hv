/** @file w04_guest_cr3.h Read-only preflight for the pinned Windows CR3 reload and its two-instruction epilogue. */
#ifndef HV_W04_GUEST_CR3_H
#define HV_W04_GUEST_CR3_H
#include "w02_walk.h"
enum { W04RootLoad=0x10dcbe,W04RootWrite=0x10dcc2,W04RootAdd=0x10dcc5,W04RootRet=0x10dcc9 };
typedef struct {
    unsigned long long origin, loaded, old, requested, bad_table, bad_va;
    unsigned armed, seen, trapped, accepted, nrip, retired, returned, stack, caller, level, fault;
} W04RootSwitch;
enum { W04RootTable=6, W04RootStackAlias, W04RootCycle, W04RootGigabyte };
/** The fixed NPT permits hardware A/D updates only; never follow a substituted parent or leaf. */
static inline int w04_root_link(unsigned long long actual,unsigned long long backing,unsigned long long perm)
{
    return (actual&~0x60ull)==(backing|perm);
}
/** A CR3 write is VMEXIT 0x13, not the CR3 read (3), or the previous #DB. DecodeAssists, when
 * present, binds MOV to its actual GPR; here it must be RAX. The source root can still be rejected. */
static inline int w04_root_receipt(unsigned long long pc,unsigned long long rip,unsigned long long nrip,
    unsigned long long code,unsigned long long info,int assists,unsigned cpl,unsigned mask)
{
    return pc<=0xfffffffcu && pc==rip && nrip==pc+3 && code==0x13 && (!assists || info==(1ull<<63)) && !cpl && mask==0xffffffffu;
}
/** Table lookup callback receives only a guest page number in bytes and an index [0,511]. It must
 * refuse before reading unless the full page has its designated RAM backing and private RW/NX NPT leaf. */
typedef int (*W04TableWord)(void *,unsigned long long,unsigned,unsigned long long *);
/** Walk at most four private table pages without changing CR3, page contents, guest or nested mappings.
 * This guest floor has 4 KiB / 2 MiB pages and no 1 GiB-page feature. Disallow tables overlapping the
 * known writable stack, or cyclic tables; sealed code cannot serve as a table under the NPT check. */
static inline unsigned w04_root_walk(W04RootSwitch *s,unsigned long long root,unsigned va,unsigned stack_page,
    int stack_write,int execute,int nxe,W04TableWord word,void *ctx)
{
    unsigned long long visited[4],tab=root;
    for (unsigned i=0;i<4;++i) {
        unsigned level=3-i; unsigned long long entry;
        s->level=level; s->bad_va=va; s->bad_table=tab;
        if (tab==stack_page) return W04RootStackAlias;
        for (unsigned j=0;j<i;++j) if (visited[j]==tab) return W04RootCycle;
        visited[i]=tab;
        if (!word(ctx,tab,(unsigned)(((unsigned long long)va>>(12+9*level))&511),&entry)) return W04RootTable;
        if (level==2 && (entry&129)==129) return W04RootGigabyte;
        enum W02Walk result=w02_walk_entry(entry,level,va,stack_write,execute,nxe,&tab);
        if (result==W02WalkIdentity) return 0;
        if (result!=W02WalkTable) return (unsigned)result;
    }
    return W02WalkFormat;
}
#endif
