/** @file Debug register probe: what the processor under the board does with
 * the debug registers and RFLAGS.RF when the board lets its guest have them
 * (build.cmd l1-stock-uefi <preset> dr-probe).
 *
 * A fixture image, not a board to run an operating system on. The one vCPU
 * starts in dr_probe_guest.asm. While a case runs, and only then, three things
 * differ from the board, all changed after the per-entry gate and put back
 * right after #VMEXIT:
 *  - the DR read and write intercepts (VMCB 004h) are clear, except in the
 *    case CONTROL;
 *  - DR7 as the guest left it is kept here, and the board's own code sees
 *    400h: its gates refuse an armed breakpoint at CPL 0;
 *  - in a NATIVE case the #DB intercept (008h bit 1) is clear.
 *
 * It judges nothing: there is no PASS and no FAIL. Each answer has a name,
 * the unexpected ones too, and the raw values stand beside it.
 *
 * What AMD APM vol. 2 (24593 Rev. 3.46, physical pages) says, and what it
 * leaves open. A run shows the platform it ran on, VMware's nested SVM or one
 * AMD processor, and no other:
 *  - VMRUN loads DR6 and DR7 (p. 987). DR0-DR3 are not in its list; only
 *    SEV-ES and SNP guests can have them swapped (p. 1101), and the board runs
 *    none. #VMEXIT disables the host's breakpoints (p. 991), and with GIF = 0
 *    a match is discarded (p. 1015), so the guest's values cannot stop the
 *    board. What a hypervisor underneath does with DR0-DR3: not said.
 *  - An intercepted #DB saves the RIP of the instruction for a fault and of the
 *    next one for a trap, and DR6 and DR7 as its handler would see them
 *    (p. 1004), GD already clear (p. 860).
 *  - RF is 0 in the image a #DB pushes (p. 713). An injected event is treated
 *    "as though" it "had occurred normally" (p. 1016); RF is not named there.
 *  - RF saved at #VMEXIT: p. 990 refers to section 15.7.1, which does not
 *    mention it (pp. 992-993).
 *  - No #DB is taken until the instruction after MOV SS completes (p. 708).
 *    Pending data breakpoint traps "are designed to be checked before
 *    instruction intercepts" (p. 992). Which of the two holds when the
 *    instruction after MOV SS is intercepted: not said.
 *
 * KEEP cases: the guest loads DR0-DR3, executes CPUID, which exits, and reads
 * the four back. ARMED: with all four enabled in DR7, at addresses nothing
 * executes. BOARD-READS: the board reads DR0-DR3 at that exit; BOARD-WRITES:
 * it loads values of its own there.
 *
 * Breakpoint cases, each once INTERCEPTED (the board injects the #DB) and once
 * NATIVE (the processor delivers it):
 *   INSN       instruction breakpoint on a NOP
 *   INSN-EXIT  the same on CPUID, which the board completes
 *   INSN-PAGE  the same on the first byte of a page never executed: the fetch
 *              is a nested page fault. TWICE: RF was lost at that exit
 *   DATA-W, DATA-R   4-byte store and load
 *   IO         I/O breakpoint (CR4.DE) on IN from port 3FDh, which the board
 *              emulates. The board of today adds no match of its own
 *   SS-NOP, SS-EXIT  MOV SS from a watched word, then NOP or CPUID: is the
 *              held trap still there after an exit in between?
 *   INT-STACK  INT 50h whose frame is pushed onto a watched quadword
 *   GD         MOV from DR0 with DR7.GD set. Run last, NATIVE first: with GD
 *              still set in the handler the handler faults too, and the run
 *              ends in HV:DRP:TRAP behind this case's BEGIN line
 *
 * Serial lines, never switched, values hexadecimal:
 *   HV:DRP:HOST:D0=..:D1=..:D2=..:D3=..   the board's registers at the start
 *   HV:DRP:BEGIN=<case>[:INTERCEPTED|:NATIVE]   a stop after it is that case's
 *   HV:DRP:KEEP=<case>:GUEST=<KEPT|ZERO|BOARD|HOST|OTHER>:D0=..:..:D3=..
 *     [:SEEN=<the same words>:D0=..:..:D3=..]
 *     GUEST: what the guest read back; SEEN: what the board read. KEPT is the
 *     guest's own values, BOARD those of BOARD-WRITES, HOST those of the first
 *     line, OTHER a mixture or anything else.
 *   HV:DRP:EXIT:N=..:CODE=..:RFL=..:DR6=..:DR7=..:RIP=..:EII=..
 *     the first StockDrpExits exits of a breakpoint case, as saved in the VMCB
 *   HV:DRP:HIT:N=..:RIP=..:RFL=..:DR6=..:DR7=..
 *     the first StockDrpHits entries of the guest's #DB handler: the pushed RIP
 *     and RFLAGS, DR6 and DR7 as the handler read them
 *   HV:DRP:CASE=<case>:<INTERCEPTED|NATIVE>:HITS=<NONE|ONCE|TWICE|MORE>
 *     :RIP=<WANT|ELSEWHERE|NONE>:RFPUSHED=<SET|CLEAR|NONE>
 *     :RFEXIT=<SET|CLEAR|NONE>:COUNT=..:WANT=..:EXITS=..
 *     RIP and RFPUSHED are of the first entry. WANT is the RIP a processor
 *     pushes. RFEXIT is RFLAGS.RF as saved by the last CPUID or nested page
 *     fault exit among the logged ones; the handler sets RF in its frame, so
 *     CLEAR is a loss only when a HIT came before that exit (the order of the
 *     EXIT lines shows it in an INTERCEPTED case).
 *     The handler disarms DR7 at its fourth entry: MORE is four or more.
 *   HV:DRP:DONE:CASES=<finished>, then HV:STOCK:STOP:DR PROBE COMPLETE
 * An unexpected vector, or a ninth entry of the #DB handler, ends in
 * HV:DRP:TRAP:FRAME=<quadword at the handler's RSP> and "DR PROBE TRAP".
 *
 * The board's DR0-DR3 are put back at COMPLETE and TRAP; after any other stop
 * they are not. One processor only (hv_config.h).
 *
 * Needs from the includer: fixed_vmcb.h, stock_cpu_exit.h, stock_uart(),
 * stock_uart_hex() and hv_config.h. Host tests: lab/tests/stock_dr_probe_test.c
 * (this file) and stock_dr_probe_guest_test.py (the guest). */
