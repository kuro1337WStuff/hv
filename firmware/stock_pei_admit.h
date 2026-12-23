/** @file Minimal VMware PEI HOB-backed image admission for the observed stock layout.
 * Only exact HOB type-2 PE allocations with identity mapping are admitted;
 * no write-state toggling and no arbitrary RAM mapping. */
#ifndef HV_STOCK_PEI_ADMIT_H
#define HV_STOCK_PEI_ADMIT_H
#include "stock_shadow_capture.h"
#include "hv_sha256.h"
#include "stock_dxe_consts.h"
static BOOLEAN stock_pei_admit_view(UINT8 *vmcb, StockArena *arena, UINT64 *base, UINT64 *end)
{
 if (!vmcb || !arena || !stock_plain_long_mode(vmcb) || FIELD(UINT64,ExitCode)!=0x400 ||
     (FIELD(UINT64,Info1)&~4ull)!=((1ull<<32)|0x11)) return FALSE;
 int r[4]; __cpuid(r,0x40000000);
 if (r[1]!=0x61774d56 || r[2]!=0x4d566572 || r[3]!=0x65726177) return FALSE;
 UINT64 fault=FIELD(UINT64,Info2), idt=FIELD(UINT64,0x488), ps, hob, hend, pa;
 if (!vmcb || fault<0x1780000 || fault>=Q35_LOW_DRAM_BYTES || idt<8 ||
     !stock_pei_qword(vmcb,arena,idt-8,&ps) || !stock_pei_qword(vmcb,arena,ps+0xc0,&hob) ||
     !stock_pei_qword(vmcb,arena,hob+48,&hend) || (hob&7) || (hend&7) || hend<hob+56 ||
     hend+8-hob>0x200000 || !stock_pei_identity_span(vmcb,arena,hob,hend+8) ||
     !q35_low_ram_span(&stock_ram,hob,hend+8-hob,&pa)) return FALSE;
 const UINT8 *h=(const UINT8 *)(UINTN)pa; UINT64 found=0, foundsz=0;
 for (UINT64 pos=56; pos+8<=hend+8-hob;) {
  UINT16 k=*(const UINT16 *)(h+pos), n=*(const UINT16 *)(h+pos+2);
  if (n<8 || (n&7) || pos+n>hend+8-hob) return FALSE;
  if (k==2 && n>=48) {
   const UINT64 *q=(const UINT64 *)(h+pos);
   if (fault>=q[3] && fault-q[3]<q[4]) { found=q[3]; foundsz=q[4]; }
  }
  if (k==0xffff) break;
  pos+=n;
 }

 if (!found || foundsz<0x1000 || foundsz>0x40000 || (foundsz&0xfff) || (found&0xfff) ||
     !stock_pei_identity_span(vmcb,arena,found,found+foundsz)) return FALSE;
 if (!q35_low_ram_span(&stock_ram,found,foundsz,&pa)) return FALSE;
 const UINT8 *m=(const UINT8 *)(UINTN)pa;
 if (m[0]!='M' || m[1]!='Z') return FALSE;
 UINT32 peoff=*(const UINT32 *)(m+0x3c);
 if (peoff<0x40 || peoff>=foundsz-4 || m[peoff]!='P' || m[peoff+1]!='E') return FALSE;
 *base=found; *end=found+foundsz; return TRUE;
}
 static const UINT8 stock_dxe_core_hash[32] = {
 0xc9,0x97,0xcc,0x05,0x24,0x9e,0xf6,0x41,0x10,0x2b,0xb7,0xed,0xe8,0x0c,0x86,0x5e,
 0x1f,0xd7,0x83,0xea,0x63,0x62,0x74,0x2e,0xdb,0xe5,0xb2,0xba,0x20,0x56,0xa6,0x17
};
#if HV_APSTART_OBSERVE
/** The core's hash was compared in this boot, whatever the result
 * (stock_apstart_observe_dxe_core). */
