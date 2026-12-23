/* hvbench.c - user-mode guest benchmark for Windows x64 (no driver).
 * Runs a fixed set of workloads and prints one machine-readable line per
 * workload: units done and elapsed time from QueryPerformanceCounter and
 * from RDTSC. When the diagnostic wire v5 answers (the lab hypervisor is
 * below Windows) it brackets every workload with the exit-profile
 * operation (slot 33, firmware\stock_exit_profile_wire.h) and prints the
 * per-EXITCODE exit counts and host cycles of that window. Without the
 * hypervisor the same binary prints the same workload lines with arm=nohv.
 *
 * Timing and profiling are separate claims. A profile pass (profile=on)
 * says which exits a workload causes and what they cost the hypervisor; its
 * workload times are taken with the profile hooks running. A timing pass is
 * run with --no-profile, on a hypervisor built with HV_WITH_EXIT_PROFILE=0
 * (firmware\build.cmd l1-stock-uefi debug profile-off) if the hooks
 * themselves are to be excluded: it sends no slot-33 request
 * (profile=off). If slot 33 is refused although it was wanted, the run
 * continues as a timing pass (profile=unavailable).
 *
 * Usage: hvbench.exe [--vmmcall] [--quick] [--no-profile] [--target-ms N] [--batches N] [--only NAME] [log-path]
 *        hvbench.exe --spawn-child   (returns 0 at once: the child that process_spawn starts)
 *   --vmmcall     carry the wire requests by VMMCALL instead of CPUID, for a
 *                 hypervisor that CPUID does not reach. Without a hypervisor
 *                 VMMCALL raises #UD (hvbench.asm), which is arm=nohv; so is a
 *                 VMM that consumes the instruction and leaves R10 as sent.
 *                 The cpuid_* rows are the same with and without it. Both arms
 *                 of a comparison must be given the same (wire_by=)
 *   --quick       5 ms batches, 3 batches, 100 ms idle window, 300 ms of
 *                 vcpu_state_isolation (smoke test)
 *   --no-profile  timing pass: never use the exit-profile operation
 *   --target-ms N calibrate each batch to at least N ms (default 40)
 *   --batches N   timed batches per workload, 1..31 (default 7)
 *   --only NAME   run one workload
 *   log-path      also append every line to this file; a log that cannot
 *                 be opened or flushed to disk is a FAIL
 * Exit code: 0 PASS (either arm), 1 FAIL.
 *
 * Wire requests under the hypervisor, in order (each is one HV:WIRE serial
 * receipt): establish; exit count (slot 32); profile=on only: slot-33
 * requests around every workload; the exit counts of hypercall_ping
 * (slot 32, as many as that row's log line gives as units, plus its
 * calibration); profile=on only: the DUMP request that makes the
 * hypervisor print its HV:XPROF table with MARK=HVBENCH_MARK_END; exit
 * count (slot 32); retire. The retire is sent only after the log file,
 * HVBENCH_END line included, has been flushed to disk, so it is the last
 * thing a run does that a serial watcher can see. The run is complete on
 * the serial side when
 *   profile=on : the HV:XPROF:END line of the dump with that mark is out,
 *                then an accepted exit count and the accepted retire;
 *   otherwise  : an accepted exit count directly followed by the accepted
 *                retire. The sequence number of that count is 2 plus the
 *                hypercall_ping requests sent, so no fixed RCX names it;
 *                the result checker ties the receipts to the logged
 *                counts instead.
 * A watcher counts accepted retire receipts: this program's is the one
 * after hvwire's at logon. One that stops at the first establish/count/
 * retire receipt stops before this program has run.
 *
 * Output (space-separated key=value; one line each):
 *   HVBENCH_RUN   arm, profile state, clocks, CPUID vendor strings, options;
 *                 rev = source revision of this build, rows = size of the
 *                 workload table, windows = RtlGetVersion major.minor.build,
 *                 mem_mb = physical memory, timer = kind of the waitable timer rows,
 *                 wire_by = instruction that carries the wire requests (cpuid or
 *                 vmmcall), in both arms,
 *                 clock_proof=1: this program records the clock checks
 *                 below (the result tools then require every field of them),
 *                 lfence_serializing / tsc_invariant = CPUID Fn8000_0021_EAX[2]
 *                 / Fn8000_0007_EDX[8] as 1 or 0, unknown where the
 *                 processor does not list that leaf (cpuid_flag())
 *   HVBENCH       one per workload: units, qpc_ticks, qpc_hz, qpc_ns,
 *                 tsc_cycles, per-unit p50/min/max over the batches,
 *                 check = sum of the timed batches' check values (see each
 *                 workload) and check_kind = what that value is: value
 *                 (informational: a checksum, a sum or a count of
 *                 successes; any value is legitimate), failed_units (units
 *                 whose call failed, or whose work the row's check did not
 *                 find done; must be 0) or clock (clock faults of a
 *                 clock row; must be 0). The rows that sample one clock in
 *                 a loop (qpc_read, rdtsc_lfence, rdtscp) also print the
 *                 four kinds of fault their check adds up: clock_backward
 *                 (a sample below its predecessor), clock_early (the first
 *                 sample below the harness read just before the loop),
 *                 clock_late (the last sample above the harness read just
 *                 after it) and clock_stalled (last <= first although the
 *                 batch lasted at least two ticks of that clock, by the rate
 *                 the harness reads showed so far). vcpu_state_isolation
 *                 prints state_checks (loops compared) and the five counts its
 *                 check adds up: state_gpr, state_sse, state_x87 and
 *                 state_control (registers that came back wrong) and state_idle
 *                 (processors whose thread compared nothing)
 *                 ipi_wake_pingpong prints its longest single round of the
 *                 timed batches (round_max_ticks of QPC, round_max_ns), the
 *                 rounds above round_bound_ns (rounds_late) and round_result=
 *                 ok or late; late rounds do not fail the run
 *                 tlb_remote_protect prints how often it took the right to
 *                 write away (protect_takes), its helpers (protect_helpers),
 *                 their access violations (protect_faults, one per helper and
 *                 taking) and the four counts its check adds up:
 *                 protect_failed, protect_unseen, protect_late_writes and
 *                 protect_same_processor (work_remote_protect()).
 *                 status=skipped reason=helper_not_reached: a helper went on
 *                 writing, or did not write again, for 5 s
 *                 status=skipped reason=helper_stuck: a helper thread or child
 *                 did not end within 5 s of being told to; the run ends there
 *                 (HVBENCH_END result=FAIL)
 *   HVBENCH_ROW   workload and index, before that row's setup. On disk before
 *                 the row starts, so that a log cut short names its last row
 *   HVBENCH_XPROF one per profile window (arm=hv only): window totals.
 *                 fast_count / fast_cycles are the exits the hypervisor's
 *                 entry stub retired without reaching its run loop (zero
 *                 where it retires none): they are in no HVBENCH_XEXIT row
 *                 and not in total_exits; tiling=ok means host + guest +
 *                 serial + fast cycles equal tsc_elapsed
 *                 A delta window with status=ok also carries the guest's
 *                 own clocks around its two requests (reference_bound()):
 *                 guest_qpc_span (QPC before the MARK to QPC after the
 *                 LATCH_DELTA), guest_qpc_mark / guest_qpc_latch (QPC
 *                 across each request), guest_tsc_span (RDTSC, same outer
 *                 bracket), guest_tsc_inner (RDTSC after the MARK to RDTSC
 *                 before the LATCH_DELTA), tsc_per_ref = guest_tsc_span /
 *                 ref_100ns, ref_check = ok, slow or fast, and the slack the
 *                 bound allowed (ref_slack_ns, ref_slack_frac of the
 *                 reference span). __at_end__ also carries the same
 *                 comparison over the whole run between the LATCH_TOTAL
 *                 requests of __at_start__ and __at_end__ (run_*)
 *                 On a board with several vCPUs (profile layout 4) the counts
 *                 and cycles are sums over the vCPUs, tsc_elapsed and
 *                 ref_100ns those of the vCPU that asked, and the line also
 *                 carries vcpus, lock_cycles (#VMEXIT to board lock) and
 *                 elapsed_sum; tiling=ok then means host + guest + lock +
 *                 serial + fast cycles equal elapsed_sum
 *   HVBENCH_XEXIT one per EXITCODE with exits in that window; with several
 *                 vCPUs exitcode=0xf0000000 counts entries given up before
 *                 VMRUN, which are no exits and in no total
 *   HVBENCH_XVCPU several vCPUs only: one per vCPU and window, its share of
 *                 exits, host_cycles, guest_cycles, lock_cycles,
 *                 tsc_elapsed and tsc_backward
 *   HVBENCH_END   result; run_qpc_ns / run_tsc_cycles = the run's QPC span
 *                 and the TSC span inside it, run_tsc_outer = the TSC span
 *                 of the two reads around that QPC span; clock_reads = QPC
 *                 and RDTSC reads of the harness itself, qpc_backward /
 *                 tsc_backward = those lower than the previous harness read
 *                 of the same clock
 *
 * A workload line carries status=unsupported reason=<token> instead of
 * numbers when this machine cannot run the row (no RDTSCP in CPUID, no
 * large-page privilege, hypercall_ping without the hypervisor); that is
 * reported and is not a failure (the rows that need a second processor say
 * reason=one_processor when the process can use one processor only).
 * errors=<n> is the sum of the check values
 * of every batch, calibration included, for the rows whose check_kind is
 * failed_units or clock (0 for value rows); a nonzero value fails the run.
 * calib_units=<n> is the work done while calibrating, before the timed
 * batches and outside the profile window.
 *
 * Method. Each workload is first run with a doubling unit count until one
 * batch takes target-ms (or the workload's cap); that count is then timed
 * for `batches` batches. Calibration and all printing are outside the
 * profile window; the window holds the timed batches plus, per batch, two
 * QPC and two RDTSC reads and the workload's prepare/cleanup
 * (VirtualAlloc/VirtualFree for mem_first_touch_4k), and one RDTSC and one
 * QPC read after its MARK and before its LATCH_DELTA. A window during which
 * the wire session had to be re-established (another client used the
 * hypervisor's single session) is reported as status=session_replaced and
 * fails the run. Under the lab hypervisor RDTSC is intercepted, so
 * the guest's TSC is a synthesized clock and the timer rows measure exits.
 *
 * Clock checks, each of which fails the run: (1) chain: every QPC and RDTSC
 * read of the harness (around every batch, around each window's two requests
 * and around the run) is >= the previous harness read of the same clock; the
 * run's own QPC and TSC spans are > 0. (2) clock rows: the faults above.
 * (3) reference, profile pass only: per delta window and over the whole run
 * the guest's QPC span against the hypervisor's reference span
 * (reference_bound()); whether the guest's TSC ran at one rate in all windows
 * is judged by the result tools only. (4) tsc_cross_lp_monotonic: RDTSC and
 * QPC handed between the first processor and each other one. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>
#include <io.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../firmware/stock_exit_profile_wire.h"
#pragma comment(lib, "advapi32.lib") /* the token calls of mem_first_touch_large_page */

/* Identical to firmware\stock_hypercall.h. */
#define HV_WIRE_SENTINEL     0x4856523353454e54ull
#define HV_WIRE_ACCEPTED     0x4856523341435054ull
#define HV_WIRE_ACK          0x32535348ull
#define HV_WIRE_VERSION      5ull
#define HV_WIRE_SLOT_SESSION 12u
#define HV_WIRE_SLOT_DIAG    32u
#define HV_WIRE_CLASS_DIAG   0x10u
#define HVBENCH_TAG          0x4856424eull         /* "HVBN" */
#define HVBENCH_MARK_END     0x48564245454e44ull   /* "HVBEEND": mark of the final serial dump */
#define MAX_BATCHES 31
#define MAX_ROWS    256u /* fixed; a larger table is reported as status=short */

UINT64 hvb_wire(UINT64 rcx_packed, UINT64 rdx_operand, UINT64 r8_operand, UINT64 r11_tag, UINT64 *out_r10,
                UINT64 by_vmmcall);
UINT64 hvb_cpuid_loop(UINT32 leaf, UINT64 count);
UINT64 hvb_rdtsc_lfence_loop(UINT64 count, UINT64 first_last[2]);
UINT64 hvb_rdtscp_loop(UINT64 count, UINT64 first_last[2]);

/** The registers vcpu_state_isolation holds; hvbench_state.asm uses these offsets. */
typedef struct {
    UINT64 gpr[15], blocks; /* blocks: input only */
    UINT64 xmm[16][2];
    UINT8 x87[8][10];
    UINT32 mxcsr;
    UINT16 fcw, unused;
} HvbState;
C_ASSERT(FIELD_OFFSET(HvbState, blocks) == 120 && FIELD_OFFSET(HvbState, xmm) == 128 && FIELD_OFFSET(HvbState, x87) == 384 &&
         FIELD_OFFSET(HvbState, mxcsr) == 464 && FIELD_OFFSET(HvbState, fcw) == 468);
void hvb_state_loop(const HvbState *in, HvbState *out);

/** Source revision this program was built from: build_hvbench.cmd passes the
 * commit (at least 12 hex digits, "-dirty" for modified inputs). It is
 * printed in HVBENCH_RUN so that runs of different builds are not pooled. */
#ifndef HVBENCH_REV
#define HVBENCH_REV "unknown"
#endif

/* Identical to stock_wire_pack. */
static UINT64 wire_pack(unsigned slot, UINT32 seq, UINT64 data)
{
    UINT64 v = (UINT64)(slot & 0x3fu) << 58;
    v |= (UINT64)((seq >> 11) & 0x7ffu) << 47;
    v |= (UINT64)(seq & 0x7ffu) << 36;
    v |= data & ((1ull << 36) - 1ull);
    return v;
}

enum { WIRE_NOHV, WIRE_OK, WIRE_REJECTED };
static const char *const wire_names[] = { "nohv", "accepted", "rejected" };

/** The processors this process may run on, one bit each, lowest first. Only the first processor
 * group is used (a DWORD_PTR affinity mask). @return their number, 0 when Windows does not say. */
#define MAX_PROCESSORS (8u * sizeof(DWORD_PTR))
static unsigned processor_list(DWORD_PTR list[MAX_PROCESSORS])
{
    DWORD_PTR mask, system_mask, bit;
    unsigned n = 0;
    if (!GetProcessAffinityMask(GetCurrentProcess(), &mask, &system_mask)) return 0;
    for (bit = 1; bit; bit <<= 1) if (mask & bit) list[n++] = bit;
    return n;
}

