/* Host contract test for the completion wait of the outer NVMe backend
 * (firmware/outer_nvme.h). Plain memory stands for the registers and queues,
 * the test owns the clock and counts completion polls through _mm_pause. No
 * device, VM or UEFI is involved: nothing here says how a controller behaves.
 *
 * cl /nologo /std:c11 /W4 /WX /TC lab\tests\outer_nvme_test.c /Fobuild\outer_nvme_test.obj /Febuild\outer_nvme_test.exe
 * With /DHV_FAULT_DISK=1 it also covers the injected loss of the disk-lost image,
 * with /DHV_DISK_CACHE=1 the flush to a drive that reports no cache. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <intrin.h>
typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef uintptr_t UINTN;
typedef unsigned char BOOLEAN;
#define TRUE 1
#define FALSE 0
static void test_pause(void);
#define _mm_pause() test_pause()
#pragma warning(disable: 4505) /* the header's bring-up functions are not called here */
#include "../../firmware/outer_nvme.h"

#define SECOND 10000000ull            /* 100 ns ticks */
#define MILLISECOND 10000ull
#define START (1000000ull*SECOND)     /* the clock does not start at zero */
#define SQ_DOORBELL (0x1008/4)        /* I/O queue 1: submission tail, completion head */
#define CQ_DOORBELL (0x100c/4)
#define RUNAWAY_SAMPLES 10000u

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); return 1; } } while (0)

static UINT32 regs[0x1010/4];

/* The clock and the device of one command. */
static struct {
    UINT64 now, step;        /* clock: each sample after the first adds step */
    UINT32 samples;          /* clock calls */
    UINT64 polls, last_call; /* _mm_pause calls; value at the latest clock call */
    BOOLEAN uneven;          /* two clock calls, or the first one, not 4096 polls apart */
    UINT32 back_at;          /* clock call that reads earlier than the one before; 0 = none */
    UINT64 done_after;       /* complete once the clock is this far past START; 0 = never */
    UINT64 done_at_poll;     /* complete at this poll; 0 = never */
    UINT32 done_status;
    BOOLEAN runaway;         /* the wait did not end by itself */
} fake;

