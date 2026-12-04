/** @file w04_stage_edge.h Windows parameter-builder / Boot Manager / library handoff evidence. */
#ifndef HV_W04_STAGE_EDGE_H
#define HV_W04_STAGE_EDGE_H
enum { W04InputCall=0x1fbd4, W04InputEntry=0x311dc, W04InputRet=0x1fbd9,
       W04MainCall=0x1fbe8, W04MainEntry=0x1fd48, W04MainRet=0x1fbed,
       W04LibCall=0x1fe75, W04LibEntry=0x6fcfc, W04LibRet=0x1fe7a,
       W04FwCall=0x70e4c, W04FwEntry=0x32278, W04FwRet=0x70e51,
       W04ArchCall=0x70ed9, W04ArchEntry=0x10c3d4 };
enum { W04Built=1, W04Main=2, W04Library=4, W04Firmware=8, W04Installed=16, W04Architecture=32 };
/** A previous sampled word alone cannot bootstrap an outer CALL frame. */
static inline int w04_stage_outer(unsigned long long base, unsigned long long entry_sp,
                                  unsigned long long sp, unsigned long long next, unsigned long long pushed)
{
    return entry_sp>=48 && (entry_sp&15)==8 && sp==entry_sp-48 && next==base+W04InputEntry && pushed==base+W04InputRet;
}
/** 16-bit data operations retain the original decoder's TF-safe classification. Do not admit operand-size
 * prefixes on stack/control transfers or bit-string addressing. */
static inline int w04_stage_word(unsigned op, unsigned op2)
{
    return (op<0x40 && (op&7)<=5) || (op>=0x80 && op<=0x8b && op!=0x82) || op==0xc7 ||
           (op>=0xb8 && op<=0xbf) || op==0xf7 || op==0xd1 || op==0xd3 || op==0xc1 ||
           (op==0x0f && ((op2>=0x40 && op2<=0x4f) || op2==0x1f));
}
/** A register CALL may name a slot only when the just-retired native table load reached this CALL,
 * in this same register, at full width. Destination equivalence alone is not slot provenance. */
static inline int w04_stage_slot_link(unsigned long long pc, unsigned long long armed_pc,unsigned reg,unsigned armed_reg,
                                      unsigned long long target, unsigned long long loaded)
{
    return armed_pc && pc==armed_pc && reg==armed_reg && target && target==loaded;
}
/** Genuine intercepted, uncompleted RDMSR. No host MSR access or guest output/update follows. */
static inline int w04_stage_msr_receipt(unsigned long long pc, unsigned long long rip, unsigned long long nrip,
                                        unsigned long long exitcode, unsigned long long info)
{
    return pc==rip && nrip==pc+2 && exitcode==0x7c && !info;
}
#endif
