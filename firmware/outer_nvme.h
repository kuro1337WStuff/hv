/** @file Minimal polled outer VMware NVMe backend for the L1 private board.
 * Invoked only after ExitBootServices with the outer guest's own physical
 * pages. Buffers are identity-mapped L1 physical pages, never L2 GPAs.
 *
 * Ownership of an I/O command (onvme_io_rw). One command is outstanding at a
 * time. From the doorbell write until its completion is seen, this backend
 * treats the command, its data pages and onvme_prplist as the device's.
 * Either the completion is seen, or the command is declared lost (onvme_lost)
 * and the run ends: after that nothing is submitted, no queue index or
 * doorbell changes, and no memory of the lost command is reused. This holds
 * while onvme_clock advances: a clock that stands still is not detected, and
 * then a wait without a completion does not end. Without the lost state
 * a late completion would be taken as the completion of the next command, and
 * every later command would be paired one behind. The command identifier is
 * not compared, and there is no controller reset or retry.
 *
 * The header prints nothing: it is included before the serial output exists.
 * It records slow, failed and lost commands, and the board owner (stock_uefi.h:
 * stock_disk_report) prints them and stops the run with DISK TIMEOUT.
 *
 * The includer provides the UEFI base types (UINT8 to UINT64, UINTN,
 * BOOLEAN, TRUE, FALSE, NULL). Host test: lab/tests/outer_nvme_test.c. */
#ifndef HV_OUTER_NVME_H
#define HV_OUTER_NVME_H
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
/** Size of namespace 1 in sectors of 512 bytes, once onvme_ready is set. */
static UINT64 onvme_nsze = 0;
/** The stop of a run whose drive answered and cannot be used: "DISK SIZE ZERO",
 * or "DISK SECTOR SIZE" when a sector is not 512 bytes without metadata. NULL
 * otherwise, also without a drive. Set by onvme_init(). */
static const char *onvme_refused;
/** What namespace 1 said of its format, for the line of a refused drive:
 * NLBAF, FLBAS and the dword of the format in use. */
static UINT8 onvme_nlbaf, onvme_flbas;
static UINT32 onvme_lbaf;
static BOOLEAN onvme_ready = FALSE;
/** The controller has a volatile write cache: Identify Controller byte 525
 * (VWC), bit 0 (NVM Express 1.0e, section 5.11, physical p. 74; Base
 * Specification 2.0e, physical p. 283). Set by onvme_init(). */
static BOOLEAN onvme_vwc = FALSE;
/** Whether the board treats the drive as one with a volatile write cache: the
 * drive says so, or the image is built with HV_DISK_CACHE. */
static BOOLEAN onvme_has_cache(void)
{
#if HV_DISK_CACHE
    return onvme_ready;
#else
    return onvme_vwc;
#endif
}

/** Bound of the wait for one I/O completion: 60 s in 100 ns ticks of
 * onvme_clock. A write that took 22.5 s was observed on the VMware bench
 * (journal trial 272); the bound only has to be far above that and below the
 * time the bench runner gives a boot. */
#define ONVME_IO_TIMEOUT_TICKS 600000000ull
/** A completed command that took at least this long (1 s, 100 ns ticks) is
 * recorded in onvme_slow_io. */
#define ONVME_SLOW_TICKS 10000000ull
/** Slow commands recorded in one run: the first this many. */
#define ONVME_SLOW_RECORDS 4u
/** Commands that ended with an error status and are recorded in one run: the
 * first this many reads and writes, and the first this many flushes. */
#define ONVME_ERROR_RECORDS 4u
/** Completion polls before the first clock sample, and between samples. A
 * command whose completion is seen earlier reads no clock. */
#define ONVME_POLLS_PER_SAMPLE 4096u

/** One slow, failed or lost I/O command. A Flush is a write of 0 sectors at LBA 0. */
typedef struct {
    UINT64 lba;      /**< first logical block */
    UINT64 ms;       /**< milliseconds since the first clock sample of the wait, which follows ONVME_POLLS_PER_SAMPLE polls */
    UINT32 sectors;  /**< logical blocks */
    UINT16 status;   /**< of a failed command only: the status field of its completion without the phase bit */
    BOOLEAN write;
} OnvmeIoRecord;

/** Time source of the completion wait, in ticks of 100 ns that do not go
 * backwards. The board owner binds it before the first I/O command
 * (l1_handoff.c); while it is NULL onvme_io_rw submits nothing. */
static UINT64 (*onvme_clock)(void);
/** A command was lost: its completion was not seen in time and the device may
 * still own it. Never cleared. */
