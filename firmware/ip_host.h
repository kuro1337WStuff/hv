/** @file The in-place hypervisor itself: its memory, what it does before the first
 * VMRUN, and its exits. Included by ip_loader.c only.
 *
 * One image, two lives. The loader runs in the image as the firmware loaded it; the
 * hypervisor runs in a copy of it (ip_image.h) with tables of its own. Each has its own
 * static variables: what the loader sets after the copy the hypervisor does not see. So
 * everything both need is in IpHv, which lies in the block and not in the image, and no
 * static variable may hold an address inside the image.
 *
 * Page numbers are physical pages of AMD APM vol. 2, 24593 Rev. 3.46.
 *
 * Lines of the hypervisor:
 *   HV:IP:HOST   its tables are loaded. WRITEGP, READGP: did a write of MTRRcap and a
 *                read of the GHCB register fault, as the manual says? Each 1 is a way
 *                through its own #GP gate and back, with GIF = 0
 *   HV:STOCK:RUN the run loop begins: once in a boot, before any receipt of the wire. The
 *                bench tools count boots by it
 *   HV:IP:MSRNEW the guest is about to write an MSR that ip_msr.h does not list and the
 *                permission map does not cover. The processor answers it, with #GP or not.
 *                The first 32 on all processors together, then each whose number N is a
 *                power of two
 *   HV:IP:MSRGP  an MSR access of the guest ended in #GP. The same, but counted on each
 *                processor by itself
 *   HV:IP:EXITS  the number of exits is a power of two, from 4096 on: where the guest is
 *   HV:IP:EXIT, HV:IP:KERNEL
 *   HV:IP:APICBASE, HV:IP:MICROCODE, HV:IP:P0, HV:IP:SKINIT, HV:IP:MTRROFF,
 *   HV:IP:STARTUP:TO:RUNNING, HV:IP:STARTUP:WITHOUT:INIT, HV:IP:MESSAGE:NOBODY
 *                what the guest did there; the first 32 of them together on each processor.
 *                MTRROFF: it cleared MTRRdefType.E, which is held back (ip_msr.h). The last
 *                three: a STARTUP to a processor in the guest, not the first one since its
 *                start; one that was not sent; a message to an ID the MADT does not have
 *   HV:IP:APICPAGE:SHUT=<reason>, HV:IP:APICPAGE:OPEN
 *                the guest never gets to write the xAPIC page itself (ip_acpi_later()); it
 *                does from here on, until a processor leaves (ip_smp_page())
 *   HV:IP:JOIN   another processor is about to enter the guest; START counts its starts
 *   HV:IP:LEAVE  it has taken an INIT, with three registers of its APIC as that left them.
 *                CLOSED: from there until the guest cannot write the xAPIC page. DARK: the
 *                longest stretch with GIF = 0 on any processor so far that ended while it
 *                could. Both in units of 100 ns: a STARTUP that comes sooner behind its INIT
 *                than the two together can be lost.
 *                JOIN and LEAVE for the first IpStartsTold starts of each processor
 *   HV:IP:RERUN  an exit has interrupted the delivery of INT n, INT3, INTO or INT1, and the
 *                instruction at RIP runs again (ip_event.h); the first IpRerunsTold of all
 *                processors together. A processor that leaves RIP behind the instruction
 *                loses the event there, and nothing but this line would show it
 *   HV:IP:SITE:ARM, HV:IP:SITE:DISARM, HV:IP:SITE:DOWN, HV:IP:SITE:PAUSED, HV:IP:SITE:AGAIN,
 *   HV:IP:SITE:WAITS
 *                an order has armed or taken down a hidden breakpoint (ip_orders.h, ip_order.h); it
 *                was taken down without one, WHY says for what (IpDebugDown); its hits made no
 *                progress; an order has set it again (ip_debug_rearm()); the guest has enabled all four
 *                of its own, so on this processor a site has no register until it gives one up
 *                (ip_debug.h). WAITS counts with the 32 lines of ip_tell()
 *   HV:IP:WATCH:ON, HV:IP:WATCH:OFF=<why>
 *                a process is watched from here on (ip_view.h), or no longer: by ORDER, with the
 *                SESSION, or because others wrote too often to the frame of its top table (OUTSIDE).
 *                PROCESS and SECOND are its top tables, PAGES the tables that all watches have taken.
 *                The first 32, then each whose number N is a power of two, and every end that is not
 *                by ORDER
 *   HV:IP:TRACK:ON, HV:IP:TRACK:OFF=<why>
 *                pages that are written and then run are copied from here on, or no longer: ip_tracking.h
 *   HV:IP:TRAP:ARM, HV:IP:TRAP:DISARM, HV:IP:TRAP:AGAIN, HV:IP:TRAP:PAUSED
 *                an order has armed a site of a page trap, taken one down, or set those of a paused page
 *                again; or the hypervisor has paused a page, and WHY says for what: a processor came to its
 *                pages with sites too often, a hit made no progress, or frame 0 ran: ip_trapping.h
 *   HV:IP:TRAP:PARTS=, HV:IP:TRAP:STORED=
 *                only with HV_TRAP_PARTS: the ticks of each part of a trap's exits, nine lines for the order
 *                `traps`, and one with the entries stored for them: ip_trap_parts.h
 *   HV:IP:SESSION:ON, HV:IP:SESSION:OFF=<why>
 *                the PC has begun a session by the serial port (ip_order.h), and it is over. The
 *                number is that of the knock; the first 32, then each power of two. OFF alone:
 *                nobody said Hello behind it. LISTENED counts the exits that listening has cost
 *                since the start. SILENT=1: it ends here, by order
 *   HV:IP:PACKETS:KEY
 *                the PC has the key of ip_link.h, before the guest runs: the UDP ports of the
 *                hypervisor and of the PC. Without it the stops are LINK NO RANDOM, LINK NO PC
 *                and LINK KEY HELD
 *   HV:IP:IOMMU:...
 *                the hypervisor's own IOMMU: ip_iommu_host.h
 *   HV:IP:STARTUP:AGAIN, HV:IP:STRAY, HV:IP:INIT:FIRST, HV:IP:NOANSWER
 *                a STARTUP was sent a second time; a processor arrived that nobody has
 *                started, and halts; an INIT for processor 0, which resets the machine;
 *                the processor that a wait of ip_processors.h ended for
 *   HV:IP:STOP=<name>, HV:IP:ON with several processors: which one, HV:IP:AT and
 *   HV:IP:REGS, HV:STOCK:STOP:<name>. AT ends in BYTES, the bytes at RIP, if the last exit
 *                was a page fault of a data access
 *   HV:IP:RESET=<way>
 *                the next moment the machine is to be reset: FADT, CF9 (ip_reset.h) or
 *                SHUTDOWN. A second one says that the way before did not work
 * A line that ends in :CUT was given up for an INIT, and one can be missing for the same reason
 * (ip_in_haste()). HV:STOCK:STOP is the line on which the bench tools end a run. No stop line is
 * ever cut or left out. A minute later the hypervisor resets the machine. If the output itself
 * faults, it can say nothing and resets the machine at once (IpFault()). */
#ifndef HV_IP_HOST_H
#define HV_IP_HOST_H
#include "ip_acpi.h"
#include "ip_admit.h"
#include "ip_call.h"
#include "ip_clock.h"
#include "ip_debug.h"
#include "ip_entry.h"
#include "ip_event.h"
#include "ip_exit.h"
#include "ip_gate.h"
#include "ip_log.h"
#include "ip_map.h"
#include "ip_msr.h"
#include "ip_pci_hide.h"
#include "ip_pci_way.h"
#include "ip_port.h"
#include "ip_reset.h"
#include "ip_smp.h"
#include "ip_tables.h"
#include "ip_walk.h"
#include "ip_apic_store.h"
#include "stock_hypercall.h"
#if HV_IP_SCREEN
#include "ip_screen.h"
#endif
#if HV_IP_IOMMU
static void ip_out(const char *text);
static void ip_field(const char *name, uint64_t value);
#if HV_UNIT_PORT
static int ip_gets_line(uint32_t n);
/** Say and count what the unit's log has. @param c this processor. */
#define IP_UNIT_EVENTS(c) ip_unit_events(&ip_hv->unit, &ip_hv->clock, (long)(c)->index + 1)
#else
#define IP_UNIT_EVENTS(c) ip_unit_events(&ip_hv->unit)
#endif
#include "ip_iommu_host.h"
#endif
#if HV_VIEWS
#include "ip_view.h"
#endif
#if HV_TRACKS
#include "hv_sha256.h"
#include "ip_listen.h"
#include "ip_track_map.h"
#if HV_TRAPS
#include "ip_trap_map.h"
#if HV_CALLS
#include "ip_calls.h"
#endif
#endif
#endif
#if HV_COPIES
#include "ip_copy.h"
#endif
#if HV_WIRE
#include "ip_orders.h"
#endif
#if HV_ORDERS
#include "ip_order.h"
#include "ip_outside.h"
#endif
#if HV_TRAP_PARTS
#include "ip_trap_parts.h"
#endif
#if HV_IP_PACKETS
#include "ip_random.h"
#if HV_IP_PACKETS == 1
#include "ip_net_82574.h"
#else
#include "ip_net_guest.h"
#endif
static void ip_packets_window(void);
#define IP_LINK_PORT_WINDOW() ip_packets_window()
#include "ip_link_port.h"
#if HV_UNIT_SHOTS
#include "ip_iommu_shots.h"
#endif
#endif
#include "stock_smp_ipi.h" /* stock_smp_vmcb_init_state, stock_smp_vmcb_sipi_state */
#pragma intrinsic(_disable)

enum {
    IpHostStack = 0x8000, IpIstStack = 0x2000,
    IpHostPool = 64,  /**< pages for its own tables. One maps 2 MiB; too few end in HOST MAP POOL */
    IpLineMost = 512, /**< longer than any line of the hypervisor, with its zero */
    IpLinePiece = 8,  /**< characters between two windows: 0.7 ms at 115200 baud */
    IpStartsTold = 8, /**< a guest may restart a processor as often as it likes */
    IpRerunsTold = 8  /**< HV:IP:RERUN lines in one run */
};

/** What each processor has of its own. The members before `gdt` are whole pages. Zeroed
 * by the loader, IP_CPU_BYTES apart. */