/* Post the completion of the command the backend waits for. */
static void complete(UINT32 status)
{
    volatile UINT32 *cq=(volatile UINT32 *)(onvme_iocq+onvme_iocq_head*16);
    cq[3]=((UINT32)onvme_iocq_phase<<16)|(status<<17);
}
/* The device completes only what the doorbell handed to it. */
static void device(void)
{
    if (regs[SQ_DOORBELL]==onvme_iosq_tail) complete(fake.done_status);
}
static void controller(void);
static int bring_up;     /* the controller answers onvme_init() */
static UINT8 bring_vwc;  /* byte 525 of its controller data; every look-alike holds the opposite */
/* Its namespace: size, number of formats less 1, FLBAS, and the format in use; every other format is unusable. */
static struct { UINT64 nsze; UINT8 nlbaf, flbas, index; UINT32 format; } bring_ns={0x2800000,0,0,0,9u<<16};
static void admin_device(void)
{
    regs[0x1c/4]=regs[0x14/4]&1u;
    if (!regs[0x1000/4]) return;
    const volatile UINT32 *cmd=(volatile UINT32 *)(onvme_asq+(onvme_asq_tail+ONVME_ADMIN_Q-1)%ONVME_ADMIN_Q*64);
    if ((cmd[0]&0xff)==6) {
        const UINT8 other=(UINT8)!bring_vwc;
        memset(onvme_data,0,sizeof(onvme_data));
        onvme_data[524]=onvme_data[526]=other;
        onvme_data[525]=cmd[10]==1?bring_vwc:other;
        if (!cmd[10] && cmd[1]==1) {
            for (unsigned i=0;i<64;++i) *(UINT32 *)(onvme_data+128+4*i)=0x000c0008u;
            *(UINT64 *)onvme_data=bring_ns.nsze; onvme_data[25]=bring_ns.nlbaf; onvme_data[26]=bring_ns.flbas;
            *(UINT32 *)(onvme_data+128+4*bring_ns.index)=bring_ns.format;
        }
    }
    volatile UINT32 *cq=(volatile UINT32 *)(onvme_acq+onvme_acq_head*16);
    cq[3]=(UINT32)onvme_acq_phase<<16;
}
static void test_pause(void)
{
    if (bring_up) { admin_device(); return; }
    controller();
    if (++fake.polls==fake.done_at_poll) device();
}
static UINT64 fake_clock(void)
{
    if (fake.polls-fake.last_call!=4096u) fake.uneven=TRUE;
    fake.last_call=fake.polls;
    if (++fake.samples==fake.back_at) return fake.now-fake.step/2;
    if (fake.samples>1) fake.now+=fake.step;
    if (fake.done_after && fake.now-START>=fake.done_after) { fake.done_after=0; device(); }
    if (fake.samples>=RUNAWAY_SAMPLES) { fake.runaway=TRUE; complete(0); }
    return fake.now;
}
/* Restart the scripted clock and device for the next command; queues and backend state stay. */
static void script(UINT64 step, UINT64 done_after)
{
    memset(&fake,0,sizeof(fake));
    fake.now=START; fake.step=step; fake.done_after=done_after;
}
static void cold(void)
{
    memset(regs,0,sizeof(regs));
    memset(onvme_iosq,0,sizeof(onvme_iosq));
    memset(onvme_iocq,0,sizeof(onvme_iocq));
    memset(onvme_prplist,0,sizeof(onvme_prplist));
    outer_nvme_bar=(UINT64)(UINTN)regs;
    onvme_iosq_tail=onvme_iocq_head=0; onvme_iocq_phase=1;
    onvme_ready=TRUE; onvme_lost=FALSE; onvme_slow_count=0; onvme_vwc=FALSE;
    memset(&onvme_lost_io,0,sizeof(onvme_lost_io));
    onvme_clock=fake_clock;
    script(0,0);
}
static BOOLEAN io(BOOLEAN write, UINT64 lba, UINT32 sectors, UINT16 *status)
{
    *status=0x1234;
    return onvme_io_rw(write,lba,sectors,0x1000,0,status);
}
static int slot_empty(unsigned slot)
{
    for (unsigned i=0;i<64;++i) if (onvme_iosq[slot*64+i]) return 0;
    return 1;
}

