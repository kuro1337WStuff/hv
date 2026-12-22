/** @file TSC probe: what a guest reads when the RDTSC intercept is clear, how
 * far the processors' TSCs are apart, and whether a guest's timer interrupt
 * arrives during a loop (build.cmd l1-stock-uefi <preset> tsc-probe).
 *
 * A fixture image, not a board to run an operating system on. The board is
 * unchanged except that its one vCPU starts in tsc_probe_guest.asm instead of
 * at the OVMF reset vector, and that for the length of one probe case the
 * VMCB may differ from the policy: the RDTSC intercept (00Ch bit 14) cleared
 * and TSC_OFFSET (050h) set. Both are changed after the per-entry gate and put
 * back right after #VMEXIT. In between, stock_switch_fp_ready() (inside
 * stock_switch_enter) reads word 00Ch for other bits and does not test bit 14.
 * The guest only executes instructions and hands values back with VMMCALL;
 * every judgement and every serial line is here.
 *
 * AMD APM vol. 2 (24593 Rev. 3.46) §15.5.1 p. 987: TSC_OFFSET is "an offset
 * to add when the guest reads the TSC" and "is cleared when the guest exits
 * back to the host", so the host's own RDTSC reads the counter without it.
 * §15.9 Table 15-7 p. 998: exceptions precede the RDTSC intercept. §15.15.3
 * p. 1012: the offset and the intercepts are one clean bit; the run loop
 * clears every clean bit before each entry. The guest value is scaled by the
 * TSC ratio MSR before the offset is added; the board does not write it and
 * its reset value is 1.0 (§15.30.5 p. 1072), so OFFSET expects host + offset.
 * The guest value there is P0 frequency * TSCRatio * t + VMCB.TSC_OFFSET +
 * (last value written) * TSCRatio; OFFSET:PASS does not show a ratio of
 * exactly 1, since with one close enough to 1 the value can still lie between
 * the two host readings. An SNP guest with Secure TSC does not use the offset (§15.36.18
 * p. 1107); the board runs none. RDTSC is not serializing (vol. 3,
 * 24594 Rev. 3.39, p. 1769); each reading here is fenced by LFENCE, which is
 * dispatch serializing where CPUID Fn8000_0021_EAX[LFenceAlwaysSerializing]
 * (bit 2) = 1 (vol. 3 pp. 1548 and 2002; printed as LFS).
 *
 * The cases, three of each kind, and what HV_TSC_PROBE = 2 (the negative
 * image) does to each so that it fails by name:
 *
 *  - TSC, offset 0, +2^48 and minus the host TSC (the guest then reads near
 *    zero): one VMRUN with the intercept clear, in which the guest reads the
 *    TSC. NOEXIT passes when no RDTSC exit was taken; OFFSET passes when the
 *    host reading after #VMEXIT is not below the one before VMRUN and the
 *    value lies between the two, plus the offset. Negative: offset 0 keeps the intercept (NOEXIT and
 *    OFFSET fail); the other two write an offset 2^40 above the one judged
 *    (OFFSET fails).
 *  - TIMER: the guest arms a one-shot of its local APIC and runs a loop of a
 *    given number of turns that ends early when the handler has run. NOEXIT:
 *    a loop without any exit. TRAPPED: a loop of RDTSC with the intercept, as
 *    the board is today; the handler has to run, PASS or FAIL. FREE: the same
 *    loop with the intercept clear. NOEXIT and FREE only report: a loop that
 *    ends without the interrupt is a result. Negative: the timer is masked,
 *    so TRAPPED fails.
 *  - SMP (with +smp): each processor against the first, see
 *    stock_tsc_skew_add(). Negative: the other processor adds 2^40 to what it
 *    reads, so DISAGREE is printed.
 *
 * Serial lines, at most one per case and one per processor, never switched:
 *   HV:TSCP:CPU0:INV=<TscInvariant>:LFS=<LFENCE always serializing>
 *   HV:TSCP:NOEXIT:PASS|FAIL:CASE=<0..2>:RDTSCEXITS=<n>
 *   HV:TSCP:OFFSET:PASS|FAIL:CASE=<0..2>:O=<offset>:H0=..:G=<guest>:H1=..
 *     :PAIR=<least difference of 16 back-to-back guest RDTSC pairs>:EXITS=<n>
 *     PAIR is an unsigned minimum: a pair whose second reading is the lower
 *     one gives a huge difference and drops out unless all 16 do. It does not
 *     show that the guest's counter never goes back, and nothing judges it.
 *   HV:TSCP:TIMER:NOEXIT:RESULT | TRAPPED:PASS|FAIL | FREE:RESULT
 *     :RAN=<0|1>:TURNS=<done>:BOUND=<turns>:PERIOD=<100 ns>:LOOP=<100 ns>
 *     :TSC=<host ticks>:EXITS=<n>:RDTSCEXITS=<n>[:SHORT]
 *     SHORT: the handler did not run and the loop lasted less than ten
 *     periods, so the case shows nothing.
 *   HV:TSCP:SMP:AGREE|DISAGREE|NOANSWER:CPU=<slot>:APIC=<id>[:INV=..:LFS=..]
 *     :LO=..:HI=..:WIDTH=..:ROUNDS=..:BACK=<n>
 *     INV and LFS are absent for a processor that never ran its side: its
 *     bits were not read. The bounds of stock_tsc_skew_add() need the readings
 *     of a round to be taken in program order: with LFS=0 on either processor
 *     (the first one's is on the CPU0 line, printed later) that is not shown,
 *     and AGREE and DISAGREE are not statements about ordered readings.
 *   HV:TSCP:DONE:FAIL=<failed judgements>:PEERS=<processors measured against
 *     the first>, then HV:STOCK:STOP:TSC PROBE COMPLETE
 * All values are hexadecimal; LO and HI are two's complement. A run of an
 * +smp image on n processors is complete only with PEERS = n - 1. No probe
 * line states n: take it from the machine's configuration, or build +boot,
 * whose HV:SMP:ROSTER line gives the processors bring-up will try (CPUS=, at
 * most STOCK_SMP_MAX_CPUS; OVERFLOW= counts those beyond that, X2ONLY= those
 * that need x2APIC). A processor that is not tried (bring-up refused, AP start
 * ended on the clock, not in the roster) gets no HV:TSCP:SMP line, and FAIL
 * can still be 0.
 *
 * A VMMCALL that is no probe command is answered as on the board (#UD), which
 * ends in HV:TSCP:TRAP:FRAME=.. and the stop "TSC PROBE TRAP". FRAME is the
 * quadword at the guest handler's RSP on entry: the interrupted RIP, or the
 * error code for a vector that pushes one. No vector number is printed.
 *
 * Needs from the includer: fixed_vmcb.h, stock_cpu_exit.h, stock_uart(),
 * stock_uart_hex() and hv_config.h. Host tests: lab/tests/stock_tsc_probe_test.c
 * (this file), stock_tsc_probe_guest_test.py (the guest),
 * stock_tsc_probe_loop_test.c (the run loop's two hooks) and
 * stock_tsc_probe_smp_test.c (the two bring-up hooks). */
