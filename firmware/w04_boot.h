#ifndef HV_W04_BOOT_H
#define HV_W04_BOOT_H
/* No target-selection interface. The only initial RIP is the one left by
 * w03_entry on this BSP. No guest instruction or call result is emulated. */
enum { W04StepLimit=4096 };
#if defined(HV_W04_CALLER) && !defined(HV_W04_RETURN)
#error HV_W04_CALLER requires the authenticated HandleProtocol return profile
#endif
#if defined(HV_W04_AFTER_SOURCE) && !defined(HV_W04_BUFFER_SOURCE)
#error HV_W04_AFTER_SOURCE requires the registered source and witnessed path output
#endif
#if defined(HV_W04_ALLOCATE_RETURN) && !defined(HV_W04_AFTER_SOURCE)
#error HV_W04_ALLOCATE_RETURN requires the authenticated AllocatePages CALL
#endif
#if defined(HV_W04_POST_ALLOCATE) && !defined(HV_W04_ALLOCATE_RETURN)
#error HV_W04_POST_ALLOCATE requires the authenticated allocator return and caller branch
#endif
#if defined(HV_W04_APP_HANDOFF) && !defined(HV_W04_POST_ALLOCATE)
#error HV_W04_APP_HANDOFF requires the witnessed application-entry builder return
#endif
#if defined(HV_W04_GUEST_TSC_READ) && !defined(HV_W04_APP_HANDOFF)
#error HV_W04_GUEST_TSC_READ requires the sealed Windows stage
#endif
#if defined(HV_W04_GUEST_CR0) && !defined(HV_W04_GUEST_TSC_READ)
#error HV_W04_GUEST_CR0 requires the witnessed Windows clock-read continuation
#endif
#if defined(HV_W04_GUEST_CR3) && !defined(HV_W04_GUEST_CR0)
#error HV_W04_GUEST_CR3 requires the genuine Windows paging-query return
#endif
#if defined(HV_W04_GUEST_GDTR) && !defined(HV_W04_GUEST_CR3)
#error HV_W04_GUEST_GDTR requires the verified guest paging-context reload and return
#endif
#if defined(HV_W04_FIRMWARE_GDT) && !defined(HV_W04_GUEST_GDTR)
#error HV_W04_FIRMWARE_GDT requires the verified Windows descriptor-load path
#endif
#if defined(HV_W04_SEGMENT_RESTORE) && !defined(HV_W04_FIRMWARE_GDT)
#error HV_W04_SEGMENT_RESTORE requires the observed read-only firmware GDT restore
#endif
#if defined(HV_W04_SEGMENT_STATE) && !defined(HV_W04_SEGMENT_RESTORE)
#error HV_W04_SEGMENT_STATE requires the verified native segment-restore path
#endif
#if defined(HV_W04_SEGMENT_LIMIT) && !defined(HV_W04_SEGMENT_STATE)
#error HV_W04_SEGMENT_LIMIT requires the native segment-state receipt
#endif
#if defined(HV_W04_GUEST_IF) && !defined(HV_W04_SEGMENT_LIMIT)
#error HV_W04_GUEST_IF requires the verified segment and caller return
#endif
#if defined(HV_W04_BOOT_CPUID) && !defined(HV_W04_GUEST_IF)
#error HV_W04_BOOT_CPUID requires the verified isolated guest context return
#endif
#if defined(HV_W04_BOOT_MAP) && !defined(HV_W04_BOOT_CPUID)
#error HV_W04_BOOT_MAP requires the sealed staged Windows caller
#endif
#ifdef HV_W04_SOURCE_DEVICE
#ifndef HV_W04_CALLER
#error HV_W04_SOURCE_DEVICE requires the authenticated first return and real caller branch
#endif
#include "w04_source_edge.h"
#endif
#ifdef HV_W04_RETURN
#include "w04_return_edge.h"
enum { W04HandleCallRva=0x31243, W04HandleReturnRva=0x31245, W04HandleDxeRva=W03_HANDLE_PROTOCOL_RVA };
_Static_assert(offsetof(EFI_BOOT_SERVICES,HandleProtocol)==0x98,"pinned x64 EFI service ABI");
_Static_assert(W04HandleCallRva>=W03_TEXT_RVA && W04HandleReturnRva<W03_TEXT_RVA+W03_TEXT_LEN &&
               W04HandleDxeRva>=W02_DXE_TEXT_RVA && W04HandleDxeRva<W02_DXE_TEXT_RVA+W02_DXE_TEXT_LEN,
               "witness PCs must lie in the measured text extents");
#ifdef HV_W04_CALLER
#include "w04_caller_edge.h"
_Static_assert((UINT32)W04CallerNop==(UINT32)W04HandleReturnRva && W04CallerTaken<W03_TEXT_RVA+W03_TEXT_LEN,
               "caller edges must lie in the measured Windows text");
/** Admit exactly the reviewed decoder shape at each pinned RVA, before VMRUN.
 * The NOP's ModRM names RAX but causes no architectural memory access. */