typedef struct {
    uint8_t vmcb[0x1000];
    uint8_t save[0x1000];  /**< for VM_HSAVE_PA: the processor's, never touched here */
    uint8_t host[0x1000];  /**< the host's side of VMSAVE */
    uint8_t guard[0x1000]; /**< not mapped: a stack that is too deep ends in #DF. ip_guest_word() */
    uint8_t stack[IpHostStack];
    uint8_t ist[IpIstCount][IpIstStack];
    uint64_t gdt[IpGdtBytes / 8]; /**< its address leads back to this record: ip_cpu() */
    uint8_t tss[(IpTssBytes + 15) & ~15];
    IpBank bank;
    IpStart start;
    IpMsrGuest guest;
    uint64_t exits;
    uint64_t init;         /**< the TSC when `sx` became 1: IpHostInit() */
    uint64_t dark;         /**< with several processors, or HV_ORDERS: the TSC when GIF became 0 */
    volatile uint64_t darkest; /**< ip_dark_end(); the others read it */
#if HV_ORDERS
    IpOutside outside;     /**< for the PC: also what `darkest` leaves out */
#endif
    uint32_t index;        /**< of its IpSmpCpu too; 0 is the one that the loader ran on */
    uint32_t used;         /**< characters in `line` */
    uint32_t vector;       /**< of the guest's STARTUP; written by its sender */
    uint32_t starts;       /**< of this processor; stays at IpStartsTold + 1 */
    volatile uint32_t nmis; /**< taken by ip_nmi_gate */
    volatile uint8_t sx;   /**< a redirected INIT was taken: the processor has to leave */
    uint8_t x2;            /**< its APIC is in x2APIC mode */
    uint8_t ends;          /**< it stops or resets the machine: all its lines go out whole */
    uint32_t refused;      /**< HV:IP:MSRGP, with those without a line */
    uint8_t told;          /**< lines so far that ip_tell() counts */
    uint8_t faults;        /**< of the hypervisor on this processor so far, at most 3 */
#if HV_SITES /* hidden breakpoints: ip_breakpoint.h */
    uint8_t masks;         /**< the processor has DR0-DR3_ADDR_MASK; read when a list is loaded */
    long hit_state;        /**< of `hit`, as ip_debug_whole() has written it */
    IpDebugRecord *hit;    /**< the record of that hit; NULL for none */
    IpDebugCpu debug;
    uint64_t debugctl;     /**< the guest's DebugCtl at the last entry with a held register */
    uint64_t shown;        /**< the page of the guest that `guard` shows, 0 for none */
    long types_of;         /**< 1 + IpHv.types when `types` was read, 0 for never */
    IpMapCpu types;
#endif
#if HV_IP_DELIVERY
    uint32_t back[IpBackCount]; /**< events that ip_resume() has taken back, by IpBack */
#endif
#if HV_IP_DELIVERY || HV_IP_VIEW
    uint64_t armed;        /**< the page of the last IpCallArm, 0 for none */
#endif
#if HV_VIEWS
    IpViewCpu view;
#endif
#if HV_TRACKS
    IpListen listen;       /**< what its VMCB waits for: ip_track_enter() */
    IpTrackCpu track;
#if HV_TRAPS
    IpTrapCpu trap;
#if HV_CALLS
    IpCallCpu calls;
#endif
#if HV_TRAP_PARTS
    IpPartsCpu parts;
#endif
#endif
#endif
    char line[IpLineMost]; /**< goes to the log as a whole, so that no two lines mix */
} IpCpu;
_Static_assert(offsetof(IpCpu, gdt) % 0x1000 == 0 && offsetof(IpCpu, bank) % 16 == 0 && offsetof(IpCpu, stack) % 0x1000 == 0,
               "pages are whole and MOVAPS is aligned");
#define IP_CPU_BYTES ((sizeof(IpCpu) + 0xfff) & ~(size_t)0xfff)
/** Whole pages for the IpSmpCpu of `cpus` processors. */
#define IP_SMP_BYTES(cpus) (((cpus) * sizeof(IpSmpCpu) + 0xfff) & ~(size_t)0xfff)

/** What all processors share. The members before `block` are whole pages. Zeroed by the
 * loader. */
typedef struct {
    uint8_t iopm[IpIopmBytes];
    uint8_t msrpm[StockMsrpmBytes];
#if HV_SITES
    uint8_t msrpm_debug[StockMsrpmBytes]; /**< for a processor that holds a hidden breakpoint */
#endif
    uint64_t idt[512];
    uint8_t ones[0x1000];          /**< what the guest reads in the pages of `hide` */
    uint64_t block, bytes, low;    /**< the hidden block and the hidden page below 1 MiB */
    uint64_t bridge, bridge_bytes; /**< the original's code around MOV CR3 */
    uint64_t first;                /**< the IpCpu of processor 0 */
    IpSmpCpu *smp;                 /**< one for each processor, in the same order */
    uint32_t cpus;                 /**< processors that the MADT enables */
    uint64_t apic;                 /**< with several: the page of the APIC, the same for all */
    IpOthers others;               /**< what the start page gives to IpJoin */
    IpSmpBoard board;
    volatile long log_lock;        /**< for ip_log with the guest's port, and for the wire's session */
    volatile long unlisted;        /**< HV:IP:MSRNEW of all processors, with those without a line */
    volatile long reruns;          /**< HV:IP:RERUN lines so far; ends a little above IpRerunsTold */
    StockNptPool pool;             /**< the hypervisor's own page tables */
    IpMap map;
    uint32_t fn80000001_edx, fn80000008_eax, fn8000001f_ebx;
    IpAdmit admit;
    IpMsrCpu cpu;
    IpClock clock;
    uint16_t reset_port;           /**< of ip_acpi_reset_port(), 0 for none */
    uint8_t reset_value;
    uint8_t left, kernel;          /**< boot services have ended; EFER was written after */
    uint8_t keep;                  /**< the requests of ip_call.h stay open after that */
    uint8_t page_shut;             /**< the guest never writes the xAPIC page itself: ip_acpi_later() */
    IpPciHide hide;                /**< PCI devices that the guest does not find */
    IpPciWay way;                  /**< to the log card, if that is one of them */
#if HV_IP_SCREEN
    IpScreen screen;               /**< with log_lock */
#endif
#if HV_IP_IOMMU
    IpUnit unit;                   /**< one processor at a time: ip_iommu_host.h */
#endif
#if HV_IP_LINK
    IpShutSleep sleep;             /**< ip_shut_host.h */
    uint64_t link_base;            /**< C001_0058h, the same on every processor */
    struct { volatile long memory, port, pm1, base; } wrote; /**< HV:IP:LINK:WROTE by kind, with those without a line */
#endif
#if HV_SITES
    volatile long types;           /**< writes of the guest to registers that decide memory types */
    IpDebugList sites;             /**< hidden breakpoints; changed with the gate of the map closed */
    IpDebugRing hits;
    volatile long site_lines;      /**< of ip_site_line(), with those that were not printed */
#endif
#if HV_VIEWS
    IpView view;                   /**< changed with the gate of the map closed */
    volatile long watch_lines;     /**< of ip_watch(), with those that were not printed */
#endif
#if HV_TRACKS
    IpTrack *track;                /**< in the block; changed with the lock of the map held */
    volatile long track_lines;     /**< of ip_track_line(), with those that were not printed */
#if HV_TRAPS
    volatile long trap_lines;      /**< of ip_trap_line(), with those that were not printed */
#if HV_TRAP_PARTS
    uint32_t parts_asked;          /**< orders that ip_parts_tell() was called for; processor 0 only */
#endif
#if HV_CALLS
    volatile long calls_lines;     /**< of ip_calls_hot(), the same */
#endif
#endif
#endif
#if HV_ORDERS /* ip_serial.h; processor 0 only */
    IpSerialLine line;
    IpSerialList met;
    uint8_t hears;                 /**< processor 0 exits at its interrupts for the port */
    uint32_t window;               /**< of the answer to Hello */
    uint32_t knocks;
    uint64_t look;                 /**< TSC: the next look is due, if nothing moves: ip_serial_due() */
    struct {
        uint64_t listened;         /**< exits that were for nothing but the listening */
        uint64_t looks;            /**< at the port */
        uint64_t busy;             /**< looks left out: another processor was at its line */
        uint64_t gone;             /**< looks at a port that did not answer */
        uint64_t bytes;            /**< that have come */
        uint64_t begun;            /**< C0h among them */
    } heard;                       /**< since the start, for State: why a knock was heard late */
#endif
#if HV_IP_PACKETS
    IpLinkPort packets;            /**< with the key; for the owner of packets_lock */
#if HV_IP_PACKETS == 1
    struct { uint64_t config, registers; } chip; /**< physical addresses, mapped UC by the loader: ip_net_start() */
#endif
    volatile long packets_lock;    /**< 1 + the processor: 0 in a look, or the one that stops the machine */
#if HV_UNIT_SHOTS
    IpShots shots;                 /**< written before the guest runs */
#endif
#endif
#if HV_IP_ORDERS >= 2 /* IpCallPort: two FIFOs of a UART */
    struct { uint8_t in[16], out[16]; uint32_t in_count, out_count, out_next; } port;
#endif
#if HV_WIRE
    IpDebugRecord hand;            /**< the record that IpOrderWords reads; with log_lock */
#endif
    StockHvSession session;
    StockHvStats stats;
} IpHv;
_Static_assert(offsetof(IpHv, block) % 0x1000 == 0, "pages are whole");
#define IP_HV_BYTES ((sizeof(IpHv) + 0xfff) & ~(size_t)0xfff)
#if HV_IP_PACKETS
#if HV_UNIT_SHOTS /* the target page behind the rings, in no map of the port but those of two negatives */
#define IP_NET_BYTES (IP_NET_RING_BYTES + 0x1000)
#define IP_NET_TARGET(hv) ((uint8_t *)IP_NET_RINGS(hv) + IP_NET_RING_BYTES)
#else
#define IP_NET_BYTES IP_NET_RING_BYTES
#endif
#define IP_NET_RING_BYTES ((sizeof(IpNetRings) + 0xfff) & ~(size_t)0xfff)
/** The last part of the stores. */
#define IP_NET_RINGS(hv) ((IpNetRings *)((uint8_t *)(hv)->track + IP_TRACK_BYTES - IP_NET_BYTES))
#if HV_UNIT_PORT
/** What the port's map holds, IpIommuDemand.rings: its rings, but for two negatives. */
#if HV_IP_IOMMU == 9 /* rings-shut */
#define IP_NET_REACH(hv) ((uint64_t)IP_NET_TARGET(hv))
#define IP_NET_REACH_BYTES UINT64_C(0x1000)
#else
#define IP_NET_REACH(hv) ((uint64_t)IP_NET_RINGS(hv))
#define IP_NET_REACH_BYTES ((uint64_t)(HV_IP_IOMMU == 8 ? IP_NET_BYTES : IP_NET_RING_BYTES)) /* 8: port-wide */
#endif
/** The DeviceID that gets this map, from the port's place on the bus. In the negative port-common nobody does. */
#define IP_NET_MAPPED(place) (HV_IP_IOMMU == 11 ? IP_IOMMU_NO_PORT : (uint32_t)(place))
#endif
#else
#define IP_NET_BYTES ((size_t)0)
#endif
#if HV_CALLS
#define IP_CALLS_BYTES ((sizeof(IpCalls) + 0xfff) & ~(size_t)0xfff)
#else
#define IP_CALLS_BYTES ((size_t)0)
#endif
/** What the tracking needs in the block: its record, with the stores of ip_copy.h and ip_calls.h and the rings of the
 * network port behind it, and nested tables beside those of ip_map_pages(). */
#if HV_TRACKS
#define IP_TRACK_OWN ((sizeof(IpTrack) + 0xfff) & ~(size_t)0xfff)
#if HV_COPIES
#define IP_TRACK_BYTES (IP_TRACK_OWN + ((sizeof(IpCopy) + 0xfff) & ~(size_t)0xfff) + IP_CALLS_BYTES + IP_NET_BYTES)
#else
#define IP_TRACK_BYTES (IP_TRACK_OWN + IP_CALLS_BYTES)
#endif
#define IP_TRACK_TABLES ((uint32_t)IpTrackTables)
#else
#define IP_TRACK_BYTES ((size_t)0)
#define IP_TRACK_TABLES 0u
#endif

static IpHv *ip_hv;       /* in the block; set before the copy is made */
static IpLog ip_log;      /* numbers only, so the copy starts with the text so far */
static uint8_t ip_inside; /* the loader's: it is a guest now and has no port */

static IpCpu *ip_cpu_at(const IpHv *hv, uint32_t index) { return (IpCpu *)(hv->first + index * IP_CPU_BYTES); }