#ifndef HV_STOCK_TSC_PROBE_H
#define HV_STOCK_TSC_PROBE_H
#include <stdint.h>
#include <intrin.h>

/** VMMCALL commands of the guest, in RAX (tsc_probe_guest.asm). */
enum {
    StockTscCallRead = 1,   /**< RCX = case: the next VMRUN is the measured one */
    StockTscCallReadDone,   /**< RDX = the guest's TSC value, R8 = least pair difference */
    StockTscCallTimer,      /**< RCX = case; returns RDX = turns, R8 = initial count, R9 = LVT timer */
    StockTscCallTimerDone,  /**< RCX = the handler ran, RDX = turns left */
    StockTscCallDone,
    StockTscCallTrap        /**< RCX = quadword at the handler's RSP: interrupted RIP or error code */
};
enum { StockTscCases = 3, StockTscRounds = 1000 };
enum { StockTscTimerNoExit = 0, StockTscTimerTrapped, StockTscTimerFree };
/** In StockTscBox.facts: the processor has read its bits 0 and 1. */
enum { StockTscFactsRead = 4 };

#define STOCK_TSC_INTERCEPT     (1u << 14)          /* VMCB 00Ch: RDTSC */
#define STOCK_TSC_VMCB_OFFSET   0x050u
#define STOCK_TSC_PLUS          (UINT64_C(1) << 48) /* the offset of case 1 */
#define STOCK_TSC_WRONG         (UINT64_C(1) << 40) /* what the negative image adds */
#define STOCK_TSC_VECTOR        0x42u
#define STOCK_TSC_TIMER_COUNT   1000000u            /* one-shot: 1 ms of the board's 1 ns per count */
#define STOCK_TSC_TIMER_PERIOD  10000u              /* the same in 100 ns units */
_Static_assert(STOCK_TSC_TIMER_COUNT == STOCK_TSC_TIMER_PERIOD * 100u,
               "the timer count (1 ns each) must last STOCK_TSC_TIMER_PERIOD units of 100 ns");
