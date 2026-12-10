/** @file Ordinary stock BSP xAPIC data-fault retirement. AMD APM vol. 2
 * §§15.8.4, 15.25.7, Appendix B; vol. 3 MOV. No host MMIO or port I/O.
 */
#ifndef HV_STOCK_APIC_EXIT_H
#define HV_STOCK_APIC_EXIT_H
#include "stock_data_walk.h"
#include "stock_gpr.h"

/** Service one fresh hardware #NPF for MOV r32,[reg] or MOV [reg],r32
 * on the stopped BSP. svm_features is the trusted host CPUID 8000000Ah:EDX,
 * not guest CPUID. Require DecodeAssists, a final (not page-walk, fetch,
 * reserved or permission) fault, and the private, absent xAPIC NPT PDE.
 * Trust decode bytes only with the owning VMCB from this exit, executable
 * pages sealed against all writers, and no other vCPU or DMA. Confirm the
 * MMIO operand via its actual GPR and guest page walk, not a numeric RIP,
 * identity mapping, or nRIP. On refusal do not advance, inject or resume.
 * No instruction fetch or host MMIO pointer is synthesized from the GPA. */
static BOOLEAN stock_apic_mov_exit(UINT8 *vmcb, StockPeiPorts *b, UINT64 frame[14], UINT32 svm_features)
{
    if (!vmcb || !frame || !b || b->ram!=&stock_ram || !stock_ram.backing_pa ||
        !(svm_features&(1u<<7)) || FIELD(UINT64,ExitCode)!=0x400 ||
        (FIELD(UINT32,0x88)&(1u<<31)) || !stock_plain_long_mode(vmcb) ||
        FIELD(UINT64,NpEnable)!=1 || FIELD(UINT64,NestedCr3)!=(UINTN)w01_page(vmcb,Pml4)) return FALSE;
    UINT64 fault=FIELD(UINT64,Info1), gpa=FIELD(UINT64,Info2);
    if ((fault&~6ull)!=(1ull<<32) || (gpa&~0xfffull)!=STOCK_APIC_BASE || (gpa&15) ||
        (w01_table(vmcb,Pml4)[0]&~0x20ull)!=((UINTN)w01_page(vmcb,W01Pdpt)|7ull) ||
        (w01_table(vmcb,W01Pdpt)[3]&~0x20ull)!=((UINTN)w01_page(vmcb,W01PdFlash)|7ull) ||
        w01_table(vmcb,W01PdFlash)[(STOCK_APIC_BASE>>21)&511]!=0) return FALSE;
    unsigned count=FIELD(UINT8,0xd0);
    if (count<2 || count>15) return FALSE;
    unsigned length=2, rex=0, op=FIELD(UINT8,0xd1);
    if ((op&0xf8)==0x40) { /* 64-bit address, 32-bit operand, optional REX.R/X/B */
        if (count<3) return FALSE;
        rex=op; op=FIELD(UINT8,0xd2); ++length;
    }
    if (op!=0x89 && op!=0x8b) return FALSE;
    BOOLEAN store=op==0x89;
    unsigned m=FIELD(UINT8,0xd0+length), rm=m&7u;
    if ((m>>6)!=0 || rm==4 || rm==5 || store!=((fault&2)!=0)) return FALSE;
    UINT64 ip=FIELD(UINT64,Rip), next=ip+length;
    if (next<=ip || !stock_canonical48(ip) || !stock_canonical48(next)) return FALSE;
    UINT64 va=*stock_cpu_gpr(vmcb,frame,rm+((rex&1u)<<3));
    /* Aligned dword wholly within one page; never complete a split access. */
    StockDataWalk walk;
    if ((va&15) || !stock_data_walk(vmcb,va,store,&walk) || walk.gpa!=gpa) return FALSE;
    volatile UINT64 *reg=stock_cpu_gpr(vmcb,frame,((m>>3)&7u)+((rex&4u)<<1));
    UINT32 value=store?(UINT32)*reg:0;
    if (!stock_pei_mmio(b,gpa,4,!store,&value)) return FALSE;
    stock_data_commit(&walk,store);
    if (!store) *reg=value;
    FIELD(UINT64,Rip)=next;
    return TRUE;
}
#endif
