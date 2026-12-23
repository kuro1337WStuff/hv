/* Host check of the cold values of everything the vCPU split moved.
 *
 * The code that constructs the records is new, so nothing but a test shows
 * what they hold before the first entry. This test compares every cold byte
 * with what the objects held before they became members of a record. Plain
 * numbers are written out here (FFFFFFFFh, the three xAPIC words, zero, and
 * the PCIEXBAR and HPET words). The other expected values come from the
 * headers that own them: STOCK_XAPIC_COLD (stock_xapic.h), Q35_PCI_COLD
 * (q35_pci_windows.h), STOCK_HPET_COLD (stock_hpet.h), stock_event_init
 * and stock_event_enter (stock_event.h) and STOCK_POLICY_VECTOR0-4
 * (stock_exit_policy.h). The objects, by the name each had before it became
 * a member, and their cold values:
 *
 *   object                                 cold value
 *   stock_msr_bank (static)                all zero, the TSC bias slot included
 *   stock_inject_vec (static)              FFFFFFFFh
 *   stock_npf_retry (static)               all zero
 *   last_ep, rep (stock_page_exit)         0
 *   stock_mmio_stage, _va, _wgpa           0
 *   stock_port_refusal                     null
 *   stock_fw_cfg_refuse_stage, _last_gpa,
 *   _expected                              0
 *   stock_lazy_* (six words)               0
 *   stock_exit_profile, per-vCPU part      all zero
 *   board.apic (STOCK_XAPIC_COLD)          svr FFh, the six local vectors 10000h, dfr FFFFFFFFh, rest zero
 *   events (stock_event_init)              features, rest zero
 *   policy (stock_policy_vectors)          the five policy rows and vector 5
 *   run (cleared with __stosb)             all zero
 *   board (STOCK_PEI_COLD, then the hooks) ram, PCIEXBAR B0000000h, HPET capabilities, clock and serial hooks
 *   ctx.rtc_next_ns                        0
 *   marks (cleared with __stosb)           all zero
 *   clock epoch = floor, cpu's reading     one read of the reference counter
 *   stock_fw_cfg_alt_write                 stock_dxe_ram_write_at
 *
 * The records are filled with A5h before they are constructed, so a member
 * the constructors forget does not pass by having been zero already. The
 * event state and the intercept vectors get their cold values inside the
 * run loop; they are read at the first entry, through the scripted
 * processor of stock_vcpu_harness.h. For that run the vCPU is given a VMCB
 * that is not a page of the control arena; the arena's first page, poisoned,
 * must stay as it was.
 *
 * Needs the staged build inputs (see the harness). From the checkout root:
 * cl /nologo /std:c11 /O2 /W4 /WX /TC /Ibuild\tools\edk2\MdePkg\Include
 *    /Ibuild\tools\edk2\MdePkg\Include\X64 /Ibuild\stock-uefi-debug
 *    lab\tests\stock_vcpu_cold_test.c
 * Add /DHV_BUILD_DEBUG=0 for the record shapes of the release image.
 */
#include "stock_vcpu_harness.h"

#define CHECK(e) do { if (!(e)) { fprintf(stderr,"line %d: %s\n",__LINE__,#e); return 1; } } while (0)

static _Alignas(4096) UINT8 arena_bytes[(size_t)W01Flash*W01Page];
static StockArena *const arena=(StockArena *)arena_bytes; /* the control arena */
static _Alignas(4096) UINT8 vmcb[EFI_PAGE_SIZE]; /* VMCB of the run: no arena page */
static StockBoard board;
static StockCpu cpu;
static StockVcpu vcpu;
static StockVcpu at_entry;   /* the vCPU record as the first entry found it */
static StockBoard board_at_entry;
static unsigned entries_seen;
static void first_entry(unsigned entry)
{
    if (!entry) { at_entry=vcpu; board_at_entry=board; }
    ++entries_seen;
}
static int zero(const void *p, size_t bytes)
{
    for (size_t i=0;i<bytes;++i) if (((const UINT8 *)p)[i]) return 0;
    return 1;
}