#ifndef STOCK_TSC_POLLS
#define STOCK_TSC_POLLS         (UINT64_C(1) << 32) /* a processor that does not answer is given up */
#endif

/** Loop bounds by timer case. The loop without exit is about a cycle or two a
 * turn; a trapped turn is an exit; a free turn is one RDTSC, unless the
 * hypervisor underneath exits for it. LOOP in the line says what it was. */
static inline UINT32 stock_tsc_turns(UINT32 which)
{
    return which == StockTscTimerNoExit ? 1u << 30 : which == StockTscTimerTrapped ? 1u << 20 : 1u << 23;
}

typedef struct {
    UINT32 active;           /**< a case is measured: change the VMCB around each VMRUN */
    UINT32 which;            /**< case number of its kind */
    UINT32 free_tsc;         /**< this case runs with the RDTSC intercept clear */
    UINT64 offset;           /**< offset the value is judged against */
    UINT64 vmcb_offset;      /**< offset written to the VMCB */
    UINT64 h0, h1;           /**< host TSC before the first VMRUN, after the last #VMEXIT */
    UINT64 exits, rdtsc_exits;
    UINT64 ref0;             /**< board clock when the case began, 100 ns */
    UINT32 failed;           /**< judgements that failed, over the whole run */
    UINT32 peers;            /**< processors that answered every round */
    UINT32 facts_said;
} StockTscProbe;
static StockTscProbe stock_tsc_probe;

static inline UINT64 stock_tsc_now(void)
{
    _mm_lfence();
    const UINT64 t = __rdtsc();
    _mm_lfence();
    return t;
}

/** Bit 0 TscInvariant (Fn8000_0007_EDX[8], vol. 3 p. 1983), bit 1
 * LfenceAlwaysSerializing (Fn8000_0021_EAX[2]) of the calling processor. */
static inline UINT32 stock_tsc_facts(void)
{
    int r[4];
    UINT32 facts = 0;
    __cpuid(r, (int)0x80000000u);
    const UINT32 top = (UINT32)r[0];
    if (top >= 0x80000007u) { __cpuid(r, (int)0x80000007u); facts |= ((UINT32)r[3] >> 8) & 1u; }
    if (top >= 0x80000021u) { __cpuid(r, (int)0x80000021u); facts |= (((UINT32)r[0] >> 2) & 1u) << 1; }
    return facts;
}

static inline void stock_tsc_kv(const char *key, UINT64 value) { stock_uart(key); stock_uart_hex(value); }