static FILE *g_log;
static UINT32 g_seq;
static UINT64 g_requests, g_qpc_hz;
static int g_wire = WIRE_NOHV, g_fail;
static int g_by_vmmcall; /* --vmmcall: the carrier of every wire request of this run */
static int g_profile; /* nonzero: slot 33 is in use for this run */
static UINT64 g_reestablished; /* sessions re-established after a REJECTED */

static void emit(const char *format, ...)
{
    char line[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof line, format, args);
    va_end(args);
    line[sizeof line - 1] = 0;
    fputs(line, stdout);
    if (g_log) fputs(line, g_log);
}

static int wire_raw(UINT64 packed, UINT64 rdx, UINT64 r8, UINT64 *rax)
{
    UINT64 r10 = HV_WIRE_SENTINEL;
    __try {
        *rax = hvb_wire(packed, rdx, r8, HVBENCH_TAG, &r10, (UINT64)g_by_vmmcall);
    } __except (GetExceptionCode() == EXCEPTION_ILLEGAL_INSTRUCTION ? EXCEPTION_EXECUTE_HANDLER
                                                                    : EXCEPTION_CONTINUE_SEARCH) {
        *rax = 1; /* VMMCALL raised #UD: nobody answered, RAX and R10 are as sent */
    }
    ++g_requests;
    return r10 == HV_WIRE_ACCEPTED ? WIRE_OK : r10 == HV_WIRE_SENTINEL ? WIRE_NOHV : WIRE_REJECTED;
}

static int wire_establish(void)
{
    UINT64 rax = 0;
    int st = wire_raw(wire_pack(HV_WIRE_SLOT_SESSION, 0, 0), HV_WIRE_CLASS_DIAG, HV_WIRE_VERSION, &rax);
    if (st == WIRE_OK && rax != HV_WIRE_ACK) st = WIRE_REJECTED;
    if (st == WIRE_OK) g_seq = 1;
    return st;
}

/* One sequenced operation. With @retry, an explicit REJECTED gets one
 * re-establish and one exact retry (the hypervisor keeps a single session;
 * another client may have replaced it). Returns nonzero on ACCEPTED. */
static int wire_op(unsigned slot, UINT64 data, UINT64 rdx, UINT64 r8, UINT64 *rax, int retry)
{
    int st = wire_raw(wire_pack(slot, g_seq, data), rdx, r8, rax);
    if (st == WIRE_REJECTED && retry && wire_establish() == WIRE_OK) {
        ++g_reestablished;
        st = wire_raw(wire_pack(slot, g_seq, data), rdx, r8, rax);
    }
    if (st != WIRE_OK) return 0;
    ++g_seq;
    return 1;
}

/* ---- the harness's own clock reads ----
 * Every QPC and RDTSC read the harness makes (around each batch, around each
 * profile window's two requests, around the two whole-run LATCH_TOTAL
 * requests and around the run) goes through harness_qpc() and harness_tsc().
 * Each read must be >= the previous harness read of the same clock, across
 * batch and row boundaries; a lower one is counted in its chain's backward
 * and fails the run (HVBENCH_END clock_reads, qpc_backward, tsc_backward).
 * harness_tsc() executes LFENCE, RDTSC, LFENCE: the read does not execute
 * before the instructions ahead of it have completed, and the instructions
 * after it (a QPC read) do not start before it has, where LFENCE is
 * dispatch serializing (AMD APM vol. 3, 24594 rev. 3.39, LFENCE p. 221 and
 * RDTSC p. 443); HVBENCH_RUN records whether it is (lfence_serializing).
 * So a TSC read that follows a QPC read in program order samples after it,
 * and one that precedes a QPC read samples before it: the TSC interval of a
 * batch (QPC, TSC, work, TSC, QPC) lies inside its QPC interval, and the
 * run's QPC interval lies inside its outer TSC interval (run_tsc_outer). */
#ifndef HVB_RDTSC /* the host test substitutes the simulated guest's TSC */
#define HVB_RDTSC() __rdtsc()
#endif
/** One clock's harness reads: first and latest value, reads below their predecessor. */
typedef struct { UINT64 first, last, backward; int seen; } ClockChain;
static ClockChain g_qpc_chain, g_tsc_chain;
static UINT64 g_clock_reads; /* harness reads of both clocks */
static UINT64 g_samples[2];  /* first and last sample of the latest clock-row batch */

static UINT64 chain_read(ClockChain *chain, UINT64 value)
{
    ++g_clock_reads;
    if (!chain->seen) { chain->first = value; chain->seen = 1; }
    else if (value < chain->last) ++chain->backward;
    chain->last = value;
    return value;
}
static UINT64 harness_qpc(void)
{
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return chain_read(&g_qpc_chain, (UINT64)now.QuadPart);
}
static UINT64 harness_tsc(void)
{
    UINT64 now;
    _mm_lfence();
    now = HVB_RDTSC();
    _mm_lfence();
    return chain_read(&g_tsc_chain, now);
}

/** Nonzero when at least two ticks of clock @c passed while the other clock @o advanced from
 * @o0 to @o1 (its harness reads around one batch), by a lower bound of @c's rate per tick of @o
 * from the harness reads since the run began: (c_now - c.first - 1) / (o_now - o.first + 1),
 * c_now and o_now being the latest harness reads before the batch. This assumes that the ratio
 * of the two clocks' rates is the same over the run as during the batch (a constant-rate TSC;
 * HVBENCH_RUN records tsc_invariant). Until @c has shown more than one tick the answer is 0: no
 * claim. Each difference is taken in 64 bits before it becomes a double; the products exceed 64
 * bits on long runs. */
static int lasted_two_ticks(const ClockChain *c, UINT64 c_now, const ClockChain *o, UINT64 o_now, UINT64 o0, UINT64 o1)
{
    double c_ticks, o_ticks;
    if (!c->seen || !o->seen || c_now <= c->first + 1u || o1 <= o0 + 1u) return 0;
    c_ticks = (double)(c_now - c->first - 1u);
    o_ticks = (double)(o_now - o->first) + 1.0;
    return (double)(o1 - o0 - 1u) * c_ticks >= 2.0 * o_ticks;
}

/** Guest clocks around the requests that open and close one profile window, all harness reads:
 * index 0 before its MARK request, 1 after it, 2 before its LATCH_DELTA (or LATCH_TOTAL) request,
 * 3 after it. Before a request QPC is read first, then RDTSC; after it RDTSC first, then QPC, so
 * each QPC bracket contains the two RDTSC reads of that request and the request itself. */
typedef struct { UINT64 q[4], t[4]; } WindowClocks;
static WindowClocks g_window_clocks;            /* the current row's delta window */
static WindowClocks g_total_start, g_total_end; /* the LATCH_TOTAL of __at_start__ and of __at_end__ */
static UINT64 g_start_ref;                      /* ref_100ns of __at_start__ (since first guest entry) */

/* StockXprofCall transport for slot 33. @context: null, or the WindowClocks whose LATCH_DELTA or
 * LATCH_TOTAL this read brackets (q[2]/t[2] before the request, t[3]/q[3] after it). */
static int wire_call(void *context, UINT64 subop, UINT64 rdx, UINT64 r8, UINT64 *rax)
{
    WindowClocks *clocks = subop == STOCK_XPROF_OP_LATCH_DELTA || subop == STOCK_XPROF_OP_LATCH_TOTAL ? context : NULL;
    int accepted;
    if (clocks) { clocks->q[2] = harness_qpc(); clocks->t[2] = harness_tsc(); }
    accepted = wire_op(HV_WIRE_SLOT_EXIT_PROFILE, subop, rdx, r8, rax, 1);
    if (clocks) { clocks->t[3] = harness_tsc(); clocks->q[3] = harness_qpc(); }
    return accepted;
}

enum { REF_OK, REF_SLOW, REF_FAST };
static const char *const ref_check_names[] = { "ok", "slow", "fast" };
/** The guest's QPC against the hypervisor's reference clock over one interval whose two ends are
 * wire requests. @ref: the reference span (100 ns units) between the reference samples the run
 * loop takes at the #VMEXIT of the opening and of the closing request. @span: guest QPC from the
 * read before the opening request to the read after the closing one; @open, @close: guest QPC
 * across each request. Both reference samples lie inside those brackets, so in seconds
 *   span >= ref - (one QPC tick + one reference unit)                       (reading quantization)
 *   span <= ref + open + close + 3 QPC ticks + 1 reference unit             (*slack_ns = this excess)
 * hold for clocks that run at the same rate, whatever lies in the brackets: a QPC bracket holds
 * one QPC read's tail, two RDTSC reads and the request (a CPUID or VMMCALL exit with its HV:WIRE receipt
 * line), and any interrupt or descheduling of the thread there widens the bracket and the bound.
 * REF_SLOW: the first is violated (the guest's QPC ran slower than the reference); REF_FAST: the
 * second. Exact in 64-bit integers for intervals of minutes. */
static int reference_bound(UINT64 span, UINT64 open, UINT64 close, UINT64 ref, double *slack_ns)
{
    const UINT64 unit_hz = 10000000ull; /* reference units per second */
    *slack_ns = (double)(open + close + 3u) * 1e9 / (double)g_qpc_hz + 100.0;
    if (span * unit_hz + unit_hz + g_qpc_hz < ref * g_qpc_hz) return REF_SLOW;
    if (span * unit_hz > (ref + 1u) * g_qpc_hz + (open + close + 3u) * unit_hz) return REF_FAST;
    return REF_OK;
}

/* ---- workloads: run `units` units, return a check value ---- */

static __declspec(noinline) UINT64 work_splitmix(UINT64 units)
{
    UINT64 x = 0x9e3779b97f4a7c15ull, acc = 0;
    while (units--) {
        UINT64 z = (x += 0x9e3779b97f4a7c15ull);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        acc ^= z ^ (z >> 31);
    }
    return acc;
}

static UINT64 work_cpuid0(UINT64 units) { return hvb_cpuid_loop(0, units); }
static UINT64 work_cpuid1(UINT64 units) { return hvb_cpuid_loop(1, units); }
static UINT64 work_rdtsc(UINT64 units) { return hvb_rdtsc_lfence_loop(units, g_samples); }