/** The record of the processor this runs on, by the GDT it has loaded. NULL in the loader,
 * which runs on the firmware's. */
static IpCpu *ip_cpu(void)
{
    uint8_t gdtr[16];
    if (!ip_hv) return 0;
    _sgdt(gdtr);
    const uint64_t at = ip_le64(gdtr + 2) - offsetof(IpCpu, gdt) - ip_hv->first;
    return at < ip_hv->cpus * IP_CPU_BYTES ? (IpCpu *)(ip_hv->first + at) : 0;
}

/** GIF is about to be 1 again: keep the longest stretch, in ticks, of those that end while the
 * guest can write the xAPIC page. An INIT that it sends then waits so long for its exit. */
static void ip_dark_end(IpCpu *c)
{
    const uint64_t ticks = __rdtsc() - c->dark;
    if (ip_smp_page_open(&ip_hv->board) && ticks > c->darkest) c->darkest = ticks;
#if HV_ORDERS
    ip_outside_held(&c->outside, ticks, ip_vmcb64(c->vmcb, 0x070));
#endif
}
/** ip_window(), measured, and the answer to a processor that waits for it (ip_smp_ask()).
 * With several processors only. */
static void ip_let_in(IpCpu *c)
{
    IpSmpCpu *s = &ip_hv->smp[c->index];
    const long asked = ip_smp_asked(s);
    ip_dark_end(c);
    ip_window();
#if HV_IP_ORDERS != 5 && HV_IP_PACKETS != 6 /* order-outside, packet-outside: `held` goes on across a window */
    c->dark = __rdtsc();
#endif
    ip_smp_answer(s, asked); /* behind IpHostInit(), which makes the step of the state */
}
/** May this processor have a window in the middle of an output? See ip_log_take_lock(). */
static int ip_may_let_in(void) { return ip_hv->cpus > 1 && (__readmsr(0xc0010114u) >> 1 & 1); }
#if HV_IP_PACKETS
/** While the PC is waited for: the exchange may take a minute, and with GIF = 0 an external SMI is held back
 * (p. 1015). With a single processor, whose IDT has no gates that return, it waits. */
static void ip_packets_window(void) { if (ip_may_let_in()) ip_let_in(ip_cpu()); }
#endif
/** Has this processor taken an INIT while the guest can still write the xAPIC page? A STARTUP that
 * comes before ip_page_close() is lost, and its sender waits 10 ms (MP p. 77), less than a long
 * line takes. So no output holds the processor up then. */
static int ip_in_haste(const IpCpu *c) { return c->sx && !c->ends && ip_smp_page_open(&ip_hv->board); }

/** Take the log for one line or one access to the guest's port. The owner may have windows: with
 * VM_CR.R_INIT an INIT only sets c->sx there, and the owner goes on and gives the lock back.
 * After a second, far longer than a line takes, the caller goes on without it: a line that mixes
 * with another one says more than none.
 *
 * The wait has windows, or it would hold an SMI back (p. 1015). So any output can take an
 * NMI, and a #SX: c->sx. None without VM_CR.R_INIT, before ip_own_registers() and behind the
 * end of ip_leave(): a real INIT there would take the processor out of the lines of its stop.
 * And none with a single processor, whose IDT does not have the two gates that return.
 * @return 1 if ip_log_give() has to follow. 0 with ip_in_haste(): the caller gives up what it
 *         wanted to do, the processor leaves. */
static int ip_log_take_lock(void)
{
    if (!_InterlockedCompareExchange(&ip_hv->log_lock, 1, 0)) return 1;
    const uint64_t end = ip_clock_deadline(&ip_hv->clock, IP_CLOCK_UNITS_PER_SECOND);
    const int windows = ip_may_let_in();
    while (_InterlockedCompareExchange(&ip_hv->log_lock, 1, 0)) {
        if (ip_clock_due(end)) return 0;
        if (windows) {
            ip_let_in(ip_cpu());
            if (ip_in_haste(ip_cpu())) return 0;
        }
        _mm_pause();
    }
    return 1;
}
static void ip_log_give(int taken) { if (taken) _InterlockedExchange(&ip_hv->log_lock, 0); }

#if HV_IP_SCREEN
/** Only the owner of the log draws, for the place on the screen is one for all; and behind a stop only
 * the processor that made it, or a line of another one would come over its page. */
static int ip_may_draw(const IpCpu *c, int taken)
{
    const long stop = ip_hv->board.stop;
    return taken && (!stop || stop == (long)c->index + 1);
}
/** Empty the rows behind the last line, with windows. @return ip_in_haste(): what is left is done in front
 * of the next line. */
static int ip_screen_finish(IpCpu *c, int windows)
{
    while (ip_screen_pad(&ip_hv->screen)) {
        if (!windows) continue;
        ip_let_in(c);
        if (ip_in_haste(c)) return 1;
    }
    return 0;
}
#endif

/** Put c->line out. It is on the port when this returns, as far as that takes it. With GIF = 0
 * for all of it a line would hold back an SMI, and an INIT for longer than the 10 ms after which
 * its sender goes on (MP p. 77). So there is a window behind each piece; the port can go in one,
 * and is looked at again before the next piece. With ip_in_haste() the line ends in ":CUT", or is
 * left out if another one is on the port. A single processor has no windows.
 *
 * Two things have no window and take longer than those 10 ms. What ip_pci_log_way() has to say
 * goes out whole, at most 200 characters or 18 ms. And a transmitter that stops answering costs
 * IpLogPolls reads, once until it answers again: a processor that closes the xAPIC page
 * meanwhile can end in WINDOW LOST. */
static void ip_line_out(IpCpu *c)
{
    if (HV_FAULT_IP == 17 && c->faults) __ud2();
    const int windows = ip_may_let_in(), taken = ip_log_take_lock();
    int cut = 0;
    if (!taken && ip_in_haste(c)) return;
#if HV_IP_SCREEN
    if (ip_may_draw(c, taken)) cut = ip_screen_finish(c, windows);
#endif
    for (uint32_t at = 0; c->line[at] && !cut;) {
        char piece[IpLinePiece + 1];
        uint32_t n = 0;
        if (at && windows) {
            ip_let_in(c);
            cut = ip_in_haste(c);
        }
        while (n < IpLinePiece && c->line[at]) piece[n++] = c->line[at++];
        piece[n] = 0;
        if (taken) ip_pci_log_way(&ip_hv->way, &ip_log);
        ip_log_text(&ip_log, cut ? ":CUT\r\n" : piece);
#if HV_IP_SCREEN
        if (ip_may_draw(c, taken)) ip_screen_text(&ip_hv->screen, cut ? ":CUT\r\n" : piece);
#endif
    }
#if HV_IP_SCREEN
    if (!cut && ip_may_draw(c, taken)) (void)ip_screen_finish(c, windows);
#endif
    ip_log_give(taken);
}

/** Text for the log. In the hypervisor it waits in the processor's record until its line
 * is complete. */
static void ip_out(const char *text)
{
    if (ip_inside) { ip_say(text); return; }
    IpCpu *c = ip_cpu();
    if (!c) { ip_log_text(&ip_log, text); return; }
    for (; *text; ++text) {
        c->line[c->used++] = *text;
        if (*text != '\n' && c->used < IpLineMost - 1) continue;
        c->line[c->used] = 0;
        c->used = 0;
        ip_line_out(c);
    }
}
static void ip_field(const char *name, uint64_t value)
{
    char digits[17];
    ip_log_digits(value, digits);
    ip_out(name);
    ip_out(digits);
}

/** The two lines of a stop. */
static void ip_stop_lines(const char *name)
{
    const IpCpu *c = ip_cpu();
#if HV_IP_SCREEN /* a picture of the page has to say which image and which processor it is of */
    int r1[4];
    __cpuid(r1, 1);
    ip_field("HV:IP:ENDS:IMAGE=", HV_CFG_FIXTURE); ip_field(":FMS=", (uint32_t)r1[0]);
    ip_field(":CPUS=", ip_hv ? ip_hv->cpus : 0); ip_out("\r\n");
#endif
    ip_out("HV:IP:STOP="); ip_out(name); ip_out("\r\n");
    if (c && ip_hv->cpus > 1) { ip_field("HV:IP:ON:CPU=", c->index); ip_out("\r\n"); }
    if ((HV_FAULT_IP == 16 || HV_FAULT_IP == 17) && c) __ud2();
    if (c && c->exits) {
        const uint8_t *v = c->vmcb;
        const IpBank *b = &c->bank;
        ip_field("HV:IP:AT:EXITS=", c->exits);
        ip_field(":CODE=", ip_vmcb64(v, 0x070)); ip_field(":INFO1=", ip_vmcb64(v, 0x078));
        ip_field(":INFO2=", ip_vmcb64(v, 0x080)); ip_field(":INT=", ip_vmcb64(v, 0x088));
        ip_field(":NEXT=", ip_vmcb64(v, 0x0c8)); ip_field(":RIP=", ip_vmcb64(v, 0x578));
        ip_field(":CS=", ip_vmcb64(v, 0x410)); ip_field(":RFLAGS=", ip_vmcb64(v, 0x570));
        ip_field(":CR0=", ip_vmcb64(v, 0x558)); ip_field(":CR2=", ip_vmcb64(v, 0x640));
        ip_field(":CR3=", ip_vmcb64(v, 0x550)); ip_field(":CR4=", ip_vmcb64(v, 0x548));
        ip_field(":EFER=", ip_vmcb64(v, 0x4d0));
        char bytes[31];
        if (ip_mov_fetched(v, bytes)) { ip_out(":BYTES="); ip_out(bytes); }
        ip_out("\r\n");
        ip_field("HV:IP:REGS:RAX=", ip_vmcb64(v, 0x5f8)); ip_field(":RSP=", ip_vmcb64(v, 0x5d8));
        ip_field(":RBX=", b->rbx); ip_field(":RCX=", b->rcx); ip_field(":RDX=", b->rdx);
        ip_field(":RBP=", b->rbp); ip_field(":RSI=", b->rsi); ip_field(":RDI=", b->rdi);
        ip_field(":R8=", b->r8); ip_field(":R9=", b->r9); ip_field(":R10=", b->r10); ip_field(":R11=", b->r11);
        ip_field(":R12=", b->r12); ip_field(":R13=", b->r13); ip_field(":R14=", b->r14); ip_field(":R15=", b->r15);
        ip_out("\r\n");
    }
#if HV_IP_IOMMU
    if (c) IP_UNIT_EVENTS(c); /* it often says why */
#endif
    ip_out("HV:STOCK:STOP:"); ip_out(name); ip_out("\r\n");
}

/** From here on the machine only waits for its reset, and GIF may be 1: an NMI, a machine
 * check and a redirected INIT return. Any processor may do this while others still run: only
 * the lower half of a gate changes, and that in one store. Not with an interrupt stack: the
 * stack in use is good, also behind a #DF, which has its own. */
static void ip_end_gates(void)
{
    ip_idt_gate(ip_hv->idt, 2, (uint64_t)ip_end_gate, IpSelCode, 0);
    ip_idt_gate(ip_hv->idt, 18, (uint64_t)ip_end_gate, IpSelCode, 0);
    ip_idt_gate(ip_hv->idt, 30, (uint64_t)ip_end_sx_gate, IpSelCode, 0);
}

