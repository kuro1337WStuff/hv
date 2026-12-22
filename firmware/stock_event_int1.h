/** @file INT1 (ICEBP, opcode F1h) whose own delivery was interrupted, on
 * the stopped stock BSP: read the two code bytes the guest event layer
 * decides from (stock_event_int1, stock_event.h) and log the decision.
 * AMD APM vol. 2 (24593 r3.46) §4.8.1 (code segments in long mode: the
 * base is ignored in 64-bit mode, used as in legacy mode in compatibility
 * mode), §8.2.2, §15.7.2, §15.12.2. The including file provides stock_ram,
 * stock_uart and stock_uart_hex. Reads guest memory, never writes it.
 */
#ifndef HV_STOCK_EVENT_INT1_H
#define HV_STOCK_EVENT_INT1_H
#include "stock_data_walk.h"
#include "stock_event.h"

/** Decisions logged per run; later ones are silent. */
enum { StockInt1LogLimit=8 };

/** Read the code byte at CS:`rip` of the stopped guest.
 *
 * Long mode with paging only (EFER.LMA, CR0.PG and CR0.PE). The linear
 * address is `rip` in 64-bit mode, where the CS base is ignored, and the
 * low 32 bits of CS.base + `rip` in compatibility mode. It is translated
 * through the guest's own tables by the bounded software walk
 * (stock_data_walk, a read) and must resolve to ordinary DRAM
 * (q35_low_ram_span). Supervisor/user and execute rights are not checked:
 * the byte is evidence about an instruction the guest already fetched, not
 * an access made for the guest. No accessed bit is set.
 * @return TRUE with *byte set; FALSE, *byte unchanged, when the mode, the
 *         walk or the DRAM check refuses. */
static BOOLEAN stock_code_byte(UINT8 *vmcb, StockArena *arena, UINT64 rip, UINT8 *byte)
{
    StockDataWalk walk;
    UINT64 pa;
    if ((FIELD(UINT64,Cr0)&0x80000001ull)!=0x80000001ull || !(FIELD(UINT64,GuestEfer)&(1u<<10))) return FALSE;
    UINT64 va=(FIELD(UINT16,Cs+2)&0x200) ? rip : (UINT32)(FIELD(UINT64,Cs+8)+rip);
    if (!stock_data_walk(vmcb,arena,va,FALSE,&walk) || !q35_low_ram_span(&stock_ram,walk.gpa,1,&pa)) return FALSE;
    *byte=*(volatile UINT8 *)(UINTN)pa;
    return TRUE;
}

/** Settle an interrupted INT1 delivery. Call once right after
 * stock_event_exited() and before stock_event_trace_exit() and the exit
 * dispatch; guest RIP must still be the one the #VMEXIT saved.
 *
 * When stock_event_int1_due(), reads the bytes at RIP - 1 and RIP and
 * hands them to stock_event_int1(), which alone changes the event state.
 * A byte that cannot be read is not a stop and not a dropped event: the
 * #DB stays queued for re-injection, which is what the layer did before it
 * looked at the bytes. With HV_DBG_EVENT, the first StockInt1LogLimit
 * decisions of a run are logged on COM1:
 *   HV:EVT:INT1:<REEXEC|RETIRED|AMBIGUOUS|NEITHER|UNREAD>:RIP=<saved RIP>
 *       :PREV=<byte at RIP - 1>:AT=<byte at RIP>
 * (both bytes print as zero for UNREAD). Only REEXEC drops the queued #DB.
 * @return the StockInt1 verdict; StockInt1None when nothing was due, with
 *         nothing read or logged. */
static int stock_event_int1_exit(StockEvents *e, UINT8 *vmcb, StockArena *arena)
{
#if HV_DBG_EVENT
    static const char *const word[]={"","REEXEC","RETIRED","AMBIGUOUS","NEITHER","UNREAD"};
#endif
    if (!stock_event_int1_due(e)) return StockInt1None;
    const UINT64 rip=FIELD(UINT64,Rip);
    UINT8 before=0, at=0;
    const BOOLEAN readable=stock_code_byte(vmcb,arena,rip-1,&before) && stock_code_byte(vmcb,arena,rip,&at);
    HV_LOG_EVENT( if (!readable) before=at=0; );
    const int verdict=stock_event_int1(e,readable,before,at);
    HV_LOG_EVENT( if (e->int1_exits<=StockInt1LogLimit) {
        stock_uart("HV:EVT:INT1:"); stock_uart(word[verdict]);
        stock_uart(":RIP="); stock_uart_hex(rip);
        stock_uart(":PREV="); stock_uart_hex(before);
        stock_uart(":AT="); stock_uart_hex(at); stock_uart("\r\n");
    } );
    return verdict;
}
#endif
