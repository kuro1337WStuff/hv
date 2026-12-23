/* Host check of how a board with several vCPUs is put together
 * (firmware/stock_board_join.h) and of what the run loop refuses of it.
 *
 * Compiled as the image with HV_STOCK_SMP = 2 compiles the firmware, through
 * stock_vcpu_harness.h. No processor is started and no guest instruction runs.
 *
 * Needs the staged build inputs (see the harness). From the checkout root:
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /Ibuild\tools\edk2\MdePkg\Include
 *    /Ibuild\tools\edk2\MdePkg\Include\X64 /Ibuild\stock-uefi-debug
 *    lab\tests\stock_board_join_test.c
 * Run it a second time with /DHV_OUTER_NVME: the lock's bound of one hold
 * differs with the disk backend, and a hold full of disk commands is tried
 * only there.
 */
#define HV_STOCK_SMP 2
#include "stock_vcpu_harness.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)

static _Alignas(4096) UINT8 arena_bytes[(size_t)W01Flash*W01Page];
static StockArena *const arena=(StockArena *)arena_bytes;
static _Alignas(4096) UINT8 first_vmcb[EFI_PAGE_SIZE], second_vmcb[EFI_PAGE_SIZE];
static _Alignas(4096) StockXstatePair second_banks;
static UINT64 second_frame[14];
static StockBoard board;
static StockBoardSmp smp;
static StockCpu cpu[2];
static StockVcpu vcpu[2];

static unsigned char usable[256];
static int bindable(void *ctx, uint32_t slot) { (void)ctx; return usable[slot]; }
static uint64_t clock_of(void *ctx) { (void)ctx; return stock_clock_read(); }

/* vCPU numbers have no gaps; slots do. */
static int numbering(void)
{
    memset(usable,0,sizeof usable);
    usable[2]=usable[4]=1;
    stock_board_join_number(&smp,5,bindable,0);
    CHECK(smp.count==3 && smp.slot_of[0]==0 && smp.slot_of[1]==2 && smp.slot_of[2]==4);
    CHECK(smp.wait.count==3 && smp.wait.vcpu==smp.view && smp.wait.timekeeper==STOCK_VCPU_WAIT_NOBODY);
    CHECK(smp.world.count==3 && smp.world.vcpu==smp.world_vcpu && smp.world.editor==&smp.editor && smp.world.shoot==&smp.shoot);
    CHECK(smp.ops.ready==stock_kick_ipi_ready && smp.ops.send==stock_kick_send_nmi);
    /* No processor beside the first one. */
    stock_board_join_number(&smp,1,bindable,0);
    CHECK(smp.count==1);
    stock_board_join_number(&smp,0,bindable,0);
    CHECK(smp.count==1);
    /* 254 vCPUs fit; one more processor gets none and nothing is written past the table. */
    memset(usable,1,sizeof usable);
    StockVcpu *const marker=(StockVcpu *)(uintptr_t)0x1234;
    smp.vcpu[0]=marker;
    for (uint32_t slots=254;slots<=255;++slots) {
        stock_board_join_number(&smp,slots,bindable,0);
        CHECK(smp.count==254 && smp.slot_of[253]==253 && smp.vcpu[0]==marker);
    }
    /* The limit is on vCPUs, not on slots. */
    usable[7]=0;
    stock_board_join_number(&smp,255,bindable,0);
    CHECK(smp.count==254 && smp.slot_of[253]==254);
    return 0;
}

/* Two vCPUs as the first processor puts them together: vCPU 1 on slot 2. */
static int join_two(void)
{
    harness_on_entry=0; harness_on_ramfb=0; harness_serial[0]=0;
    if (harness_arena_cold(first_vmcb,arena)) return 0;
    memset(usable,0,sizeof usable);
    usable[2]=1;
    memset(&smp,0,sizeof smp);
    stock_board_join_number(&smp,3,bindable,0);
    memset(cpu,0xa5,sizeof cpu);
    stock_cpu_bind_first(&cpu[0],arena,HarnessXstateBytes,harness_xcr0);
    stock_cpu_bind_first(&cpu[1],arena,HarnessXstateBytes,harness_xcr0);
    stock_vcpu_cold_first(&vcpu[0],arena);
    vcpu[0].vmcb=first_vmcb;
    memset(second_vmcb,0xa5,sizeof second_vmcb);
    stock_board_join_vmcb(second_vmcb,first_vmcb);
    stock_vcpu_cold_waiting(&vcpu[1],second_vmcb,second_frame,&second_banks,1);
    stock_board_join_vcpu(&smp,0,&vcpu[0],&cpu[0],10,0,clock_of);
    stock_board_join_vcpu(&smp,1,&vcpu[1],&cpu[1],20,0,clock_of);
    return !stock_board_cold(&board,arena,HARNESS_FEATURES,HarnessVector5,smp.count,smp.record,&cpu[0].clock);
}