static BOOLEAN stock_dxe_core_compared;
#endif
static BOOLEAN stock_dxe_core_admit(UINT8 *vmcb, UINT64 base, UINT64 end, UINT64 start, UINT64 finish)
{
 UINT64 pa;
 if (base==STOCK_DXE_CORE_BASE) {
  HV_LOG_NPT( stock_uart("HV:DCORECHK="); stock_uart_hex(base); stock_uart(":"); stock_uart_hex(end); stock_uart(":"); stock_uart_hex(FIELD(UINT64,Rip)); stock_uart("\r\n"); );
  if (end!=base+STOCK_DXE_CORE_SIZE || FIELD(UINT64,Rip)!=base+STOCK_DXE_CORE_ENTRY) return FALSE;
  if (!q35_low_ram_span(&stock_ram,base,STOCK_DXE_CORE_SIZE,&pa)) return FALSE;
  UINT8 h[32]; hv_sha256((const UINT8 *)(UINTN)pa,STOCK_DXE_CORE_SIZE,h);
#if HV_APSTART_OBSERVE
  stock_dxe_core_compared=TRUE;
#endif
  HV_LOG_NPT( stock_uart("HV:DCOREH="); for (unsigned hi=0;hi<32;++hi) stock_uart_hex(h[hi]); stock_uart("\r\n"); );
  for (unsigned i=0;i<32;++i) if (h[i]!=stock_dxe_core_hash[i]) return FALSE;
  (void)start; (void)finish;
  return TRUE;
 }
 return TRUE;
}
static BOOLEAN stock_activate_pei(UINT8 *vmcb, StockArena *arena)
{
 UINT64 base, end;
 if (!stock_pei_admit_view(vmcb,arena,&base,&end)) return FALSE;
 HV_LOG_NPT( stock_uart("HV:PEIBA="); stock_uart_hex(base); stock_uart(":"); stock_uart_hex(end); stock_uart("\r\n"); );
 UINT64 exec_start=base, exec_end=end;
 if (base==STOCK_DXE_CORE_BASE) {
  if (!stock_dxe_core_admit(vmcb,base,end,exec_start,exec_end)) { HV_LOG_NPT( stock_uart("HV:DCOREFAIL\r\n"); ); return FALSE; }
  exec_start=base+STOCK_DXE_CORE_TEXT_START; exec_end=base+STOCK_DXE_CORE_TEXT_END;
 }
 if (!w01_table(arena,StockShadowInfo)[0]) return FALSE;
 if (((end-1)&~0x1fffffull)!=(base&~0x1fffffull)) return FALSE;
 UINT64 window=base&~0x1fffffull, window_pa;
 if (!q35_low_ram_span(&stock_ram,window,0x200000,&window_pa)) return FALSE;
 UINTN gig=(UINTN)(window>>30), pde=(UINTN)((window>>21)&511);
 UINT64 *root=w01_table(arena,Pml4), *pdpt=w01_table(arena,W01Pdpt), *pd=w01_table(arena,W01PdRam+gig);
 UINT64 *pt=w01_table(arena,StockPePt), *info=w01_table(arena,StockPeInfo);
 if (!root || !pdpt || !pd || !pt || !info || (root[0]&~0x20ull)!=((UINTN)w01_page(arena,W01Pdpt)|7ull) ||
     (pdpt[gig]&~0x20ull)!=((UINTN)w01_page(arena,W01PdRam+gig)|7ull) ||
     ((pd[pde]&0x80) && (pd[pde]&~0x60ull)!=((stock_ram.backing_pa+window)|W01_NX|0x87)) ||
     (!(pd[pde]&0x80) && (pd[pde]&~0x20ull)!=((UINTN)w01_page(arena,StockPePt)|7ull))) return FALSE;
 unsigned n=(unsigned)info[0];
 if (n>=16) return FALSE;
 if (pd[pde]&0x80) {
  if (n) return FALSE;
  for (UINTN i=0;i<512;++i) pt[i]=(stock_ram.backing_pa+window+i*W01Page)|W01_NX|7ull;
  w01_link(arena,W01PdRam+gig,pde,StockPePt);
 }
 HV_LOG_NPT( if (base==STOCK_DXE_CORE_BASE) { stock_uart("HV:DCORE="); stock_uart_hex(exec_start); stock_uart(":"); stock_uart_hex(exec_end); stock_uart("\r\n"); } );
 for (UINTN i=0;i<512;++i) {
  UINT64 gpa=window+i*W01Page;
  BOOLEAN ex=(gpa>=exec_start && gpa<exec_end);
  for (unsigned k=0;k<n;++k) if (gpa>=info[1+2*k] && gpa<info[2+2*k]) ex=TRUE;
  pt[i]=(stock_ram.backing_pa+gpa)|(ex?5ull:(W01_NX|7ull));
 }
 info[1+2*n]=base; info[2+2*n]=end; info[0]=n+1;
 stock_npt_flush(vmcb);
 return TRUE;
}
#endif
