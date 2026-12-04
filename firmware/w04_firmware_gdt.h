/** @file w04_firmware_gdt.h Authority for the read-only firmware table, not for the LGDT operand or IDT. */
#ifndef HV_W04_FIRMWARE_GDT_H
#define HV_W04_FIRMWARE_GDT_H
#include "w04_guest_cr3.h"
/** Match a complete, stage-captured m16:64 to the GDTR actually used in the pinned VTF transition.
 * A different table in the same flash page, even with plausible descriptors, is not authorized. */
static inline int w04_fw_gdt_matches(unsigned which,unsigned long long base,unsigned limit,
    unsigned long long vtf,unsigned vtf_limit,unsigned long long saved,unsigned saved_limit)
{
    return !which && vtf && limit<=0xffff && base==vtf && base==saved && limit==vtf_limit && limit==saved_limit;
}
/** The whole inclusive table must lie inside the immutable CODE member below 4 GiB. Never round a
 * guest operand down or truncate it before establishing this domain; VARS is a different member. */
static inline int w04_fw_gdt_span(unsigned long long base,unsigned limit,unsigned code_gpa,unsigned code_bytes)
{
    return limit<=0xffff && code_bytes && code_bytes<=0x100000000ull-code_gpa && base>=code_gpa &&
           base-code_gpa<code_bytes && limit<code_bytes-(base-code_gpa);
}
/** Fixed split-flash NPT. W02 re-seals the VTF page NX after reset. Require exact backing and
 * RO/NX at the leaf, never accepting an executable or writable alias. Allow hardware A/D only. */
static inline int w04_fw_gdt_npt(unsigned long long l4,unsigned long long l3,unsigned long long l2,unsigned long long l1,
    unsigned long long pdpt,unsigned long long pd,unsigned long long pt,unsigned long long backing)
{
    return w04_root_link(l4,pdpt,7) && w04_root_link(l3,pd,7) && w04_root_link(l2,pt,7) &&
           w04_root_link(l1,backing,(1ull<<63)|5);
}
#endif
