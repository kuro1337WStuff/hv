/** @file What the exit owners record about their last call, one set per vCPU.
 *
 * Diagnostics only: no owner decides anything from what an earlier call left
 * here. A stop line of the same vCPU prints it, so it belongs to StockVcpu
 * (stock_vcpu.h): shared between vCPUs, one vCPU's stop could print what
 * another one did.
 * Each owner is handed the record it writes. All zero at the cold state.
 *
 * The includer supplies UINT64. */
#ifndef HV_STOCK_LAST_CALL_H
#define HV_STOCK_LAST_CALL_H

/** The last stock_mmio_mov_exit() call of one vCPU (stock_mmio_exit.h). The
 * call resets the three members at its start; the NESTED PAGE FAULT stop
 * prints them as MST, MVA and MWG (stock_uefi.h). */
typedef struct {
    /** How far the call got. 0: an entry precondition refused it (among them
     * stock_completing_long_mode: VM, CPL above 0; a valid EXITINTINFO; no
     * decode assists). 1: not a final, not-present
     * data fault in a device hole. 2: instruction form refused. 3: operand
     * address formed; a retired access also leaves 3, and one refused because
     * its debug trap meets a queued event. 4: operand misaligned or not
     * mapped by the guest. 5: the operand translates to another address than
     * EXITINFO2. 6: the device refused. */
    unsigned stage;
    /** Guest-virtual operand address (stage 3 and later) and its
     * guest-physical translation (stages 5, 6 and a retired access); else 0. */
    UINT64 va, wgpa;
} StockMmioLast;

/** The last fw_cfg string transfer of one vCPU (stock_fw_cfg_ins.h). The
 * `HV:IOFAIL` stop line prints the three members (stock_uefi.h). */
typedef struct {
    /** Where the last call refused: 1 preconditions or form, 2 next RIP,
     * 3 guest walk, 4 the guest page is not one it may access, 5 the board
     * refused the byte, 6 a debug trap is due and another event is queued
     * (StockInsStageStep); 0 after a byte was moved. */
    unsigned stage;
    /** Guest-physical address the last element resolved to. */
    UINT64 gpa;
    /** EXITINFO1 the last REP OUTSB call compared with. */
    UINT64 expected;
} StockFwCfgLast;

/** The last stock_port_exit() call of one vCPU (stock_port_exit.h). The
 * `HV:IOFAIL` stop line of the same exit prints it (stock_uefi.h). */
typedef struct {
    /** Name of the most recent refusal (static string), NULL after a
     * serviced access. */
    const char *refusal;
    /** The fw_cfg string transfers this port owner hands on. */
    StockFwCfgLast fw_cfg;
} StockPortLast;

/** What the lazy page owners record (stock_dxe_admit.h). The stop and the
 * `HV:REPEXE`, `HV:NPT:LOOP`, `HV:NPT:AGAIN:EXEC` and `HV:LAZYFAIL` lines of
 * the same vCPU print it (stock_uefi.h). */
typedef struct {
    /** Leaf found, leaf wanted, page-directory entry and table index of the
     * last stock_lazy_exec_page() call that got as far as the leaf. */
    UINT64 dbg_cur, dbg_new, dbg_pde, dbg_ti;
    /** Page a write owner of this vCPU last made writable. A leaf that
     * stock_lazy_write_page() found absent and filled is not recorded. */
    UINT64 write_last_page;
    /** Why the last stock_lazy_exec_page() call refused; 0 when it did not.
     * 1: not a final, present fetch fault, or processor state outside
     * stock_lazy_long_profile. 2: the page is not low DRAM. 3: no 2 MiB
     * block the owner handles. 4, 5: the block's page table is not one the
     * board owns. 6: the leaf is none of writable+NX, read+execute, absent.
     * The NESTED PAGE FAULT stop prints it as LZ (stock_uefi.h). */
    UINT64 stage;
} StockLazyLast;

#endif
