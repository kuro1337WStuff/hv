/** @file Stopped BSP data-fault retirement for guest-private MMIO providers.
 * AMD APM vol. 2 §§15.10, 15.25.7, Appendix B; vol. 3 MOV and MOVZX.
 */
#ifndef HV_STOCK_MMIO_EXIT_H
#define HV_STOCK_MMIO_EXIT_H
#include "stock_data_walk.h"
#include "stock_gpr.h"

/** Retire one supported register-indirect MOV or MOVZX on the stopped BSP.
 * @param vmcb VMCB containing the fresh hardware #NPF and decode bytes.
 * @param b Guest-private device provider bound to the active RAM owner.
 * @param frame Software GPR bank belonging to the same exit.
 * @param svm_features Trusted host CPUID 8000000Ah:EDX (DecodeAssists).
 * @return TRUE only after a complete device transaction and retirement.
 *
 * Accept only a final, not-present data access in a hole of our active NPT.
 * Decode assists are trusted only for this exit, on sealed executing pages
 * with one stopped vCPU and no DMA. Resolve the actual guest linear operand;
 * neither RIP, nRIP nor the fault GPA identifies a device by itself. Provider
 * refusal leaves the GPRs, RIP and staged guest paging A/D bits untouched.
 */
static BOOLEAN stock_mmio_mov_exit(UINT8 *vmcb, StockPeiPorts *b, UINT64 frame[14], UINT32 svm_features)
{
    if (!vmcb || !frame || !b || b->ram!=&stock_ram || !stock_ram.backing_pa ||
        !(svm_features&(1u<<7)) || FIELD(UINT64,ExitCode)!=0x400 ||
        (FIELD(UINT32,0x88)&(1u<<31)) || !stock_plain_long_mode(vmcb) ||
        FIELD(UINT64,NpEnable)!=1 || FIELD(UINT64,NestedCr3)!=(UINTN)w01_page(vmcb,Pml4)) return FALSE;
    UINT64 fault=FIELD(UINT64,Info1), gpa=FIELD(UINT64,Info2);
    /* Only the top 1 GiB directory below private flash can supply a device
     * hole. Reject RAM/flash even if a corrupt PDE was changed to zero.
     * Which registers actually decode in the hole is the board's decision. */
    if ((fault&~6ull)!=(1ull<<32) || (gpa>>30)!=3 || gpa>=W01_FLASH_GPA ||
        (w01_table(vmcb,Pml4)[0]&~0x20ull)!=((UINTN)w01_page(vmcb,W01Pdpt)|7ull) ||
        (w01_table(vmcb,W01Pdpt)[3]&~0x20ull)!=((UINTN)w01_page(vmcb,W01PdFlash)|7ull) ||
        w01_table(vmcb,W01PdFlash)[(gpa>>21)&511]!=0) return FALSE;

    unsigned count=FIELD(UINT8,0xd0), length=0, rex=0;
    if (count<2 || count>15) return FALSE;
    const volatile UINT8 *insn=vmcb+0xd1;
    BOOLEAN word=insn[length]==0x66;
    if (word) ++length;
    if ((insn[length]&0xf8)==0x40) rex=insn[length++]; /* no REX.W */
    if (count-length<2) return FALSE;
    unsigned op=insn[length++], bytes=word?2u:4u;
    BOOLEAN extend=op==0x0f, store=op==0x89 || op==0x88;
    if (extend) {
        if (word || count-length<2) return FALSE;
        op=insn[length++];
        if (op!=0xb6 && op!=0xb7) return FALSE;
        bytes=op==0xb6?1u:2u; /* MOVZX r32,r/m8 or r/m16 */
    } else if (op==0x88 || op==0x8a) {
        if (word) return FALSE;
        bytes=1;
    } else if (op!=0x89 && op!=0x8b) return FALSE;
    unsigned m=insn[length++], rm=m&7u, r=(m>>3)&7u;
    if ((m>>6)!=0 || rm==4 || rm==5 || store!=((fault&2)!=0)) return FALSE;
    if (!rex && !extend && bytes==1 && r>=4) return FALSE; /* AH..BH are not SPL..DIL */
    UINT64 ip=FIELD(UINT64,Rip), next=ip+length;
    if (next<=ip || !stock_canonical48(ip) || !stock_canonical48(next)) return FALSE;
    UINT64 va=*stock_cpu_gpr(vmcb,frame,rm+((rex&1u)<<3));
    /* Natural alignment of 1/2/4 bytes implies the whole operand fits in
     * the translated 4 KiB page, including at the top of address space. */
    StockDataWalk walk;
    if ((va&(bytes-1)) || !stock_data_walk(vmcb,va,store,&walk) || walk.gpa!=gpa) return FALSE;
    volatile UINT64 *reg=stock_cpu_gpr(vmcb,frame,r+((rex&4u)<<1));
    UINT32 mask=bytes==4?0xffffffffu:(bytes==2?0xffffu:0xffu);
    UINT32 value=store?((UINT32)*reg&mask):0;
    if (!stock_pei_mmio(b,gpa,bytes,!store,&value)) return FALSE;
    stock_data_commit(&walk,store);
    if (!store) {
        if (extend || bytes==4) *reg=value; /* destination r32 clears high half */
        else *reg=(*reg&~(UINT64)mask)|value; /* r8/r16 preserve upper bits */
    }
    FIELD(UINT64,Rip)=next;
    return TRUE;
}
#endif