static BOOLEAN onvme_lost;
static OnvmeIoRecord onvme_lost_io;                       /* valid while onvme_lost */
static OnvmeIoRecord onvme_slow_io[ONVME_SLOW_RECORDS];   /* the first onvme_slow_count are valid */
static UINT32 onvme_slow_count;
static OnvmeIoRecord onvme_error_io[ONVME_ERROR_RECORDS]; /* reads and writes; the first onvme_error_count are valid */
static UINT32 onvme_error_count;
static UINT16 onvme_flush_error[ONVME_ERROR_RECORDS];     /* statuses of flushes; the first onvme_flush_error_count are valid */
static UINT32 onvme_flush_error_count;
#if HV_FAULT_DISK
/** disk-lost image only (HV_FAULT_DISK, hv_config.h). Set by the board owner
 * when the board starts to run: the next I/O command is not handed to the
 * device, so its completion never comes. */
static BOOLEAN onvme_fault_armed;
#endif
static void onvme_record(OnvmeIoRecord *r, BOOLEAN write, UINT64 lba, UINT32 sectors, UINT64 ticks)
{
    r->write=write; r->lba=lba; r->sectors=sectors; r->ms=ticks/10000u;
}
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
/** Issue one command on I/O queue 1 and poll for its completion.
 * @param cmd        the submission entry without its command identifier, which
 *                   is added here.
 * @param write, lba, sectors  what a slow, failed or lost command is recorded
 *                   as; 0 sectors is a Flush.
 * @param status     optional; receives the completion status field, or FFFFh
 *                   when no completion was taken.
 * @return TRUE when the completion was seen with status 0. FALSE with that
 *         status when the device reported an error: the command has ended,
 *         nothing is lost and the next one may be issued. FALSE with FFFFh
 *         when nothing was submitted (no clock bound, or a command was lost
 *         earlier) or when this command is lost now; onvme_lost tells a loss
 *         apart, and then the buffer still belongs to the device.
 * The wait is bounded by time, not by polls: a command is lost when
 * ONVME_IO_TIMEOUT_TICKS have passed since the first clock sample, or when
 * the clock goes backwards. A clock that stands still is not detected. */
static BOOLEAN onvme_io(UINT32 cmd[16], BOOLEAN write, UINT64 lba, UINT32 sectors, UINT16 *status)
{
    if (!onvme_clock || onvme_lost) { if (status) *status=0xffff; return FALSE; }
    cmd[0]|=(UINT32)onvme_cid++<<16;
    UINT32 *slot=(UINT32 *)(onvme_iosq+onvme_iosq_tail*64);
    __movsb((UINT8 *)slot,(const UINT8 *)cmd,64);
    UINT32 t=(onvme_iosq_tail+1)%ONVME_IO_Q; onvme_iosq_tail=t;
    _mm_mfence();
#if HV_FAULT_DISK
    if (onvme_fault_armed) onvme_fault_armed=FALSE; else /* the injected loss: no doorbell */
#endif
    onvme_w32(0x1000+2*1*4,t);
    UINT64 first=0, last=0;
    UINT32 polls=0;
    BOOLEAN timed=FALSE;
    for (;;) {
        volatile UINT32 *cq=(volatile UINT32 *)(onvme_iocq+onvme_iocq_head*16);
        UINT32 dw3=cq[3];
        if (((dw3>>16)&1u)==onvme_iocq_phase) {
            UINT32 st=(dw3>>17)&0x7fff;
            UINT32 head=(onvme_iocq_head+1)%ONVME_IO_Q; onvme_iocq_head=head;
            if (head==0) onvme_iocq_phase^=1;
            onvme_w32(0x1000+(2*1+1)*4,head);
            if (timed) {
                const UINT64 now=onvme_clock();
                const UINT64 ticks=(now<last?last:now)-first;
                if (ticks>=ONVME_SLOW_TICKS && onvme_slow_count<ONVME_SLOW_RECORDS)
                    onvme_record(&onvme_slow_io[onvme_slow_count++],write,lba,sectors,ticks);
            }
            if (status) *status=(UINT16)st;
            if (st && !sectors) {
                if (onvme_flush_error_count<ONVME_ERROR_RECORDS) onvme_flush_error[onvme_flush_error_count++]=(UINT16)st;
            } else if (st && onvme_error_count<ONVME_ERROR_RECORDS) {
                onvme_error_io[onvme_error_count].status=(UINT16)st;
                onvme_record(&onvme_error_io[onvme_error_count++],write,lba,sectors,0);
            }
            return st==0;
        }
        _mm_pause();
        if (++polls<ONVME_POLLS_PER_SAMPLE) continue;
        polls=0;
        const UINT64 now=onvme_clock();
        if (!timed) { timed=TRUE; first=last=now; continue; }
        if (now<last) break;
        last=now;
        if (now-first>=ONVME_IO_TIMEOUT_TICKS) break;
    }
    onvme_record(&onvme_lost_io,write,lba,sectors,last-first);
    onvme_lost=TRUE;
    if (status) *status=0xffff;
    return FALSE;
}
/** One read or write.
 * @param prp1, prp2 physical region page entries of the caller's buffer.
 * @return as onvme_io(). */