/** Directly before VMRUN, after the per-entry gate. */
static inline void stock_tsc_probe_enter(UINT8 *vmcb)
{
    StockTscProbe *p = &stock_tsc_probe;
    if (!p->active) return;
    if (p->free_tsc) FIELD(UINT32, Intercepts) &= ~STOCK_TSC_INTERCEPT;
    FIELD(UINT64, STOCK_TSC_VMCB_OFFSET) = p->vmcb_offset;
    if (!p->exits) p->h0 = stock_tsc_now();
}

/** Directly after #VMEXIT: count it and put the VMCB back. */
static inline void stock_tsc_probe_exit(UINT8 *vmcb)
{
    StockTscProbe *p = &stock_tsc_probe;
    if (!p->active) return;
    p->h1 = stock_tsc_now();
    ++p->exits;
    if (FIELD(UINT64, ExitCode) == 0x6e) ++p->rdtsc_exits;
    FIELD(UINT32, Intercepts) |= STOCK_TSC_INTERCEPT;
    FIELD(UINT64, STOCK_TSC_VMCB_OFFSET) = 0;
}

static inline void stock_tsc_probe_begin(StockTscProbe *p, UINT32 which, UINT64 ref_now)
{
    p->active = 1; p->which = which;
    p->exits = p->rdtsc_exits = 0;
    p->h0 = p->h1 = 0;
    p->ref0 = ref_now;
}

static inline void stock_tsc_report_read(StockTscProbe *p, UINT64 value, UINT64 pair)
{
    const int noexit = !p->rdtsc_exits;
    /* The offset is taken out modulo 2^64, so a value it wrapped is judged
     * right. h0 and h1 are two readings of one host counter: h1 below h0 is a
     * counter that went back, and h1 - h0 would then admit nearly any value. */
    const int inside = p->h1 >= p->h0 && value - p->offset - p->h0 <= p->h1 - p->h0;
    stock_tsc_kv(noexit ? "HV:TSCP:NOEXIT:PASS:CASE=" : "HV:TSCP:NOEXIT:FAIL:CASE=", p->which);
    stock_tsc_kv(":RDTSCEXITS=", p->rdtsc_exits); stock_uart("\r\n");
    stock_tsc_kv(inside ? "HV:TSCP:OFFSET:PASS:CASE=" : "HV:TSCP:OFFSET:FAIL:CASE=", p->which);
    stock_tsc_kv(":O=", p->offset); stock_tsc_kv(":H0=", p->h0); stock_tsc_kv(":G=", value);
    stock_tsc_kv(":H1=", p->h1); stock_tsc_kv(":PAIR=", pair); stock_tsc_kv(":EXITS=", p->exits);
    stock_uart("\r\n");
    p->failed += !noexit + !inside;
}

static inline void stock_tsc_report_timer(StockTscProbe *p, int ran, UINT64 left, UINT64 ref_now)
{
    const UINT64 bound = stock_tsc_turns(p->which), loop = ref_now - p->ref0;
    if (p->which == StockTscTimerTrapped) {
        stock_uart(ran ? "HV:TSCP:TIMER:TRAPPED:PASS" : "HV:TSCP:TIMER:TRAPPED:FAIL");
        p->failed += !ran;
    } else {
        stock_uart(p->which == StockTscTimerNoExit ? "HV:TSCP:TIMER:NOEXIT:RESULT" : "HV:TSCP:TIMER:FREE:RESULT");
    }
    stock_tsc_kv(":RAN=", ran ? 1 : 0); stock_tsc_kv(":TURNS=", bound - left); stock_tsc_kv(":BOUND=", bound);
    stock_tsc_kv(":PERIOD=", STOCK_TSC_TIMER_PERIOD); stock_tsc_kv(":LOOP=", loop);
    stock_tsc_kv(":TSC=", p->h1 - p->h0); stock_tsc_kv(":EXITS=", p->exits);
    stock_tsc_kv(":RDTSCEXITS=", p->rdtsc_exits);
    if (!ran && loop < 10u * STOCK_TSC_TIMER_PERIOD) stock_uart(":SHORT");
    stock_uart("\r\n");
}

