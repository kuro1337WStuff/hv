/** @file AMD four-bit GPR operand on the stopped BSP. The VMCB owns RAX
 * and RSP; RunGprGuest owns the remaining fourteen private slots. */
#ifndef HV_STOCK_GPR_H
#define HV_STOCK_GPR_H
#include "fixed_vmcb.h"

static inline volatile UINT64 *stock_cpu_gpr(UINT8 *vmcb, UINT64 frame[14], unsigned reg)
{
    if (reg==0) return &FIELD(UINT64,Rax);
    if (reg==4) return &FIELD(UINT64,Rsp);
    return &frame[reg==3 ? 0 : reg<3 ? reg : reg-2];
}
#endif