#ifndef HV_STOCK_DR_PROBE_H
#define HV_STOCK_DR_PROBE_H
#include <stdint.h>
#include <intrin.h>

/** VMMCALL commands of the guest, in RAX (dr_probe_guest.asm). */
enum {
    StockDrpCallCase = 1, /**< RCX = case word; a KEEP case returns RDX = the DR7 to load */
    StockDrpCallKeep,     /**< RCX, RDX, R8, R9 = DR0-DR3 as read back */
    StockDrpCallHit,      /**< RCX = n from 1, RDX = RIP, R8 = RFLAGS, R9 = DR6, R10 = DR7 */
    StockDrpCallEnd,      /**< RCX = handler entries, RDX = the RIP wanted */
    StockDrpCallDone,
    StockDrpCallTrap      /**< RCX = quadword at the handler's RSP */
};
/** Case word: number, plus one of these. */
enum { StockDrpNative = 0x100, StockDrpKeep = 0x200 };
enum { StockDrpBreaks = 10, StockDrpKeeps = 7, StockDrpExits = 8, StockDrpHits = 4 };

#define STOCK_DRP_GUEST(n) (UINT64_C(0x2a0000001000) + (UINT64)(n) * 0x1000u) /* what the guest loads */
#define STOCK_DRP_BOARD(n) (UINT64_C(0x2b0000001000) + (UINT64)(n) * 0x1000u) /* what the board loads */
#define STOCK_DRP_OFF      0x400u
#define STOCK_DRP_ALL      0x455u /* L0-L3, instruction breakpoints */
#define STOCK_DRP_RF       0x10000u