static int completion_already_there(void)
{
    UINT16 st;
    cold(); complete(0);
    CHECK(io(FALSE,5,1,&st) && st==0 && fake.samples==0 && !slot_empty(0));
    CHECK(onvme_iosq_tail==1 && onvme_iocq_head==1 && regs[SQ_DOORBELL]==1 && regs[CQ_DOORBELL]==1);
    /* Still no clock sample when it arrives just before the first one is due. */
    script(SECOND,0); fake.done_at_poll=4095;
    CHECK(io(TRUE,6,1,&st) && st==0 && fake.samples==0 && !onvme_lost && !onvme_slow_count);
    return 0;
}
static int late_completion(void)
{
    UINT16 st;
    cold(); script(100*MILLISECOND,22500*MILLISECOND);
    CHECK(io(TRUE,0x123456789ull,128,&st) && st==0 && !onvme_lost && !fake.runaway);
    CHECK(onvme_slow_count==1 && onvme_slow_io[0].write==TRUE && onvme_slow_io[0].lba==0x123456789ull &&
          onvme_slow_io[0].sectors==128 && onvme_slow_io[0].ms>=22500 && onvme_slow_io[0].ms<=22600);
    /* The next command waits for its own completion and takes its status. */
    script(SECOND/1000,5*MILLISECOND); fake.done_status=7;
    CHECK(!io(FALSE,2,1,&st) && st==7 && fake.samples>1);
    CHECK(onvme_iocq_head==2 && regs[SQ_DOORBELL]==2 && !onvme_lost && onvme_slow_count==1);
    /* Just inside the bound of 60 s is not a loss. */
    script(100*MILLISECOND,59900*MILLISECOND);
    CHECK(io(FALSE,3,1,&st) && st==0 && !onvme_lost && !fake.runaway);
    return 0;
}
static int slow_records(void)
{
    UINT16 st;
    cold();
    script(10*MILLISECOND,980*MILLISECOND);
    CHECK(io(FALSE,99,1,&st) && !onvme_slow_count); /* 990 ms */
    /* Exactly 1 s is slow. */
    script(10*MILLISECOND,990*MILLISECOND);
    CHECK(io(FALSE,98,1,&st) && fake.now-START==SECOND);
    CHECK(onvme_slow_count==1 && onvme_slow_io[0].lba==98 && onvme_slow_io[0].ms==1000);
    /* The clock steps back at the completion, the 12th sample: the time is that of the sample before. */
    cold(); script(100*MILLISECOND,SECOND); fake.back_at=12;
    CHECK(io(FALSE,97,1,&st) && fake.samples==12 && !onvme_lost);
    CHECK(onvme_slow_count==1 && onvme_slow_io[0].ms==1000);
    cold();
    for (UINT32 i=0;i<5;++i) {
        script(10*MILLISECOND,1000*MILLISECOND);
        CHECK(io(FALSE,100+i,8+i,&st));
    }
    CHECK(onvme_slow_count==4);
    for (UINT32 i=0;i<4;++i)
        CHECK(!onvme_slow_io[i].write && onvme_slow_io[i].lba==100+i && onvme_slow_io[i].sectors==8+i &&
              onvme_slow_io[i].ms>=1000);
    return 0;
}
static int no_completion(void)
{
    __declspec(align(4096)) static UINT8 buffer[3*4096];
    volatile UINT64 *list=(volatile UINT64 *)onvme_prplist;
    UINT16 st;
    cold();
    /* While nothing is lost, a three-page transfer writes the page list. */
    script(SECOND,0); fake.done_at_poll=1;
    CHECK(onvme_buf_rw(FALSE,1,24,buffer,NULL) && list[0]==(UINT64)(UINTN)buffer+4096);
    cold(); script(SECOND,0);
    CHECK(!io(TRUE,0xba4f38ull,8,&st) && st==0xffff && onvme_lost && !fake.runaway && !fake.uneven);
    CHECK(fake.samples==61 && fake.now-START==60*SECOND);
    CHECK(onvme_lost_io.write==TRUE && onvme_lost_io.lba==0xba4f38ull && onvme_lost_io.sectors==8 &&
          onvme_lost_io.ms==60000);
    CHECK(onvme_iosq_tail==1 && onvme_iocq_head==0 && regs[SQ_DOORBELL]==1 && !regs[CQ_DOORBELL]);
    /* The completion arrives after all: it is not taken for a later command, and none is issued. */
    complete(0); script(SECOND,0);
    CHECK(!io(FALSE,9,1,&st) && st==0xffff && !fake.samples && !fake.polls);
    CHECK(onvme_iosq_tail==1 && onvme_iocq_head==0 && regs[SQ_DOORBELL]==1 && !regs[CQ_DOORBELL] && slot_empty(1));
    CHECK(!onvme_buf_rw(FALSE,1,24,buffer,NULL) && !list[0] && onvme_lost_io.lba==0xba4f38ull);
    return 0;
}
static int no_clock(void)
{
    UINT16 st;
    cold(); onvme_clock=NULL; complete(0);
    CHECK(!io(TRUE,5,1,&st) && st==0xffff && !onvme_lost);
    CHECK(slot_empty(0) && !onvme_iosq_tail && !onvme_iocq_head && !regs[SQ_DOORBELL] && !regs[CQ_DOORBELL]);
    return 0;
}
static int failed_status(void)
{
    UINT16 st;
    cold(); complete(0x281);
    CHECK(!io(FALSE,5,1,&st) && st==0x281 && !onvme_lost && onvme_iocq_head==1);
    script(SECOND,3*SECOND); fake.done_status=2;
    CHECK(!io(TRUE,6,1,&st) && st==2 && !onvme_lost);
    script(SECOND,0); fake.done_at_poll=1;
    CHECK(io(FALSE,7,1,&st) && st==0 && regs[SQ_DOORBELL]==3);
    return 0;
}
static int clock_goes_backwards(void)
{
    UINT16 st;
    cold(); script(SECOND,0); fake.back_at=3; /* reads 0.5 s after the start, after 1 s */
    CHECK(!io(FALSE,5,1,&st) && st==0xffff && onvme_lost && !fake.runaway);
    CHECK(fake.samples==3 && onvme_lost_io.ms==1000);
    return 0;
}
/* The registers and the admin queue as the shutdown uses them. The controller
 * answers an admin command at the poll after its doorbell and reports the end
 * of the shutdown at a set time after the notification. */