static volatile UINT8 *g_mem;
static int prepare_mem(UINT64 pages)
{
    g_mem = VirtualAlloc(NULL, (SIZE_T)pages * 4096u, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    return g_mem != NULL;
}
static void cleanup_mem(void)
{
    VirtualFree((void *)g_mem, 0, MEM_RELEASE);
    g_mem = NULL;
}
/* first write to each fresh 4 KiB page; check = pages whose byte reads back */
static __declspec(noinline) UINT64 work_touch(UINT64 pages)
{
    UINT64 i, ok = 0;
    for (i = 0; i < pages; ++i) g_mem[i * 4096u] = (UINT8)(i | 1u);
    for (i = 0; i < pages; i += 997) ok += g_mem[i * 4096u] == (UINT8)(i | 1u);
    return ok;
}

typedef LONG (NTAPI *NtQueryInformationProcessFn)(HANDLE, ULONG, PVOID, ULONG, PULONG);
static NtQueryInformationProcessFn g_nt_query;
static int prepare_syscall(UINT64 units)
{
    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    (void)units;
    if (ntdll && !g_nt_query)
        g_nt_query = (NtQueryInformationProcessFn)(void *)GetProcAddress(ntdll, "NtQueryInformationProcess");
    return g_nt_query != NULL;
}
/* ProcessBasicInformation (class 0, 48 bytes on x64); check = failed calls */
static __declspec(noinline) UINT64 work_syscall(UINT64 units)
{
    UINT64 info[6], failed = 0;
    HANDLE self = GetCurrentProcess();
    while (units--) failed += g_nt_query(self, 0, info, sizeof info, NULL) != 0;
    return failed;
}

/* check (kind clock) = samples lower than their predecessor; g_samples = first and last sample */
#ifndef HVB_QPC_SAMPLE /* the host test substitutes the samples of this loop */
#define HVB_QPC_SAMPLE(now) QueryPerformanceCounter(now)
#endif
static __declspec(noinline) UINT64 work_qpc(UINT64 units)
{
    LARGE_INTEGER now;
    LONGLONG previous;
    UINT64 backward = 0;
    if (!units) return 0;
    HVB_QPC_SAMPLE(&now);
    previous = now.QuadPart;
    g_samples[0] = (UINT64)previous;
    while (--units) {
        HVB_QPC_SAMPLE(&now);
        backward += now.QuadPart < previous;
        previous = now.QuadPart;
    }
    g_samples[1] = (UINT64)previous;
    return backward;
}

static UINT64 work_sleep(UINT64 ms) { Sleep((DWORD)ms); return 0; }

/* ---- rows added for the benchmark figures' row list ----
 * A setup function runs once per workload, before calibration and outside
 * the profile window. It returns SETUP_OK, SETUP_FAILED (the row is
 * reported skipped and fails the run) or SETUP_UNSUPPORTED with g_reason
 * set: this machine cannot run the row, which is reported and is not a
 * failure. The matching teardown runs after the window is closed. */
enum { SETUP_UNSUPPORTED = -1, SETUP_FAILED = 0, SETUP_OK = 1 };
static char g_reason[48]; /* one token, no spaces */

static int unsupported(const char *what, DWORD code)
{
    if (code) snprintf(g_reason, sizeof g_reason, "%s_%lu", what, code);
    else snprintf(g_reason, sizeof g_reason, "%s", what);
    return SETUP_UNSUPPORTED;
}

static UINT64 splitmix_next(UINT64 *state)
{
    UINT64 z = (*state += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

/* One committed buffer for the memory rows; every 4 KiB page is written
 * once in setup, so no timed access is a first touch. */
#define MIB (1024u * 1024u)
static UINT8 *g_buf;
static UINT64 g_buf_bytes, g_cursor;

static void buffer_teardown(void)
{
    if (g_buf) VirtualFree(g_buf, 0, MEM_RELEASE);
    g_buf = NULL; g_buf_bytes = 0;
}
static int buffer_setup(UINT64 bytes)
{
    UINT64 at;
    g_buf = VirtualAlloc(NULL, (SIZE_T)bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!g_buf) return SETUP_FAILED;
    g_buf_bytes = bytes; g_cursor = 0;
    for (at = 0; at < bytes; at += 4096u) g_buf[at] = (UINT8)(at >> 12 | 1u);
    return SETUP_OK;
}

/* mem_page_touch: one byte written in each 4 KiB page of a 64 MiB buffer
 * that is already present, pages in address order, wrapping. check = pages. */
static int setup_page_touch(void) { return buffer_setup(64ull * MIB); }
static __declspec(noinline) UINT64 work_page_touch(UINT64 pages)
{
    UINT64 i, at = g_cursor;
    for (i = 0; i < pages; ++i) {
        g_buf[at] = (UINT8)i;
        at += 4096u;
        if (at >= g_buf_bytes) at = 0;
    }
    g_cursor = at;
    return pages;
}

/* mem_bandwidth_read_*: every 64-bit word of the buffer read once in
 * address order, 1 MiB per unit, wrapping. check = sum of the words. */
static int setup_bandwidth_64(void) { return buffer_setup(64ull * MIB); }
static int setup_bandwidth_256(void) { return buffer_setup(256ull * MIB); }
static __declspec(noinline) UINT64 work_bandwidth_read(UINT64 mib)
{
    UINT64 sum = 0, at = g_cursor;
    while (mib--) {
        const UINT64 *word = (const UINT64 *)(g_buf + at), *end = word + MIB / 8u;
        while (word < end) sum += *word++;
        at += MIB;
        if (at >= g_buf_bytes) at = 0;
    }
    g_cursor = at;
    return sum;
}

/* mem_dense_chase_*: the buffer is an array of 64-byte nodes, one per cache
 * line and none left out ("dense"). Each node holds the index of its
 * successor; the successors form ONE cycle through all nodes in random
 * order (Sattolo's algorithm, fixed seed), so every load depends on the
 * previous one and no stride predicts it. One unit = one load.
 * check = index reached. */
static void chase_build(UINT8 *buffer, UINT64 nodes)
{
    UINT64 i, state = 0x6876626e63686173ull; /* fixed: the same cycle in every run */
    for (i = 0; i < nodes; ++i) *(UINT64 *)(buffer + (i << 6)) = i;
    for (i = nodes - 1; i > 0; --i) { /* Sattolo: swap with a strictly lower index => a single cycle */
        UINT64 j = splitmix_next(&state) % i;
        UINT64 *a = (UINT64 *)(buffer + (i << 6)), *b = (UINT64 *)(buffer + (j << 6)), t = *a;
        *a = *b; *b = t;
    }
}
static int chase_setup(UINT64 bytes)
{
    g_buf = VirtualAlloc(NULL, (SIZE_T)bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!g_buf) return SETUP_FAILED;
    g_buf_bytes = bytes; g_cursor = 0;
    chase_build(g_buf, bytes >> 6);
    return SETUP_OK;
}
static int setup_chase_64(void) { return chase_setup(64ull * MIB); }
static int setup_chase_256(void) { return chase_setup(256ull * MIB); }
static __declspec(noinline) UINT64 work_chase(UINT64 loads)
{
    UINT64 at = g_cursor;
    const UINT8 *base = g_buf;
    while (loads--) at = *(const UINT64 *)(base + (at << 6));
    g_cursor = at;
    return at;
}

/* tlb_shootdown_protect: VirtualProtect on one committed, present page,
 * alternating PAGE_READONLY and PAGE_READWRITE, with one read of the page
 * after each call so that a translation exists for the next call to
 * invalidate. With one processor there is no other processor to interrupt:
 * the row is then the call and the local invalidation. check = failed calls. */
static volatile UINT8 *g_protect_page;
static int setup_protect(void)
{
    g_protect_page = VirtualAlloc(NULL, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!g_protect_page) return SETUP_FAILED;
    g_protect_page[0] = 1;
    return SETUP_OK;
}
static void teardown_protect(void)
{
    if (g_protect_page) VirtualFree((void *)g_protect_page, 0, MEM_RELEASE);
    g_protect_page = NULL;
}
static __declspec(noinline) UINT64 work_protect(UINT64 calls)
{
    UINT64 i, failed = 0;
    DWORD old;
    for (i = 0; i < calls; ++i) {
        failed += !VirtualProtect((void *)g_protect_page, 4096, (i & 1) ? PAGE_READWRITE : PAGE_READONLY, &old);
        failed += g_protect_page[0] != 1;
    }
    /* Every batch is even, so the final unit already restored read/write. */
    return failed;
}

/* syscall_process_id: GetProcessId on a real handle to this process, which
 * asks the kernel (GetCurrentProcessId does not). check = wrong answers. */
static HANDLE g_self;
static int setup_process_id(void)
{
    return DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &g_self,
                           PROCESS_QUERY_LIMITED_INFORMATION, FALSE, 0) ? SETUP_OK : SETUP_FAILED;
}
static void teardown_process_id(void) { if (g_self) CloseHandle(g_self); g_self = NULL; }
static __declspec(noinline) UINT64 work_process_id(UINT64 units)
{
    UINT64 wrong = 0;
    DWORD self = GetCurrentProcessId();
    while (units--) wrong += GetProcessId(g_self) != self;
    return wrong;
}

/* current_processor_number: GetCurrentProcessorNumber. check = sum. */
static __declspec(noinline) UINT64 work_processor_number(UINT64 units)
{
    UINT64 sum = 0;
    while (units--) sum += GetCurrentProcessorNumber();
    return sum;
}

/* yield_sleep0: Sleep(0). yield_switch_thread: SwitchToThread; check = calls
 * that switched to another ready thread. */
static __declspec(noinline) UINT64 work_sleep0(UINT64 units) { while (units--) Sleep(0); return 0; }
static __declspec(noinline) UINT64 work_switch_thread(UINT64 units)
{
    UINT64 switched = 0;
    while (units--) switched += SwitchToThread() != 0;
    return switched;
}

/* Timer rows: one waitable timer, auto-reset. It is created with
 * CREATE_WAITABLE_TIMER_HIGH_RESOLUTION where the system accepts that flag
 * (Windows 10 1803 and later), otherwise as an ordinary timer whose expiry
 * falls on the system clock tick; HVBENCH_RUN says which (timer=).
 *   timer_arm_cancel  SetWaitableTimer(due in 10 s) then CancelWaitableTimer
 *   timer_wake_500us  SetWaitableTimer(due in 500 us), wait for it
 *   timer_wake_5ms    SetWaitableTimer(due in 5 ms), wait for it
 * check = failed calls or waits. */
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
static HANDLE g_timer;
static int g_timer_high;
static HANDLE timer_create(int *high_resolution)
{
    HANDLE timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    *high_resolution = timer != NULL;
    return timer ? timer : CreateWaitableTimerExW(NULL, NULL, 0, TIMER_ALL_ACCESS);
}
static int setup_timer(void)
{
    int high;
    g_timer = timer_create(&high);
    if (!g_timer) return SETUP_FAILED;
    if (high != g_timer_high) {
        CloseHandle(g_timer); g_timer = NULL;
        return SETUP_FAILED; /* do not time a different timer than the run header advertises */
    }
    return SETUP_OK;
}
static void teardown_timer(void) { if (g_timer) CloseHandle(g_timer); g_timer = NULL; }
static __declspec(noinline) UINT64 work_timer_arm_cancel(UINT64 units)
{
    UINT64 failed = 0;
    LARGE_INTEGER due;
    due.QuadPart = -100000000ll; /* 10 s from now, in 100 ns units */
    while (units--) failed += !SetWaitableTimer(g_timer, &due, 0, NULL, NULL, FALSE) || !CancelWaitableTimer(g_timer);
    return failed;
}
static UINT64 timer_wake(UINT64 units, LONGLONG due_100ns)
{
    UINT64 failed = 0;
    LARGE_INTEGER due;
    due.QuadPart = -due_100ns;
    while (units--)
        failed += !SetWaitableTimer(g_timer, &due, 0, NULL, NULL, FALSE) ||
                  WaitForSingleObject(g_timer, 5000) != WAIT_OBJECT_0;
    return failed;
}
static __declspec(noinline) UINT64 work_timer_wake_500us(UINT64 units) { return timer_wake(units, 5000); }
static __declspec(noinline) UINT64 work_timer_wake_5ms(UINT64 units) { return timer_wake(units, 50000); }

/* The longest wait for another thread or a child process, 5 s; the host test shortens it. A wake-up
 * that got lost must not keep the program: a helper that does not end in this time is stuck. */
static DWORD g_timeout_ms = 5000;
static int g_stuck;
/* Waits for a helper that was told to end. When it does not, the run ends with this row (main): the
 * helper may still use what it was given, so the caller leaves that allocated and starts no other. */
static int join(HANDLE helper)
{
    if (WaitForSingleObject(helper, g_stuck ? 0 : g_timeout_ms) == WAIT_OBJECT_0) return 1;
    g_stuck = g_fail = 1;
    return 0;
}

/* context_switch_same_vp: this thread and one helper thread, both bound to
 * the processor this thread is on, hand control to each other through two
 * auto-reset events with SignalObjectAndWait. One roundtrip = here ->
 * helper -> here: two thread switches on one processor.
 * check = roundtrips that failed or timed out. */
static HANDLE g_switch_here, g_switch_peer, g_switch_thread;
static volatile LONG g_switch_stop;
static DWORD_PTR g_switch_old_mask;
/* Its own waits have no limit: teardown_switch() signals it, and join() bounds what follows. */
static DWORD WINAPI switch_peer(LPVOID unused)
{
    (void)unused;
    if (WaitForSingleObject(g_switch_peer, INFINITE) != WAIT_OBJECT_0) return 1;
    while (!InterlockedCompareExchange(&g_switch_stop, 0, 0))
        if (SignalObjectAndWait(g_switch_here, g_switch_peer, INFINITE, FALSE) != WAIT_OBJECT_0) return 1;
    return 0;
}
static void teardown_switch(void)
{
    if (g_switch_thread) {
        DWORD code;
        InterlockedExchange(&g_switch_stop, 1);
        SetEvent(g_switch_peer);
        /* Even a peer whose affinity could not be set must exit before its events close. */
        if (!join(g_switch_thread)) return;
        if (!GetExitCodeThread(g_switch_thread, &code) || code) g_fail = 1;
        CloseHandle(g_switch_thread);
    }
    if (g_switch_here) CloseHandle(g_switch_here);
    if (g_switch_peer) CloseHandle(g_switch_peer);
    if (g_switch_old_mask) SetThreadAffinityMask(GetCurrentThread(), g_switch_old_mask);
    g_switch_thread = g_switch_here = g_switch_peer = NULL; g_switch_old_mask = 0;
}
static int start_switch(DWORD_PTR here, DWORD_PTR peer)
{
    g_switch_stop = 0;
    g_switch_old_mask = SetThreadAffinityMask(GetCurrentThread(), here);
    g_switch_here = CreateEventW(NULL, FALSE, FALSE, NULL);
    g_switch_peer = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (g_switch_old_mask && g_switch_here && g_switch_peer)
        g_switch_thread = CreateThread(NULL, 0, switch_peer, NULL, 0, NULL);
    if (!g_switch_thread || !SetThreadAffinityMask(g_switch_thread, peer)) {
        teardown_switch();
        return SETUP_FAILED;
    }
    return SETUP_OK;
}
static int setup_switch(void)
{
    DWORD_PTR mask = (DWORD_PTR)1 << (GetCurrentProcessorNumber() % MAX_PROCESSORS);
    return start_switch(mask, mask);
}
/* ipi_wake_pingpong: the same roundtrip with the helper bound to the second processor of the process
 * affinity mask and this thread to the first. Each thread waits while the other runs, so each
 * handover is one processor waking the other. Each round is timed on its own with one QPC read,
 * which is part of the unit, because a few late wake-ups do not show in a batch time.
 * A round is late above LATE_ROUND_US = 1 ms. The bound lies between two known times: a round on one
 * processor under the hypervisor took 41 us (median of 48 kept timing passes), and a wake-up that got
 * lost and waits for the next clock interrupt of Windows takes up to 15.6 ms. Late rounds are
 * reported and fail nothing: the host may also have taken the processor away. */
#define LATE_ROUND_US 1000u
static struct { UINT64 longest, late; } g_rounds; /* QPC ticks and rounds, since measure() cleared them */
static int setup_wake(void)
{
    DWORD_PTR processors[MAX_PROCESSORS];
    unsigned count = processor_list(processors);
    if (!count) return SETUP_FAILED;
    return count == 1 ? unsupported("one_processor", 0) : start_switch(processors[0], processors[1]);
}
static __declspec(noinline) UINT64 work_switch(UINT64 roundtrips)
{
    while (roundtrips--)
        if (SignalObjectAndWait(g_switch_peer, g_switch_here, g_timeout_ms, FALSE) != WAIT_OBJECT_0) return 1;
    return 0;
}

static __declspec(noinline) UINT64 work_wake(UINT64 roundtrips)
{
    LARGE_INTEGER before, now;
    QueryPerformanceCounter(&before);
    while (roundtrips--) {
        UINT64 ticks;
        if (work_switch(1)) return 1;
        QueryPerformanceCounter(&now);
        ticks = (UINT64)(now.QuadPart - before.QuadPart);
        if (ticks > g_rounds.longest) g_rounds.longest = ticks;
        g_rounds.late += ticks * 1000000u > g_qpc_hz * LATE_ROUND_US;
        before = now;
    }
    return 0;
}

/* process_spawn: CreateProcess of this program with the single argument
 * --spawn-child (main returns 0 at once), wait for its exit, read the exit
 * code, close both handles. check = spawns that failed. */
static WCHAR g_exe[MAX_PATH], g_child_command[MAX_PATH + 32];
static int exe_path(void)
{
    DWORD n = GetModuleFileNameW(NULL, g_exe, MAX_PATH);
    return n > 0 && n < MAX_PATH;
}
static int setup_spawn(void) { return exe_path() ? SETUP_OK : SETUP_FAILED; }
static UINT64 spawn_children(UINT64 processes, const WCHAR *mode, DWORD timeout)
{
    while (processes--) {
        STARTUPINFOW startup;
        PROCESS_INFORMATION child;
        DWORD code = 1;
        memset(&startup, 0, sizeof startup); startup.cb = sizeof startup;
        _snwprintf(g_child_command, sizeof g_child_command / sizeof g_child_command[0], L"\"%ls\" %ls", g_exe, mode);
        if (!CreateProcessW(g_exe, g_child_command, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &startup, &child))
            return 1;
        if (WaitForSingleObject(child.hProcess, timeout) != WAIT_OBJECT_0) {
            /* Only our own short-lived child. Reap it before leaving this failed batch. */
            TerminateProcess(child.hProcess, 1);
            join(child.hProcess);
        } else if (!GetExitCodeProcess(child.hProcess, &code)) code = 1;
        CloseHandle(child.hThread); CloseHandle(child.hProcess);
        if (code) return 1;
    }
    return 0;
}
static __declspec(noinline) UINT64 work_spawn(UINT64 processes)
{
    return spawn_children(processes, L"--spawn-child", 30000);
}

/* file_write_unbuffered / file_read_unbuffered: one file, hvbench-file.tmp,
 * in the directory of this program, FILE_MIB long, opened with
 * FILE_FLAG_NO_BUFFERING (no system cache; not FILE_FLAG_WRITE_THROUGH) and
 * transferred sequentially in 1 MiB requests from or into a page-aligned
 * buffer, wrapping at the end. Setup writes the whole file once, so a timed
 * write overwrites allocated, valid data and a timed read finds on disk
 * what it verifies. Each block starts with its own index; a read checks it.
 * Only a new file is accepted. Its exclusive handle owns its lifetime,
 * including between the two rows; closing that handle deletes that file.
 * check = failed or short transfers, plus blocks with the wrong index. */
#define FILE_MIB 8u
static HANDLE g_file = INVALID_HANDLE_VALUE;
static UINT8 *g_block;
static UINT64 g_file_block;

static void file_close(void)
{
    if (g_file != INVALID_HANDLE_VALUE) CloseHandle(g_file);
    g_file = INVALID_HANDLE_VALUE;
    if (g_block) VirtualFree(g_block, 0, MEM_RELEASE);
    g_block = NULL;
}
static int file_transfer(int write, UINT64 block)
{
    LARGE_INTEGER at;
    DWORD done = 0;
    at.QuadPart = (LONGLONG)(block * MIB);
    if (!SetFilePointerEx(g_file, at, NULL, FILE_BEGIN)) return 0;
    if (write) {
        *(UINT64 *)g_block = block ^ 0x6876626e66696c65ull;
        return WriteFile(g_file, g_block, MIB, &done, NULL) && done == MIB;
    }
    *(UINT64 *)g_block = 0;
    return ReadFile(g_file, g_block, MIB, &done, NULL) && done == MIB &&
           *(UINT64 *)g_block == (block ^ 0x6876626e66696c65ull);
}
static int setup_file(void)
{
    WCHAR path[MAX_PATH + 24], *slash;
    UINT64 block;
    g_file_block = 0;
    if (g_file != INVALID_HANDLE_VALUE) return FlushFileBuffers(g_file) ? SETUP_OK : SETUP_FAILED;
    if (!exe_path()) return SETUP_FAILED;
    wcscpy(path, g_exe);
    slash = wcsrchr(path, L'\\');
    wcscpy(slash ? slash + 1 : path, L"hvbench-file.tmp");
    g_block = VirtualAlloc(NULL, MIB, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!g_block) return SETUP_FAILED;
    memset(g_block, 0x5a, MIB);
    g_file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_NEW,
                         FILE_FLAG_NO_BUFFERING | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (g_file == INVALID_HANDLE_VALUE) { file_close(); return SETUP_FAILED; }
    for (block = 0; block < FILE_MIB; ++block)
        if (!file_transfer(1, block)) { file_close(); return SETUP_FAILED; }
    if (!FlushFileBuffers(g_file)) { file_close(); return SETUP_FAILED; }
    return SETUP_OK;
}
static UINT64 file_work(int write, UINT64 mib)
{
    UINT64 failed = 0;
    while (mib--) {
        failed += !file_transfer(write, g_file_block);
        if (++g_file_block == FILE_MIB) g_file_block = 0;
    }
    return failed;
}
static __declspec(noinline) UINT64 work_file_write(UINT64 mib) { return file_work(1, mib); }
static __declspec(noinline) UINT64 work_file_read(UINT64 mib) { return file_work(0, mib); }

/* rdtscp: the RDTSCP instruction, where CPUID Fn8000_0001_EDX[27] offers it
 * (AMD APM vol. 3, CPUID and RDTSCP). A processor that does not offer it
 * raises #UD, so the row is reported unsupported instead of being tried.
 * check (kind clock) = samples lower than their predecessor. */
#ifndef HVB_CPUID /* the host test substitutes the simulated guest's CPUID */
#define HVB_CPUID(regs, leaf) __cpuid((regs), (int)(leaf))
#endif
static int setup_rdtscp(void)
{
    int r[4];
    HVB_CPUID(r, 0x80000000u);
    if ((unsigned)r[0] < 0x80000001u) return unsupported("no_cpuid_80000001", 0);
    HVB_CPUID(r, 0x80000001u);
    return ((unsigned)r[3] >> 27) & 1u ? SETUP_OK : unsupported("cpuid_80000001_edx27_clear", 0);
}
static UINT64 work_rdtscp(UINT64 units) { return hvb_rdtscp_loop(units, g_samples); }

/* mem_first_touch_large_page: like mem_first_touch_4k with large pages:
 * the region is allocated outside the timed part (MEM_LARGE_PAGES, one
 * GetLargePageMinimum() page per unit) and the first write to each large
 * page is timed. Windows commits and zeroes large pages when it allocates
 * them, so the timed write takes no demand-zero fault. Needs
 * SeLockMemoryPrivilege; without it, or when the allocation fails, the row
 * is unsupported and the reason carries the Win32 error.
 * check = large pages whose byte reads back. */
static UINT64 g_large_page;
static int prepare_large(UINT64 pages)
{
    g_mem = VirtualAlloc(NULL, (SIZE_T)(pages * g_large_page), MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES, PAGE_READWRITE);
    return g_mem != NULL;
}
static int setup_large(void)
{
    HANDLE token;
    TOKEN_PRIVILEGES privileges;
    DWORD error;
    g_large_page = GetLargePageMinimum();
    if (!g_large_page) return unsupported("no_large_page_support", 0);
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &token))
        return unsupported("large_pages_error", GetLastError());
    privileges.PrivilegeCount = 1;
    privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (!LookupPrivilegeValueW(NULL, L"SeLockMemoryPrivilege", &privileges.Privileges[0].Luid)) {
        error = GetLastError(); CloseHandle(token);
        return unsupported("large_pages_error", error);
    }
    AdjustTokenPrivileges(token, FALSE, &privileges, 0, NULL, NULL);
    error = GetLastError(); /* ERROR_NOT_ALL_ASSIGNED (1300): the account does not hold the privilege */
    CloseHandle(token);
    if (error) return unsupported("large_pages_error", error);
    if (!prepare_large(1)) return unsupported("large_pages_error", GetLastError());
    cleanup_mem();
    return SETUP_OK;
}
static __declspec(noinline) UINT64 work_touch_large(UINT64 pages)
{
    UINT64 i, ok = 0;
    for (i = 0; i < pages; ++i) g_mem[i * g_large_page] = (UINT8)(i | 1u);
    for (i = 0; i < pages; ++i) ok += g_mem[i * g_large_page] == (UINT8)(i | 1u);
    return ok;
}