/** The end of this processor. In the hypervisor GIF is 1: the reset may be made by an SMI,
 * whose handler can wait for all processors. What wakes the HLT finds the next one.
 *
 * A processor that nobody has started halts while the others run on, and the IDT is one for
 * all: their NMIs need the gate that counts them. So the gates change at a stop only. */
__declspec(noreturn) static void ip_halt(const IpCpu *c)
{
    if (c) ip_smp_stopped(&ip_hv->smp[c->index]);
    _disable();
    if (ip_hv) {
        if (ip_hv->cpus == 1 || ip_hv->board.stop) ip_end_gates();
        __svm_stgi();
    }
    for (;;) { _disable(); __halt(); }
}
static void ip_others_stop(IpCpu *c); /* ip_processors.h */
#if HV_IP_PACKETS
static void ip_packets_last(const IpCpu *c); /* ip_serial.h */
#endif

static void ip_reset_say(const char *way, uint16_t port, uint8_t value)
{
    ip_out("HV:IP:RESET="); ip_out(way); ip_field(":PORT=", port); ip_field(":VALUE=", value); ip_out("\r\n");
    ip_log_drain(&ip_log);
#if HV_IP_PACKETS
    ip_packets_last(ip_cpu());
#endif
}
/** Reset the machine by its ports, now. The other processors are in the guest or in ip_halt().
 * An NMI and an INIT must be able to return: with a single processor behind ip_end_gates() only.
 * @return only if the machine is still there, after at most twice IP_RESET_WAIT, with GIF = 0. */
static void ip_reset(void) { ip_reset_ports(&ip_hv->clock, ip_hv->reset_port, ip_hv->reset_value, ip_reset_say); }

/** Every way to a reset, behind ip_end_gates() and with the other processors as for ip_reset(): the
 * ports, then a shutdown of this processor, which is an exception without an IDT.
 *
 * What a shutdown leads to is the chipset's. Read for one only, Family 1Ah Model 11h B0 (PPR 57883
 * Rev. 0.51 vol. 6, physical pp. 327 and 313); for AM5 and any other it is not known. There two
 * bits decide that are 0 after a reset, so the firmware has to have set them: en_shutdown_msg,
 * without which the message is off, and shutdownoption, without which it becomes an INIT and no
 * reset. VM_CR.R_INIT would make a #SX of such an INIT (APM p. 1021, Table 15-12), so it
 * goes to 0 first. Whether such an INIT restarts the machine is not known: the processor goes on
 * at the reset vector (APM p. 1020), but one that the APIC delivers waits for a STARTUP (p. 1137),
 * and the manual does not say which of the two the chipset's is.
 * @param say as for ip_reset_ports(). */
__declspec(noreturn) static void ip_reset_all(IpResetSay say)
{
    static const uint8_t no_idt[16] = {0}; /* limit 0: no vector has a gate */
    const uint64_t vm_cr = __readmsr(0xc0010114u);
    ip_reset_ports(&ip_hv->clock, ip_hv->reset_port, ip_hv->reset_value, say);
    if (say) say("SHUTDOWN", 0, 0);
    if (vm_cr & 2) __writemsr(0xc0010114u, vm_cr & ~UINT64_C(2));
    /* An INIT ends a shutdown too (p. 716), but with GIF = 0 only a RESET does (15.27.6, p. 1047,
     * said of the GIF that SKINIT clears; that CLGI's is no different is assumed). */
    __svm_stgi();
    __lidt((void *)no_idt);
    for (;;) __ud2();
}

/** The end of a stop, behind its lines: reset the machine after a minute. */
__declspec(noreturn) static void ip_stop_end(const IpCpu *c)
{
    ip_log_drain(&ip_log);
#if HV_IP_PACKETS
    if (c) ip_packets_last(c);
#endif
    if (ip_hv) {
        ip_end_gates();
        ip_reset_wait(&ip_hv->clock, 60 * IP_CLOCK_UNITS_PER_SECOND, 0, 0);
        ip_reset_all(ip_reset_say);
    }
    ip_halt(c);
}

#if HV_IP_SCREEN
/** The page of a stop, behind its lines. It stays until the reset: nothing is drawn any more, and the
 * lines of the reset go to the serial line only. */
static void ip_stop_page(const char *name)
{
    if (!ip_hv) return;
    ip_screen_page(&ip_hv->screen, ip_log.ring, IpLogRing, ip_log.written, name, "FIXTURE DONE");
    ip_hv->screen.count = 0;
}
#endif

/** Stop the machine, and reset it after a minute. In the loader as a guest the hypervisor
 * prints and stops. */
__declspec(noreturn) static void ip_stop(const char *name)
{
    if (ip_inside) ip_send(IpCallStop, name);
    IpCpu *c = ip_cpu();
    if (c) ip_others_stop(c);
    ip_stop_lines(name);
#if HV_IP_SCREEN
    ip_stop_page(name);
#endif
    ip_stop_end(c);
}

/* StockSmpCpuOps of the processor this runs on. */
static void op_cpuid(void *ctx, uint32_t leaf, uint32_t subleaf, uint32_t out[4])
{
    (void)ctx;
    __cpuidex((int *)out, (int)leaf, (int)subleaf);
}
static uint64_t op_rdmsr(void *ctx, uint32_t msr) { (void)ctx; return __readmsr(msr); }
static void op_wrmsr(void *ctx, uint32_t msr, uint64_t value) { (void)ctx; __writemsr(msr, value); }

/** Read what the processor says about memory types. An MSR it does not have counts as 0.
 * Needs ip_msr_gp_gate in the loaded IDT. */
static void ip_map_read(IpMapCpu *c, uint32_t fn80000001_edx, uint32_t fn80000008_eax, uint32_t fn8000001f_ebx)
{
    uint32_t msr;
    ip_map_cpu_init(c, fn80000001_edx, fn80000008_eax, fn8000001f_ebx, __readmsr(0x277));
    for (unsigned i = 0; (msr = ip_map_cpu_msr(c, i)) != 0; ++i) {
        uint64_t value = 0;
        if (ip_msr_read(msr, &value)) value = 0;
        ip_map_cpu_set(c, msr, value);
    }
}

static IpCpu *ip_cpu_of(IpStart *start) { return (IpCpu *)((uint8_t *)start - offsetof(IpCpu, start)); }

/** Flush the guest's translations at the next entry (Table 15-9, p. 1014). */
static void ip_flush(IpCpu *c)
{
    *(volatile uint8_t *)(c->vmcb + 0x05c) = ip_hv->admit.svm_edx >> 6 & 1 ? 3 : 1;
}

/** A line about something that the guest may do as often as it likes, with one counter for
 * all of them: a line takes the UART milliseconds, and the guest waits for it. */
static void ip_tell(IpCpu *c, const char *name, uint64_t value)
{
    if (c->told == 32) return;
    ++c->told;
    ip_field(name, value); ip_out("\r\n");
}

/** Does number `n` of its kind, from 1 on, get a line? The first 32 do, then each power of two. */
static int ip_gets_line(uint32_t n) { return n <= 32 || !(n & (n - 1)); }
#if HV_TRAP_PARTS
/** This part of the exit ends here: ip_trap_parts.h. */
static void ip_part(IpCpu *c, IpPart part) { ip_parts_end(&c->parts, part, IP_CLOCK_TSC()); }
#endif

#if HV_SITES
#include "ip_breakpoint.h"
#endif
#include "ip_processors.h"
#if HV_TRACKS
#if HV_TRAPS
#if HV_CALLS
#include "ip_calling.h"
#endif
#include "ip_trapping.h"
#endif
#include "ip_tracking.h"
#endif
#if HV_VIEWS
#include "ip_watch.h"
#endif
#if HV_COPIES
#include "ip_copying.h"
#endif
#if HV_ORDERS
#include "ip_serial.h"
#endif

/* ---- before the first VMRUN ---- */
const char *IpPrepare(IpStart *start)
{
    IpHv *hv = ip_hv;
    uint8_t *vmcb = ip_cpu_of(start)->vmcb;
    const char *why = ip_state_fill(vmcb, &start->live, (const uint8_t *)start->live.gdt_base);
    if (why) return why;
    ip_state_controls(vmcb, (uint64_t)hv->iopm, (uint64_t)hv->msrpm, hv->map.root, 1, hv->cpus > 1);
    ip_admit_vmcb(vmcb, &hv->admit);
    /* WP so that a read-only page is one for us too; no TS or EM, no CD or NW. */
    start->cr0 = (start->live.cr0 | 0x80010001u) & ~UINT64_C(0x6000000c);
    start->cr4 = 0x660; /* PAE, MCE, OSFXSR, OSXMMEXCPT; no global pages (pp. 510-512) */
    start->efer = start->live.efer | IpEferSvme | IpEferNxe;
    for (uint32_t i = 1; i < hv->cpus; ++i) { /* the others run the hypervisor with the same */
        ip_cpu_at(hv, i)->start.cr0 = start->cr0;
        ip_cpu_at(hv, i)->start.cr4 = start->cr4;
    }
#if HV_FAULT_IP == 5
    ip_vmcb_put32(vmcb, IpVmcbInterrupt, IpIntMasking);
#elif HV_FAULT_IP == 6
    _sgdt(start->gdtr);
#endif
    why = ip_host_gate(hv->block, hv->bytes, start->gdtr, start->idtr, start->cr3, start->stack);
    return why ? why : ip_entry_gate(vmcb, start->efer, hv->cpus > 1, 0, IpListenNo);
}

/** The registers that the hypervisor has for itself on each processor. With several, INIT
 * becomes #SX from here on (p. 1070). */
static void ip_own_registers(IpCpu *c)
{
    const IpHv *hv = ip_hv;
    __writemsr(0xc0010117u, (uint64_t)c->save);
    if (hv->cpu.tsc_ratio && c->guest.tsc_ratio != UINT64_C(1) << 32) __writemsr(0xc0000104u, UINT64_C(1) << 32);
    if (hv->admit.guest_spec_ctrl) __writemsr(0x48, 0); /* the guest's own is in the VMCB */
    if (hv->cpus > 1) __writemsr(0xc0010114u, __readmsr(0xc0010114u) | 2);
}

/** A start of another processor: the state after INIT and a STARTUP with the guest's vector
 * (pp. 965-967). What INIT keeps comes from the live registers at the first start, and from
 * the VMCB and the bank at a later one, where the live ones hold the hypervisor's. */