static int tables(void)
{
    CHECK(join_two());
    for (unsigned k=0;k<2;++k) {
        CHECK(smp.vcpu[k]==&vcpu[k] && smp.cpu[k]==&cpu[k]);
        CHECK(cpu[k].slot==(k?2u:0u) && !cpu[k].kick.pending && !cpu[k].kick.sent && !cpu[k].kick.taken &&
              !cpu[k].kick.taken_seen && !cpu[k].kick_blocked);
        CHECK(vcpu[k].flush_seen==STOCK_SMP_SHOOT_NEVER && !vcpu[k].words.request && !vcpu[k].words.state && !vcpu[k].deadline_ns);
        CHECK(smp.view[k].words==&vcpu[k].words && smp.view[k].ipi==&smp.record[k] && smp.view[k].events==&vcpu[k].events &&
              smp.view[k].vmcb==vcpu[k].vmcb && smp.view[k].halted==&vcpu[k].halted && smp.view[k].deadline_ns==&vcpu[k].deadline_ns);
        CHECK(smp.ipi[k].apic_id==(k?20u:10u) && !smp.ipi[k].mmio && smp.ipi[k].clock==clock_of);
        CHECK(smp.world_vcpu[k].words==&vcpu[k].words && smp.world_vcpu[k].kick==&cpu[k].kick && smp.world_vcpu[k].ipi==&smp.ipi[k]);
#if HV_WITH_EXIT_PROFILE
        CHECK(smp.timeline[k]==&vcpu[k].xprof);
#endif
    }
    CHECK(board.router.count==2 && board.router.vcpu==smp.record);
    CHECK(!stock_vcpu_ready(&board,&vcpu[0]) && !stock_vcpu_ready(&board,&vcpu[1]));
    CHECK(smp.record[0].apic==&vcpu[0].apic && smp.record[0].life==StockVcpuStarted);
    CHECK(smp.record[1].apic==&vcpu[1].apic && smp.record[1].life==StockVcpuWaitSipi);

    /* A vCPU number the board does not have is refused before the router is indexed. */
    static StockVcpu beyond;
    beyond=vcpu[1]; beyond.index=2;
    const char *stop=stock_vcpu_ready(&board,&beyond);
    CHECK(stop && !strcmp(stop,"VCPU NOT READY"));
    harness_entries=0;
    smp.record[2].apic=&beyond.apic; /* bound beyond the count: only the count refuses it */
    stop=stock_run_vcpu(&board,&cpu[1],&beyond);
    CHECK(stop && !strcmp(stop,"VCPU NOT READY") && !harness_entries);
    return 0;
}

/* The second vCPU's VMCB passes the entry gates where it lies, outside the
 * arena, and an entry that names another nested root is refused. */
static int ap_vmcb(void)
{
    static UINT8 want[Es];
    static StockEvents events;
    CHECK(join_two());
    /* The whole control area is vCPU 0's; only the first entry's flush is new. */
    memcpy(want,first_vmcb,Es);
    want[TlbControl]=StockTlbAll;
    CHECK(!first_vmcb[TlbControl] && !memcmp(second_vmcb,want,Es));
    stock_event_init(&events,HARNESS_FEATURES);
    CHECK(stock_cpu_controls_ready(second_vmcb,arena,HarnessVector5,&events));
    CHECK(stock_switch_fp_ready(second_vmcb,arena,HarnessXstateBytes,harness_cr0,harness_cr4,0x1d01));
    CHECK(!stock_vcpu_ready(&board,&vcpu[1]));
    const char *stop=harness_run(&board,&cpu[1],&vcpu[1],0,0);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && harness_entries==1);

    for (unsigned i=0;i<2;++i) {
        UINT8 *vmcb=first_vmcb;
        CHECK(join_two());
        FIELD(UINT64,NestedCr3)=i ? (UINTN)w01_page(arena,Pml4)+4096 : 0;
        stop=harness_run(&board,&cpu[0],&vcpu[0],0,0);
        CHECK(stop && !strcmp(stop,"NESTED ROOT CHANGED") && !harness_entries);
    }
    return 0;
}

