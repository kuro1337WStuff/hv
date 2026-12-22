/** @file Minimal polled outer VMware NVMe backend for the L1 private board.
 * Invoked only after ExitBootServices with the outer guest's own physical
 * pages. Buffers are identity-mapped L1 physical pages, never L2 GPAs. */
#ifndef HV_OUTER_NVME_H
#define HV_OUTER_NVME_H
#include <Uefi.h>
#include <intrin.h>
#include "hv_config.h"
static UINT64 outer_nvme_bar;
#define ONVME_ADMIN_Q 64u
#define ONVME_IO_Q 64u
__declspec(align(4096)) static UINT8 onvme_asq[4096];
__declspec(align(4096)) static UINT8 onvme_acq[4096];
__declspec(align(4096)) static UINT8 onvme_iosq[4096];
__declspec(align(4096)) static UINT8 onvme_iocq[4096];
__declspec(align(4096)) static UINT8 onvme_data[4096];
__declspec(align(4096)) static UINT8 onvme_prplist[4096];
#if HV_DBG_DISK /* buffers of the two probe reads below */
__declspec(align(4096)) static UINT8 onvme_testbuf[16384];
__declspec(align(4096)) static UINT8 onvme_big[131072];
#endif
static UINT32 onvme_asq_tail, onvme_acq_head, onvme_iosq_tail, onvme_iocq_head;
static UINT16 onvme_acq_phase, onvme_iocq_phase;
static UINT16 onvme_cid = 1;
static UINT64 onvme_nsze = 0;
static BOOLEAN onvme_ready = FALSE;
static inline volatile UINT32 *onvme_reg32(UINT64 off) { return (volatile UINT32 *)(UINTN)(outer_nvme_bar + off); }
static inline UINT32 onvme_r32(UINT64 off) { return *onvme_reg32(off); }
static inline void onvme_w32(UINT64 off, UINT32 v) { *onvme_reg32(off)=v; _mm_mfence(); }
static void onvme_zero(UINT32 *p, UINTN n) { volatile UINT32 *v=p; for (UINTN i=0;i<n;++i) v[i]=0; }
static UINT64 onvme_r64(UINT64 off) { UINT64 lo=onvme_r32(off), hi=onvme_r32(off+4); return lo|(hi<<32); }
static void onvme_w64(UINT64 off, UINT64 v) { onvme_w32(off,(UINT32)v); onvme_w32(off+4,(UINT32)(v>>32)); }
static BOOLEAN onvme_wait_rdy(UINT32 want)
{
    for (UINT64 i=0;i<50000000ull;++i) { if ((onvme_r32(0x1c)&1u)==want) return TRUE; _mm_pause(); }
    return FALSE;
}
static BOOLEAN onvme_admin(const UINT32 cmd[16], UINT32 *res)
{
    UINT32 *slot=(UINT32 *)(onvme_asq+onvme_asq_tail*64);
    __movsb((UINT8 *)slot,(const UINT8 *)cmd,64);
    UINT32 t=(onvme_asq_tail+1)%ONVME_ADMIN_Q; onvme_asq_tail=t;
    _mm_mfence(); onvme_w32(0x1000,t);
    for (UINT64 i=0;i<100000000ull;++i) {
        volatile UINT32 *cq=(volatile UINT32 *)(onvme_acq+onvme_acq_head*16);
        UINT32 dw3=cq[3];
        if (((dw3>>16)&1u)==onvme_acq_phase) {
            UINT32 st=(dw3>>17)&0x7fff; UINT32 cid=dw3&0xffff;
            UINT32 head=(onvme_acq_head+1)%ONVME_ADMIN_Q; onvme_acq_head=head;
            if (head==0) onvme_acq_phase^=1;
            onvme_w32(0x1000+ (2*0+1)*4, head);
            if (res) *res=cq[0];
            (void)cid;
            return st==0;
        }
        _mm_pause();
    }
    return FALSE;
}
static BOOLEAN onvme_io_rw(BOOLEAN write, UINT64 lba, UINT32 sectors, UINT64 prp1, UINT64 prp2, UINT16 *status)
{
    UINT32 cmd[16];
    onvme_zero(cmd,16);
    UINT16 cid=onvme_cid++;
    cmd[0]=(write?1u:2u)|((UINT32)cid<<16);
    cmd[1]=1; /* NSID */
    cmd[6]=(UINT32)prp1; cmd[7]=(UINT32)(prp1>>32);
    cmd[8]=(UINT32)prp2; cmd[9]=(UINT32)(prp2>>32);
    cmd[10]=(UINT32)lba; cmd[11]=(UINT32)(lba>>32);
    cmd[12]=(sectors-1)&0xffffu;
    UINT32 *slot=(UINT32 *)(onvme_iosq+onvme_iosq_tail*64);
    __movsb((UINT8 *)slot,(const UINT8 *)cmd,64);
    UINT32 t=(onvme_iosq_tail+1)%ONVME_IO_Q; onvme_iosq_tail=t;
    _mm_mfence(); onvme_w32(0x1000+2*1*4,t);
    for (UINT64 i=0;i<100000000ull;++i) {
        volatile UINT32 *cq=(volatile UINT32 *)(onvme_iocq+onvme_iocq_head*16);
        UINT32 dw3=cq[3];
        if (((dw3>>16)&1u)==onvme_iocq_phase) {
            UINT32 st=(dw3>>17)&0x7fff;
            UINT32 head=(onvme_iocq_head+1)%ONVME_IO_Q; onvme_iocq_head=head;
            if (head==0) onvme_iocq_phase^=1;
            onvme_w32(0x1000+(2*1+1)*4,head);
            if (status) *status=(UINT16)st;
            return st==0;
        }
        _mm_pause();
    }
    if (status) *status=0xffff;
    return FALSE;
}
static BOOLEAN onvme_init(void)
{
    if (onvme_ready) return TRUE;
    if (!outer_nvme_bar) return FALSE;
    onvme_w32(0x14,0);
    if (!onvme_wait_rdy(0)) return FALSE;
    { volatile UINT8 *a=onvme_asq,*b=onvme_acq,*c=onvme_iosq,*d=onvme_iocq; for (UINTN i=0;i<4096;++i) { a[i]=0; b[i]=0; c[i]=0; d[i]=0; } }
    onvme_asq_tail=onvme_acq_head=onvme_iosq_tail=onvme_iocq_head=0;
    onvme_acq_phase=onvme_iocq_phase=1;
    onvme_w32(0x24,((ONVME_ADMIN_Q-1)&0xfff)|(((ONVME_ADMIN_Q-1)&0xfff)<<16));
    onvme_w64(0x28,(UINT64)(UINTN)onvme_asq);
    onvme_w64(0x30,(UINT64)(UINTN)onvme_acq);
    /* CC: EN, CSS=NVM, MPS=4KiB, IOSQES=6, IOCQES=4 */
    onvme_w32(0x14,1u|(6u<<16)|(4u<<20));
    if (!onvme_wait_rdy(1)) return FALSE;
    UINT32 c[16];
    onvme_zero(c,16);
    /* Identify namespace 1 (CNS=0). */
    c[0]=0x06|((UINT32)onvme_cid++<<16); c[1]=1;
    c[6]=(UINT32)(UINT64)(UINTN)onvme_data; c[7]=(UINT32)((UINT64)(UINTN)onvme_data>>32);
    c[10]=0; c[11]=0;
    if (!onvme_admin(c,NULL)) return FALSE;
    { volatile UINT32 *idw=(volatile UINT32 *)onvme_data; onvme_nsze=(UINT64)idw[0]|((UINT64)idw[1]<<32); }
    /* Create I/O CQ 1 */
    for (unsigned i=0;i<16;++i) c[i]=0;
    c[0]=0x05|((UINT32)onvme_cid++<<16);
    c[6]=(UINT32)(UINT64)(UINTN)onvme_iocq; c[7]=(UINT32)((UINT64)(UINTN)onvme_iocq>>32);
    c[10]=1u|((ONVME_IO_Q-1)<<16); c[11]=1u; /* PC=1 */
    if (!onvme_admin(c,NULL)) return FALSE;
    /* Create I/O SQ 1 */
    for (unsigned i=0;i<16;++i) c[i]=0;
    c[0]=0x01|((UINT32)onvme_cid++<<16);
    c[6]=(UINT32)(UINT64)(UINTN)onvme_iosq; c[7]=(UINT32)((UINT64)(UINTN)onvme_iosq>>32);
    c[10]=1u|((ONVME_IO_Q-1)<<16); c[11]=1u|(1u<<16); /* PC=1, CQID=1 */
    if (!onvme_admin(c,NULL)) return FALSE;
    onvme_ready=TRUE;
    return TRUE;
}
static BOOLEAN onvme_buf_rw(BOOLEAN write, UINT64 lba, UINT32 sectors, UINT8 *buf);
#if HV_DBG_DISK
/* Probe reads for the HV:NVME:INIT line only: a multi-sector read compared
 * with the same sectors read one by one. Read-only; -1 = equal. */