static int ip_start_other(IpCpu *c)
{
    IpSmpCpu *s = &ip_hv->smp[c->index];
    const char *why = 0;
    c->dark = __rdtsc();
#if HV_ORDERS
    c->outside.exited = 0;
#endif
    HV_LOG_PARTS( ip_parts_start(&c->parts); );
    if (s->state != IpSmpStarting) {
        ip_field("HV:IP:STRAY:CPU=", c->index); ip_field(":STATE=", (uint64_t)s->state); ip_out("\r\n");
        ip_halt(c);
    }
    __writecr0(c->start.cr0);
    c->start.efer = __readmsr(0xc0000080u);
    c->x2 = (uint8_t)(__readmsr(0x1b) >> 10 & 1); /* first: a stop sends a message */
    if (!c->start.begun) why = ip_join(c);
    if (why) ip_stop(why);
    ip_own_registers(c);
    if (!c->start.begun) why = ip_join_map(c);
    if (why) ip_stop(why);
    c->start.begun = 1;
    stock_smp_vmcb_init_state(c->vmcb, &c->bank.rbx, c->start.signature);
    stock_smp_vmcb_sipi_state(c->vmcb, c->vector);
#if HV_SITES
    ip_breakpoint_init(c);
#endif
#if HV_VIEWS
    /* CR3 is another one now, and nobody has written it. The flush is below. */
    if (c->view.in) ip_view_set(c->vmcb, &ip_hv->map, &ip_hv->view, &c->view, 0);
#endif
#if HV_TRACKS
    ip_listen_set(c->vmcb, &c->listen, IpListenNo); /* ip_enter() begins it anew if it is needed */
#endif
    /* An INIT inside the guest's NMI handler leaves it set, and ip_smp_fresh() has forgotten
     * the handler: the exit at the next IRET would come again and again. */
    ip_vmcb_put32(c->vmcb, 0x00c, ip_vmcb32(c->vmcb, 0x00c) & ~(uint32_t)IpSmpV3Iret);
    c->guest.icr = 0; /* INIT clears it (Table 16-2, p. 1125), in x2APIC mode too (p. 1151) */
    ip_flush(c); /* the paging mode changes (p. 1013) */
    if (c->starts <= IpStartsTold && ++c->starts <= IpStartsTold) {
        ip_field("HV:IP:JOIN:CPU=", c->index); ip_field(":ID=", s->id); ip_field(":VECTOR=", c->vector);
        ip_field(":START=", c->starts); ip_field(":X2APIC=", c->x2); ip_out("\r\n");
    }
    if (!ip_smp_move(s, IpSmpStarting, IpSmpGuest)) ip_stop("PROCESSOR STATE");
    if (c->sx) IpHostInit(); /* taken in the output above, where the state could not make its step */
    if (ip_page_open(c) && c->starts <= IpStartsTold) { ip_field("HV:IP:APICPAGE:OPEN:CPU=", c->index); ip_out("\r\n"); }
    return ip_enter(c);
}

#if HV_IP_PACKETS
/** The network port and the key, on a stack of the hypervisor's own and before the guest runs: the key is
 * made in the hidden block and leaves it only in the packet. Without a PC that has it the machine stops.
 *
 * The rings are the last part of the block. The loader has judged all of it to be write-back
 * (stock_memory_wb()), and the hypervisor's own tables map it one to one and write-back, so what the driver
 * demands of that memory holds (ip_net_82574.h).
 *
 * A chip that does not say that it has stopped may still write to them. Nobody else gets that memory: the stop
 * behind it ends in a reset of the machine. HV:IP:PACKETS:LEFT= names what the chip did not do. */
static void ip_packets_start(void)
{
    IpHv *hv = ip_hv;
    IpLinkPort *p = &hv->packets; /* the loader has written the addresses */
    const char *why = 0, *left = 0;
#if HV_IP_PACKETS != 5 /* packet-key: the loader has made it, in memory that the guest reads */
    why = ip_random_fill(p->link.key, IpHmacKey / 8);
#endif
    if (!why) {
        IpNetRings *rings = IP_NET_RINGS(hv);
#if HV_IP_PACKETS == 1
        why = ip_net_start(&p->net, hv->chip.config, hv->chip.registers, rings, &hv->clock);
#else
        why = ip_net_start(&p->net, rings);
#endif
        if (why) left = ip_net_stop(&p->net);
    }
    if (!why) {
        ip_udp_copy(p->cable.mac, p->net.mac, 6);
        p->link.piece = IpLinkPiece;
        why = ip_link_port_key(p, &hv->clock, &left);
    }
#if HV_UNIT_SHOTS
    if (!why) why = ip_shots(&hv->shots, &hv->unit, p, IP_NET_TARGET(hv));
#endif
    if (left) { ip_out("HV:IP:PACKETS:LEFT="); ip_out(left); ip_out("\r\n"); }
    if (why) ip_stop(why);
    ip_field("HV:IP:PACKETS:KEY:PORT=", p->cable.port); ip_field(":PEER=", p->link.peer.port); ip_out("\r\n");
}
#endif

int IpHostStart(IpStart *start)
{
    IpHv *hv = ip_hv;
    IpCpu *c = ip_cpu_of(start);
    if (c->index) return ip_start_other(c);
    for (uint64_t at = 0; at < hv->bridge_bytes; at += 0x1000) {
        ip_host_unmap(&hv->pool, start->cr3, hv->bridge + at);
        __invlpg((void *)(hv->bridge + at));
    }
    ip_own_registers(c);
#if HV_IP_IOMMU /* in front of the port: its key never lies in the rings while a device could read them there */
    const char *unit_why = ip_unit_start(&hv->unit, &hv->clock);
    if (unit_why) ip_stop(unit_why);
#endif
#if HV_IP_PACKETS
    ip_packets_start();
#endif
    /* #GP: a write of MTRRcap (p. 688), and the GHCB register in host mode (p. 1087). */
    uint64_t ghcb;
    const int write_faulted = ip_msr_write(0xfe, 0), read_faulted = ip_msr_read(0xc0010130u, &ghcb);
    ip_field("HV:IP:HOST:WRITEGP=", (uint64_t)write_faulted); ip_field(":READGP=", (uint64_t)read_faulted);
    ip_field(":CR0=", __readcr0()); ip_field(":CR3=", __readcr3()); ip_field(":CR4=", __readcr4());
    ip_field(":EFER=", __readmsr(0xc0000080u)); ip_out("\r\nHV:STOCK:RUN\r\n");
    return ip_enter(c);
}

/** A fault of the hypervisor itself. The output of a stop can fault too, and would do so again
 * each time: the second fault of a processor gets the stop line alone. The third says nothing and
 * resets the machine at once, for nobody would learn anything by waiting. One in that halts. */
void IpFault(const IpTrap *trap)
{
    IpCpu *c = ip_cpu();
    const unsigned before = c ? c->faults : 0;
    if (before == 3) ip_halt(c);
    if (c) {
        c->ends = 1;
        ++c->faults;
    }
    if (before == 2) {
        ip_others_stop(c);
        ip_end_gates();
        ip_reset_all(0);
    }
    if (c && c->used) ip_out("\r\n"); /* the line that the fault has cut */
    ip_field("HV:IP:FAULT:VECTOR=", trap->vector); ip_field(":ERROR=", trap->error);
    ip_field(":RIP=", trap->rip); ip_field(":RSP=", trap->rsp); ip_field(":RFLAGS=", trap->rflags);
    ip_field(":CR2=", __readcr2()); ip_field(":RCX=", trap->rcx); ip_field(":RDX=", trap->rdx);
    ip_out("\r\n");
    if (before) {
        ip_others_stop(c);
        ip_out("HV:STOCK:STOP:HOST FAULT\r\n");
#if HV_IP_SCREEN
        ip_stop_page("HOST FAULT");
#endif
        ip_stop_end(c);
    }
    ip_stop("HOST FAULT");
}

/* ---- exits ---- */
/** ip_exit_done() with the guest's DebugCtl.BTF, which is in the MSR: branch recording is
 * not virtualized here (p. 1025). */
static const char *ip_done(IpCpu *c, uint64_t next)
{
    const int tf = (int)(ip_vmcb64(c->vmcb, 0x570) >> 8 & 1);
    return ip_exit_done(c->vmcb, next, tf && (__readmsr(0x1d9) >> 1 & 1));
}

static uint64_t ip_answer(const IpCpu *c, uint64_t what)
{
    const IpHv *hv = ip_hv;
    const IpLive *l = &c->start.live;
    switch (what) {
    case IpAskBlock: return hv->block;
    case IpAskBlockBytes: return hv->bytes;
    case IpAskLow: return hv->low;
    case IpAskExits: return c->exits;
    case IpAskClock: return ip_clock_now(&hv->clock);
    case IpAskCr0: return l->cr0;
    case IpAskCr3: return l->cr3;
    case IpAskCr4: return l->cr4;
    case IpAskEfer: return l->efer;
    case IpAskPat: return l->pat;
    case IpAskDr7: return l->dr7;
    case IpAskGdtBase: return l->gdt_base;
    case IpAskGdtLimit: return l->gdt_limit;
    case IpAskIdtBase: return l->idt_base;
    case IpAskIdtLimit: return l->idt_limit;
    case IpAskEs: return l->es;
    case IpAskCs: return l->cs;
    case IpAskSs: return l->ss;
    case IpAskDs: return l->ds;
    case IpAskMapTables: return hv->map.pool.used;
#if HV_IP_LINK
    case IpAskHidden: return 0x10000u | hv->hide.shut.place[0].at; /* device[0] may be the log card */
#elif HV_IP_IOMMU
    case IpAskHidden: return hv->hide.unit;
#else
    case IpAskHidden: return hv->hide.devices ? 0x10000u | hv->hide.device[0] : 0;
#endif
#if HV_IP_DELIVERY
    case IpAskBack + IpBackKickRerun:
    case IpAskBack + IpBackKickInject:
    case IpAskBack + IpBackPageRerun:
    case IpAskBack + IpBackPageInject: return c->back[what - IpAskBack];
#endif
#if HV_IP_SCREEN
    case IpAskLogPort: return ip_log.ports ? ip_log.base : 0;
#endif
#if HV_IP_IOMMU
    case IpAskMark: return hv->unit.mark;
    case IpAskMarkKept: return ip_unit_kept(&hv->unit);
    case IpAskShut: return hv->unit.demand.closed[0].start;
    case IpAskShutFaults: IP_UNIT_EVENTS(c); return hv->unit.faults;
    case IpAskUnit: return hv->unit.demand.registers;
    case IpAskUnitOthers: IP_UNIT_EVENTS(c); return hv->unit.others;
#if HV_UNIT_SHOTS
    case IpAskUnitPlace: return hv->hide.unit;
    case IpAskRings: return (uint64_t)IP_NET_RINGS(hv) + IP_NET_RING_BYTES - 0x1000;
    case IpAskShotRead: return hv->shots.read.records;
    case IpAskShotWrite: return hv->shots.write.records;
    case IpAskShotDone: return hv->shots.read.done;
    case IpAskTargetKept: return hv->shots.kept;
#endif
#endif
    default: return 0;
    }
}

#if HV_IP_DELIVERY || HV_IP_VIEW
/** IpCallArm: take rights of a page of the guest away until this processor touches it. The page
 * before gets its own back. Every other processor leaves the guest for it, needed or not: that
 * is the stream of kicks of the fixture.
 * @param page 0: none any more.
 * @return NULL, also when an INIT was taken in the wait and nothing has changed: c->sx; a name
 *         of ip_map_rights(); "ARM IN BLOCK". */
static const char *ip_arm(IpCpu *c, uint64_t page, unsigned rights)
{
    IpHv *hv = ip_hv;
    BOOLEAN flush = FALSE;
    const char *why = 0;
    if (page - hv->block < hv->bytes || (page && page == hv->low)) return "ARM IN BLOCK";
    if (!ip_map_take(c, 1)) return 0;
    if (hv->cpus > 1) ip_map_close(c);
    if (c->armed) why = ip_map_rights(&hv->map, c->armed, IpMapR | IpMapW | IpMapX, &flush);
    if (!why && page) why = ip_map_rights(&hv->map, page, rights, &flush);
    if (why) return why;
    c->armed = page;
    ip_map_give(flush);
    ip_flush(c);
    return 0;
}
#endif

