/** @file What the first processor does after the run when the guest asked for
 * a reset or a power-off: the same to the machine, through its own firmware.
 *
 * A guest reset is a machine reset. The guest is not started again inside the
 * running board: its memory, nested tables and devices would all have to be put
 * back, and a missed piece would carry one guest life into the next.
 *
 * Included by l1_handoff.c only, with HV_GUEST_RESET = 1 (hv_config.h). The
 * includer provides the UEFI types, stock_uart(), stock_uart_hex(), fail(),
 * COM1, the disk backend, stock_board, stock_vcpu0, stock_disk_report() and
 * run_standalone_l2(). Host test: lab/tests/stock_machine_end_test.c.
 *
 * "p. N" is a physical page of the UEFI specification, release 2.11. */
#ifndef HV_STOCK_MACHINE_END_H
#define HV_STOCK_MACHINE_END_H
#include "hv_config.h"

static BOOLEAN stock_same_text(const char *a, const char *b)
{
    while (*a && *a==*b) { ++a; ++b; }
    return *a==*b;
}

/** The HOW field of the reset line for a stop of the board; NULL when the stop
 * is no request for a reset. A triple fault is one with HV_TRIPLE_FAULT_RESET
 * only (hv_config.h). */
static const char *stock_reset_how(const char *stop)
{
    static const char *const ways[][2]={
        {"GUEST RESET CF9","CF9"}, {"GUEST RESET KBC","KBC"}, {"GUEST RESET PORT92","PORT92"},
#if HV_TRIPLE_FAULT_RESET
        {"GUEST SHUTDOWN","SHUTDOWN"}, {"GUEST TRIPLE FAULT","SHUTDOWN"},
#endif
    };
    for (UINTN i=0;i<sizeof(ways)/sizeof(ways[0]);++i)
        if (stock_same_text(stop,ways[i][0])) return ways[i][1];
    return NULL;
}

/* EFI_GLOBAL_VARIABLE, the vendor of the boot manager's variables. */
#define STOCK_EFI_GLOBAL_VARIABLE {0x8BE4DF61,0x93CA,0x11d2,{0xAA,0x0D,0x00,0xE0,0x98,0x03,0x2B,0x8C}}

/** Read a boot manager variable that is one UINT16 (pp. 163, 165).
 * @return FALSE when it is missing or has another size. */
static BOOLEAN stock_boot_variable(EFI_RUNTIME_SERVICES *rs, CHAR16 *name, EFI_GUID *global, UINT16 *value)
{
    UINTN bytes=sizeof(*value);
    return rs->GetVariable(name,global,NULL,&bytes,value)==EFI_SUCCESS && bytes==sizeof(*value);
}

/** Have the next start of the machine take the boot option of this one. A board
 * that was started through BootNext or a one-time menu would otherwise come
 * back as the disk's own system, without the hypervisor. BootNext holds for one
 * start and may be set after ExitBootServices (pp. 163, 165, 305). It is written
 * only when it differs, and read back; no other variable is written.
 * @return NULL, or the stop that takes the place of the reset. */
static const char *stock_boot_again(EFI_RUNTIME_SERVICES *rs)
{
    EFI_GUID global=STOCK_EFI_GLOBAL_VARIABLE;
    UINT16 current=0, next=0;
    if (!stock_boot_variable(rs,L"BootCurrent",&global,&current)) return "RESET BOOTCURRENT";
    if (stock_boot_variable(rs,L"BootNext",&global,&next) && next==current) return NULL;
    /* The status is not asked: what the variable holds afterwards decides. */
    (void)rs->SetVariable(L"BootNext",&global,
        EFI_VARIABLE_NON_VOLATILE|EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_RUNTIME_ACCESS,sizeof(current),&current);
    if (stock_boot_variable(rs,L"BootNext",&global,&next) && next==current) return NULL;
    return "RESET BOOTNEXT";
}

/** The processor state a runtime service may expect (p. 113): x87 control word
 * 037Fh, MXCSR 1F80h, CR0.EM and CR0.TS clear. The other conditions hold: L1
 * never replaced the firmware's identity map, its selectors are flat, its stack
 * has 16 KiB, and interrupts may be off. */
