/** @file Read-only PEI Core allocation evidence on the ordinary stopped BSP.
 * edk2 556dcfb4: PeiServicesTablePointerLibIdt, PeiGetHobList and
 * PeiAllocatePages; PI vol. III ch. 5. No guest code is invoked. */
#ifndef HV_STOCK_SHADOW_CAPTURE_H
#define HV_STOCK_SHADOW_CAPTURE_H
#include "hv_config.h"
#include "stock_npt_ownership.h"
#include "stock_data_walk.h"
#if defined(HV_STOCK_UEFI)
static void stock_uart(const char *s);
static void stock_uart_hex(UINT64 v);
#endif

typedef struct { const UINT8 *image, *hobs; UINT64 base, hob, hob_bytes; } StockShadowView;

/* All accesses below follow stock_npt_owned. AMD APM vol. 2 Appendix B:
 * saved IDTR base at 488h. edk2's IDTR[-8] and Ps are linear pointers, not
 * necessarily numeric GPAs. Read one aligned qword without setting guest A/D. */
static BOOLEAN stock_pei_qword(UINT8 *vmcb, StockArena *arena, UINT64 va, UINT64 *out)
{
    StockDataWalk walk; UINT64 pa;
    if ((va&7) || !stock_data_walk(vmcb,arena,va,FALSE,&walk) ||
        !q35_low_ram_span(&stock_ram,walk.gpa,8,&pa)) return FALSE;
    *out=*(const UINT64 *)(UINTN)pa;
    return TRUE;
}

/* PHIT addresses and loaded code in this pre-virtual-map UEFI profile are
 * physical. Validate every linear page actually consumed under that contract. */
static BOOLEAN stock_pei_identity_span(UINT8 *vmcb, StockArena *arena, UINT64 start, UINT64 end)
{
    for (UINT64 va=start;va<end;va=(va&~0xfffull)+W01Page) {
        StockDataWalk walk;
        if (!stock_data_walk(vmcb,arena,va,FALSE,&walk) || walk.gpa!=va) return FALSE;
    }
    return TRUE;
}

/* PI records are 8-byte aligned. Parse from the start of a validated list;
 * do not search payloads for signatures. A second pass rejects even partial
 * overlaps that do not contain the faulting GPA. */
static UINT64 stock_shadow_claim(const UINT8 *list, UINT64 bytes, UINT64 fault)
{
    UINT64 base=0, pos=56;
    for (;;) {
        if (bytes-pos<8) return 0;
        UINT16 kind=*(const UINT16 *)(list+pos), len=*(const UINT16 *)(list+pos+2);
        if (kind==1 || *(const UINT32 *)(list+pos+4) || len<8 || (len&7) || len>bytes-pos) return 0;
        if (kind==0xffff) { if (len!=8 || pos+8!=bytes || !base) return 0; break; }
        if (kind==2) {
            if (len<48) return 0;
            const UINT64 *q=(const UINT64 *)(list+pos);
            UINT64 lo=q[3], size=q[4];
            if (!size || size>~0ull-lo || q[5]>>32) return 0;
            if (fault>=lo && fault-lo<size) {
                if (base || len!=48 || q[1] || q[2] || q[5]!=3 || size!=0x8000 ||
                    !stock_valid_shadow_base(lo)) return 0;
                base=lo;
            }
        }
        pos+=len;
    }
    for (pos=56;pos<bytes-8;pos+=*(const UINT16 *)(list+pos+2)) {
        if (*(const UINT16 *)(list+pos)!=2) continue;
        const UINT64 *q=(const UINT64 *)(list+pos);
        if (q[3]!=base && q[3]<base+0x8000 && base<q[3]+q[4]) return 0;
    }
    return base;
}

/** Derive read-only L1 views of the shadow and its allocation record without
 * caller-supplied guest addresses. Only a final execute-protection fault with
 * an owned, one-to-one NPT qualifies. Follow saved IDTR → Ps → private HOB
 * pointer; require one exact normal boot-code allocation, correct PHIT bounds
 * and the active guest translations. Output is valid only for this stop, with
 * no DMA or peer. Does not authenticate the image bytes, clear NX, set A/D,
 * or resume the guest. Refusal leaves output and CPU/memory state unchanged.
 * `vmcb` is the stopped vCPU's VMCB, `arena` the control arena. */
static BOOLEAN stock_shadow_view(UINT8 *vmcb, StockArena *arena, StockShadowView *out)
{
    if (!vmcb || !arena || !out || FIELD(UINT64,ExitCode)!=0x400 || (FIELD(UINT32,0x88)&(1u<<31)) ||
        (FIELD(UINT64,Info1)&~4ull)!=((1ull<<32)|0x11) || !stock_plain_long_mode(vmcb)) return FALSE;
    UINT64 fault=FIELD(UINT64,Info2), idt=FIELD(UINT64,0x488), ps, sig, table, hob, end, pa;
    HV_LOG_NPT(
        stock_uart("HV:SHADOW:F="); stock_uart_hex(fault);
        stock_uart(":IP="); stock_uart_hex(FIELD(UINT64,Rip));
        stock_uart(":IDT="); stock_uart_hex(idt);
        stock_uart("\r\n");
    );
    /* Bench NPFs may report the page base; unlike PEIFV straddles this
     * restart is wholly on one identity-translated page of the allocation. */
    UINT64 ip=FIELD(UINT64,Rip);
    if (fault<0x1780000 || fault>=Q35_LOW_DRAM_BYTES || (fault!=ip && fault!=(ip&~0xfffull)) || idt<8 ||
        !stock_npt_owned(vmcb,arena,FALSE) || w01_table(arena,StockShadowInfo)[0] ||
        !stock_pei_qword(vmcb,arena,idt-8,&ps) || ps<8 || ps>~0ull-0xc0 ||
        !stock_pei_qword(vmcb,arena,ps-8,&sig) || sig!=0x43696550 || !stock_pei_qword(vmcb,arena,ps,&table) ||
        !stock_pei_qword(vmcb,arena,table,&sig) || sig!=0x5652455320494550ull ||
        !stock_pei_qword(vmcb,arena,ps+0xc0,&hob) || (hob&7) || hob<0x1780000 || hob>Q35_LOW_DRAM_BYTES-64 ||
        !stock_pei_qword(vmcb,arena,hob+48,&end) || (end&7) || end<hob+56 || end>Q35_LOW_DRAM_BYTES-8 ||
        end+8-hob>0x200000 || !stock_pei_identity_span(vmcb,arena,hob,end+8) ||
        !q35_low_ram_span(&stock_ram,hob,end+8-hob,&pa)) return FALSE;
    const UINT64 *h=(const UINT64 *)(UINTN)pa;
    if (h[0]!=0x00380001 || h[1]!=9 || h[3]<0x1780000 || h[3]>hob || h[2]>Q35_LOW_DRAM_BYTES ||
        h[5]<end+8 || h[5]>h[4] || h[4]>h[2]) return FALSE;
    UINT64 bytes=end+8-hob, base=stock_shadow_claim((const UINT8 *)h,bytes,ip), image_pa;
    if (!base || base<h[4] || base+0x8000>h[2] ||
        !stock_pei_identity_span(vmcb,arena,base,base+0x8000) ||
        !q35_low_ram_span(&stock_ram,base,0x8000,&image_pa)) return FALSE;
    *out=(StockShadowView){(const UINT8 *)(UINTN)image_pa,(const UINT8 *)h,base,hob,bytes};
    return TRUE;
}
#endif