/** A request of ip_call.h. @return 0 if it is none. */
static int ip_exit_call(IpCpu *c)
{
    IpHv *hv = ip_hv;
    const IpBank *b = &c->bank;
    char text[33];
    const uint64_t part[4] = {b->rdx, b->r8, b->r9, b->r10};
    if (c->vmcb[0x4cb] || ip_vmcb64(c->vmcb, 0x5f8) != IP_CALL_KEY || (hv->left && !hv->keep)) return 0;
    switch (b->rcx) {
    case IpCallText:
    case IpCallStop:
        for (unsigned i = 0; i < 32; ++i) text[i] = (char)(part[i >> 3] >> (8 * (i & 7)));
        text[32] = 0;
        if (b->rcx == IpCallStop) ip_stop(text);
        ip_out(text);
        return 1;
    case IpCallAsk:
        if (part[0] >= IpAskCount) return 0;
        ip_vmcb_put64(c->vmcb, 0x5f8, ip_answer(c, part[0]));
        return 1;
    case IpCallLeft:
        hv->left = 1;
        ip_field("HV:IP:EXIT:EXITS=", c->exits); ip_out("\r\n");
        return 1;
    case IpCallKeep:
        if (hv->left) return 0;
        hv->keep = 1;
        return 1;
#if HV_IP_DELIVERY || HV_IP_VIEW
    case IpCallArm: {
        const char *why = ip_arm(c, part[0], (unsigned)part[1]);
        if (why) ip_stop(why);
        return 1;
    }
#endif
#if HV_IP_VIEW || HV_IP_TRACK || HV_IP_TRAP || HV_IP_CALLS
    case IpCallWatch: {
        const uint64_t top[IpViewTops] = {part[0], part[1]};
        const char *why = ip_watch(c, part[0] ? top : 0, IpViewOverOrder);
        if (why) ip_stop(why);
        return 1;
    }
    case IpCallSeen:
        if (part[0] >= sizeof c->view.seen / 8) return 0;
        ip_vmcb_put64(c->vmcb, 0x5f8, ((const uint64_t *)&c->view.seen)[part[0]]);
        return 1;
#endif
#if HV_IP_TRACK || HV_IP_TRAP || HV_IP_CALLS
    case IpCallTrack: {
        const char *why = ip_track_order(c, part[0]);
        if (why) ip_stop(why);
        return 1;
    }
    case IpCallTold: {
        uint64_t value;
        if (!ip_track_word(hv->track, (IpTrackTell)part[0], part[1], part[2], &value)) value = ~UINT64_C(0);
        ip_vmcb_put64(c->vmcb, 0x5f8, value);
        return 1;
    }
#endif
#if HV_IP_TRAP || HV_IP_CALLS
    case IpCallTrap: {
        uint64_t answer[2] = {0, 0};
        const char *why = ip_trap_order(c, (IpTrapOrder)part[0], part[1], (unsigned)part[2] & 0xff, part[2] >> 8, answer);
        if (why) ip_stop(why);
        ip_vmcb_put64(c->vmcb, 0x5f8, answer[0]);
        return 1;
    }
    case IpCallTrapTold: {
        uint64_t which = part[0], value = ~UINT64_C(0);
        IpTrapTold told;
        if (!ip_map_take(c, 1)) return 1;
        if (part[1] < sizeof told / 8 && ip_trap_tell(&which, &told)) value = ((const uint64_t *)&told)[part[1]];
        ip_map_done(0);
        ip_vmcb_put64(c->vmcb, 0x5f8, value);
        return 1;
    }
#endif
#if HV_IP_CALLS
    case IpCallCalls: {
        const char *why = ip_calls_order(c, (IpCallsOrder)part[0], part[1], part[2]);
        if (why) ip_stop(why);
        return 1;
    }
    case IpCallCallsSeen:
        if (part[0] >= sizeof(IpCallsSeen) / 8) return 0;
        ip_vmcb_put64(c->vmcb, 0x5f8, ((const uint64_t *)&ip_calls_store(hv)->seen)[part[0]]);
        return 1;
    case IpCallCallsPlace: {
        uint64_t which = part[0], value = ~UINT64_C(0);
        if (!ip_map_take(c, 1)) return 1;
        const IpCallPlace *p = part[1] <= sizeof *p / 8 ? ip_calls_next(ip_calls_store(hv), &which) : 0;
        if (p) value = part[1] ? ((const uint64_t *)p)[part[1] - 1] : which;
        ip_map_done(0);
        ip_vmcb_put64(c->vmcb, 0x5f8, value);
        return 1;
    }
    case IpCallCallsCost:
        ip_vmcb_put64(c->vmcb, 0x5f8, ip_trap_cost_word(&hv->track->traps, part[0]));
        return 1;
#endif
#if HV_IP_COPY
    case IpCallCopy: {
        const char *why = part[0] ? ip_copy_process(c, part[0], part[1], part[2]) : ip_copy_frames(c, part[1], part[2]);
        if (why && why != ip_copy_soon) ip_stop(why);
        ip_vmcb_put64(c->vmcb, 0x5f8, !why);
        return 1;
    }
    case IpCallPart: {
        uint64_t value;
        if (!ip_copy_word(ip_copy_store(hv), (IpCopyTell)part[0], part[1], part[2], &value)) value = ~UINT64_C(0);
        ip_vmcb_put64(c->vmcb, 0x5f8, value);
        return 1;
    }
#endif
#if HV_IP_PACKETS >= 2
    case IpCallFrame:
        if (c->index) return 0;
        ip_vmcb_put64(c->vmcb, 0x5f8, ip_net_call(&hv->packets.net, part[0], part[1], part[2], part[3]));
        return 1;
#endif
#if HV_IP_ORDERS >= 2
    case IpCallPort: {
        uint64_t came = 0, n = 0;
        if (c->index || part[1] > 8) return 0;
        for (unsigned i = 0; i < part[1]; ++i) /* a full FIFO keeps what it has (SNLS378C p. 21) */
            if (hv->port.in_count < sizeof hv->port.in) hv->port.in[hv->port.in_count++] = (uint8_t)(part[0] >> 8 * i);
        for (; n < 7 && hv->port.out_next < hv->port.out_count; ++n) came |= (uint64_t)hv->port.out[hv->port.out_next++] << 8 * n;
        if (hv->port.out_next == hv->port.out_count) hv->port.out_next = hv->port.out_count = 0;
        ip_vmcb_put64(c->vmcb, 0x5f8, came | n << 56);
        return 1;
    }
#endif
    default:
        return 0;
    }
}

/** A request of the diagnostic wire (stock_hypercall.h), with the receipt the board
 * prints. @return 0 if it is none. */
static int ip_exit_wire(IpCpu *c)
{
#if HV_WIRE
    IpHv *hv = ip_hv;
    IpBank *b = &c->bank;
    UINT64 rax = ip_vmcb64(c->vmcb, 0x5f8);
    StockWireReceipt receipt = StockWireQuiet;
    if (ip_exit_order(c)) return 1;
    const int taken = ip_log_take_lock();
    if (!taken && ip_in_haste(c)) return 1;
    hv->stats.exits = c->exits;
    const int ours = stock_wire_dispatch(&rax, &b->rcx, &b->rdx, &b->r8, &b->r10, &b->r11, c->vmcb[0x4cb],
                                         &hv->session, &hv->stats, 0);
    const int accepted = b->r10 == HV_WIRE_ACCEPTED;
    const UINT64 last = hv->stats.wire_last_rcx;
    if (ours) receipt = stock_wire_receipt(&hv->stats, accepted);
    ip_log_give(taken);
    if (!ours) return 0;
    ip_vmcb_put64(c->vmcb, 0x5f8, rax);
    if (receipt == StockWireQuiet) return 1;
    ip_field("HV:WIRE:RCX=", last); ip_field(":R10=", b->r10); ip_field(":RAX=", rax);
    ip_field(":CPL=", c->vmcb[0x4cb]); ip_field(":CR3=", ip_vmcb64(c->vmcb, 0x550)); ip_out("\r\n");
    if (receipt == StockWirePrintLast) { ip_field("HV:WIRE:LIMIT:ACCEPTED=", (uint64_t)accepted); ip_out("\r\n"); }
    if (HV_FAULT_IP == 18 && hv->stats.receipts[1] == 3) ip_stop("WIRE STOP");
    return 1;
#else
    (void)c;
    return 0;
#endif
}

/** #GP(0) for an MSR access. The first ones get a line: a guest that did not expect the
 * fault ends without saying where.
 * @param value of a write; a read has none. */
static const char *ip_refuse_msr(IpCpu *c, uint32_t msr, int write, uint64_t value)
{
    if (ip_gets_line(++c->refused)) {
        ip_field("HV:IP:MSRGP:MSR=", msr); ip_field(":WRITE=", (uint64_t)write);
        ip_field(":VALUE=", write ? value : 0); ip_field(":RIP=", ip_vmcb64(c->vmcb, 0x578));
        ip_field(":N=", c->refused); ip_out("\r\n");
    }
    return ip_exit_fault(c->vmcb, IP_EVENT_GP0);
}

/** The guest writes a register that decides memory types: split the map first, for the
 * old and the new value. The register is read back afterwards, for a write can leave
 * something else there: reserved bits of SMM_ADDR and SMM_MASK read as zero (p. 797), and
 * a model may ignore the write, as Family 1Ah Model 44h does for these two while
 * HWCR.SmmLock is set (PPR 57896 Rev. 3.00, pp. 27, 204, 213-214). The map follows what
 * the register holds, whatever the reason. A value that takes WB from the hypervisor's own
 * memory stops the machine before it is written.
 *
 * The map lock is held from the first read to the last, for the threads of a core can share
 * these registers (ip_map.h), and two writers could each fit the map to a set that never
 * exists. A stop keeps the lock: nobody goes on. */
static const char *ip_exit_mtrr(IpCpu *c, uint32_t msr, uint64_t value, uint64_t next)
{
    IpHv *hv = ip_hv;
    IpMapCpu m;
    BOOLEAN flush = FALSE;
    if (!ip_map_take(c, 1)) return 0;
    ip_map_read(&m, hv->fn80000001_edx, hv->fn80000008_eax, hv->fn8000001f_ebx);
    ip_map_hold(c, &m, msr, value);
    const char *why = ip_map_write(&hv->map, &m, msr, value, &flush);
    if (!why) why = ip_map_own_type(&hv->map, &m);
    if (why) return why;
    const int faulted = ip_msr_write(msr, value);
    uint64_t held = value;
    if (!faulted && !ip_msr_read(msr, &held) && held != value) {
        ip_map_hold(c, &m, msr, held);
        why = ip_map_write(&hv->map, &m, msr, held, &flush);
        if (why) return why;
    }
#if HV_SITES
    _InterlockedIncrement(&hv->types);
#endif
    ip_map_give(flush);
    if (flush) ip_flush(c);
    if (!faulted) ip_msr_range_written(&c->guest, msr);
    return faulted ? ip_refuse_msr(c, msr, 1, value) : ip_done(c, next);
}

/** The guest writes MTRRdefType with E set: the ranges that were held back count with it
 * (ip_msr.h). The map is made to suit the whole new set first. Then the registers that differ
 * are written in the order of ip_map_step(), with every processor out of the guest, for a
 * thread that shares them would run on a set in between. Usually nothing differs, and nothing
 * is written.
 *
 * A change from a cacheable type to UC or WC asks for a flush of the caches "after the TLB
 * flushing" (Table 7-12 note b, p. 696). Each of the writes flushes the TLB (pp. 624, 1014),
 * so WBINVD comes behind the last one. The guest's memory is not used in between: nobody is
 * in the guest, and the hypervisor's own memory is WB after each step. The manual does not
 * say that a write flushes the TLB of a thread that shares the registers too, so every
 * processor flushes before its next entry. It is asked for the caches of "any processor that
 * may have used the previous mapping"; each processor whose own registers differ does that at
 * its own write of E. One that shares the registers of another is taken to share its caches as
 * well, as a thread of the same core. A guest that changes the ranges of some cores only is not
 * covered; p. 691 leaves it to system software to keep them equal.
 *
 * A #GP at the first write is the guest's, and everything stays held back. The map lock is
 * held as in ip_exit_mtrr().
 * @return also "MTRR NO ORDER" of ip_map_step(), and "MTRR HALF WRITTEN": a later write
 *         faulted, and the registers hold a set that nobody asked for. */