/** VMMCALL (81h) of the probe guest, CPL 0.
 * @param ref_now the board clock sample of this exit, 100 ns units.
 * @return advance; terminal "TSC PROBE COMPLETE" for the last command; the
 * board's #UD for anything that is no command. */
static inline StockExitResult stock_tsc_probe_call(UINT8 *vmcb, UINT64 frame[14], UINT64 ref_now)
{
    const char *gate = stock_cpu_insn_gate(vmcb, 0x81);
    if (gate) return stock_exit_terminal(gate, "UNH");
    StockTscProbe *p = &stock_tsc_probe;
    const UINT64 command = FIELD(UINT64, Rax);
    const UINT64 rcx = *stock_cpu_gpr(vmcb, frame, 1), rdx = *stock_cpu_gpr(vmcb, frame, 2);
    switch (command) {
    case StockTscCallRead:
        if (rcx >= StockTscCases) break;
        if (!p->facts_said) {
            const UINT32 facts = stock_tsc_facts();
            stock_tsc_kv("HV:TSCP:CPU0:INV=", facts & 1u); stock_tsc_kv(":LFS=", facts >> 1); stock_uart("\r\n");
            p->facts_said = 1;
        }
        stock_tsc_probe_begin(p, (UINT32)rcx, ref_now);
        p->offset = rcx == 0 ? 0 : rcx == 1 ? STOCK_TSC_PLUS : 0 - stock_tsc_now();
        p->free_tsc = 1;
        p->vmcb_offset = p->offset;
#if HV_TSC_PROBE == 2
        if (rcx == 0) p->free_tsc = 0;
        else p->vmcb_offset = p->offset + STOCK_TSC_WRONG;
#endif
        return stock_exit_advance();
    case StockTscCallReadDone:
        if (!p->active) break;
        stock_tsc_report_read(p, rdx, *stock_cpu_gpr(vmcb, frame, 8));
        p->active = 0;
        return stock_exit_advance();
    case StockTscCallTimer:
        if (rcx >= StockTscCases) break;
        stock_tsc_probe_begin(p, (UINT32)rcx, ref_now);
        p->offset = p->vmcb_offset = 0;
        p->free_tsc = rcx == StockTscTimerFree;
        *stock_cpu_gpr(vmcb, frame, 2) = stock_tsc_turns((UINT32)rcx);
        *stock_cpu_gpr(vmcb, frame, 8) = STOCK_TSC_TIMER_COUNT;
        *stock_cpu_gpr(vmcb, frame, 9) = STOCK_TSC_VECTOR | (HV_TSC_PROBE == 2 ? 0x10000u : 0);
        return stock_exit_advance();
    case StockTscCallTimerDone:
        if (!p->active) break;
        stock_tsc_report_timer(p, rcx != 0, rdx, ref_now);
        p->active = 0;
        return stock_exit_advance();
    case StockTscCallDone:
        stock_tsc_kv("HV:TSCP:DONE:FAIL=", p->failed); stock_tsc_kv(":PEERS=", p->peers); stock_uart("\r\n");
        return stock_exit_terminal("TSC PROBE COMPLETE", 0);
    case StockTscCallTrap:
        stock_tsc_kv("HV:TSCP:TRAP:FRAME=", rcx); stock_uart("\r\n");
        return stock_exit_terminal("TSC PROBE TRAP", 0);
    }
    return stock_exit_vmmcall();
}

/* ---- one processor against the first (+smp) ---- */

/** Shared words of one processor and the first. `turn` is 2i+1 while the
 * first waits for the answer of round i and 2i+2 once it is there. */
typedef struct {
    volatile long turn;
    volatile UINT64 answer;
    volatile UINT32 facts;
} StockTscBox;

