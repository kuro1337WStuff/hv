/** @file Cold single-BSP setup shared by the two pinned stock-flash profiles.
 * AMD APM vol. 2 Table 14-3, §§15.5–15.7, Appendix B. Not an entry policy.
 * Call after the outer reservation handoff on the interrupt-disabled BSP. */
#ifndef HV_W01_COLD_H
#define HV_W01_COLD_H

/** Copy the current host GDT to an L1-owned page. Return old/new ten-byte
 * GDTRs without changing hardware; refuse non-GDT host selectors/oversize. */
extern int W01PrepareHostGdt(UINT8 *page, UINT8 gdtrs[20]);
/** Select a prepared host GDTR, or restore the retained original at exit. */
extern void W01LoadGdtr(const UINT8 *gdtr);

/** Initialize the private CPU state, deny-both permission maps and cold NPT.
 * Retain staged split flash. Caller supplies its profile's intercepts before
 * first VMRUN. No guest code, TF, host clock, or firmware services here.
 * @param arena base of the control arena. Its first page (Vmcb) is the VMCB
 *              that receives the reset state: cold setup knows no other. */
static void w01_reset_state(StockArena *arena)
{
    UINT8 *const vmcb=w01_page(arena,Vmcb); /* the VMCB of the first vCPU */
    __stosb(w01_page(arena,0),0,W01Flash*W01Page);
    __stosb(w01_page(arena,Iopm),0xff,5*W01Page);
    w01_memory(arena);
    fixed_vmcb_defaults(vmcb,(UINTN)arena);
    FIELD(UINT64,Pat)=0x0007040600070406ull;
    for (UINTN seg=Es;seg<=0x450;seg+=16) {
        FIELD(UINT16,seg+2)=seg==Cs ? 0x9b : 0x93;
        FIELD(UINT32,seg+4)=0xffff;
    }
    FIELD(UINT16,Cs)=0xf000;
    FIELD(UINT64,Cs+8)=0xffff0000ull;
    FIELD(UINT32,0x464)=FIELD(UINT32,0x484)=0xffff;
    FIELD(UINT16,0x472)=0x82; FIELD(UINT16,0x492)=0x8b;
    FIELD(UINT32,0x474)=FIELD(UINT32,0x494)=0xffff;
    FIELD(UINT64,Rip)=0xfff0;
    FIELD(UINT64,Cr0)=0x60000010u;
    FIELD(UINT64,GuestEfer)=SVME; /* VMRUN internal bit, never advertised */
    FIELD(UINT64,Flags)=2;
}

/** Read-only host capability checks. Return the original host EFER for
 * restoration on success. No SVM instructions and no writes to host MSRs. */
static const char *w01_host_ready(UINT64 *saved_efer)
{
    int r[4];
    __cpuid(r,0);
    if (r[0]<1 || r[1]!=0x68747541 || r[3]!=0x69746e65 || r[2]!=0x444d4163) return "AMD REQUIRED";
    __cpuid(r,1);
    if (!((UINT32)r[2]&(1u<<31)) || !(r[3]&(1u<<16)) || !(r[3]&(1u<<5))) return "VM PAT MSR REQUIRED";
    if (!(r[3]&(1u<<9)) || !(__readmsr(0x1b)&(1u<<8))) return "BSP REQUIRED";
    __cpuid(r,0x40000000);
    const BOOLEAN vmware_vendor=(r[1]==0x61774d56 && r[2]==0x4d566572 && r[3]==0x65726177);
    if ((r[1]!=0x7263694d || r[2]!=0x666f736f || r[3]!=0x76482074) && !vmware_vendor) return "VMWARE/HYPER V REQUIRED";
    __cpuid(r,(int)0x80000000u);
    if ((UINT32)r[0]>=0x80000022u) {
        int ext[4]; __cpuid(ext,(int)0x80000022u);
        if ((ext[0]&2) && (__readmsr(0xc000010fu)&0x40)) return "HOST LBR STACK";
    }
    if ((UINT32)r[0]<0x8000000au) return "NO SVM LEAF";
    __cpuid(r,(int)0x80000001u);
    if (!(r[2]&4) || !(r[3]&(1u<<20))) return "SVM NX REQUIRED";
    __cpuid(r,(int)0x8000000au);
    if ((r[3]&9)!=9 || (UINT32)r[1]<2) return "NPT NRIP ASID";
    if ((__readcr4()&((1u<<12)|(1u<<23))) || (__readmsr(MSR_VM_CR)&(1u<<4))) return "HOST SVM MODE";
    UINT64 efer=__readmsr(MSR_EFER);
    /* VMware exposes nested SVM without pre-setting SVME; the stock path
       enables SVME and NXE immediately after this read-only preflight. */
    if ((efer&0x800)==0 && !vmware_vendor) return "HOST EFER";
    if ((__readeflags()&(0x100u|0x200u)) || __readmsr(0x1d9)!=0) return "HOST DEBUG OR IF";
    *saved_efer=efer;
    return NULL;
}
#endif