/* hypercall_ping: one diagnostic-wire request that the hypervisor answers
 * with its exit counter (slot 32), the request this program also sends at
 * its start and end. Each request is one CPUID exit and one HV:WIRE serial
 * receipt line, and takes one sequence number. Needs the hypervisor.
 * check = requests that were not accepted. */
static __declspec(noinline) UINT64 work_ping(UINT64 requests)
{
    UINT64 failed = 0, reply = 0;
    while (requests--) failed += !wire_op(HV_WIRE_SLOT_DIAG, 0, 0, 0, &reply, 1);
    return failed;
}

/* tsc_cross_lp_monotonic: this thread (A), bound to the first processor of the process affinity
 * mask, and one helper thread (B) hand a token back and forth through one shared word (busy
 * wait). B visits every other processor of the mask in turn: after each handover back to A it
 * binds itself to the next one, so roundtrip n is received by B on the (n mod others)-th other
 * processor. On receiving the token each reads RDTSC and QPC, after an LFENCE so that neither
 * read executes before the load that saw the token, and compares them with the values the other
 * thread read and published just before it handed the token over: a lower value is a
 * cross-processor monotonicity violation. One roundtrip = A -> B -> A, two handovers.
 * check (kind clock) = violations of both threads, both clocks. A handover that B does not
 * return within g_timeout_ms adds one fault and stops the row like a failed thread handoff
 * (status=skipped, the run fails). With fewer than
 * two processors in the mask the row is unsupported (reason=one_processor). Only the first
 * processor group is used (a DWORD_PTR affinity mask). */
static struct {
    volatile LONG turn, stop;          /* turn 1: B holds the token; stop: B returns */
    volatile UINT64 tsc, qpc;          /* published by the token's latest holder */
    volatile UINT64 peer_violations;   /* B's count; read by A only while A holds the token */
    DWORD_PTR others[MAX_PROCESSORS];  /* the other processors of the mask, one bit each */
    unsigned other_count, next;        /* B's next processor: others[next] */
    int timed_out;                     /* a handover timed out: the row stops */
} g_cross;
static HANDLE g_cross_thread;
static DWORD_PTR g_cross_old_mask;

/* One reception: read both clocks, count those below the other thread's published values, publish. */
static void cross_receive(volatile UINT64 *violations)
{
    LARGE_INTEGER now;
    UINT64 tsc;
    _mm_lfence();
    tsc = HVB_RDTSC();
    QueryPerformanceCounter(&now);
    *violations += (tsc < g_cross.tsc) + ((UINT64)now.QuadPart < g_cross.qpc);
    g_cross.tsc = tsc;
    g_cross.qpc = (UINT64)now.QuadPart;
}
/* B: receive, hand back, move on to the next other processor. Exit code 1 when it cannot. */
static DWORD WINAPI cross_peer(LPVOID unused)
{
    (void)unused;
    for (;;) {
        while (g_cross.turn != 1) {
            if (g_cross.stop) return 0;
            YieldProcessor();
        }
        cross_receive(&g_cross.peer_violations);
        InterlockedExchange(&g_cross.turn, 0);
        if (g_cross.other_count > 1) {
            g_cross.next = (g_cross.next + 1) % g_cross.other_count;
            if (!SetThreadAffinityMask(GetCurrentThread(), g_cross.others[g_cross.next])) return 1;
        }
    }
}
static void teardown_cross(void)
{
    if (g_cross_thread) {
        DWORD code;
        InterlockedExchange(&g_cross.stop, 1);
        ResumeThread(g_cross_thread); /* a peer still suspended by a failed setup */
        if (!join(g_cross_thread)) return;
        if (!GetExitCodeThread(g_cross_thread, &code) || code) g_fail = 1;
        CloseHandle(g_cross_thread);
    }
    if (g_cross_old_mask) SetThreadAffinityMask(GetCurrentThread(), g_cross_old_mask);
    g_cross_thread = NULL; g_cross_old_mask = 0;
}
/* Every failure after CreateThread goes through teardown_cross(), which resumes B before it
 * waits for it to return. */
static int setup_cross(void)
{
    DWORD_PTR processors[MAX_PROCESSORS];
    unsigned count = processor_list(processors);
    if (!count) return SETUP_FAILED;
    if (count == 1) return unsupported("one_processor", 0);
    g_cross.other_count = count - 1; g_cross.next = 0;
    memcpy(g_cross.others, processors + 1, (count - 1) * sizeof processors[0]);
    g_cross.turn = 0; g_cross.stop = 0; g_cross.tsc = 0; g_cross.qpc = 0; g_cross.peer_violations = 0;
    g_cross.timed_out = 0;
    g_cross_old_mask = SetThreadAffinityMask(GetCurrentThread(), processors[0]);
    /* created suspended: B never runs on A's processor */
    if (g_cross_old_mask) g_cross_thread = CreateThread(NULL, 0, cross_peer, NULL, CREATE_SUSPENDED, NULL);
    if (!g_cross_thread || !SetThreadAffinityMask(g_cross_thread, g_cross.others[0]) ||
        ResumeThread(g_cross_thread) == (DWORD)-1) {
        teardown_cross();
        return SETUP_FAILED;
    }
    return SETUP_OK;
}
static __declspec(noinline) UINT64 work_cross(UINT64 roundtrips)
{
    UINT64 violations = 0, start = GetTickCount64();
    unsigned spins = 0;
    g_cross.peer_violations = 0;
    while (roundtrips--) {
        cross_receive(&violations);
        InterlockedExchange(&g_cross.turn, 1);
        while (g_cross.turn != 0) {
            if (++spins & 4095u) { YieldProcessor(); continue; }
            SwitchToThread();
            if (GetTickCount64() - start > g_timeout_ms) { /* B did not hand the token back */
                g_cross.timed_out = 1;
                return violations + g_cross.peer_violations + 1;
            }
        }
        start = GetTickCount64();
    }
    return violations + g_cross.peer_violations;
}

/* The rows that interrupt every other processor. This thread is bound to the first processor of the
 * process affinity mask; on each other one a helper thread uses g_protect_page without pause, so that
 * this address space is in use there.
 *   ipi_broadcast_flush  FlushProcessWriteBuffers; the helpers read the page
 *   tlb_remote_decommit  commit one page of a reserved region, write it, decommit it; the same helpers
 * check = failed calls, plus the helpers that read nothing during the batch: after its last unit a
 * batch waits for each of them, up to g_timeout_ms. A helper that runs costs no wait.
 *   tlb_remote_protect   VirtualProtect of the page, read-only and read/write in turn; each helper
 *                        writes a cache line of its own in it (work_remote_protect) */
static struct {
    HANDLE thread[MAX_PROCESSORS];
    unsigned count;
    volatile LONG stop;
    volatile LONG given; /* how often tlb_remote_protect gave the right to write back */
    struct { volatile UINT64 count, faults; volatile DWORD cpu; UINT8 line[44]; } helper[MAX_PROCESSORS]; /* a cache line each */
} g_remote;
static DWORD_PTR g_remote_old_mask;
static UINT8 *g_decommit;