static const char *ip_exit_mtrr_on(IpCpu *c, uint64_t value, uint64_t next)
{
    IpHv *hv = ip_hv;
    IpMapCpu now, want;
    IpMapStep step;
    BOOLEAN flush = FALSE;
    uint32_t msr;
    int written = 0, faulted = 0;
    if (!ip_map_take(c, 1)) return 0;
    ip_map_read(&now, hv->fn80000001_edx, hv->fn80000008_eax, hv->fn8000001f_ebx);
    ip_map_read(&want, hv->fn80000001_edx, hv->fn80000008_eax, hv->fn8000001f_ebx);
    for (unsigned i = 0; (msr = ip_map_cpu_msr(&want, i)) != 0; ++i)
        ip_map_cpu_set(&want, msr, ip_msr_range_value(&c->guest, msr, ip_map_cpu_get(&want, msr)));
    ip_map_cpu_set(&want, 0x2ff, value);
    ip_map_hold(c, &want, 0, 0);
    const char *why = ip_map_fit(&hv->map, &want, &flush);
    if (!why) why = ip_map_own_type(&hv->map, &want);
    while (!why) {
        why = ip_map_step(&hv->map, &now, &want, &step);
        if (why || !step.msr) break;
        if (!written && hv->cpus > 1 && !hv->board.closed) ip_map_close(c);
        if (ip_msr_write(step.msr, step.value)) {
            if (written) return "MTRR HALF WRITTEN";
            faulted = 1;
            break;
        }
        written = 1;
        uint64_t held = step.value;
        (void)ip_msr_read(step.msr, &held);
        ip_map_cpu_set(&now, step.msr, held);
        if (held == step.value) continue;
        /* The register has the last word, as in ip_exit_mtrr(). What it changed of this value
         * it changes of the wanted one, which has V set where the step had it clear. */
        ip_map_cpu_set(&want, step.msr, ip_map_cpu_get(&want, step.msr) ^ step.value ^ held);
        ip_map_hold(c, &want, 0, 0);
        why = ip_map_fit(&hv->map, &want, &flush);
        if (!why) why = ip_map_own_type(&hv->map, &now);
    }
    if (why) return why;
    if (written) __wbinvd();
#if HV_SITES
    _InterlockedIncrement(&hv->types);
#endif
    ip_map_give(flush || written);
    if (faulted) {
        if (flush) ip_flush(c);
        return ip_refuse_msr(c, 0x2ff, 1, value);
    }
    c->guest.mtrr_off = 0;
    ip_flush(c); /* as the write does on the machine (p. 1014) */
    return ip_done(c, next);
}

/** The guest writes APIC_BASE. With several processors the page stays where the nested map
 * watches it, and the APIC on, or no kick would arrive. */
static const char *ip_exit_apic_base(IpCpu *c, uint64_t value, uint64_t next)
{
    const IpHv *hv = ip_hv;
    const uint64_t page = value & UINT64_C(0x000ffffffffff000);
    if (page - hv->block < hv->bytes || page == hv->low) return "APIC BASE IN BLOCK";
    if (hv->cpus > 1 && page != hv->apic) return "APIC BASE MOVED";
    if (hv->cpus > 1 && !(value >> 11 & 1)) return "APIC SWITCHED OFF";
    if (ip_msr_write(0x1b, value)) return ip_refuse_msr(c, 0x1b, 1, value);
    c->x2 = (uint8_t)(value >> 10 & 1);
    ip_tell(c, "HV:IP:APICBASE=", value);
    return ip_done(c, next);
}

#if HV_IP_LINK
static void ip_link_wrote(volatile long *count, const char *name, uint64_t at, uint32_t bytes, uint64_t value); /* ip_shut_host.h */
#endif
/** The ports of ip_pci_hide.h. */
static const char *ip_exit_pci_port(IpCpu *c, uint64_t info1)
{
    uint64_t rax = ip_vmcb64(c->vmcb, 0x5f8);
    int fault;
#if HV_IP_LINK
    uint32_t bridge;
    const char *why = ip_pci_port(&ip_hv->hide, info1, &rax, &fault, &bridge);
#else
    const char *why = ip_pci_port(&ip_hv->hide, info1, &rax, &fault);
#endif
    if (why) return why;
    if (fault) return ip_exit_fault(c->vmcb, IP_EVENT_GP0);
#if HV_IP_LINK
    if (bridge) ip_link_wrote(&ip_hv->wrote.port, "HV:IP:LINK:WROTE=PORT:AT=", bridge, (uint32_t)(info1 >> 4) & 7, rax);
#endif
    ip_vmcb_put64(c->vmcb, 0x5f8, rax);
    return ip_done(c, ip_vmcb64(c->vmcb, 0x080));
}

/** A write to a page of ip_pci_hide.h: lost. */
static const char *ip_exit_pci_store(IpCpu *c)
{
    uint64_t next;
    const char *why = ip_pci_store(c->vmcb, &c->bank, &next);
    return why ? why : ip_done(c, next);
}

#if HV_IP_LINK
#include "ip_shut_host.h"
#endif

/** The cause of an exit that was for no instruction is gone, and the guest goes on where it
 * was: what becomes of an event whose delivery the exit has interrupted (ip_event.h).
 * @return NULL, or "EXIT IN RESERVED EVENT". */
static const char *ip_resume(IpCpu *c)
{
    uint8_t *v = c->vmcb;
    const uint32_t event = ip_vmcb32(v, 0x088);
    if (!(event >> 31)) return 0;
    /* DebugCtl is in the MSR, as in ip_done(). Only vector 1 as an exception asks for it. */
    const int bus_lock = (event & 0x7ff) == 0x301 && (__readmsr(0x1d9) >> 2 & 1);
    const IpEventWay way = ip_event_back(v, bus_lock);
    if (way == IpEventReserved) return "EXIT IN RESERVED EVENT";
#if HV_IP_DELIVERY
    const int page = ip_vmcb64(v, 0x070) == 0x400;
    ++c->back[way == IpEventInject ? (page ? IpBackPageInject : IpBackKickInject) :
                                     (page ? IpBackPageRerun : IpBackKickRerun)];
#endif
#if HV_IP_DELIVERY == 2 /* the negative image delivery-stop: as it was before ip_event.h */
    if (way == IpEventRerun) return (event & 0xff) == 1 ? "EXIT IN DEBUG EXCEPTION" : "EXIT IN SOFTWARE INTERRUPT";
#endif
    if (way == IpEventRerun && ip_hv->reruns < IpRerunsTold && _InterlockedIncrement(&ip_hv->reruns) <= IpRerunsTold) {
        ip_field("HV:IP:RERUN:CPU=", c->index); ip_field(":CODE=", ip_vmcb64(v, 0x070));
        ip_field(":INT=", ip_vmcb64(v, 0x088)); ip_field(":RIP=", ip_vmcb64(v, 0x578));
        ip_field(":NEXT=", ip_vmcb64(v, 0x0c8)); ip_out("\r\n");
    }
#if HV_IP_DELIVERY == 3 /* delivery-twice: as an interrupt (p. 1017), and then the instruction */
    if (way == IpEventRerun) ip_vmcb_put64(v, 0x0a8, 0x80000000u | (event & 0xff));
#elif HV_IP_DELIVERY == 4 /* delivery-lost: behind the instruction, and no event */
    if (way == IpEventRerun) ip_vmcb_put64(v, 0x578, ip_vmcb64(v, 0x578) + ((event >> 8 & 7) == 4 ? 2 : 1));
#endif
    return 0;
}

/** A nested page fault. The guest's own ones cannot occur but at the pages of hidden PCI
 * functions, and at the page of the APIC, which is read-only with several processors unless
 * all of them are in the guest: carry the store out, or the message in it. On an open page the
 * store came by a translation from before the opening, and is carried out in the same way; the
 * flush ends that translation.
 * With HV_IP_IOMMU a write to the registers of the unit is lost, as one to a hidden function.
 * With HV_VIEWS the page of a watched top table comes first: the processor goes on in the other
 * root, and an event whose delivery has walked that table is delivered again. Before that, with
 * HV_TRACKS, the pages of ip_tracking.h: also there an event is delivered again.
 * @return also "VIEW FAULT IN W": the root that has just been loaded lets the access through, and the
 *         processor still has the translation of the one before, though ip_view_gate() saw the flush;
 *         "NESTED FAULT": at any other page; and before all of these "EXIT DURING DELIVERY":
 *         at whatever page, the access was one of the delivery of an event, to its frame, a gate,
 *         a descriptor or the TSS. It is not that of the instruction at RIP, which would be
 *         carried out instead. */
static const char *ip_exit_store(IpCpu *c)
{
    const IpHv *hv = ip_hv;
    IpApicStore store;
    int out = 1;
#if HV_IP_DELIVERY || HV_IP_VIEW
    if (c->armed && (ip_vmcb64(c->vmcb, 0x080) & ~UINT64_C(0xfff)) == c->armed) {
        const char *gone = ip_arm(c, 0, 0);
        return gone ? gone : ip_resume(c);
    }
#endif
#if HV_TRACKS
    const char *tracked;
    if (ip_track_exit(c, &tracked)) return tracked;
#endif
#if HV_VIEWS
    switch (ip_view_fault(c->vmcb, &hv->map, &hv->view, &c->view)) {
    case IpViewGoes:
#if HV_IP_VIEW != 3 /* view-no-flush */
        ip_flush(c);
#endif
        if (ip_view_many(&c->view)) (void)ip_watch(c, 0, IpViewOverOutside); /* tried again if an INIT comes first */
        return ip_resume(c);
    case IpViewStale: return "VIEW FAULT IN W";
    case IpViewNo: break;
    }
#endif
    if (ip_vmcb32(c->vmcb, 0x088) >> 31) return "EXIT DURING DELIVERY";
    if (ip_pci_by_memory(&hv->hide, ip_vmcb64(c->vmcb, 0x080))) return ip_exit_pci_store(c);
#if HV_IP_IOMMU
    if (ip_unit_register(&hv->unit, ip_vmcb64(c->vmcb, 0x080))) return ip_exit_pci_store(c);
#endif
#if HV_IP_LINK
    const char *shut;
    if (ip_exit_shut_store(c, &shut)) return shut;
#endif
    if (hv->cpus == 1 || (ip_vmcb64(c->vmcb, 0x080) & ~UINT64_C(0xfff)) != hv->apic) return "NESTED FAULT";
    if (c->x2) return "APIC PAGE IN X2APIC MODE";
    const char *why = ip_apic_store(c->vmcb, &c->bank, &store);
    if (!why && store.offset == IpApicIcrLow) why = ip_message(c, store.value, ip_apic_read(c, IpApicIcrHigh) >> 24, &out);
    if (why || c->sx) return why;
    if (out) ip_apic_write(c, store.offset, store.value);
    if (ip_smp_page_open(&hv->board)) ip_flush(c);
    return ip_done(c, store.next);
}