/* A processor joins only when its local APIC has the first one's mode and
 * base; that it is not the boot core is no difference. */
static int apic_row(void)
{
    static const uint64_t first[2]={0xfee00900u,0xfee00d00u}; /* xAPIC and x2APIC mode, BSC set */
    static const uint64_t differs[4]={0x400,0x800,0x1000,UINT64_C(1)<<51}; /* mode, enable, both ends of the base */
    for (unsigned i=0;i<2;++i) {
        const uint64_t own=first[i]&~UINT64_C(0x100);
        CHECK(!stock_board_join_apic(first[i],first[i]) && !stock_board_join_apic(first[i],own));
        for (unsigned d=0;d<4;++d) {
            const char *stop=stock_board_join_apic(first[i],own^differs[d]);
            CHECK(stop && !strcmp(stop,"APIC MODE ROW"));
        }
    }
    return 0;
}

static unsigned clock_reads;
static uint64_t hold_ticks;
/* The other processor's hold: `hold_ticks` pass after the waiter's first
 * reading, and it releases at the third. */
static void holder_lets_go(void)
{
    ++clock_reads;
    if (clock_reads==2) harness_clock+=hold_ticks;
    if (clock_reads==3) stock_board_lock_release(&board.lock);
}
/* What the loop's take of the lock says behind a hold of `ticks`. */
static const char *take_behind(uint64_t ticks)
{
    static StockBoardLockWaiter holder;
    if (!join_two()) return "SETUP";
    stock_board_lock_draw(&board.lock,&holder,1,0);
    clock_reads=0; hold_ticks=ticks; harness_on_clock=holder_lets_go;
    const char *said=stock_board_take(&board,&vcpu[0]);
    harness_on_clock=0;
    return said;
}
/* The bound of one hold: 5 s, and with the disk backend the disk bound more. */
static int lock_bound(void)
{
    const char *said;
    CHECK(!take_behind(40000000)); /* 4 s */
    said=take_behind(60000000);    /* 6 s: longer than a hold without a disk command */
#ifdef HV_OUTER_NVME
    CHECK(!said);
    CHECK(!take_behind(640000000)); /* 64 s */
    CHECK(STOCK_BOARD_TAKE_TICKS==650000000u && stock_smp_wait_spins(STOCK_BOARD_TAKE_TICKS)==1300004096u);
#else
    CHECK(said && !strcmp(said,"BOARD LOCK TIMEOUT"));
    CHECK(STOCK_BOARD_TAKE_TICKS==STOCK_BOARD_LOCK_HOLD_TICKS);
#endif
    said=take_behind(660000000);   /* 66 s */
    CHECK(said && !strcmp(said,"BOARD LOCK TIMEOUT"));
    return 0;
}

#ifdef HV_OUTER_NVME
enum { Commands=16 }; /* one guest request of 1 MiB */
static UINT32 disk_regs[0x1010/4];
static _Alignas(4096) UINT8 disk_page[4096];
static UINT64 disk_now;
static UINT64 disk_clock(void) { return disk_now+=100000000; } /* 10 s per sample */
/* One command through the board's callback, over the real backend. */
static StockDiskResult disk_command(int completes, UINT32 status)
{
    volatile UINT32 *cq=(volatile UINT32 *)(onvme_iocq+onvme_iocq_head*16);
    if (completes) cq[3]=((UINT32)onvme_iocq_phase<<16)|(status<<17);
    return board.ports.disk_rw(StockDiskRead,5,1,disk_page);
}
static unsigned commands_ended, half_commands, commands_failed, last_is_stuck;
/* The other processor serves the request in one hold. A command takes 22.5 s,
 * two readings of the waiter. */