static BOOLEAN w04_caller_insn(unsigned step, UINT32 rva, W02Insn d)
{
    if (d.k!=W02Native || d.rep || d.op16 || d.a32) return FALSE;
    if (step==0) return rva==W04CallerNop && d.n==3 && !d.rex && d.op==0x0f && d.op2==0x1f && !d.modrm;
    if (step==1) return rva==W04CallerTest && d.n==3 && d.rex==0x48 && d.op==0x85 && d.modrm==0xc0;
    return step==2 && rva==W04CallerJnz && d.n==6 && !d.rex && d.op==0x0f && d.op2==0x85;
}
#endif
#endif

static const EFI_BOOT_SERVICES *w04_services(UINT8 *vmcb, const W02State *s, UINT64 *address)
{
    const EFI_SYSTEM_TABLE *st=(const EFI_SYSTEM_TABLE *)w03_object(vmcb,s->boot_table,sizeof(*st));
    if (!st || st->Hdr.Signature!=EFI_SYSTEM_TABLE_SIGNATURE || st->Hdr.HeaderSize!=sizeof(*st)) return NULL;
    *address=(UINTN)st->BootServices;
    const EFI_BOOT_SERVICES *bs=(const EFI_BOOT_SERVICES *)w03_object(vmcb,*address,sizeof(*bs));
    if (!bs || bs->Hdr.Signature!=EFI_BOOT_SERVICES_SIGNATURE || bs->Hdr.HeaderSize!=sizeof(*bs) ||
        (UINTN)bs->StartImage!=s->start_service || !w03_dxe_pc(vmcb,s,(UINTN)bs->LoadImage)) return NULL;
    return bs;
}
static void w04_bind_services(UINT8 *vmcb, W02State *s)
{
    /* Sample at the real DXE ready exit, before any Windows code executes.
     * Keep only the private guest address and digest, never a guest pointer. */
    UINT64 address=0;
    const EFI_BOOT_SERVICES *bs=w04_services(vmcb,s,&address);
    if (bs) { hv_sha256((const UINT8 *)bs,sizeof(*bs),s->w04_bs_digest); s->w04_bs=(UINT32)address; }
}

static BOOLEAN w04_ram_leaf(UINT8 *vmcb, UINT32 page, UINT64 permissions)
{
    UINT64 leaf=*w02_leaf(vmcb,page);
    return (leaf&0xffffffffff000ull)==(UINTN)w02_back(vmcb,page,1) && (leaf&(W01_NX|7))==permissions;
}
static const char *w04_seal(UINT8 *vmcb, W02State *s, UINT32 text, UINT32 end)
{
    /* The source was hashed before reset and has never had a writable NPT
     * alias. Recheck backing and permissions; the loaded copy must still
     * match the pin modulo precisely W03's reviewed DIR64 relocations. */
    for (UINT32 q=W03FileGpa;q<W03FileGpa+W03_FILE_SIZE;q+=W01Page)
        if (!w04_ram_leaf(vmcb,q,W01_NX|5)) return "W04 ORIGINAL PAGE";
    if (!w03_loaded_text(vmcb,s->boot_base)) return "W04 RELOCATED TEXT";
    UINT32 entry_page=s->boot_pc&~0xfffu;
    for (UINT32 q=text;q<end;q+=W01Page)
        if (!w04_ram_leaf(vmcb,q,W01_NX|(q==entry_page?5u:7u))) return "W04 LOADED PAGE";
    /* All initialized pages are now authenticated. Seal the entire extent,
     * so a real branch between its pages does not incur an artificial NPF.
     * Only TF-safe instructions may run; w01_enter flushes the guest ASID. */
    w02_seal(vmcb,text,end-text);
    return NULL;
}
static BOOLEAN w04_one_page(UINT64 a, UINTN size)
{
    return (a&(W01Page-1))<=W01Page-size;
}
#ifdef HV_W04_RETURN
/* Do not discover or follow a new stack. Admit only aligned words on the
 * same writable, private NX page as W03's observed Windows entry frame. */