static BOOLEAN onvme_io_rw(BOOLEAN write, UINT64 lba, UINT32 sectors, UINT64 prp1, UINT64 prp2, UINT16 *status)
{
    UINT32 cmd[16];
    onvme_zero(cmd,16);
    cmd[0]=write?1u:2u;
    cmd[1]=1; /* NSID */
    cmd[6]=(UINT32)prp1; cmd[7]=(UINT32)(prp1>>32);
    cmd[8]=(UINT32)prp2; cmd[9]=(UINT32)(prp2>>32);
    cmd[10]=(UINT32)lba; cmd[11]=(UINT32)(lba>>32);
    cmd[12]=(sectors-1)&0xffffu;
    return onvme_io(cmd,write,lba,sectors,status);
}
/** Have the drive commit every write it has completed to its non-volatile
 * medium (Flush, opcode 00h: NVM Express Base Specification 2.0e, §7.1,
 * physical p. 353). Without a volatile write cache a Flush has to succeed and
 * has no effect (NVM Express 1.0e, section 5.11, physical p. 74; 2.0e, physical
 * p. 354, where it may fail during a sanitize operation), and none is sent,
 * except with HV_DISK_CACHE.
 * @return as onvme_io(); TRUE with status 0 when none is needed. */
static BOOLEAN onvme_flush(UINT16 *status)
{
    if (!onvme_ready || onvme_lost) { if (status) *status=0xffff; return FALSE; }
    if (!onvme_has_cache()) { if (status) *status=0; return TRUE; }
    UINT32 cmd[16];
    onvme_zero(cmd,16);
    cmd[1]=1; /* NSID */
    return onvme_io(cmd,TRUE,0,0,status);
}
/** End the controller's work in order, before the machine is reset or powered
 * off (NVM Express Base Specification 2.0e, §3.6.1, physical p. 131): flush,
 * delete the I/O submission queue, then its completion queue, set CC.SHN (bits
 * 15:14, p. 66) to 01b and wait until CSTS.SHST (bits 3:2, p. 69) is 10b with
 * CSTS.ST (bit 6, p. 68) clear. The specification recommends the notification
 * before a warm reset too (p. 66).
 * The controller is unusable afterwards: every later command is refused here.
 * The last wait is bounded by ONVME_IO_TIMEOUT_TICKS of onvme_clock, which must
 * be bound, and by a clock that goes backwards.
 * @return NULL when the drive may lose power, also when it was never brought
 *         up; else the board stop, "RESET DISK FLUSH" or "RESET DISK SHUTDOWN".
 *         onvme_lost tells a lost flush apart. */
static inline const char *onvme_shutdown(void)
{
    if (!onvme_ready) return NULL;
    if (!onvme_flush(NULL)) return "RESET DISK FLUSH";
    onvme_ready=FALSE;
    UINT32 cmd[16];
    onvme_zero(cmd,16);
    cmd[10]=1; /* queue 1 */
    cmd[0]=(UINT32)onvme_cid++<<16; /* 00h: Delete I/O Submission Queue (pp. 163, 179) */
    if (!onvme_admin(cmd,NULL)) return "RESET DISK SHUTDOWN";
    cmd[0]=0x04u|(UINT32)onvme_cid++<<16; /* Delete I/O Completion Queue (pp. 163, 178-179) */
    if (!onvme_admin(cmd,NULL)) return "RESET DISK SHUTDOWN";
    onvme_w32(0x14,(onvme_r32(0x14)&~(3u<<14))|(1u<<14));
    const UINT64 first=onvme_clock();
    UINT64 last=first;
    while ((onvme_r32(0x1c)&0x4cu)!=0x08u) {
        _mm_pause();
        const UINT64 now=onvme_clock();
        if (now<last || now-first>=ONVME_IO_TIMEOUT_TICKS) return "RESET DISK SHUTDOWN";
        last=now;
    }
    return NULL;
}
/** Take the size of namespace 1 from its Identify data and check its format:
 * NSZE is bytes 7:0, NLBAF byte 25, FLBAS byte 26 with the index of the format
 * in use in bits 3:0 (and 6:5 when NLBAF is above 16), and the formats are
 * dwords from byte 128 with the metadata size in bits 15:0 and the power of two
 * of the sector size in bits 23:16 (NVM Command Set Specification 1.0e,
 * physical pp. 57, 58, 64 and 65). Data of an inactive namespace is all zero.
 * @return NULL, or the refusal (onvme_refused). */