static const char *const stock_drp_break_names[StockDrpBreaks] = {
    "INSN", "INSN-EXIT", "INSN-PAGE", "DATA-W", "DATA-R", "IO", "SS-NOP", "SS-EXIT", "INT-STACK", "GD" };
static const struct { const char *name; UINT8 open, armed, reads, writes; } stock_drp_keeps[StockDrpKeeps] = {
    {"CONTROL", 0, 0, 0, 0},
    {"PLAIN", 1, 0, 0, 0},        {"PLAIN-ARMED", 1, 1, 0, 0},
    {"BOARD-READS", 1, 0, 1, 0},  {"BOARD-READS-ARMED", 1, 1, 1, 0},
    {"BOARD-WRITES", 1, 0, 0, 1}, {"BOARD-WRITES-ARMED", 1, 1, 0, 1} };

typedef struct { UINT64 code, rflags, dr6, dr7, rip, eii; } StockDrpExit;
typedef struct {
    UINT32 active;            /**< a case runs: change the VMCB around each VMRUN */
    UINT32 word;              /**< its case word */
    UINT32 open, native, reads, writes;
    UINT32 dr_intercepts, exceptions; /**< VMCB 004h and 008h as the entry gate passed them */
    UINT64 dr7;               /**< the guest's DR7 */
    UINT64 host[4], seen[4];
    UINT64 exits;
    StockDrpExit log[StockDrpExits];
    UINT64 first_rip, first_rflags;
    UINT32 host_read, cases;
} StockDrProbe;
static StockDrProbe stock_dr_probe;

static inline void stock_drp_kv(const char *key, UINT64 value) { stock_uart(key); stock_uart_hex(value); }

/* The register number of these intrinsics has to be a constant. */
static inline void stock_drp_read(UINT64 d[4])
{
    d[0] = __readdr(0); d[1] = __readdr(1); d[2] = __readdr(2); d[3] = __readdr(3);
}
static inline void stock_drp_write(const UINT64 d[4])
{
    __writedr(0, d[0]); __writedr(1, d[1]); __writedr(2, d[2]); __writedr(3, d[3]);
}

/** Directly before VMRUN, after the per-entry gate. */
static inline void stock_dr_probe_enter(UINT8 *vmcb)
{
    StockDrProbe *p = &stock_dr_probe;
    if (!p->active) return;
    p->dr_intercepts = FIELD(UINT32, 4);
    p->exceptions = FIELD(UINT32, Exceptions);
    if (p->open) { FIELD(UINT32, 4) = 0; FIELD(UINT64, Dr7) = p->dr7; }
    if (p->native) FIELD(UINT32, Exceptions) = p->exceptions & ~2u;
}

/** Directly after #VMEXIT: log it and put the VMCB back. */
static inline void stock_dr_probe_exit(UINT8 *vmcb)
{
    StockDrProbe *p = &stock_dr_probe;
    if (!p->active) return;
    if (p->exits < StockDrpExits) {
        StockDrpExit *x = &p->log[p->exits];
        x->code = FIELD(UINT64, ExitCode); x->rflags = FIELD(UINT64, Flags);
        x->dr6 = FIELD(UINT64, Dr6); x->dr7 = FIELD(UINT64, Dr7);
        x->rip = FIELD(UINT64, Rip); x->eii = FIELD(UINT64, 0x88);
    }
    ++p->exits;
    FIELD(UINT32, 4) = p->dr_intercepts;
    FIELD(UINT32, Exceptions) = p->exceptions;
    if (p->open) { p->dr7 = FIELD(UINT64, Dr7); FIELD(UINT64, Dr7) = STOCK_DRP_OFF; }
    if (FIELD(UINT64, ExitCode) != 0x72) return;
    if (p->reads) stock_drp_read(p->seen);
    if (p->writes) {
        const UINT64 own[4] = { STOCK_DRP_BOARD(0), STOCK_DRP_BOARD(1), STOCK_DRP_BOARD(2), STOCK_DRP_BOARD(3) };
        stock_drp_write(own);
    }
}

