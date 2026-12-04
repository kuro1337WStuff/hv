/** @file w04_after_bound.h Bounded lifecycle of the pages selected by the original two Windows wrappers. */
#ifndef HV_W04_AFTER_BOUND_H
#define HV_W04_AFTER_BOUND_H
enum { W04AbaInitial=0,W04AbaFree,W04AbaFixed,W04AbaMaxPages=17,
       W04AbaFreeUpper=0x9b1f1,W04AbaFreeUpperRet=0x9b1f6,W04AbaFreeWrapper=0x334b8,W04AbaFreeCall=0x33506,
       W04AbaFreeRet=0x33508,W04AbaFreeCode=0x8198,W04AbaFreeEnd=0x829c,W04AbaFixedUpper=0x9b239,W04AbaFixedUpperRet=0x9b23e,
       W04AbaMapCall=0x9b293,W04AbaMapRet=0x9b295 };
typedef struct {
    unsigned long long base,pages,word,status;
    unsigned parent,wrapper,call,returned,upper_return,branch,branch_to,read_pc,nt_status,slot_pc,frame;
    unsigned long long slot;
} W04AbaReceipt;
typedef struct {
    unsigned long long status,size,key,stride,version,capacity;
    unsigned returned,resumed,valid,stores,count,status_read,read_mask,read,branch,successor,loader,conventional,conflict;
} W04AbaMapReceipt;
typedef struct {
    W04AbaReceipt first,release;
    W04AbaMapReceipt result;
    unsigned kind,spent,before_loader,after_free,left_pages,right_pages,retained,fill_steps,fill_bytes;
    unsigned nt_call,nt_test,retry,buffer_ok,map_nt_call,map_test,nt_map_return,nt_map_status,divide;
} W04AfterBound;
/** A subrange is expressed in EFI pages (not bytes). Reject wrap, misalignment, zero counts
 * and escape at either boundary; do not require equal base or equal count. The original
 * Windows sizing calculation (`w04_bind_pages`) bounds the supplying allocation to 17 pages. */
static inline int w04_aba_subset(unsigned long long base,unsigned long long total,unsigned long long start,unsigned long long pages)
{
    if (!total || total>W04AbaMaxPages || !pages || pages>total || ((base|start)&4095) || start<base ||
        total*4096-1>~base) return 0;
    return (start-base)/4096<=total-pages;
}
/** Original-allocation page bitmap covered by a serialized EFI descriptor; permits unrelated
 * descriptors and fragmentation. Only numerical ranges are compared; never follow PhysicalStart. */
static inline unsigned w04_aba_mask(unsigned long long base,unsigned long long total,unsigned long long start,unsigned long long pages)
{
    if (!w04_aba_subset(base,total,base,total) || !pages || (start&4095) || pages-1>(~start>>12)) return 0;
    unsigned long long last=start+((pages-1)<<12), end=base+((total-1)<<12);
    if (start>end || last<base) return 0;
    unsigned l=(unsigned)(((start>base?start:base)-base)>>12), h=(unsigned)(((last<end?last:end)-base)>>12);
    return ((1u<<(h-l+1))-1)<<l;
}
/** Per-page bitmap relation: anything retained remains loader data; only the fixed reallocation
 * may reclaim pages from the released subset. Reject missing, overlapping or unexpected types. */
static inline int w04_aba_types(unsigned full,unsigned freed,unsigned fixed,unsigned loader,unsigned conventional,unsigned conflict)
{
    return full && freed && fixed && !(freed&~full) && !(fixed&~freed) && !conflict &&
        conventional==(freed&~fixed) && loader==((full&~freed)|fixed);
}
static inline int w04_aba_retry_range(unsigned long long output,unsigned long long pages,unsigned long long buffer,unsigned long long n)
{ return w04_aba_subset(output,pages,output,pages) && output==buffer && n && n<=pages*4096; }
/** Native REP STOSB with TF may retire once per byte, not just once per instruction pointer. */
static inline unsigned w04_aba_step_limit(unsigned kind,unsigned long long pages)
{ return 16384u+(kind==W04AbaFree && pages<=W04AbaMaxPages?(unsigned)pages*4096u:0u); }
static inline int w04_aba_branch(unsigned kind,unsigned r,unsigned op,unsigned op2,unsigned n,
    unsigned status,unsigned long long flags,unsigned long long next)
{
    unsigned neg=status>>31;
    if (((flags>>7)&1)!=neg) return 0;
    if (kind==W04AbaInitial) return r==0x9b1e4 && op==15 && op2==0x88 && n==6 && next==(neg?0x9b76bu:0x9b1eau);
    if (kind==W04AbaFree) return r==0x9b1fa && op==0x79 && n==2 && next==(neg?0x9b1fcu:0x9b205u);
    return kind==W04AbaFixed && r==0x9b242 && op==0x78 && n==2 && next==(neg?0x9b1fcu:0x9b244u);
}
#endif
