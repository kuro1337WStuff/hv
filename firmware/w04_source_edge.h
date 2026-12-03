/** @file w04_source_edge.h Fixed Windows source-device witness; no guest addresses are dereferenced here. */
#ifndef HV_W04_SOURCE_EDGE_H
#define HV_W04_SOURCE_EDGE_H

enum { W04SourceStart=0x31251, W04SourceCall=0x31288, W04SourceReturn=0x3128a,
       W04SourceSteps=10, W04LoadedGuid=0xac80, W04PathGuid=0xac60,
       W04FirstOutOffset=0x98, W04SecondOutOffset=0x50 };
/* Instruction boundaries only, relative to the authenticated fallthrough. */
static const unsigned char w04_source_bound[W04SourceSteps+1]={0,8,13,20,24,31,34,40,44,48,55};
static inline int w04_source_step(unsigned step, unsigned before_rva, unsigned length)
{
    return step<W04SourceSteps && before_rva==W04SourceStart+(unsigned)w04_source_bound[step] &&
           length==(unsigned)(w04_source_bound[step+1]-w04_source_bound[step]);
}
static inline int w04_source_edge(unsigned step, unsigned before_rva, unsigned after_rva,
                                  unsigned long long expected_rsp, unsigned long long rsp)
{
    return after_rva>=before_rva && w04_source_step(step,before_rva,after_rva-before_rva) && rsp==expected_rsp;
}
/* First output word, then the only three Loaded Image fields read by Windows. */
static inline int w04_source_read(unsigned step, unsigned long long first_slot, unsigned long long loaded,
                                  unsigned long long ea)
{
    if (!step) return first_slot && ea==first_slot;
    unsigned offset=step==3?0x40:step==5?0x48:step==8?0x18:0;
    return offset && loaded && ea>=loaded && ea-loaded==offset;
}
/* UEFI 2.11 §§2.3.4, 9.1, 10.2: EFIAPI arguments and GUIDs in EFI_GUID memory order. */
static inline int w04_source_args(unsigned second, unsigned image_base, unsigned long long rsp,
                                  unsigned long long expected_handle, unsigned long long rcx,
                                  unsigned long long rdx, unsigned long long r8)
{
    unsigned rva=second?W04PathGuid:W04LoadedGuid, off=second?W04SecondOutOffset:W04FirstOutOffset;
    return second<=1 && image_base<=0xffffffffu-rva && rcx==expected_handle &&
           rdx==image_base+rva && r8>=rsp && r8-rsp==off;
}
static inline int w04_source_guid(unsigned second, const unsigned char *guid)
{
    static const unsigned char protocol[2][16]={
        {0xa1,0x31,0x1b,0x5b,0x62,0x95,0xd2,0x11,0x8e,0x3f,0x00,0xa0,0xc9,0x69,0x72,0x3b},
        {0x91,0x6e,0x57,0x09,0x3f,0x6d,0xd2,0x11,0x8e,0x39,0x00,0xa0,0xc9,0x69,0x72,0x3b}
    };
    if (second>1 || !guid) return 0;
    for (unsigned i=0;i<16;++i) if (guid[i]!=protocol[second][i]) return 0;
    return 1;
}
static inline int w04_source_target(unsigned long long entry, unsigned long long slot, unsigned long long rax)
{
    return entry && entry==slot && entry==rax;
}
/* Classify RAX only AFTER a witnessed RET; a nonzero status is still a return. */
enum W04SourceResult { W04SourceSuccess, W04SourceWarning, W04SourceError };
static inline enum W04SourceResult w04_source_result(unsigned long long status)
{
    return status>>63 ? W04SourceError : status ? W04SourceWarning : W04SourceSuccess;
}
#endif
