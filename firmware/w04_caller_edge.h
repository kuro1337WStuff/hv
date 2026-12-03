/** @file w04_caller_edge.h Observed caller transitions for the pinned W04 image. */
#ifndef HV_W04_CALLER_EDGE_H
#define HV_W04_CALLER_EDGE_H

enum { W04CallerNop=0x31245, W04CallerTest=0x31248, W04CallerJnz=0x3124b,
       W04CallerFallthrough=0x31251, W04CallerTaken=0x3144c };

/**
 * @brief Validate one actual retirement, not a prediction of guest RIP.
 * @pre The caller authenticated the RET, pinned the instruction and validated
 *      a native single-step exit. Both RVAs are inside the sealed Windows text.
 * @param step Number of previously accepted caller steps (NOP, TEST, JNZ).
 * @param before_rva Observed pre-entry RIP relative to the image base.
 * @param after_rva Observed exit RIP relative to the same base.
 * @param status Full EFI_STATUS sampled at the verified RET.
 * @param rax Full post-step RAX.
 * @param flags Post-step RFLAGS. Only TEST establishes ZF; JNZ preserves it.
 * @param expected_rsp Original pre-CALL stack pointer.
 * @param rsp Full post-step RSP.
 * @return Nonzero only for the matching observed edge with preserved registers.
 * @see AMD64 APM Vol. 2 §15.12.2 (#DB trap RIP) and Vol. 3, TEST and Jcc.
 *      The RVAs come from the pinned Windows caller, not the architecture.
 */
static inline int w04_caller_edge(unsigned int step, unsigned int before_rva, unsigned int after_rva,
                                  unsigned long long status, unsigned long long rax, unsigned long long flags,
                                  unsigned long long expected_rsp, unsigned long long rsp)
{
    if (rax!=status || rsp!=expected_rsp) return 0;
    if (step==0) return before_rva==W04CallerNop && after_rva==W04CallerTest;
    if (((flags>>6)&1)!=(status==0)) return 0;
    if (step==1) return before_rva==W04CallerTest && after_rva==W04CallerJnz;
    return step==2 && before_rva==W04CallerJnz &&
           (status==0 ? after_rva==W04CallerFallthrough : after_rva==W04CallerTaken);
}
#endif