static inline const char *stock_drp_whose(const UINT64 d[4])
{
    unsigned kept = 0, zero = 0, board = 0, host = 0;
    for (unsigned n = 0; n < 4; ++n) {
        kept += d[n] == STOCK_DRP_GUEST(n); zero += !d[n];
        board += d[n] == STOCK_DRP_BOARD(n); host += d[n] == stock_dr_probe.host[n];
    }
    return kept == 4 ? "KEPT" : board == 4 ? "BOARD" : zero == 4 ? "ZERO" : host == 4 ? "HOST" : "OTHER";
}
static inline void stock_drp_four(const UINT64 d[4])
{
    stock_drp_kv(":D0=", d[0]); stock_drp_kv(":D1=", d[1]); stock_drp_kv(":D2=", d[2]); stock_drp_kv(":D3=", d[3]);
}
static inline void stock_drp_case_name(UINT32 word)
{
    stock_uart(stock_drp_break_names[word & 0xffu]);
    stock_uart(word & StockDrpNative ? ":NATIVE" : ":INTERCEPTED");
}

/** @return 0 when `word` is no case. */
static inline int stock_drp_begin(StockDrProbe *p, UINT8 *vmcb, UINT64 word, UINT64 *guest_dr7)
{
    const UINT32 n = (UINT32)word & 0xffu;
    const int keep = (word & StockDrpKeep) != 0;
    if (word & ~(UINT64)(keep ? StockDrpKeep | 0xff : StockDrpNative | 0xff)) return 0;
    if (n >= (keep ? (UINT32)StockDrpKeeps : (UINT32)StockDrpBreaks)) return 0;
    if (!p->host_read) {
        stock_drp_read(p->host); p->host_read = 1;
        stock_uart("HV:DRP:HOST"); stock_drp_four(p->host); stock_uart("\r\n");
    }
    p->active = 1; p->word = (UINT32)word;
    p->open = 1; p->native = !keep && (word & StockDrpNative); p->reads = p->writes = 0;
    p->exits = p->first_rip = p->first_rflags = 0;
    p->dr7 = FIELD(UINT64, Dr7);
    stock_uart("HV:DRP:BEGIN=");
    if (keep) {
        p->open = stock_drp_keeps[n].open; p->reads = stock_drp_keeps[n].reads; p->writes = stock_drp_keeps[n].writes;
        *guest_dr7 = stock_drp_keeps[n].armed ? STOCK_DRP_ALL : STOCK_DRP_OFF;
        stock_uart(stock_drp_keeps[n].name);
    } else {
        stock_drp_case_name(p->word);
    }
    stock_uart("\r\n");
    return 1;
}

static inline void stock_drp_report_keep(StockDrProbe *p, const UINT64 d[4])
{
    stock_uart("HV:DRP:KEEP="); stock_uart(stock_drp_keeps[p->word & 0xffu].name);
    stock_uart(":GUEST="); stock_uart(stock_drp_whose(d)); stock_drp_four(d);
    if (p->reads) { stock_uart(":SEEN="); stock_uart(stock_drp_whose(p->seen)); stock_drp_four(p->seen); }
    stock_uart("\r\n");
}