static BOOLEAN w04_stack_page(UINT8 *vmcb, const W02State *s)
{
    UINT32 page=s->boot_rsp&~0xfffu;
    return page>=W02Permanent && w02_ram(page,W01Page) && !w02_inside(page,s->boot_base,W03_IMAGE_SIZE) &&
           w02_identity(vmcb,page,TRUE,FALSE) && w04_ram_leaf(vmcb,page,W01_NX|7);
}
static BOOLEAN w04_stack_word(const W02State *s, UINT64 a)
{
    return !(a&7) && a<=s->boot_rsp && (a>>12)==(s->boot_rsp>>12);
}
#endif
static const char *w04_operands(UINT8 *vmcb, UINT64 *g, W02Insn d, W02State *s, UINT64 frame)
{
    /* Consume only the existing W02 decoder's native scalar forms. Reject
     * exotic prefixes and bit-string memory indexing. Do not resolve data
     * faults, decode new instructions, or touch a guest operand. For an
     * explicit scalar operand, conservatively bound its maximum eight bytes. */
    BOOLEAN op16=d.op16;
#ifdef HV_W04_POST_ALLOCATE
    /* Within the named continuation only: 16-bit MOV store and alignment NOP.
     * The real bytes, EA and conservative memory bound remain unchanged. */
    if (s->post_start && !(d.rex&8) && (d.op==0x89 || (d.op==0x0f && d.op2==0x1f))) op16=FALSE;
#endif
#ifdef HV_W04_APP_HANDOFF
    if (s->stage_start && !(d.rex&8) && w04_stage_word(d.op,d.op2)) op16=FALSE;
#endif
    if (d.k!=W02Native || d.rep || op16 || d.a32) return "W04 UNSUPPORTED INSN";
    UINT8 op=d.op, sub=(d.modrm>>3)&7;
    BOOLEAN mem=FALSE;
    if (op==0x0f) {
        UINT8 op2=d.op2;
        if ((op2>=0x80 && op2<=0x8f) || (op2>=0xc8 && op2<=0xcf) || op2==0x1f) mem=FALSE;
        else if (d.modrm<0xc0 && (op2==0xa3 || op2==0xab || op2==0xb3 || op2==0xbb || op2==0xba))
            return "W04 UNSUPPORTED INSN";
        else mem=d.modrm<0xc0;
    } else if ((op<0x40 && (op&7)<=3) || op==0x63 || op==0x69 || op==0x6b ||
               (op>=0x80 && op<=0x8c) || op==0xc0 || op==0xc1 || op==0xc6 || op==0xc7 ||
               (op>=0xd0 && op<=0xd3) || op==0xf6 || op==0xf7 || op==0xfe || op==0xff) mem=d.modrm<0xc0;
    if (mem) {
        UINT64 ea=w02_ea(vmcb,g,d);
#ifdef HV_W04_ALLOCATE_RETURN
        if (s->alloc_start) { s->alloc_ea=ea; s->alloc_mem=TRUE; }
#endif
        if (!w04_one_page(ea,8)) {
#ifdef HV_W04_APP_HANDOFF
            if (!s->stage_start || !w02_ram(ea,8) || !w02_identity(vmcb,ea+7,FALSE,FALSE) ||
                (*w02_leaf(vmcb,ea+7)&0xffffffffff001ull)!=((UINTN)w02_back(vmcb,(ea+7)&~0xfffull,1)|1ull))
#endif
                return "W04 DATA PAGE EDGE";
        }
#ifdef HV_W04_RETURN
        /* The fixed witness does not need aliases, MMIO or wide addresses. */
        if (!w02_ram(ea,8) || !w02_identity(vmcb,ea,FALSE,FALSE) ||
            (*w02_leaf(vmcb,ea)&0xffffffffff001ull)!=((UINTN)w02_back(vmcb,ea&~0xfffull,1)|1ull))
            return "W04 UNOWNED OPERAND";
#endif
        if ((op==0x86 || op==0x87) && (ea&7)) return "W04 UNALIGNED XCHG";
    }
    UINT64 rsp=FIELD(UINT64,Rsp);
    if ((op>=0x50 && op<=0x57) || op==0x68 || op==0x6a || op==0xe8 || (op==0xff && (sub==2 || sub==6))) rsp-=8;
    else if (op==0xc9) rsp=w02_reg(vmcb,g,5);
    else if (op!=0xc3 && !(op>=0x58 && op<=0x5f)) return NULL;
#ifdef HV_W04_RETURN
    if (!w04_stack_word(s,rsp) || (frame && (rsp>frame || (rsp==frame && op!=0xc3))))
        return "W04 UNOWNED STACK";
#else
    (void)s; (void)frame;
#endif
    return w04_one_page(rsp,8)?NULL:"W04 STACK PAGE EDGE";
}

static UINT64 w04_slot(UINT8 *vmcb, W02State *s, UINT64 operand)
{
    if (operand<s->w04_bs) return 0;
    UINT64 off=operand-s->w04_bs;
    if ((off&7) || off<sizeof(EFI_TABLE_HEADER) || off>sizeof(EFI_BOOT_SERVICES)-8 ||
        off==offsetof(EFI_BOOT_SERVICES,Reserved)) return 0;
    UINT64 table=0;
    const EFI_BOOT_SERVICES *bs=w04_services(vmcb,s,&table);
    if (!bs || table!=s->w04_bs || !w01_digest((const UINT8 *)bs,sizeof(*bs),s->w04_bs_digest)) return 0;
    return w03_le64((const UINT8 *)bs+(UINTN)off);
}
#ifndef HV_W04_RETURN
static const char *w04_transfer(UINT8 *vmcb, W02State *s, W02Insn d, UINT64 operand, UINT64 expected, UINT64 old_rsp)
{
    /* A jump, return, direct call or register call can land on a service
     * address without ever reading its slot. Never infer a slot from RIP.
     * expected was read from the authenticated identity mapping BEFORE the
     * CPU read the operand and pushed its return address. */
    if (!operand || !w03_dxe_pc(vmcb,s,s->w04_target)) return "W04 UNCLASSIFIED TRANSFER";
    if (!expected || expected!=s->w04_target) return "W04 UNVERIFIED SERVICE SLOT";
    UINT64 rsp=FIELD(UINT64,Rsp), ret=(UINT64)s->w04_pc+d.n;
    const UINT8 *frame=w03_object(vmcb,rsp,40);
    if (!frame || !w04_one_page(rsp,40) || (rsp&15)!=8 || rsp+8!=old_rsp || old_rsp>s->boot_rsp ||
        w02_inside(rsp,s->boot_base,W03_IMAGE_SIZE) || w02_inside(rsp+39,s->boot_base,W03_IMAGE_SIZE) ||
        !w02_inside(ret,s->boot_base+W03_TEXT_RVA,W03_TEXT_LEN) || w03_le64(frame)!=ret) return "W04 UNVERIFIED CALL FRAME";
    s->w04_service=(UINT32)(operand-s->w04_bs);
    return "W04 VERIFIED EFI CALL"; /* stopped before the service, not kernel entry */
}
#else
/* Check BEFORE CALL; matching these values does not imply that the
 * Windows instruction itself read the slot. Only fixed, armed sites enter. */