static DWORD WINAPI remote_reader(LPVOID index)
{
    volatile UINT64 *reads = &g_remote.helper[(UINT_PTR)index].count;
    while (!g_remote.stop) { (void)*g_protect_page; ++*reads; }
    return 0;
}
/* Waits until *@value is no longer @before, up to g_timeout_ms after @start. @return 1 when it changed. */
static int changed(const volatile UINT64 *value, UINT64 before, UINT64 start)
{
    while (*value == before) {
        if (GetTickCount64() - start > g_timeout_ms) return 0;
        YieldProcessor();
    }
    return 1;
}
/* Waits until every helper has read since @before. @return the helpers that did not in time. */
static UINT64 remote_idle(const UINT64 *before)
{
    UINT64 idle = 0, start = GetTickCount64();
    unsigned i;
    for (i = 0; i < g_remote.count; ++i) idle += !changed(&g_remote.helper[i].count, before[i], start);
    return idle;
}
static void teardown_remote(void)
{
    unsigned i;
    InterlockedExchange(&g_remote.stop, 1);
    for (i = 0; i < g_remote.count; ++i) {
        ResumeThread(g_remote.thread[i]); /* a helper still suspended by a failed setup */
        if (join(g_remote.thread[i])) CloseHandle(g_remote.thread[i]);
    }
    if (g_stuck) return; /* a helper may still read the page */
    g_remote.count = 0;
    if (g_remote_old_mask) SetThreadAffinityMask(GetCurrentThread(), g_remote_old_mask);
    g_remote_old_mask = 0;
    if (g_decommit) VirtualFree(g_decommit, 0, MEM_RELEASE);
    g_decommit = NULL;
    teardown_protect();
}
static int start_remote(LPTHREAD_START_ROUTINE helper)
{
    static const UINT64 none[MAX_PROCESSORS] = { 0 };
    DWORD_PTR processors[MAX_PROCESSORS];
    unsigned i, count = processor_list(processors);
    if (!count) return SETUP_FAILED;
    if (count == 1) return unsupported("one_processor", 0);
    memset(&g_remote, 0, sizeof g_remote);
    g_decommit = VirtualAlloc(NULL, 4096, MEM_RESERVE, PAGE_READWRITE);
    g_remote_old_mask = SetThreadAffinityMask(GetCurrentThread(), processors[0]);
    if (setup_protect() != SETUP_OK || !g_decommit || !g_remote_old_mask) goto failed;
    for (i = 1; i < count; ++i) {
        HANDLE thread = CreateThread(NULL, 0, helper, (LPVOID)(UINT_PTR)(i - 1), CREATE_SUSPENDED, NULL);
        if (!thread) goto failed;
        g_remote.thread[g_remote.count++] = thread;
        if (!SetThreadAffinityMask(thread, processors[i]) || ResumeThread(thread) == (DWORD)-1) goto failed;
    }
    if (!remote_idle(none)) return SETUP_OK;
failed:
    teardown_remote();
    return SETUP_FAILED;
}
static int setup_remote(void) { return start_remote(remote_reader); }
static UINT64 remote_batch(UINT64 (*work)(UINT64), UINT64 units)
{
    UINT64 before[MAX_PROCESSORS], failed;
    unsigned i;
    for (i = 0; i < g_remote.count; ++i) before[i] = g_remote.helper[i].count;
    failed = work(units);
    return failed + remote_idle(before);
}
static UINT64 flush_buffers(UINT64 units) { while (units--) FlushProcessWriteBuffers(); return 0; }
static UINT64 commit_decommit(UINT64 units)
{
    UINT64 failed = 0;
    while (units--) {
        volatile UINT8 *page = VirtualAlloc(g_decommit, 4096, MEM_COMMIT, PAGE_READWRITE);
        if (!page) { ++failed; continue; }
        *page = 1;
#pragma warning(suppress: 6250) /* the address range stays reserved for the next unit */
        failed += !VirtualFree(g_decommit, 4096, MEM_DECOMMIT);
    }
    return failed;
}
static __declspec(noinline) UINT64 work_broadcast(UINT64 units) { return remote_batch(flush_buffers, units); }
static __declspec(noinline) UINT64 work_remote_decommit(UINT64 units) { return remote_batch(commit_decommit, units); }

/* tlb_remote_protect. A helper that only reads is not interrupted: Windows changes the right without a
 * message to the other processors when nobody wrote the page since the right was given (seen in trials
 * 320 and 321 and without the hypervisor; README). So each helper writes, and the row proves every
 * taking by the helper's own access violation. One pair of units:
 *   take the right; every helper must fault, on another processor than this one, and its line must
 *   not change any more; give the right back; every helper must write again.
 * check = protect_failed (calls) + protect_unseen (helpers that did not fault or did not write again
 * within g_timeout_ms; the row then stops) + protect_late_writes (lines that changed after the taking
 * had returned) + protect_same_processor (faults on this thread's processor). */
static struct {
    UINT64 takes, faults, failed, unseen, late_writes, same_processor; /* since measure() cleared them */
    int timed_out;
} g_protect;

static volatile UINT64 *protect_line(unsigned helper) { return (volatile UINT64 *)(g_protect_page + 64u * helper); }
/* Exception filter: the refused write to @line and nothing else. */
static int write_refused(const EXCEPTION_POINTERS *e, const volatile UINT64 *line)
{
    const EXCEPTION_RECORD *r = e->ExceptionRecord;
    return r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->ExceptionInformation[0] == 1 &&
           r->ExceptionInformation[1] == (UINT_PTR)line ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}
static DWORD WINAPI remote_writer(LPVOID index)
{
    const unsigned n = (unsigned)(UINT_PTR)index;
    volatile UINT64 *line = protect_line(n);
    while (!g_remote.stop) {
        __try {
            while (!g_remote.stop) { ++*line; ++g_remote.helper[n].count; }
        } __except (write_refused(GetExceptionInformation(), line)) {
            /* read before the fault is reported: the right comes back only after that */
            const LONG given = g_remote.given;
            g_remote.helper[n].cpu = GetCurrentProcessorNumber();
            ++g_remote.helper[n].faults;
            while (g_remote.given == given && !g_remote.stop) YieldProcessor();
        }
    }
    return 0;
}
static int setup_remote_protect(void)
{
    memset(&g_protect, 0, sizeof g_protect);
    return start_remote(remote_writer);
}
static __declspec(noinline) UINT64 work_remote_protect(UINT64 units)
{
    UINT64 faults[MAX_PROCESSORS], written[MAX_PROCESSORS], takes, failed = 0, unseen = 0, late = 0, same = 0;
    const DWORD here = GetCurrentProcessorNumber();
    DWORD old;
    unsigned i;
    for (takes = 0; takes < units / 2 && !g_protect.timed_out; ++takes) {
        const UINT64 start = GetTickCount64();
        for (i = 0; i < g_remote.count; ++i) faults[i] = g_remote.helper[i].faults;
        failed += !VirtualProtect((void *)g_protect_page, 4096, PAGE_READONLY, &old);
        for (i = 0; i < g_remote.count; ++i) written[i] = *protect_line(i);
        for (i = 0; i < g_remote.count; ++i) {
            if (changed(&g_remote.helper[i].faults, faults[i], start)) {
                ++g_protect.faults;
                same += g_remote.helper[i].cpu == here;
            } else { ++unseen; g_protect.timed_out = 1; }
        }
        for (i = 0; i < g_remote.count; ++i) {
            late += *protect_line(i) != written[i];
            written[i] = *protect_line(i);
        }
        failed += !VirtualProtect((void *)g_protect_page, 4096, PAGE_READWRITE, &old);
        InterlockedIncrement(&g_remote.given);
        for (i = 0; i < g_remote.count && !g_protect.timed_out; ++i)
            if (!changed(protect_line(i), written[i], start)) { ++unseen; g_protect.timed_out = 1; }
    }
    g_protect.takes += takes; g_protect.failed += failed; g_protect.unseen += unseen;
    g_protect.late_writes += late; g_protect.same_processor += same;
    return failed + unseen + late + same;
}

/* vcpu_state_isolation: one thread bound to each processor of the mask runs hvb_state_loop
 * (hvbench_state.asm) again and again for @ms milliseconds, each call with other values in the 15
 * general registers, XMM0-XMM15, ST(0)-ST(7), MXCSR and the x87 control word, and compares what comes
 * back. Meanwhile this thread, bound nowhere, makes exits, changes page tables and yields. The loop
 * itself exits every 16384 rounds. check = registers that came back wrong, plus processors whose
 * thread compared nothing or could not be started. */
#define STATE_BLOCKS 32u
enum { STATE_GPR, STATE_SSE, STATE_X87, STATE_CONTROL, STATE_IDLE, STATE_KINDS };
typedef struct { UINT64 checks, wrong[STATE_KINDS]; unsigned processor; } StateThread;
static StateThread g_state[MAX_PROCESSORS];
static volatile LONG g_state_stop;
static UINT64 g_state_checks, g_state_wrong[STATE_KINDS]; /* of the latest batch, over all threads */

/* Values that no two threads and no two calls share. The control words mask every exception.
 * AMD APM vol. 1 (24592 rev. 3.25), physical pages of the combined PDF (40332): MXCSR 156-157, x87
 * control word 333, its precision values 349 (01b is reserved), extended format 340-341. */
static void state_fill(HvbState *s, unsigned processor, UINT64 call)
{
    UINT64 seed = (UINT64)(processor + 1u) << 40 | call;
    unsigned i;
    memset(s, 0, sizeof *s);
    for (i = 0; i < 15; ++i) s->gpr[i] = splitmix_next(&seed);
    for (i = 0; i < 16; ++i) { s->xmm[i][0] = splitmix_next(&seed); s->xmm[i][1] = splitmix_next(&seed); }
    for (i = 0; i < 8; ++i) { /* a normal number in extended format */
        UINT64 mantissa = splitmix_next(&seed) | 1ull << 63, r = splitmix_next(&seed);
        UINT16 top = (UINT16)((r & 0x8000u) | (0x3c00u + (r & 0x7ffu)));
        memcpy(s->x87[i], &mantissa, 8); memcpy(s->x87[i] + 8, &top, 2);
    }
    /* MXCSR: rounding, flush to zero and the six sticky flags vary; x87: rounding and precision */
    s->mxcsr = 0x1f80u | (UINT32)(splitmix_next(&seed) & 0xe03fu);
    s->fcw = (UINT16)(0x027fu | (splitmix_next(&seed) & 0x0d00u));
}
static void state_compare(const HvbState *want, const HvbState *got, UINT64 *wrong)
{
    unsigned i;
    for (i = 0; i < 15; ++i) wrong[STATE_GPR] += want->gpr[i] != got->gpr[i];
    for (i = 0; i < 16; ++i) wrong[STATE_SSE] += memcmp(want->xmm[i], got->xmm[i], 16) != 0;
    for (i = 0; i < 8; ++i) wrong[STATE_X87] += memcmp(want->x87[i], got->x87[i], 10) != 0;
    wrong[STATE_CONTROL] += (want->mxcsr != got->mxcsr) + (want->fcw != got->fcw);
}
static DWORD WINAPI state_thread(LPVOID argument)
{
    StateThread *t = argument;
    HvbState in, out;
    while (!g_state_stop) {
        state_fill(&in, t->processor, t->checks);
        in.blocks = STATE_BLOCKS;
        memset(&out, 0, sizeof out);
        hvb_state_loop(&in, &out);
        state_compare(&in, &out, t->wrong);
        ++t->checks;
    }
    return 0;
}
static int setup_state(void)
{
    DWORD_PTR processors[MAX_PROCESSORS];
    unsigned count = processor_list(processors);
    return !count ? SETUP_FAILED : count == 1 ? unsupported("one_processor", 0) : SETUP_OK;
}
static __declspec(noinline) UINT64 work_state(UINT64 ms)
{
    DWORD_PTR processors[MAX_PROCESSORS];
    HANDLE thread[MAX_PROCESSORS];
    UINT64 start = GetTickCount64(), check = 0, samples[2];
    unsigned i, k, count = processor_list(processors);
    memset(g_state, 0, sizeof g_state);
    memset(g_state_wrong, 0, sizeof g_state_wrong);
    g_state_checks = 0; g_state_stop = 0;
    for (i = 0; i < count; ++i) {
        g_state[i].processor = i;
        thread[i] = CreateThread(NULL, 0, state_thread, &g_state[i], CREATE_SUSPENDED, NULL);
        if (!thread[i]) continue;
        if (!SetThreadAffinityMask(thread[i], processors[i])) InterlockedExchange(&g_state_stop, 1);
        ResumeThread(thread[i]);
    }
    while (!g_state_stop && GetTickCount64() - start < ms) {
        hvb_cpuid_loop(0, 16);
        hvb_rdtsc_lfence_loop(16, samples);
        if (prepare_mem(16)) {
            DWORD old;
            work_touch(16);
            VirtualProtect((void *)g_mem, 4096, PAGE_READONLY, &old);
            cleanup_mem();
        }
        SwitchToThread();
    }
    InterlockedExchange(&g_state_stop, 1);
    for (i = 0; i < count; ++i) {
        if (thread[i] && join(thread[i])) CloseHandle(thread[i]);
        g_state_checks += g_state[i].checks;
        g_state[i].wrong[STATE_IDLE] = !g_state[i].checks;
        for (k = 0; k < STATE_KINDS; ++k) { g_state_wrong[k] += g_state[i].wrong[k]; check += g_state[i].wrong[k]; }
    }
    return check;
}

/* mem_random_chase: one node in each of RANDOM_NODES 4 KiB pages of a 256 MiB buffer, at the
 * 64-byte line (page mod 64) of its page; each node holds the address of its successor. The
 * successors form one cycle through all nodes in random order (Fisher-Yates over the page
 * numbers, fixed seed), recorded in g_random_order. One unit = one load. RANDOM_NODES is odd,
 * so a batch of a power-of-two number of loads does not end where it began.
 * check = all loads of a batch whose walk does not end on the node the recorded order gives
 * for its load count. */
