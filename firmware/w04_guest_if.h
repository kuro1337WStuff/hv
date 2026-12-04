/** @file w04_guest_if.h Contracts for the single measured Windows STI;RET helper, not an IRQ controller. */
#ifndef HV_W04_GUEST_IF_H
#define HV_W04_GUEST_IF_H
enum { W04IfCall=0x10dc76, W04IfCaller=0x10dc7b, W04IfSti=0x14b0e0, W04IfArchRet=0x10dc8a,
       W04IfDenied=0, W04IfAtRet=1, W04IfAtCaller=2 };
#define W04_IF_INTERCEPTS (0x0fu|(3u<<10)|(1u<<14)|(1u<<18)|(1u<<22)|(1u<<24)|(1u<<26)|(1u<<27)|(1u<<28)|(1u<<29)|(1u<<30)|(1u<<31))
typedef struct {
    unsigned call, caller, frame, site, tries, accepted, split, returned, continued, arch_return;
    unsigned decoded_pc, decoded_op;
    unsigned ctrl_seen, ctrl_bad, intercepts, exit_event;
    unsigned long long initial, before_shadow, exit_ip[2], flags[2], shadow[2], ctrl, event, after_rsp;
} W04GuestIf;
/** Accept only the fixed branch and original two unprefixed single-byte instructions. A disassembly
 * label is not a CALL or frame receipt. The runtime also requires the original sealed text mapping. */
static inline int w04_if_form(unsigned rva,const unsigned char *p,unsigned avail)
{ return rva==W04IfSti && avail>=2 && p[0]==0xfb && p[1]==0xc3; }
static inline int w04_if_frame(unsigned base,unsigned long long frame,unsigned long long rsp,unsigned long long word,
                               unsigned tracked,unsigned long long call,unsigned long long saved_frame)
{
    return frame && frame<=0xfffffff7u && !(frame&7) && frame==rsp && frame==saved_frame &&
           call==(unsigned long long)base+W04IfCall && word==(unsigned long long)base+W04IfCaller && word==tracked;
}
/** V_INTR_MASKING only: no V_IRQ, virtual vector, vGIF, virtual NMI, pending injection or AVIC.
 * Physical INTR uses host IF=0; VMEXIT has disabled GIF before the monitor resumes. */
static inline unsigned w04_if_control_fail(unsigned long long ctrl,unsigned long long event,unsigned exit_event,
                                           unsigned intercepts,unsigned exceptions,unsigned svm,unsigned clean,unsigned long long host_flags)
{
    return (ctrl!=(1ull<<24)?1u:0u)|(event?2u:0u)|((exit_event>>31)?4u:0u)|
           (intercepts!=W04_IF_INTERCEPTS?8u:0u)|(exceptions!=0xffffffffu?16u:0u)|
           (svm!=0x3fffu?32u:0u)|(clean?64u:0u)|((host_flags&0x300u)?128u:0u);
}
/** Narrower than STI's general CPL<=IOPL rule. Require CPL=IOPL=0, TF set, fixed bit 1,
 * no RF/VM/NT/VIF/VIP. This path never requests virtual-8086 or privilege emulation. */
static inline int w04_if_flags(unsigned cpl,unsigned long long f)
{ return !cpl && (f&0x1b7102u)==0x102u; }
/** At most two BS #DBs. The first can land at RET, or after RET if a 0->1 STI deferred the trap.
 * Only an observed intermediate shadow is reported; never synthesize its value on a combined exit. */
static inline unsigned w04_if_edge(unsigned second,unsigned long long initial,unsigned long long f,unsigned long long shadow,
    unsigned long long ip,unsigned long long sp,unsigned long long sti,unsigned long long frame,unsigned long long caller)
{
    if (second>1 || f!=(initial|0x200u) || !w04_if_flags(0,f)) return W04IfDenied;
    if (!second && ip==sti+1 && sp==frame && shadow==((initial&0x200u)?0u:1u)) return W04IfAtRet;
    if ((second || !(initial&0x200u)) && ip==caller && sp==frame+8 && !shadow) return W04IfAtCaller;
    return W04IfDenied;
}
#endif