static const char *w04_handle_call(UINT8 *vmcb, W02State *s, const UINT8 *p, W02Insn d, UINT64 pre_rsp)
{
    if (d.n!=2 || p[0]!=0xff || p[1]!=0xd0) return "W04 HANDLE CALL BYTES";
    UINT64 target=(UINT64)s->relocated[W02Peims]+W04HandleDxeRva;
    if (!w03_dxe_pc(vmcb,s,target) || !w04_ram_leaf(vmcb,(UINT32)target&~0xfffu,5) ||
#ifdef HV_W04_SOURCE_DEVICE
        !w04_source_target(target,w04_slot(vmcb,s,(UINT64)s->w04_bs+offsetof(EFI_BOOT_SERVICES,HandleProtocol)),
                           FIELD(UINT64,Rax)))
#else
        FIELD(UINT64,Rax)!=target ||
        w04_slot(vmcb,s,(UINT64)s->w04_bs+offsetof(EFI_BOOT_SERVICES,HandleProtocol))!=target)
#endif
        return "W04 HANDLE SLOT MISMATCH";
    if (!w04_stack_word(s,pre_rsp-8) || (pre_rsp&15) || pre_rsp+32>s->boot_rsp ||
        !w04_one_page(pre_rsp-8,40)) return "W04 HANDLE CALL STACK";
    return NULL;
}
#endif
#ifdef HV_W04_SOURCE_DEVICE
#include "w04_source_runtime.h"
#endif
#ifdef HV_W04_AFTER_SOURCE
#include "w04_after_source_runtime.h"
#endif

/* Common retirement contract for the original loader path and the allocator.
 * Never resolve an intercept/fault here. Account only a fresh native TF #DB. */
static const char *w04_retired_exit(UINT8 *vmcb, W01Evidence *e, W02State *s)
{
    if (FIELD(UINT64,ExitCode)!=0x41 || (FIELD(UINT64,Dr6)&0xe00f)!=0x4000 ||
        !(FIELD(UINT64,Flags)&0x100)) return "W04 UNSUPPORTED EXIT";
    ++e->steps; ++s->w04_steps;
    UINT64 next=FIELD(UINT64,Rip);
    if (next>0xffffffffu) return "W04 WIDE TRANSFER";
    s->w04_target=(UINT32)next;
    return NULL;
}
static const char *w04_retire(UINT8 *vmcb, UINT64 *g, W01Evidence *e, W02State *s)
{
    ++s->ops; w01_enter(vmcb,g,e);
    return w04_retired_exit(vmcb,e,s);
}
#ifdef HV_W04_ALLOCATE_RETURN
#include "w04_allocate_runtime.h"
#endif
#ifdef HV_W04_POST_ALLOCATE
#include "w04_post_runtime.h"
#endif
#ifdef HV_W04_APP_HANDOFF
#include "w04_stage_runtime.h"
#endif