static const char *onvme_namespace(const volatile UINT8 *id)
{
    onvme_nsze=0;
    for (unsigned i=8;i;--i) onvme_nsze=onvme_nsze<<8|id[i-1];
    onvme_nlbaf=id[25]; onvme_flbas=id[26];
    const unsigned format=(onvme_flbas&15u)|(onvme_nlbaf>16?(onvme_flbas&0x60u)>>1:0u);
    onvme_lbaf=*(const volatile UINT32 *)(id+128+4*format);
    if (!onvme_nsze) return "DISK SIZE ZERO";
    return (onvme_lbaf&0xffffffu)!=9u<<16 ? "DISK SECTOR SIZE" : NULL;
}
/** Bring the controller up with one I/O queue pair.
 * @return TRUE when I/O commands may be issued. FALSE without a drive, when it
 *         does not answer, or when it is refused (onvme_refused). */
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
    onvme_refused=onvme_namespace(onvme_data);
    if (onvme_refused) return FALSE;
    /* Identify the controller (CNS=1), for its volatile write cache. */
    for (unsigned i=0;i<16;++i) c[i]=0;
    c[0]=0x06|((UINT32)onvme_cid++<<16);
    c[6]=(UINT32)(UINT64)(UINTN)onvme_data; c[7]=(UINT32)((UINT64)(UINTN)onvme_data>>32);
    c[10]=1;
    if (!onvme_admin(c,NULL)) return FALSE;
    onvme_vwc=((volatile UINT8 *)onvme_data)[525]&1u;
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
/** Status of a read whose data the drive could not recover from the medium:
 * status code type 2h, code 81h, in bits 10:0 of the status field (NVM Express
 * 1.0e, section 4.5, physical pp. 47, 48 and 50; Base Specification 2.0e,
 * physical pp. 109 and 116). The bits above say whether and when to retry and
 * are not part of the reason: Do Not Retry, More, and in 2.0e a retry delay
 * where 1.0e has reserved bits. */
#define ONVME_UNRECOVERED_READ 0x281u
/** Read or write @p sectors sectors through a page-aligned buffer.
 * @param status optional; as of onvme_io(), and FFFFh when nothing was sent. */
static BOOLEAN onvme_buf_rw(BOOLEAN write, UINT64 lba, UINT32 sectors, UINT8 *buf, UINT16 *status);
#if HV_DBG_DISK
/* Probe reads for the HV:NVME:INIT line only: a multi-sector read compared
 * with the same sectors read one by one. Read-only; -1 = equal. */
static int onvme_check_multi(void)
{
    if (!onvme_ready) return -2;
    if (!onvme_buf_rw(FALSE,1,32,onvme_testbuf,NULL)) return -3;
    for (unsigned s=0;s<32;++s) {
        UINT16 st=0;
        if (!onvme_io_rw(FALSE,1+s,1,(UINT64)(UINTN)onvme_data,0,&st)) return -4;
        for (unsigned i=0;i<512;++i) if (onvme_testbuf[s*512+i]!=onvme_data[i]) return (int)s;
    }
    return -1;
}
#endif
static BOOLEAN onvme_buf_rw(BOOLEAN write, UINT64 lba, UINT32 sectors, UINT8 *buf, UINT16 *status)
{
    if (status) *status=0xffff;
    if (!onvme_ready || onvme_lost || !buf || !sectors) return FALSE; /* lost: onvme_prplist is still the device's */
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
        if (!onvme_io_rw(write,lba+done/512u,chunk_sec,prp1,prp2,status)) return FALSE;
        done+=chunk;
    }
    return TRUE;
}
#if HV_DBG_DISK
static int onvme_check_big(void)
{
    if (!onvme_ready) return -2;
    if (!onvme_buf_rw(FALSE,0xba4f38ull,256,onvme_big,NULL)) return -3;
    for (UINT32 s=0;s<256;++s) {
        UINT16 st=0;
        if (!onvme_io_rw(FALSE,0xba4f38ull+s,1,(UINT64)(UINTN)onvme_data,0,&st)) return -4;
        for (UINT32 i=0;i<512;++i) if (onvme_big[s*512+i]!=onvme_data[i]) return (int)s;
    }
    return -1;
}
#endif
#endif