static inline void stock_drp_report_break(StockDrProbe *p, UINT64 count, UINT64 want)
{
    const char *at_exit = "NONE";
    for (unsigned n = 0; n < p->exits && n < StockDrpExits; ++n) {
        const StockDrpExit *x = &p->log[n];
        if (x->code == 0x72 || x->code == 0x400) at_exit = x->rflags & STOCK_DRP_RF ? "SET" : "CLEAR";
        stock_drp_kv("HV:DRP:EXIT:N=", n); stock_drp_kv(":CODE=", x->code); stock_drp_kv(":RFL=", x->rflags);
        stock_drp_kv(":DR6=", x->dr6); stock_drp_kv(":DR7=", x->dr7); stock_drp_kv(":RIP=", x->rip);
        stock_drp_kv(":EII=", x->eii); stock_uart("\r\n");
    }
    stock_uart("HV:DRP:CASE="); stock_drp_case_name(p->word);
    stock_uart(":HITS="); stock_uart(!count ? "NONE" : count == 1 ? "ONCE" : count == 2 ? "TWICE" : "MORE");
    stock_uart(":RIP="); stock_uart(!count ? "NONE" : p->first_rip == want ? "WANT" : "ELSEWHERE");
    stock_uart(":RFPUSHED="); stock_uart(!count ? "NONE" : p->first_rflags & STOCK_DRP_RF ? "SET" : "CLEAR");
    stock_uart(":RFEXIT="); stock_uart(at_exit);
    stock_drp_kv(":COUNT=", count); stock_drp_kv(":WANT=", want); stock_drp_kv(":EXITS=", p->exits);
    stock_uart("\r\n");
}

/** VMMCALL (81h) of the probe guest, CPL 0.
 * @return advance; terminal "DR PROBE COMPLETE" for the last command; the
 * board's #UD for anything that is no command. */
static inline StockExitResult stock_dr_probe_call(UINT8 *vmcb, UINT64 frame[14])
{
    const char *gate = stock_cpu_insn_gate(vmcb, 0x81);
    if (gate) return stock_exit_terminal(gate, "UNH");
    StockDrProbe *p = &stock_dr_probe;
    const UINT64 rcx = *stock_cpu_gpr(vmcb, frame, 1), rdx = *stock_cpu_gpr(vmcb, frame, 2);
    const UINT64 r8 = *stock_cpu_gpr(vmcb, frame, 8), r9 = *stock_cpu_gpr(vmcb, frame, 9);
    const int keep = (p->word & StockDrpKeep) != 0;
    switch (FIELD(UINT64, Rax)) {
    case StockDrpCallCase: {
        UINT64 dr7 = rdx;
        if (p->active || !stock_drp_begin(p, vmcb, rcx, &dr7)) break;
        *stock_cpu_gpr(vmcb, frame, 2) = dr7;
        return stock_exit_advance();
    }
    case StockDrpCallKeep: {
        const UINT64 d[4] = { rcx, rdx, r8, r9 };
        if (!p->active || !keep) break;
        stock_drp_report_keep(p, d);
        p->active = 0; ++p->cases;
        return stock_exit_advance();
    }
    case StockDrpCallHit:
        if (!p->active || keep) break;
        if (rcx == 1) { p->first_rip = rdx; p->first_rflags = r8; }
        stock_drp_kv("HV:DRP:HIT:N=", rcx); stock_drp_kv(":RIP=", rdx); stock_drp_kv(":RFL=", r8);
        stock_drp_kv(":DR6=", r9); stock_drp_kv(":DR7=", *stock_cpu_gpr(vmcb, frame, 10)); stock_uart("\r\n");
        return stock_exit_advance();
    case StockDrpCallEnd:
        if (!p->active || keep) break;
        stock_drp_report_break(p, rcx, rdx);
        p->active = 0; ++p->cases;
        return stock_exit_advance();
    case StockDrpCallDone:
        if (p->host_read) stock_drp_write(p->host);
        stock_drp_kv("HV:DRP:DONE:CASES=", p->cases); stock_uart("\r\n");
        return stock_exit_terminal("DR PROBE COMPLETE", 0);
    case StockDrpCallTrap:
        if (p->host_read) stock_drp_write(p->host);
        stock_drp_kv("HV:DRP:TRAP:FRAME=", rcx); stock_uart("\r\n");
        return stock_exit_terminal("DR PROBE TRAP", 0);
    }
    return stock_exit_vmmcall();
}
#endif