/** Take the NMI that ended the guest: it "is still pending" (Table 15-13, p. 1021).
 * @param before c->nmis at the exit. A wait for the log may have taken it since. */
static const char *ip_exit_nmi(IpCpu *c, uint32_t before)
{
    for (unsigned n = 0; c->nmis == before; ++n) {
        if (n == IpNmiWindows) return "NMI NOT TAKEN";
        ip_let_in(c);
    }
    return ip_resume(c);
}

static const char *ip_exit_msr(IpCpu *c, uint64_t next)
{
    IpHv *hv = ip_hv;
    IpBank *b = &c->bank;
    uint8_t *v = c->vmcb;
    const int write = ip_vmcb64(v, 0x078) & 1;
    const uint32_t msr = (uint32_t)b->rcx;
    uint64_t value = (uint64_t)(uint32_t)b->rdx << 32 | (uint32_t)ip_vmcb64(v, 0x5f8);
#if HV_SITES
    const char *debug;
    if (c->debug.held && ip_exit_debug_msr(c, msr, write, value, next, &debug)) return debug;
#endif
#if HV_IP_LINK
    if (write && msr == 0xc0010058u) return ip_exit_link_base(c, value, next);
#endif
    /* Before it is carried out: the machine may not come back from it. */
    if (write && !ip_msr_find(msr)) {
        const uint32_t n = (uint32_t)_InterlockedIncrement(&hv->unlisted);
        if (ip_gets_line(n)) {
            ip_field("HV:IP:MSRNEW:MSR=", msr); ip_field(":VALUE=", value); ip_field(":RIP=", ip_vmcb64(v, 0x578));
            ip_field(":N=", n); ip_out("\r\n");
            if (c->sx) return 0; /* an INIT cut the line, or came in it: before this instruction */
        }
    }
    switch (ip_msr_exit(&hv->cpu, &c->guest, v, msr, write, &value)) {
    case IpMsrNext:
        if (!write) {
#if HV_FAULT_IP == 3
            if (msr == 0xc0000080u) value |= IpEferSvme;
#endif
            ip_vmcb_put64(v, 0x5f8, (uint32_t)value);
            b->rdx = value >> 32;
        }
        return ip_done(c, next);
    case IpMsrGp:
        return ip_refuse_msr(c, msr, write, value);
    case IpMsrEferSet:
        ip_flush(c);
        if (hv->left && !hv->kernel) {
            hv->kernel = 1;
            ip_field("HV:IP:KERNEL:EFER=", value); ip_field(":RIP=", ip_vmcb64(v, 0x578)); ip_out("\r\n");
        }
        return ip_done(c, next);
    case IpMsrTscSet:
        return ip_done(c, next);
    case IpMsrApicBase:
        return ip_exit_apic_base(c, value, next);
    case IpMsrIcr: {
        int out = 1;
        const char *why = hv->cpus > 1 ? ip_message(c, (uint32_t)value, (uint32_t)(value >> 32), &out) : 0;
        if (why || c->sx) return why;
        _mm_mfence(); /* WRMSR of an x2APIC register does not serialize (p. 1153) */
        if (out && ip_msr_write(msr, value)) return ip_refuse_msr(c, msr, 1, value);
        c->guest.icr = value;
        return ip_done(c, next);
    }
    case IpMsrMtrr:
        return ip_exit_mtrr(c, msr, value, next);
    case IpMsrMtrrOn:
        return ip_exit_mtrr_on(c, value, next);
    case IpMsrMtrrOff:
        ip_flush(c);
        ip_tell(c, "HV:IP:MTRROFF:HELD=", value);
        return ip_done(c, next);
    case IpMsrMicrocode:
        ip_tell(c, "HV:IP:MICROCODE:DROPPED=", value);
        return ip_done(c, next);
    case IpMsrPState:
        ip_tell(c, "HV:IP:P0:WRITTEN=", value);
        return ip_done(c, next);
    }
    return "MSR RESULT";
}

/** Every exit form B has. NULL: enter again, or leave if c->sx is set.
 * @param nmis c->nmis at the exit. */
static const char *ip_exit_one(IpCpu *c, uint32_t nmis)
{
    const IpHv *hv = ip_hv;
    uint8_t *v = c->vmcb;
    const uint64_t code = ip_vmcb64(v, 0x070), info1 = ip_vmcb64(v, 0x078), next = ip_vmcb64(v, 0x0c8);
    const char *why;
#if HV_TRACKS
    /* Before the exits of a hit, which has the same 60h: ip_listen_entry() has seen to it that one
     * exit does for both. */
    if (ip_listen_exit(v, &c->listen, code)) {
#if HV_ORDERS
        if (!c->index && hv->hears) ++ip_hv->heard.listened;
#endif
        return ip_resume(c);
    }
#endif
    if (hv->cpus > 1) switch (code) {
    case 0x61: return ip_exit_nmi(c, nmis);
    case 0x74: return 0; /* the IRET of the guest's NMI handler: ip_smp_nmi_exit() has seen it */
    }
#if HV_SITES
    /* Also while a site only waits for a register: ip_debug_intercepts() watches DR7 then. */
    if (c->debug.watch && code >= 0x20 && code <= 0x3f) return ip_exit_dr(c, code, info1, next);
    if (c->debug.held) {
        if (code == 0x41) return ip_exit_breakpoint(c);
        if (code == 0x60) return ip_resume(c); /* from the entry behind a hit: the interrupt is let in now */
    }
#endif
    switch (code) {
#if HV_VIEWS
    case 0x13:
        if (!c->view.in) break; /* nobody has asked for it */
        return ip_exit_cr3(c, info1, next);
#endif
    case 0x76: /* INVD: what the hypervisor has in the caches must not be lost */
        __wbinvd();
        return ip_done(c, next);
    case 0x7b: {
        if (ip_pci_port_mine(&hv->hide, info1)) return ip_exit_pci_port(c, info1);
#if HV_IP_LINK
        const uint32_t block = ip_shut_sleep_block(&hv->sleep, (uint32_t)(info1 >> 16) & 0xffff, (uint32_t)(info1 >> 4) & 7);
        if (block < hv->sleep.blocks) return ip_exit_pm1(c, info1, block);
#endif
        uint64_t rax = ip_vmcb64(v, 0x5f8);
        const int taken = ip_log_take_lock();
        if (!taken && ip_in_haste(c)) return 0;
        why = ip_port_exit(info1, &ip_log.guest, ip_log.base, ip_log.ports, &rax);
        ip_log_give(taken);
        if (why) return why;
#if HV_FAULT_IP == 8
        StockIoio io; /* the negative image port-ones: every IN reads ones, as before ip_uart.h */
        if (!stock_ioio_decode(info1, &io) && io.in) rax |= (UINT64_C(1) << 8 * io.bytes) - 1;
#endif
        ip_vmcb_put64(v, 0x5f8, rax);
        return ip_done(c, ip_vmcb64(v, 0x080));
    }
    case 0x7c: return ip_exit_msr(c, next);
    case 0x7f: return "GUEST SHUTDOWN";
    case 0x81:
#if HV_IP_VIEW
        if (v[0x4cb] == 3) {
            ip_view_mark(v, &c->view);
            return ip_done(c, next);
        }
#endif
        if (ip_exit_call(c) || ip_exit_wire(c)) return ip_done(c, next);
        return ip_exit_fault(v, IP_EVENT_UD);
    case 0x400: return ip_exit_store(c);
    case ~UINT64_C(0): return "INVALID VMCB";
    }
    switch (ip_exit_svm(code, hv->admit.unlocked)) {
    case IpSvmUd: return ip_exit_fault(v, IP_EVENT_UD);
    case IpSvmNop: return ip_done(c, next);
    case IpSvmSkinit:
        ip_tell(c, "HV:IP:SKINIT:RIP=", ip_vmcb64(v, 0x578));
        return ip_exit_fault(v, IP_EVENT_UD);
    case IpSvmNone: break;
    }
    return "UNLISTED EXIT";
}

int IpExit(IpStart *start)
{
    IpHv *hv = ip_hv;
    IpCpu *c = ip_cpu_of(start);
    IpSmpCpu *s = &hv->smp[c->index];
    uint8_t *v = c->vmcb;
    const uint32_t nmis = c->nmis;
#if HV_ORDERS
    c->outside.exited = c->dark = __rdtsc();
#endif
    HV_LOG_PARTS( ip_parts_exit(&c->parts, c->outside.exited); );
    if (hv->cpus > 1) {
#if !HV_ORDERS /* not in an if: that changes the order in which cl lays out the constants of other images */
        c->dark = __rdtsc();
#endif
        /* A message that the guest has sent itself has to be out before a closing counts this
         * processor as outside. */
        const int sent = !ip_smp_page_open(&hv->board) || ip_apic_idle(c);
        ip_smp_left(s);
        if (hv->board.stop) ip_halt(c);
        if (!sent) ip_stop("ICR BUSY");
        ip_smp_nmi_exit(s, v);
        /* #SX: an INIT, which is "no longer pending" (p. 1021). The state makes its step before
         * any output: a window there answers a processor that closes the xAPIC page, and the
         * answer says that no INIT is hidden here. */
        if (ip_vmcb64(v, 0x070) == 0x5e) IpHostInit();
    }
    ++c->exits;
    ip_exit_begin(v);
#if HV_VIEWS
    ip_view_exit(v, &c->view);
#endif
#if HV_SITES
    if (c->debug.number && ip_debug_exit(v, &c->debug, ip_vmcb64(v, 0x070), c->bank.rcx)) ip_hit_interrupted(c);
#endif
    /* Not at a VMMCALL: the loader and the fixture send one line of text with several. Not at a hit,
     * which never waits for the port, nor at an interrupt that ends one or is listened for (60h, 64h):
     * those say nothing of the guest. Not behind an INIT: the page is closed first, and the first
     * piece of a line would hold that up. */
    const uint64_t code = ip_vmcb64(v, 0x070);
    if (!c->sx && c->exits >= 4096 && !(c->exits & (c->exits - 1)) && code != 0x81 && code != 0x41 &&
        code != 0x60 && code != 0x64) {
        ip_field("HV:IP:EXITS=", c->exits); ip_field(":CODE=", code);
        ip_field(":INFO1=", ip_vmcb64(v, 0x078)); ip_field(":RCX=", c->bank.rcx);
        ip_field(":RIP=", ip_vmcb64(v, 0x578)); ip_field(":CR3=", ip_vmcb64(v, 0x550)); ip_out("\r\n");
    }
    HV_LOG_PARTS( ip_part(c, IpPartExit); );
    /* The exit was an INIT, or one was taken in that output: it came before the instruction that
     * made the exit. */
    const char *why = c->sx ? 0 : ip_exit_one(c, nmis);
    if (why) ip_stop(why);
    HV_LOG_PARTS( ip_part(c, IpPartDone); );
#if HV_TRACKS
    ip_track_look(c);
#endif
    HV_LOG_PARTS( ip_part(c, IpPartLook); );
#if HV_ORDERS
    if (!c->index) ip_serial_look(c);
#endif
    HV_LOG_PARTS( ip_part(c, IpPartOrder); );
#if HV_UNIT_PORT
    /* As for ip_serial_look(): not behind an INIT, not in the middle of a line, not at a hit. */
    if (!c->index && !c->sx && !c->used && code != 0x41) {
        const char *dma = ip_unit_look(&ip_hv->unit, &ip_hv->clock, 1);
        if (dma) ip_stop(dma);
    }
#endif
    return ip_enter(c);
}
#endif