static struct { BOOLEAN on; UINT32 seen, status[2], opcode[2], queue[2], cc[2]; UINT64 done_at; } ctl;
static void controller(void)
{
    if (!ctl.on || ctl.seen==onvme_asq_tail || ctl.seen>=2) return;
    const UINT32 *cmd=(const UINT32 *)(onvme_asq+ctl.seen*64);
    ctl.opcode[ctl.seen]=cmd[0]&0xffu; ctl.queue[ctl.seen]=cmd[10]; ctl.cc[ctl.seen]=regs[0x14/4];
    volatile UINT32 *cq=(volatile UINT32 *)(onvme_acq+ctl.seen*16);
    cq[3]=(1u<<16)|(ctl.status[ctl.seen]<<17);
    ++ctl.seen;
}
static UINT64 shutdown_clock(void)
{
    fake.now+=SECOND;
    if (++fake.samples==fake.back_at) return START;
    if (ctl.done_at && fake.samples>ctl.done_at) regs[0x1c/4]=0x09;
    return fake.now;
}
static void shutdown_script(UINT32 sq_status, UINT32 cq_status, UINT64 done_at)
{
    cold();
    memset(onvme_asq,0,sizeof(onvme_asq)); memset(onvme_acq,0,sizeof(onvme_acq));
    memset(&ctl,0,sizeof(ctl));
    ctl.on=TRUE; ctl.status[0]=sq_status; ctl.status[1]=cq_status; ctl.done_at=done_at;
    onvme_asq_tail=onvme_acq_head=0; onvme_acq_phase=1;
    regs[0x14/4]=1u|(6u<<16)|(4u<<20)|(2u<<14); regs[0x1c/4]=1;
    onvme_clock=shutdown_clock;
#if HV_DISK_CACHE
    fake.done_at_poll=1; /* the flush is sent to a drive without a cache too, and ends well */
#endif
}
#define CC_NORMAL (1u|(6u<<16)|(4u<<20)|(1u<<14))
static int shutdown(void)
{
    /* Submission queue before completion queue, both before the notification. */
    shutdown_script(0,0,5);
    CHECK(!onvme_shutdown() && ctl.seen==2 && ctl.opcode[0]==0 && ctl.opcode[1]==4 && ctl.queue[0]==1 && ctl.queue[1]==1);
    CHECK((ctl.cc[0]>>14&3)==2 && (ctl.cc[1]>>14&3)==2 && regs[0x14/4]==CC_NORMAL && fake.samples==6);
    UINT16 st=0;
    CHECK(!onvme_ready && !onvme_flush(&st) && st==0xffff && !onvme_shutdown() && ctl.seen==2);
    /* With a write cache the flush comes first; its error or loss ends it there. */
    shutdown_script(0,0,1); onvme_vwc=TRUE; fake.done_at_poll=1;
    CHECK(!onvme_shutdown() && regs[SQ_DOORBELL]==1 && !onvme_iosq[0] && ctl.seen==2);
    shutdown_script(0,0,1); onvme_vwc=TRUE; fake.done_at_poll=1; fake.done_status=0x281;
    CHECK(!strcmp(onvme_shutdown(),"RESET DISK FLUSH") && !onvme_lost && !ctl.seen && (regs[0x14/4]>>14&3)==2);
    shutdown_script(0,0,1); onvme_lost=TRUE;
    CHECK(!strcmp(onvme_shutdown(),"RESET DISK FLUSH") && !ctl.seen && (regs[0x14/4]>>14&3)==2);
    /* A queue that is not deleted: no notification. */
    shutdown_script(1,0,1);
    CHECK(!strcmp(onvme_shutdown(),"RESET DISK SHUTDOWN") && ctl.seen==1 && (regs[0x14/4]>>14&3)==2);
    shutdown_script(0,1,1);
    CHECK(!strcmp(onvme_shutdown(),"RESET DISK SHUTDOWN") && ctl.seen==2 && (regs[0x14/4]>>14&3)==2);
    /* Never complete: 60 s after the notification. A clock that goes back ends it too. */
    shutdown_script(0,0,0);
    CHECK(!strcmp(onvme_shutdown(),"RESET DISK SHUTDOWN") && fake.samples==61 && regs[0x14/4]==CC_NORMAL);
    shutdown_script(0,0,0); fake.back_at=3;
    CHECK(!strcmp(onvme_shutdown(),"RESET DISK SHUTDOWN") && fake.samples==3);
    /* The state of a subsystem shutdown (ST = 1) is not this controller's. */
    shutdown_script(0,0,0); regs[0x1c/4]=0x49;
    CHECK(!strcmp(onvme_shutdown(),"RESET DISK SHUTDOWN"));
    /* A drive that was never brought up. */
    shutdown_script(0,0,1); onvme_ready=FALSE;
    CHECK(!onvme_shutdown() && !ctl.seen && (regs[0x14/4]>>14&3)==2);
    ctl.on=FALSE;
    return 0;
}
static int flush(void)
{
    UINT16 st=0x1234;
    cold();
#if HV_DISK_CACHE
    /* The drive reports no cache and gets the Flush all the same; its answer counts. */
    script(SECOND,SECOND);
    CHECK(onvme_has_cache() && !onvme_vwc && onvme_flush(&st) && st==0 && regs[SQ_DOORBELL]==1 && *(UINT32 *)(onvme_iosq+4)==1);
    script(SECOND,SECOND); fake.done_status=0x281;
    CHECK(!onvme_flush(&st) && st==0x281 && regs[SQ_DOORBELL]==2);
    onvme_ready=FALSE; CHECK(!onvme_has_cache()); /* no drive, no cache */
#else
    /* Without a volatile write cache nothing is sent, and it succeeds. */
    CHECK(onvme_flush(&st) && st==0 && slot_empty(0) && !regs[SQ_DOORBELL] && !fake.polls);
#endif
    /* With one: opcode 00h for namespace 1, and the answer waits for the drive. */
    cold(); onvme_vwc=TRUE; script(SECOND,3*SECOND); st=0x1234;
    CHECK(onvme_flush(&st) && st==0 && fake.now-START==4*SECOND && regs[SQ_DOORBELL]==1); /* one more sample after the end */
    CHECK(!onvme_iosq[0] && !onvme_iosq[1] && *(UINT32 *)(onvme_iosq+4)==1);
    CHECK(onvme_slow_count==1 && onvme_slow_io[0].write==TRUE && !onvme_slow_io[0].lba && !onvme_slow_io[0].sectors);
    /* The drive's error is the caller's. */
    script(SECOND,SECOND); fake.done_status=0x281;
    CHECK(!onvme_flush(&st) && st==0x281 && !onvme_lost);
    /* No completion: lost, and no later flush succeeds, with or without a cache. */
    script(SECOND,0);
    CHECK(!onvme_flush(&st) && st==0xffff && onvme_lost && onvme_lost_io.ms==60000);
    onvme_vwc=FALSE;
    CHECK(!onvme_flush(&st) && st==0xffff && regs[SQ_DOORBELL]==3);
    return 0;
}
/* The write cache is byte 525 of the controller's data, not of the namespace's. */
static int cache_reported(void)
{
    for (bring_vwc=0;bring_vwc<2;++bring_vwc) {
        cold(); onvme_ready=FALSE; onvme_vwc=(BOOLEAN)!bring_vwc;
        bring_up=1; const BOOLEAN up=onvme_init(); bring_up=0;
        CHECK(up && onvme_vwc==bring_vwc);
    }
    return 0;
}
/* The size and the format of namespace 1: another sector size than 512, metadata
 * or a size of 0 is refused by name, and no I/O queue is created. */