static int onvme_check_multi(void)
{
    if (!onvme_ready) return -2;
    if (!onvme_buf_rw(FALSE,1,32,onvme_testbuf)) return -3;
    for (unsigned s=0;s<32;++s) {
        UINT16 st=0;
        if (!onvme_io_rw(FALSE,1+s,1,(UINT64)(UINTN)onvme_data,0,&st)) return -4;
        for (unsigned i=0;i<512;++i) if (onvme_testbuf[s*512+i]!=onvme_data[i]) return (int)s;
    }
    return -1;
}
#endif
static BOOLEAN onvme_buf_rw(BOOLEAN write, UINT64 lba, UINT32 sectors, UINT8 *buf)
{
    if (!onvme_ready || !buf || !sectors) return FALSE;
    if (((UINT64)(UINTN)buf & 0xfffull)!=0) return FALSE;
    UINT64 total=(UINT64)sectors*512ull, done=0;
    while (done<total) {
        UINT32 chunk=(UINT32)((total-done)>65536ull?65536u:(UINT32)(total-done));
        UINT32 chunk_sec=chunk/512u;
        UINT64 addr=(UINT64)(UINTN)(buf+done);
        UINT32 pages=(chunk+4095u)/4096u;
        UINT64 prp1=addr, prp2=0;
        if (pages==2) prp2=addr+4096ull;
        else if (pages>2) {
            volatile UINT64 *list=(volatile UINT64 *)onvme_prplist;
            for (UINT32 i=1;i<pages;++i) list[i-1]=addr+(UINT64)i*4096ull;
            _mm_mfence();
            prp2=(UINT64)(UINTN)onvme_prplist;
        }
        UINT16 st=0;
        if (!onvme_io_rw(write,lba+done/512u,chunk_sec,prp1,prp2,&st)) return FALSE;
        done+=chunk;
    }
    return TRUE;
}
#if HV_DBG_DISK
static int onvme_check_big(void)
{
    if (!onvme_ready) return -2;
    if (!onvme_buf_rw(FALSE,0xba4f38ull,256,onvme_big)) return -3;
    for (UINT32 s=0;s<256;++s) {
        UINT16 st=0;
        if (!onvme_io_rw(FALSE,0xba4f38ull+s,1,(UINT64)(UINTN)onvme_data,0,&st)) return -4;
        for (UINT32 i=0;i<512;++i) if (onvme_big[s*512+i]!=onvme_data[i]) return (int)s;
    }
    return -1;
}
#endif
#endif