static void stock_runtime_ready(void)
{
    /* FXRSTOR image: FCW in bytes 1:0, MXCSR in bytes 1Bh:18h (AMD APM vol. 2,
     * 24593 Rev. 3.46, physical pp. 825-827). */
    __declspec(align(16)) static UINT32 image[128];
    image[0]=0x037f; image[6]=0x1f80;
    __writecr0(__readcr0()&~(UINT64)0xc);
    _fxrstor(image);
}

/** Carry out the reset or the power-off the guest asked for: the drive first,
 * then the next start's boot option, then the line, then the machine.
 *   HV:STOCK:FIRMWARE:<the board's stop>    before the first runtime service: a
 *                                           fault inside one prints nothing
 *   HV:STOCK:RESET:HOW=<CF9|KBC|PORT92|SHUTDOWN>
 *   HV:STOCK:POWEROFF
 * Call once, on the first processor, after run_standalone_l2() returned.
 * @param rs     the machine's runtime services, never relocated.
 * @param stop   the board's stop.
 * @param silent processors that did not park. One of them may still hold a disk
 *               command, so nothing is reset.
 * @return the stop to print when the machine is not reset: `stop` itself, or
 *         the step that failed. Does not return otherwise; a ResetSystem that
 *         comes back is HV:STOCK:FAIL:MACHINE RESET. */
static const char *stock_machine_end(EFI_RUNTIME_SERVICES *rs, const char *stop, UINT32 silent)
{
    const char *how=stock_reset_how(stop);
    const BOOLEAN off=stock_same_text(stop,"GUEST POWEROFF");
    if ((!how && !off) || silent) return stop;
    const char *disk=onvme_shutdown();
    /* Prints a slow, a failed or a lost flush. Each guest command was reported
     * in its own exit, so what is new here is the flush above, which this
     * processor sent. */
    const char *lost=stock_disk_report(&stock_board,&stock_vcpu0);
    if (lost) return lost;
    if (disk) return disk;
    stock_runtime_ready();
    stock_uart("HV:STOCK:FIRMWARE:"); stock_uart(stop); stock_uart("\r\n");
    if (how) {
        const char *boot=stock_boot_again(rs);
        if (boot) return boot;
        stock_uart("HV:STOCK:RESET:HOW="); stock_uart(how); stock_uart("\r\n");
    } else stock_uart("HV:STOCK:POWEROFF\r\n");
    /* Transmitter empty: the reset would cut the end of the line. */
    for (unsigned n=0;n<1000000 && !(__inbyte(COM1+5)&0x40);++n) _mm_pause();
    /* Cold: the board's memory and devices keep nothing (p. 324). */
    rs->ResetSystem(off?EfiResetShutdown:EfiResetCold,EFI_SUCCESS,0,NULL);
    fail("MACHINE RESET");
}

/** The machine's runtime services, from stock_machine_keep(). */
static EFI_RUNTIME_SERVICES *stock_machine_runtime;
/** Keep the runtime services for the end of the run, and print the boot option
 * of this start. Call once, before ExitBootServices, while the system table may
 * still be read.
 *   HV:STOCK:BOOTCURRENT=<16 hexadecimal digits, or NONE>
 * NONE: the firmware did not set it, as for its recovery options (p. 165). The
 * run goes on, and a reset by the guest will end as RESET BOOTCURRENT. */
static void stock_machine_keep(EFI_RUNTIME_SERVICES *rs)
{
    EFI_GUID global=STOCK_EFI_GLOBAL_VARIABLE;
    UINT16 current=0;
    stock_machine_runtime=rs;
    stock_uart("HV:STOCK:BOOTCURRENT=");
    if (stock_boot_variable(rs,L"BootCurrent",&global,&current)) stock_uart_hex(current);
    else stock_uart("NONE");
    stock_uart("\r\n");
}

/** Run the board, then carry out what its stop asks of the machine.
 * @return the stop to print; does not return when the machine is reset. */
static const char *stock_run_to_the_end(void *reservation)
{
    const char *stop=run_standalone_l2(reservation);
#if HV_STOCK_SMP >= 2
    return stock_machine_end(stock_machine_runtime,stop,stock_board.stop.silent);
#else
    return stock_machine_end(stock_machine_runtime,stop,0);
#endif
}
#endif