int main(void)
{
    CHECK(!harness_arena_cold(vmcb,arena));

    /* The constructors, on storage that is not zero. */
    memset(&vcpu,0xa5,sizeof vcpu); memset(&cpu,0xa5,sizeof cpu); memset(&board,0xa5,sizeof board);
    stock_fw_cfg_alt_write=0;
    stock_cpu_bind_first(&cpu,arena,HarnessXstateBytes,harness_xcr0);
    stock_vcpu_cold_first(&vcpu,arena);
    const UINT64 clock_before=harness_clock;
    CHECK(!stock_acpi_blob_len && !stock_acpi_dir_len);
    CHECK(!stock_board_cold(&board,arena,HARNESS_FEATURES,HarnessVector5,1,harness_records,&cpu.clock));
    CHECK(stock_acpi_blob_len==716u && stock_acpi_dir_len==196u); /* built before the first entry */

    /* vCPU record: every byte, against a record built from the numbers above. */
    { StockVcpu want; memset(&want,0,sizeof want);
      want.vmcb=arena_bytes; want.frame=(UINT64 *)(arena_bytes+6*4096);
      want.inject_vec=0xffffffffu;
      want.apic.svr=0xff; want.apic.lvt=0x10000; want.apic.dfr=0xffffffffu;
      want.apic.lvt0=want.apic.lvt1=0x10000; want.apic.lvlt[3]=want.apic.lvlt[4]=want.apic.lvlt[7]=0x10000;
      CHECK(!memcmp(&vcpu,&want,sizeof want)); }
    CHECK(zero(&vcpu.msr,sizeof vcpu.msr) && vcpu.msr.slot[StockMsrSlotTscBias]==0 && vcpu.msr.slot[StockMsrSlotTscAux]==0);
    CHECK(zero(&vcpu.npf_retry,sizeof vcpu.npf_retry) && !vcpu.npf_retry.pending);
    CHECK(zero(&vcpu.run,sizeof vcpu.run));
    CHECK(vcpu.inject_vec==0xffffffffu);
    CHECK(vcpu.last_ep==0 && vcpu.rep==0);
    CHECK(zero(&vcpu.mmio,sizeof vcpu.mmio));
    CHECK(zero(&vcpu.port,sizeof vcpu.port) && !vcpu.port.refusal);
    CHECK(zero(&vcpu.lazy,sizeof vcpu.lazy));
#if HV_WITH_EXIT_PROFILE
    CHECK(zero(&vcpu.xprof,sizeof vcpu.xprof));
#endif
    { static const StockXapic base_cold=STOCK_XAPIC_COLD; /* the initialiser of stock_xapic.h */
      CHECK(!memcmp(&vcpu.apic,&base_cold,sizeof base_cold)); }

    /* Board record: every byte. */
    { static const Q35PciConfig pci=Q35_PCI_COLD; static const StockHpet hpet=STOCK_HPET_COLD;
      StockBoard want; memset(&want,0,sizeof want);
      want.ports.ram=&stock_ram; want.ports.pci=pci; want.ports.hpet=hpet;
      want.ports.vcpus=1; want.ports.rtc_edge_ns=1000000000; /* the clock's first update, one second after the start */
      CHECK(pci.pciexbar_low==0xb0000000u && hpet.general_caps==0x8086a201u && hpet.timer_cfg[2]==0x80000000u);
      memcpy(&want.ports.pci,&pci,sizeof pci); memcpy(&want.ports.hpet,&hpet,sizeof hpet);
      want.ports.elapsed_ns=stock_elapsed_ns; want.ports.clock_context=&board; want.ports.serial_tx=stock_uart_tx;
      want.arena=arena; want.features=HARNESS_FEATURES; want.vector5=HarnessVector5;
      want.clock.epoch=want.clock.floor=clock_before+7; /* one read of the counter */
      want.router.count=1; want.router.vcpu=harness_records;
      CHECK(!memcmp(&board,&want,sizeof want)); }
    CHECK(board.rtc_next_ns==0 && board.sec_ip==0 && board.pei_fault==0 && board.clock.epoch==board.clock.floor);
    CHECK(cpu.clock.last_raw==board.clock.epoch);
    CHECK(harness_clock==clock_before+7);
    CHECK(board.ports.elapsed_ns(board.ports.clock_context)==0); /* the board's time starts at zero */
#if HV_DBG_CPU
    CHECK(zero(&board.marks,sizeof board.marks) && zero(&board.msr_refused,sizeof board.msr_refused));
#endif
    CHECK(stock_fw_cfg_alt_write==stock_dxe_ram_write_at);

    /* Event state and intercept vectors: at the first entry of the loop. */
    vcpu.vmcb=vmcb; /* from here on the VMCB and the arena base differ */
    UINT8 vmcb_cold[4096]; memcpy(vmcb_cold,vmcb,sizeof vmcb_cold);
    harness_on_entry=first_entry;
    const char *stop=harness_run(&board,&cpu,&vcpu,0,0);
    CHECK(stop && !strcmp(stop,"INVALID VMCB") && entries_seen==1);
    { /* what stock_event_init gives ... */
      StockEvents want; memset(&want,0xa5,sizeof want); stock_event_init(&want,HARNESS_FEATURES);
      StockEvents init; memset(&init,0,sizeof init); init.features=HARNESS_FEATURES;
      CHECK(!memcmp(&want,&init,sizeof init));
      /* ... and the first stock_event_enter on the cold VMCB and the cold local APIC after it */
      StockXapic apic; memset(&apic,0,sizeof apic); apic.svr=0xff; apic.lvt=0x10000; apic.dfr=0xffffffffu;
      apic.lvt0=apic.lvt1=0x10000; apic.lvlt[3]=apic.lvlt[4]=apic.lvlt[7]=0x10000;
      CHECK(!stock_event_enter(&want,vmcb_cold,&apic));
      CHECK(!memcmp(&at_entry.events,&want,sizeof want));
      CHECK(!memcmp(&at_entry.apic,&apic,sizeof apic)); }
    CHECK(at_entry.policy[0]==STOCK_POLICY_VECTOR0 && at_entry.policy[1]==STOCK_POLICY_VECTOR1 &&
          at_entry.policy[2]==STOCK_POLICY_VECTOR2 && at_entry.policy[3]==STOCK_POLICY_VECTOR3 &&
          at_entry.policy[4]==STOCK_POLICY_VECTOR4 && at_entry.policy[5]==HarnessVector5);
    /* nothing else of the vCPU moved between the constructor and the first entry */
    CHECK(at_entry.vmcb==vmcb && at_entry.inject_vec==0xffffffffu && zero(&at_entry.msr,sizeof at_entry.msr) &&
          zero(&at_entry.npf_retry,sizeof at_entry.npf_retry) && zero(&at_entry.run,sizeof at_entry.run));
    CHECK(!at_entry.last_ep && !at_entry.rep && zero(&at_entry.mmio,sizeof at_entry.mmio) &&
          zero(&at_entry.port,sizeof at_entry.port) && zero(&at_entry.lazy,sizeof at_entry.lazy));
#if HV_WITH_EXIT_PROFILE
    /* the hook before the first entry has started the timeline; no exit is counted yet */
    CHECK(zero(&at_entry.xprof.live,sizeof at_entry.xprof.live) && zero(&at_entry.xprof.base,sizeof at_entry.xprof.base) &&
          at_entry.xprof.started && at_entry.xprof.ref_now==&board.clock.floor);
#endif
    /* nor of the board: the loop constructs nothing of it */
    CHECK(!memcmp(&board_at_entry.ports,&board.ports,sizeof board.ports) && board_at_entry.rtc_next_ns==0 &&
          board_at_entry.clock.epoch==clock_before+7 && board_at_entry.clock.floor==clock_before+7);
    /* the four pointers the entry stub received */
    CHECK(harness_seen.vmcb_pa==(UINTN)vmcb && harness_seen.frame==(UINT64 *)(arena_bytes+6*4096) &&
          harness_seen.ext_host_pa==(UINTN)arena+4*4096 && (UINT8 *)harness_seen.banks==w01_page(arena,StockHostX));
    CHECK(harness_poison_kept(arena));

    /* The vCPU count reaches the ACPI tables: a count stored after they were
     * built would leave the tables of one vCPU. */
    { static StockBoard second;
      CHECK(!stock_acpi_build(2));
      const UINT32 two=stock_acpi_blob_len;
      CHECK(two!=716u);
      memset(harness_records,0xa5,sizeof harness_records);
      CHECK(!stock_board_cold(&second,arena,HARNESS_FEATURES,HarnessVector5,2,harness_records,&cpu.clock));
      CHECK(second.ports.vcpus==2 && stock_acpi_blob_len==two);
      /* The router records of both vCPUs are cleared, and no other. */
      CHECK(second.router.count==2 && zero(harness_records,2*sizeof *harness_records) &&
            *(const UINT8 *)&harness_records[2]==0xa5); }
    puts("stock vcpu cold: PASS (MSR bank with the TSC bias slot, dropped intercept, retry record, local APIC, event state, intercept vectors, run record, repeat detector, MMIO, port, fw_cfg and lazy-owner records, profile timeline, devices, RTC edge, marker log, clock epoch: the cold values the objects had before the move, on storage that held A5h)");
    return 0;
}