static void holder_serves_the_disk(void)
{
    if (commands_ended==Commands && !last_is_stuck) { stock_board_lock_release(&board.lock); return; }
    harness_clock+=112500000;
    if (commands_ended==Commands || ++half_commands%2) return;
    if (disk_command(1,0)!=StockDiskOk) ++commands_failed;
    ++commands_ended;
}
/* The bound is per disk command: a hold of 360 s whose commands all end is
 * waited for, and a holder that stops ending them is still reported. */
static int disk_request(void)
{
    static StockBoardLockWaiter holder;
    outer_nvme_bar=(UINT64)(UINTN)disk_regs;
    onvme_iocq_phase=1; onvme_ready=TRUE; onvme_clock=disk_clock;
    for (last_is_stuck=0;last_is_stuck<2;++last_is_stuck) {
        CHECK(join_two());
        stock_board_lock_draw(&board.lock,&holder,1,0);
        commands_ended=half_commands=0; harness_on_clock=holder_serves_the_disk;
        const char *said=stock_board_take(&board,&vcpu[0]);
        harness_on_clock=0;
        CHECK(commands_ended==Commands && !commands_failed);
        CHECK(last_is_stuck ? (said && !strcmp(said,"BOARD LOCK TIMEOUT")) : !said);
    }
    /* A command the device refused has ended; a lost one has not. */
    CHECK(join_two());
#if STOCK_HOLD_LINES
    stock_hold_disk=0; /* a command is booked as the disk part of the hold */
#endif
    CHECK(disk_command(1,2)==StockDiskError && board.lock.steps==1);
#if STOCK_HOLD_LINES
    CHECK(stock_hold_disk);
#endif
    /* Its line names the vCPU whose exit ran it, once the vCPUs share the board. */
    harness_serial[0]=0; board.smp=&smp;
    CHECK(!stock_disk_report(&board,&vcpu[1]));
    board.smp=0;
    CHECK(!strcmp(harness_serial,"HV:NVME:ERROR:W=0:LBA=0000000000000005:N=0000000000000001:ST=0000000000000002:V=0000000000000001\r\n"));
    CHECK(board.ports.disk_rw(StockDiskHasCache,0,0,0)==StockDiskError && board.lock.steps==1); /* no command */
    CHECK(board.ports.disk_rw(StockDiskSize,0,0,disk_page)==StockDiskOk && board.lock.steps==1); /* nor this */
    /* A flush that ended is a step as well, and a disk part of the hold. */
#if STOCK_HOLD_LINES
    stock_hold_disk=0;
#endif
    onvme_vwc=TRUE;
    { volatile UINT32 *cq=(volatile UINT32 *)(onvme_iocq+onvme_iocq_head*16); cq[3]=(UINT32)onvme_iocq_phase<<16; }
    CHECK(board.ports.disk_rw(StockDiskFlush,0,0,0)==StockDiskOk && board.lock.steps==2);
#if STOCK_HOLD_LINES
    CHECK(stock_hold_disk);
#endif
    /* Before that, as for a probe read, no vCPU is named and none is read. */
    CHECK(disk_command(1,2)==StockDiskError && board.lock.steps==3);
    harness_serial[0]=0;
    CHECK(!stock_disk_report(&board,0));
    CHECK(!strcmp(harness_serial,"HV:NVME:ERROR:W=0:LBA=0000000000000005:N=0000000000000001:ST=0000000000000002\r\n"));
    CHECK(disk_command(0,0)==StockDiskLost && board.lock.steps==3);
    return 0;
}
#endif

int main(void)
{
    CHECK(!numbering());
    CHECK(!apic_row());
    CHECK(!tables());
    CHECK(!ap_vmcb());
    CHECK(!lock_bound());
#ifdef HV_OUTER_NVME
    CHECK(!disk_request()); /* last: a lost command stays lost */
#endif
    printf("stock board join: PASS (numbering without gaps, 254 and no more, another APIC mode or base refused, tables of two vCPUs, a number beyond the count refused, the second vCPU's VMCB through the gates, another nested root refused; %u KiB of tables)\n",
           (unsigned)(sizeof smp/1024));
    return 0;
}
