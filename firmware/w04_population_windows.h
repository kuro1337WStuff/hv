/** @file w04_population_windows.h Pinned WINBOOT map-consumer receipts. Guest addresses are numbers, never host pointers. */
#ifndef HV_W04_POPULATION_WINDOWS_H
#define HV_W04_POPULATION_WINDOWS_H
#include "w04_boot_map.h"

enum { W04WinType,W04WinPhysical,W04WinVirtual,W04WinPages,W04WinAttribute,W04WinFields };
typedef struct {
    unsigned pc,ea,offset,index,field_offset,width,load_width,xmm,lane_offset;
    unsigned copy_pc,copy_ea,use_pc,use_reg;
    unsigned long long source,result,use_result;
} W04PopWinField;
typedef struct {
    /* First descriptor only; pc=0 / copy_pc=0 / use_pc=0 mean no respective retirement.
     * ea is the address of this field, not necessarily the start of the vector operand. */
    W04PopWinField field[W04WinFields];
    unsigned part,descriptors,map_ea,local_ea,type_used,attr_used;
    unsigned rem_branch,stride_branch,nonempty_branch,type_call,type_branch,type_next,type_ret,translated;
    unsigned align_branch,align_next,follow_pc,follow_next,cleanup_pc,cleanup_next,closed;
    unsigned long long raw[5]; /* current descriptor's 40 bytes received in guest XMM lanes; includes padding */
    unsigned char returned_prefix[40]; /* first record at successful serialization audit; not a Windows read */
} W04PopWindows;
static inline void w04_win_snapshot(W04PopWindows *w,const unsigned char *p)
{
    for (unsigned i=0;i<sizeof(w->returned_prefix);++i) w->returned_prefix[i]=p[i];
}

typedef struct { unsigned rva,n,offset,width,xmm,store; unsigned char bytes[6]; } W04WinVector;
/* IDA: MmFwGetMemoryMap's straight-line descriptor copy. MOVSD here is a legacy bit copy,
 * not FP arithmetic. No other PC, prefix, addressing mode, width or XMM register is admitted. */
static const W04WinVector w04_win_vectors[]={
    {0x9b3ad,4,0,16,0,0,{0x41,0x0f,0x10,0x06}},
    {0x9b3b1,5,16,16,1,0,{0x41,0x0f,0x10,0x4e,0x10}},
    {0x9b3b6,4,0,16,0,1,{0x0f,0x11,0x45,0xd7}},
    {0x9b3ba,6,32,8,0,0,{0xf2,0x41,0x0f,0x10,0x46,0x20}},
    {0x9b3c0,5,32,8,0,1,{0xf2,0x0f,0x11,0x45,0xf7}},
    {0x9b3c5,4,16,16,1,1,{0x0f,0x11,0x4d,0xe7}}
};
static inline int w04_win_vec_form(unsigned part,unsigned rva,const unsigned char *p,unsigned avail)
{
    if (part>=6) return 0;
    const W04WinVector *v=&w04_win_vectors[part];
    if (rva!=v->rva || avail<v->n) return 0;
    for (unsigned i=0;i<v->n;++i) if (p[i]!=v->bytes[i]) return 0;
    return 1;
}
/* Index uses the returned stride, not sizeof(EFI_MEMORY_DESCRIPTOR). Never classify padding,
 * an intra-field byte, a write, a partial last descriptor, or unused input capacity as a field. */
static inline int w04_win_field(unsigned long long base,unsigned long long bytes,unsigned long long stride,
                                unsigned long long ea,unsigned width,int store,unsigned *index,unsigned *field)
{
    if (store || !base || bytes>W04MapMax || stride<40 || !w04_map_span(base,bytes,0,0x100000000ull) ||
        bytes%stride || !w04_map_span(ea,width,base,bytes)) return 0;
    unsigned long long offset=ea-base,local=offset%stride;
    if (local>32 || (local&7) || width!=(local?8u:4u)) return 0;
    *index=(unsigned)(offset/stride); *field=(unsigned)(local/8); return 1;
}
/* Validate the complete ABI result and the exact next descriptor in iteration order. No
 * significance is assigned to a pointer returned with an EFI error, even if its bytes look valid. */
static inline int w04_win_cursor(const W04BootMap *m,unsigned index,unsigned long long cursor)
{
    return !m->active && m->returned && m->resumed && !m->status && m->valid==31 && m->stores==31 &&
        m->capacity<=W04MapMax && m->value[0]<=m->capacity && m->value[3]>=40 && m->value[4]==1 &&
        w04_map_span(m->arg[1],m->value[0],0,0x100000000ull) && m->arg[1] &&
        !(m->value[0]%m->value[3]) && m->desc_count==m->value[0]/m->value[3] && index<m->desc_count &&
        cursor==m->arg[1]+index*m->value[3];
}
/* A reviewed scalar reads the stack COPY. Its field provenance is not a direct scalar load
 * from the map. Checking the full GPR also checks the zero extension of the 32-bit Type. */
static inline int w04_win_use(unsigned rva,unsigned *field,unsigned *reg,unsigned *rex,unsigned *modrm)
{
    switch (rva) {
    case 0x9b3d9: *field=W04WinType; *reg=1; *rex=0; *modrm=0x4d; break;
    case 0x9b3e1: *field=W04WinPhysical; *reg=7; *rex=0x48; *modrm=0x7d; break;
    case 0x9b3e8: *field=W04WinPages; *reg=14; *rex=0x4c; *modrm=0x75; break;
    case 0x9b428: case 0x9b488: case 0x9b509: case 0x9b550: case 0x9b5f5:
        *field=W04WinAttribute; *reg=1; *rex=0x48; *modrm=0x4d; break;
    default: return 0;
    }
    return 1;
}
static inline int w04_win_loaded(unsigned field,unsigned op,unsigned width,unsigned long long copy,
    unsigned long long ea,unsigned long long map_word,unsigned long long memory,unsigned long long result)
{
    return field<W04WinFields && op==0x8b && width==(field?8u:4u) && w04_map_span(copy,40,0,0x100000000ull) &&
        ea==copy+8u*field && memory==(field?map_word:(unsigned)map_word) && result==memory;
}
static inline int w04_win_type_edge(unsigned type,unsigned long long flags,unsigned long long next_rva)
{
    /* BlMmTranslateEfiMemoryType: CMP ECX,8; JG (signed, not unsigned). */
    int taken=type>8 && type<0x80000000u;
    return (!(flags&0x40) && !(((flags>>7)^(flags>>11))&1))==taken && next_rva==(taken?0x98387u:0x98335u);
}
#endif