typedef struct {
    INT64 lo, hi;            /**< bounds of (TSC of the processor) - (TSC of the first) */
    UINT64 width;            /**< narrowest single round */
    UINT32 rounds, back;     /**< rounds done; rounds that handed a value backwards */
} StockTscSkew;

static inline void stock_tsc_skew_cold(StockTscSkew *s)
{
    s->lo = INT64_MIN; s->hi = INT64_MAX; s->width = UINT64_MAX; s->rounds = s->back = 0;
}

/** One round: the first processor read `a`, the other read `b` after it saw
 * that, the first read `c` after it saw `b`. In real time the three are in
 * this order, so with d = TSC_other - TSC_first: b - c <= d <= b - a. A value
 * handed over that the receiver's next reading is below (b < a or c < b) is
 * what the guest would see as time going backwards. The order of the readings
 * rests on LFENCE being dispatch serializing on both processors (LFS=1). */
static inline void stock_tsc_skew_add(StockTscSkew *s, UINT64 a, UINT64 b, UINT64 c)
{
    const INT64 lo = (INT64)(b - c), hi = (INT64)(b - a);
    if (lo > s->lo) s->lo = lo;
    if (hi < s->hi) s->hi = hi;
    if (c - a < s->width) s->width = c - a;
    ++s->rounds;
    s->back += hi < 0 || lo > 0;
}

/** The other processor's side: answer StockTscRounds requests, then return.
 * Gives up when a request does not come (STOCK_TSC_POLLS). */
static inline void stock_tsc_probe_respond(StockTscBox *box)
{
    box->facts = stock_tsc_facts() | StockTscFactsRead;
    for (long i = 0; i < StockTscRounds; ++i) {
        for (UINT64 polls = 0; box->turn != 2 * i + 1;) if (++polls == STOCK_TSC_POLLS) return;
        _ReadWriteBarrier();
        UINT64 b = stock_tsc_now();
#if HV_TSC_PROBE == 2
        b += STOCK_TSC_WRONG;
#endif
        box->answer = b;
        _ReadWriteBarrier();
        box->turn = 2 * i + 2;
    }
}

/** The first processor's side. s->rounds is short of StockTscRounds when an
 * answer did not come. */
static inline void stock_tsc_probe_measure(StockTscBox *box, StockTscSkew *s)
{
    stock_tsc_skew_cold(s);
    for (long i = 0; i < StockTscRounds; ++i) {
        const UINT64 a = stock_tsc_now();
        _ReadWriteBarrier();
        box->turn = 2 * i + 1;
        for (UINT64 polls = 0; box->turn != 2 * i + 2;) if (++polls == STOCK_TSC_POLLS) return;
        _ReadWriteBarrier();
        const UINT64 c = stock_tsc_now();
        stock_tsc_skew_add(s, a, box->answer, c);
    }
}

/** One line for processor `slot`; counts anything but AGREE as a failure. */
static inline void stock_tsc_probe_peer(UINT64 slot, UINT32 apic_id, UINT32 facts, const StockTscSkew *s)
{
    const int answered = s->rounds == StockTscRounds, agree = answered && !s->back;
    stock_tsc_kv(!answered ? "HV:TSCP:SMP:NOANSWER:CPU=" : agree ? "HV:TSCP:SMP:AGREE:CPU="
                                                                : "HV:TSCP:SMP:DISAGREE:CPU=", slot);
    stock_tsc_kv(":APIC=", apic_id);
    if (facts & StockTscFactsRead) { stock_tsc_kv(":INV=", facts & 1u); stock_tsc_kv(":LFS=", (facts >> 1) & 1u); }
    stock_tsc_kv(":LO=", (UINT64)s->lo); stock_tsc_kv(":HI=", (UINT64)s->hi); stock_tsc_kv(":WIDTH=", s->width);
    stock_tsc_kv(":ROUNDS=", s->rounds); stock_tsc_kv(":BACK=", s->back);
    stock_uart("\r\n");
    stock_tsc_probe.failed += !agree;
    stock_tsc_probe.peers += answered;
}
#endif