static int namespace_checked(void)
{
    static const struct { UINT64 nsze; UINT8 nlbaf, flbas, index; UINT32 format; const char *refused; } cases[]={
        {0x7800000,0,0,0,9u<<16,NULL},{0x123456789abcdef0ull,3,2,2,0x02090000u,NULL},{8,15,0x7f,15,9u<<16,NULL},{8,63,0x65,53,9u<<16,NULL},
        {0,0,0,0,9u<<16,"DISK SIZE ZERO"},{0,0,0,0,0,"DISK SIZE ZERO"},{0x7800000,0,0,0,12u<<16,"DISK SECTOR SIZE"},
        {0x7800000,1,1,0,9u<<16,"DISK SECTOR SIZE"},{0x7800000,0,0,0,0,"DISK SECTOR SIZE"},
        {0x7800000,0,0,0,9u<<16|8,"DISK SECTOR SIZE"},{0x7800000,0,0,0,9u<<16|0x100,"DISK SECTOR SIZE"}};
    for (unsigned i=0;i<sizeof cases/sizeof *cases;++i) {
        cold(); onvme_ready=FALSE;
        bring_ns.nsze=cases[i].nsze; bring_ns.nlbaf=cases[i].nlbaf; bring_ns.flbas=cases[i].flbas;
        bring_ns.index=cases[i].index; bring_ns.format=cases[i].format;
        bring_up=1; const BOOLEAN up=onvme_init(); bring_up=0;
        CHECK(up==!cases[i].refused && onvme_ready==up && onvme_nsze==cases[i].nsze && onvme_asq_tail==(up?4u:1u));
        CHECK(up ? !onvme_refused : onvme_refused && !strcmp(onvme_refused,cases[i].refused));
        CHECK(onvme_nlbaf==cases[i].nlbaf && onvme_flbas==cases[i].flbas && (onvme_lbaf==cases[i].format || cases[i].flbas!=cases[i].index));
    }
    return 0;
}
#if HV_FAULT_DISK
static int injected_loss(void)
{
    UINT16 st;
    /* Not armed, the command reaches the device. */
    cold(); script(SECOND,SECOND);
    CHECK(io(FALSE,5,1,&st) && !onvme_lost);
    /* Armed, the next one gets no doorbell, so this device never completes it. */
    onvme_fault_armed=TRUE; script(SECOND,SECOND);
    CHECK(!io(FALSE,6,1,&st) && onvme_lost && !fake.runaway && !onvme_fault_armed);
    CHECK(regs[SQ_DOORBELL]==1 && onvme_iosq_tail==2 && onvme_lost_io.lba==6 && onvme_lost_io.ms==60000);
    return 0;
}
#endif

int main(void)
{
    if (completion_already_there() || late_completion() || slow_records() || no_completion() ||
        no_clock() || failed_status() || clock_goes_backwards() || flush() || cache_reported() ||
        namespace_checked() || shutdown()) return 1;
#if HV_FAULT_DISK
    if (injected_loss()) return 1;
#endif
    puts("PASS outer_nvme: completion wait, loss, slow records, flush");
    return 0;
}
