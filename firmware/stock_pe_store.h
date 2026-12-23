/** @file Emulate the pinned PEI stores that cannot execute on their R+X page.
 * No NPT permission changes and no TLB flush are requested. Only exact pinned
 * instruction bytes, image text hashes, identity translations and one-shot
 * hit budgets can retire a store. A retired store is completed by
 * stock_event_insn_done() on the stopped vCPU's event state; a refusal
 * touches neither that state nor the VMCB. */
#ifndef HV_STOCK_PE_STORE_H
#define HV_STOCK_PE_STORE_H
#include "stock_shadow_capture.h"
#include "stock_event.h"
#include "stock_gpr.h"
#include "stock_pe_store_state.h"
static const UINT8 stock_pe_store_s3_hash[32] = {
 0x19,0xf5,0x11,0x94,0xf0,0x71,0xc9,0x9f,0x8e,0x4c,0xf3,0x81,0x25,0x5a,0x5e,0xe7,
 0x3c,0x4f,0xed,0x08,0x62,0x66,0x61,0xe5,0x8d,0x17,0x6b,0xe5,0xa3,0x1d,0x5d,0x99
};
static const UINT8 stock_pe_store_dxe_hash[32] = {
 0x4f,0x70,0x4a,0x29,0x81,0x3d,0x85,0xc3,0xc7,0x57,0x4b,0x77,0x9b,0x32,0x13,0x94,
 0xa4,0x2c,0xde,0x38,0x0a,0x25,0x88,0x5c,0x7f,0x40,0xc8,0x29,0xd6,0x87,0xc1,0xcd
};
/* First of the per-site hit counts in page StockPeInfo, behind the record. */
enum { StockPeStoreHits=128 };
_Static_assert(sizeof(StockPeRecord)<=StockPeStoreHits*8,"record and hit counts share a page");
static BOOLEAN stock_pe_store_hash(const UINT8 *p, unsigned len, const UINT8 pin[32])
{
 UINT8 h[32]; hv_sha256(p,len,h);
 for (unsigned i=0;i<32;++i) if (h[i]!=pin[i]) return FALSE;
 return TRUE;
}
static BOOLEAN stock_pe_store_exit(UINT8 *vmcb, StockArena *arena, UINT64 frame[14], StockEvents *events)
{
 HV_LOG_NPT( stock_uart("HV:PS:RAW="); stock_uart_hex(FIELD(UINT64,ExitCode)); stock_uart(":"); stock_uart_hex(FIELD(UINT64,Info1)); stock_uart(":"); stock_uart_hex(FIELD(UINT64,Info2)); stock_uart(":"); stock_uart_hex(FIELD(UINT64,Rip)); stock_uart("\r\n"); );
 if (!vmcb || !arena || !frame || !events) return FALSE;
 UINT64 npi=FIELD(UINT64,Info1);
 if (FIELD(UINT64,ExitCode)!=0x400 || (FIELD(UINT32,0x88)&(1u<<31)) ||
     (npi&~6ull)!=((1ull<<32)|1) || !(npi&2) || !w01_table(arena,StockShadowInfo)[0]) {
  HV_LOG_NPT( stock_uart("HV:PS:TOP="); stock_uart_hex(FIELD(UINT64,ExitCode)); stock_uart(":"); stock_uart_hex(FIELD(UINT64,Info1)); stock_uart(":"); stock_uart_hex(FIELD(UINT32,0x88)); stock_uart("\r\n"); ); return FALSE;
 }
 if (!stock_completing_long_mode(vmcb) || stock_event_step_refused(events,vmcb)) { HV_LOG_NPT( stock_uart("HV:PS:PL\r\n"); ); return FALSE; }
 if (!stock_npt_owned(vmcb,arena,FALSE)) { HV_LOG_NPT( stock_uart("HV:PS:NPT\r\n"); ); return FALSE; }
 int r[4]; __cpuid(r,0x40000000);
 if (r[1]!=0x61774d56 || r[2]!=0x4d566572 || r[3]!=0x65726177) { HV_LOG_NPT( stock_uart("HV:PS:G2\r\n"); ); return FALSE; }
 UINT64 rip=FIELD(UINT64,Rip), fault=FIELD(UINT64,Info2);
 HV_LOG_NPT( stock_uart("HV:PS:CR="); stock_uart_hex(FIELD(UINT64,NestedCr3)); stock_uart(":"); stock_uart_hex(FIELD(UINT64,Cr3)); stock_uart("\r\n"); );
 HV_LOG_NPT( stock_uart("HV:PS:ENTRY\r\n"); );
 UINT64 *info=w01_table(arena,StockPeInfo); const StockPeRecord *record=stock_pe_record(arena); unsigned n=(unsigned)record->count;
 if (n>STOCK_PE_IMAGES) { HV_LOG_NPT( stock_uart("HV:PS:G3\r\n"); ); return FALSE; }
 HV_LOG_NPT( stock_uart("HV:PS:LIST="); stock_uart_hex(n); stock_uart("\r\n"); );
 HV_LOG_NPT( if (!(rip==0x7fc5d3d0ull || rip==0x7fc5d3dbull || rip==0x7fc5ead6ull)) {
  if (stock_npt_owned(vmcb,arena,FALSE)) {
   stock_uart("HV:PS:UNKNOWN="); stock_uart_hex(rip); stock_uart(":"); stock_uart_hex(fault); UINT64 ipa; if(q35_low_ram_span(&stock_ram,rip,16,&ipa)){ stock_uart(":B="); for(unsigned bi=0;bi<16;++bi) stock_uart_hex(((const UINT8 *)(UINTN)ipa)[bi]); } stock_uart("\r\n");
  }
 } );
 for (unsigned si=0;si<STOCK_PE_STORE_SITE_COUNT;++si) {
  const StockPeStoreSite *s=&stock_pe_store_sites[si];
  unsigned rec=0; BOOLEAN found=FALSE;
  for (unsigned k=0;k<n;++k) if (record->image[k].base==s->base && record->image[k].end==s->base+0x2000) { found=TRUE; rec=k; }
  if (!found) { HV_LOG_NPT( if (si==3) stock_uart("HV:PS:NOFIND3\r\n"); ); continue; }
  UINT64 insn_pa, dest_pa;
  if (!q35_low_ram_span(&stock_ram,rip,s->len,&insn_pa)) { HV_LOG_NPT( if (si==2) stock_uart("HV:PS:IPA\r\n"); ); continue; }
  if (!stock_pe_store_match(s,rip,fault,(const UINT8 *)(UINTN)insn_pa,s->len,0)) { HV_LOG_NPT( if (si==3) stock_uart("HV:PS:NOINS3\r\n"); ); continue; }
  UINT32 hits=(UINT32)info[StockPeStoreHits+si];
  if (hits>=s->max_hits) { HV_LOG_NPT( if (si==2) stock_uart("HV:PS:HITS\r\n"); ); return FALSE; }
  StockDataWalk rwalk;
  { BOOLEAN ok=stock_data_walk(vmcb,arena,rip,FALSE,&rwalk);
    HV_LOG_NPT( if (si==2) { stock_uart("HV:PS:RW="); stock_uart_hex(ok); stock_uart(":"); stock_uart_hex(rwalk.gpa); stock_uart(":DEP="); stock_uart_hex(rwalk.depth); stock_uart("\r\n"); } );
    if (!ok || rwalk.gpa!=rip) {
     HV_LOG_NPT( if (si==2) {
      UINT64 table=FIELD(UINT64,Cr3);
      stock_uart("HV:PS:CR3="); stock_uart_hex(table); stock_uart("\r\n");
      for (int lvl=39;lvl>=12;lvl-=9) {
       UINT64 *slot=(UINT64 *)stock_ram_write_at(vmcb,arena,table+((rip>>lvl)&511)*8);
       UINT64 raw=slot?*slot:0; stock_uart("HV:PS:PTE="); stock_uart_hex(raw); stock_uart("\r\n");
       if (!(raw&1)) break; table=raw&0xfffff000ull; if (raw&0x80) break;
      }
      stock_uart("HV:PS:IDRIP\r\n");
     } );
     return FALSE;
    }
  }
  if (!stock_data_walk(vmcb,arena,s->base,FALSE,&rwalk) || rwalk.gpa!=s->base) {
   HV_LOG_NPT( if (si==2) stock_uart("HV:PS:IDBASE\r\n"); ); return FALSE;
  }
  if (!q35_low_ram_span(&stock_ram,s->base,0x2000,&dest_pa)) { HV_LOG_NPT( if (si==2) stock_uart("HV:PS:DESTPA\r\n"); ); return FALSE; }
  const UINT8 *img=(const UINT8 *)(UINTN)dest_pa;
  unsigned textlen=s->base==0x7fc5c000u?0x1740u:(s->base==0x7fc5e000u?0x1bc0u:0x1000u);
  const UINT8 *pin=s->base==0x7fc5c000u?stock_pe_store_s3_hash:(s->base==0x7fc5e000u?stock_pe_store_dxe_hash:stock_pe_store_dxe_hash);
  if (!stock_pe_store_hash(img,textlen,pin)) { HV_LOG_NPT( if (si==2) stock_uart("HV:PS:HASH\r\n"); ); return FALSE; }
  HV_LOG_NPT( if (si==2) stock_uart("HV:PS:OK\r\n"); );
  StockDataWalk walk;
  if (!stock_data_walk(vmcb,arena,rip,FALSE,&walk) || walk.gpa!=rip) return FALSE;
  if (!stock_data_walk(vmcb,arena,fault,TRUE,&walk) || walk.gpa!=fault) return FALSE;
  UINT64 value=stock_pe_store_value(s,s->is_register?*stock_cpu_gpr(vmcb,frame,s->register_index):0);
  UINT64 dst=s->base+s->dest_rva, dst_pa;
  if (dst<fault || dst+8>fault+0x1000) return FALSE;
  if (!q35_low_ram_span(&stock_ram,dst,8,&dst_pa)) return FALSE;
  *(volatile UINT64 *)(UINTN)dst_pa=value;
  stock_data_commit(&walk,TRUE);
  info[StockPeStoreHits+si]=hits+1;
  return !stock_event_insn_done(events,vmcb,rip+s->len);
 }
 return FALSE;
}
#endif