static const char *w04_continue(UINT8 *vmcb, UINT64 *g, W01Evidence *e, W02State *s, UINT32 text, UINT32 end)
{
#ifdef HV_W04_RETURN
#ifndef HV_W04_SOURCE_DEVICE
    const
#endif
    UINT64 call_pc=(UINT64)s->boot_base+W04HandleCallRva, return_pc=(UINT64)s->boot_base+W04HandleReturnRva;
#ifdef HV_W04_SOURCE_DEVICE
    /* In the pinned DxeCore the successful path stores the interface from
     * RAX through R14, which carries the original third EFI argument. */
    const UINT64 output_pc=(UINT64)s->relocated[W02Peims]+W03_PROTOCOL_STORE_RVA;
#endif
    const UINT64 entry=(UINT64)s->relocated[W02Peims]+W04HandleDxeRva;
    UINT64 frame=0; /* nonzero only after the observed CALL and checked push */
#endif
    for (;;) {
        UINT32 limit=W04StepLimit;
#ifdef HV_W04_ALLOCATE_RETURN
        if (s->alloc_start) limit=s->alloc_start+W04AllocLimit;
#endif
#ifdef HV_W04_BOOT_MAP
        limit+=s->map.steps; /* Private map allowance only for actual, counted DXE steps; no reset on retry. */
#endif
#ifdef HV_W04_DXE_BINDING
        limit+=s->binding.steps; /* separately bounded native allocation; no reset of the Windows budget */
#endif
#ifdef HV_W04_AFTER_BOUND
        limit+=s->aba.spent; /* already charged steps from completed bindings; Windows allowance never resets */
#endif
        if (s->w04_steps>=limit || e->entries>=4000000 || s->ops>=8000000) return "W04 STEP BUDGET";
        if (__readmsr(0x40000020)-s->start>=440000000ull) return "W04 TIME BUDGET";
        UINT64 ip=FIELD(UINT64,Rip);
#ifdef HV_W04_BOOT_MAP
        if (s->map.active) { text=s->relocated[W02Peims]+w02_dxe.rva; end=text+w02_dxe.len; }
#endif
#ifdef HV_W04_DXE_BINDING
        if (s->binding.active) { text=s->relocated[W02Peims]+w02_dxe.rva; end=text+w02_dxe.len; }
#endif
        if (!w02_inside(ip,text,end-text)) return "W04 UNCLASSIFIED TRANSFER";
        UINT32 pc=(UINT32)ip, page=pc&~0xfffu; e->before=s->w04_pc=pc; s->w04_target=0;
#ifdef HV_W04_ALLOCATE_RETURN
        s->alloc_mem=FALSE;
#endif
#ifdef HV_W04_GUEST_IF
        W04GuestIf *wi=&s->guest_if;
        if (wi->site && !w04_if_isolated(vmcb,s)) return "W04 STI ISOLATION LOST";
        BOOLEAN ret_shadow=wi->split && !wi->returned && wi->accepted==1 && pc==(UINT64)wi->site+1 &&
                           wi->shadow[0]==1 && FIELD(UINT64,0x068)==1;
#endif
        if (FIELD(UINT64,Cs+8) || (FIELD(UINT16,Cs+2)&0x600)!=0x200 || FIELD(UINT8,0x4cb) ||
            (FIELD(UINT64,Flags)&0x36100)!=0x100 ||
#ifdef HV_W04_GUEST_IF
            ((FIELD(UINT64,0x068)&1) && !ret_shadow) ||
#else
            (FIELD(UINT64,0x068)&1) ||
#endif
            FIELD(UINT32,Exceptions)!=0xffffffffu || FIELD(UINT64,NpEnable)!=1 ||
            FIELD(UINT64,NestedCr3)!=(UINTN)w01_page(vmcb,Pml4) || !w02_identity(vmcb,pc,FALSE,TRUE) ||
            !w04_ram_leaf(vmcb,page,5)) return "W04 EXEC INVARIANT";
        const UINT8 *p=w02_back(vmcb,pc,15); /* decoder requires 15 bytes of owned backing */
        if (!p) return "W04 DECODE EXTENT";
        W02Insn d=w02_decode(p,end-pc);
#ifdef HV_W04_DXE_BINDING
        if (s->binding.active) {
            const char *stop=w04_bound_step(vmcb,g,e,s,pc,d);
            if (stop) return stop;
            if (!s->binding.active) { text=s->boot_base+W03_TEXT_RVA; end=text+W03_TEXT_LEN; }
            continue;
        }
#endif
#ifdef HV_W04_BOOT_MAP
        if (s->map.active) {
            const char *stop=w04_map_step(vmcb,g,e,s,pc,d);
            if (stop) return stop;
            if (!s->map.active) { text=s->boot_base+W03_TEXT_RVA; end=text+W03_TEXT_LEN; }
            continue;
        }
#endif
#ifdef HV_W04_APP_HANDOFF
        if (s->stage_start) {
#ifdef HV_W04_GUEST_TSC_READ
            BOOLEAN resume=s->tsc_resume_pending && pc==s->tsc_nrip;
            UINT64 previous=e->steps;
            s->tsc_resume_pending=FALSE; /* only the immediately following entry can establish this */
#endif
#ifdef HV_W04_GUEST_CR0
            unsigned pending=s->paging.pending;
            s->paging.pending=0; /* the immediately following iteration alone can witness a successor */
#endif
#ifdef HV_W04_GUEST_IF
            BOOLEAN after_if=wi->returned && !wi->continued && pc==wi->returned;
            if (wi->call || wi->site) {
                wi->decoded_pc=pc; wi->decoded_op=((UINT32)d.k<<16)|((UINT32)d.op<<8)|d.op2;
            }
#endif
            const char *stop=w04_stage_step(vmcb,g,e,s,pc,p,end-pc,d);
#ifdef HV_W04_GUEST_IF
            if (after_if && !stop) {
                /* The sealed caller's first instruction is MOV RBX,[RSP+30h], not a control transfer. */
                if (d.k!=W02Native || d.op!=0x8b || d.rex!=0x48 || d.modrm!=0x5c || d.n!=5 ||
                    e->steps!=previous+1 || FIELD(UINT64,ExitCode)!=0x41 || FIELD(UINT64,Rip)!=(UINT64)pc+5 ||
                    FIELD(UINT64,Rsp)!=wi->after_rsp || !w04_stage_text(vmcb,s,FIELD(UINT64,Rip)))
                    return "W04 STI CALLER EDGE";
                wi->continued=(UINT32)FIELD(UINT64,Rip);
            }
#endif
#ifdef HV_W04_GUEST_TSC_READ
            if (!stop && resume && e->steps==previous+1 && w04_stage_text(vmcb,s,FIELD(UINT64,Rip)))
                s->tsc_retired=(UINT32)FIELD(UINT64,Rip);
#endif
#ifdef HV_W04_GUEST_CR0
            if (pending && !stop && d.k==W02Native && w04_query_successor(s->paging.nrip[pending-1],pc,d.n,
                    FIELD(UINT64,Rip),previous,e->steps) && w04_stage_text(vmcb,s,FIELD(UINT64,Rip)))
                s->paging.retired[pending-1]=(UINT32)FIELD(UINT64,Rip);
#endif
            if (stop) return stop;
            continue;
        }
#endif
        if (!d.n || d.n>end-pc || !w04_one_page(pc,d.n)) return "W04 FETCH EXTENT";
#ifdef HV_W04_POST_ALLOCATE
        if (s->post_start) {
            const char *stop=w04_post_step(vmcb,g,e,s,pc,p,end-pc,d);
            if (stop) return stop;
            continue;
        }
#endif
#ifdef HV_W04_ALLOCATE_RETURN
        if (s->w04_after_steps==W04AfterSetupSteps+1) {
            const char *stop=w04_alloc_step(vmcb,g,e,s,pc,d);
            if (stop) return stop;
            if (s->alloc_returned) { text=s->boot_base+W03_TEXT_RVA; end=text+W03_TEXT_LEN; }
            continue;
        }
#endif
        UINT64 old_rsp=FIELD(UINT64,Rsp);
#ifdef HV_W04_RETURN
        UINT64 stacked=0;
        if (!w04_stack_word(s,old_rsp) || !w04_stack_page(vmcb,s)) return "W04 UNOWNED RSP";
#ifdef HV_W04_SOURCE_DEVICE
        const BOOLEAN source=s->w04_branch_rva==W04CallerFallthrough;
#endif
        if (frame) {
            if (old_rsp>frame) return "W04 SERVICE STACK";
            stacked=w03_le64(w02_back(vmcb,frame,8));
            if (stacked!=return_pc) return "W04 CHANGED RETURN SLOT";
        }
#ifdef HV_W04_AFTER_SOURCE
        else if (s->w04_second_returned) {
            const char *stop=w04_after_input(vmcb,g,s,pc,d);
            if (stop) return stop;
        } else if (!source && w02_inside(pc,s->boot_base+W04AfterStart,W04PagesReturn-W04AfterStart+1))
            return "W04 PREMATURE AFTER SOURCE";
#endif
#ifdef HV_W04_SOURCE_DEVICE
        else if (source) {
            if (pc!=call_pc) {
                const char *stop=w04_source_setup(vmcb,g,s,pc,d);
                if (stop) return stop;
            }
        } else if (w02_inside(pc,s->boot_base+W04SourceStart,W04SourceReturn-W04SourceStart+1))
            return "W04 PREMATURE SOURCE PC";
#endif
#ifdef HV_W04_CALLER
        else if (s->w04_returned) {
            if (old_rsp!=s->w04_pre_rsp || FIELD(UINT64,Rax)!=s->w04_efi_status ||
                !w04_caller_insn(s->w04_caller_steps,pc-s->boot_base,d)) return "W04 CALLER INPUT";
        } else if (pc==return_pc || pc-s->boot_base==W04CallerTest || pc-s->boot_base==W04CallerJnz)
            return "W04 PREMATURE CALLER PC";
#else
        else if (pc==return_pc) return "W04 PREMATURE RETURN PC";
#endif
        const char *error=w04_operands(vmcb,g,d,s,frame);
#ifdef HV_W04_SOURCE_DEVICE
        if (!error && !frame && pc==call_pc) error=w04_source_call(vmcb,g,s,old_rsp);
        /* A successful status and stale nonzero stack word are not proof
         * that DXE returned this interface. Witness its native qword store
         * into the caller's exact R8 output slot during the first invocation. */
        BOOLEAN output_store=frame && pc==output_pc &&
#ifndef HV_W04_BUFFER_SOURCE
            !source &&
#endif
            TRUE;
        if (!error && output_store && (d.n!=3 || d.op!=0x89 || d.rex!=0x49 || d.modrm!=6 ||
            w02_ea(vmcb,g,d)!=(source?s->w04_second_out:s->w04_first_out))) error="W04 PROTOCOL OUTPUT ADDRESS";
#endif
        if (!error && pc==call_pc) error=w04_handle_call(vmcb,s,p,d,old_rsp);
#else
        const char *error=w04_operands(vmcb,g,d,s,0);
#endif
        if (error) return error;
#ifndef HV_W04_RETURN
        UINT64 operand=(d.op==0xff && ((d.modrm>>3)&7)==2 && d.modrm<0xc0)?w02_ea(vmcb,g,d):0;
        UINT64 expected=operand?w04_slot(vmcb,s,operand):0;
#endif
        error=w04_retire(vmcb,g,e,s);
        if (error) return error;
        UINT64 next=FIELD(UINT64,Rip);
#ifdef HV_W04_RETURN
        UINT64 rsp=FIELD(UINT64,Rsp);
#ifdef HV_W04_APP_HANDOFF
        if (pc==s->boot_base+W04InputCall) {
            if (s->stage_outer || d.op!=0xe8 || d.n!=5 || rsp+8!=old_rsp || !w04_stack_page(vmcb,s) ||
                !w04_stack_word(s,rsp) || !w04_stage_outer(s->boot_base,s->boot_rsp,rsp,next,w03_le64(w02_back(vmcb,rsp,8))))
                return "W04 EFI ENTRY OUTER CALL";
            s->stage_outer=(UINT32)rsp;
        }
#endif
#ifdef HV_W04_AFTER_SOURCE
        if (s->w04_second_returned) {
            const char *stop=w04_after_retired(vmcb,g,s,pc,(UINT32)next);
            if (stop) return stop;
#ifdef HV_W04_ALLOCATE_RETURN
            if (s->w04_after_steps==W04AfterSetupSteps+1) {
                w04_alloc_arm(vmcb,g,s);
                text=s->relocated[W02Peims]+w02_dxe.rva; end=text+w02_dxe.len;
            }
#endif
            continue;
        }
#endif
#ifdef HV_W04_SOURCE_DEVICE
        if (output_store) {
            if (next!=output_pc+3 || rsp!=old_rsp || !w04_stack_page(vmcb,s))
                return "W04 LOADED OUTPUT EDGE";
#ifdef HV_W04_BUFFER_SOURCE
            if (source) {
                UINT64 actual=w03_le64(w02_back(vmcb,s->w04_second_out,8));
                if (actual!=FIELD(UINT64,Rax) || actual!=s->w04_registered_path) return "W04 SOURCE PATH STORE";
                s->w04_path_written=TRUE;
            } else
#endif
            {
            s->w04_written=w03_le64(w02_back(vmcb,s->w04_first_out,8));
            if (s->w04_written!=FIELD(UINT64,Rax)) return "W04 LOADED OUTPUT VALUE";
            s->w04_write_seen=TRUE;
            }
        }
        if (source && !frame && pc!=call_pc) {
            unsigned step=s->w04_source_steps;
            if (!w02_inside(next,text,end-text) || !w02_identity(vmcb,next,FALSE,TRUE) ||
                !w04_ram_leaf(vmcb,(UINT32)next&~0xfffu,5) ||
                !w04_source_edge(step,pc-s->boot_base,(UINT32)next-s->boot_base,s->w04_pre_rsp,rsp))
                return "W04 SOURCE EDGE";
            if (!step && g[1]!=s->w04_loaded) return "W04 SOURCE INTERFACE RELOAD";
            if (step==7 && FIELD(UINT64,Rax)!=s->w04_bs) return "W04 SOURCE BS RELOAD";
            if (step==8 && g[1]!=s->w04_device) return "W04 SOURCE DEVICE RELOAD";
            ++s->w04_source_steps;
            continue;
        }
#endif
#ifdef HV_W04_CALLER
        if (s->w04_returned
#ifdef HV_W04_SOURCE_DEVICE
            && !source
#endif
        ) {
            if (!w02_inside(next,text,end-text) || !w02_identity(vmcb,next,FALSE,TRUE) ||
                !w04_ram_leaf(vmcb,(UINT32)next&~0xfffu,5) ||
                !w04_caller_edge(s->w04_caller_steps,pc-s->boot_base,(UINT32)next-s->boot_base,
                                 s->w04_efi_status,FIELD(UINT64,Rax),FIELD(UINT64,Flags),s->w04_pre_rsp,rsp))
                return "W04 CALLER EDGE";
            if (__readmsr(0x40000020)-s->start>=440000000ull) return "W04 TIME BUDGET";
            if (++s->w04_caller_steps==3) {
                s->w04_branch_rva=(UINT32)next-s->boot_base;
#ifdef HV_W04_SOURCE_DEVICE
                if (s->w04_branch_rva==W04CallerFallthrough) {
                    /* Re-arm only after a genuine first RET and zero-status
                     * branch. The second CALL goes through the very same DXE
                     * dispatch, immutable frame check and native RET check. */
                    call_pc=(UINT64)s->boot_base+W04SourceCall; return_pc=(UINT64)s->boot_base+W04SourceReturn;
                    continue;
                }
#endif
                return s->w04_branch_rva==W04CallerTaken?"W04 CALLER TAKEN":"W04 CALLER FALLTHROUGH";
            }
            continue;
        }
#endif
        if (frame) {
            if (next==return_pc) {
                if (!w04_handle_return_edge(frame,return_pc,old_rsp,stacked,d.n==1 && p[0]==0xc3,next,rsp) ||
                    !w02_identity(vmcb,next,FALSE,TRUE) || !w04_ram_leaf(vmcb,(UINT32)next&~0xfffu,5))
                    return "W04 UNVERIFIED RETURN";
                if (__readmsr(0x40000020)-s->start>=440000000ull) return "W04 TIME BUDGET";
#ifdef HV_W04_CALLER
                if (rsp!=s->w04_pre_rsp) return "W04 UNVERIFIED RETURN";
#endif
#ifdef HV_W04_SOURCE_DEVICE
                if (source) {
                    if (rsp!=s->w04_second_rsp) return "W04 SOURCE RETURN STACK";
                    s->w04_second_status=FIELD(UINT64,Rax); s->w04_second_returned=TRUE;
#ifdef HV_W04_BUFFER_SOURCE
                    if (!s->w04_second_status && (!s->w04_path_written ||
                        w03_le64(w02_back(vmcb,s->w04_second_out,8))!=s->w04_registered_path))
                        return "W04 SOURCE INTERFACE NOT RETURNED";
#endif
                    switch (w04_source_result(s->w04_second_status)) {
                    case W04SourceSuccess:
#ifdef HV_W04_AFTER_SOURCE
                        /* Only resume on the authenticated second RET, zero status and
                         * retained output of the registered path. No permission change. */
                        frame=0; text=s->boot_base+W03_TEXT_RVA; end=text+W03_TEXT_LEN;
                        continue;
#else
                        return "W04 SOURCE RETURNED SUCCESS";
#endif
                    case W04SourceWarning: return "W04 SOURCE RETURNED WARNING";
                    default: return "W04 SOURCE RETURNED ERROR";
                    }
                }
#endif
                s->w04_efi_status=FIELD(UINT64,Rax); s->w04_returned=TRUE;
#ifdef HV_W04_SOURCE_DEVICE
                if (!s->w04_efi_status) {
                    if (!s->w04_write_seen || w03_le64(w02_back(vmcb,s->w04_first_out,8))!=s->w04_written)
                        return "W04 LOADED OUTPUT NOT WRITTEN";
                    s->w04_loaded=s->w04_written; s->w04_loaded_seen=TRUE;
                }
#endif
#ifdef HV_W04_CALLER
                /* Resume only the sealed Windows extent; no NPT edits. */
                frame=0; text=s->boot_base+W03_TEXT_RVA; end=text+W03_TEXT_LEN;
                continue;
#else
                if (s->w04_efi_status>>63) return "W04 HANDLE RETURNED WITH ERROR";
                return s->w04_efi_status?"W04 HANDLE RETURNED WARNING":"W04 HANDLE RETURNED SUCCESS";
#endif
            }
            if (next==entry || !w02_inside(next,text,end-text)) return "W04 SERVICE ESCAPE";
            if (rsp>frame || !w04_stack_word(s,rsp)) return "W04 SERVICE STACK";
        } else if (pc==call_pc) {
            if (next!=entry) return "W04 HANDLE TARGET MISMATCH";
            if (rsp!=old_rsp-8 || !w04_stack_page(vmcb,s)) return "W04 HANDLE FRAME MISMATCH";
            UINT64 pushed=w03_le64(w02_back(vmcb,rsp,8));
            if (pushed!=return_pc) return "W04 HANDLE FRAME MISMATCH";
            frame=rsp; s->w04_service=offsetof(EFI_BOOT_SERVICES,HandleProtocol);
#ifdef HV_W04_SOURCE_DEVICE
            if (source) {
                s->w04_second_target=(UINT32)next; s->w04_second_push=(UINT32)pushed; s->w04_second_rsp=(UINT32)old_rsp;
            } else {
#endif
                s->w04_pre_rsp=(UINT32)old_rsp; s->w04_callee=(UINT32)next; s->w04_pushed_pc=(UINT32)pushed;
#ifdef HV_W04_SOURCE_DEVICE
            }
#endif
            /* Only change the range this loop accepts. DXE text was already
             * measured and sealed by W02; never grant a new RX permission. */
            text=s->relocated[W02Peims]+w02_dxe.rva; end=text+w02_dxe.len;
        } else if (!w02_inside(next,text,end-text)) return "W04 UNCLASSIFIED TRANSFER";
#else
        if (!w02_inside(next,text,W03_TEXT_LEN)) return w04_transfer(vmcb,s,d,operand,expected,old_rsp);
#endif
    }
}
static const char *w04_boot(UINT8 *vmcb, UINT64 *g, W01Evidence *e, W02State *s)
{
    e->bytes=0; /* Never report a proprietary instruction or data operand. */
    if (s->phase!=5 || s->boot_steps!=1 || !s->saw_start || !s->w04_bs ||
        !w02_ram(s->boot_base,W03_IMAGE_SIZE) || s->boot_pc!=s->boot_base+W03_ENTRY_RVA ||
        s->boot_next!=s->boot_pc+4 || FIELD(UINT64,Rip)!=s->boot_next) return "W04 ENTRY INVARIANT";
    UINT32 text=s->boot_base+W03_TEXT_RVA, end=text+W03_TEXT_LEN;
    const char *error=w04_seal(vmcb,s,text,end); if (error) return error;
    error=w04_continue(vmcb,g,e,s,text,end);
    for (UINT32 q=text;q<end;q+=W01Page) *w02_leaf(vmcb,q)|=W01_NX;
    return error;
}
#endif
