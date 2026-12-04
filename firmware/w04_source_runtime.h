#ifndef HV_W04_SOURCE_RUNTIME_H
#define HV_W04_SOURCE_RUNTIME_H
#include <Protocol/LoadedImage.h>
_Static_assert(offsetof(EFI_LOADED_IMAGE_PROTOCOL,DeviceHandle)==0x18 &&
               offsetof(EFI_LOADED_IMAGE_PROTOCOL,ImageBase)==0x40 &&
               offsetof(EFI_LOADED_IMAGE_PROTOCOL,ImageSize)==0x48,"pinned x64 Loaded Image ABI");
_Static_assert((unsigned)W04SourceStart==(unsigned)W04CallerFallthrough && W04SourceReturn<W03_TEXT_RVA+W03_TEXT_LEN &&
               W04PathGuid>=W03_TEXT_RVA && W04LoadedGuid+16<=W03_TEXT_RVA+W03_TEXT_LEN &&
               0x19ffc4<=W03_IMAGE_SIZE,"source witness must fit the reviewed image");

/* Private writable NX backing only. The two Windows scratch destinations are
 * in .data; the only other object admitted here is the observed first output. */
static BOOLEAN w04_source_private(UINT8 *vmcb, UINT64 a, UINTN n)
{
    if (a<W02Permanent || !w02_ram(a,n)) return FALSE;
    for (UINT64 q=a&~0xfffull;q<a+n;q+=W01Page)
        if (!w02_identity(vmcb,q,TRUE,FALSE) || !w04_ram_leaf(vmcb,(UINT32)q,W01_NX|7)) return FALSE;
    return TRUE;
}
static const EFI_LOADED_IMAGE_PROTOCOL *w04_source_image(UINT8 *vmcb, const W02State *s)
{
    UINT64 a=s->w04_loaded;
    if ((a&7) || !w04_source_private(vmcb,a,sizeof(EFI_LOADED_IMAGE_PROTOCOL))) return NULL;
    UINT64 end=a+sizeof(EFI_LOADED_IMAGE_PROTOCOL), stack=s->boot_rsp&~0xfffu;
    if ((a<stack+W01Page && end>stack) || (a<s->boot_base+W03_IMAGE_SIZE && end>s->boot_base)) return NULL;
    const EFI_LOADED_IMAGE_PROTOCOL *li=(const EFI_LOADED_IMAGE_PROTOCOL *)w02_back(vmcb,a,sizeof(*li));
    /* Compare pointer values, never follow any interface member. Bind this
     * particular returned interface to W03's measured image and system table. */
    return li->Revision==EFI_LOADED_IMAGE_PROTOCOL_REVISION && (UINTN)li->SystemTable==s->boot_table &&
           (UINTN)li->ImageBase==s->boot_base && li->ImageSize==W03_IMAGE_SIZE ? li:NULL;
}
static const char *w04_source_setup(UINT8 *vmcb, UINT64 *g, W02State *s, UINT32 pc, W02Insn d)
{
    unsigned step=s->w04_source_steps;
    if (!w04_source_step(step,pc-s->boot_base,d.n) || FIELD(UINT64,Rsp)!=s->w04_pre_rsp ||
        d.k!=W02Native || d.rep || d.op16 || d.a32) return "W04 SOURCE INSTRUCTION";
    /* Whole .text matches the private original modulo reviewed fixups and is
     * sealed. These ten fixed PCs have no jumps; also constrain every EA. */
    UINT64 ea=w02_ea(vmcb,g,d);
    switch (step) {
    case 0:
        if (!s->w04_loaded_seen || !w04_source_read(step,s->w04_first_out,0,ea) ||
            w03_le64(w02_back(vmcb,ea,8))!=s->w04_loaded) return "W04 SOURCE OUTPUT SLOT";
        break;
    case 1:
        if (ea!=(UINT64)s->w04_pre_rsp+W04SecondOutOffset || !w04_stack_word(s,ea)) return "W04 SOURCE OUT ADDRESS";
        break;
    case 2:
        if (ea!=s->boot_base+W04PathGuid) return "W04 SOURCE GUID ADDRESS";
        break;
    case 3: case 5: case 8: {
        if (g[1]!=s->w04_loaded || !w04_source_read(step,0,s->w04_loaded,ea)) return "W04 SOURCE FIELD ADDRESS";
        const EFI_LOADED_IMAGE_PROTOCOL *li=w04_source_image(vmcb,s);
        if (!li) return "W04 SOURCE LOADED IMAGE";
        if (step==8) { s->w04_device=(UINTN)li->DeviceHandle; s->w04_device_seen=TRUE; }
#ifdef HV_W04_BUFFER_SOURCE
        if (step==8 && s->w04_device!=s->w04_registered_device) return "W04 SOURCE HANDLE MISMATCH";
#endif
        break;
    }
    case 4: case 6:
        if (ea!=s->boot_base+(step==4?0x19ffb8u:0x19ffc0u) || !w04_source_private(vmcb,ea,step==4?8:4))
            return "W04 SOURCE SCRATCH";
        break;
    case 7:
        if (ea!=s->boot_table+offsetof(EFI_SYSTEM_TABLE,BootServices)) return "W04 SOURCE SYSTEM TABLE";
        break;
    case 9:
        if (ea!=s->w04_bs+offsetof(EFI_BOOT_SERVICES,HandleProtocol)) return "W04 SOURCE SERVICE TABLE";
        break;
    }
    return NULL;
}
static const char *w04_source_call(UINT8 *vmcb, UINT64 *g, W02State *s, UINT64 rsp)
{
    unsigned second=s->w04_returned;
    if (second) {
        s->w04_second_seen=TRUE; s->w04_second_rcx=g[1]; s->w04_second_rdx=g[2]; s->w04_second_out=g[6];
        if (!s->w04_device_seen || s->w04_source_steps!=W04SourceSteps || rsp!=s->w04_pre_rsp)
            return "W04 SOURCE CALL ORDER";
    }
    if (!w04_source_args(second,s->boot_base,rsp,second?s->w04_device:s->boot_handle,g[1],g[2],g[6]) ||
        !w04_stack_word(s,g[6])) return second?"W04 SOURCE CALL ARGUMENTS":"W04 LOADED CALL ARGUMENTS";
    /* Only access the exact, sealed image GUID, not an arbitrary RDX. */
    if (!w02_identity(vmcb,g[2],FALSE,FALSE) || !w04_one_page(g[2],16) ||
        !w04_ram_leaf(vmcb,(UINT32)g[2]&~0xfffu,5)) return "W04 PROTOCOL GUID PAGE";
    const UINT8 *guid=w02_back(vmcb,g[2],16);
    if (second) {
        s->w04_guid_lo=w03_le64(guid); s->w04_guid_hi=w03_le64(guid+8); s->w04_guid_seen=TRUE;
    }
    if (!w04_source_guid(second,guid)) return second?"W04 SOURCE PROTOCOL GUID":"W04 LOADED PROTOCOL GUID";
    if (!second) s->w04_first_out=(UINT32)g[6];
    return NULL;
}
#endif
