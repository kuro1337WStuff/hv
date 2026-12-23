/** @file The SVM instructions for a guest whose EFER.SVME is 0: #UD where the
 * processor under the board raises #GP(0).
 *
 * A guest runs with EFER.SVME = 1 in its VMCB, because VMRUN refuses 0 (AMD
 * APM vol. 2, 24593 Rev. 3.46, §15.5.1, physical p. 989). For VMRUN, VMLOAD,
 * VMSAVE, STGI, CLGI, SKINIT and INVLPGA the processor then checks for #GP
 * before the intercept (Table 15-7, p. 999): the privilege level, and for the
 * first three the address in rAX (vol. 3, 24594 Rev. 3.39, pp. 1836, 1830,
 * 1838). So at CPL 3 no intercept of theirs is ever taken, and a program sees
 * a #GP that a processor with SVM off does not raise. #GP is intercepted
 * anyway; its handler asks here. VMMCALL is not in the group: its intercept
 * comes before any exception (p. 999).
 */
#ifndef HV_STOCK_SVM_UD_H
#define HV_STOCK_SVM_UD_H
#include "stock_event_int1.h"
#include "stock_exit_cpuid.h"
#include "stock_vcpu.h"

/** Whether vCPU `v`'s EFER.SVME, as its guest reads it, is 0. Then the SVM
 * instructions are #UD (vol. 2 §3.1.7, p. 520; §15.4, p. 984). The one place
 * that answers this: yes as long as the guest is not offered SVM, because the
 * board then refuses its write of SVME (stock_exit_msr). Not the bit in the
 * VMCB, which is always 1. A board that offers SVM has to read the vCPU's own
 * SVME here; the first assertion below stops its build until then. */
static inline int stock_vcpu_svme_is_0(const StockVcpu *v) { (void)v; return !stock_cpuid_shows_svm(); }

/* Every bit the guest can read in Fn8000_0001_ECX, but CmpLegacy: the board's
 * own and the machine's (stock_cpuid_take). */
#define STOCK_SVM_UD_ECX (STOCK_CPU_EXT_ECX|STOCK_CPU_EXT_ECX_TAKEN|STOCK_CPU_TOPOLOGY_EXTENSIONS)
_Static_assert(!(STOCK_SVM_UD_ECX&(1u<<2)),"with SVM shown, SVME is the guest's own and has to be read");

/* SKINIT and STGI are #UD only without CPUID SKINIT as well (p. 984). Vol. 3
 * pp. 1802 and 1809 also name SVM-Lock, a bit of leaf 8000_000Ah, which the
 * guest reads as zero. */
_Static_assert(!(STOCK_SVM_UD_ECX&(1u<<12)),"with SKINIT shown, SKINIT and STGI are #GP at CPL 3");

/** Longest instruction, in bytes; a longer one is #GP (vol. 2 p. 720). */
enum { StockInsnMax=15 };

/** Whether the exit is the #GP(0) of one of the seven instructions, on a vCPU
 * whose guest must get #UD for it. Call in the handler of an exception exit,
 * guest RIP as saved. Reads only.
 *
 * Yes needs all of this:
 * - #GP with error code 0 (EXITINFO1, vol. 2 p. 1005), not raised while an
 *   event was delivered (EXITINTINFO.V = 0, p. 994);
 * - at the saved RIP, which is the instruction's own (p. 1003), any number of
 *   prefixes, then 0F 01 and D8, DA, DB, DC, DD, DE or DF (vol. 3 Table A-8,
 *   p. 1866), 15 bytes at most. A REX byte counts in 64-bit code only. Where it
 *   stands and which prefixes go with these opcodes is not asked. REX has to
 *   stand directly before the opcode or its first escape byte (p. 1344), and in
 *   any other place it is ignored (vol. 1, 24592 Rev. 3.25, §3.5.2, p. 119), so
 *   the instruction stays one of the seven. LOCK with them is #UD too (vol. 3
 *   p. 1341). The #UD of p. 1332 is for REX with VEX, XOP or EVEX;
 * - every byte up to there inside the CS limit, which counts in compatibility
 *   mode: past it the #GP is the limit's and comes before #UD (vol. 2 pp. 720,
 *   729).
 * The VMCB holds no instruction bytes for this exit (p. 997), so they come from
 * guest memory, with stock_code_byte(): long mode and ordinary DRAM only, no
 * page admitted, no accessed bit set, no device touched. It does not check the
 * guest's own rights to the page (U/S, NX, SMEP): a fetch those forbid ends in
 * #PF and cannot have raised this #GP. A byte it cannot read leaves the #GP.
 * Another vCPU can change the bytes after the fault; then the guest gets the
 * other one of the two exceptions, and nothing else happens. */
static BOOLEAN stock_svm_gp_is_ud(UINT8 *vmcb, const StockVcpu *v, StockArena *arena)
{
    if (FIELD(UINT64,ExitCode)!=0x4d || (UINT32)FIELD(UINT64,Info1) || (FIELD(UINT32,0x88)&(1u<<31)) || !stock_vcpu_svme_is_0(v))
        return FALSE;
    const UINT64 rip=FIELD(UINT64,Rip);
    const BOOLEAN code64=(FIELD(UINT16,Cs+2)&0x200)!=0;
    unsigned opcode=0; /* bytes of 0F 01 seen */
    for (unsigned i=0;i<StockInsnMax;++i) {
        UINT8 byte;
        if ((!code64 && rip+i>FIELD(UINT32,Cs+4)) || !stock_code_byte(vmcb,arena,rip+i,&byte)) return FALSE;
        if (opcode==2) return byte>=0xd8 && byte<=0xdf && byte!=0xd9;
        if (opcode==1) { if (byte!=0x01) return FALSE; opcode=2; continue; }
        switch (byte) {
        case 0x0f: opcode=1; continue;
        case 0x26: case 0x2e: case 0x36: case 0x3e: case 0x64: case 0x65: case 0x66: case 0x67: case 0xf0: case 0xf2: case 0xf3: continue;
        default: if (code64 && (byte&0xf0)==0x40) continue; return FALSE;
        }
    }
    return FALSE;
}
#endif