#define RANDOM_NODES 65535u
static UINT32 *g_random_order; /* RANDOM_NODES entries, allocated by the row's setup: the program's image does not hold them */
static UINT64 g_random_step; /* position in g_random_order of the node the next batch starts on */
static UINT8 *random_node(UINT32 page) { return g_buf + ((UINT64)page << 12) + ((page & 63u) << 6); }
static void teardown_random_chase(void)
{
    if (g_random_order) VirtualFree(g_random_order, 0, MEM_RELEASE);
    g_random_order = NULL;
    buffer_teardown();
}
static int setup_random_chase(void)
{
    UINT64 i, state = 0x6876626e72616e64ull; /* fixed: the same cycle in every run */
    g_random_order = VirtualAlloc(NULL, RANDOM_NODES * sizeof *g_random_order, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    g_buf = VirtualAlloc(NULL, (SIZE_T)(256ull * MIB), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!g_random_order || !g_buf) { teardown_random_chase(); return SETUP_FAILED; }
    g_buf_bytes = 256ull * MIB;
    for (i = 0; i < RANDOM_NODES; ++i) g_random_order[i] = (UINT32)i;
    for (i = RANDOM_NODES - 1; i > 0; --i) {
        UINT64 j = splitmix_next(&state) % (i + 1);
        UINT32 t = g_random_order[i];
        g_random_order[i] = g_random_order[j]; g_random_order[j] = t;
    }
    /* writes every page used, so no timed load is a first touch */
    for (i = 0; i < RANDOM_NODES; ++i)
        *(UINT8 **)random_node(g_random_order[i]) = random_node(g_random_order[(i + 1) % RANDOM_NODES]);
    g_random_step = 0;
    return SETUP_OK;
}
static __declspec(noinline) UINT64 work_random_chase(UINT64 loads)
{
    const UINT8 *at = random_node(g_random_order[g_random_step]);
    UINT64 i;
    for (i = 0; i < loads; ++i) at = *(const UINT8 *const *)at;
    g_random_step = (g_random_step + loads) % RANDOM_NODES;
    return at == random_node(g_random_order[g_random_step]) ? 0 : loads;
}

/* timer_wait_500us: NtDelayExecution with a relative timeout of 500 us (no timer object), with a
 * timer resolution of 1 ms requested for the length of the row (timeBeginPeriod). One unit = one
 * wait. check = waits that did not return STATUS_SUCCESS; run_batch() counts all waits of a
 * batch that took less than waits x 500 us, less 1 ms. A batch holds at least 8 waits, so that
 * floor is never below 3 ms. */
typedef LONG (NTAPI *NtDelayExecutionFn)(BOOLEAN, PLARGE_INTEGER);
typedef UINT (WINAPI *TimePeriodFn)(UINT);
static NtDelayExecutionFn g_nt_delay;
static TimePeriodFn g_time_end_period;
/* winmm is loaded here and not linked: process_spawn times the start of this program, whose
 * imports stay as they were. timeBeginPeriod returns 0 (TIMERR_NOERROR) on success. */
static int setup_timer_wait(void)
{
    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    HMODULE winmm = LoadLibraryExW(L"winmm.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    TimePeriodFn begin = winmm ? (TimePeriodFn)(void *)GetProcAddress(winmm, "timeBeginPeriod") : NULL;
    g_time_end_period = winmm ? (TimePeriodFn)(void *)GetProcAddress(winmm, "timeEndPeriod") : NULL;
    if (ntdll && !g_nt_delay)
        g_nt_delay = (NtDelayExecutionFn)(void *)GetProcAddress(ntdll, "NtDelayExecution");
    return g_nt_delay && begin && g_time_end_period && begin(1) == 0 ? SETUP_OK : SETUP_FAILED;
}
static void teardown_timer_wait(void) { g_time_end_period(1); }
static __declspec(noinline) UINT64 work_timer_wait_500us(UINT64 units)
{
    UINT64 failed = 0;
    LARGE_INTEGER due;
    due.QuadPart = -5000ll; /* 500 us from now, in 100 ns units */
    while (units--) failed += g_nt_delay(FALSE, &due) != 0;
    return failed;
}

/** What the check value of a row is; printed as check_kind=<name>.
 * CHECK_VALUE: informational (a checksum, a sum, a count of successes); any
 * value is legitimate and none fails the run. CHECK_FAILED_UNITS: units whose
 * call failed, or whose work the row's check did not find done (mem_random_chase,
 * timer_wait_500us). CHECK_CLOCK: clock faults of a clock row: samples lower than
 * their predecessor within one call of the sampling loop. The predecessor
 * restarts in every call, so a step between two batches is not counted by
 * the row; equal samples count as forward. For the last two every nonzero
 * check of any batch, calibration included, is added to errors= and fails
 * the run. */
enum { CHECK_VALUE, CHECK_FAILED_UNITS, CHECK_CLOCK };
static const char *const check_kind_names[] = { "value", "failed_units", "clock" };

/** One row of the benchmark.
 * run(units) does @units units of work and returns the row's check value.
 * prepare/cleanup run around every batch, inside the profile window but
 * outside the timed region; setup/teardown run once, outside the window.
 * check_kind: CHECK_VALUE, CHECK_FAILED_UNITS or CHECK_CLOCK (above).
 * hv_only: the row needs the hypervisor's wire and is unsupported without it. */
typedef struct {
    const char *name, *unit;
    int ratio;              /* 1: comparable between the two arms */
    UINT64 (*run)(UINT64);
    int (*prepare)(UINT64);
    void (*cleanup)(void);
    UINT64 min_units, max_units; /* equal: fixed work, one batch */
    int (*setup)(void);
    void (*teardown)(void);
    int check_kind, hv_only;
} Workload;

/* Names and units are those of the benchmark figures' rows (lab/measurement/README.md has the
 * table: what each row does and which rows are not implemented). The caps bound one batch where
 * a unit is slow or where one exit per unit could otherwise run for millions of units. */
static Workload workloads[] = {
    { "compute_splitmix",           "iteration", 1, work_splitmix, 0, 0, 1u << 16, 1ull << 34, 0, 0, CHECK_VALUE, 0 },
    { "cpuid_leaf0",                "op",        1, work_cpuid0, 0, 0, 16, 1u << 24, 0, 0, CHECK_VALUE, 0 },
    { "cpuid_leaf1",                "op",        1, work_cpuid1, 0, 0, 16, 1u << 24, 0, 0, CHECK_VALUE, 0 },
    { "mem_first_touch_4k",         "page",      1, work_touch, prepare_mem, cleanup_mem, 256, 16384, 0, 0, CHECK_VALUE, 0 },
    { "syscall_nt_query_process",   "op",        1, work_syscall, prepare_syscall, 0, 64, 1u << 26, 0, 0, CHECK_FAILED_UNITS, 0 },
    { "qpc_read",                   "op",        1, work_qpc, 0, 0, 64, 1u << 28, 0, 0, CHECK_CLOCK, 0 },
    { "rdtsc_lfence",               "op",        1, work_rdtsc, 0, 0, 64, 1u << 28, 0, 0, CHECK_CLOCK, 0 },
    { "rdtscp",                     "op",        1, work_rdtscp, 0, 0, 64, 1u << 28, setup_rdtscp, 0, CHECK_CLOCK, 0 },
    { "syscall_process_id",         "op",        1, work_process_id, 0, 0, 64, 1u << 26, setup_process_id, teardown_process_id, CHECK_FAILED_UNITS, 0 },
    { "current_processor_number",   "op",        1, work_processor_number, 0, 0, 1024, 1ull << 30, 0, 0, CHECK_VALUE, 0 },
    { "yield_sleep0",               "op",        1, work_sleep0, 0, 0, 64, 1u << 26, 0, 0, CHECK_VALUE, 0 },
    { "yield_switch_thread",        "op",        1, work_switch_thread, 0, 0, 64, 1u << 26, 0, 0, CHECK_VALUE, 0 },
    { "context_switch_same_vp",     "roundtrip", 1, work_switch, 0, 0, 16, 1u << 22, setup_switch, teardown_switch, CHECK_FAILED_UNITS, 0 },
    { "timer_arm_cancel",           "op",        1, work_timer_arm_cancel, 0, 0, 64, 1u << 24, setup_timer, teardown_timer, CHECK_FAILED_UNITS, 0 },
    { "timer_wake_500us",           "wait",      1, work_timer_wake_500us, 0, 0, 1, 256, setup_timer, teardown_timer, CHECK_FAILED_UNITS, 0 },
    { "timer_wake_5ms",             "wait",      1, work_timer_wake_5ms, 0, 0, 1, 64, setup_timer, teardown_timer, CHECK_FAILED_UNITS, 0 },
    { "tlb_shootdown_protect",      "protect",   1, work_protect, 0, 0, 64, 1u << 24, setup_protect, teardown_protect, CHECK_FAILED_UNITS, 0 },
    { "mem_page_touch",             "page",      1, work_page_touch, 0, 0, 1024, 1u << 26, setup_page_touch, buffer_teardown, CHECK_VALUE, 0 },
    { "mem_bandwidth_read_64mib",   "MiB",       1, work_bandwidth_read, 0, 0, 16, 1u << 16, setup_bandwidth_64, buffer_teardown, CHECK_VALUE, 0 },
    { "mem_bandwidth_read_256mib",  "MiB",       1, work_bandwidth_read, 0, 0, 16, 1u << 16, setup_bandwidth_256, buffer_teardown, CHECK_VALUE, 0 },
    { "mem_dense_chase_64mib",      "access",    1, work_chase, 0, 0, 4096, 1u << 28, setup_chase_64, buffer_teardown, CHECK_VALUE, 0 },
    { "mem_dense_chase_256mib",     "access",    1, work_chase, 0, 0, 4096, 1u << 28, setup_chase_256, buffer_teardown, CHECK_VALUE, 0 },
    { "process_spawn",              "process",   1, work_spawn, 0, 0, 1, 16, setup_spawn, 0, CHECK_FAILED_UNITS, 0 },
    { "file_write_unbuffered",      "MiB",       1, work_file_write, 0, 0, 1, 64, setup_file, 0, CHECK_FAILED_UNITS, 0 },
    { "file_read_unbuffered",       "MiB",       1, work_file_read, 0, 0, 1, 64, setup_file, file_close, CHECK_FAILED_UNITS, 0 },
    { "mem_first_touch_large_page", "page",      0, work_touch_large, prepare_large, cleanup_mem, 1, 64, setup_large, 0, CHECK_VALUE, 0 },
    { "hypercall_ping",             "request",   0, work_ping, 0, 0, 1, 64, 0, 0, CHECK_FAILED_UNITS, 1 },
    { "idle_sleep",                 "ms",        0, work_sleep, 0, 0, 1000, 1000, 0, 0, CHECK_VALUE, 0 },
    { "tsc_cross_lp_monotonic",     "roundtrip", 1, work_cross, 0, 0, 16, 1u << 24, setup_cross, teardown_cross, CHECK_CLOCK, 0 },
    { "mem_random_chase",           "access",    1, work_random_chase, 0, 0, 4096, 1u << 28, setup_random_chase, teardown_random_chase, CHECK_FAILED_UNITS, 0 },
    { "timer_wait_500us",           "wait",      1, work_timer_wait_500us, 0, 0, 8, 256, setup_timer_wait, teardown_timer_wait, CHECK_FAILED_UNITS, 0 },
    { "ipi_wake_pingpong",          "roundtrip", 1, work_wake, 0, 0, 16, 1u << 22, setup_wake, teardown_switch, CHECK_FAILED_UNITS, 0 },
    { "ipi_broadcast_flush",        "op",        1, work_broadcast, 0, 0, 64, 1u << 24, setup_remote, teardown_remote, CHECK_FAILED_UNITS, 0 },
    { "tlb_remote_protect",         "protect",   1, work_remote_protect, 0, 0, 16, 1u << 24, setup_remote_protect, teardown_remote, CHECK_FAILED_UNITS, 0 },
    { "tlb_remote_decommit",        "decommit",  1, work_remote_decommit, 0, 0, 64, 1u << 24, setup_remote, teardown_remote, CHECK_FAILED_UNITS, 0 },
    { "vcpu_state_isolation",       "ms",        0, work_state, 0, 0, 3000, 3000, setup_state, 0, CHECK_FAILED_UNITS, 0 },
};

/** Clock faults of a row that samples one clock in a loop (printed as clock_backward,
 * clock_early, clock_late, clock_stalled); their sum is the batch's check. */
enum { FAULT_BACKWARD, FAULT_EARLY, FAULT_LATE, FAULT_STALLED, FAULT_KINDS };
typedef struct { UINT64 qpc, tsc, check, fault[FAULT_KINDS]; } Batch;

enum { SAMPLES_NONE, SAMPLES_QPC, SAMPLES_TSC };
/* The clock a row samples in one loop that reports its first and last sample in g_samples. */
static int sampled_clock(const Workload *w)
{
    return w->run == work_qpc ? SAMPLES_QPC : w->run == work_rdtsc || w->run == work_rdtscp ? SAMPLES_TSC
                                                                                             : SAMPLES_NONE;
}

static double qpc_ns(UINT64 ticks) { return (double)ticks * 1e9 / (double)g_qpc_hz; }

/* One batch between four harness reads: QPC, RDTSC, the work, RDTSC, QPC. For a row that samples
 * a clock, the faults of its samples against those reads are added to the batch's check. */
static int run_batch(const Workload *w, UINT64 units, Batch *batch)
{
    UINT64 q0, q1, t0, t1;
    unsigned i;
    int clock = sampled_clock(w);
    if (w->prepare && !w->prepare(units)) return 0;
    q0 = harness_qpc();
    t0 = harness_tsc();
    batch->check = w->run(units);
    t1 = harness_tsc();
    q1 = harness_qpc();
    if (w->cleanup) w->cleanup();
    batch->qpc = q1 - q0;
    batch->tsc = t1 - t0;
    memset(batch->fault, 0, sizeof batch->fault);
    if (clock != SAMPLES_NONE) {
        int qpc = clock == SAMPLES_QPC;
        batch->fault[FAULT_BACKWARD] = batch->check;
        batch->fault[FAULT_EARLY] = g_samples[0] < (qpc ? q0 : t0);
        batch->fault[FAULT_LATE] = g_samples[1] > (qpc ? q1 : t1);
        batch->fault[FAULT_STALLED] = g_samples[1] <= g_samples[0] &&
            (qpc ? lasted_two_ticks(&g_qpc_chain, q0, &g_tsc_chain, t0, t0, t1)
                 : lasted_two_ticks(&g_tsc_chain, t0, &g_qpc_chain, q0, q0, q1));
        for (batch->check = 0, i = 0; i < FAULT_KINDS; ++i) batch->check += batch->fault[i];
    }
    /* timer_wait_500us: the batch must have lasted the time its waits asked for */
    if (w->run == work_timer_wait_500us && qpc_ns(batch->qpc) + 1e6 < (double)units * 500e3) batch->check = units;
    /* No further calibration or timing after a failed child or peer handoff, or beside a stuck helper. */
    if (g_stuck) return 0;
    return !batch->check || (w->run != work_spawn && w->run != work_switch && w->run != work_wake &&
                             !(w->run == work_cross && g_cross.timed_out) &&
                             !(w->run == work_remote_protect && g_protect.timed_out));
}

static int compare_double(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

/* The one window buffer (fixed memory). */
static StockXprofRow g_rows[MAX_ROWS];
static UINT64 g_meta[STOCK_XPROF_META_SMP_COUNT];
static UINT32 g_row_count;
static StockXprofVcpuRow g_vcpu_rows[STOCK_XPROF_VCPUS_MAX]; /* layout 4 */
static UINT32 g_vcpu_count;
static unsigned g_layout; /* the profile layout the board speaks (probe_profile) */
enum { WINDOW_SESSION_REPLACED = StockXprofClientNoMark + 1 };

/* Latch (total or delta) and read one profile window into the buffer.
 * @since: g_reestablished when the window opened (after its accepted MARK
 * for a delta). If the read succeeded but the session had to be
 * re-established since then, another client was active on the single
 * session: the window may hold its exits or its latch, and is reported as
 * session_replaced instead of ok. */
static int read_window(int delta, UINT64 since, WindowClocks *clocks)
{
    int status = g_layout == STOCK_XPROF_LAYOUT_SMP
        ? stock_xprof_client_read_smp(wire_call, clocks, delta, g_rows, MAX_ROWS, &g_row_count, g_meta, g_vcpu_rows,
                                      STOCK_XPROF_VCPUS_MAX, &g_vcpu_count)
        : stock_xprof_client_read(wire_call, clocks, delta, g_rows, MAX_ROWS, &g_row_count, g_meta);
    return status == StockXprofClientOk && g_reestablished != since ? WINDOW_SESSION_REPLACED : status;
}

/* A whole-run window. In layout 4 its TSC and REF spans begin at the first guest entry of the vCPU
 * that asks, and print_window() subtracts the REF of __at_start__ from that of __at_end__: both are
 * asked for on the first processor. The thread is bound for the reads only, not for the rows. */
static int read_total(WindowClocks *clocks)
{
    UINT64 since = g_reestablished;
    DWORD_PTR processors[MAX_PROCESSORS], old = 0;
    int status;
    if (g_layout == STOCK_XPROF_LAYOUT_SMP &&
        (!processor_list(processors) || (old = SetThreadAffinityMask(GetCurrentThread(), processors[0])) == 0))
        g_fail = 1;
    status = read_window(0, since, clocks);
    if (old) SetThreadAffinityMask(GetCurrentThread(), old);
    return status;
}

/* Nonzero when @rax is a MARK reply that took the mark under the board's layout. */
static int mark_taken(UINT64 rax)
{
    return rax >> 32 == ((STOCK_XPROF_TAG_OF(g_layout) << 8) | STOCK_XPROF_ST_OK);
}

/* Asks for the exit profile with a MARK of layout 2. A board with several vCPUs answers it with
 * layout 4 (BAD_VERSION, stock_exit_profile_wire.h), and the MARK is repeated in that layout.
 * Without retry: a refusal must not disturb the sequence the end marker relies on. */
static int probe_profile(void)
{
    UINT64 rax = 0;
    g_layout = STOCK_XPROF_LAYOUT;
    if (!wire_op(HV_WIRE_SLOT_EXIT_PROFILE, STOCK_XPROF_OP_MARK, g_layout, 0, &rax, 0)) return 0;
    if (rax == stock_xprof_tagged_as(STOCK_XPROF_LAYOUT_SMP, STOCK_XPROF_ST_BAD_VERSION, STOCK_XPROF_LAYOUT_SMP)) {
        g_layout = STOCK_XPROF_LAYOUT_SMP;
        if (!wire_op(HV_WIRE_SLOT_EXIT_PROFILE, STOCK_XPROF_OP_MARK, g_layout, 0, &rax, 0)) return 0;
    }
    return mark_taken(rax);
}

/* Print the window read by read_window(), whose result is @status. A delta window also carries
 * the guest's clocks of g_window_clocks, their reference_bound() against its REF span and the
 * slack that bound allowed (ns and as a fraction of the reference span). __at_start__ keeps its
 * REF; __at_end__, when both total windows were read, carries the whole-run comparison: guest QPC
 * from before the LATCH_TOTAL of __at_start__ to after that of __at_end__ against the REF between
 * them, same bounds (run_*). A verdict other than ok fails the run. */
static int g_start_ok;
static void print_window(const char *name, int delta, int status)
{
    char guest[320] = "", board[96] = "";
    static const char *const status_names[] = { "ok", "rejected", "protocol", "short", "bad_version", "no_mark",
                                                "session_replaced" };
    const StockXprofRow *rows = g_rows;
    const UINT64 *meta = g_meta;
    UINT32 count = g_row_count, i;
    if (status != StockXprofClientOk) {
        emit("HVBENCH_XPROF v=1 workload=%s window=%s status=%s rows=%u\n", name, delta ? "delta" : "total",
             status_names[status], count);
        g_fail = 1;
        return;
    }
    /* SUM == TOTAL: every exit the run loop counted has a kind. host + guest
     * + serial + fast == elapsed: the intervals tile the window. fast is
     * what a hypervisor's entry stub retired without reaching its run loop,
     * zero where it retires nothing. In layout 4 the lock cycles are a part
     * of their own and elapsed is the sum over the vCPUs. */
    {
        int smp = g_layout == STOCK_XPROF_LAYOUT_SMP;
        int sum_ok = meta[STOCK_XPROF_META_SUM_COUNTS] == meta[STOCK_XPROF_META_TOTAL_EXITS];
        int tile_ok = meta[STOCK_XPROF_META_HOST_CYCLES] + meta[STOCK_XPROF_META_GUEST_CYCLES] +
                      meta[STOCK_XPROF_META_SERIAL_CYCLES] + meta[STOCK_XPROF_META_FAST_CYCLES] +
                      (smp ? meta[STOCK_XPROF_META_LOCK_CYCLES] : 0) ==
                      meta[smp ? STOCK_XPROF_META_ELAPSED_SUM : STOCK_XPROF_META_TSC_ELAPSED];
        if (smp)
            snprintf(board, sizeof board, " vcpus=%llu lock_cycles=%llu elapsed_sum=%llu", meta[STOCK_XPROF_META_VCPUS],
                     meta[STOCK_XPROF_META_LOCK_CYCLES], meta[STOCK_XPROF_META_ELAPSED_SUM]);
        if (!sum_ok) g_fail = 1;
        UINT64 ref = meta[STOCK_XPROF_META_REF_ELAPSED];
        double slack;
        if (delta) {
            const WindowClocks *c = &g_window_clocks;
            int verdict = reference_bound(c->q[3] - c->q[0], c->q[1] - c->q[0], c->q[3] - c->q[2], ref, &slack);
            if (verdict != REF_OK) g_fail = 1;
            snprintf(guest, sizeof guest,
                     " guest_qpc_span=%llu guest_qpc_mark=%llu guest_qpc_latch=%llu guest_tsc_span=%llu "
                     "guest_tsc_inner=%llu tsc_per_ref=%.6f ref_check=%s ref_slack_ns=%.0f ref_slack_frac=%.6e",
                     c->q[3] - c->q[0], c->q[1] - c->q[0], c->q[3] - c->q[2], c->t[3] - c->t[0], c->t[2] - c->t[1],
                     ref ? (double)(c->t[3] - c->t[0]) / (double)ref : 0.0, ref_check_names[verdict], slack,
                     ref ? slack / ((double)ref * 100.0) : 0.0);
        } else if (!strcmp(name, "__at_start__")) {
            g_start_ref = ref; g_start_ok = 1;
        } else if (g_start_ok && ref > g_start_ref) {
            const WindowClocks *s = &g_total_start, *e = &g_total_end;
            UINT64 run_ref = ref - g_start_ref;
            int verdict = reference_bound(e->q[3] - s->q[2], s->q[3] - s->q[2], e->q[3] - e->q[2], run_ref, &slack);
            if (verdict != REF_OK) g_fail = 1;
            snprintf(guest, sizeof guest,
                     " run_guest_qpc_span=%llu run_guest_qpc_start=%llu run_guest_qpc_end=%llu run_ref_100ns=%llu "
                     "run_ref_check=%s run_ref_slack_ns=%.0f run_ref_slack_frac=%.6e",
                     e->q[3] - s->q[2], s->q[3] - s->q[2], e->q[3] - e->q[2], run_ref, ref_check_names[verdict], slack,
                     slack / ((double)run_ref * 100.0));
        } else g_fail = 1; /* no reference span between the two total windows */
        emit("HVBENCH_XPROF v=1 workload=%s window=%s status=ok rows=%u total_exits=%llu sum_counts=%llu sum=%s "
             "ovf_count=%llu ovf_cycles=%llu ovf_last=0x%llx host_cycles=%llu guest_cycles=%llu serial_cycles=%llu "
             "fast_count=%llu fast_cycles=%llu tsc_elapsed=%llu tiling=%s ref_100ns=%llu tsc_backward=%llu%s%s\n",
             name, delta ? "delta" : "total", count, meta[STOCK_XPROF_META_TOTAL_EXITS],
             meta[STOCK_XPROF_META_SUM_COUNTS], sum_ok ? "ok" : "MISMATCH", meta[STOCK_XPROF_META_OVF_COUNT],
             meta[STOCK_XPROF_META_OVF_CYCLES], meta[STOCK_XPROF_META_OVF_LAST], meta[STOCK_XPROF_META_HOST_CYCLES],
             meta[STOCK_XPROF_META_GUEST_CYCLES], meta[STOCK_XPROF_META_SERIAL_CYCLES],
             meta[STOCK_XPROF_META_FAST_COUNT], meta[STOCK_XPROF_META_FAST_CYCLES],
             meta[STOCK_XPROF_META_TSC_ELAPSED], tile_ok ? "ok" : "gap", meta[STOCK_XPROF_META_REF_ELAPSED],
             meta[STOCK_XPROF_META_TSC_BACKWARD], board, guest);
    }
    for (i = 0; i < count; ++i)
        emit("HVBENCH_XEXIT v=1 workload=%s window=%s exitcode=0x%llx count=%llu cycles=%llu\n", name,
             delta ? "delta" : "total", rows[i].key, rows[i].count, rows[i].cycles);
    for (i = 0; g_layout == STOCK_XPROF_LAYOUT_SMP && i < g_vcpu_count; ++i) {
        const UINT64 *f = g_vcpu_rows[i].field;
        emit("HVBENCH_XVCPU v=1 workload=%s window=%s vcpu=%u exits=%llu host_cycles=%llu guest_cycles=%llu "
             "lock_cycles=%llu tsc_elapsed=%llu tsc_backward=%llu\n", name, delta ? "delta" : "total", i,
             f[STOCK_XPROF_VCPU_EXITS], f[STOCK_XPROF_VCPU_HOST], f[STOCK_XPROF_VCPU_GUEST], f[STOCK_XPROF_VCPU_LOCK],
             f[STOCK_XPROF_VCPU_ELAPSED], f[STOCK_XPROF_VCPU_BACKWARD]);
    }
}

static int measure(const Workload *w, unsigned index, UINT64 target_ms, unsigned batches)
{
    Batch batch[MAX_BATCHES];
    double ns[MAX_BATCHES], cycles[MAX_BATCHES];
    UINT64 units = w->min_units, qpc = 0, tsc = 0, check = 0, rax = 0, since, calib_units = 0, errors = 0;
    UINT64 faults[FAULT_KINDS] = { 0 };
    char fault_text[320] = "";
    unsigned i, k, capped = 0, helpers;
    int marked = 0, window = StockXprofClientRejected, ready = SETUP_OK;

    if (w->hv_only && g_wire != WIRE_OK) ready = unsupported("no_hypervisor", 0);
    else if (w->setup) ready = w->setup();
    if (ready == SETUP_UNSUPPORTED) goto unavailable;
    if (ready != SETUP_OK) goto skipped;
    if (w->min_units == w->max_units) batches = 1;
    else for (;;) { /* calibration, outside the profile window */
        if (!run_batch(w, units, &batch[0])) goto skipped;
        calib_units += units; errors += batch[0].check;
        if (qpc_ns(batch[0].qpc) >= (double)target_ms * 1e6) break;
        if (units >= w->max_units) { capped = 1; break; }
        units = units * 2 > w->max_units ? w->max_units : units * 2;
    }
    if (g_profile) { /* the MARK between the window's first two pairs of harness reads (WindowClocks) */
        g_window_clocks.q[0] = harness_qpc(); g_window_clocks.t[0] = harness_tsc();
        marked = wire_call(0, STOCK_XPROF_OP_MARK, g_layout, 0, &rax) && mark_taken(rax);
        g_window_clocks.t[1] = harness_tsc(); g_window_clocks.q[1] = harness_qpc();
    }
    since = g_reestablished;
    memset(&g_rounds, 0, sizeof g_rounds);
    memset(&g_protect, 0, sizeof g_protect);
    for (i = 0; i < batches; ++i) {
        if (!run_batch(w, units, &batch[i])) goto skipped;
        qpc += batch[i].qpc; tsc += batch[i].tsc; check += batch[i].check;
        for (k = 0; k < FAULT_KINDS; ++k) faults[k] += batch[i].fault[k];
        ns[i] = qpc_ns(batch[i].qpc) / (double)units;
        cycles[i] = (double)batch[i].tsc / (double)units;
    }
    /* close the window before anything is printed: console and file output are not the workload */
    if (marked) window = read_window(1, since, &g_window_clocks);
    helpers = g_remote.count; /* the teardown clears it */
    if (w->teardown) w->teardown();
    if (g_stuck) goto stuck; /* its batches ran beside a helper that no longer answers */
    /* failed units or clock faults: every batch counts, calibration included */
    errors = w->check_kind != CHECK_VALUE ? errors + check : 0;
    if (errors) g_fail = 1;
    qsort(ns, batches, sizeof ns[0], compare_double);
    qsort(cycles, batches, sizeof cycles[0], compare_double);
    if (sampled_clock(w) != SAMPLES_NONE)
        snprintf(fault_text, sizeof fault_text, " clock_backward=%llu clock_early=%llu clock_late=%llu clock_stalled=%llu",
                 faults[FAULT_BACKWARD], faults[FAULT_EARLY], faults[FAULT_LATE], faults[FAULT_STALLED]);
    if (w->run == work_wake)
        snprintf(fault_text, sizeof fault_text, " round_max_ticks=%llu round_max_ns=%.0f round_bound_ns=%u rounds_late=%llu "
                 "round_result=%s", g_rounds.longest, qpc_ns(g_rounds.longest), LATE_ROUND_US * 1000u, g_rounds.late,
                 g_rounds.late ? "late" : "ok");
    if (w->run == work_remote_protect)
        snprintf(fault_text, sizeof fault_text, " protect_takes=%llu protect_helpers=%u protect_faults=%llu protect_failed=%llu "
                 "protect_unseen=%llu protect_late_writes=%llu protect_same_processor=%llu", g_protect.takes, helpers,
                 g_protect.faults, g_protect.failed, g_protect.unseen, g_protect.late_writes, g_protect.same_processor);
    if (w->run == work_state) /* one batch */
        snprintf(fault_text, sizeof fault_text, " state_checks=%llu state_gpr=%llu state_sse=%llu state_x87=%llu "
                 "state_control=%llu state_idle=%llu", g_state_checks, g_state_wrong[STATE_GPR], g_state_wrong[STATE_SSE],
                 g_state_wrong[STATE_X87], g_state_wrong[STATE_CONTROL], g_state_wrong[STATE_IDLE]);
    emit("HVBENCH v=1 workload=%s index=%u unit=%s ratio=%d batches=%u batch_units=%llu units=%llu capped=%u "
         "qpc_ticks=%llu qpc_hz=%llu qpc_ns=%.0f tsc_cycles=%llu "
         "ns_per_unit_p50=%.3f ns_per_unit_min=%.3f ns_per_unit_max=%.3f "
         "tsc_per_unit_p50=%.3f tsc_per_unit_min=%.3f tsc_per_unit_max=%.3f check=0x%llx errors=%llu "
         "calib_units=%llu check_kind=%s%s\n",
         w->name, index, w->unit, w->ratio, batches, units, units * batches, capped, qpc, g_qpc_hz, qpc_ns(qpc), tsc,
         ns[batches / 2], ns[0], ns[batches - 1], cycles[batches / 2], cycles[0], cycles[batches - 1], check,
         errors, calib_units, check_kind_names[w->check_kind], fault_text);
    if (g_profile) {
        if (marked) print_window(w->name, 1, window);
        else { emit("HVBENCH_XPROF v=1 workload=%s window=delta status=mark_failed rows=0\n", w->name); g_fail = 1; }
        /* serial receipt of the guest's own numbers: M = index:8 | units:56, V = QPC ticks */
        wire_call(0, STOCK_XPROF_OP_NOTE, ((UINT64)index << 56) | ((units * batches) & ((1ull << 56) - 1)),
                  qpc, &rax);
    }
    return 1;
unavailable:
    emit("HVBENCH v=1 workload=%s index=%u unit=%s ratio=%d status=unsupported reason=%s\n", w->name, index,
         w->unit, w->ratio, g_reason);
    return 1;
skipped:
    /* One large page at setup does not guarantee a whole batch later. A failed
     * prepare has no allocation to free, and no partial timing is a result. */
    if (ready == SETUP_OK && w->prepare == prepare_large) {
        unsupported("large_pages_error", GetLastError());
        goto unavailable;
    }
    if (ready == SETUP_OK && w->teardown) w->teardown();
stuck:
    emit("HVBENCH v=1 workload=%s index=%u unit=%s status=skipped%s\n", w->name, index, w->unit,
         g_stuck ? " reason=helper_stuck" :
         w->run == work_remote_protect && g_protect.timed_out ? " reason=helper_not_reached" : "");
    g_fail = 1;
    return 0;
}

/* 12-byte CPUID identification string: EBX,EDX,ECX for leaf 0 (processor
 * vendor), EBX,ECX,EDX for leaf 40000000h (hypervisor vendor). */
static void cpuid_text(unsigned leaf, char text[13])
{
    int r[4];
    __cpuid(r, (int)leaf);
    memcpy(text, &r[1], 4);
    memcpy(text + 4, &r[leaf ? 2 : 3], 4);
    memcpy(text + 8, &r[leaf ? 3 : 2], 4);
    text[12] = 0;
    for (leaf = 0; leaf < 12; ++leaf)
        if (text[leaf] && (text[leaf] < 0x21 || text[leaf] > 0x7e)) text[leaf] = '_';
}

/** "1" or "0": bit @bit of register @reg (0 EAX .. 3 EDX) of extended CPUID leaf @leaf, or "unknown"
 * when CPUID Fn8000_0000 EAX (the highest extended leaf) is below @leaf. The gate keeps the program
 * from reading a leaf the processor does not report. Under the lab hypervisor the maximum and the
 * flag of Fn8000_0021 are those of the processor below. Used for Fn8000_0021_EAX[2] (LFENCE is always dispatch
 * serializing) and Fn8000_0007_EDX[8] (invariant TSC). */
static const char *cpuid_flag(unsigned leaf, unsigned reg, unsigned bit)
{
    int r[4];
    HVB_CPUID(r, 0x80000000u);
    if ((unsigned)r[0] < leaf) return "unknown";
    HVB_CPUID(r, leaf);
    return ((unsigned)r[reg] >> bit) & 1u ? "1" : "0";
}

int main(int argc, char **argv)
{
    const char *only = NULL, *log_path = NULL, *profile = "off";
    UINT64 target_ms = 40, rax = 0, q0, q1, tsc0, tsc1, outer0, outer1, idle_ms = 1000, exits_start = 0, exits_end = 0;
    unsigned batches = 7, done = 0, i;
    int want_profile = 1, counted = 0;
    char vendor[13], hv_vendor[13] = "";
    int r[4], a;
    LARGE_INTEGER hz;
    SYSTEM_INFO system;
    MEMORYSTATUSEX memory;
    char windows[40] = "unknown";

    if (argc == 2 && !strcmp(argv[1], "--spawn-child")) return 0; /* the child of process_spawn */
    g_by_vmmcall = 0;
    for (a = 1; a < argc; ++a) {
        if (!strcmp(argv[a], "--quick")) { target_ms = 5; batches = 3; idle_ms = 100; }
        else if (!strcmp(argv[a], "--vmmcall")) g_by_vmmcall = 1;
        else if (!strcmp(argv[a], "--no-profile")) want_profile = 0;
        else if (!strcmp(argv[a], "--target-ms") && a + 1 < argc) target_ms = strtoull(argv[++a], NULL, 10);
        else if (!strcmp(argv[a], "--batches") && a + 1 < argc) batches = (unsigned)strtoul(argv[++a], NULL, 10);
        else if (!strcmp(argv[a], "--only") && a + 1 < argc) only = argv[++a];
        else if (argv[a][0] == '-' || log_path) { fprintf(stderr, "hvbench: bad argument %s\n", argv[a]); return 1; }
        else log_path = argv[a];
    }
    if (!target_ms || target_ms > 10000 || !batches || batches > MAX_BATCHES) {
        fprintf(stderr, "hvbench: --target-ms 1..10000, --batches 1..%d\n", MAX_BATCHES);
        return 1;
    }
    if (log_path) {
        g_log = fopen(log_path, "a");
        if (!g_log) { fprintf(stderr, "hvbench: cannot open %s\n", log_path); return 1; } /* before any wire request */
    }
    for (i = 0; i < sizeof workloads / sizeof workloads[0]; ++i)
        if (workloads[i].run == work_sleep || workloads[i].run == work_state)
            workloads[i].min_units = workloads[i].max_units = idle_ms * (workloads[i].run == work_state ? 3u : 1u);

    QueryPerformanceFrequency(&hz);
    g_qpc_hz = (UINT64)hz.QuadPart;
    memset(&g_qpc_chain, 0, sizeof g_qpc_chain); /* the chains begin with this run's first harness read */
    memset(&g_tsc_chain, 0, sizeof g_tsc_chain);
    g_clock_reads = 0; g_start_ok = 0;
    cpuid_text(0, vendor);
    __cpuid(r, 1);
    if ((unsigned)r[2] >> 31) cpuid_text(0x40000000u, hv_vendor);
    GetSystemInfo(&system);
    memory.dwLength = sizeof memory;
    if (!GlobalMemoryStatusEx(&memory)) memory.ullTotalPhys = 0;
    {   /* RtlGetVersion reports the running system; GetVersionEx answers from the program's manifest */
        typedef LONG (NTAPI *RtlGetVersionFn)(RTL_OSVERSIONINFOW *);
        HMODULE ntdll = GetModuleHandleA("ntdll.dll");
        RtlGetVersionFn get = ntdll ? (RtlGetVersionFn)(void *)GetProcAddress(ntdll, "RtlGetVersion") : NULL;
        RTL_OSVERSIONINFOW version;
        HANDLE timer = timer_create(&g_timer_high);
        memset(&version, 0, sizeof version); version.dwOSVersionInfoSize = sizeof version;
        if (get && get(&version) == 0)
            snprintf(windows, sizeof windows, "%lu.%lu.%lu", version.dwMajorVersion, version.dwMinorVersion,
                     version.dwBuildNumber);
        if (timer) CloseHandle(timer);
    }
    g_wire = wire_establish();
    if (g_wire == WIRE_OK) {
        /* the hypervisor's own exit counter (slot 32), present with or without the profile */
        counted = wire_op(HV_WIRE_SLOT_DIAG, 0, 0, 0, &exits_start, 1);
        if (want_profile) {
            g_profile = probe_profile();
            profile = g_profile ? "on" : "unavailable";
        }
    }
    emit("HVBENCH_RUN v=1 arm=%s wire=%s profile=%s qpc_hz=%llu target_ms=%llu batches=%u cpus=%lu uptime_ms=%llu "
         "cpu_vendor=%s cpuid1_eax=0x%08x hv_vendor=%s hv_exits_start=%llu rev=%s rows=%u windows=%s mem_mb=%llu "
         "wire_by=%s timer=%s clock_proof=1 lfence_serializing=%s tsc_invariant=%s\n",
         g_wire == WIRE_OK ? "hv" : "nohv", wire_names[g_wire], profile, g_qpc_hz, target_ms, batches,
         system.dwNumberOfProcessors, (UINT64)GetTickCount64(), vendor, (unsigned)r[0],
         hv_vendor[0] ? hv_vendor : "none", exits_start, HVBENCH_REV,
         (unsigned)(sizeof workloads / sizeof workloads[0]), windows, (UINT64)(memory.ullTotalPhys >> 20),
         g_by_vmmcall ? "vmmcall" : "cpuid",
         g_timer_high ? "high_resolution" : "clock_tick", cpuid_flag(0x80000021u, 0, 2), cpuid_flag(0x80000007u, 3, 8));
    if (g_wire == WIRE_REJECTED || (g_wire == WIRE_OK && !counted)) g_fail = 1; /* answered, then refused */
    if (g_profile) print_window("__at_start__", 0, read_total(&g_total_start));

    /* The run's reads: TSC (outer), QPC, TSC, the rows, TSC, QPC, TSC (outer). The inner TSC span lies
     * inside the QPC span and the QPC span inside the outer TSC span, so the two TSC spans bound the
     * ratio of the two clocks from both sides (hvbench_results.py uses the outer one). */
    outer0 = harness_tsc();
    q0 = harness_qpc();
    tsc0 = harness_tsc();
    for (i = 0; i < sizeof workloads / sizeof workloads[0] && !g_stuck; ++i)
        if (!only || !strcmp(only, workloads[i].name)) {
            /* on disk before the row starts: if the machine is stopped in the middle, the log names the row */
            emit("HVBENCH_ROW v=1 workload=%s index=%u\n", workloads[i].name, i);
            fflush(stdout);
            if (g_log && (fflush(g_log) != 0 || _commit(_fileno(g_log)) != 0)) g_fail = 1;
            done += (unsigned)measure(&workloads[i], i, target_ms, batches);
        }
    tsc1 = harness_tsc();
    q1 = harness_qpc();
    outer1 = harness_tsc();
    if (q1 <= q0 || tsc1 <= tsc0) g_fail = 1; /* a clock that did not advance across the whole run */

    if (g_profile) {
        UINT64 before = g_requests, r0;
        Batch read_cost;
        r0 = harness_qpc();
        read_cost.tsc = harness_tsc();
        print_window("__at_end__", 0, read_total(&g_total_end));
        read_cost.tsc = harness_tsc() - read_cost.tsc;
        read_cost.qpc = harness_qpc() - r0;
        /* not a workload ratio: includes printing, and the hypervisor writes one serial receipt per request */
        emit("HVBENCH v=1 workload=wire_xprof_read index=%u unit=request ratio=0 batches=1 batch_units=%llu units=%llu "
             "capped=0 qpc_ticks=%llu qpc_hz=%llu qpc_ns=%.0f tsc_cycles=%llu\n",
             (unsigned)(sizeof workloads / sizeof workloads[0]), g_requests - before, g_requests - before,
             read_cost.qpc, g_qpc_hz, qpc_ns(read_cost.qpc), read_cost.tsc);
        if (!wire_call(0, STOCK_XPROF_OP_DUMP, HVBENCH_MARK_END, 0, &rax)) g_fail = 1;
    }
    file_close(); /* --only file_write_unbuffered has no read row to close the file */
    if (g_wire == WIRE_OK && !wire_op(HV_WIRE_SLOT_DIAG, 0, 0, 0, &exits_end, 1)) g_fail = 1;
    if (!done) g_fail = 1;
    if (g_qpc_chain.backward || g_tsc_chain.backward) g_fail = 1;
    /* wire_requests counts the retire that follows this line */
    emit("HVBENCH_END v=1 result=%s arm=%s profile=%s workloads=%u wire_requests=%llu hv_exits_end=%llu "
         "run_qpc_ns=%.0f run_tsc_cycles=%llu run_tsc_outer=%llu tsc_hz_est=%.0f clock_reads=%llu qpc_backward=%llu "
         "tsc_backward=%llu\n",
         g_fail ? "FAIL" : "PASS", g_wire == WIRE_OK ? "hv" : "nohv", profile, done,
         g_requests + (g_wire == WIRE_OK ? 1u : 0u), exits_end,
         qpc_ns(q1 - q0), tsc1 - tsc0, outer1 - outer0,
         q1 > q0 ? (double)(tsc1 - tsc0) * (double)g_qpc_hz / (double)(q1 - q0) : 0.0,
         g_clock_reads, g_qpc_chain.backward, g_tsc_chain.backward);
    fflush(stdout);
    /* The retire is the receipt a serial watcher waits for. Send it only when the log is on disk
     * (FlushFileBuffers through _commit): whoever sees it may stop the machine without losing the
     * log. Without it the watcher times out, which is the right outcome for a run with no log. */
    if (g_log && (ferror(g_log) || fflush(g_log) != 0 || _commit(_fileno(g_log)) != 0)) {
        fprintf(stderr, "hvbench: log write failed\n");
        fclose(g_log);
        return 1;
    }
    if (g_wire == WIRE_OK)
        wire_raw(wire_pack(HV_WIRE_SLOT_SESSION, 0, 1), HV_WIRE_CLASS_DIAG, HV_WIRE_VERSION, &rax); /* retire */
    if (g_log) fclose(g_log);
    return g_fail ? 1 : 0;
}
