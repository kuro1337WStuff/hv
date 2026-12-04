/** @file w04_dxe_binding.h Causal Windows EfiBS -> AllocatePages binding. Guest RVAs are not runtime receipts. */
#ifndef HV_W04_DXE_BINDING_H
#define HV_W04_DXE_BINDING_H
enum { W04BindUpper=0x9b1db,W04BindUpperRet=0x9b1e0,W04BindWrapper=0x33418,W04BindPrimary=0x33431,
       W04BindReload=0x33469,W04BindGlobal=0x19ff70,W04BindSlot=0x33470,W04BindCall=0x3347f,W04BindRet=0x33481,
       W04BindCode=0x8130,W04BindEnd=0x8197,W04BindStore=0x297c,W04BindNodes=128,W04BindPools=16,W04BindDepth=20,W04BindSteps=16384 };
typedef struct {
    unsigned upper,parent,wrapper,global_pc,global_live,slot_pc,next,phase,call,entry,frame,active,depth,sp[W04BindDepth],ret[W04BindDepth];
    unsigned steps,nodes,denied,decode,store,returned,caller_step,win_copy,nt_return,upper_return,branch,branch_to,read_pc;
    unsigned selected,was_free,is_loader,sampled,at_call,scratch_mask,owner_count,owner_page[W04BindPools];
    unsigned long long node_mask[W04BindPools],origin,table,slot,target,args[4],actual[4],initial,receipt,saved[8],flags,ea,candidate,written,output,status;
    unsigned nt_status;
} W04DxeBinding;
/** Only the 64-byte pool cells reached from the original DXE list heads become writable.
 * Being on the same 4 KiB pool page is not authority to touch a neighboring cell. */
static inline int w04_bind_member(unsigned long long a,unsigned long long n,unsigned pg,unsigned long long mask)
{
    return !(pg&4095) && n && a>=pg && a-pg<4096 && n<=64-(a&63) && ((mask>>((a-pg)/64))&1)!=0;
}
/** The sizing path reads a possibly implementation-specific raw DescriptorSize on EFI_BUFFER_TOO_SMALL.
 * These calculations describe the pinned Windows caller, not a UEFI guarantee on that error. */
static inline int w04_bind_pages(unsigned long long size,unsigned long long stride,unsigned long long count)
{
    if (!size || size>65536 || stride<40 || stride>256 || size>65536-4*stride) return 0;
    return count==1+((size+4*stride+4095)>>12);
}
/** Track exact retired ABI shuffle forms, not 'within N instructions of a matching address'. */
static inline unsigned w04_bind_form(unsigned phase,unsigned r,const unsigned char *p,unsigned n)
{
    static const unsigned pc[]={0x33474,0x33477,0x3347a,0x3347d,W04BindCall};
    static const unsigned char bytes[][3]={{0x4c,0x8b,0xce},{0x4c,0x8b,0xc5},{0x41,0x8b,0xd6},{0x8b,0xcf,0},{0xff,0xd0,0}};
    if (!p || !phase || phase>5 || r!=pc[phase-1] || n!=(phase<=3?3u:2u)) return 0;
    for (unsigned i=0;i<n;++i) if (p[i]!=bytes[phase-1][i]) return 0;
    return 1;
}
/** RDX <- RDI; RCX <- RSI; CALL RAX. No other retired instruction may carry the slot. */
static inline int w04_bind_free_form(unsigned phase,unsigned r,const unsigned char *p,unsigned n)
{
    if (!p) return 0;
    switch (phase) {
    case 1: return r==0x33500 && n==3 && p[0]==0x48 && p[1]==0x8b && p[2]==0xd7;
    case 2: return r==0x33503 && n==3 && p[0]==0x48 && p[1]==0x8b && p[2]==0xce;
    case 3: return r==0x33506 && n==2 && p[0]==0xff && p[1]==0xd0;
    default: return 0;
    }
}
static inline int w04_bind_table_link(unsigned phase,unsigned expected,unsigned pc,unsigned long long prior,unsigned long long steps,
    unsigned long long owner,unsigned long long table,unsigned long long slot,unsigned offset,unsigned long long value,unsigned long long rax)
{ return ((offset==0x28 && phase==5) || (offset==0x30 && phase==3)) &&
         pc==expected && prior==steps && owner && owner<=0xffffffffu-offset && owner==table &&
         slot==table+offset && value && value<=0xffffffffu && rax==value; }
static inline int w04_bind_link(unsigned phase,unsigned expected,unsigned pc,unsigned long long prior,unsigned long long steps,
    unsigned long long owner,unsigned long long table,unsigned long long slot,unsigned long long value,unsigned long long rax)
{ return w04_bind_table_link(phase,expected,pc,prior,steps,owner,table,slot,0x28,value,rax); }
static inline int w04_bind_range(unsigned long long a,unsigned long long n,unsigned long long start,unsigned long long last)
{ return n && start<=a && a<=last && n-1<=last-a; }
/** Return 1 for the sole covering descriptor, 0 for disjoint, -1 for malformed or conflicting.
 * Subtraction avoids treating a wrapped physical end as a usable range. */
static inline int w04_bind_coverage(unsigned long long a,unsigned long long n,unsigned need,
    unsigned long long start,unsigned long long last,unsigned type)
{
    if (!n || n-1>~a || last<start) return -1;
    if (a>last || a+n-1<start) return 0;
    return type==need && !(start&4095) && (last&4095)==4095 && w04_bind_range(a,n,start,last)?1:-1;
}
#endif
